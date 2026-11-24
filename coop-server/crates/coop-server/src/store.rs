//! On-disk layout under `data_dir` (COOP-PLAN v2 §4.3):
//!
//! ```text
//! players.json                              player registry (token hashes only)
//! invites.json                              hashed invite tokens
//! tls/cert.pem, tls/key.pem                 self-signed cert (key 0600)
//! worlds/<name>/world.json                  id, compat hash, lease epoch, snapshot list, state
//! worlds/<name>/snapshots/<rev>.ess.zst     opaque snapshot from the authority (+ <rev>.meta.json)
//! worlds/<name>/deltas/<from_seq>.log       append-only framed Envelopes (u32 LE len + Envelope)
//! worlds/<name>/characters/<pid>/<rev>.pb   CharacterRecord history, `current` holds the newest rev
//! worlds/<name>/characters/<pid>/binding.json immutable world-character identity & lock metadata
//! worlds/<name>/uploads/<id>.part|.json     resumable partial snapshot uploads
//! worlds/<name>/events.log                  JSON lines: joins, leaves, lease changes, commits
//! ```
//! Metadata writes are atomic (temp file + fsync + rename); a crash before the rename
//! leaves the previous version intact.

use crate::auth::hex32;
use coop_proto::pb::Envelope;
use prost::Message;
use anyhow::{Context, Result};
use serde::{Deserialize, Serialize};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};

pub fn atomic_write_mode(path: &Path, data: &[u8], mode: u32) -> Result<()> {
    use std::os::unix::fs::OpenOptionsExt;
    let dir = path.parent().unwrap_or(Path::new("."));
    std::fs::create_dir_all(dir)?;
    let tmp = dir.join(format!(
        ".{}.tmp{}",
        path.file_name().and_then(|s| s.to_str()).unwrap_or("f"),
        std::process::id()
    ));
    {
        let mut f = std::fs::OpenOptions::new()
            .write(true)
            .create(true)
            .truncate(true)
            .mode(mode)
            .open(&tmp)
            .with_context(|| format!("create {}", tmp.display()))?;
        f.write_all(data)?;
        f.sync_all()?;
    }
    std::fs::rename(&tmp, path).with_context(|| format!("rename to {}", path.display()))?;
    if let Ok(d) = std::fs::File::open(dir) {
        let _ = d.sync_all();
    }
    Ok(())
}

pub fn atomic_write(path: &Path, data: &[u8]) -> Result<()> {
    atomic_write_mode(path, data, 0o600)
}


/// Cached game-level metadata extracted from a validated `TESV_SAVEGAME` `.ess` snapshot.
#[derive(Clone, Debug, Serialize, Deserialize, PartialEq)]
pub struct EssSummary {
    pub player_name: String,
    pub player_level: u32,
    pub player_location: String,
    pub game_hour: Option<f32>,
    pub timescale: Option<f32>,
    pub form_version: u8,
    pub plugin_count: usize,
    pub esl_count: usize,
    pub plugin_compat_hash: String,
    pub decompressed_bytes: usize,
    pub coop_ready: bool,
}

/// Immutable per-world character identity binding metadata (COOP-PLAN §0 Decision 10 & §6.6).
///
/// Stored atomically at `worlds/<name>/characters/<pid>/binding.json` so world backups and
/// verified rollbacks capture and restore character locks alongside `<rev>.pb` revisions.
#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct CharacterBinding {
    pub player_id: u32,
    pub character_name: String,
    pub race_editor_id: String,
    pub sex: String,
    pub bound_at: u64,
    #[serde(default)]
    pub updated_at: u64,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub bound_plugin_compat_hash: Option<String>,
    pub locked: bool,
    #[serde(default)]
    pub level: u32,
    #[serde(default)]
    pub current_rev: u64,
    #[serde(default)]
    pub ref_changeform_bytes: usize,
    #[serde(default)]
    pub base_changeform_bytes: usize,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub location_name: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub in_sleeping_giant_inn: Option<bool>,
}

