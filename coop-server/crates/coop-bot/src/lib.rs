//! Headless co-op test client: 1-4 simulated players, a world-host, abusers, and an
//! in-process network impairment layer. Used by the CLI, the integration tests and the
//! docker-compose end-to-end test.

pub mod bot;
pub mod client;
pub mod impair;
pub mod scenario;

pub fn sha256(b: &[u8]) -> [u8; 32] {
    use sha2::Digest;
    sha2::Sha256::digest(b).into()
}

/// Test compat hash (a real client hashes the EXE/ESM/plugin set; bots use a fixed value).
pub fn bot_compat_hash() -> [u8; 32] {
    sha256(coop_proto::DEFAULT_SYNTHETIC_COMPAT_SEED)
}
