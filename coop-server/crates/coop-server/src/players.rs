//! Player registry (`players.json`): long-lived player tokens stored as SHA-256 hashes,
//! rotated on every join, revocable; bans and the preferred-authority pin.

use crate::auth::{ct_eq32, hex32, now_unix, random_bytes, sha256};
use anyhow::{Context, Result};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

/// Player ids at or above this are reserved for world-host instances.
pub const WORLD_HOST_PID: u32 = 1_000_000;

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct PlayerRec {
    pub name: String,
    #[serde(with = "hex32")]
    pub token_hash: [u8; 32],
    pub created_unix: u64,
    pub last_seen_unix: u64,
    pub banned: bool,
    /// Revoked tokens cannot join until re-invited.
    pub revoked: bool,
    pub preferred_authority: bool,
    /// Connection generation, increments on every join (Envelope.sender_conn_gen).
    pub conn_gen: u32,
    pub platform: String,
}

#[derive(Debug, Default, Serialize, Deserialize)]
pub struct Players {
    pub next_id: u32,
    pub players: BTreeMap<u32, PlayerRec>,
    #[serde(skip)]
    path: Option<PathBuf>,
}

impl Players {
    pub fn load(path: &Path) -> Result<Players> {
        let mut p: Players = match std::fs::read(path) {
            Ok(b) => serde_json::from_slice(&b).with_context(|| format!("parse {}", path.display()))?,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Players::default(),
            Err(e) => return Err(e.into()),
        };
        if p.next_id == 0 {
            p.next_id = 1;
        }
        p.path = Some(path.to_path_buf());
        Ok(p)
    }

    pub fn save(&self) -> Result<()> {
        if let Some(p) = &self.path {
            crate::store::atomic_write(p, &serde_json::to_vec_pretty(self)?)?;
        }
        Ok(())
    }

    /// Constant-time lookup over all players (no early exit).
    pub fn find_by_token(&self, token: &[u8]) -> Option<u32> {
        let h = sha256(token);
        let mut found = None;
        for (id, p) in &self.players {
            if ct_eq32(&p.token_hash, &h) && found.is_none() {
                found = Some(*id);
            }
        }
        found
    }

    pub fn register(&mut self, name: &str, platform: &str) -> (u32, [u8; 32]) {
        let id = self.next_id;
        self.next_id += 1;
        let tok = random_bytes::<32>();
        let now = now_unix();
        self.players.insert(
            id,
            PlayerRec {
                name: name.into(),
                token_hash: sha256(&tok),
                created_unix: now,
                last_seen_unix: now,
                banned: false,
                revoked: false,
                preferred_authority: false,
                conn_gen: 0,
                platform: platform.into(),
            },
        );
        (id, tok)
    }

    /// Rotate the token of `id` (on join). Returns the new token and the new connection generation.
    pub fn rotate(&mut self, id: u32, name: &str, platform: &str) -> Option<([u8; 32], u32)> {
        let p = self.players.get_mut(&id)?;
        let tok = random_bytes::<32>();
        p.token_hash = sha256(&tok);
        p.last_seen_unix = now_unix();
        p.conn_gen = p.conn_gen.wrapping_add(1);
        p.name = name.into();
        p.platform = platform.into();
        Some((tok, p.conn_gen))
    }

    pub fn registered(&self) -> usize {
        self.players.len()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn token_lifecycle() {
        let mut p = Players::default();
        let (id, t1) = p.register("a", "bot");
        assert_eq!(p.find_by_token(&t1), Some(id));
        let (t2, gen) = p.rotate(id, "a", "bot").unwrap();
        assert_eq!(gen, 1);
        assert_eq!(p.find_by_token(&t1), None, "old token invalid after rotation");
        assert_eq!(p.find_by_token(&t2), Some(id));
        let json = serde_json::to_string(&p).unwrap();
        assert!(!json.contains(&hex::encode(t2)), "plain token never stored");
    }
}
