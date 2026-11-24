//! Atomic, SHA-256-manifested world backups and fail-closed verified rollback (S2).
//!
//! Layout under `<world_dir>/backups/<backup_id>/`:
//! - `manifest.json`: format version, timestamps, file list with sizes & SHA-256 digests, and
//!   `manifest_sha256` covering the sorted canonical file list.
//! - `world.json`, `snapshots/*`, `deltas/*`, `characters/**`, `pending_grants/*`
//!
//! Creation stages everything in `.tmp-<backup_id>-<pid>/`, fsyncs, and atomically renames
//! into `<backup_id>/`. Rollback verifies every file's SHA-256 and `manifest_sha256` before
//! touching a single live file, requires the world to be maintenance-locked, swaps directories
//! atomically, and bumps `lease_epoch`.

use crate::store::{atomic_write, sha256_file, WorldMeta, WorldStore};
use anyhow::{Context, Result};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::BTreeSet;
use std::io::Write;
use std::path::{Component, Path, PathBuf};

const BACKUP_SUBDIRS: [&str; 4] = ["snapshots", "deltas", "characters", "pending_grants"];

#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct BackupFileEntry {
    pub path: String,
    pub size: u64,
    pub sha256: String,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct BackupManifest {
    pub format: u32,
    pub backup_id: String,
    pub world: String,
    pub created_at: u64,
    pub lease_epoch: u64,
    pub delta_seq: u64,
    pub snapshot_rev: u64,
    pub files: Vec<BackupFileEntry>,
    pub total_bytes: u64,
    pub manifest_sha256: String,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct BackupSummary {
    pub backup_id: String,
    pub created_at: u64,
    pub sha256: String,
    pub bytes: u64,
    pub snapshot_rev: u64,
    pub delta_seq: u64,
    pub lease_epoch: u64,
}

pub struct VerifiedBackup {
    pub manifest: BackupManifest,
    pub dir: PathBuf,
    pub world_meta: WorldMeta,
}

#[derive(Debug, thiserror::Error)]
pub enum BackupError {
    #[error("invalid backup_id")]
    InvalidId,
    #[error("backup not found: {0}")]
    NotFound(String),
    #[error("backup integrity check failed: {0}")]
    Corrupt(String),
    #[error("io error: {0}")]
    Io(#[from] anyhow::Error),
}

pub fn validate_backup_id(id: &str) -> Result<(), BackupError> {
    if id.is_empty()
        || id.len() > 64
        || !id.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
    {
        return Err(BackupError::InvalidId);
    }
    Ok(())
}

fn compute_manifest_sha(files: &[BackupFileEntry]) -> String {
    let mut sorted = files.to_vec();
    sorted.sort_by(|a, b| a.path.cmp(&b.path));
    let mut h = Sha256::new();
    for f in &sorted {
        h.update(f.path.as_bytes());
        h.update(b"\0");
        h.update(f.size.to_string().as_bytes());
        h.update(b"\0");
        h.update(f.sha256.as_bytes());
        h.update(b"\n");
    }
    hex::encode(h.finalize())
}

fn validate_rel_path(rel: &str) -> Result<PathBuf, BackupError> {
    if rel.is_empty() || rel.starts_with('/') || rel.contains('\\') {
        return Err(BackupError::Corrupt(format!("illegal path in manifest: {rel}")));
    }
    let p = Path::new(rel);
    let mut comps = Vec::new();
    for c in p.components() {
        match c {
            Component::Normal(s) => comps.push(s.to_string_lossy().to_string()),
            _ => return Err(BackupError::Corrupt(format!("non-normalized path in manifest: {rel}"))),
        }
    }
    let allowed = match comps.first().map(|s| s.as_str()) {
        Some("world.json") => comps.len() == 1,
        Some(dir) if BACKUP_SUBDIRS.contains(&dir) => comps.len() >= 2,
        _ => false,
    };
    if !allowed {
        return Err(BackupError::Corrupt(format!("disallowed path in manifest: {rel}")));
    }
    Ok(p.to_path_buf())
}

fn copy_file_sync(src: &Path, dst: &Path) -> Result<(u64, String)> {
    if let Some(parent) = dst.parent() {
        std::fs::create_dir_all(parent)?;
    }
    let mut r = std::fs::File::open(src).with_context(|| format!("open {}", src.display()))?;
    let mut w = std::fs::OpenOptions::new()
        .write(true)
        .create(true)
        .truncate(true)
        .open(dst)
        .with_context(|| format!("create {}", dst.display()))?;
    let mut h = Sha256::new();
    let mut buf = vec![0u8; 64 * 1024];
    let mut total = 0u64;
    loop {
        let n = std::io::Read::read(&mut r, &mut buf)?;
        if n == 0 {
            break;
        }
        w.write_all(&buf[..n])?;
        h.update(&buf[..n]);
        total += n as u64;
    }
    w.sync_all()?;
    Ok((total, hex::encode(h.finalize())))
}

fn collect_files(root: &Path, sub: &str, out: &mut Vec<String>) -> Result<()> {
    let dir = root.join(sub);
    if !dir.exists() {
        return Ok(());
    }
    fn walk(base: &Path, cur: &Path, out: &mut Vec<String>) -> Result<()> {
        let mut entries: Vec<_> = std::fs::read_dir(cur)?.flatten().collect();
        entries.sort_by_key(|e| e.file_name());
        for e in entries {
            let name = e.file_name();
            let Some(s) = name.to_str() else { continue };
            if s.starts_with('.') {
                continue;
            }
            let p = e.path();
            let ft = e.file_type()?;
            if ft.is_dir() {
                walk(base, &p, out)?;
            } else if ft.is_file() {
                let rel = p.strip_prefix(base)?.to_string_lossy().replace('\\', "/");
                out.push(rel);
            }
        }
        Ok(())
    }
    walk(root, &dir, out)
}

pub fn backups_dir(store: &WorldStore) -> PathBuf {
    store.dir.join("backups")
}

/// Create an atomic, SHA-256-manifested backup under `<world_dir>/backups/<backup_id>/`.
pub fn create_backup(store: &WorldStore, meta: &WorldMeta, delta_seq: u64, keep: u32) -> Result<BackupSummary> {
    let bdir = backups_dir(store);
    std::fs::create_dir_all(&bdir)?;
    let created_at = crate::auth::now_unix();
    let mut backup_id = format!("{created_at}-{:08x}", rand::random::<u32>());
    while bdir.join(&backup_id).exists() {
        backup_id = format!("{created_at}-{:08x}", rand::random::<u32>());
    }
    let stage = bdir.join(format!(".tmp-{backup_id}-{}", std::process::id()));
    if stage.exists() {
        let _ = std::fs::remove_dir_all(&stage);
    }
    std::fs::create_dir_all(&stage)?;

    let res = (|| -> Result<BackupSummary> {
        let mut rels = vec!["world.json".to_string()];
        for sub in BACKUP_SUBDIRS {
            collect_files(&store.dir, sub, &mut rels)?;
        }
        rels.sort();

        let mut files = Vec::with_capacity(rels.len());
        let mut total_bytes = 0u64;
        for rel in rels {
            let src = store.dir.join(&rel);
            let dst = stage.join(&rel);
            let (size, sha256) = copy_file_sync(&src, &dst)?;
            total_bytes += size;
            files.push(BackupFileEntry { path: rel, size, sha256 });
        }

        let manifest_sha256 = compute_manifest_sha(&files);
        let snap_rev = meta.current().map(|s| s.rev).unwrap_or(0);
        let manifest = BackupManifest {
            format: 1,
            backup_id: backup_id.clone(),
            world: meta.name.clone(),
            created_at,
            lease_epoch: meta.lease_epoch,
            delta_seq,
            snapshot_rev: snap_rev,
            files,
            total_bytes,
            manifest_sha256: manifest_sha256.clone(),
        };
        atomic_write(&stage.join("manifest.json"), &serde_json::to_vec_pretty(&manifest)?)?;
        if let Ok(d) = std::fs::File::open(&stage) {
            let _ = d.sync_all();
        }
        let final_dir = bdir.join(&backup_id);
        std::fs::rename(&stage, &final_dir).with_context(|| format!("commit backup {}", final_dir.display()))?;
        if let Ok(d) = std::fs::File::open(&bdir) {
            let _ = d.sync_all();
        }
        prune_backups(&bdir, keep);
        Ok(BackupSummary {
            backup_id,
            created_at,
            sha256: manifest_sha256,
            bytes: total_bytes,
            snapshot_rev: snap_rev,
            delta_seq,
            lease_epoch: meta.lease_epoch,
        })
    })();

    if res.is_err() {
        let _ = std::fs::remove_dir_all(&stage);
    }
    res
}

fn prune_backups(bdir: &Path, keep: u32) {
    let Ok(rd) = std::fs::read_dir(bdir) else { return };
    let mut items: Vec<(u64, String, PathBuf)> = Vec::new();
    for e in rd.flatten() {
        let name = e.file_name().to_string_lossy().to_string();
        if name.starts_with('.') || !e.path().is_dir() {
            continue;
        }
        let mp = e.path().join("manifest.json");
        if let Ok(bytes) = std::fs::read(&mp) {
            if let Ok(m) = serde_json::from_slice::<BackupManifest>(&bytes) {
                items.push((m.created_at, m.backup_id, e.path()));
            }
        }
    }
    items.sort_by(|a, b| a.0.cmp(&b.0).then_with(|| a.1.cmp(&b.1)));
    while items.len() > keep as usize {
        let (_, _, old) = items.remove(0);
        let _ = std::fs::remove_dir_all(&old);
    }
}

/// List available backups sorted newest-first.
pub fn list_backups(store: &WorldStore) -> Result<Vec<BackupSummary>> {
    let bdir = backups_dir(store);
    if !bdir.exists() {
        return Ok(Vec::new());
    }
    let mut out = Vec::new();
    for e in std::fs::read_dir(&bdir)? {
        let e = e?;
        let name = e.file_name().to_string_lossy().to_string();
        if name.starts_with('.') || !e.path().is_dir() {
            continue;
        }
        let mp = e.path().join("manifest.json");
        let Ok(bytes) = std::fs::read(&mp) else { continue };
        let Ok(m) = serde_json::from_slice::<BackupManifest>(&bytes) else { continue };
        out.push(BackupSummary {
            backup_id: m.backup_id,
            created_at: m.created_at,
            sha256: m.manifest_sha256,
            bytes: m.total_bytes,
            snapshot_rev: m.snapshot_rev,
            delta_seq: m.delta_seq,
            lease_epoch: m.lease_epoch,
        });
    }
    out.sort_by(|a, b| b.created_at.cmp(&a.created_at).then_with(|| b.backup_id.cmp(&a.backup_id)));
    Ok(out)
}

/// Verify a backup's manifest and every file's size and SHA-256 digest before touching live files.
pub fn verify_backup(store: &WorldStore, backup_id: &str) -> Result<VerifiedBackup, BackupError> {
    validate_backup_id(backup_id)?;
    let dir = backups_dir(store).join(backup_id);
    if !dir.is_dir() {
        return Err(BackupError::NotFound(backup_id.to_string()));
    }
    let mp = dir.join("manifest.json");
    let raw = std::fs::read(&mp).map_err(|e| BackupError::Corrupt(format!("missing manifest.json: {e}")))?;
    let manifest: BackupManifest = serde_json::from_slice(&raw)
        .map_err(|e| BackupError::Corrupt(format!("invalid manifest.json: {e}")))?;
    if manifest.format != 1 {
        return Err(BackupError::Corrupt(format!("unsupported backup format {}", manifest.format)));
    }
    if manifest.backup_id != backup_id {
        return Err(BackupError::Corrupt("manifest backup_id mismatch".into()));
    }
    let expected_msha = compute_manifest_sha(&manifest.files);
    if expected_msha != manifest.manifest_sha256 {
        return Err(BackupError::Corrupt("manifest_sha256 mismatch".into()));
    }

    let mut seen = BTreeSet::new();
    let mut sum_bytes = 0u64;
    for entry in &manifest.files {
        let rel = validate_rel_path(&entry.path)?;
        if !seen.insert(entry.path.clone()) {
            return Err(BackupError::Corrupt(format!("duplicate manifest entry {}", entry.path)));
        }
        let fp = dir.join(&rel);
        let md = std::fs::metadata(&fp)
            .map_err(|_| BackupError::Corrupt(format!("missing backup file {}", entry.path)))?;
        if !md.is_file() || md.len() != entry.size {
            return Err(BackupError::Corrupt(format!("size mismatch for {}", entry.path)));
        }
        let got_sha = hex::encode(
            sha256_file(&fp).map_err(|e| BackupError::Corrupt(format!("hash {}: {e}", entry.path)))?,
        );
        if got_sha != entry.sha256 {
            return Err(BackupError::Corrupt(format!("SHA-256 mismatch for {}", entry.path)));
        }
        sum_bytes = sum_bytes.saturating_add(entry.size);
    }
    if sum_bytes != manifest.total_bytes {
        return Err(BackupError::Corrupt("total_bytes mismatch".into()));
    }
    if !seen.contains("world.json") {
        return Err(BackupError::Corrupt("manifest missing world.json".into()));
    }

    // Reject unexpected files inside the backup directory.
    let mut actual_files = Vec::new();
    for sub in BACKUP_SUBDIRS {
        collect_files(&dir, sub, &mut actual_files)
            .map_err(|e| BackupError::Corrupt(format!("walk {sub}: {e}")))?;
    }
    for f in actual_files {
        if !seen.contains(&f) {
            return Err(BackupError::Corrupt(format!("unexpected file in backup: {f}")));
        }
    }

    let wm_bytes = std::fs::read(dir.join("world.json"))
        .map_err(|e| BackupError::Corrupt(format!("read world.json: {e}")))?;
    let world_meta: WorldMeta = serde_json::from_slice(&wm_bytes)
        .map_err(|e| BackupError::Corrupt(format!("parse world.json: {e}")))?;

    Ok(VerifiedBackup { manifest, dir, world_meta })
}

/// Atomically restore a verified backup into the live world directory, bumping `lease_epoch`
/// and keeping `locked = true`.
pub fn restore_verified(store: &WorldStore, v: &VerifiedBackup, current_live_epoch: u64) -> Result<WorldMeta> {
    let nonce = rand::random::<u32>();
    let pid = std::process::id();
    let stage = store.dir.join(format!(".restore-{pid}-{nonce:08x}"));
    let old_stash = store.dir.join(format!(".rollback-old-{pid}-{nonce:08x}"));
    std::fs::create_dir_all(&stage)?;

    let res = (|| -> Result<WorldMeta> {
        // Prepare all 4 managed subdirs in staging (empty if backup had none, so stale live files disappear).
        for sub in BACKUP_SUBDIRS {
            std::fs::create_dir_all(stage.join(sub))?;
        }
        for entry in &v.manifest.files {
            if entry.path == "world.json" {
                continue;
            }
            let src = v.dir.join(&entry.path);
            let dst = stage.join(&entry.path);
            let (sz, sha) = copy_file_sync(&src, &dst)?;
            anyhow::ensure!(sz == entry.size && sha == entry.sha256, "staging copy verification failed for {}", entry.path);
        }

        let mut restored_meta = v.world_meta.clone();
        restored_meta.lease_epoch = current_live_epoch.max(restored_meta.lease_epoch) + 1;
        restored_meta.locked = true;

        std::fs::create_dir_all(&old_stash)?;
        let mut swapped: Vec<&str> = Vec::new();
        let swap_res: Result<()> = (|| {
            for sub in BACKUP_SUBDIRS {
                let live = store.dir.join(sub);
                let backup_old = old_stash.join(sub);
                if live.exists() {
                    std::fs::rename(&live, &backup_old)
                        .with_context(|| format!("stash live {sub}"))?;
                }
                std::fs::rename(stage.join(sub), &live)
                    .with_context(|| format!("install restored {sub}"))?;
                swapped.push(sub);
            }
            // Clear stale partial uploads as well.
            let uploads = store.dir.join("uploads");
            if uploads.exists() {
                let _ = std::fs::rename(&uploads, old_stash.join("uploads"));
            }
            // Commit world.json atomically last.
            store.save_meta(&restored_meta)?;
            Ok(())
        })();

        if let Err(e) = swap_res {
            // Best-effort restore of previous live directories.
            for sub in swapped.into_iter().rev() {
                let live = store.dir.join(sub);
                let backup_old = old_stash.join(sub);
                let _ = std::fs::remove_dir_all(&live);
                if backup_old.exists() {
                    let _ = std::fs::rename(&backup_old, &live);
                }
            }
            return Err(e);
        }

        let _ = std::fs::remove_dir_all(&old_stash);
        let _ = std::fs::remove_dir_all(&stage);
        Ok(restored_meta)
    })();

    if res.is_err() {
        let _ = std::fs::remove_dir_all(&stage);
    }
    res
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::store::SnapMeta;
    use coop_proto::pb::Envelope;

    fn tmp() -> PathBuf {
        let d = std::env::temp_dir().join(format!("coopbackup-{}", rand::random::<u64>()));
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn backup_verify_corrupt_detection_and_restore() {
        let d = tmp();
        let s = WorldStore::new(&d, "w");
        let mut meta = WorldMeta::new(1, "w");
        meta.lease_epoch = 4;
        let snap_bytes = b"snapshot-rev-1-bytes";
        atomic_write(&s.snapshot(1), snap_bytes).unwrap();
        let sm = SnapMeta {
            rev: 1,
            size: snap_bytes.len() as u64,
            sha256: crate::auth::sha256(snap_bytes),
            lease_epoch: 4,
            covers_delta_seq: 1,
            uploader: 1,
            committed_unix: 100,
            game_hour: None,
            days_passed: None,
            net_ids: 0,
            bad: false,
            ess: None,
        };
        atomic_write(&s.snapshot_meta(1), &serde_json::to_vec(&sm).unwrap()).unwrap();
        meta.snapshots.push(sm);
        meta.next_rev = 2;
        s.save_meta(&meta).unwrap();
        s.append_delta(2, &Envelope { delta_seq: 2, r#type: 70, ..Default::default() }).unwrap();
        s.store_character(7, 1, b"char-v1", 10).unwrap();
        let bind_v1 = crate::store::CharacterBinding {
            player_id: 7,
            character_name: "Lydia".into(),
            race_editor_id: "NordRace".into(),
            sex: "female".into(),
            bound_at: 100,
            updated_at: 100,
            bound_plugin_compat_hash: None,
            locked: true,
            level: 5,
            current_rev: 1,
            ref_changeform_bytes: 256,
            base_changeform_bytes: 64,
            location_name: Some("Sleeping Giant Inn".into()),
            in_sleeping_giant_inn: Some(true),
        };
        s.save_character_binding(7, &bind_v1).unwrap();

        let sum = create_backup(&s, &meta, 2, 3).unwrap();
        assert!(sum.bytes > 0);
        assert_eq!(sum.sha256.len(), 64);

        // Mutate live state.
        s.append_delta(2, &Envelope { delta_seq: 3, r#type: 70, ..Default::default() }).unwrap();
        s.store_character(7, 2, b"char-v2", 10).unwrap();
        let mut bind_v2 = bind_v1.clone();
        bind_v2.character_name = "SwappedHero".into();
        bind_v2.locked = false;
        s.save_character_binding(7, &bind_v2).unwrap();
        meta.lease_epoch = 7;
        s.save_meta(&meta).unwrap();

        // Tamper with a copy -> verify rejects!
        let corrupt_id = format!("{}-corrupt", sum.backup_id);
        let src_dir = backups_dir(&s).join(&sum.backup_id);
        let bad_dir = backups_dir(&s).join(&corrupt_id);
        std::fs::create_dir_all(bad_dir.join("snapshots")).unwrap();
        for rel in ["manifest.json", "world.json", "snapshots/1.ess.zst"] {
            let _ = copy_file_sync(&src_dir.join(rel), &bad_dir.join(rel));
        }
        std::fs::write(bad_dir.join("snapshots/1.ess.zst"), b"TAMPERED-BYTES-00000").unwrap();
        assert!(matches!(verify_backup(&s, &corrupt_id), Err(BackupError::Corrupt(_))));
        let _ = std::fs::remove_dir_all(&bad_dir);

        // Valid backup verifies and restores exact state + bumps epoch > current_live_epoch.
        let v = verify_backup(&s, &sum.backup_id).unwrap();
        let restored = restore_verified(&s, &v, 7).unwrap();
        assert_eq!(restored.lease_epoch, 8);
        assert!(restored.locked);
        assert_eq!(s.load_deltas(0).unwrap().len(), 1);
        assert_eq!(s.char_current(7), Some(1));
        assert_eq!(std::fs::read(s.char_path(7, 1)).unwrap(), b"char-v1");
        assert_eq!(s.load_character_binding(7).unwrap(), Some(bind_v1));

        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn backup_retention_keeps_last_n() {
        let d = tmp();
        let s = WorldStore::new(&d, "w");
        let meta = WorldMeta::new(1, "w");
        s.save_meta(&meta).unwrap();
        for _ in 0..5 {
            create_backup(&s, &meta, 0, 2).unwrap();
        }
        let list = list_backups(&s).unwrap();
        assert_eq!(list.len(), 2);
        std::fs::remove_dir_all(&d).unwrap();
    }
}
