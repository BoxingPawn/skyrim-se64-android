//! One persistent world: membership, authority lease (epoch fencing, election, graceful and
//! crash hand-over), relay with the authority filter, delta log, snapshots, characters and
//! shared-container leases. The server never simulates the game.

use crate::backup::{self, BackupError, BackupSummary};
use crate::config::{DeathMode, WorldSettings, WorldSettingsPatch};
use crate::containers::{Leases, Open};
use crate::dialogue::{DialogueLockTable, LockOutcome, BG3_AUTO_LISTEN_RADIUS_UNITS};
use crate::grants::{EnqueueResult, GrantStore};
use crate::lease::{elect, should_preempt, Candidate};
use crate::metrics::Metrics;
use crate::players::WORLD_HOST_PID;
use crate::relay::{authorize, Deny, Route, Sender};
use crate::shared::{close, BulkSrc, Out, Peer, Shared};
use crate::store::{
    atomic_write, character_sex, is_nonzero_hash_bytes, is_nonzero_hash_hex,
    record_in_sleeping_giant_inn, CharacterBinding, EssSummary, SnapMeta, UploadRec, WorldMeta,
    WorldStore,
};
use bytes::Bytes;
use coop_proto::datagram::{self, Body, Datagram, Tag};
use coop_proto::msg::{channel_of, ChannelKind, Msg};
use coop_proto::pb::{self, MsgType};
use std::collections::{BTreeMap, HashMap, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use tokio::sync::mpsc;

pub const CHUNK: u32 = 32 * 1024;
const TAIL_BATCH_BYTES: usize = 48 * 1024;
/// Maximum raw `.ess` body accepted by `POST /worlds/{name}/characters/{pid}/import-ess` (32 MiB).
pub const MAX_IMPORT_ESS_BYTES: usize = 32 * 1024 * 1024;

/// Rollback error categories mapped to HTTP status codes in admin.rs.
#[derive(Debug, thiserror::Error)]
pub enum RollbackErr {
    #[error("world must be maintenance-locked before rollback")]
    NotLocked,
    #[error("cannot rollback while members are still online")]
    NotEmpty,
    #[error("{0}")]
    Backup(#[from] BackupError),
    #[error("restore failed: {0}")]
    Io(#[from] anyhow::Error),
}

/// Snapshot inspection error categories mapped to HTTP status codes in admin.rs.
#[derive(Debug, thiserror::Error)]
pub enum SnapshotInfoErr {
    #[error("no committed snapshot")]
    NoSnapshot,
    #[error("snapshot file unreadable: {0}")]
    Io(String),
    #[error("committed snapshot is corrupt: {0}")]
    Corrupt(String),
}

/// Character unlock error categories mapped to HTTP status codes in admin.rs.
#[derive(Debug, thiserror::Error)]
pub enum CharacterUnlockErr {
    #[error("invalid player_id")]
    InvalidPlayer,
    #[error("no bound character for player {0}")]
    NotFound(u32),
    #[error("storage error: {0}")]
    Io(#[from] anyhow::Error),
}

/// Admin `.ess` character import error categories mapped to HTTP status codes in admin.rs.
#[derive(Debug, thiserror::Error)]
pub enum ImportEssErr {
    #[error("invalid player_id")]
    InvalidPlayer,
    #[error("empty .ess body")]
    EmptyBody,
    #[error(".ess body exceeds {0} byte limit")]
    TooLarge(usize),
    #[error("invalid .ess save: {0}")]
    InvalidEss(String),
    #[error("save is not co-op ready: {0}")]
    NotCoopReady(String),
    #[error("character locked to world")]
    CharacterLocked,
    #[error("{0}")]
    CompatMismatch(String),
    #[error("storage error: {0}")]
    Io(#[from] anyhow::Error),
}

fn has_ess_magic(path: &Path) -> std::io::Result<bool> {
    use std::io::Read;
    let mut f = std::fs::File::open(path)?;
    let mut head = [0u8; 13];
    let mut got = 0usize;
    while got < head.len() {
        let n = f.read(&mut head[got..])?;
        if n == 0 {
            break;
        }
        got += n;
    }
    Ok(got == coop_ess::ESS_MAGIC.len() && &head == coop_ess::ESS_MAGIC)
}

/// Inspect a snapshot file on disk using `coop-ess`:
/// - Any payload starting with the 13-byte `TESV_SAVEGAME` magic is strictly parsed & validated
///   (header, LZ4 decompression, plugins, FileLocationTable, tables & ChangeForms, 128 MiB cap).
/// - Non-`TESV_SAVEGAME` payloads pass (`Ok(None)`) when `strict_ess == false`, and are rejected
///   (`Err`) when `strict_ess == true`.
pub fn inspect_ess_file(path: &Path, strict_ess: bool) -> Result<Option<EssSummary>, String> {
    let is_ess = has_ess_magic(path).map_err(|e| format!("read snapshot header failed: {e}"))?;
    if !is_ess {
        if strict_ess {
            return Err("strict_ess_snapshots enabled: snapshot must be a valid TESV_SAVEGAME .ess".into());
        }
        return Ok(None);
    }
    let len = std::fs::metadata(path)
        .map_err(|e| format!("stat snapshot failed: {e}"))?
        .len();
    if len > coop_ess::MAX_SAVE_BYTES as u64 {
        return Err(format!(
            "TESV_SAVEGAME snapshot size {} exceeds {} B limit",
            len,
            coop_ess::MAX_SAVE_BYTES
        ));
    }
    let raw = std::fs::read(path).map_err(|e| format!("read snapshot failed: {e}"))?;
    let parsed = coop_ess::parse_ess(&raw)
        .map_err(|e| format!("invalid TESV_SAVEGAME snapshot: {e}"))?;
    Ok(Some(EssSummary::from_parsed(&parsed)))
}

/// What a handler wants the connection to do about a bad message.
#[derive(Debug, PartialEq)]
pub enum Fault {
    Strike(f64, &'static str),
    Fatal(&'static str),
}

pub enum Ident {
    Invite(String),
    Token([u8; 32]),
    Host,
}

pub struct JoinReq {
    pub hello: pb::Hello,
    pub peer: Arc<dyn Peer>,
    pub tx: mpsc::Sender<Out>,
    pub conn_id: u64,
}

#[derive(Clone, Copy, Debug)]
pub struct Joined {
    pub player_id: u32,
    pub slot: u16,
    pub conn_gen: u32,
    pub world_host: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum LifeState {
    Alive,
    Downed {
        since: Instant,
        deadline: Instant,
        reviver: Option<u32>,
    },
    Out,
}

impl LifeState {
    fn as_str(&self) -> &'static str {
        match self {
            LifeState::Alive => "alive",
            LifeState::Downed { .. } => "downed",
            LifeState::Out => "out",
        }
    }
}

struct Member {
    world_host: bool,
    slot: u16,
    name: String,
    platform: String,
    device_score: u32,
    can_auth: bool,
    pinned: bool,
    since: Instant,
    conn_id: u64,
    conn_gen: u32,
    peer: Arc<dyn Peer>,
    tx: mpsc::Sender<Out>,
    ready: bool,
    downed: bool,
    life: LifeState,
    cell: u32,
    cell_ref: Option<pb::FormRef>,
    pos: Option<[f32; 3]>,
    leash_out_since: Option<Instant>,
    leash_warned: bool,
    leash_frozen: bool,
    rtt_ms: u32,
    app: Option<pb::CharacterAppearance>,
    equip: Option<pb::Equipment>,
}

struct Pending {
    reason: pb::HandoverReason,
    deadline: Instant,
    old: u32,
}

struct WState {
    meta: WorldMeta,
    online: BTreeMap<u32, Member>,
    holder: Option<u32>,
    pending: Option<Pending>,
    deferred_preempt: Option<(u32, Instant)>,
    scene_busy: bool,
    delta_seq: u64,
    tail: VecDeque<pb::Envelope>,
    delta_file_from: u64,
    leases: Leases,
    dialogue_locks: DialogueLockTable,
    uploads: HashMap<u64, UploadRec>,
    grants: GrantStore,
    host_gen: u32,
    joined_during_death: bool,
    sys_chat_window_start: Instant,
    sys_chat_window_count: u32,
    dirty: bool,
    last_persist: Instant,
}

pub struct World {
    pub name: String,
    pub store: WorldStore,
    sh: Arc<Shared>,
    st: Mutex<WState>,
}

fn key(f: &Option<pb::FormRef>) -> (u32, u32) {
    f.as_ref().map(|f| (f.plugin_index, f.form_id)).unwrap_or((0, 0))
}

fn env_of(m: &Msg, now_us: u64) -> pb::Envelope {
    let mut e = m.to_envelope(0);
    e.server_time_us = now_us;
    e
}

impl World {
    /// Open (or create) a world directory and restore its state.
    pub fn open(sh: Arc<Shared>, name: &str, create_id: Option<u64>) -> anyhow::Result<Arc<World>> {
        let store = WorldStore::new(&sh.cfg.data_dir, name);
        let mut meta = match store.load_meta() {
            Ok(m) => m,
            Err(_) if create_id.is_some() => {
                let m = WorldMeta::new(create_id.unwrap(), name);
                store.save_meta(&m)?;
                store.event("world_created", serde_json::json!({"name": name}));
                m
            }
            Err(e) => return Err(e),
        };
        let (grants, max_grant_id) = GrantStore::load(&store.dir)?;
        if meta.next_grant_id <= max_grant_id {
            meta.next_grant_id = max_grant_id + 1;
        }
        let covers = meta.current().map(|s| s.covers_delta_seq).unwrap_or(0);
        let tail: VecDeque<pb::Envelope> = store.load_deltas(covers)?.into();
        let mut delta_seq = tail.back().map(|e| e.delta_seq).unwrap_or(covers);
        // Deltas older than the snapshot may still be in older files (history).
        if let Some((_, _)) = store.delta_files().last() {
            if let Some(last) = store.load_deltas(0)?.last() {
                delta_seq = delta_seq.max(last.delta_seq);
            }
        }
        let delta_file_from = store.delta_files().last().map(|(f, _)| *f).unwrap_or(delta_seq + 1);
        // Resumable uploads survive restarts.
        let mut uploads = HashMap::new();
        if let Ok(rd) = std::fs::read_dir(store.dir.join("uploads")) {
            for e in rd.flatten() {
                if e.path().extension().and_then(|x| x.to_str()) == Some("json") {
                    if let Ok(r) = serde_json::from_slice::<UploadRec>(&std::fs::read(e.path()).unwrap_or_default()) {
                        uploads.insert(r.id, r);
                    }
                }
            }
        }
        Ok(Arc::new(World {
            name: name.to_string(),
            store,
            sh,
            st: Mutex::new(WState {
                meta,
                online: BTreeMap::new(),
                holder: None,
                pending: None,
                deferred_preempt: None,
                scene_busy: false,
                delta_seq,
                tail,
                delta_file_from,
                leases: Leases::default(),
                dialogue_locks: DialogueLockTable::default(),
                uploads,
                grants,
                host_gen: 0,
                joined_during_death: false,
                sys_chat_window_start: Instant::now(),
                sys_chat_window_count: 0,
                dirty: false,
                last_persist: Instant::now(),
            }),
        }))
    }

    fn m(&self) -> &Metrics {
        &self.sh.metrics
    }

    fn lock(&self) -> std::sync::MutexGuard<'_, WState> {
        self.st.lock().unwrap_or_else(|e| e.into_inner())
    }

    // ------------------------------------------------------------------ sending helpers

    fn send(&self, mem: &Member, out: Out) {
        match mem.tx.try_send(out) {
            Ok(()) => {
                Metrics::inc(&self.m().reliable_out);
            }
            Err(mpsc::error::TrySendError::Full(_)) => {
                tracing::warn!(world = %self.name, slot = mem.slot, "send queue full: closing slow consumer");
                mem.peer.close(close::SLOW, "send queue full");
            }
            Err(mpsc::error::TrySendError::Closed(_)) => {}
        }
    }

    fn send_msg(&self, mem: &Member, m: &Msg) {
        let env = env_of(m, self.sh.now_us());
        self.send(mem, wrap(m.msg_type(), env));
    }

    fn broadcast_msg(&self, st: &WState, m: &Msg, except: Option<u32>) {
        let env = env_of(m, self.sh.now_us());
        for (pid, mem) in &st.online {
            if Some(*pid) != except {
                self.send(mem, wrap(m.msg_type(), env.clone()));
            }
        }
    }

    fn send_to_pids(&self, st: &WState, pids: &[u32], m: &Msg) {
        let env = env_of(m, self.sh.now_us());
        for &pid in pids {
            if let Some(mem) = st.online.get(&pid) {
                self.send(mem, wrap(m.msg_type(), env.clone()));
            }
        }
    }

    fn member_cell_id(m: &Member) -> Option<(u32, u32)> {
        m.cell_ref
            .map(|c| (c.plugin_index, c.form_id))
            .filter(|(_, id)| *id != 0)
            .or_else(|| if m.cell != 0 { Some((0, m.cell)) } else { None })
    }

    /// BG3 proximity auto-listen check: same cell/worldspace within `BG3_AUTO_LISTEN_RADIUS_UNITS`
    /// (~20 m), or same cell if positions have not yet been reported.
    fn is_nearby_for_dialogue(speaker: &Member, other: &Member) -> bool {
        let s_cell = Self::member_cell_id(speaker);
        let o_cell = Self::member_cell_id(other);
        let rad_sq = BG3_AUTO_LISTEN_RADIUS_UNITS * BG3_AUTO_LISTEN_RADIUS_UNITS;
        let within_pos = |a: [f32; 3], b: [f32; 3]| -> bool {
            let dx = a[0] as f64 - b[0] as f64;
            let dy = a[1] as f64 - b[1] as f64;
            let dz = a[2] as f64 - b[2] as f64;
            dx * dx + dy * dy + dz * dz <= rad_sq
        };
        if let (Some(sc), Some(oc)) = (s_cell, o_cell) {
            if sc != oc {
                return false;
            }
        } else if s_cell.is_some() != o_cell.is_some() {
            return match (speaker.pos, other.pos) {
                (Some(sp), Some(op)) => within_pos(sp, op),
                _ => false,
            };
        }
        match (speaker.pos, other.pos) {
            (Some(sp), Some(op)) => within_pos(sp, op),
            _ => true,
        }
    }

    /// Emit a bounded, rate-gated server system Chat notice (`sender_player_id = 0`, `player_id = 0`).
    fn send_system_chat(&self, st: &mut WState, mut text: String) {
        if st.online.is_empty() || text.is_empty() {
            return;
        }
        let now = Instant::now();
        if now.saturating_duration_since(st.sys_chat_window_start) >= Duration::from_secs(1) {
            st.sys_chat_window_start = now;
            st.sys_chat_window_count = 0;
        }
        if st.sys_chat_window_count >= 12 {
            return;
        }
        st.sys_chat_window_count += 1;
        if text.len() > coop_proto::validate::MAX_CHAT {
            let mut end = coop_proto::validate::MAX_CHAT;
            while end > 0 && !text.is_char_boundary(end) {
                end -= 1;
            }
            text.truncate(end);
        }
        let m: Msg = pb::Chat { player_id: 0, text }.into();
        self.broadcast_msg(st, &m, None);
        Metrics::inc(&self.m().system_chats_sent);
    }

    /// Pick the region lead: longest-present non-downed `MemberKind::PLAYER` (fallback: longest-present player).
    fn region_lead(st: &WState) -> Option<u32> {
        st.online
            .iter()
            .filter(|(_, m)| !m.world_host && m.life == LifeState::Alive)
            .min_by_key(|(pid, m)| (m.since, **pid))
            .map(|(pid, _)| *pid)
            .or_else(|| {
                st.online
                    .iter()
                    .filter(|(_, m)| !m.world_host)
                    .min_by_key(|(pid, m)| (m.since, **pid))
                    .map(|(pid, _)| *pid)
            })
    }

    /// Group anchor (cell, pos) for soft-leash checks: prefer an online world-host with a known
    /// anchor location, otherwise the region lead player's location.
    fn group_anchor(st: &WState, lead_pid: u32) -> (Option<pb::FormRef>, Option<[f32; 3]>) {
        if let Some(wh) = st.online.values().find(|m| m.world_host && (m.pos.is_some() || m.cell != 0)) {
            return (wh.cell_ref, wh.pos);
        }
        match st.online.get(&lead_pid) {
            Some(lead) => (lead.cell_ref, lead.pos),
            None => (None, None),
        }
    }

    /// Cancel any active revives being channeled by `reviver_pid` and broadcast `ReviveCancel`.
    fn cancel_revives_by(&self, st: &mut WState, reviver_pid: u32) {
        let mut cancelled = Vec::new();
        for (&tpid, tm) in st.online.iter_mut() {
            if let LifeState::Downed { reviver: Some(r), .. } = tm.life {
                if r == reviver_pid {
                    if let LifeState::Downed { ref mut reviver, .. } = tm.life {
                        *reviver = None;
                    }
                    cancelled.push(tpid);
                }
            }
        }
        for target in cancelled {
            let m: Msg = pb::ReviveCancel { reviver: reviver_pid, target }.into();
            self.broadcast_msg(st, &m, None);
        }
    }

    /// Party-Wipe arbitration (COOP-PLAN §6.7):
    /// When ALL online `MemberKind::PLAYER` members (>=1) are downed or out:
    /// - >= 2 players (or another player joined during death) -> `RESPAWN_ALL`
    /// - exactly 1 player -> `ROLLBACK_SOLO`
    /// Resets all online players to `Alive` immediately so duplicate `PartyWipe` never fires.
    fn check_party_wipe(&self, st: &mut WState) -> bool {
        let mut player_count = 0usize;
        let mut all_down_or_out = true;
        let mut any_down_or_out = false;
        for m in st.online.values() {
            if m.world_host {
                continue;
            }
            player_count += 1;
            if m.life == LifeState::Alive {
                all_down_or_out = false;
            } else {
                any_down_or_out = true;
            }
        }
        if !any_down_or_out {
            st.joined_during_death = false;
        }
        if player_count == 0 || !all_down_or_out {
            return false;
        }
        let checkpoint_rev = st.meta.current().map(|s| s.rev).unwrap_or(0);
        let action = if player_count >= 2 || st.joined_during_death {
            pb::WipeAction::RespawnAll
        } else {
            pb::WipeAction::RollbackSolo
        };
        for m in st.online.values_mut() {
            if !m.world_host {
                m.life = LifeState::Alive;
                m.downed = false;
            }
        }
        st.joined_during_death = false;
        let wipe: Msg = pb::PartyWipe { checkpoint_rev, action: action as i32 }.into();
        self.broadcast_msg(st, &wipe, None);
        Metrics::inc(&self.m().party_wipes_total);
        self.store.event(
            "party_wipe",
            serde_json::json!({
                "checkpoint_rev": checkpoint_rev,
                "action": action.as_str_name(),
                "online_players": player_count,
            }),
        );
        let note = match action {
            pb::WipeAction::RespawnAll => "[system] Party wipe: respawning all players".to_string(),
            pb::WipeAction::RollbackSolo => {
                format!("[system] Party wipe: solo rollback to checkpoint rev {checkpoint_rev}")
            }
        };
        self.send_system_chat(st, note);
        self.broadcast_info(st);
        true
    }

    fn notice(&self, mem: &Member, code: pb::NoticeCode, detail: &str, ref_type: u32) {
        self.send_msg(mem, &pb::Notice { code: code as i32, detail: detail.into(), ref_type }.into());
    }

    pub fn send_notice(&self, pid: u32, code: pb::NoticeCode, detail: &str, ref_type: u32) {
        let st = self.lock();
        if let Some(me) = st.online.get(&pid) {
            self.notice(me, code, detail, ref_type);
        }
    }

    // ------------------------------------------------------------------ info

    fn state_of(st: &WState) -> pb::WorldState {
        if st.meta.locked {
            pb::WorldState::Maintenance
        } else if st.online.is_empty() {
            pb::WorldState::Dormant
        } else if st.pending.is_some() {
            pb::WorldState::Handover
        } else {
            pb::WorldState::Active
        }
    }

    fn member_pb(st: &WState, pid: u32, m: &Member) -> pb::Member {
        let role = if st.holder == Some(pid) {
            pb::Role::Authority
        } else if !m.ready {
            pb::Role::Joining
        } else {
            pb::Role::Guest
        };
        pb::Member {
            player_id: pid,
            slot: m.slot as u32,
            name: m.name.clone(),
            role: role as i32,
            rtt_ms: m.rtt_ms,
            platform: m.platform.clone(),
            downed: m.downed,
            kind: if m.world_host { pb::MemberKind::WorldHost } else { pb::MemberKind::Player } as i32,
        }
    }

    fn info(&self, st: &WState) -> pb::WorldInfo {
        let cur = st.meta.current();
        pb::WorldInfo {
            world_id: st.meta.world_id,
            name: st.meta.name.clone(),
            online: st.online.iter().map(|(p, m)| Self::member_pb(st, *p, m)).collect(),
            authority_player_id: st.holder.unwrap_or(0),
            lease_epoch: st.meta.lease_epoch,
            snapshot_rev: cur.map(|s| s.rev).unwrap_or(0),
            snapshot_sha: cur.map(|s| s.sha256.to_vec()).unwrap_or_default(),
            delta_seq: st.delta_seq,
            state: Self::state_of(st) as i32,
            snapshot_covers_delta_seq: cur.map(|s| s.covers_delta_seq).unwrap_or(0),
        }
    }

    fn broadcast_info(&self, st: &WState) {
        let m: Msg = self.info(st).into();
        self.broadcast_msg(st, &m, None);
    }

    pub fn info_now(&self) -> pb::WorldInfo {
        let st = self.lock();
        self.info(&st)
    }

    pub fn online_count(&self) -> usize {
        self.lock().online.len()
    }

    fn candidate(pid: u32, m: &Member) -> Candidate {
        Candidate {
            player_id: pid,
            world_host: m.world_host,
            pinned: m.pinned,
            device_score: m.device_score,
            can_be_authority: m.can_auth,
            online_since: m.since,
        }
    }

    fn save_meta(&self, st: &mut WState) {
        if let Err(e) = self.store.save_meta(&st.meta) {
            tracing::error!(world = %self.name, error = %e, "persist world.json failed");
        } else {
            Metrics::inc(&self.m().snapshots_persisted);
        }
        st.dirty = false;
        st.last_persist = Instant::now();
    }

    // ------------------------------------------------------------------ lease

    fn grant(&self, st: &mut WState, new: u32, reason: pb::ChangeReason, previous: u32) {
        st.meta.lease_epoch += 1;
        let epoch = st.meta.lease_epoch;
        // Persist before announcing: fencing must survive a crash/restart.
        self.save_meta(st);
        st.holder = Some(new);
        st.pending = None;
        st.deferred_preempt = None;
        st.scene_busy = false;
        Metrics::inc(&self.m().authority_changes);
        let load_first = reason == pb::ChangeReason::FirstJoin && st.meta.current().is_some();
        if let Some(mem) = st.online.get(&new) {
            self.send_msg(
                mem,
                &pb::AuthorityGrant { lease_epoch: epoch, last_delta_seq: st.delta_seq, load_snapshot_first: load_first }.into(),
            );
        }
        let ch: Msg = pb::AuthorityChanged { new_authority: new, lease_epoch: epoch, reason: reason as i32, previous }.into();
        self.broadcast_msg(st, &ch, None);
        self.store.event(
            "lease_granted",
            serde_json::json!({"player": new, "epoch": epoch, "reason": reason.as_str_name(), "previous": previous}),
        );
        tracing::info!(world = %self.name, player = new, epoch, reason = reason.as_str_name(), "authority lease granted");
    }

    /// The holder is gone or released: elect another online member or go without authority.
    fn move_lease(&self, st: &mut WState, old: u32, reason: pb::ChangeReason) {
        st.holder = None;
        st.pending = None;
        let cands: Vec<Candidate> = st.online.iter().map(|(p, m)| Self::candidate(*p, m)).collect();
        match elect(&cands, Some(old)) {
            Some(n) => self.grant(st, n, reason, old),
            None => {
                let ch: Msg = pb::AuthorityChanged {
                    new_authority: 0,
                    lease_epoch: st.meta.lease_epoch,
                    reason: pb::ChangeReason::LastLeft as i32,
                    previous: old,
                }
                .into();
                self.broadcast_msg(st, &ch, None);
                self.store.event("lease_released", serde_json::json!({"previous": old, "reason": reason.as_str_name()}));
                self.save_meta(st);
            }
        }
    }

    fn begin_handover(&self, st: &mut WState, reason: pb::HandoverReason) {
        let Some(old) = st.holder else { return };
        if st.pending.is_some() {
            return;
        }
        let deadline_s = self.sh.cfg.handover_graceful_s;
        st.pending = Some(Pending { reason, deadline: Instant::now() + Duration::from_secs(deadline_s), old });
        st.deferred_preempt = None;
        if let Some(mem) = st.online.get(&old) {
            self.send_msg(
                mem,
                &pb::AuthorityHandoverBegin {
                    lease_epoch: st.meta.lease_epoch,
                    reason: reason as i32,
                    deadline_ms: (deadline_s * 1000) as u32,
                }
                .into(),
            );
        }
        self.store.event("handover_begin", serde_json::json!({"holder": old, "reason": reason.as_str_name()}));
        self.broadcast_info(st);
    }

    // ------------------------------------------------------------------ join / leave

    pub fn join(&self, req: JoinReq, ident: Ident) -> Result<Joined, pb::Reject> {
        let rej = |c: pb::RejectCode, d: &str| pb::Reject { code: c as i32, detail: d.into() };
        let h = &req.hello;
        let mut st = self.lock();
        let compat = hex::encode(&h.world_compat_hash);
        if let Some(c) = &st.meta.compat_hash_hex {
            if *c != compat {
                return Err(rej(pb::RejectCode::CompatMismatch, "world_compat_hash differs from this world"));
            }
        }
        if st.meta.locked {
            return Err(rej(pb::RejectCode::WorldLocked, "world is in maintenance"));
        }
        let players_online = |st: &WState, except: u32| {
            st.online.iter().filter(|(p, m)| !m.world_host && **p != except).count() as u32
        };
        let cfg = &self.sh.cfg;
        // Resolve identity; registration/rotation happens only after every check passed.
        let (pid, token, conn_gen, world_host, pinned) = match ident {
            Ident::Host => {
                st.host_gen = st.host_gen.wrapping_add(1);
                (WORLD_HOST_PID, None, st.host_gen, true, false)
            }
            Ident::Token(t) => {
                let mut pl = self.sh.players.lock().unwrap();
                let Some(pid) = pl.find_by_token(&t) else {
                    return Err(rej(pb::RejectCode::BadToken, "unknown player token"));
                };
                let rec = &pl.players[&pid];
                if rec.banned {
                    return Err(rej(pb::RejectCode::Banned, "banned"));
                }
                if rec.revoked {
                    return Err(rej(pb::RejectCode::BadToken, "token revoked"));
                }
                let pinned = rec.preferred_authority;
                if players_online(&st, pid) >= cfg.max_players {
                    return Err(rej(pb::RejectCode::Full, "world is full"));
                }
                let (tok, gen) = pl.rotate(pid, &h.display_name, &h.platform).unwrap();
                if let Err(e) = pl.save() {
                    tracing::error!(error = %e, "persist players.json failed");
                    return Err(rej(pb::RejectCode::RejectUnspecified, "server storage error"));
                }
                (pid, Some(tok), gen, false, pinned)
            }
            Ident::Invite(tok) => {
                if players_online(&st, 0) >= cfg.max_players {
                    return Err(rej(pb::RejectCode::Full, "world is full"));
                }
                let mut pl = self.sh.players.lock().unwrap();
                if pl.registered() >= cfg.max_registered_players as usize {
                    return Err(rej(pb::RejectCode::Full, "player registry is full"));
                }
                let mut inv = self.sh.invites.lock().unwrap();
                match inv.redeem(&tok) {
                    crate::auth::Redeem::Ok { world_id } if world_id == self.name => {}
                    _ => return Err(rej(pb::RejectCode::BadToken, "invalid or expired invite")),
                }
                let (pid, tok) = pl.register(&h.display_name, &h.platform);
                if let Err(e) = pl.save() {
                    tracing::error!(error = %e, "persist players.json failed");
                    return Err(rej(pb::RejectCode::RejectUnspecified, "server storage error"));
                }
                (pid, Some(tok), 0, false, false)
            }
        };
        if st.meta.compat_hash_hex.is_none() {
            st.meta.compat_hash_hex = Some(compat);
            self.save_meta(&mut st);
        }
        // Same player connected twice (new IP without QUIC migration, app restart): replace.
        let replaced = st.online.remove(&pid);
        if let Some(old) = &replaced {
            old.peer.close(close::REPLACED, "replaced by a new connection");
        }
        let slot = if world_host {
            cfg.max_players as u16 // reserved slot after the player slots
        } else {
            (0..cfg.max_players as u16)
                .find(|s| !st.online.values().any(|m| !m.world_host && m.slot == *s))
                .unwrap_or(0)
        };
        let mem = Member {
            world_host,
            slot,
            name: h.display_name.clone(),
            platform: h.platform.clone(),
            device_score: h.device_score,
            can_auth: h.can_be_authority,
            pinned,
            since: replaced.as_ref().map(|o| o.since).unwrap_or_else(Instant::now),
            conn_id: req.conn_id,
            conn_gen,
            peer: req.peer,
            tx: req.tx,
            ready: false,
            downed: false,
            life: LifeState::Alive,
            cell: 0,
            cell_ref: None,
            pos: None,
            leash_out_since: None,
            leash_warned: false,
            leash_frozen: false,
            rtt_ms: 0,
            app: replaced.as_ref().and_then(|o| o.app.clone()),
            equip: replaced.as_ref().and_then(|o| o.equip.clone()),
        };
        if !world_host
            && st
                .online
                .values()
                .any(|m| !m.world_host && m.life != LifeState::Alive)
        {
            st.joined_during_death = true;
        }
        let has_character = !world_host && self.store.char_current(pid).is_some();
        st.online.insert(pid, mem);
        Metrics::inc(&self.m().joins_total);
        // Welcome first, then the other members, then the delta tail.
        let welcome = pb::Welcome {
            player_id: pid,
            slot: slot as u32,
            player_token: token.map(|t| t.to_vec()).unwrap_or_default(),
            server_time_us: self.sh.now_us(),
            world: Some(self.info(&st)),
            has_character,
            proto_minor: h.proto_minor.min(coop_proto::PROTOCOL_MINOR),
        };
        {
            let me = &st.online[&pid];
            self.send_msg(me, &welcome.into());
            for (op, om) in st.online.iter().filter(|(p, _)| **p != pid) {
                self.send_msg(me, &pb::PlayerJoined { m: Some(Self::member_pb(&st, *op, om)), app: om.app.clone() }.into());
                if let Some(app) = &om.app {
                    let mut stamped = app.clone();
                    stamped.player_id = *op;
                    self.send_msg(me, &Msg::CharacterAppearance(stamped));
                }
                if let Some(equip) = &om.equip {
                    let mut stamped = equip.clone();
                    stamped.player_id = *op;
                    self.send_msg(me, &Msg::Equipment(stamped));
                }
            }
            self.send_tail(&st, me);
            if !world_host {
                for g in st.grants.pending_for(pid) {
                    self.send_msg(me, &g.into());
                }
            }
        }
        // Lease.
        let new_c = Self::candidate(pid, &st.online[&pid]);
        match st.holder {
            None => {
                let cands: Vec<Candidate> = st.online.iter().map(|(p, m)| Self::candidate(*p, m)).collect();
                if let Some(n) = elect(&cands, None) {
                    self.grant(&mut st, n, pb::ChangeReason::FirstJoin, 0);
                }
            }
            Some(h) if h == pid => {
                // Reconnected holder keeps its lease; re-send the grant on the new connection.
                let me = &st.online[&pid];
                self.send_msg(
                    me,
                    &pb::AuthorityGrant { lease_epoch: st.meta.lease_epoch, last_delta_seq: st.delta_seq, load_snapshot_first: false }
                        .into(),
                );
            }
            Some(h) => {
                let hc = Self::candidate(h, &st.online[&h]);
                if st.pending.is_none() && should_preempt(&hc, &new_c) {
                    let reason = if world_host { pb::HandoverReason::WorldHostOnline } else { pb::HandoverReason::BetterDevice };
                    if st.scene_busy {
                        st.deferred_preempt = Some((pid, Instant::now()));
                    } else {
                        self.begin_handover(&mut st, reason);
                    }
                }
            }
        }
        let joined: Msg = pb::PlayerJoined { m: Some(Self::member_pb(&st, pid, &st.online[&pid])), app: None }.into();
        self.broadcast_msg(&st, &joined, Some(pid));
        self.broadcast_info(&st);
        if !world_host && replaced.is_none() {
            self.send_system_chat(&mut st, format!("[system] {} joined the world", h.display_name));
        }
        self.m().members_online.store(st.online.len() as u64, std::sync::atomic::Ordering::Relaxed);
        self.store.event(
            "join",
            serde_json::json!({"player": pid, "slot": slot, "platform": welcome_platform(&st, pid), "world_host": world_host}),
        );
        Ok(Joined { player_id: pid, slot, conn_gen, world_host })
    }

    fn send_tail(&self, st: &WState, me: &Member) {
        let from = st.meta.current().map(|s| s.covers_delta_seq).unwrap_or(0) + 1;
        let mut batch = Vec::new();
        let mut bytes = 0usize;
        let n = st.tail.len();
        for (i, e) in st.tail.iter().enumerate() {
            bytes += e.payload.len() + 48;
            batch.push(e.clone());
            if bytes >= TAIL_BATCH_BYTES || i + 1 == n {
                let first = batch.first().map(|e| e.delta_seq).unwrap_or(from);
                let m: Msg = pb::DeltaTail { from_seq: first, deltas: std::mem::take(&mut batch), last: i + 1 == n }.into();
                self.send_msg(me, &m);
                bytes = 0;
            }
        }
        if n == 0 {
            self.send_msg(me, &pb::DeltaTail { from_seq: from, deltas: vec![], last: true }.into());
        }
    }

    /// A connection ended. Ignored if the player has reconnected on a newer connection.
    pub fn disconnect(&self, pid: u32, conn_id: u64, reason: pb::LeftReason) {
        let mut st = self.lock();
        match st.online.get(&pid) {
            Some(m) if m.conn_id == conn_id => {}
            _ => return,
        }
        let removed = st.online.remove(&pid).unwrap();
        let left_name = removed.name;
        let left_wh = removed.world_host;
        Metrics::inc(&self.m().disconnects_total);
        // Cancel any active revives this player was channeling.
        self.cancel_revives_by(&mut st, pid);
        for k in st.leases.release_all(pid) {
            let m: Msg = pb::ContainerClose { container: Some(pb::FormRef { plugin_index: k.0, form_id: k.1 }), revision: 0, by_player: pid }.into();
            self.broadcast_msg(&st, &m, None);
        }
        for (sid, npc_ref, speaker_pid, rem_listeners) in st.dialogue_locks.remove_listener_from_all(pid) {
            let toggle: Msg = pb::DialogueListenToggle {
                session_id: sid,
                npc_ref,
                player_id: pid,
                listening: false,
            }
            .into();
            let mut targets = rem_listeners;
            targets.push(speaker_pid);
            self.send_to_pids(&st, &targets, &toggle);
        }
        for (k, sess) in st.dialogue_locks.release_all_with_sessions(pid) {
            let m: Msg = pb::DialogueLockRelease { npc_ref: Some(pb::FormRef { plugin_index: k.0, form_id: k.1 }) }.into();
            self.broadcast_msg(&st, &m, None);
            if let Some(s) = sess {
                self.broadcast_msg(&st, &s.end_msg().into(), None);
            }
        }
        let left: Msg = pb::PlayerLeft { player_id: pid, reason: reason as i32 }.into();
        self.broadcast_msg(&st, &left, None);
        if !left_wh && !st.online.is_empty() {
            self.send_system_chat(&mut st, format!("[system] {left_name} left the world"));
        }
        if st.deferred_preempt.map(|d| d.0) == Some(pid) {
            st.deferred_preempt = None;
        }
        if st.holder == Some(pid) {
            let r = if st.pending.is_some() && reason == pb::LeftReason::Quit {
                pb::ChangeReason::Graceful
            } else {
                pb::ChangeReason::Crash
            };
            self.move_lease(&mut st, pid, r);
        } else if let Some(p) = &st.pending {
            let _ = p;
        }
        if st.online.is_empty() {
            st.holder = None;
            st.pending = None;
            st.joined_during_death = false;
            self.save_meta(&mut st);
            self.store.event("dormant", serde_json::json!({}));
        } else {
            self.check_party_wipe(&mut st);
        }
        self.broadcast_info(&st);
        self.m().members_online.store(st.online.len() as u64, std::sync::atomic::Ordering::Relaxed);
        self.store.event("leave", serde_json::json!({"player": pid, "reason": reason.as_str_name()}));
    }

    // ------------------------------------------------------------------ control channel

    pub fn on_control(&self, pid: u32, conn_id: u64, env: &pb::Envelope, msg: Msg) -> Result<(), Fault> {
        let mut st = self.lock();
        let Some(me) = st.online.get(&pid) else { return Ok(()) };
        if me.conn_id != conn_id {
            return Ok(());
        }
        let is_holder = st.holder == Some(pid);
        match msg {
            Msg::JoinReady(_) => {
                if let Some(m) = st.online.get_mut(&pid) {
                    m.ready = true;
                }
                self.broadcast_info(&st);
            }
            Msg::Leave(l) => {
                if is_holder {
                    let r = if l.reason == pb::LeaveReason::LeaveBackground as i32 {
                        pb::HandoverReason::Background
                    } else {
                        pb::HandoverReason::Leaving
                    };
                    self.begin_handover(&mut st, r);
                } else {
                    me.peer.close(close::NORMAL, "bye");
                }
            }
            Msg::Kick(k) => {
                if !(is_holder || me.world_host) {
                    return Err(Fault::Strike(5.0, "kick from a non-authority"));
                }
                if k.player_id == pid || k.player_id >= WORLD_HOST_PID {
                    return Err(Fault::Strike(1.0, "bad kick target"));
                }
                if let Some(t) = st.online.get(&k.player_id) {
                    t.peer.close(close::KICK, "kicked by the authority");
                    Metrics::inc(&self.m().kicks_total);
                }
            }
            Msg::AuthorityReleased(r) => {
                if !is_holder || r.lease_epoch != st.meta.lease_epoch {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::StaleEpoch, "not the lease holder", MsgType::AuthorityReleased as u32);
                    return Ok(());
                }
                self.store.event(
                    "authority_released",
                    serde_json::json!({"player": pid, "epoch": r.lease_epoch, "final_delta_seq": r.final_delta_seq, "checkpoint_rev": r.checkpoint_rev}),
                );
                self.move_lease(&mut st, pid, pb::ChangeReason::Graceful);
                self.broadcast_info(&st);
            }
            Msg::SceneBusy(s) => {
                if is_holder {
                    st.scene_busy = s.active;
                }
            }
            Msg::SnapshotRequest(r) => self.snapshot_request(&st, pid, r),
            Msg::SnapshotUploadBegin(b) => self.snapshot_begin(&mut st, pid, env, b),
            Msg::SnapshotBad(b) => {
                if let Some(s) = st.meta.snapshots.iter_mut().find(|s| s.rev == b.rev) {
                    s.bad = true;
                    self.store.event("snapshot_bad", serde_json::json!({"rev": b.rev, "by": pid, "detail": b.detail}));
                    self.save_meta(&mut st);
                    self.broadcast_info(&st);
                }
            }
            Msg::CharacterDownload(_) => self.character_download(&st, pid),
            Msg::RequestJoin(_) => {
                self.notice(&st.online[&pid], pb::NoticeCode::Unsupported, "RequestJoin is client-internal in phase 1", 0)
            }
            _ => return Err(Fault::Strike(5.0, "message not allowed on the control stream")),
        }
        Ok(())
    }

    // ------------------------------------------------------------------ world / chat channel

    pub fn on_world(&self, pid: u32, conn_id: u64, env: &pb::Envelope, mut msg: Msg) -> Result<(), Fault> {
        let mut st = self.lock();
        let Some(me) = st.online.get(&pid) else { return Ok(()) };
        if me.conn_id != conn_id {
            return Ok(());
        }
        let conn_gen = me.conn_gen;
        let sender = Sender {
            player_id: pid,
            is_holder: st.holder == Some(pid),
            epoch_ok: env.lease_epoch == st.meta.lease_epoch,
        };
        let route = match authorize(&mut msg, &sender) {
            Ok(r) => r,
            Err(Deny::NotAuthority) => {
                Metrics::inc(&self.m().authority_rejects);
                self.notice(me, pb::NoticeCode::StaleEpoch, "not the lease holder or stale lease epoch", env.r#type);
                return Ok(());
            }
            Err(Deny::Unsupported) => {
                self.notice(me, pb::NoticeCode::Unsupported, "unsupported", env.r#type);
                return Ok(());
            }
            Err(Deny::Violation(why)) => {
                Metrics::inc(&self.m().authority_rejects);
                self.notice(me, pb::NoticeCode::RejectedMessage, why, env.r#type);
                return Err(Fault::Strike(5.0, why));
            }
        };
        // Cache what late joiners need about players and track cell/pos for soft-leash & group offers.
        let mut lead_load_door: Option<pb::CellChange> = None;
        match &msg {
            Msg::CharacterAppearance(a) => {
                st.online.get_mut(&pid).unwrap().app = Some(a.clone());
            }
            Msg::Equipment(e) => {
                st.online.get_mut(&pid).unwrap().equip = Some(e.clone());
            }
            Msg::CellChange(c) => {
                let m = st.online.get_mut(&pid).unwrap();
                m.cell_ref = c.cell_or_ws;
                m.cell = c.cell_or_ws.as_ref().map(|f| f.form_id).unwrap_or(0);
                if let Some(p) = &c.pos {
                    m.pos = Some([p.x, p.y, p.z]);
                }
                if c.via_load_door && Some(pid) == Self::region_lead(&st) {
                    lead_load_door = Some(c.clone());
                }
            }
            _ => {}
        }
        let mut out = pb::Envelope {
            r#type: env.r#type,
            seq: env.seq,
            server_time_us: self.sh.now_us(),
            lease_epoch: env.lease_epoch,
            payload: Vec::new(),
            sender_player_id: pid,
            sender_conn_gen: conn_gen,
            delta_seq: 0,
        };
        match route {
            Route::Broadcast => {
                out.payload = msg.encode_payload();
                self.fanout(&st, &out, Some(pid));
                if let Some(cc) = lead_load_door {
                    let offer: Msg = pb::JoinGroupOffer {
                        lead_player_id: pid,
                        target_cell: cc.cell_or_ws,
                        target_pos: cc.pos,
                        door_ref: cc.door_ref,
                    }
                    .into();
                    let env_offer = env_of(&offer, self.sh.now_us());
                    for (&op, om) in &st.online {
                        if op != pid && !om.world_host {
                            self.send(om, wrap(MsgType::JoinGroupOffer, env_offer.clone()));
                        }
                    }
                    self.store.event(
                        "join_group_offer",
                        serde_json::json!({
                            "lead": pid,
                            "cell": cc.cell_or_ws.as_ref().map(|f| f.form_id).unwrap_or(0),
                            "door": cc.door_ref.as_ref().map(|f| f.form_id).unwrap_or(0),
                        }),
                    );
                }
            }
            Route::Delta => {
                if st.tail.len() >= self.sh.cfg.max_delta_tail {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::Conflict, "delta tail full: upload a snapshot", env.r#type);
                    return Ok(());
                }
                st.delta_seq += 1;
                out.delta_seq = st.delta_seq;
                if let Msg::QuestStage(q) = &mut msg {
                    q.delta_seq = out.delta_seq;
                }
                if let Msg::ContainerDelta(c) = &msg {
                    st.leases.touch(key(&c.container), c.by_player, Instant::now());
                }
                out.payload = msg.encode_payload();
                if let Err(e) = self.store.append_delta(st.delta_file_from, &out) {
                    // Not accepted: roll back the sequence; the authority may retry.
                    st.delta_seq -= 1;
                    tracing::error!(world = %self.name, error = %e, "delta append failed");
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "server storage error", env.r#type);
                    return Ok(());
                }
                Metrics::inc(&self.m().deltas_stored);
                st.tail.push_back(out.clone());
                // Echo to the authority too: it learns the delta_seq of its mutation (ack),
                // which it needs for covers_delta_seq / final_delta_seq.
                self.fanout(&st, &out, None);
            }
            Route::ToAuthority => {
                out.payload = msg.encode_payload();
                match st.holder.and_then(|h| st.online.get(&h)) {
                    Some(h) => self.send(h, wrap(MsgType::try_from(env.r#type as i32).unwrap(), out)),
                    None => {
                        let me = &st.online[&pid];
                        self.notice(me, pb::NoticeCode::NotFound, "no authority online", env.r#type)
                    }
                }
            }
            Route::ToPlayer(v) => {
                let is_player_hit = matches!(msg, Msg::PlayerHit(_));
                out.payload = msg.encode_payload();
                if let Some(t) = st.online.get(&v) {
                    self.send(t, wrap(MsgType::try_from(env.r#type as i32).unwrap(), out));
                }
                if is_player_hit {
                    // Damage interrupts an active revive channel (COOP-PLAN §6.7).
                    self.cancel_revives_by(&mut st, v);
                }
            }
            Route::ContainerOpen => {
                let Msg::ContainerOpenRequest(req) = &msg else { unreachable!() };
                let k = key(&req.container);
                let idle = Duration::from_secs(self.sh.cfg.container_lease_idle_s);
                let res = st.leases.open(k, pid, Instant::now(), idle);
                let holder = st.holder;
                let me = &st.online[&pid];
                match res {
                    Open::HeldBy(h) => self.send_msg(
                        me,
                        &pb::ContainerLease { container: req.container, holder: h, granted: false, revision: 0, contents: vec![], requester: pid }
                            .into(),
                    ),
                    Open::Granted if holder == Some(pid) => {
                        // The authority opens a container itself: it knows the contents.
                        let m: Msg = pb::ContainerLease { container: req.container, holder: pid, granted: true, revision: 0, contents: vec![], requester: pid }.into();
                        self.broadcast_msg(&st, &m, None);
                    }
                    Open::Granted => match holder.and_then(|h| st.online.get(&h)) {
                        // The authority fills in the contents and broadcasts the ContainerLease.
                        Some(h) => {
                            out.payload = msg.encode_payload();
                            self.send(h, wrap(MsgType::ContainerOpenRequest, out));
                        }
                        None => {
                            st.leases.close(k, pid);
                            let me = &st.online[&pid];
                            self.notice(me, pb::NoticeCode::NotFound, "no authority online", env.r#type);
                        }
                    },
                }
            }
            Route::ContainerClose => {
                let Msg::ContainerClose(c) = &msg else { unreachable!() };
                if st.leases.close(key(&c.container), pid) {
                    out.payload = msg.encode_payload();
                    self.fanout(&st, &out, Some(pid));
                }
            }
            Route::ContainerDeltaGuest => {
                let Msg::ContainerDelta(c) = &msg else { unreachable!() };
                if st.leases.touch(key(&c.container), pid, Instant::now()) {
                    out.payload = msg.encode_payload();
                    if let Some(h) = st.holder.and_then(|h| st.online.get(&h)) {
                        self.send(h, wrap(MsgType::ContainerDelta, out));
                    }
                } else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "no container lease", env.r#type);
                }
            }
            Route::ItemGrant => {
                let Msg::ItemGrant(g) = msg else { unreachable!() };
                let target = g.target_player_id;
                if target == 0 || target >= WORLD_HOST_PID {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "invalid item grant target", env.r#type);
                    return Ok(());
                }
                let mut next_id = st.meta.next_grant_id;
                match st.grants.enqueue(target, g, &mut next_id) {
                    Ok(EnqueueResult::Enqueued(stored)) => {
                        st.meta.next_grant_id = next_id;
                        self.save_meta(&mut st);
                        Metrics::inc(&self.m().grants_enqueued);
                        self.store.event(
                            "item_grant_enqueued",
                            serde_json::json!({
                                "grant_id": stored.grant_id,
                                "target": target,
                                "by": pid,
                                "form_id": stored.item.as_ref().map(|f| f.form_id).unwrap_or(0),
                                "count": stored.count,
                            }),
                        );
                        if let Some(t) = st.online.get(&target) {
                            self.send_msg(t, &stored.into());
                        }
                    }
                    Ok(EnqueueResult::DuplicatePending(existing)) => {
                        if let Some(t) = st.online.get(&target) {
                            self.send_msg(t, &existing.into());
                        }
                    }
                    Ok(EnqueueResult::AlreadyAcked) => {}
                    Err(e) => {
                        tracing::warn!(world = %self.name, target, error = %e, "item grant enqueue failed");
                        let me = &st.online[&pid];
                        self.notice(me, pb::NoticeCode::Conflict, "pending grant queue full or error", env.r#type);
                    }
                }
            }
            Route::ItemGrantAck => {
                let Msg::ItemGrantAck(a) = msg else { unreachable!() };
                match st.grants.ack(pid, a.grant_id) {
                    Ok(true) => {
                        Metrics::inc(&self.m().grants_acked);
                        self.store.event("item_grant_acked", serde_json::json!({"grant_id": a.grant_id, "player": pid}));
                    }
                    Ok(false) => {}
                    Err(e) => {
                        tracing::error!(world = %self.name, player = pid, grant_id = a.grant_id, error = %e, "item grant ack persist failed");
                    }
                }
            }
            Route::PlayerDowned => {
                let Msg::PlayerDowned(mut d) = msg else { unreachable!() };
                let target_pid = d.player_id;
                let Some(t) = st.online.get(&target_pid) else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::NotFound, "target player not online", env.r#type);
                    return Ok(());
                };
                if t.world_host {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "world-host cannot be downed", env.r#type);
                    return Ok(());
                }
                if t.life != LifeState::Alive {
                    // Already downed or out: idempotent ignore so duplicate events do not reset timers.
                    return Ok(());
                }
                let tname = t.name.clone();
                // Going down interrupts any revive this player was performing.
                self.cancel_revives_by(&mut st, target_pid);
                let death_mode = st.meta.settings.death_mode;
                let policy_ms = st.meta.settings.bleedout_s.saturating_mul(1000);
                let now = Instant::now();
                match death_mode {
                    DeathMode::VanillaRespawn => {
                        d.bleedout_ms = 0;
                        {
                            let t = st.online.get_mut(&target_pid).unwrap();
                            t.life = LifeState::Out;
                            t.downed = false;
                        }
                        out.payload = Msg::PlayerDowned(d).encode_payload();
                        self.fanout(&st, &out, None);
                        let pout: Msg = pb::PlayerOut {
                            player_id: target_pid,
                            reason: pb::OutReason::BleedoutExpired as i32,
                        }
                        .into();
                        self.broadcast_msg(&st, &pout, None);
                        self.send_system_chat(&mut st, format!("[system] {tname} fell"));
                        self.store.event("player_downed", serde_json::json!({"player": target_pid, "mode": "vanilla_respawn"}));
                        if !self.check_party_wipe(&mut st) {
                            self.broadcast_info(&st);
                        }
                    }
                    DeathMode::Revive => {
                        let effective_ms = if d.bleedout_ms == 0 {
                            policy_ms
                        } else {
                            d.bleedout_ms.clamp(1_000, policy_ms)
                        };
                        d.bleedout_ms = effective_ms;
                        {
                            let t = st.online.get_mut(&target_pid).unwrap();
                            t.life = LifeState::Downed {
                                since: now,
                                deadline: now + Duration::from_millis(effective_ms as u64),
                                reviver: None,
                            };
                            t.downed = true;
                        }
                        out.payload = Msg::PlayerDowned(d).encode_payload();
                        self.fanout(&st, &out, None);
                        self.send_system_chat(
                            &mut st,
                            format!("[system] {tname} is downed ({}s bleedout)", effective_ms.div_ceil(1000)),
                        );
                        self.store.event(
                            "player_downed",
                            serde_json::json!({"player": target_pid, "bleedout_ms": effective_ms}),
                        );
                        if !self.check_party_wipe(&mut st) {
                            self.broadcast_info(&st);
                        }
                    }
                }
            }
            Route::ReviveStart => {
                let Msg::ReviveStart(rs) = msg else { unreachable!() };
                let reviver_pid = rs.reviver;
                let target_pid = rs.target;
                let reviver_ok = st
                    .online
                    .get(&reviver_pid)
                    .map(|m| !m.world_host && m.life == LifeState::Alive)
                    .unwrap_or(false);
                if !reviver_ok || target_pid == reviver_pid {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "reviver must be alive and not self", env.r#type);
                    return Ok(());
                }
                // Prevent a single reviver from reviving two targets concurrently.
                if st.online.values().any(|m| {
                    matches!(m.life, LifeState::Downed { reviver: Some(r), .. } if r == reviver_pid)
                }) {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::Conflict, "reviver is already reviving another player", env.r#type);
                    return Ok(());
                }
                let Some(target) = st.online.get_mut(&target_pid) else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::NotFound, "revive target not online", env.r#type);
                    return Ok(());
                };
                if target.world_host {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "cannot revive world-host", env.r#type);
                    return Ok(());
                }
                match target.life {
                    LifeState::Downed { reviver: None, since, deadline } => {
                        target.life = LifeState::Downed { since, deadline, reviver: Some(reviver_pid) };
                        out.payload = Msg::ReviveStart(rs).encode_payload();
                        self.fanout(&st, &out, None);
                    }
                    LifeState::Downed { reviver: Some(_), .. } => {
                        let me = &st.online[&pid];
                        self.notice(me, pb::NoticeCode::Conflict, "target is already being revived", env.r#type);
                    }
                    _ => {
                        let me = &st.online[&pid];
                        self.notice(me, pb::NoticeCode::RejectedMessage, "target is not downed", env.r#type);
                    }
                }
            }
            Route::ReviveCancel => {
                let Msg::ReviveCancel(rc) = msg else { unreachable!() };
                let reviver_pid = rc.reviver;
                let target_pid = rc.target;
                let matched = match st.online.get_mut(&target_pid) {
                    Some(t) => match t.life {
                        LifeState::Downed { reviver: Some(r), since, deadline } if r == reviver_pid => {
                            t.life = LifeState::Downed { since, deadline, reviver: None };
                            true
                        }
                        _ => false,
                    },
                    None => false,
                };
                if matched {
                    out.payload = Msg::ReviveCancel(rc).encode_payload();
                    self.fanout(&st, &out, None);
                } else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "not actively reviving target", env.r#type);
                }
            }
            Route::ReviveDone => {
                let Msg::ReviveDone(mut rd) = msg else { unreachable!() };
                let target_pid = rd.target;
                let active_reviver = match st.online.get(&target_pid) {
                    Some(t) if !t.world_host => match t.life {
                        LifeState::Downed { reviver: Some(r), .. } => r,
                        _ => {
                            let me = &st.online[&pid];
                            self.notice(me, pb::NoticeCode::RejectedMessage, "no active revive for target", env.r#type);
                            return Ok(());
                        }
                    },
                    _ => {
                        let me = &st.online[&pid];
                        self.notice(me, pb::NoticeCode::NotFound, "revive target not online", env.r#type);
                        return Ok(());
                    }
                };
                if pid != active_reviver && pid != target_pid {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "not the active reviver or target", env.r#type);
                    return Ok(());
                }
                if rd.reviver != 0 && rd.reviver != active_reviver {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "reviver mismatch", env.r#type);
                    return Ok(());
                }
                let reviver_alive = st
                    .online
                    .get(&active_reviver)
                    .map(|m| !m.world_host && m.life == LifeState::Alive)
                    .unwrap_or(false);
                if !reviver_alive {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "reviver is no longer alive", env.r#type);
                    return Ok(());
                }
                rd.reviver = active_reviver;
                let rname = st.online[&active_reviver].name.clone();
                let tname = {
                    let t = st.online.get_mut(&target_pid).unwrap();
                    t.life = LifeState::Alive;
                    t.downed = false;
                    t.name.clone()
                };
                if st.online.values().all(|m| m.world_host || m.life == LifeState::Alive) {
                    st.joined_during_death = false;
                }
                out.payload = Msg::ReviveDone(rd).encode_payload();
                self.fanout(&st, &out, None);
                self.broadcast_info(&st);
                self.send_system_chat(&mut st, format!("[system] {tname} was revived by {rname}"));
                self.store.event(
                    "player_revived",
                    serde_json::json!({"target": target_pid, "reviver": active_reviver}),
                );
            }
            Route::PlayerOut => {
                let Msg::PlayerOut(po) = msg else { unreachable!() };
                let target_pid = po.player_id;
                let Some(t) = st.online.get(&target_pid) else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::NotFound, "target player not online", env.r#type);
                    return Ok(());
                };
                if t.world_host {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "world-host cannot be out", env.r#type);
                    return Ok(());
                }
                match t.life {
                    LifeState::Downed { reviver, .. } => {
                        if let Some(r) = reviver {
                            let cancel: Msg = pb::ReviveCancel { reviver: r, target: target_pid }.into();
                            self.broadcast_msg(&st, &cancel, None);
                        }
                        self.cancel_revives_by(&mut st, target_pid);
                        {
                            let t = st.online.get_mut(&target_pid).unwrap();
                            t.life = LifeState::Out;
                            t.downed = false;
                        }
                        out.payload = Msg::PlayerOut(po).encode_payload();
                        self.fanout(&st, &out, None);
                        self.store.event("player_out", serde_json::json!({"player": target_pid}));
                        if !self.check_party_wipe(&mut st) {
                            self.broadcast_info(&st);
                        }
                    }
                    LifeState::Out => {
                        // Already out: idempotent ignore.
                    }
                    LifeState::Alive => {
                        // Benign race after PartyWipe reset or invalid PlayerOut while alive: ignore cleanly.
                        let me = &st.online[&pid];
                        self.notice(me, pb::NoticeCode::RejectedMessage, "player is not downed", env.r#type);
                    }
                }
            }
            Route::DialogueLockRequest => {
                let Msg::DialogueLockRequest(req) = &msg else { unreachable!() };
                let k = key(&req.npc_ref);
                let idle = Duration::from_secs(self.sh.cfg.dialogue_lock_idle_s);
                let res = st.dialogue_locks.acquire(k, pid, Instant::now(), idle);
                match res {
                    LockOutcome::Granted => {
                        Metrics::inc(&self.m().dialogue_locks_granted);
                        let m: Msg = pb::DialogueLockGrant {
                            npc_ref: req.npc_ref,
                            player_id: pid,
                            granted: true,
                        }
                        .into();
                        self.broadcast_msg(&st, &m, None);
                        // Auto-create a BG3 session for this lock so late listeners can enroll immediately.
                        st.dialogue_locks.ensure_session(k, req.npc_ref, pid, None, None);
                    }
                    LockOutcome::HeldBy(holder) => {
                        let is_wh = st.online[&pid].world_host;
                        let m: Msg = pb::DialogueLockGrant {
                            npc_ref: req.npc_ref,
                            player_id: holder,
                            granted: false,
                        }
                        .into();
                        self.send_msg(&st.online[&pid], &m);
                        // BG3 UX: trying to talk to an NPC already in dialogue automatically enrolls
                        // the requester as a listener with immediate catch-up state!
                        if !is_wh && pid != holder {
                            let sid = st
                                .dialogue_locks
                                .ensure_session(k, req.npc_ref, holder, None, None)
                                .session_id;
                            if let Ok(newly_added) = st.dialogue_locks.enroll_listener(sid, pid) {
                                let (catchup, npc_ref, speaker_pid, others, bg3_started): (Vec<Msg>, Option<pb::FormRef>, u32, Vec<u32>, bool) = {
                                    let sess = st.dialogue_locks.session_by_id(sid).unwrap();
                                    let others = sess
                                        .listeners
                                        .iter()
                                        .copied()
                                        .filter(|&p| p != pid)
                                        .collect();
                                    (sess.catchup_msgs(), sess.npc_ref, sess.speaker_player_id, others, sess.bg3_started)
                                };
                                if let Some(me) = st.online.get(&pid) {
                                    for cm in &catchup {
                                        self.send_msg(me, cm);
                                    }
                                }
                                if newly_added && bg3_started {
                                    let toggle: Msg = pb::DialogueListenToggle {
                                        session_id: sid,
                                        npc_ref,
                                        player_id: pid,
                                        listening: true,
                                    }
                                    .into();
                                    let mut notify = others;
                                    notify.push(speaker_pid);
                                    self.send_to_pids(&st, &notify, &toggle);
                                }
                            }
                        }
                    }
                }
            }
            Route::DialogueLockRelease => {
                let Msg::DialogueLockRelease(rel) = &msg else { unreachable!() };
                let (released, sess) = st.dialogue_locks.release_with_session(key(&rel.npc_ref), pid);
                if released {
                    out.payload = msg.encode_payload();
                    self.fanout(&st, &out, Some(pid));
                    if let Some(s) = sess {
                        self.broadcast_msg(&st, &s.end_msg().into(), None);
                    }
                }
            }
            Route::DialogueLockGrant => {
                let Msg::DialogueLockGrant(g) = &msg else { unreachable!() };
                let k = key(&g.npc_ref);
                let idle = Duration::from_secs(self.sh.cfg.dialogue_lock_idle_s);
                if g.granted {
                    match st.dialogue_locks.acquire(k, g.player_id, Instant::now(), idle) {
                        LockOutcome::Granted => {
                            Metrics::inc(&self.m().dialogue_locks_granted);
                            st.dialogue_locks.ensure_session(k, g.npc_ref, g.player_id, None, None);
                            out.payload = msg.encode_payload();
                            self.fanout(&st, &out, None);
                        }
                        LockOutcome::HeldBy(holder) => {
                            let me = &st.online[&pid];
                            self.notice(
                                me,
                                pb::NoticeCode::Conflict,
                                &format!("dialogue lock held by player {holder}"),
                                env.r#type,
                            );
                        }
                    }
                } else {
                    out.payload = msg.encode_payload();
                    self.fanout(&st, &out, None);
                }
            }
            Route::DialogueTopic => {
                let Msg::DialogueTopic(dt) = &msg else { unreachable!() };
                let k = key(&dt.npc_ref);
                let idle = Duration::from_secs(self.sh.cfg.dialogue_lock_idle_s);
                if st.dialogue_locks.touch(k, pid, Instant::now(), idle) {
                    out.payload = msg.encode_payload();
                    self.fanout(&st, &out, Some(pid));
                } else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "no dialogue lock", env.r#type);
                }
            }
            Route::DialogueSessionStart => {
                let Msg::DialogueSessionStart(start) = msg else { unreachable!() };
                let k = key(&start.npc_ref);
                if k == (0, 0) {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "missing npc_ref", env.r#type);
                    return Ok(());
                }
                let idle = Duration::from_secs(self.sh.cfg.dialogue_lock_idle_s);
                let prev_holder = st.dialogue_locks.holder(k);
                match st.dialogue_locks.acquire(k, pid, Instant::now(), idle) {
                    LockOutcome::HeldBy(_) => {
                        let me = &st.online[&pid];
                        self.notice(me, pb::NoticeCode::RejectedMessage, "npc dialogue locked by another player", env.r#type);
                        return Ok(());
                    }
                    LockOutcome::Granted => {
                        if prev_holder != Some(pid) {
                            Metrics::inc(&self.m().dialogue_locks_granted);
                            let grant: Msg = pb::DialogueLockGrant {
                                npc_ref: start.npc_ref,
                                player_id: pid,
                                granted: true,
                            }
                            .into();
                            self.broadcast_msg(&st, &grant, None);
                        }
                    }
                }
                let mut auto_listeners: Vec<u32> = Vec::new();
                if start.auto_listen_nearby {
                    if let Some(speaker_mem) = st.online.get(&pid) {
                        for (&op, om) in &st.online {
                            if op != pid && !om.world_host && Self::is_nearby_for_dialogue(speaker_mem, om) {
                                auto_listeners.push(op);
                            }
                        }
                    }
                }
                for &lp in &start.listener_player_ids {
                    if lp != pid
                        && st.online.get(&lp).map(|m| !m.world_host).unwrap_or(false)
                        && !auto_listeners.contains(&lp)
                    {
                        auto_listeners.push(lp);
                    }
                }
                let sid = {
                    let s = st.dialogue_locks.ensure_session(
                        k,
                        start.npc_ref,
                        pid,
                        Some(start.npc_name),
                        Some(start.auto_listen_nearby),
                    );
                    s.bg3_started = true;
                    s.session_id
                };
                for lp in auto_listeners {
                    let _ = st.dialogue_locks.enroll_listener(sid, lp);
                }
                let start_msg: Msg = st.dialogue_locks.session_by_id(sid).unwrap().start_msg().into();
                Metrics::inc(&self.m().bg3_dialogue_sessions_started);
                // Broadcast to speaker, enrolled listeners, and other online players (HUD eavesdrop prompt).
                self.broadcast_msg(&st, &start_msg, None);
            }
            Route::DialogueLine => {
                let Msg::DialogueLine(mut line) = msg else { unreachable!() };
                let Some(sid) = st.dialogue_locks.resolve_session_id(line.session_id, &line.npc_ref) else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "no active dialogue session", env.r#type);
                    return Ok(());
                };
                let (speaker, npc_key, npc_ref) = {
                    let s = st.dialogue_locks.session_by_id(sid).unwrap();
                    (s.speaker_player_id, s.npc_key, s.npc_ref)
                };
                if speaker != pid {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "only active dialogue speaker may send DialogueLine", env.r#type);
                    return Ok(());
                }
                let idle = Duration::from_secs(self.sh.cfg.dialogue_lock_idle_s);
                if !st.dialogue_locks.touch(npc_key, pid, Instant::now(), idle) {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "dialogue lock expired", env.r#type);
                    return Ok(());
                }
                line.session_id = sid;
                line.npc_ref = npc_ref;
                line.speaker_player_id = pid;
                let listeners: Vec<u32> = {
                    let s = st.dialogue_locks.session_by_id_mut(sid).unwrap();
                    s.last_line = Some(line.clone());
                    s.listeners.iter().copied().collect()
                };
                Metrics::inc(&self.m().bg3_dialogue_lines_relayed);
                self.send_to_pids(&st, &listeners, &line.into());
            }
            Route::DialogueChoices => {
                let Msg::DialogueChoices(mut ch) = msg else { unreachable!() };
                let Some(sid) = st.dialogue_locks.resolve_session_id(ch.session_id, &ch.npc_ref) else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "no active dialogue session", env.r#type);
                    return Ok(());
                };
                let (speaker, npc_key, npc_ref) = {
                    let s = st.dialogue_locks.session_by_id(sid).unwrap();
                    (s.speaker_player_id, s.npc_key, s.npc_ref)
                };
                if speaker != pid {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "only active dialogue speaker may send DialogueChoices", env.r#type);
                    return Ok(());
                }
                let idle = Duration::from_secs(self.sh.cfg.dialogue_lock_idle_s);
                if !st.dialogue_locks.touch(npc_key, pid, Instant::now(), idle) {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "dialogue lock expired", env.r#type);
                    return Ok(());
                }
                ch.session_id = sid;
                ch.npc_ref = npc_ref;
                let listeners: Vec<u32> = {
                    let s = st.dialogue_locks.session_by_id_mut(sid).unwrap();
                    s.active_choices = ch.choices.clone();
                    s.votes.clear();
                    s.listeners.iter().copied().collect()
                };
                self.send_to_pids(&st, &listeners, &ch.into());
            }
            Route::DialogueVote => {
                let Msg::DialogueVote(mut vote) = msg else { unreachable!() };
                let Some(sid) = st.dialogue_locks.resolve_session_id(vote.session_id, &None) else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "no active dialogue session", env.r#type);
                    return Ok(());
                };
                let valid = {
                    let s = st.dialogue_locks.session_by_id(sid).unwrap();
                    if pid == s.speaker_player_id || !s.listeners.contains(&pid) {
                        Err("only enrolled dialogue listeners may vote")
                    } else if !s.validate_vote(&vote.topic_form, &vote.topic_info_form) {
                        Err("vote does not match active choices")
                    } else {
                        Ok(())
                    }
                };
                if let Err(why) = valid {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, why, env.r#type);
                    return Ok(());
                }
                vote.session_id = sid;
                vote.voter_player_id = pid;
                let recipients: Vec<u32> = {
                    let s = st.dialogue_locks.session_by_id_mut(sid).unwrap();
                    s.votes.insert(
                        pid,
                        (
                            vote.topic_form.unwrap_or_default(),
                            vote.topic_info_form.unwrap_or_default(),
                        ),
                    );
                    let mut r: Vec<u32> = s.listeners.iter().copied().collect();
                    r.push(s.speaker_player_id);
                    r
                };
                Metrics::inc(&self.m().bg3_dialogue_votes_cast);
                self.send_to_pids(&st, &recipients, &vote.into());
            }
            Route::DialogueChoicePicked => {
                let Msg::DialogueChoicePicked(mut picked) = msg else { unreachable!() };
                let Some(sid) = st.dialogue_locks.resolve_session_id(picked.session_id, &None) else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "no active dialogue session", env.r#type);
                    return Ok(());
                };
                let (speaker, npc_key) = {
                    let s = st.dialogue_locks.session_by_id(sid).unwrap();
                    (s.speaker_player_id, s.npc_key)
                };
                if speaker != pid {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "only active dialogue speaker may pick choice", env.r#type);
                    return Ok(());
                }
                let idle = Duration::from_secs(self.sh.cfg.dialogue_lock_idle_s);
                if !st.dialogue_locks.touch(npc_key, pid, Instant::now(), idle) {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "dialogue lock expired", env.r#type);
                    return Ok(());
                }
                picked.session_id = sid;
                picked.speaker_player_id = pid;
                let listeners: Vec<u32> = {
                    let s = st.dialogue_locks.session_by_id_mut(sid).unwrap();
                    s.votes.clear();
                    s.active_choices.clear();
                    s.listeners.iter().copied().collect()
                };
                self.send_to_pids(&st, &listeners, &picked.into());
            }
            Route::DialogueListenToggle => {
                let Msg::DialogueListenToggle(toggle) = msg else { unreachable!() };
                let Some(sid) = st.dialogue_locks.resolve_session_id(toggle.session_id, &toggle.npc_ref) else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::NotFound, "no active dialogue session", env.r#type);
                    return Ok(());
                };
                let (speaker, npc_ref) = {
                    let s = st.dialogue_locks.session_by_id(sid).unwrap();
                    (s.speaker_player_id, s.npc_ref)
                };
                if pid == speaker || st.online[&pid].world_host {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "speaker or world-host cannot toggle eavesdrop", env.r#type);
                    return Ok(());
                }
                if toggle.listening {
                    match st.dialogue_locks.enroll_listener(sid, pid) {
                        Ok(newly_added) => {
                            let (catchup, others): (Vec<Msg>, Vec<u32>) = {
                                let s = st.dialogue_locks.session_by_id(sid).unwrap();
                                (
                                    s.catchup_msgs(),
                                    s.listeners.iter().copied().filter(|&p| p != pid).collect(),
                                )
                            };
                            if let Some(me) = st.online.get(&pid) {
                                for cm in &catchup {
                                    self.send_msg(me, cm);
                                }
                            }
                            if newly_added {
                                let note: Msg = pb::DialogueListenToggle {
                                    session_id: sid,
                                    npc_ref,
                                    player_id: pid,
                                    listening: true,
                                }
                                .into();
                                let mut notify = others;
                                notify.push(speaker);
                                self.send_to_pids(&st, &notify, &note);
                            }
                        }
                        Err(why) => {
                            let me = &st.online[&pid];
                            self.notice(me, pb::NoticeCode::Conflict, why, env.r#type);
                        }
                    }
                } else {
                    st.dialogue_locks.remove_listener(sid, pid);
                    let mut notify: Vec<u32> = st
                        .dialogue_locks
                        .session_by_id(sid)
                        .map(|s| s.listeners.iter().copied().collect())
                        .unwrap_or_default();
                    notify.push(speaker);
                    notify.push(pid);
                    let note: Msg = pb::DialogueListenToggle {
                        session_id: sid,
                        npc_ref,
                        player_id: pid,
                        listening: false,
                    }
                    .into();
                    self.send_to_pids(&st, &notify, &note);
                }
            }
            Route::DialogueSessionEnd => {
                let Msg::DialogueSessionEnd(end) = msg else { unreachable!() };
                let Some(sid) = st.dialogue_locks.resolve_session_id(end.session_id, &end.npc_ref) else {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "no active dialogue session", env.r#type);
                    return Ok(());
                };
                let speaker = st.dialogue_locks.session_by_id(sid).unwrap().speaker_player_id;
                if speaker != pid {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::RejectedMessage, "only active dialogue speaker may end session", env.r#type);
                    return Ok(());
                }
                if let Some(sess) = st.dialogue_locks.end_session(sid) {
                    let rel: Msg = pb::DialogueLockRelease { npc_ref: sess.npc_ref }.into();
                    self.broadcast_msg(&st, &sess.end_msg().into(), None);
                    self.broadcast_msg(&st, &rel, None);
                }
            }
        }
        Ok(())
    }

    fn fanout(&self, st: &WState, env: &pb::Envelope, except: Option<u32>) {
        let t = MsgType::try_from(env.r#type as i32).unwrap_or(MsgType::MsgUnspecified);
        for (p, m) in &st.online {
            if Some(*p) != except {
                self.send(m, wrap(t, env.clone()));
            }
        }
    }

    // ------------------------------------------------------------------ datagrams

    pub fn on_datagram(&self, pid: u32, conn_id: u64, data: Bytes, t0: Instant) -> Result<(), Fault> {
        let d = match Datagram::decode(&data) {
            Ok(d) => d,
            Err(_) => {
                Metrics::inc(&self.m().datagrams_invalid);
                return Err(Fault::Strike(2.0, "malformed datagram"));
            }
        };
        if coop_proto::validate::datagram(&d).is_err() {
            Metrics::inc(&self.m().datagrams_invalid);
            return Err(Fault::Strike(2.0, "invalid datagram values"));
        }
        let mut targets: Vec<Arc<dyn Peer>> = Vec::with_capacity(4);
        let mut out = data.to_vec();
        {
            let mut st = self.lock();
            let holder = st.holder;
            let Some(me) = st.online.get_mut(&pid) else { return Ok(()) };
            if me.conn_id != conn_id {
                return Ok(());
            }
            match &d.body {
                Body::ClockPing { client_send_us } => {
                    let recv = self.sh.now_us();
                    let pong = Datagram {
                        header: datagram::Header { tag: Tag::ClockPong, proto_minor: 0, sender_slot: 0, tick: d.header.tick },
                        body: Body::ClockPong { client_send_us: *client_send_us, server_recv_us: recv, server_send_us: self.sh.now_us() },
                    };
                    me.peer.send_datagram(Bytes::from(pong.encode()));
                    Metrics::inc(&self.m().clock_pongs);
                    return Ok(());
                }
                Body::ClockPong { .. } => return Err(Fault::Strike(2.0, "ClockPong from a client")),
                Body::PlayerState(s) => {
                    me.cell = s.cell;
                    if s.cell != 0 {
                        if me.cell_ref.map(|c| c.form_id != s.cell).unwrap_or(true) {
                            me.cell_ref = Some(pb::FormRef { form_id: s.cell, plugin_index: 0 });
                        }
                    }
                    me.pos = Some(s.pos);
                    let (cell, slot) = (s.cell, me.slot);
                    datagram::stamp_sender_slot(&mut out, slot);
                    for (p, m) in &st.online {
                        if *p == pid {
                            continue;
                        }
                        // Interest: the authority sees everyone; others only their cell/worldspace.
                        if Some(*p) == holder || m.cell == 0 || cell == 0 || m.cell == cell {
                            targets.push(m.peer.clone());
                        } else {
                            Metrics::inc(&self.m().datagrams_dropped_interest);
                        }
                    }
                }
                Body::NpcState(list) => {
                    if holder != Some(pid) {
                        // In-flight NpcState from a former authority after a lease move: drop, no strike.
                        Metrics::inc(&self.m().authority_rejects);
                        return Ok(());
                    }
                    datagram::stamp_sender_slot(&mut out, me.slot);
                    for (p, m) in &st.online {
                        if *p == pid {
                            continue;
                        }
                        if m.cell == 0 || list.iter().any(|e| e.state.cell == 0 || e.state.cell == m.cell) {
                            targets.push(m.peer.clone());
                        } else {
                            Metrics::inc(&self.m().datagrams_dropped_interest);
                        }
                    }
                }
                Body::VoiceFrame(vf) => {
                    let (cell, slot) = (me.cell, me.slot);
                    let dlg_boost = (vf.flags & 0x02) != 0;
                    datagram::stamp_sender_slot(&mut out, slot);
                    for (p, m) in &st.online {
                        if *p == pid {
                            continue;
                        }
                        // Relay proximity voice to peers in the same cell (or unknown cell / shared dialogue).
                        if dlg_boost || m.cell == 0 || cell == 0 || m.cell == cell {
                            targets.push(m.peer.clone());
                        } else {
                            Metrics::inc(&self.m().datagrams_dropped_interest);
                        }
                    }
                }
            }
        }
        let b = Bytes::from(out);
        for t in targets {
            if t.send_datagram(b.clone()) {
                Metrics::inc(&self.m().datagrams_out);
            }
        }
        self.m().observe_relay_us(t0.elapsed().as_micros() as u64);
        Ok(())
    }

    // ------------------------------------------------------------------ snapshots

    fn snapshot_request(&self, st: &WState, pid: u32, r: pb::SnapshotRequest) {
        let me = &st.online[&pid];
        let Some(cur) = st.meta.current() else {
            self.send_msg(me, &pb::SnapshotOffer { rev: 0, sha: vec![], size: 0, up_to_date: true, covers_delta_seq: 0 }.into());
            return;
        };
        let up = r.have_rev == cur.rev && r.have_sha == cur.sha256;
        self.send_msg(
            me,
            &pb::SnapshotOffer { rev: cur.rev, sha: cur.sha256.to_vec(), size: cur.size, up_to_date: up, covers_delta_seq: cur.covers_delta_seq }
                .into(),
        );
        if up {
            return;
        }
        let offset = if r.offset <= cur.size && r.have_rev == cur.rev { r.offset } else { 0 };
        self.send(
            me,
            Out::Bulk {
                header: pb::BulkHeader {
                    kind: pb::BulkKind::Snapshot as i32,
                    sha256: cur.sha256.to_vec(),
                    size: cur.size,
                    chunk_size: CHUNK,
                    upload_id: 0,
                    offset,
                    rev: cur.rev,
                },
                src: BulkSrc::File { path: self.store.snapshot(cur.rev), offset },
            },
        );
    }

    fn snapshot_begin(&self, st: &mut WState, pid: u32, _env: &pb::Envelope, b: pb::SnapshotUploadBegin) {
        let cfg = &self.sh.cfg;
        let me = &st.online[&pid];
        let fail = |code: pb::NoticeCode, d: &str| self.notice(me, code, d, MsgType::SnapshotUploadBegin as u32);
        if st.holder != Some(pid) || b.lease_epoch != st.meta.lease_epoch {
            return fail(pb::NoticeCode::StaleEpoch, "only the lease holder with the current epoch uploads snapshots");
        }
        let cur_rev = st.meta.current().map(|s| s.rev).unwrap_or(0);
        let cur_cov = st.meta.current().map(|s| s.covers_delta_seq).unwrap_or(0);
        if b.base_rev != cur_rev {
            return fail(pb::NoticeCode::Conflict, "base_rev is not the current snapshot");
        }
        if b.covers_delta_seq > st.delta_seq || b.covers_delta_seq < cur_cov {
            return fail(pb::NoticeCode::Conflict, "covers_delta_seq out of range");
        }
        if b.size == 0 || b.size > cfg.snapshot_max_bytes {
            return fail(pb::NoticeCode::UploadFailed, "snapshot size out of range");
        }
        let sha: [u8; 32] = b.sha.clone().try_into().unwrap();
        // Resume an identical partial upload.
        let existing = st
            .uploads
            .values()
            .find(|u| u.player_id == pid && u.sha256 == sha && u.size == b.size && u.base_rev == b.base_rev && u.covers_delta_seq == b.covers_delta_seq)
            .map(|u| u.id);
        let id = match existing {
            Some(id) => {
                let u = st.uploads.get_mut(&id).unwrap();
                u.lease_epoch = b.lease_epoch;
                u.touched_unix = crate::auth::now_unix();
                id
            }
            None => {
                let id = st.meta.next_upload_id;
                st.meta.next_upload_id += 1;
                st.dirty = true;
                let rec = UploadRec {
                    id,
                    player_id: pid,
                    base_rev: b.base_rev,
                    lease_epoch: b.lease_epoch,
                    covers_delta_seq: b.covers_delta_seq,
                    size: b.size,
                    sha256: sha,
                    game_hour: b.game_time.as_ref().map(|g| g.game_hour),
                    days_passed: b.game_time.as_ref().map(|g| g.days_passed),
                    net_ids: b.net_ids.len(),
                    touched_unix: crate::auth::now_unix(),
                };
                let _ = std::fs::create_dir_all(self.store.dir.join("uploads"));
                if std::fs::File::create(self.store.upload_part(id)).is_err()
                    || atomic_write(&self.store.upload_meta(id), &serde_json::to_vec(&rec).unwrap()).is_err()
                {
                    let me = &st.online[&pid];
                    self.notice(me, pb::NoticeCode::UploadFailed, "server storage error", 0);
                    return;
                }
                st.uploads.insert(id, rec);
                id
            }
        };
        let next = std::fs::metadata(self.store.upload_part(id)).map(|m| m.len()).unwrap_or(0);
        let me = &st.online[&pid];
        self.send_msg(me, &pb::SnapshotUploadAck { upload_id: id, next_offset: next, chunk_size: CHUNK }.into());
    }

    /// Start of an inbound snapshot bulk stream: returns the part file and the bytes still expected.
    pub fn snapshot_bulk_target(&self, pid: u32, h: &pb::BulkHeader) -> Result<(PathBuf, u64), &'static str> {
        let st = self.lock();
        let u = st.uploads.get(&h.upload_id).ok_or("unknown upload id")?;
        if u.player_id != pid {
            return Err("upload belongs to another player");
        }
        if h.size != u.size || h.sha256 != u.sha256 {
            return Err("bulk header does not match the upload");
        }
        let part = self.store.upload_part(u.id);
        let have = std::fs::metadata(&part).map(|m| m.len()).unwrap_or(0);
        if h.offset != have {
            return Err("offset must equal the acknowledged next_offset");
        }
        Ok((part, u.size - have))
    }

    /// The snapshot bulk stream completed (`sha` computed by the caller off the lock).
    pub fn snapshot_finish(&self, pid: u32, upload_id: u64, sha: [u8; 32], len: u64) {
        let part = self.store.upload_part(upload_id);
        let fail = |st: &WState, d: &str| {
            if let Some(me) = st.online.get(&pid) {
                self.notice(me, pb::NoticeCode::UploadFailed, d, MsgType::SnapshotUploadBegin as u32);
            }
        };
        let drop_upload = |st: &mut WState| {
            st.uploads.remove(&upload_id);
            let _ = std::fs::remove_file(self.store.upload_part(upload_id));
            let _ = std::fs::remove_file(self.store.upload_meta(upload_id));
        };

        // Phase 1 (locked): verify upload metadata, SHA-256, optional magic prefix, and fencing.
        let u = {
            let mut st = self.lock();
            let Some(u) = st.uploads.get(&upload_id).cloned() else { return };
            if len != u.size || sha != u.sha256 {
                fail(&st, "size or SHA-256 mismatch: upload discarded");
                drop_upload(&mut st);
                return;
            }
            let magic = hex::decode(&self.sh.cfg.snapshot_magic_hex).unwrap_or_default();
            if !magic.is_empty() {
                let mut head = vec![0u8; magic.len()];
                let ok = std::fs::File::open(&part)
                    .and_then(|mut f| std::io::Read::read_exact(&mut f, &mut head))
                    .is_ok()
                    && head == magic;
                if !ok {
                    fail(&st, "snapshot header magic mismatch");
                    drop_upload(&mut st);
                    return;
                }
            }
            if st.holder != Some(pid) || u.lease_epoch != st.meta.lease_epoch {
                fail(&st, "lease moved during the upload (stale epoch)");
                drop_upload(&mut st);
                return;
            }
            let cur_rev = st.meta.current().map(|s| s.rev).unwrap_or(0);
            if u.base_rev != cur_rev {
                fail(&st, "a newer snapshot was committed meanwhile");
                drop_upload(&mut st);
                return;
            }
            u
        };

        // Phase 2 (unlocked): fail-closed Skyrim SE `.ess` integrity check (LZ4 + header + plugins + tables).
        let ess_check = inspect_ess_file(&part, self.sh.cfg.strict_ess_snapshots);

        // Phase 3 (locked): reject corrupt `.ess` cleanly or re-verify fencing and commit atomically.
        let mut st = self.lock();
        if !st.uploads.contains_key(&upload_id) {
            return;
        }
        let ess_summary = match ess_check {
            Ok(s) => s,
            Err(reason) => {
                Metrics::inc(&self.m().ess_snapshots_rejected);
                tracing::warn!(
                    world = %self.name,
                    upload_id,
                    player = pid,
                    error = %reason,
                    "ess_snapshot_rejected"
                );
                self.store.event(
                    "snapshot_rejected",
                    serde_json::json!({"upload_id": upload_id, "by": pid, "reason": reason}),
                );
                fail(&st, &reason);
                drop_upload(&mut st);
                return;
            }
        };
        if st.holder != Some(pid) || u.lease_epoch != st.meta.lease_epoch {
            fail(&st, "lease moved during the upload (stale epoch)");
            drop_upload(&mut st);
            return;
        }
        let cur_rev = st.meta.current().map(|s| s.rev).unwrap_or(0);
        if u.base_rev != cur_rev {
            fail(&st, "a newer snapshot was committed meanwhile");
            drop_upload(&mut st);
            return;
        }
        let rev = st.meta.next_rev;
        let dest = self.store.snapshot(rev);
        let _ = std::fs::create_dir_all(dest.parent().unwrap());
        if let Err(e) = std::fs::rename(&part, &dest) {
            tracing::error!(error = %e, "snapshot commit rename failed");
            fail(&st, "server storage error");
            return;
        }
        if let Some(ref ess) = ess_summary {
            Metrics::inc(&self.m().ess_snapshots_verified);
            tracing::info!(
                world = %self.name,
                rev,
                location = %ess.player_location,
                plugins = ess.plugin_count,
                esls = ess.esl_count,
                decompressed_bytes = ess.decompressed_bytes,
                coop_ready = ess.coop_ready,
                "ess_snapshot_verified"
            );
        }
        let sm = SnapMeta {
            rev,
            size: u.size,
            sha256: u.sha256,
            lease_epoch: u.lease_epoch,
            covers_delta_seq: u.covers_delta_seq,
            uploader: pid,
            committed_unix: crate::auth::now_unix(),
            game_hour: u.game_hour.or_else(|| ess_summary.as_ref().and_then(|e| e.game_hour)),
            days_passed: u.days_passed,
            net_ids: u.net_ids,
            bad: false,
            ess: ess_summary.clone(),
        };
        let _ = atomic_write(&self.store.snapshot_meta(rev), &serde_json::to_vec_pretty(&sm).unwrap());
        let _ = std::fs::remove_file(self.store.upload_meta(upload_id));
        st.uploads.remove(&upload_id);
        st.meta.next_rev += 1;
        st.meta.snapshots.push(sm);
        // Retention (newest N; daily/weekly tiers are S2).
        while st.meta.snapshots.len() > self.sh.cfg.keep_snapshots as usize {
            let old = st.meta.snapshots.remove(0);
            let _ = std::fs::remove_file(self.store.snapshot(old.rev));
            let _ = std::fs::remove_file(self.store.snapshot_meta(old.rev));
        }
        // New appends go to a fresh delta file; older files are kept while a retained snapshot needs them.
        st.delta_file_from = st.delta_seq + 1;
        if let Some(oldest) = st.meta.snapshots.first() {
            self.store.prune_deltas(oldest.covers_delta_seq);
        }
        let covers = u.covers_delta_seq;
        while st.tail.front().map(|e| e.delta_seq <= covers).unwrap_or(false) {
            st.tail.pop_front();
        }
        self.save_meta(&mut st);
        Metrics::inc(&self.m().blob_commits);
        self.store.event(
            "snapshot_committed",
            serde_json::json!({
                "rev": rev,
                "size": u.size,
                "covers": covers,
                "by": pid,
                "is_ess": ess_summary.is_some(),
            }),
        );
        if let Some(me) = st.online.get(&pid) {
            self.send_msg(me, &pb::SnapshotCommitted { rev, sha: u.sha256.to_vec(), size: u.size, covers_delta_seq: covers }.into());
        }
        self.send_system_chat(&mut st, format!("[system] Checkpoint rev {rev} saved"));
        self.broadcast_info(&st);
    }

    // ------------------------------------------------------------------ characters

    /// Load a player's persisted `CharacterBinding`, falling back to synthesizing a locked binding
    /// from the latest `<rev>.pb` if a legacy character directory predates `binding.json`.
    fn load_effective_binding(&self, pid: u32) -> Option<CharacterBinding> {
        match self.store.load_character_binding(pid) {
            Ok(Some(b)) => return Some(b),
            Ok(None) => {}
            Err(e) => {
                tracing::warn!(world = %self.name, player = pid, error = %e, "failed to load character binding.json");
            }
        }
        let Ok(Some((rev, rec))) = self.store.load_character_record(pid) else {
            return None;
        };
        let bound_plugin_compat_hash = if is_nonzero_hash_bytes(&rec.plugin_compat_hash) {
            Some(hex::encode(&rec.plugin_compat_hash))
        } else {
            None
        };
        let location_name = if rec.location_name.is_empty() {
            None
        } else {
            Some(rec.location_name.clone())
        };
        Some(CharacterBinding {
            player_id: pid,
            character_name: rec.name.clone(),
            race_editor_id: rec.race_editor_id.clone(),
            sex: character_sex(&rec).to_string(),
            bound_at: 0,
            updated_at: 0,
            bound_plugin_compat_hash,
            locked: true,
            level: rec.level,
            current_rev: rev,
            ref_changeform_bytes: rec.player_ref_changeform.len(),
            base_changeform_bytes: rec.player_base_changeform.len(),
            location_name,
            in_sleeping_giant_inn: Some(record_in_sleeping_giant_inn(&rec)),
        })
    }

    fn check_character_compat(
        st: &WState,
        existing: Option<&CharacterBinding>,
        rec_compat: &[u8],
    ) -> Result<(), String> {
        if !is_nonzero_hash_bytes(rec_compat) {
            return Ok(());
        }
        let rec_hex = hex::encode(rec_compat);
        // Prefer the committed `.ess` snapshot's plugin_compat_hash when present; otherwise
        // verify against the world's persisted compat_hash_hex when non-zero.
        if let Some(ess_compat) = st
            .meta
            .current()
            .and_then(|s| s.ess.as_ref())
            .map(|e| e.plugin_compat_hash.as_str())
            .filter(|h| is_nonzero_hash_hex(h))
        {
            if !rec_hex.eq_ignore_ascii_case(ess_compat) {
                return Err(format!(
                    "character plugin_compat_hash {rec_hex} does not match world snapshot mod list {ess_compat}"
                ));
            }
        } else if let Some(world_compat) = st
            .meta
            .compat_hash_hex
            .as_deref()
            .filter(|h| is_nonzero_hash_hex(h))
        {
            if !rec_hex.eq_ignore_ascii_case(world_compat) {
                return Err(format!(
                    "character plugin_compat_hash {rec_hex} does not match world compat_hash {world_compat}"
                ));
            }
        }
        if let Some(b) = existing {
            if b.locked {
                if let Some(bound_compat) = b
                    .bound_plugin_compat_hash
                    .as_deref()
                    .filter(|h| is_nonzero_hash_hex(h))
                {
                    if !rec_hex.eq_ignore_ascii_case(bound_compat) {
                        return Err(format!(
                            "character plugin_compat_hash {rec_hex} does not match bound character {bound_compat}"
                        ));
                    }
                }
            }
        }
        Ok(())
    }

    fn build_binding(
        pid: u32,
        rev: u64,
        rec: &pb::CharacterRecord,
        prev: Option<&CharacterBinding>,
        in_inn_override: Option<bool>,
    ) -> CharacterBinding {
        let now = crate::auth::now_unix();
        let preserve_bind = prev.map(|b| b.locked).unwrap_or(false);
        let bound_at = if preserve_bind {
            let prev_at = prev.unwrap().bound_at;
            if prev_at == 0 { now } else { prev_at }
        } else {
            now
        };
        let rec_compat = if is_nonzero_hash_bytes(&rec.plugin_compat_hash) {
            Some(hex::encode(&rec.plugin_compat_hash))
        } else {
            None
        };
        let bound_plugin_compat_hash = if preserve_bind {
            prev.unwrap().bound_plugin_compat_hash.clone().or(rec_compat)
        } else {
            rec_compat
        };
        let location_name = if rec.location_name.is_empty() {
            None
        } else {
            Some(rec.location_name.clone())
        };
        let in_sleeping_giant_inn =
            Some(in_inn_override.unwrap_or_else(|| record_in_sleeping_giant_inn(rec)));
        CharacterBinding {
            player_id: pid,
            character_name: rec.name.clone(),
            race_editor_id: rec.race_editor_id.clone(),
            sex: character_sex(rec).to_string(),
            bound_at,
            updated_at: now,
            bound_plugin_compat_hash,
            locked: true,
            level: rec.level,
            current_rev: rev,
            ref_changeform_bytes: rec.player_ref_changeform.len(),
            base_changeform_bytes: rec.player_base_changeform.len(),
            location_name,
            in_sleeping_giant_inn,
        }
    }

    fn binding_to_json(b: &CharacterBinding) -> serde_json::Value {
        serde_json::json!({
            "player_id": b.player_id,
            "character_name": b.character_name,
            "level": b.level,
            "race": b.race_editor_id,
            "race_editor_id": b.race_editor_id,
            "sex": b.sex,
            "locked": b.locked,
            "bound_at": b.bound_at,
            "updated_at": b.updated_at,
            "rev": b.current_rev,
            "bound_plugin_compat_hash": b.bound_plugin_compat_hash,
            "location_name": b.location_name,
            "in_sleeping_giant_inn": b.in_sleeping_giant_inn,
            "ref_changeform_bytes": b.ref_changeform_bytes,
            "base_changeform_bytes": b.base_changeform_bytes,
        })
    }

    pub fn character_store(&self, pid: u32, up: pb::CharacterUpload) {
        let st = self.lock();
        let Some(me) = st.online.get(&pid) else { return };
        if me.world_host {
            self.notice(me, pb::NoticeCode::RejectedMessage, "a world-host has no character", MsgType::CharacterUpload as u32);
            return;
        }
        let Some(mut rec) = up.rec else {
            self.notice(me, pb::NoticeCode::RejectedMessage, "missing character record", MsgType::CharacterUpload as u32);
            return;
        };
        if let Err(e) = coop_proto::validate::character_record(&rec) {
            self.notice(me, pb::NoticeCode::RejectedMessage, e.0, MsgType::CharacterUpload as u32);
            return;
        }
        let existing = self.load_effective_binding(pid);
        if let Err(reason) = Self::check_character_compat(&st, existing.as_ref(), &rec.plugin_compat_hash) {
            tracing::warn!(world = %self.name, player = pid, error = %reason, "character_compat_rejected");
            self.store.event(
                "character_compat_rejected",
                serde_json::json!({"player": pid, "reason": reason}),
            );
            self.notice(me, pb::NoticeCode::RejectedMessage, &reason, MsgType::CharacterUpload as u32);
            return;
        }
        let in_sex = character_sex(&rec);
        if let Some(ref b) = existing {
            if b.locked && !b.matches_identity(&rec.name, &rec.race_editor_id, in_sex) {
                Metrics::inc(&self.m().character_swap_rejects);
                tracing::warn!(
                    world = %self.name,
                    player = pid,
                    bound_name = %b.character_name,
                    bound_race = %b.race_editor_id,
                    bound_sex = %b.sex,
                    attempted_name = %rec.name,
                    attempted_race = %rec.race_editor_id,
                    attempted_sex = in_sex,
                    "character_swap_rejected"
                );
                self.store.event(
                    "character_swap_rejected",
                    serde_json::json!({
                        "player": pid,
                        "bound_name": b.character_name,
                        "bound_race": b.race_editor_id,
                        "bound_sex": b.sex,
                        "attempted_name": rec.name,
                        "attempted_race": rec.race_editor_id,
                        "attempted_sex": in_sex,
                    }),
                );
                self.notice(
                    me,
                    pb::NoticeCode::RejectedMessage,
                    "character locked to world",
                    MsgType::CharacterUpload as u32,
                );
                return;
            }
        }
        let cur = self.store.char_current(pid).unwrap_or(0);
        let unlocked_rebind = existing.as_ref().map(|b| !b.locked).unwrap_or(false);
        if up.base_rev != cur && !(unlocked_rebind && up.base_rev == 0) {
            self.notice(me, pb::NoticeCode::Conflict, "base_rev is not the current character revision", MsgType::CharacterUpload as u32);
            return;
        }
        rec.rev = cur + 1;
        let bytes = prost::Message::encode_to_vec(&rec);
        let binding = Self::build_binding(pid, rec.rev, &rec, existing.as_ref(), None);
        match self
            .store
            .store_character(pid, rec.rev, &bytes, self.sh.cfg.keep_character_revs)
            .and_then(|()| self.store.save_character_binding(pid, &binding))
        {
            Ok(()) => {
                self.store.event(
                    "character_stored",
                    serde_json::json!({
                        "player": pid,
                        "rev": rec.rev,
                        "character_name": binding.character_name,
                        "race": binding.race_editor_id,
                        "sex": binding.sex,
                        "rebound": unlocked_rebind,
                    }),
                );
                self.send_msg(me, &pb::CharacterStored { rev: rec.rev }.into());
            }
            Err(e) => {
                tracing::error!(error = %e, "character store failed");
                self.notice(me, pb::NoticeCode::UploadFailed, "server storage error", MsgType::CharacterUpload as u32);
            }
        }
    }

    fn character_download(&self, st: &WState, pid: u32) {
        let me = &st.online[&pid];
        let Some(rev) = self.store.char_current(pid) else {
            self.notice(me, pb::NoticeCode::NotFound, "no character stored", MsgType::CharacterDownload as u32);
            return;
        };
        match std::fs::read(self.store.char_path(pid, rev)) {
            Ok(b) => self.send(
                me,
                Out::Bulk {
                    header: pb::BulkHeader {
                        kind: pb::BulkKind::Character as i32,
                        sha256: crate::auth::sha256(&b).to_vec(),
                        size: b.len() as u64,
                        chunk_size: CHUNK,
                        upload_id: 0,
                        offset: 0,
                        rev,
                    },
                    src: BulkSrc::Bytes(b),
                },
            ),
            Err(_) => self.notice(me, pb::NoticeCode::NotFound, "character file missing", 0),
        }
    }

    // ------------------------------------------------------------------ housekeeping (1 Hz)

    pub fn tick(&self) {
        self.tick_at(Instant::now());
    }

    pub fn tick_at(&self, now: Instant) {
        let mut st = self.lock();
        if let Some(p) = &st.pending {
            if now >= p.deadline {
                let old = p.old;
                tracing::warn!(world = %self.name, holder = old, "graceful hand-over deadline expired: forcing");
                let cands: Vec<Candidate> = st.online.iter().map(|(p, m)| Self::candidate(*p, m)).collect();
                match elect(&cands, Some(old)) {
                    Some(n) => self.grant(&mut st, n, pb::ChangeReason::Deadline, old),
                    None => {
                        st.pending = None;
                        self.broadcast_info(&st);
                    }
                }
            }
        }
        if let Some((_, since)) = st.deferred_preempt {
            let max = Duration::from_secs(self.sh.cfg.scene_defer_max_s);
            if !st.scene_busy || now.saturating_duration_since(since) >= max {
                let newcomer_host = st.deferred_preempt.and_then(|d| st.online.get(&d.0)).map(|m| m.world_host).unwrap_or(false);
                let r = if newcomer_host { pb::HandoverReason::WorldHostOnline } else { pb::HandoverReason::BetterDevice };
                st.deferred_preempt = None;
                self.begin_handover(&mut st, r);
            }
        }
        let idle = Duration::from_secs(self.sh.cfg.container_lease_idle_s);
        for (k, who) in st.leases.expire(now, idle) {
            let m: Msg = pb::ContainerClose { container: Some(pb::FormRef { plugin_index: k.0, form_id: k.1 }), revision: 0, by_player: who }.into();
            self.broadcast_msg(&st, &m, None);
        }
        // Dialogue lock & BG3 session idle expiry (120 s default).
        let dlg_idle = Duration::from_secs(self.sh.cfg.dialogue_lock_idle_s);
        for (k, _who, sess) in st.dialogue_locks.expire_with_sessions(now, dlg_idle) {
            let m: Msg = pb::DialogueLockRelease { npc_ref: Some(pb::FormRef { plugin_index: k.0, form_id: k.1 }) }.into();
            self.broadcast_msg(&st, &m, None);
            if let Some(s) = sess {
                self.broadcast_msg(&st, &s.end_msg().into(), None);
            }
        }
        // Bleedout expiry (COOP-PLAN §6.7).
        let expired_bleedout: Vec<(u32, Option<u32>)> = st
            .online
            .iter()
            .filter_map(|(&pid, m)| {
                if m.world_host {
                    return None;
                }
                match m.life {
                    LifeState::Downed { deadline, reviver, .. } if now >= deadline => Some((pid, reviver)),
                    _ => None,
                }
            })
            .collect();
        if !expired_bleedout.is_empty() {
            for (pid, reviver) in expired_bleedout {
                if let Some(r) = reviver {
                    let cancel: Msg = pb::ReviveCancel { reviver: r, target: pid }.into();
                    self.broadcast_msg(&st, &cancel, None);
                }
                if let Some(m) = st.online.get_mut(&pid) {
                    m.life = LifeState::Out;
                    m.downed = false;
                }
                let pout: Msg = pb::PlayerOut {
                    player_id: pid,
                    reason: pb::OutReason::BleedoutExpired as i32,
                }
                .into();
                self.broadcast_msg(&st, &pout, None);
                self.store.event("player_out", serde_json::json!({"player": pid, "reason": "BLEEDOUT_EXPIRED"}));
            }
            if !self.check_party_wipe(&mut st) {
                self.broadcast_info(&st);
            }
        }
        // Soft-leash & group-cell tracking (COOP-PLAN §2.4 / H2).
        if let Some(lead_pid) = Self::region_lead(&st) {
            let clear_lead = st
                .online
                .get_mut(&lead_pid)
                .map(|m| {
                    if m.leash_out_since.is_some() || m.leash_warned {
                        m.leash_out_since = None;
                        m.leash_warned = false;
                        m.leash_frozen = false;
                        true
                    } else {
                        false
                    }
                })
                .unwrap_or(false);
            if clear_lead {
                if let Some(lm) = st.online.get(&lead_pid) {
                    self.send_msg(lm, &pb::LeashCleared { player_id: lead_pid }.into());
                }
            }
            let (anchor_cell, anchor_pos) = Self::group_anchor(&st, lead_pid);
            let anchor_cell_id = anchor_cell.map(|c| (c.plugin_index, c.form_id)).filter(|(_, id)| *id != 0);
            if anchor_pos.is_some() || anchor_cell_id.is_some() {
                let radius_sq = (st.meta.settings.leash_radius_units as f64).powi(2);
                let warn_s = st.meta.settings.leash_warn_s;
                let others: Vec<u32> = st
                    .online
                    .iter()
                    .filter(|(&p, m)| p != lead_pid && !m.world_host)
                    .map(|(&p, _)| p)
                    .collect();
                let mut to_warn: Vec<(u32, pb::LeashWarning)> = Vec::new();
                let mut to_clear: Vec<u32> = Vec::new();
                for pid in others {
                    let Some(m) = st.online.get_mut(&pid) else { continue };
                    if m.pos.is_none() && m.cell == 0 {
                        continue;
                    }
                    let player_cell_id = m.cell_ref.map(|c| (c.plugin_index, c.form_id)).filter(|(_, id)| *id != 0);
                    let cell_mismatch = match (anchor_cell_id, player_cell_id) {
                        (Some(a), Some(p)) => a != p,
                        _ => false,
                    };
                    let dist_exceeded = match (anchor_pos, m.pos) {
                        (Some(a), Some(p)) => {
                            let dx = p[0] as f64 - a[0] as f64;
                            let dy = p[1] as f64 - a[1] as f64;
                            let dz = p[2] as f64 - a[2] as f64;
                            dx * dx + dy * dy + dz * dz > radius_sq
                        }
                        _ => false,
                    };
                    if cell_mismatch || dist_exceeded {
                        let since = *m.leash_out_since.get_or_insert(now);
                        let elapsed_s = now.saturating_duration_since(since).as_secs() as u32;
                        let seconds_left = warn_s.saturating_sub(elapsed_s);
                        let frozen_view = seconds_left == 0;
                        m.leash_warned = true;
                        m.leash_frozen = frozen_view;
                        to_warn.push((
                            pid,
                            pb::LeashWarning {
                                player_id: pid,
                                seconds_left,
                                group_pos: anchor_pos.map(|p| pb::Vec3 { x: p[0], y: p[1], z: p[2] }),
                                group_cell: anchor_cell,
                                frozen_view,
                            },
                        ));
                    } else if m.leash_out_since.is_some() || m.leash_warned {
                        m.leash_out_since = None;
                        m.leash_warned = false;
                        m.leash_frozen = false;
                        to_clear.push(pid);
                    }
                }
                for (pid, warn) in to_warn {
                    if let Some(m) = st.online.get(&pid) {
                        self.send_msg(m, &warn.into());
                        Metrics::inc(&self.m().leash_warnings_total);
                    }
                }
                for pid in to_clear {
                    if let Some(m) = st.online.get(&pid) {
                        self.send_msg(m, &pb::LeashCleared { player_id: pid }.into());
                    }
                }
            }
        }
        for m in st.online.values_mut() {
            m.rtt_ms = m.peer.rtt_ms();
        }
        let expiry = self.sh.cfg.upload_expiry_s;
        let nowu = crate::auth::now_unix();
        let expired: Vec<u64> = st.uploads.values().filter(|u| nowu.saturating_sub(u.touched_unix) > expiry).map(|u| u.id).collect();
        for id in expired {
            st.uploads.remove(&id);
            let _ = std::fs::remove_file(self.store.upload_part(id));
            let _ = std::fs::remove_file(self.store.upload_meta(id));
        }
        if st.dirty && now.saturating_duration_since(st.last_persist).as_secs() >= self.sh.cfg.persist_interval_s {
            self.save_meta(&mut st);
        }
    }

    // ------------------------------------------------------------------ admin

    pub fn admin_kick(&self, pid: u32) -> bool {
        let st = self.lock();
        match st.online.get(&pid) {
            Some(m) => {
                m.peer.close(close::KICK, "kicked by the admin");
                Metrics::inc(&self.m().kicks_total);
                true
            }
            None => false,
        }
    }

    /// Force the lease onto an online member (admin `authority force`).
    pub fn admin_force_authority(&self, pid: u32) -> bool {
        let mut st = self.lock();
        if !st.online.contains_key(&pid) {
            return false;
        }
        let prev = st.holder.unwrap_or(0);
        self.grant(&mut st, pid, pb::ChangeReason::Forced, prev);
        self.broadcast_info(&st);
        true
    }

    pub fn admin_lock(&self, locked: bool) {
        let mut st = self.lock();
        st.meta.locked = locked;
        self.save_meta(&mut st);
        if locked {
            for m in st.online.values() {
                m.peer.close(close::KICK, "world locked for maintenance");
            }
        }
    }

    /// Create an atomic, SHA-256-manifested backup under `/data/worlds/<name>/backups/<backup_id>/`.
    pub fn admin_backup(&self) -> anyhow::Result<BackupSummary> {
        let mut st = self.lock();
        self.save_meta(&mut st);
        let sum = backup::create_backup(&self.store, &st.meta, st.delta_seq, self.sh.cfg.keep_backups)?;
        Metrics::inc(&self.m().backups_created);
        self.store.event(
            "backup_created",
            serde_json::json!({"backup_id": sum.backup_id, "sha256": sum.sha256, "bytes": sum.bytes}),
        );
        Ok(sum)
    }

    pub fn admin_list_backups(&self) -> anyhow::Result<Vec<BackupSummary>> {
        let _st = self.lock();
        backup::list_backups(&self.store)
    }

    /// Fail-closed verified rollback: requires maintenance lock, verifies SHA-256 manifest before
    /// touching live files, atomically restores snapshots + deltas + characters + pending grants,
    /// and bumps `lease_epoch`.
    pub fn admin_rollback(&self, backup_id: &str) -> Result<u64, RollbackErr> {
        let mut st = self.lock();
        if !st.meta.locked {
            return Err(RollbackErr::NotLocked);
        }
        if !st.online.is_empty() {
            return Err(RollbackErr::NotEmpty);
        }
        let verified = backup::verify_backup(&self.store, backup_id)?;
        let mut new_meta = backup::restore_verified(&self.store, &verified, st.meta.lease_epoch)?;
        let (grants, max_grant_id) = GrantStore::load(&self.store.dir)?;
        if new_meta.next_grant_id <= max_grant_id {
            new_meta.next_grant_id = max_grant_id + 1;
            self.store.save_meta(&new_meta)?;
        }
        let covers = new_meta.current().map(|s| s.covers_delta_seq).unwrap_or(0);
        let tail: VecDeque<pb::Envelope> = self.store.load_deltas(covers)?.into();
        let mut delta_seq = tail.back().map(|e| e.delta_seq).unwrap_or(covers);
        if self.store.delta_files().last().is_some() {
            if let Some(last) = self.store.load_deltas(0)?.last() {
                delta_seq = delta_seq.max(last.delta_seq);
            }
        }
        let delta_file_from = self.store.delta_files().last().map(|(f, _)| *f).unwrap_or(delta_seq + 1);
        let new_epoch = new_meta.lease_epoch;
        st.meta = new_meta;
        st.holder = None;
        st.pending = None;
        st.deferred_preempt = None;
        st.scene_busy = false;
        st.tail = tail;
        st.delta_seq = delta_seq;
        st.delta_file_from = delta_file_from;
        st.leases = Leases::default();
        st.dialogue_locks = DialogueLockTable::default();
        st.joined_during_death = false;
        st.uploads.clear();
        st.grants = grants;
        st.dirty = false;
        st.last_persist = Instant::now();
        Metrics::inc(&self.m().rollbacks_total);
        self.store.event(
            "rollback",
            serde_json::json!({"backup_id": backup_id, "new_epoch": new_epoch, "delta_seq": delta_seq}),
        );
        Ok(new_epoch)
    }

    /// Enqueue a durable ItemGrant via admin API (delivered immediately if online, else queued).
    pub fn admin_enqueue_grant(&self, pid: u32, grant: pb::ItemGrant) -> anyhow::Result<(u64, bool, &'static str)> {
        anyhow::ensure!(pid > 0 && pid < WORLD_HOST_PID, "invalid target player_id");
        coop_proto::validate::message(&Msg::ItemGrant(grant.clone())).map_err(|e| anyhow::anyhow!("{e}"))?;
        let mut st = self.lock();
        let mut next_id = st.meta.next_grant_id;
        match st.grants.enqueue(pid, grant, &mut next_id)? {
            EnqueueResult::Enqueued(stored) => {
                st.meta.next_grant_id = next_id;
                self.save_meta(&mut st);
                Metrics::inc(&self.m().grants_enqueued);
                let gid = stored.grant_id;
                self.store.event("item_grant_admin", serde_json::json!({"grant_id": gid, "target": pid}));
                let delivered = if let Some(t) = st.online.get(&pid) {
                    self.send_msg(t, &stored.into());
                    true
                } else {
                    false
                };
                Ok((gid, delivered, "enqueued"))
            }
            EnqueueResult::DuplicatePending(existing) => {
                let gid = existing.grant_id;
                let delivered = if let Some(t) = st.online.get(&pid) {
                    self.send_msg(t, &existing.into());
                    true
                } else {
                    false
                };
                Ok((gid, delivered, "duplicate_pending"))
            }
            EnqueueResult::AlreadyAcked => Ok((0, false, "already_acked")),
        }
    }

    pub fn admin_list_grants(&self) -> serde_json::Value {
        let st = self.lock();
        let map: serde_json::Map<String, serde_json::Value> = st
            .grants
            .all_pending()
            .into_iter()
            .map(|(pid, list)| {
                let arr: Vec<_> = list
                    .into_iter()
                    .map(|g| {
                        serde_json::json!({
                            "grant_id": g.grant_id,
                            "form_id": g.item.as_ref().map(|f| f.form_id).unwrap_or(0),
                            "plugin_index": g.item.as_ref().map(|f| f.plugin_index).unwrap_or(0),
                            "count": g.count,
                            "source": g.source,
                            "client_grant_key": g.client_grant_key,
                        })
                    })
                    .collect();
                (pid.to_string(), serde_json::Value::Array(arr))
            })
            .collect();
        serde_json::Value::Object(map)
    }

    /// List all bound characters in this world (sorted by `player_id`).
    pub fn admin_list_characters(&self) -> Vec<serde_json::Value> {
        let _st = self.lock();
        self.store
            .list_character_pids()
            .into_iter()
            .filter_map(|pid| self.load_effective_binding(pid))
            .map(|b| Self::binding_to_json(&b))
            .collect()
    }

    /// Admin override: unlock a player's world-character binding so they may bind a different character.
    pub fn admin_unlock_character(&self, pid: u32) -> Result<CharacterBinding, CharacterUnlockErr> {
        if pid == 0 || pid >= WORLD_HOST_PID {
            return Err(CharacterUnlockErr::InvalidPlayer);
        }
        let _st = self.lock();
        let mut binding = self
            .load_effective_binding(pid)
            .ok_or(CharacterUnlockErr::NotFound(pid))?;
        binding.locked = false;
        binding.updated_at = crate::auth::now_unix();
        self.store.save_character_binding(pid, &binding)?;
        self.store.event(
            "character_unlocked",
            serde_json::json!({"player": pid, "character_name": binding.character_name}),
        );
        tracing::info!(
            world = %self.name,
            player = pid,
            character_name = %binding.character_name,
            "character binding unlocked by admin"
        );
        Ok(binding)
    }

    /// Admin `.ess` character import: parses & validates raw Skyrim SE v12 `.ess` bytes off-lock,
    /// verifies `coop_ready` and mod-list compatibility, enforces the world-character lock, and
    /// persists the extracted `CharacterRecord` + `CharacterBinding` atomically.
    pub fn admin_import_ess(&self, pid: u32, raw_ess: &[u8]) -> Result<serde_json::Value, ImportEssErr> {
        if pid == 0 || pid >= WORLD_HOST_PID {
            return Err(ImportEssErr::InvalidPlayer);
        }
        if raw_ess.is_empty() {
            return Err(ImportEssErr::EmptyBody);
        }
        if raw_ess.len() > MAX_IMPORT_ESS_BYTES {
            return Err(ImportEssErr::TooLarge(MAX_IMPORT_ESS_BYTES));
        }

        // Phase 1 (unlocked): parse, verify co-op readiness, and extract CharacterRecord.
        let parsed = coop_ess::parse_ess_with_limits(raw_ess, MAX_IMPORT_ESS_BYTES)
            .map_err(|e| ImportEssErr::InvalidEss(e.to_string()))?;
        let report = coop_ess::build_report(&parsed, None);
        if !report.coop_ready {
            return Err(ImportEssErr::NotCoopReady(report.errors.join("; ")));
        }
        let mut rec = coop_ess::extract_character_record(&parsed)
            .map_err(|e| ImportEssErr::InvalidEss(e.to_string()))?;
        coop_proto::validate::character_record(&rec)
            .map_err(|e| ImportEssErr::InvalidEss(e.to_string()))?;

        // Phase 2 (locked): verify mod-list compat & fixed-character lock, then persist atomically.
        let st = self.lock();
        let existing = self.load_effective_binding(pid);
        Self::check_character_compat(&st, existing.as_ref(), &rec.plugin_compat_hash)
            .map_err(ImportEssErr::CompatMismatch)?;

        let in_sex = character_sex(&rec);
        if let Some(ref b) = existing {
            if b.locked && !b.matches_identity(&rec.name, &rec.race_editor_id, in_sex) {
                Metrics::inc(&self.m().character_swap_rejects);
                self.store.event(
                    "character_swap_rejected",
                    serde_json::json!({
                        "player": pid,
                        "source": "admin_import_ess",
                        "bound_name": b.character_name,
                        "attempted_name": rec.name,
                    }),
                );
                return Err(ImportEssErr::CharacterLocked);
            }
        }

        let cur = self.store.char_current(pid).unwrap_or(0);
        rec.rev = cur + 1;
        let encoded = prost::Message::encode_to_vec(&rec);
        if encoded.len() as u64 > self.sh.cfg.character_max_bytes {
            return Err(ImportEssErr::InvalidEss(format!(
                "encoded CharacterRecord ({} B) exceeds character_max_bytes ({} B)",
                encoded.len(),
                self.sh.cfg.character_max_bytes
            )));
        }
        let in_inn = coop_ess::is_sleeping_giant_inn_location(&report);
        let binding = Self::build_binding(pid, rec.rev, &rec, existing.as_ref(), Some(in_inn));
        self.store
            .store_character(pid, rec.rev, &encoded, self.sh.cfg.keep_character_revs)?;
        self.store.save_character_binding(pid, &binding)?;
        self.store.event(
            "character_imported_ess",
            serde_json::json!({
                "player": pid,
                "rev": rec.rev,
                "character_name": binding.character_name,
                "level": binding.level,
                "race": binding.race_editor_id,
                "sex": binding.sex,
                "in_sleeping_giant_inn": in_inn,
            }),
        );
        tracing::info!(
            world = %self.name,
            player = pid,
            rev = rec.rev,
            character_name = %binding.character_name,
            level = binding.level,
            in_sleeping_giant_inn = in_inn,
            "character imported from .ess"
        );
        Ok(serde_json::json!({
            "ok": true,
            "player_id": pid,
            "rev": rec.rev,
            "character_name": binding.character_name,
            "level": binding.level,
            "race": binding.race_editor_id,
            "race_editor_id": binding.race_editor_id,
            "sex": binding.sex,
            "location_name": binding.location_name,
            "in_sleeping_giant_inn": in_inn,
            "plugin_compat_hash": binding.bound_plugin_compat_hash,
            "solo_origin_sha": hex::encode(&rec.solo_origin_sha),
            "ref_changeform_bytes": binding.ref_changeform_bytes,
            "base_changeform_bytes": binding.base_changeform_bytes,
            "encoded_bytes": encoded.len(),
            "locked": binding.locked,
            "coop_ready": report.coop_ready,
            "bound_at": binding.bound_at,
            "updated_at": binding.updated_at,
        }))
    }

    /// Inspect the world's latest committed snapshot on disk.
    /// Returns structured game-level metadata if the snapshot is a `TESV_SAVEGAME`, or
    /// `{rev, size, sha256, is_ess: false}` for synthetic test blobs.
    pub fn admin_snapshot_info(&self) -> Result<serde_json::Value, SnapshotInfoErr> {
        let (cur, path) = {
            let st = self.lock();
            let cur = st.meta.current().cloned().ok_or(SnapshotInfoErr::NoSnapshot)?;
            let path = self.store.snapshot(cur.rev);
            (cur, path)
        };
        let is_ess = has_ess_magic(&path).map_err(|e| SnapshotInfoErr::Io(e.to_string()))?;
        let sha256_hex = hex::encode(cur.sha256);
        if !is_ess {
            return Ok(serde_json::json!({
                "rev": cur.rev,
                "size": cur.size,
                "sha256": sha256_hex,
                "is_ess": false,
            }));
        }
        let ess = match cur.ess {
            Some(cached) => cached,
            None => inspect_ess_file(&path, true)
                .map_err(SnapshotInfoErr::Corrupt)?
                .ok_or_else(|| SnapshotInfoErr::Corrupt("missing TESV_SAVEGAME summary".into()))?,
        };
        Ok(serde_json::json!({
            "rev": cur.rev,
            "size": cur.size,
            "sha256": sha256_hex,
            "is_ess": true,
            "player_name": ess.player_name,
            "player_level": ess.player_level,
            "player_location": ess.player_location,
            "game_hour": ess.game_hour,
            "timescale": ess.timescale,
            "form_version": ess.form_version,
            "plugin_count": ess.plugin_count,
            "esl_count": ess.esl_count,
            "plugin_compat_hash": ess.plugin_compat_hash,
            "decompressed_bytes": ess.decompressed_bytes,
            "coop_ready": ess.coop_ready,
        }))
    }

    pub fn admin_get_settings(&self) -> WorldSettings {
        self.lock().meta.settings.clone()
    }

    pub fn admin_update_settings(&self, patch: &WorldSettingsPatch) -> anyhow::Result<WorldSettings> {
        let mut st = self.lock();
        st.meta.settings.apply_patch(patch)?;
        let updated = st.meta.settings.clone();
        self.save_meta(&mut st);
        self.store.event(
            "world_settings_updated",
            serde_json::to_value(&updated).unwrap_or_default(),
        );
        Ok(updated)
    }

    pub fn admin_json(&self) -> serde_json::Value {
        let st = self.lock();
        serde_json::json!({
            "name": self.name,
            "world_id": st.meta.world_id,
            "state": Self::state_of(&st).as_str_name(),
            "locked": st.meta.locked,
            "settings": st.meta.settings,
            "authority": st.holder,
            "lease_epoch": st.meta.lease_epoch,
            "handover_pending": st.pending.as_ref().map(|p| p.reason.as_str_name()),
            "delta_seq": st.delta_seq,
            "delta_tail": st.tail.len(),
            "pending_grants": st.grants.total_pending(),
            "active_dialogue_sessions": st.dialogue_locks.active_session_count(),
            "dialogue_sessions": st.dialogue_locks.sessions_summary(),
            "snapshots": st.meta.snapshots.iter().map(|s| serde_json::json!({
                "rev": s.rev, "size": s.size, "sha256": hex::encode(s.sha256), "covers_delta_seq": s.covers_delta_seq,
                "uploader": s.uploader, "committed_unix": s.committed_unix, "bad": s.bad})).collect::<Vec<_>>(),
            "online": st.online.iter().map(|(p, m)| serde_json::json!({
                "player_id": p, "slot": m.slot, "name": m.name, "platform": m.platform, "world_host": m.world_host,
                "device_score": m.device_score, "can_be_authority": m.can_auth, "ready": m.ready, "rtt_ms": m.rtt_ms,
                "downed": m.downed, "life_state": m.life.as_str(),
                "downed_s": match m.life { LifeState::Downed { since, .. } => Some(since.elapsed().as_secs()), _ => None },
                "leash_frozen": m.leash_frozen,
                "online_s": m.since.elapsed().as_secs()})).collect::<Vec<_>>(),
            "compat_hash": st.meta.compat_hash_hex,
        })
    }

    pub fn admin_worldhost_status(&self) -> serde_json::Value {
        let st = self.lock();
        let lead = Self::region_lead(&st);
        let online_players = st.online.values().filter(|m| !m.world_host).count();
        let latest_snap = st.meta.snapshots.last().map(|s| s.rev).unwrap_or(0);
        let wh_entry = st.online.iter().find(|(_, m)| m.world_host);
        let authority_is_worldhost = st
            .holder
            .and_then(|h| st.online.get(&h))
            .map(|m| m.world_host)
            .unwrap_or(false);
        let world_host = wh_entry.map(|(&pid, m)| {
            serde_json::json!({
                "player_id": pid,
                "slot": m.slot,
                "name": m.name,
                "platform": m.platform,
                "ready": m.ready,
                "rtt_ms": m.rtt_ms,
                "uptime_s": m.since.elapsed().as_secs(),
                "anchor_cell": m.cell_ref.map(|c| serde_json::json!({
                    "form_id": c.form_id,
                    "plugin_index": c.plugin_index,
                })),
                "anchor_pos": m.pos,
                "region_lead_player_id": lead,
            })
        });
        serde_json::json!({
            "world": self.name,
            "state": Self::state_of(&st).as_str_name(),
            "connected": wh_entry.is_some(),
            "authority_is_worldhost": authority_is_worldhost,
            "authority_player_id": st.holder,
            "lease_epoch": st.meta.lease_epoch,
            "online_players": online_players,
            "snapshot_rev": latest_snap,
            "delta_seq": st.delta_seq,
            "world_host": world_host,
        })
    }

    pub fn shutdown(&self) {
        let mut st = self.lock();
        for m in st.online.values() {
            m.peer.close(close::SHUTDOWN, "server shutdown");
        }
        self.save_meta(&mut st);
    }

    /// For tests: the current lease (holder, epoch).
    pub fn lease(&self) -> (Option<u32>, u64) {
        let st = self.lock();
        (st.holder, st.meta.lease_epoch)
    }
}

fn welcome_platform(st: &WState, pid: u32) -> String {
    st.online.get(&pid).map(|m| m.platform.clone()).unwrap_or_default()
}

fn wrap(t: MsgType, env: pb::Envelope) -> Out {
    match channel_of(t) {
        ChannelKind::Control | ChannelKind::Bulk => Out::Control(env),
        ChannelKind::World => Out::World(env),
        ChannelKind::Chat => Out::Chat(env),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp_file(tag: &str, bytes: &[u8]) -> PathBuf {
        let p = std::env::temp_dir().join(format!("coop-ess-srv-{tag}-{}.bin", rand::random::<u64>()));
        std::fs::write(&p, bytes).unwrap();
        p
    }

    #[test]
    fn inspect_ess_valid_corrupt_truncated_and_synthetic() {
        let mut spec = coop_ess::fixture::SyntheticEssSpec::default();
        spec.player_name = "Dovahkiin".into();
        spec.player_level = 17;
        spec.player_location = "Whiterun".into();
        spec.game_hour = 11.25;
        spec.time_scale = 20.0;
        let valid_ess = coop_ess::fixture::build_synthetic_ess(&spec);

        let p_valid = tmp_file("valid", &valid_ess);
        let sum = inspect_ess_file(&p_valid, false).unwrap().expect("expected EssSummary");
        assert_eq!(sum.player_name, "Dovahkiin");
        assert_eq!(sum.player_level, 17);
        assert_eq!(sum.player_location, "Whiterun");
        assert_eq!(sum.game_hour, Some(11.25));
        assert_eq!(sum.timescale, Some(20.0));
        assert_eq!(sum.form_version, coop_ess::SE_FORM_VERSION_ESL);
        assert_eq!(sum.plugin_count, spec.plugins.len());
        assert_eq!(sum.esl_count, spec.light_plugins.len());
        assert!(sum.coop_ready);
        assert!(sum.decompressed_bytes > 0);
        // Also passes when strict_ess == true.
        assert!(inspect_ess_file(&p_valid, true).unwrap().is_some());
        let _ = std::fs::remove_file(&p_valid);

        // Corrupted LZ4 body (valid TESV_SAVEGAME magic + garbled tail) must be rejected.
        let mut corrupt_lz4 = valid_ess.clone();
        let n = corrupt_lz4.len();
        for b in &mut corrupt_lz4[n.saturating_sub(64)..] {
            *b ^= 0xFF;
        }
        let p_corrupt = tmp_file("corrupt-lz4", &corrupt_lz4);
        assert!(inspect_ess_file(&p_corrupt, false).is_err());
        assert!(inspect_ess_file(&p_corrupt, true).is_err());
        let _ = std::fs::remove_file(&p_corrupt);

        // Truncated TESV_SAVEGAME must be rejected.
        let p_trunc = tmp_file("trunc", &valid_ess[..48]);
        assert!(inspect_ess_file(&p_trunc, false).is_err());
        let _ = std::fs::remove_file(&p_trunc);

        // Non-TESV_SAVEGAME synthetic blob passes when strict=false, rejected when strict=true.
        let p_synth = tmp_file("synth", &[0x55u8; 4096]);
        assert!(inspect_ess_file(&p_synth, false).unwrap().is_none());
        assert!(inspect_ess_file(&p_synth, true).is_err());
        let _ = std::fs::remove_file(&p_synth);
    }

    struct DummyPeer;
    impl Peer for DummyPeer {
        fn send_datagram(&self, _b: Bytes) -> bool {
            true
        }
        fn close(&self, _code: u32, _reason: &str) {}
        fn rtt_ms(&self) -> u32 {
            1
        }
    }

    fn make_world(tag: &str) -> (PathBuf, Arc<World>, String) {
        let dir = std::env::temp_dir().join(format!("coop-wunit-{tag}-{}", rand::random::<u64>()));
        std::fs::create_dir_all(&dir).unwrap();
        let mut cfg = crate::config::Config::default();
        cfg.data_dir = dir.clone();
        let mut inv = crate::auth::InviteStore::load(&dir.join("invites.json")).unwrap();
        let tok = inv.create("default", 16, 3600);
        let sh = Arc::new(Shared {
            cfg,
            metrics: Metrics::default(),
            start: Instant::now(),
            players: Mutex::new(crate::players::Players::load(&dir.join("players.json")).unwrap()),
            invites: Mutex::new(inv),
            admin: crate::auth::AdminToken::load(None).unwrap(),
            host_token: None,
            fingerprint: "00".repeat(32),
        });
        let w = World::open(sh, "default", Some(1)).unwrap();
        (dir, w, tok)
    }

    fn join_dummy(w: &World, name: &str, ident: Ident, conn_id: u64) -> (Joined, mpsc::Receiver<Out>) {
        let (tx, rx) = mpsc::channel(256);
        let req = JoinReq {
            hello: pb::Hello {
                proto_major: coop_proto::PROTOCOL_MAJOR,
                proto_minor: coop_proto::PROTOCOL_MINOR,
                world_compat_hash: vec![7u8; 32],
                platform: "bot".into(),
                build_id: "test".into(),
                device_model: "test".into(),
                device_score: 100,
                can_be_authority: true,
                display_name: name.into(),
                credential: None,
                world: "default".into(),
                join_trigger: None,
            },
            peer: Arc::new(DummyPeer),
            tx,
            conn_id,
        };
        let j = w.join(req, ident).unwrap();
        (j, rx)
    }

    fn drain_msgs(rx: &mut mpsc::Receiver<Out>) -> Vec<Msg> {
        let mut out = Vec::new();
        while let Ok(item) = rx.try_recv() {
            let env = match item {
                Out::Control(e) | Out::World(e) | Out::Chat(e) => e,
                Out::Bulk { .. } => continue,
            };
            if let Ok(m) = Msg::from_envelope(&env) {
                out.push(m);
            }
        }
        out
    }

    fn send_world_conn(w: &World, j: Joined, conn_id: u64, seq: u64, epoch: u64, m: Msg) {
        let mut env = m.to_envelope(seq);
        env.lease_epoch = epoch;
        w.on_world(j.player_id, conn_id, &env, m).unwrap();
    }

    #[test]
    fn downed_revive_rules_double_revive_hit_cancel_bleedout_and_wipes() {
        let (dir, w, tok) = make_world("revive");
        let (j1, mut rx1) = join_dummy(&w, "p1", Ident::Invite(tok.clone()), 1);
        let (j2, mut rx2) = join_dummy(&w, "p2", Ident::Invite(tok.clone()), 2);
        let (j3, mut rx3) = join_dummy(&w, "p3", Ident::Invite(tok.clone()), 3);
        let (_, ep) = w.lease();
        drain_msgs(&mut rx1);
        drain_msgs(&mut rx2);
        drain_msgs(&mut rx3);

        // Set policy bleedout_s = 10.
        w.admin_update_settings(&WorldSettingsPatch { bleedout_s: Some(10), ..Default::default() })
            .unwrap();

        // p2 goes downed with bleedout_ms=999_999 -> clamped to 10_000 ms.
        send_world_conn(
            &w,
            j2,
            2,
            1,
            ep,
            pb::PlayerDowned { player_id: j2.player_id, killer: 50, pos: None, bleedout_ms: 999_999 }.into(),
        );
        let m1 = drain_msgs(&mut rx1);
        assert!(m1.iter().any(|m| matches!(m, Msg::PlayerDowned(d) if d.player_id == j2.player_id && d.bleedout_ms == 10_000)));
        assert!(m1.iter().any(|m| matches!(m, Msg::Chat(c) if c.player_id == 0 && c.text.contains("downed"))));
        drain_msgs(&mut rx2);
        drain_msgs(&mut rx3);

        // p1 starts reviving p2 -> granted.
        send_world_conn(&w, j1, 1, 1, ep, pb::ReviveStart { reviver: j1.player_id, target: j2.player_id, method: 0 }.into());
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::ReviveStart(_))));
        drain_msgs(&mut rx1);
        drain_msgs(&mut rx3);

        // p3 tries concurrent double-revive on p2 -> rejected with Conflict!
        send_world_conn(&w, j3, 3, 1, ep, pb::ReviveStart { reviver: j3.player_id, target: j2.player_id, method: 0 }.into());
        assert!(drain_msgs(&mut rx3).iter().any(|m| matches!(m, Msg::Notice(n) if n.code == pb::NoticeCode::Conflict as i32)));

        // p1 (reviver) receives PlayerHit -> auto-cancels revive!
        send_world_conn(&w, j1, 1, 2, ep, pb::PlayerHit { victim_player: j1.player_id, attacker_npc: 50, damage: 10.0, source: None }.into());
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::ReviveCancel(r) if r.reviver == j1.player_id && r.target == j2.player_id)));
        drain_msgs(&mut rx1);
        drain_msgs(&mut rx3);

        // p3 starts reviving p2, then p3 disconnects -> auto-cancels revive!
        send_world_conn(&w, j3, 3, 2, ep, pb::ReviveStart { reviver: j3.player_id, target: j2.player_id, method: 0 }.into());
        drain_msgs(&mut rx1);
        drain_msgs(&mut rx2);
        w.disconnect(j3.player_id, 3, pb::LeftReason::Quit);
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::ReviveCancel(r) if r.reviver == j3.player_id && r.target == j2.player_id)));
        drain_msgs(&mut rx1);

        // Advance clock past bleedout (10s) -> PlayerOut(BleedoutExpired), no PartyWipe because p1 is alive.
        w.tick_at(Instant::now() + Duration::from_secs(11));
        let m1 = drain_msgs(&mut rx1);
        assert!(m1.iter().any(|m| matches!(m, Msg::PlayerOut(o) if o.player_id == j2.player_id && o.reason == pb::OutReason::BleedoutExpired as i32)));
        assert!(!m1.iter().any(|m| matches!(m, Msg::PartyWipe(_))));
        drain_msgs(&mut rx2);

        // p1 goes downed while p2 is Out -> PartyWipe(RESPAWN_ALL), exactly once!
        send_world_conn(&w, j1, 1, 3, ep, pb::PlayerDowned { player_id: j1.player_id, killer: 50, pos: None, bleedout_ms: 10_000 }.into());
        let m1 = drain_msgs(&mut rx1);
        let wipes: Vec<_> = m1.iter().filter(|m| matches!(m, Msg::PartyWipe(w) if w.action == pb::WipeAction::RespawnAll as i32)).collect();
        assert_eq!(wipes.len(), 1);
        // Duplicate PlayerOut after reset must NOT fire a second PartyWipe.
        send_world_conn(&w, j1, 1, 4, ep, pb::PlayerOut { player_id: j1.player_id, reason: 1 }.into());
        assert!(!drain_msgs(&mut rx1).iter().any(|m| matches!(m, Msg::PartyWipe(_))));

        // Solo wipe: disconnect p2, add world-host (must NOT block solo wipe!), p1 downed -> ROLLBACK_SOLO!
        w.disconnect(j2.player_id, 2, pb::LeftReason::Quit);
        let (_wh, mut _rxwh) = join_dummy(&w, "wh", Ident::Host, 99);
        let (_, ep2) = w.lease();
        drain_msgs(&mut rx1);
        send_world_conn(&w, j1, 1, 5, ep2, pb::PlayerDowned { player_id: j1.player_id, killer: 50, pos: None, bleedout_ms: 10_000 }.into());
        let m1 = drain_msgs(&mut rx1);
        let solo_wipes: Vec<_> = m1.iter().filter(|m| matches!(m, Msg::PartyWipe(w) if w.action == pb::WipeAction::RollbackSolo as i32)).collect();
        assert_eq!(solo_wipes.len(), 1);

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn dialogue_locks_soft_leash_and_legacy_world_json_compat() {
        let (dir, w, tok) = make_world("leashdlg");
        w.admin_update_settings(&WorldSettingsPatch {
            leash_radius_units: Some(1000.0),
            leash_warn_s: Some(5),
            ..Default::default()
        })
        .unwrap();
        let (j1, mut rx1) = join_dummy(&w, "lead", Ident::Invite(tok.clone()), 1);
        let (j2, mut rx2) = join_dummy(&w, "follower", Ident::Invite(tok.clone()), 2);
        let (_, ep) = w.lease();
        drain_msgs(&mut rx1);
        drain_msgs(&mut rx2);

        // Dialogue lock contention + holder-gated DialogueTopic + 120s expiry.
        let npc = Some(pb::FormRef { form_id: 0x13478, plugin_index: 0 });
        send_world_conn(&w, j1, 1, 1, ep, pb::DialogueLockRequest { npc_ref: npc, requester: 0 }.into());
        assert!(drain_msgs(&mut rx1).iter().any(|m| matches!(m, Msg::DialogueLockGrant(g) if g.granted && g.player_id == j1.player_id)));
        drain_msgs(&mut rx2);
        send_world_conn(&w, j2, 2, 1, ep, pb::DialogueLockRequest { npc_ref: npc, requester: 0 }.into());
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::DialogueLockGrant(g) if !g.granted && g.player_id == j1.player_id)));
        // Non-holder DialogueTopic rejected.
        send_world_conn(&w, j2, 2, 2, ep, pb::DialogueTopic { npc_ref: npc, topic_info: npc }.into());
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::Notice(n) if n.code == pb::NoticeCode::RejectedMessage as i32)));
        assert!(drain_msgs(&mut rx1).is_empty());
        // Holder DialogueTopic forwarded.
        send_world_conn(&w, j1, 1, 2, ep, pb::DialogueTopic { npc_ref: npc, topic_info: npc }.into());
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::DialogueTopic(_))));
        // Expire after 121s idle.
        w.tick_at(Instant::now() + Duration::from_secs(121));
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::DialogueLockRelease(_))));
        drain_msgs(&mut rx1);

        // Soft-leash countdown -> frozen_view=true -> LeashCleared + JoinGroupOffer.
        let cell_a = Some(pb::FormRef { form_id: 0x3c, plugin_index: 0 });
        let cell_b = Some(pb::FormRef { form_id: 0x133c6, plugin_index: 0 });
        send_world_conn(&w, j1, 1, 3, ep, pb::CellChange { player_id: j1.player_id, cell_or_ws: cell_a, pos: Some(pb::Vec3 { x: 0.0, y: 0.0, z: 0.0 }), rot_z: 0.0, via_load_door: false, door_ref: None }.into());
        send_world_conn(&w, j2, 2, 3, ep, pb::CellChange { player_id: j2.player_id, cell_or_ws: cell_a, pos: Some(pb::Vec3 { x: 5000.0, y: 0.0, z: 0.0 }), rot_z: 0.0, via_load_door: false, door_ref: None }.into());
        drain_msgs(&mut rx1);
        drain_msgs(&mut rx2);

        let t0 = Instant::now();
        w.tick_at(t0);
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::LeashWarning(lw) if lw.seconds_left == 5 && !lw.frozen_view)));
        w.tick_at(t0 + Duration::from_secs(3));
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::LeashWarning(lw) if lw.seconds_left == 2 && !lw.frozen_view)));
        w.tick_at(t0 + Duration::from_secs(5));
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::LeashWarning(lw) if lw.seconds_left == 0 && lw.frozen_view)));

        // Return within radius -> LeashCleared.
        send_world_conn(&w, j2, 2, 4, ep, pb::CellChange { player_id: j2.player_id, cell_or_ws: cell_a, pos: Some(pb::Vec3 { x: 200.0, y: 0.0, z: 0.0 }), rot_z: 0.0, via_load_door: false, door_ref: None }.into());
        drain_msgs(&mut rx2);
        w.tick_at(t0 + Duration::from_secs(6));
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::LeashCleared(c) if c.player_id == j2.player_id)));

        // Lead crosses load door -> follower receives JoinGroupOffer.
        let door = Some(pb::FormRef { form_id: 0x22222, plugin_index: 0 });
        send_world_conn(&w, j1, 1, 4, ep, pb::CellChange { player_id: j1.player_id, cell_or_ws: cell_b, pos: Some(pb::Vec3 { x: 1.0, y: 2.0, z: 3.0 }), rot_z: 0.5, via_load_door: true, door_ref: door }.into());
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::JoinGroupOffer(o) if o.lead_player_id == j1.player_id && o.target_cell == cell_b && o.door_ref == door)));

        // Backwards-compatible world.json without "settings" loads with defaults.
        let legacy = serde_json::json!({
            "format": 1, "world_id": 9, "name": "legacy", "created_unix": 1,
            "compat_hash_hex": null, "locked": false, "lease_epoch": 0,
            "snapshots": [], "next_rev": 1, "next_upload_id": 1
        });
        let parsed: WorldMeta = serde_json::from_value(legacy).unwrap();
        assert_eq!(parsed.settings, WorldSettings::default());

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn bg3_dialogue_auto_listen_catchup_voting_opt_out_and_cleanup() {
        let (dir, w, tok) = make_world("bg3dlg");
        let (j1, mut rx1) = join_dummy(&w, "p1", Ident::Invite(tok.clone()), 1);
        let (j2, mut rx2) = join_dummy(&w, "p2", Ident::Invite(tok.clone()), 2);
        let (j3, mut rx3) = join_dummy(&w, "p3", Ident::Invite(tok.clone()), 3);
        let (_, ep) = w.lease();
        let fr = |id: u32| Some(pb::FormRef { form_id: id, plugin_index: 0 });
        let cell = fr(0x984a);
        let orgnar = fr(0x0001_3483);

        // Place p1 at (0,0,0), p2 nearby at (200,0,0) <= 1400, p3 distant at (5000,0,0) > 1400.
        for (j, cid, x) in [(j1, 1, 0.0f32), (j2, 2, 200.0), (j3, 3, 5000.0)] {
            send_world_conn(
                &w,
                j,
                cid,
                1,
                ep,
                pb::CellChange {
                    player_id: j.player_id,
                    cell_or_ws: cell,
                    pos: Some(pb::Vec3 { x, y: 0.0, z: 0.0 }),
                    rot_z: 0.0,
                    via_load_door: false,
                    door_ref: None,
                }
                .into(),
            );
        }
        drain_msgs(&mut rx1);
        drain_msgs(&mut rx2);
        drain_msgs(&mut rx3);

        // P1 locks Orgnar & starts BG3 dialogue session -> nearby P2 auto-enrolled, distant P3 NOT enrolled.
        send_world_conn(&w, j1, 1, 2, ep, pb::DialogueLockRequest { npc_ref: orgnar, requester: 0 }.into());
        send_world_conn(
            &w,
            j1,
            1,
            3,
            ep,
            pb::DialogueSessionStart {
                session_id: 0,
                npc_ref: orgnar,
                speaker_player_id: j1.player_id,
                npc_name: "Orgnar".into(),
                listener_player_ids: vec![],
                auto_listen_nearby: true,
            }
            .into(),
        );
        let m1 = drain_msgs(&mut rx1);
        let sid = m1
            .iter()
            .find_map(|m| match m {
                Msg::DialogueSessionStart(s) => Some(s.session_id),
                _ => None,
            })
            .expect("P1 must receive DialogueSessionStart");
        assert_eq!(sid, 1);
        let m2 = drain_msgs(&mut rx2);
        assert!(m2.iter().any(|m| matches!(m, Msg::DialogueSessionStart(s) if s.session_id == sid && s.listener_player_ids == vec![j2.player_id] && s.npc_name == "Orgnar")));
        let m3 = drain_msgs(&mut rx3);
        assert!(m3.iter().any(|m| matches!(m, Msg::DialogueSessionStart(s) if s.session_id == sid && !s.listener_player_ids.contains(&j3.player_id))));

        // Admin JSON reports 1 active dialogue session.
        let aj = w.admin_json();
        assert_eq!(aj["active_dialogue_sessions"], 1);
        assert_eq!(aj["dialogue_sessions"][0]["npc_name"], "Orgnar");

        // P1 sends DialogueLine + DialogueChoices -> P2 gets them, distant P3 does not yet.
        let c0 = pb::DialogueChoice { topic_form: fr(0x101), topic_info_form: fr(0x201), prompt_text: "Ale".into(), said_before: false };
        let c1 = pb::DialogueChoice { topic_form: fr(0x102), topic_info_form: fr(0x202), prompt_text: "Rumors".into(), said_before: false };
        send_world_conn(
            &w,
            j1,
            1,
            4,
            ep,
            pb::DialogueLine {
                session_id: sid,
                npc_ref: orgnar,
                speaker_player_id: j1.player_id,
                topic_form: fr(0x100),
                topic_info_form: fr(0x200),
                response_index: 0,
                subtitle_text: "Welcome to the Sleeping Giant Inn.".into(),
                duration_ms: 2500,
                emotion_type: 1,
            }
            .into(),
        );
        send_world_conn(
            &w,
            j1,
            1,
            5,
            ep,
            pb::DialogueChoices { session_id: sid, npc_ref: orgnar, choices: vec![c0.clone(), c1.clone()] }.into(),
        );
        let m2 = drain_msgs(&mut rx2);
        assert!(m2.iter().any(|m| matches!(m, Msg::DialogueLine(l) if l.subtitle_text.contains("Sleeping Giant"))));
        assert!(m2.iter().any(|m| matches!(m, Msg::DialogueChoices(c) if c.choices.len() == 2)));
        assert!(drain_msgs(&mut rx3).is_empty());

        // Distant P3 sends DialogueLockRequest(Orgnar) -> granted=false AND auto-enrolled with full catch-up!
        send_world_conn(&w, j3, 3, 2, ep, pb::DialogueLockRequest { npc_ref: orgnar, requester: 0 }.into());
        let m3 = drain_msgs(&mut rx3);
        assert!(m3.iter().any(|m| matches!(m, Msg::DialogueLockGrant(g) if !g.granted && g.player_id == j1.player_id)));
        assert!(m3.iter().any(|m| matches!(m, Msg::DialogueSessionStart(s) if s.session_id == sid && s.listener_player_ids.contains(&j3.player_id))));
        assert!(m3.iter().any(|m| matches!(m, Msg::DialogueLine(l) if l.subtitle_text.contains("Sleeping Giant"))));
        assert!(m3.iter().any(|m| matches!(m, Msg::DialogueChoices(c) if c.choices.len() == 2)));
        drain_msgs(&mut rx1);
        drain_msgs(&mut rx2);

        // Non-speaker P2 sending DialogueLine -> rejected cleanly with Notice(REJECTED_MESSAGE).
        send_world_conn(
            &w,
            j2,
            2,
            2,
            ep,
            pb::DialogueLine { session_id: sid, npc_ref: orgnar, subtitle_text: "spoof".into(), ..Default::default() }.into(),
        );
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::Notice(n) if n.code == pb::NoticeCode::RejectedMessage as i32)));
        assert!(drain_msgs(&mut rx3).is_empty());

        // Voting: invalid vote rejected; valid votes from P2 & P3 fanned out to speaker P1 and listeners.
        send_world_conn(&w, j2, 2, 3, ep, pb::DialogueVote { session_id: sid, voter_player_id: 0, topic_form: fr(0x999), topic_info_form: fr(0x999) }.into());
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::Notice(n) if n.code == pb::NoticeCode::RejectedMessage as i32)));
        send_world_conn(&w, j2, 2, 4, ep, pb::DialogueVote { session_id: sid, voter_player_id: 0, topic_form: fr(0x101), topic_info_form: fr(0x201) }.into());
        send_world_conn(&w, j3, 3, 3, ep, pb::DialogueVote { session_id: sid, voter_player_id: 0, topic_form: fr(0x102), topic_info_form: fr(0x202) }.into());
        let m1 = drain_msgs(&mut rx1);
        assert!(m1.iter().any(|m| matches!(m, Msg::DialogueVote(v) if v.voter_player_id == j2.player_id && v.topic_form == fr(0x101))));
        assert!(m1.iter().any(|m| matches!(m, Msg::DialogueVote(v) if v.voter_player_id == j3.player_id && v.topic_form == fr(0x102))));
        drain_msgs(&mut rx2);
        drain_msgs(&mut rx3);

        // P1 picks choice -> listeners see DialogueChoicePicked.
        send_world_conn(
            &w,
            j1,
            1,
            6,
            ep,
            pb::DialogueChoicePicked { session_id: sid, speaker_player_id: j1.player_id, topic_form: fr(0x102), topic_info_form: fr(0x202), prompt_text: "Rumors".into() }.into(),
        );
        assert!(drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::DialogueChoicePicked(p) if p.prompt_text == "Rumors")));
        assert!(drain_msgs(&mut rx3).iter().any(|m| matches!(m, Msg::DialogueChoicePicked(p) if p.prompt_text == "Rumors")));

        // P2 opts out via DialogueListenToggle(false) -> next line only goes to P3.
        send_world_conn(&w, j2, 2, 5, ep, pb::DialogueListenToggle { session_id: sid, npc_ref: orgnar, player_id: 0, listening: false }.into());
        drain_msgs(&mut rx1);
        drain_msgs(&mut rx2);
        drain_msgs(&mut rx3);
        send_world_conn(
            &w,
            j1,
            1,
            7,
            ep,
            pb::DialogueLine { session_id: sid, npc_ref: orgnar, subtitle_text: "Heard about Helgen?".into(), ..Default::default() }.into(),
        );
        assert!(!drain_msgs(&mut rx2).iter().any(|m| matches!(m, Msg::DialogueLine(_))));
        assert!(drain_msgs(&mut rx3).iter().any(|m| matches!(m, Msg::DialogueLine(l) if l.subtitle_text.contains("Helgen"))));

        // P1 disconnects -> DialogueSessionEnd + DialogueLockRelease broadcast, admin count drops to 0.
        w.disconnect(j1.player_id, 1, pb::LeftReason::Quit);
        let m2 = drain_msgs(&mut rx2);
        assert!(m2.iter().any(|m| matches!(m, Msg::DialogueSessionEnd(e) if e.session_id == sid)));
        assert!(m2.iter().any(|m| matches!(m, Msg::DialogueLockRelease(_))));
        assert_eq!(w.admin_json()["active_dialogue_sessions"], 0);

        let _ = std::fs::remove_dir_all(&dir);
    }
}
