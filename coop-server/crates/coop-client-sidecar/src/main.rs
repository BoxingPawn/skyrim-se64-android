//! `coop-client-sidecar`: SE64 Player Client QUIC <-> local Unix IPC sidecar binary.

use anyhow::{Context, Result};
use clap::Parser;
use coop_client_sidecar::invite::{load_coop_config_file, resolve_invite_arg};
use coop_client_sidecar::sidecar::{run_client_sidecar, ClientSidecarConfig};
use coop_client_sidecar::transplant::{run_transplant_mode, TransplantModeConfig};
use std::path::PathBuf;

#[derive(Parser, Debug)]
#[command(
    name = "coop-client-sidecar",
    version,
    about = "SE64 player client QUIC <-> coop_client_ipc64.h Unix IPC sidecar"
)]
struct Cli {
    /// Local Unix domain socket path for the SE64 C client (chmod 0600).
    #[arg(long, default_value = "/run-dir/coop-client.sock", env = "COOP_CLIENT_IPC_SOCKET")]
    socket: PathBuf,

    /// Invite URI (`se64coop://...`) or `@<file>`. Optional if supplied via `--config` or `ClientHello`.
    #[arg(long, env = "COOP_INVITE_URI")]
    invite: Option<String>,

    /// Optional `se64.coop` key=value config file.
    #[arg(long, env = "COOP_CLIENT_CONFIG")]
    config: Option<PathBuf>,

    /// Writable state directory for atomic `player_token` persistence and `snapshot_cache/`.
    #[arg(long, default_value = "/run-dir/state", env = "COOP_CLIENT_STATE_DIR")]
    state_dir: PathBuf,

    /// Optional `host:port` override replacing the host:port inside the invite URI.
    #[arg(long, env = "COOP_SERVER_ADDR")]
    server: Option<String>,

    /// Optional world name override.
    #[arg(long, env = "COOP_WORLD_NAME")]
    world: Option<String>,

    /// Optional display name override.
    #[arg(long, env = "COOP_PLAYER_NAME")]
    name: Option<String>,

    /// Optional 64-hex world compatibility hash override.
    #[arg(long, env = "COOP_WORLD_COMPAT_HASH")]
    compat_hash: Option<String>,

    /// Optional active plugin load-order file (`se64.plugins`) hashed into `world_compat_hash`.
    #[arg(long, env = "COOP_PLUGINS_FILE")]
    plugins_file: Option<PathBuf>,

    /// Optional liveness file touched while connected (removed on shutdown).
    #[arg(long, env = "COOP_CLIENT_HEALTH_FILE")]
    health_file: Option<PathBuf>,

    /// One-shot helper mode: download latest world snapshot and transplant this solo `.ess` save into it.
    #[arg(long)]
    transplant_solo_ess: Option<PathBuf>,

    /// Output path for `--transplant-solo-ess` joined `.ess` save.
    #[arg(long)]
    out_ess: Option<PathBuf>,

    /// In `--transplant-solo-ess` mode, preserve the world snapshot's spawn location instead of solo coordinates.
    #[arg(long, default_value_t = false)]
    preserve_world_location: bool,

    /// In `--transplant-solo-ess` mode, allow transplanting even if plugin compat hashes differ.
    #[arg(long, default_value_t = false)]
    allow_compat_mismatch: bool,

    #[arg(long, default_value = "info", env = "COOP_LOG_LEVEL")]
    log_level: String,

    #[arg(long, default_value = "json", env = "COOP_LOG_FORMAT")]
    log_format: String,
}

fn main() -> Result<()> {
    let cli = Cli::parse();
    coop_client_sidecar::init_logging(&cli.log_level, &cli.log_format);

    let file_cfg = match &cli.config {
        Some(p) => Some(load_coop_config_file(p)?),
        None => None,
    };

    let invite = match &cli.invite {
        Some(arg) => Some(resolve_invite_arg(arg)?),
        None => file_cfg.as_ref().and_then(|c| c.invite.clone()),
    };

    let compat_hash_override: Option<[u8; 32]> = match (&cli.compat_hash, &cli.plugins_file) {
        (Some(h), _) => Some(
            hex::decode(h.trim())
                .context("decode compat_hash hex")?
                .try_into()
                .map_err(|_| anyhow::anyhow!("compat_hash must be 64 hex chars"))?,
        ),
        (None, Some(pf)) => {
            let raw = std::fs::read_to_string(pf)
                .with_context(|| format!("read plugins file {}", pf.display()))?;
            let mut plugins: Vec<String> = Vec::new();
            for line in raw.lines() {
                let s = line.trim_start_matches('\u{feff}').trim();
                if s.is_empty() || s.starts_with('#') {
                    continue;
                }
                let name = s.trim_start_matches('*').trim();
                if !name.is_empty() {
                    plugins.push(name.to_string());
                }
            }
            if plugins.is_empty() {
                None
            } else {
                let h = coop_ess::plugin_order_compat_hash(&plugins, &[]);
                tracing::info!(
                    plugins_count = plugins.len(),
                    compat_hash = %hex::encode(h),
                    plugins_file = %pf.display(),
                    "derived world_compat_hash from plugins file"
                );
                Some(h)
            }
        }
        (None, None) => None,
    };

    let socket = if cli.socket == PathBuf::from("/run-dir/coop-client.sock") {
        file_cfg
            .as_ref()
            .and_then(|c| c.socket.as_ref().map(PathBuf::from))
            .unwrap_or(cli.socket)
    } else {
        cli.socket
    };

    let world_override = cli.world.or_else(|| file_cfg.as_ref().and_then(|c| c.world.clone()));
    let name_override = cli.name.or_else(|| file_cfg.as_ref().and_then(|c| c.name.clone()));
    let can_be_authority_override = file_cfg.as_ref().and_then(|c| c.can_be_authority);

    let rt = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build()?;

    if let Some(solo_ess) = cli.transplant_solo_ess {
        let out_ess = cli
            .out_ess
            .context("--out-ess is required when --transplant-solo-ess is set")?;
        let inv = invite.context("--invite or --config with invite= is required for --transplant-solo-ess")?;
        let summary = rt.block_on(run_transplant_mode(TransplantModeConfig {
            invite: inv,
            server_override: cli.server,
            world_override,
            name: name_override.unwrap_or_default(),
            compat_hash_override,
            state_dir: cli.state_dir,
            solo_ess,
            out_ess,
            preserve_world_location: cli.preserve_world_location,
            allow_compat_mismatch: cli.allow_compat_mismatch,
        }))?;
        println!("{}", serde_json::to_string_pretty(&summary)?);
        return Ok(());
    }

    let voice_dir = cli.config.as_ref().and_then(|p| p.parent().map(PathBuf::from));
    let cfg = ClientSidecarConfig {
        socket,
        invite,
        server_override: cli.server,
        world_override,
        name_override,
        compat_hash_override,
        can_be_authority_override,
        state_dir: cli.state_dir,
        health_file: cli.health_file,
        voice_dir,
    };

    let res = rt.block_on(async move {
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
        run_client_sidecar(cfg, rx).await
    });
    rt.shutdown_timeout(std::time::Duration::from_millis(200));
    res
}
