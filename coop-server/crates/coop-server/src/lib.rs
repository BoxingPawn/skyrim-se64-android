//! SE64 co-op server: persistent worlds, authority lease, relay. No game simulation.

pub mod admin;
pub mod auth;
pub mod backup;
pub mod config;
pub mod containers;
pub mod dialogue;
pub mod grants;
pub mod invite_ux;
pub mod lease;
pub mod metrics;
pub mod players;
pub mod ratelimit;
pub mod relay;
pub mod server;
pub mod shared;
pub mod store;
pub mod tls;
pub mod world;

pub fn init_logging(level: &str, format: &str) {
    let filter = tracing_subscriber::EnvFilter::try_from_default_env()
        .unwrap_or_else(|_| tracing_subscriber::EnvFilter::new(format!("{level},quinn=warn,quinn_proto=warn,rustls=warn")));
    let b = tracing_subscriber::fmt().with_env_filter(filter).with_target(false);
    let _ = if format == "json" { b.json().try_init() } else { b.try_init() };
}