impl CharacterBinding {
    pub fn matches_identity(&self, name: &str, race_editor_id: &str, sex: &str) -> bool {
        self.character_name == name
            && self.race_editor_id == race_editor_id
            && self.sex == sex
    }
}

/// Canonical sex string derived from `CharacterRecord.app.female`.
pub fn character_sex(rec: &coop_proto::pb::CharacterRecord) -> &'static str {
    match rec.app.as_ref() {
        Some(a) if a.female => "female",
        _ => "male",
    }
}

/// Returns `true` iff `b` is a 32-byte non-zero SHA-256 hash.
pub fn is_nonzero_hash_bytes(b: &[u8]) -> bool {
    b.len() == 32 && b.iter().any(|&x| x != 0)
}

/// Returns `true` iff `s` is a 64-char hex non-zero SHA-256 hash.
pub fn is_nonzero_hash_hex(s: &str) -> bool {
    s.len() == 64 && s.bytes().any(|b| b != b'0')
}

/// Returns `true` if a `CharacterRecord` places the character inside Riverwood's Sleeping Giant Inn.
pub fn record_in_sleeping_giant_inn(rec: &coop_proto::pb::CharacterRecord) -> bool {
    let by_cell = rec
        .last_cell
        .as_ref()
        .map(|c| c.plugin_index == 0 && c.form_id == coop_ess::SLEEPING_GIANT_INN_CELL_FORM_ID)
        .unwrap_or(false);
    by_cell || rec.location_name.trim().eq_ignore_ascii_case("Sleeping Giant Inn")
}

impl EssSummary {
    pub fn from_parsed(ess: &coop_ess::ParsedEss) -> Self {
        let rep = coop_ess::build_report(ess, None);
        EssSummary {
            player_name: rep.player_name,
            player_level: rep.player_level,
            player_location: rep.player_location,
            game_hour: rep.game_hour,
            timescale: rep.time_scale,
            form_version: rep.form_version,
            plugin_count: rep.plugin_count,
            esl_count: rep.esl_count,
            plugin_compat_hash: rep.plugin_compat_hash,
            decompressed_bytes: rep.decompressed_body_size,
            coop_ready: rep.coop_ready,
        }
    }
}

#[derive(Clone, Debug, Serialize, Deserialize, PartialEq)]
pub struct SnapMeta {
    pub rev: u64,
    pub size: u64,
    #[serde(with = "hex32")]
    pub sha256: [u8; 32],
    pub lease_epoch: u64,
    pub covers_delta_seq: u64,
    pub uploader: u32,
    pub committed_unix: u64,
    pub game_hour: Option<f32>,
    pub days_passed: Option<u32>,
    pub net_ids: usize,
    #[serde(default)]
    pub bad: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub ess: Option<EssSummary>,
}

