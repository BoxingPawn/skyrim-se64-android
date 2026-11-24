//! SE64 World-Host Sidecar (`coop-wh-sidecar`):
//!
//! Runs inside the `se64-worldhost` container alongside the headless SE64 driver:
//! - Maintains a QUIC (`se64coop/1`) session to `coop-server` with DER SHA-256 certificate pinning,
//!   `Hello.host_token` authentication (`MemberKind::WORLD_HOST`, `player_id = 1_000_000`), and
//!   exponential-backoff reconnect with jitter.
//! - Exposes a C-friendly length-prefixed binary IPC protocol over a local Unix domain socket
//!   (`/run-dir/wh.sock`, chmod `0600`) for the headless SE64 C driver frame hook.
//! - Handles graceful `SIGTERM` handover: signals driver for final checkpoint, uploads snapshot,
//!   releases the authority lease cleanly, and exits 0.

pub mod ipc;
pub mod quic;
pub mod sidecar;

/// Default synthetic compatibility hash when `COOP_WORLD_COMPAT_HASH` is not overridden.
/// Uses the canonical seed from `coop_proto` so `coop-wh-sidecar` and `coop-bot` always match.
pub fn default_compat_hash() -> [u8; 32] {
    use sha2::Digest;
    sha2::Sha256::digest(coop_proto::DEFAULT_SYNTHETIC_COMPAT_SEED).into()
}

pub fn init_logging(level: &str, format: &str) {
    let filter = tracing_subscriber::EnvFilter::try_from_default_env().unwrap_or_else(|_| {
        tracing_subscriber::EnvFilter::new(format!("{level},quinn=warn,quinn_proto=warn,rustls=warn"))
    });
    let b = tracing_subscriber::fmt().with_env_filter(filter).with_target(false);
    let _ = if format == "json" { b.json().try_init() } else { b.try_init() };
}
