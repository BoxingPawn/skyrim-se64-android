//! Invite tokens, player resume tokens and the admin token.
//!
//! Tokens are random (invite 128 bit, resume 256 bit) and stored only as SHA-256 hashes.
//! Comparisons are constant-time over all stored entries.

use anyhow::{Context, Result};
use rand::RngCore;
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::path::{Path, PathBuf};
use subtle::ConstantTimeEq;

pub fn random_bytes<const N: usize>() -> [u8; N] {
    let mut b = [0u8; N];
    rand::rngs::OsRng.fill_bytes(&mut b);
    b
}

pub fn sha256(b: &[u8]) -> [u8; 32] {
    Sha256::digest(b).into()
}

pub fn ct_eq32(a: &[u8; 32], b: &[u8; 32]) -> bool {
    a.ct_eq(b).into()
}

pub fn now_unix() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0)
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct Invite {
    #[serde(with = "hex32")]
    pub hash: [u8; 32],
    pub world_id: String,
    pub expires_unix: u64,
    pub uses_left: u32,
    pub created_unix: u64,
}

#[derive(Debug, Default, Serialize, Deserialize)]
pub struct InviteStore {
    pub invites: Vec<Invite>,
    #[serde(skip)]
    path: Option<PathBuf>,
}

#[derive(Debug, PartialEq, Eq)]
pub enum Redeem {
    Ok { world_id: String },
    Invalid,
}

impl InviteStore {
    pub fn load(path: &Path) -> Result<InviteStore> {
        let mut s: InviteStore = match std::fs::read(path) {
            Ok(b) => serde_json::from_slice(&b).with_context(|| format!("parse {}", path.display()))?,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => InviteStore::default(),
            Err(e) => return Err(e.into()),
        };
        s.path = Some(path.to_path_buf());
        Ok(s)
    }

    pub fn save(&self) -> Result<()> {
        if let Some(p) = &self.path {
            crate::store::atomic_write(p, &serde_json::to_vec_pretty(self)?)?;
        }
        Ok(())
    }

    /// Create an invite; returns the token (hex). Only the hash is stored.
    pub fn create(&mut self, world_id: &str, uses: u32, ttl_s: u64) -> String {
        let tok = random_bytes::<16>();
        let now = now_unix();
        self.invites.push(Invite {
            hash: sha256(hex::encode(tok).as_bytes()),
            world_id: world_id.to_string(),
            expires_unix: now.saturating_add(ttl_s),
            uses_left: uses.max(1),
            created_unix: now,
        });
        hex::encode(tok)
    }

    /// Check a presented token without consuming it.
    pub fn check(&self, token: &str) -> Option<usize> {
        let h = sha256(token.as_bytes());
        let now = now_unix();
        let mut found: Option<usize> = None;
        // Constant-time over all entries: no early exit on a match.
        for (i, inv) in self.invites.iter().enumerate() {
            let m = ct_eq32(&inv.hash, &h);
            if m && found.is_none() && inv.expires_unix > now && inv.uses_left > 0 {
                found = Some(i);
            }
        }
        found
    }

    /// Consume one use of a valid token.
    pub fn redeem(&mut self, token: &str) -> Redeem {
        match self.check(token) {
            Some(i) => {
                self.invites[i].uses_left -= 1;
                let world_id = self.invites[i].world_id.clone();
                self.prune();
                let _ = self.save();
                Redeem::Ok { world_id }
            }
            None => Redeem::Invalid,
        }
    }

    pub fn world_of(&self, token: &str) -> Option<String> {
        self.check(token).map(|i| self.invites[i].world_id.clone())
    }

    pub fn prune(&mut self) {
        let now = now_unix();
        self.invites.retain(|i| i.uses_left > 0 && i.expires_unix > now);
    }
}

/// Admin bearer token loaded from a file (Docker secret).
#[derive(Clone)]
pub struct AdminToken(Option<[u8; 32]>);

impl AdminToken {
    pub fn load(path: Option<&Path>) -> Result<AdminToken> {
        let Some(p) = path else { return Ok(AdminToken(None)) };
        match std::fs::read_to_string(p) {
            Ok(s) => {
                let t = s.trim();
                anyhow::ensure!(t.len() >= 32, "admin token in {} must be >= 32 characters", p.display());
                Ok(AdminToken(Some(sha256(t.as_bytes()))))
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(AdminToken(None)),
            Err(e) => Err(e).with_context(|| format!("read {}", p.display())),
        }
    }
    pub fn from_plain(t: &str) -> AdminToken {
        AdminToken(Some(sha256(t.as_bytes())))
    }
    pub fn enabled(&self) -> bool {
        self.0.is_some()
    }
    pub fn verify(&self, presented: &str) -> bool {
        match &self.0 {
            Some(h) => ct_eq32(h, &sha256(presented.as_bytes())),
            None => false,
        }
    }
}

pub mod hex32 {
    use serde::{Deserialize, Deserializer, Serializer};
    pub fn serialize<S: Serializer>(v: &[u8; 32], s: S) -> Result<S::Ok, S::Error> {
        s.serialize_str(&hex::encode(v))
    }
    pub fn deserialize<'de, D: Deserializer<'de>>(d: D) -> Result<[u8; 32], D::Error> {
        let s = String::deserialize(d)?;
        let v = hex::decode(s).map_err(serde::de::Error::custom)?;
        v.try_into().map_err(|_| serde::de::Error::custom("need 32 bytes"))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn invite_issue_verify_use_count() {
        let mut s = InviteStore::default();
        let t = s.create("w1", 2, 3600);
        assert_eq!(t.len(), 32, "128-bit hex token");
        assert!(s.invites.iter().all(|i| i.hash != [0; 32]));
        assert_eq!(s.world_of(&t).as_deref(), Some("w1"));
        assert_eq!(s.redeem(&t), Redeem::Ok { world_id: "w1".into() });
        assert_eq!(s.redeem(&t), Redeem::Ok { world_id: "w1".into() });
        assert_eq!(s.redeem(&t), Redeem::Invalid, "use count exhausted");
        assert_eq!(s.redeem("00000000000000000000000000000000"), Redeem::Invalid);
    }

    #[test]
    fn invite_expiry() {
        let mut s = InviteStore::default();
        let t = s.create("w", 1, 0);
        assert_eq!(s.redeem(&t), Redeem::Invalid);
    }

    #[test]
    fn invite_store_never_contains_plain_token() {
        let mut s = InviteStore::default();
        let t = s.create("w", 1, 60);
        let json = serde_json::to_string(&s).unwrap();
        assert!(!json.contains(&t));
    }

    #[test]
    fn admin_token() {
        let a = AdminToken::from_plain("x".repeat(40).as_str());
        assert!(a.verify(&"x".repeat(40)));
        assert!(!a.verify("y"));
        assert!(!AdminToken(None).verify(""));
    }
}
