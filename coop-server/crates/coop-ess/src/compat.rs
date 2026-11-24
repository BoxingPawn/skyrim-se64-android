//! Deterministic plugin-order compatibility hashing aligned with `coop-proto`'s 32-byte
//! `world_compat_hash` contract.

use sha2::{Digest, Sha256};

/// Domain separator for `.ess` plugin + ESL load-order compatibility hashes.
pub const PLUGIN_COMPAT_DOMAIN: &[u8] = b"se64coop-ess-plugins-v1\0";

/// Domain separator when combining an EXE SHA-256 with a plugin-order compat hash.
pub const WORLD_COMPAT_DOMAIN: &[u8] = b"se64coop-world-compat-v1\0";

/// Compute a deterministic 32-byte SHA-256 compatibility hash from a save's regular plugins
/// (`.esm`/`.esp`) and light plugins (`.esl`), bound to [`coop_proto::PROTOCOL_MAJOR`].
///
/// Properties:
/// - **Order-sensitive:** swapping any two plugins or ESLs changes the hash.
/// - **Case-normalized (ASCII):** `Skyrim.esm` and `skyrim.esm` hash identically (matching
///   Windows/GOG case-insensitive plugin filenames across Android and Linux).
/// - **Length-prefixed & domain-separated:** moving an entry between regular and light lists,
///   or concatenating names, cannot collide.
/// - **Protocol-bound:** includes `coop_proto::PROTOCOL_MAJOR` (per COOP-PLAN §3.2).
pub fn plugin_order_compat_hash(plugins: &[String], light_plugins: &[String]) -> [u8; 32] {
    let mut h = Sha256::new();
    h.update(PLUGIN_COMPAT_DOMAIN);
    h.update(coop_proto::PROTOCOL_MAJOR.to_le_bytes());

    h.update((plugins.len() as u32).to_le_bytes());
    for p in plugins {
        let norm = p.to_ascii_lowercase();
        h.update((norm.len() as u32).to_le_bytes());
        h.update(norm.as_bytes());
    }

    h.update((light_plugins.len() as u32).to_le_bytes());
    for lp in light_plugins {
        let norm = lp.to_ascii_lowercase();
        h.update((norm.len() as u32).to_le_bytes());
        h.update(norm.as_bytes());
    }

    h.finalize().into()
}

/// Compose a 32-byte world compatibility hash from `SkyrimSE.exe` SHA-256 and a save's
/// `plugin_order_compat_hash`, bound to [`coop_proto::PROTOCOL_MAJOR`].
pub fn world_compat_hash_with_exe(
    exe_sha256: &[u8; 32],
    plugin_compat_hash: &[u8; 32],
) -> [u8; 32] {
    let mut h = Sha256::new();
    h.update(WORLD_COMPAT_DOMAIN);
    h.update(coop_proto::PROTOCOL_MAJOR.to_le_bytes());
    h.update(exe_sha256);
    h.update(plugin_compat_hash);
    h.finalize().into()
}
