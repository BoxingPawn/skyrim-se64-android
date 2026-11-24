//! Durable per-player offline `ItemGrant` queue (S2).
//!
//! Stored atomically under `<world_dir>/pending_grants/<player_id>.bin`.
//! Every grant is assigned a monotonic per-world `grant_id` and remains persisted until the
//! target player explicitly acknowledges it with `ItemGrantAck(grant_id)`.
//! Idempotent deduplication prevents duplicates across retries and restarts via both
//! `grant_id` and non-zero `client_grant_key`.

use crate::store::atomic_write;
use anyhow::{bail, Context, Result};
use coop_proto::pb;
use prost::Message;
use std::collections::{BTreeMap, VecDeque};
use std::path::{Path, PathBuf};

/// Magic header for `<player_id>.bin`.
const MAGIC: &[u8; 8] = b"SE64GR01";
/// Maximum unacknowledged grants queued per player.
pub const MAX_PENDING_GRANTS_PER_PLAYER: usize = 256;
/// Maximum serialized byte size per `<player_id>.bin` file.
pub const MAX_PENDING_GRANTS_FILE_BYTES: usize = 256 * 1024;
/// Bounded history of acknowledged grant IDs and idempotency keys kept per player.
const MAX_ACKED_HISTORY: usize = 512;

#[derive(Clone, Debug, Default)]
pub struct PlayerGrantQueue {
    pub pending: Vec<pb::ItemGrant>,
    pub acked_ids: VecDeque<u64>,
    pub acked_keys: VecDeque<u64>,
}

impl PlayerGrantQueue {
    fn encode(&self) -> Result<Vec<u8>> {
        let mut out = Vec::with_capacity(64 + self.pending.len() * 48);
        out.extend_from_slice(MAGIC);
        out.extend_from_slice(&(self.pending.len() as u32).to_le_bytes());
        for g in &self.pending {
            let b = g.encode_to_vec();
            out.extend_from_slice(&(b.len() as u32).to_le_bytes());
            out.extend_from_slice(&b);
        }
        out.extend_from_slice(&(self.acked_ids.len() as u32).to_le_bytes());
        for id in &self.acked_ids {
            out.extend_from_slice(&id.to_le_bytes());
        }
        out.extend_from_slice(&(self.acked_keys.len() as u32).to_le_bytes());
        for k in &self.acked_keys {
            out.extend_from_slice(&k.to_le_bytes());
        }
        if out.len() > MAX_PENDING_GRANTS_FILE_BYTES {
            bail!("pending grants file exceeds {} byte cap", MAX_PENDING_GRANTS_FILE_BYTES);
        }
        Ok(out)
    }

    fn decode(data: &[u8]) -> Result<Self> {
        if data.len() > MAX_PENDING_GRANTS_FILE_BYTES {
            bail!("pending grants file too large");
        }
        if data.len() < MAGIC.len() + 12 || &data[..8] != MAGIC {
            bail!("bad pending grants header");
        }
        let mut pos = 8usize;
        let read_u32 = |pos: &mut usize| -> Result<u32> {
            if *pos + 4 > data.len() {
                bail!("truncated pending grants u32");
            }
            let v = u32::from_le_bytes(data[*pos..*pos + 4].try_into().unwrap());
            *pos += 4;
            Ok(v)
        };
        let read_u64 = |pos: &mut usize| -> Result<u64> {
            if *pos + 8 > data.len() {
                bail!("truncated pending grants u64");
            }
            let v = u64::from_le_bytes(data[*pos..*pos + 8].try_into().unwrap());
            *pos += 8;
            Ok(v)
        };
        let n_pending = read_u32(&mut pos)? as usize;
        if n_pending > MAX_PENDING_GRANTS_PER_PLAYER {
            bail!("too many pending grants ({n_pending})");
        }
        let mut pending = Vec::with_capacity(n_pending);
        for _ in 0..n_pending {
            let len = read_u32(&mut pos)? as usize;
            if pos + len > data.len() {
                bail!("truncated grant payload");
            }
            let g = pb::ItemGrant::decode(&data[pos..pos + len]).context("decode ItemGrant")?;
            pos += len;
            pending.push(g);
        }
        let n_ids = read_u32(&mut pos)? as usize;
        if n_ids > MAX_ACKED_HISTORY {
            bail!("too many acked_ids ({n_ids})");
        }
        let mut acked_ids = VecDeque::with_capacity(n_ids);
        for _ in 0..n_ids {
            acked_ids.push_back(read_u64(&mut pos)?);
        }
        let n_keys = read_u32(&mut pos)? as usize;
        if n_keys > MAX_ACKED_HISTORY {
            bail!("too many acked_keys ({n_keys})");
        }
        let mut acked_keys = VecDeque::with_capacity(n_keys);
        for _ in 0..n_keys {
            acked_keys.push_back(read_u64(&mut pos)?);
        }
        if pos != data.len() {
            bail!("trailing bytes in pending grants file");
        }
        Ok(Self { pending, acked_ids, acked_keys })
    }