fn default_one() -> u64 {
    1
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct WorldMeta {
    pub format: u32,
    pub world_id: u64,
    pub name: String,
    pub created_unix: u64,
    /// Fixed by the first join (or at creation); later joins must match.
    pub compat_hash_hex: Option<String>,
    pub locked: bool,
    /// Last granted lease epoch (persisted before every grant: fencing survives restarts).
    pub lease_epoch: u64,
    /// Retained snapshots, ascending by rev.
    pub snapshots: Vec<SnapMeta>,
    pub next_rev: u64,
    pub next_upload_id: u64,
    /// Monotonic ID for durable ItemGrant records (persisted across restarts).
    #[serde(default = "default_one")]
    pub next_grant_id: u64,
    /// Per-world gameplay settings (backwards-compatible with older `world.json`).
    #[serde(default)]
    pub settings: crate::config::WorldSettings,
}

impl WorldMeta {
    pub fn new(world_id: u64, name: &str) -> WorldMeta {
        WorldMeta {
            format: 1,
            world_id,
            name: name.into(),
            created_unix: crate::auth::now_unix(),
            compat_hash_hex: None,
            locked: false,
            lease_epoch: 0,
            snapshots: Vec::new(),
            next_rev: 1,
            next_upload_id: 1,
            next_grant_id: 1,
            settings: crate::config::WorldSettings::default(),
        }
    }
    /// Newest snapshot not marked bad.
    pub fn current(&self) -> Option<&SnapMeta> {
        self.snapshots.iter().rev().find(|s| !s.bad)
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct UploadRec {
    pub id: u64,
    pub player_id: u32,
    pub base_rev: u64,
    pub lease_epoch: u64,
    pub covers_delta_seq: u64,
    pub size: u64,
    #[serde(with = "hex32")]
    pub sha256: [u8; 32],
    pub game_hour: Option<f32>,
    pub days_passed: Option<u32>,
    pub net_ids: usize,
    pub touched_unix: u64,
}

#[derive(Clone, Debug)]
pub struct WorldStore {
    pub dir: PathBuf,
}

impl WorldStore {
    pub fn new(data_dir: &Path, name: &str) -> WorldStore {
        WorldStore { dir: data_dir.join("worlds").join(name) }
    }
    pub fn meta_path(&self) -> PathBuf {
        self.dir.join("world.json")
    }
    pub fn snapshot(&self, rev: u64) -> PathBuf {
        self.dir.join("snapshots").join(format!("{rev}.ess.zst"))
    }
    pub fn snapshot_meta(&self, rev: u64) -> PathBuf {
        self.dir.join("snapshots").join(format!("{rev}.meta.json"))
    }
    pub fn delta_dir(&self) -> PathBuf {
        self.dir.join("deltas")
    }
    pub fn delta_log(&self, from_seq: u64) -> PathBuf {
        self.delta_dir().join(format!("{from_seq}.log"))
    }
    pub fn char_dir(&self, pid: u32) -> PathBuf {
        self.dir.join("characters").join(pid.to_string())
    }
    pub fn upload_part(&self, id: u64) -> PathBuf {
        self.dir.join("uploads").join(format!("{id}.part"))
    }
    pub fn upload_meta(&self, id: u64) -> PathBuf {
        self.dir.join("uploads").join(format!("{id}.json"))
    }

    pub fn load_meta(&self) -> Result<WorldMeta> {
        let b = std::fs::read(self.meta_path()).with_context(|| format!("read {}", self.meta_path().display()))?;
        let mut m: WorldMeta = serde_json::from_slice(&b).context("parse world.json")?;
        m.settings.sanitize();
        Ok(m)
    }
    pub fn save_meta(&self, m: &WorldMeta) -> Result<()> {
        atomic_write(&self.meta_path(), &serde_json::to_vec_pretty(m)?)
    }

    pub fn event(&self, kind: &str, detail: serde_json::Value) {
        let line = serde_json::json!({"t": crate::auth::now_unix(), "kind": kind, "detail": detail});
        let _ = std::fs::create_dir_all(&self.dir);
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(self.dir.join("events.log")) {
            let _ = writeln!(f, "{line}");
        }
    }

    /// Delta log files sorted by their first seq.
    pub fn delta_files(&self) -> Vec<(u64, PathBuf)> {
        let mut v: Vec<(u64, PathBuf)> = std::fs::read_dir(self.delta_dir())
            .into_iter()
            .flatten()
            .flatten()
            .filter_map(|e| {
                let p = e.path();
                let n = p.file_name()?.to_str()?.strip_suffix(".log")?.parse::<u64>().ok()?;
                Some((n, p))
            })
            .collect();
        v.sort();
        v
    }

    /// Load all deltas with seq > `after`. A torn tail of the newest file is truncated.
    pub fn load_deltas(&self, after: u64) -> Result<Vec<Envelope>> {
        let files = self.delta_files();
        let mut out = Vec::new();
        for (i, (_, p)) in files.iter().enumerate() {
            let data = std::fs::read(p)?;
            let mut pos = 0usize;
            while pos + 4 <= data.len() {
                let len = u32::from_le_bytes(data[pos..pos + 4].try_into().unwrap()) as usize;
                if len == 0 || pos + 4 + len > data.len() {
                    break;
                }
                match Envelope::decode(&data[pos + 4..pos + 4 + len]) {
                    Ok(env) => {
                        if env.delta_seq > after {
                            out.push(env);
                        }
                    }
                    Err(_) => break,
                }
                pos += 4 + len;
            }
            if pos != data.len() {
                if i + 1 == files.len() {
                    tracing::warn!(file = %p.display(), "truncating torn delta log tail");
                    let f = std::fs::OpenOptions::new().write(true).open(p)?;
                    f.set_len(pos as u64)?;
                } else {
                    anyhow::bail!("corrupt delta log {}", p.display());
                }
            }
        }
        out.sort_by_key(|e| e.delta_seq);
        Ok(out)
    }

    /// Append one accepted delta (fsync).
    pub fn append_delta(&self, file_from_seq: u64, env: &Envelope) -> Result<()> {
        let p = self.delta_log(file_from_seq);
        std::fs::create_dir_all(self.delta_dir())?;
        let mut f = std::fs::OpenOptions::new().create(true).append(true).open(&p)?;
        f.write_all(&coop_proto::frame::encode_frame(env))?;
        f.sync_data()?;
        Ok(())
    }

    /// Delete delta files that only hold seqs <= `upto` (needed by no retained snapshot).
    pub fn prune_deltas(&self, upto: u64) {
        let files = self.delta_files();
        for (i, (_, p)) in files.iter().enumerate() {
            // A file's range ends where the next file starts.
            if let Some((next_from, _)) = files.get(i + 1) {
                if next_from.saturating_sub(1) <= upto {
                    let _ = std::fs::remove_file(p);
                }
            }
        }
    }

    pub fn char_current(&self, pid: u32) -> Option<u64> {
        std::fs::read_to_string(self.char_dir(pid).join("current")).ok()?.trim().parse().ok()
    }
    pub fn char_path(&self, pid: u32, rev: u64) -> PathBuf {
        self.char_dir(pid).join(format!("{rev}.pb"))
    }
    pub fn char_binding_path(&self, pid: u32) -> PathBuf {
        self.char_dir(pid).join("binding.json")
    }
    pub fn load_character_binding(&self, pid: u32) -> Result<Option<CharacterBinding>> {
        let p = self.char_binding_path(pid);
        match std::fs::read(&p) {
            Ok(bytes) => {
                let b: CharacterBinding = serde_json::from_slice(&bytes)
                    .with_context(|| format!("parse {}", p.display()))?;
                Ok(Some(b))
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
            Err(e) => Err(e).with_context(|| format!("read {}", p.display())),
        }
    }
    pub fn save_character_binding(&self, pid: u32, binding: &CharacterBinding) -> Result<()> {
        atomic_write(&self.char_binding_path(pid), &serde_json::to_vec_pretty(binding)?)
    }
    pub fn load_character_record(&self, pid: u32) -> Result<Option<(u64, coop_proto::pb::CharacterRecord)>> {
        let Some(rev) = self.char_current(pid) else {
            return Ok(None);
        };
        let p = self.char_path(pid, rev);
        match std::fs::read(&p) {
            Ok(bytes) => {
                let rec = coop_proto::pb::CharacterRecord::decode(&bytes[..])
                    .with_context(|| format!("decode {}", p.display()))?;
                Ok(Some((rev, rec)))
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
            Err(e) => Err(e).with_context(|| format!("read {}", p.display())),
        }
    }
    pub fn list_character_pids(&self) -> Vec<u32> {
        let mut pids: Vec<u32> = std::fs::read_dir(self.dir.join("characters"))
            .into_iter()
            .flatten()
            .flatten()
            .filter_map(|e| {
                if !e.path().is_dir() {
                    return None;
                }
                e.file_name().to_str()?.parse::<u32>().ok()
            })
            .collect();
        pids.sort_unstable();
        pids
    }
    pub fn store_character(&self, pid: u32, rev: u64, bytes: &[u8], keep: u32) -> Result<()> {
        atomic_write(&self.char_path(pid, rev), bytes)?;
        atomic_write(&self.char_dir(pid).join("current"), rev.to_string().as_bytes())?;
        let mut revs: Vec<u64> = std::fs::read_dir(self.char_dir(pid))?
            .flatten()
            .filter_map(|e| e.file_name().to_str()?.strip_suffix(".pb")?.parse().ok())
            .collect();
        revs.sort();
        while revs.len() > keep as usize {
            let r = revs.remove(0);
            let _ = std::fs::remove_file(self.char_path(pid, r));
        }
        Ok(())
    }
}

/// SHA-256 of a file (streaming, never whole in RAM).
pub fn sha256_file(p: &Path) -> Result<[u8; 32]> {
    use sha2::{Digest, Sha256};
    let mut f = std::fs::File::open(p)?;
    let mut h = Sha256::new();
    let mut buf = vec![0u8; 1 << 16];
    loop {
        let n = f.read(&mut buf)?;
        if n == 0 {
            break;
        }
        h.update(&buf[..n]);
    }
    Ok(h.finalize().into())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp() -> PathBuf {
        std::env::temp_dir().join(format!("coopstore-{}", rand::random::<u64>()))
    }

    #[test]
    fn delta_log_roundtrip_torn_tail_and_prune() {
        let d = tmp();
        let s = WorldStore::new(&d, "w");
        for seq in 1..=3 {
            s.append_delta(1, &Envelope { delta_seq: seq, r#type: 70, ..Default::default() }).unwrap();
        }
        s.append_delta(4, &Envelope { delta_seq: 4, r#type: 70, ..Default::default() }).unwrap();
        // torn tail on the newest file (crash mid-append)
        let mut f = std::fs::OpenOptions::new().append(true).open(s.delta_log(4)).unwrap();
        f.write_all(&[9, 0, 0, 0, 1]).unwrap();
        drop(f);
        let all = s.load_deltas(0).unwrap();
        assert_eq!(all.iter().map(|e| e.delta_seq).collect::<Vec<_>>(), vec![1, 2, 3, 4]);
        assert_eq!(s.load_deltas(2).unwrap().len(), 2);
        s.prune_deltas(3);
        assert_eq!(s.delta_files().len(), 1);
        assert_eq!(s.load_deltas(0).unwrap().len(), 1);
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn atomic_write_crash_before_rename_keeps_old() {
        let d = tmp();
        let p = d.join("world.json");
        atomic_write(&p, b"old").unwrap();
        // Simulate a crash after writing the temp file but before rename.
        std::fs::write(d.join(".world.json.tmp99999"), b"new-partial").unwrap();
        assert_eq!(std::fs::read(&p).unwrap(), b"old");
        atomic_write(&p, b"new").unwrap();
        assert_eq!(std::fs::read(&p).unwrap(), b"new");
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn character_retention() {
        let d = tmp();
        let s = WorldStore::new(&d, "w");
        let b = CharacterBinding {
            player_id: 7,
            character_name: "Lydia".into(),
            race_editor_id: "NordRace".into(),
            sex: "female".into(),
            bound_at: 100,
            updated_at: 100,
            bound_plugin_compat_hash: None,
            locked: true,
            level: 10,
            current_rev: 1,
            ref_changeform_bytes: 256,
            base_changeform_bytes: 64,
            location_name: Some("Sleeping Giant Inn".into()),
            in_sleeping_giant_inn: Some(true),
        };
        s.save_character_binding(7, &b).unwrap();
        for r in 1..=5 {
            s.store_character(7, r, &[r as u8], 3).unwrap();
        }
        assert_eq!(s.char_current(7), Some(5));
        assert!(!s.char_path(7, 2).exists());
        assert!(s.char_path(7, 3).exists());
        // Retention pruning must never delete binding.json.
        assert_eq!(s.load_character_binding(7).unwrap(), Some(b));
        assert_eq!(s.list_character_pids(), vec![7]);
        std::fs::remove_dir_all(&d).unwrap();
    }
}
