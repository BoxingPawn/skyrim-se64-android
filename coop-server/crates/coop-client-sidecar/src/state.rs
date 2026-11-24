//! Atomic client state persistence (`player_token` & `snapshot_cache/`).

use anyhow::{Context, Result};
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};

#[derive(Clone, Debug)]
pub struct StateStore {
    root: PathBuf,
}

impl StateStore {
    pub fn new(root: PathBuf) -> Self {
        Self { root }
    }

    pub fn snapshot_cache_dir(&self) -> PathBuf {
        self.root.join("snapshot_cache")
    }

    fn token_path(&self, world: &str) -> PathBuf {
        let safe: String = world
            .chars()
            .map(|c| if c.is_ascii_alphanumeric() || c == '-' || c == '_' { c } else { '_' })
            .collect();
        let name = if safe.is_empty() { "default".to_string() } else { safe };
        self.root.join(format!("player_token.{name}.hex"))
    }

    pub fn ensure_dirs(&self) -> Result<()> {
        std::fs::create_dir_all(&self.root).with_context(|| format!("mkdir {}", self.root.display()))?;
        std::fs::create_dir_all(self.snapshot_cache_dir())
            .with_context(|| format!("mkdir {}", self.snapshot_cache_dir().display()))?;
        Ok(())
    }

    /// Load a previously persisted 32-byte rotated player token for `world`, if present and valid.
    pub fn load_player_token(&self, world: &str) -> Option<[u8; 32]> {
        let p = self.token_path(world);
        let raw = std::fs::read_to_string(p).ok()?;
        let bytes = hex::decode(raw.trim()).ok()?;
        bytes.try_into().ok()
    }

    /// Atomically persist the rotated 32-byte player token (`0600`, fsync + rename).
    pub fn save_player_token(&self, world: &str, token: &[u8; 32]) -> Result<PathBuf> {
        self.ensure_dirs()?;
        let dst = self.token_path(world);
        let tmp = self.root.join(format!(
            ".player_token.{}.tmp-{}",
            std::process::id(),
            rand::random::<u32>()
        ));
        write_atomic_file(&tmp, &dst, hex::encode(token).as_bytes(), 0o600)?;
        Ok(dst)
    }

    /// Remove a rejected/revoked player token so the sidecar can fall back to the invite token.
    pub fn clear_player_token(&self, world: &str) {
        let _ = std::fs::remove_file(self.token_path(world));
    }

    pub fn cached_snapshot_path(&self, rev: u64) -> Option<PathBuf> {
        let p = self.snapshot_cache_dir().join(format!("snap-{rev}.ess.zst"));
        if p.is_file() {
            Some(p)
        } else {
            None
        }
    }
}

pub fn write_atomic_file(tmp: &Path, dst: &Path, bytes: &[u8], mode: u32) -> Result<()> {
    use std::io::Write;
    if let Some(parent) = dst.parent() {
        std::fs::create_dir_all(parent).with_context(|| format!("mkdir {}", parent.display()))?;
    }
    let mut f = std::fs::File::create(tmp).with_context(|| format!("create {}", tmp.display()))?;
    f.write_all(bytes)?;
    f.sync_all()?;
    drop(f);
    std::fs::set_permissions(tmp, std::fs::Permissions::from_mode(mode))?;
    std::fs::rename(tmp, dst).with_context(|| format!("rename {} -> {}", tmp.display(), dst.display()))?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn atomic_token_roundtrip_and_clear() {
        let dir = std::env::temp_dir().join(format!("coop-client-state-{}", rand::random::<u64>()));
        let st = StateStore::new(dir.clone());
        assert!(st.load_player_token("default").is_none());
        let tok = [0x42u8; 32];
        let p = st.save_player_token("default", &tok).unwrap();
        let mode = std::fs::metadata(&p).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o600);
        assert_eq!(st.load_player_token("default"), Some(tok));
        st.clear_player_token("default");
        assert!(st.load_player_token("default").is_none());
        let _ = std::fs::remove_dir_all(&dir);
    }
}