    fn record_acked(&mut self, grant_id: u64, client_key: u64) {
        if grant_id != 0 && !self.acked_ids.contains(&grant_id) {
            if self.acked_ids.len() >= MAX_ACKED_HISTORY {
                self.acked_ids.pop_front();
            }
            self.acked_ids.push_back(grant_id);
        }
        if client_key != 0 && !self.acked_keys.contains(&client_key) {
            if self.acked_keys.len() >= MAX_ACKED_HISTORY {
                self.acked_keys.pop_front();
            }
            self.acked_keys.push_back(client_key);
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub enum EnqueueResult {
    /// Newly queued (with freshly stamped `grant_id`).
    Enqueued(pb::ItemGrant),
    /// Deduplicated against an already-pending grant; returns the existing grant.
    DuplicatePending(pb::ItemGrant),
    /// Deduplicated against an already-acknowledged grant; nothing to deliver.
    AlreadyAcked,
}

#[derive(Debug, Default)]
pub struct GrantStore {
    dir: PathBuf,
    queues: BTreeMap<u32, PlayerGrantQueue>,
}

impl GrantStore {
    pub fn load(world_dir: &Path) -> Result<(Self, u64)> {
        let dir = world_dir.join("pending_grants");
        let mut queues = BTreeMap::new();
        let mut max_id = 0u64;
        if let Ok(rd) = std::fs::read_dir(&dir) {
            for e in rd.flatten() {
                let p = e.path();
                let Some(name) = p.file_name().and_then(|s| s.to_str()) else { continue };
                let Some(stem) = name.strip_suffix(".bin") else { continue };
                let Ok(pid) = stem.parse::<u32>() else { continue };
                let data = std::fs::read(&p).with_context(|| format!("read {}", p.display()))?;
                let q = PlayerGrantQueue::decode(&data).with_context(|| format!("parse {}", p.display()))?;
                for g in &q.pending {
                    max_id = max_id.max(g.grant_id);
                }
                for &id in &q.acked_ids {
                    max_id = max_id.max(id);
                }
                queues.insert(pid, q);
            }
        }
        Ok((Self { dir, queues }, max_id))
    }

    pub fn file_path(&self, pid: u32) -> PathBuf {
        self.dir.join(format!("{pid}.bin"))
    }

    fn persist(&self, pid: u32) -> Result<()> {
        let Some(q) = self.queues.get(&pid) else { return Ok(()) };
        let encoded = q.encode()?;
        atomic_write(&self.file_path(pid), &encoded)
    }

    /// Persist a grant for `pid` with monotonic `grant_id` and idempotent deduplication.
    pub fn enqueue(&mut self, pid: u32, mut grant: pb::ItemGrant, next_grant_id: &mut u64) -> Result<EnqueueResult> {
        grant.target_player_id = pid;
        let path = self.file_path(pid);
        let q = self.queues.entry(pid).or_default();

        if grant.client_grant_key != 0 {
            if let Some(ex) = q.pending.iter().find(|g| g.client_grant_key == grant.client_grant_key) {
                return Ok(EnqueueResult::DuplicatePending(ex.clone()));
            }
            if q.acked_keys.contains(&grant.client_grant_key) {
                return Ok(EnqueueResult::AlreadyAcked);
            }
        }
        if grant.grant_id != 0 {
            if let Some(ex) = q.pending.iter().find(|g| g.grant_id == grant.grant_id) {
                return Ok(EnqueueResult::DuplicatePending(ex.clone()));
            }
            if q.acked_ids.contains(&grant.grant_id) {
                return Ok(EnqueueResult::AlreadyAcked);
            }
        }

        if q.pending.len() >= MAX_PENDING_GRANTS_PER_PLAYER {
            bail!("pending grant queue full for player {pid} (max {MAX_PENDING_GRANTS_PER_PLAYER})");
        }

        let id = if *next_grant_id == 0 { 1 } else { *next_grant_id };
        grant.grant_id = id;
        // Validate encoded size before committing next_grant_id.
        q.pending.push(grant.clone());
        match q.encode() {
            Ok(bytes) => {
                if let Err(e) = atomic_write(&path, &bytes) {
                    q.pending.pop();
                    return Err(e);
                }
                *next_grant_id = id + 1;
                Ok(EnqueueResult::Enqueued(grant))
            }
            Err(e) => {
                q.pending.pop();
                Err(e)
            }
        }
    }

    /// Pending grants awaiting acknowledgement for `pid`.
    pub fn pending_for(&self, pid: u32) -> Vec<pb::ItemGrant> {
        self.queues.get(&pid).map(|q| q.pending.clone()).unwrap_or_default()
    }

    /// Acknowledge and remove `grant_id` for `pid`. Returns `true` if a pending grant was removed.
    pub fn ack(&mut self, pid: u32, grant_id: u64) -> Result<bool> {
        let Some(q) = self.queues.get_mut(&pid) else {
            return Ok(false);
        };
        let Some(idx) = q.pending.iter().position(|g| g.grant_id == grant_id) else {
            return Ok(false);
        };
        let removed = q.pending.remove(idx);
        q.record_acked(removed.grant_id, removed.client_grant_key);
        self.persist(pid)?;
        Ok(true)
    }

    /// Snapshot of all players' pending grants (for admin inspection).
    pub fn all_pending(&self) -> BTreeMap<u32, Vec<pb::ItemGrant>> {
        self.queues
            .iter()
            .filter(|(_, q)| !q.pending.is_empty())
            .map(|(pid, q)| (*pid, q.pending.clone()))
            .collect()
    }

    pub fn total_pending(&self) -> usize {
        self.queues.values().map(|q| q.pending.len()).sum()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp() -> PathBuf {
        let d = std::env::temp_dir().join(format!("coopgrants-{}", rand::random::<u64>()));
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    fn sample(form_id: u32, count: i32, key: u64) -> pb::ItemGrant {
        pb::ItemGrant {
            grant_id: 0,
            target_player_id: 2,
            item: Some(pb::FormRef { form_id, plugin_index: 0 }),
            count,
            extra: vec![],
            source: pb::GrantSource::GrantQuestStage as i32,
            quest: None,
            client_grant_key: key,
        }
    }

    #[test]
    fn enqueue_persist_reload_dedup_and_ack() {
        let d = tmp();
        let (mut gs, max_id) = GrantStore::load(&d).unwrap();
        assert_eq!(max_id, 0);
        let mut next = 1u64;

        let r1 = gs.enqueue(2, sample(0xf, 100, 77), &mut next).unwrap();
        let g1 = match r1 {
            EnqueueResult::Enqueued(g) => g,
            o => panic!("{o:?}"),
        };
        assert_eq!(g1.grant_id, 1);
        assert_eq!(next, 2);

        // Same client_grant_key deduplicates while pending.
        let r_dup = gs.enqueue(2, sample(0xf, 100, 77), &mut next).unwrap();
        assert_eq!(r_dup, EnqueueResult::DuplicatePending(g1.clone()));
        assert_eq!(next, 2);

        // Second distinct grant gets grant_id 2.
        let r2 = gs.enqueue(2, sample(0x139b9, 1, 88), &mut next).unwrap();
        let g2 = match r2 {
            EnqueueResult::Enqueued(g) => g,
            o => panic!("{o:?}"),
        };
        assert_eq!(g2.grant_id, 2);

        // Reload from disk simulates server restart.
        let (mut gs2, max_id2) = GrantStore::load(&d).unwrap();
        assert_eq!(max_id2, 2);
        assert_eq!(gs2.pending_for(2).len(), 2);

        // Ack grant 1; duplicate ack is a harmless false.
        assert!(gs2.ack(2, 1).unwrap());
        assert!(!gs2.ack(2, 1).unwrap());
        assert_eq!(gs2.pending_for(2).len(), 1);

        // Re-enqueueing an already-acked client_grant_key is idempotently ignored.
        let mut next2 = max_id2 + 1;
        assert_eq!(gs2.enqueue(2, sample(0xf, 100, 77), &mut next2).unwrap(), EnqueueResult::AlreadyAcked);

        // Survives another restart with ack history intact.
        let (mut gs3, _) = GrantStore::load(&d).unwrap();
        assert_eq!(gs3.pending_for(2).len(), 1);
        assert_eq!(gs3.pending_for(2)[0].grant_id, 2);
        assert_eq!(gs3.enqueue(2, sample(0xf, 100, 77), &mut next2).unwrap(), EnqueueResult::AlreadyAcked);

        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn enforces_per_player_cap() {
        let d = tmp();
        let (mut gs, _) = GrantStore::load(&d).unwrap();
        let mut next = 1u64;
        for i in 0..MAX_PENDING_GRANTS_PER_PLAYER {
            gs.enqueue(5, sample(0xf, 1, (i + 1) as u64), &mut next).unwrap();
        }
        assert!(gs.enqueue(5, sample(0xf, 1, 999999), &mut next).is_err());
        std::fs::remove_dir_all(&d).unwrap();
    }
}
