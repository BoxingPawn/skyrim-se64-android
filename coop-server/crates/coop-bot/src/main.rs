//! coop-bot --invite <uri> [--server host:port] --bots 4 --script walk|acceptance|churn|last_leaves
//!          --duration 600 [--loss 0.05 --delay-ms 80 --jitter-ms 30 --dup 0.01]

use anyhow::{Context, Result};
use clap::Parser;
use coop_bot::client::parse_invite;
use coop_bot::impair::ImpairCfg;
use coop_bot::scenario::{run, RunOpts};
use std::net::ToSocketAddrs;
use std::time::Duration;

#[derive(Parser)]
#[command(name = "coop-bot", version, about = "Simulated SE64 co-op players")]
struct Cli {
    /// Invite URI (se64coop://host:port/<token>?fp=..&w=..), or @file to read it from a file.
    #[arg(long, env = "COOP_INVITE")]
    invite: String,
    /// Override the server address from the invite (e.g. a docker service name).
    #[arg(long, env = "COOP_SERVER")]
    server: Option<String>,
    #[arg(long, default_value_t = 4)]
    bots: usize,
    #[arg(long, default_value = "walk")]
    script: String,
    #[arg(long, default_value_t = 60)]
    duration: u64,
    #[arg(long, default_value_t = 0.0)]
    loss: f64,
    #[arg(long, default_value_t = 0.0)]
    loss_in: f64,
    #[arg(long, default_value_t = 0)]
    delay_ms: u32,
    #[arg(long, default_value_t = 0)]
    jitter_ms: u32,
    #[arg(long, default_value_t = 0.0)]
    dup: f64,
    #[arg(long, default_value_t = 0.0)]
    reorder: f64,
    #[arg(long, default_value_t = 262144)]
    snapshot_size: usize,
    #[arg(long, default_value_t = 0)]
    checkpoint_every: u64,
    /// World-host credential file (enables the world-host step of `acceptance`).
    #[arg(long)]
    host_token_file: Option<String>,
    /// Write the JSON report here too.
    #[arg(long)]
    report: Option<String>,
    /// Wait this long for the invite file / server to appear.
    #[arg(long, default_value_t = 30)]
    wait_s: u64,
    /// Prefix for bot display names (defaults to "bot", producing bot0, bot1, ...).
    #[arg(long, default_value = "bot")]
    name_prefix: String,
    /// Optional path to read/write bot0's rotated 64-hex player token across separate runs.
    #[arg(long)]
    token_file: Option<std::path::PathBuf>,
    /// Optional loopback admin HTTP address (enables live world-settings step in `gameplay`).
    #[arg(long)]
    admin_addr: Option<String>,
    /// Optional admin bearer token file (paired with `--admin-addr`).
    #[arg(long)]
    admin_token_file: Option<String>,
}

#[tokio::main]
async fn main() -> Result<()> {
    let cli = Cli::parse();
    tracing_subscriber::fmt().with_env_filter(tracing_subscriber::EnvFilter::try_from_default_env().unwrap_or_else(|_| "warn".into())).init();
    let raw = if let Some(p) = cli.invite.strip_prefix('@') {
        let mut v = None;
        for _ in 0..cli.wait_s * 2 {
            if let Ok(s) = std::fs::read_to_string(p) {
                if !s.trim().is_empty() {
                    v = Some(s);
                    break;
                }
            }
            tokio::time::sleep(Duration::from_millis(500)).await;
        }
        v.with_context(|| format!("invite file {p} not found"))?
    } else {
        cli.invite.clone()
    };
    let inv = parse_invite(&raw)?;
    let addr_s = cli.server.clone().unwrap_or(inv.addr.clone());
    let server = addr_s.to_socket_addrs()?.next().context("resolve server")?;
    let host_token = match &cli.host_token_file {
        Some(p) => Some(std::fs::read_to_string(p)?.trim().to_string()),
        None => None,
    };
    let admin_token = match &cli.admin_token_file {
        Some(p) => Some(std::fs::read_to_string(p)?.trim().to_string()),
        None => None,
    };
    let opts = RunOpts {
        server,
        fingerprint: inv.fingerprint.clone(),
        world: inv.world.clone(),
        invite: inv.token.clone(),
        host_token,
        bots: cli.bots.clamp(1, 4),
        duration: Duration::from_secs(cli.duration),
        impair: ImpairCfg { loss: cli.loss, loss_in: cli.loss_in, delay_ms: cli.delay_ms, jitter_ms: cli.jitter_ms, dup: cli.dup, reorder: cli.reorder },
        script: cli.script.clone(),
        snapshot_size: cli.snapshot_size,
        checkpoint_every_s: cli.checkpoint_every,
        compat: coop_bot::bot_compat_hash(),
        name_prefix: cli.name_prefix.clone(),
        token_file: cli.token_file.clone(),
        admin_addr: cli.admin_addr.clone(),
        admin_token,
    };
    let rep = run(opts).await;
    let json = serde_json::to_string_pretty(&rep)?;
    println!("{json}");
    if let Some(p) = cli.report {
        std::fs::write(p, &json)?;
    }
    std::process::exit(if rep.pass { 0 } else { 1 });
}
