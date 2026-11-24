//! `coop-wh-sidecar`: SE64 World-Host QUIC <-> local Unix IPC sidecar binary.

use anyhow::{Context, Result};
use clap::Parser;
use coop_wh_sidecar::sidecar::{run_sidecar, SidecarConfig};
use std::path::PathBuf;
use std::time::Duration;

#[derive(Parser, Debug)]
#[command(name = "coop-wh-sidecar", version, about = "SE64 world-host QUIC <-> Unix IPC sidecar")]
struct Cli {
    /// coop-server QUIC host:port.
    #[arg(long, default_value = "coop-server:27500", env = "COOP_SERVER_ADDR")]
    server: String,

    /// Server TLS certificate DER SHA-256 hex fingerprint (64 hex chars).
    #[arg(long, env = "COOP_RELAY_CERT_FP")]
    fingerprint: Option<String>,

    /// File containing server TLS certificate DER SHA-256 hex fingerprint.
    #[arg(long, env = "COOP_RELAY_CERT_FP_FILE")]
    fingerprint_file: Option<PathBuf>,

    /// World-host token string (prefer --host-token-file in production).
    #[arg(long, env = "COOP_WORLD_HOST_TOKEN")]
    host_token: Option<String>,

    /// File containing the privileged world-host token (Docker secret).
    #[arg(long, default_value = "/run/secrets/coop_world_host_token", env = "COOP_WORLD_HOST_TOKEN_FILE")]
    host_token_file: PathBuf,

    /// Target world name.
    #[arg(long, default_value = "default", env = "COOP_WORLD_NAME")]
    world: String,

    /// 64-hex world compatibility hash (defaults to SHA-256 of coop_proto::DEFAULT_SYNTHETIC_COMPAT_SEED).
    #[arg(long, env = "COOP_WORLD_COMPAT_HASH")]
    compat_hash: Option<String>,

    /// Display name announced in Hello.
    #[arg(long, default_value = "world-host-1", env = "COOP_WH_NAME")]
    name: String,

    /// Build ID announced in Hello.
    #[arg(long, default_value = "se64-wh-sidecar-0.2", env = "COOP_WH_BUILD_ID")]
    build_id: String,

    /// Local Unix domain socket path for the SE64 driver (chmod 0600).
    #[arg(long, default_value = "/run-dir/wh.sock", env = "COOP_WH_IPC_SOCKET")]
    ipc_socket: PathBuf,

    /// Directory where downloaded snapshots are stored for LoadSnapshot(path).
    #[arg(long, default_value = "/run-dir/saves", env = "COOP_WH_SAVE_DIR")]
    save_dir: PathBuf,

    /// Optional liveness file touched while connected (removed on shutdown).
    #[arg(long, env = "COOP_WH_HEALTH_FILE")]
    health_file: Option<PathBuf>,

    /// Seconds to wait for driver final checkpoint during graceful SIGTERM handover.
    #[arg(long, default_value_t = 8, env = "COOP_WH_HANDOVER_TIMEOUT_S")]
    handover_timeout_s: u64,

    #[arg(long, default_value = "info", env = "COOP_LOG_LEVEL")]
    log_level: String,

    #[arg(long, default_value = "json", env = "COOP_LOG_FORMAT")]
    log_format: String,
}

fn main() -> Result<()> {
    let cli = Cli::parse();
    coop_wh_sidecar::init_logging(&cli.log_level, &cli.log_format);

    let fingerprint = match (&cli.fingerprint, &cli.fingerprint_file) {
        (Some(f), _) => f.trim().to_string(),
        (None, Some(p)) => std::fs::read_to_string(p)
            .with_context(|| format!("read fingerprint file {}", p.display()))?
            .trim()
            .to_string(),
        (None, None) => anyhow::bail!("--fingerprint / COOP_RELAY_CERT_FP or --fingerprint-file is required"),
    };
    let host_token = match &cli.host_token {
        Some(t) if !t.trim().is_empty() => t.trim().to_string(),
        _ => std::fs::read_to_string(&cli.host_token_file)
            .with_context(|| format!("read host token {}", cli.host_token_file.display()))?
            .trim()
            .to_string(),
    };
    let compat_hash: [u8; 32] = match &cli.compat_hash {
        Some(h) => hex::decode(h.trim())
            .context("decode compat_hash hex")?
            .try_into()
            .map_err(|_| anyhow::anyhow!("compat_hash must be 64 hex chars"))?,
        None => coop_wh_sidecar::default_compat_hash(),
    };

    let cfg = SidecarConfig {
        server: cli.server,
        fingerprint,
        host_token,
        world: cli.world,
        compat_hash,
        name: cli.name,
        build_id: cli.build_id,
        ipc_socket: cli.ipc_socket,
        save_dir: cli.save_dir,
        health_file: cli.health_file,
        handover_timeout: Duration::from_secs(cli.handover_timeout_s),
    };

    let rt = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build()?;
    rt.block_on(async move {
        let (tx, rx) = tokio::sync::watch::channel(false);
        tokio::spawn(async move {
            let mut term = tokio::signal::unix::signal(tokio::signal::unix::SignalKind::terminate())
                .expect("SIGTERM handler");
            tokio::select! {
                _ = tokio::signal::ctrl_c() => {},
                _ = term.recv() => {},
            }
            let _ = tx.send(true);
        });
        run_sidecar(cfg, rx).await
    })
}
