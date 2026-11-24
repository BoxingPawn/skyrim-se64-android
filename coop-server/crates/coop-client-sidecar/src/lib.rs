//! SE64 Player Client Sidecar (`coop-client-sidecar`):
//!
//! Bridges the pure-C11 `coop_client_ipc64.h` Unix domain socket protocol from the SE64
//! Skyrim client (Linux x86-64 and Android ARM64) to `coop-server` over QUIC (`se64coop/1`)
//! with TLS DER SHA-256 certificate pinning, rotated `player_token` persistence, low-latency
//! U0 `PlayerState`/`NpcState` datagram relay, reliable R2/R3 event translation, automatic
//! `ItemGrantAck` upon IPC delivery, and optional one-shot `.ess` character transplant.

pub mod invite;
pub mod ipc;
pub mod quic;
pub mod sidecar;
pub mod state;
pub mod transplant;
pub mod voice;

/// Default synthetic compatibility hash when neither `--compat-hash` nor a non-zero
/// `ClientHello.compat_hash` is provided. Matches `coop-wh-sidecar` and `coop-bot`.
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
