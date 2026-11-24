//! `coop-server serve | check-config | invite | healthcheck | admin | fingerprint`

use anyhow::{Context, Result};
use clap::{Parser, Subcommand};
use coop_server::config::Config;
use std::path::PathBuf;

#[derive(Parser)]
#[command(name = "coop-server", version, about = "SE64 co-op relay / persistent-world server")]
struct Cli {
    /// Config file (missing = defaults + COOP_* env).
    #[arg(long, global = true, default_value = "/data/config.toml", env = "COOP_CONFIG")]
    config: PathBuf,
    #[command(subcommand)]
    cmd: Cmd,
}

#[derive(Subcommand)]
enum Cmd {
    /// Run the server.
    Serve {
        /// Test helper: create a multi-use invite at start and write its URI to this file (0600).
        #[arg(long)]
        bootstrap_invite: Option<PathBuf>,
        #[arg(long, default_value_t = 16)]
        bootstrap_uses: u32,
    },
    /// Validate the config and exit.
    CheckConfig,
    /// Create an invite through the admin API (needs the admin token file).
    Invite {
        #[arg(long, default_value_t = 1)]
        uses: u32,
        #[arg(long, default_value = "72h")]
        ttl: String,
        #[arg(long)]
        world: Option<String>,
        /// Render a scannable UTF-8 QR code for the invite URI.
        #[arg(long)]
        qr: bool,
        /// Print a ready-to-save `se64.coop` client configuration snippet.
        #[arg(long, alias = "client-config")]
        snippet: bool,
        /// Default display name written into the `--snippet` output.
        #[arg(long, default_value = "Player")]
        player_name: String,
    },
    /// Exit 0 if /healthz answers 200 (container HEALTHCHECK; no curl in distroless).
    Healthcheck,
    /// Admin call: `admin snapshot-info [world]`, `admin characters [world]`,
    /// `admin unlock-character <world> <pid>`, `admin import-ess <world> <pid> <save.ess>`,
    /// `admin backup [world]`, `admin backups [world]`, `admin rollback <backup_id> [world]`,
    /// `admin lock [world]`, `admin unlock [world]`, or raw `admin GET /worlds/default`.
    Admin {
        #[arg(trailing_var_arg = true, allow_hyphen_values = true, required = true)]
        args: Vec<String>,
    },
    /// Print the TLS certificate fingerprint (generates the cert if missing).
    Fingerprint,
}

fn parse_ttl(s: &str) -> Result<u64> {
    let (n, mul) = match s.chars().last() {
        Some('h') => (&s[..s.len() - 1], 3600),
        Some('d') => (&s[..s.len() - 1], 86400),
        Some('m') => (&s[..s.len() - 1], 60),
        Some('s') => (&s[..s.len() - 1], 1),
        _ => (s, 1),
    };
    Ok(n.parse::<u64>().context("ttl like 24h, 3d, 90m")? * mul)
}

fn admin_token(cfg: &Config) -> Result<String> {
    let p = cfg.admin_token_file.as_ref().context("admin_token_file not configured")?;
    Ok(std::fs::read_to_string(p).with_context(|| format!("read {}", p.display()))?.trim().to_string())
}

#[derive(Debug, PartialEq, Eq)]
enum AdminBody {
    None,
    Json(String),
    BinaryFile(PathBuf),
}

/// Resolve `coop-server admin ...` into `(HTTP method, path, body)`.
/// Supports ergonomic subcommands (`snapshot-info`, `characters`, `unlock-character`, `import-ess`,
/// `backup`, `backups`, `rollback`, `lock`, `unlock`, `grants`, `grant`) as well as raw
/// `<METHOD> <PATH> [BODY]`.
fn resolve_admin_args(args: &[String], default_world: &str) -> Result<(String, String, AdminBody)> {
    anyhow::ensure!(!args.is_empty(), "admin expects a subcommand or <METHOD> <PATH> [BODY]");
    let parse_world = |rest: &[String]| -> Result<String> {
        match rest {
            [] => Ok(default_world.to_string()),
            [a, b] if a == "--world" || a == "-w" => Ok(b.clone()),
            [w] if !w.starts_with('-') => Ok(w.clone()),
            _ => anyhow::bail!("unexpected world arguments: {rest:?}"),
        }
    };
    match args[0].as_str() {
        "worldhost-status" => {
            let w = parse_world(&args[1..])?;
            Ok(("GET".into(), format!("/worlds/{w}/worldhost-status"), AdminBody::None))
        }
        "snapshot-info" => {
            let w = parse_world(&args[1..])?;
            Ok(("GET".into(), format!("/worlds/{w}/snapshot-info"), AdminBody::None))
        }
        "characters" => {
            let w = parse_world(&args[1..])?;
            Ok(("GET".into(), format!("/worlds/{w}/characters"), AdminBody::None))
        }
        "unlock-character" => {
            let (w, pid) = match &args[1..] {
                [w, pid_s] if !w.starts_with('-') => {
                    let pid: u32 = pid_s.parse().context("player_id must be u32")?;
                    (w.clone(), pid)
                }
                [pid_s] => {
                    let pid: u32 = pid_s.parse().context("player_id must be u32")?;
                    (default_world.to_string(), pid)
                }
                [pid_s, flag, w] if flag == "--world" || flag == "-w" => {
                    let pid: u32 = pid_s.parse().context("player_id must be u32")?;
                    (w.clone(), pid)
                }
                _ => anyhow::bail!("usage: admin unlock-character <world> <pid>"),
            };
            Ok(("POST".into(), format!("/worlds/{w}/characters/{pid}/unlock"), AdminBody::None))
        }
        "import-ess" => {
            let (w, pid, file) = match &args[1..] {
                [w, pid_s, path] if !w.starts_with('-') => {
                    let pid: u32 = pid_s.parse().context("player_id must be u32")?;
                    (w.clone(), pid, PathBuf::from(path))
                }
                [pid_s, path] => {
                    let pid: u32 = pid_s.parse().context("player_id must be u32")?;
                    (default_world.to_string(), pid, PathBuf::from(path))
                }
                [pid_s, path, flag, w] if flag == "--world" || flag == "-w" => {
                    let pid: u32 = pid_s.parse().context("player_id must be u32")?;
                    (w.clone(), pid, PathBuf::from(path))
                }
                _ => anyhow::bail!("usage: admin import-ess <world> <pid> <save.ess>"),
            };
            Ok((
                "POST".into(),
                format!("/worlds/{w}/characters/{pid}/import-ess"),
                AdminBody::BinaryFile(file),
            ))
        }
        "backup" => {
            let w = parse_world(&args[1..])?;
            Ok(("POST".into(), format!("/worlds/{w}/backup"), AdminBody::None))
        }
        "backups" => {
            let w = parse_world(&args[1..])?;
            Ok(("GET".into(), format!("/worlds/{w}/backups"), AdminBody::None))
        }
        "rollback" => {
            let mut backup_id: Option<String> = None;
            let mut world = default_world.to_string();
            let mut i = 1;
            while i < args.len() {
                match args[i].as_str() {
                    "--world" | "-w" => {
                        i += 1;
                        world = args.get(i).context("--world requires a value")?.clone();
                    }
                    "--backup-id" | "-b" => {
                        i += 1;
                        backup_id = Some(args.get(i).context("--backup-id requires a value")?.clone());
                    }
                    s if backup_id.is_none() && !s.starts_with('-') => backup_id = Some(s.to_string()),
                    s if !s.starts_with('-') => world = s.to_string(),
                    other => anyhow::bail!("unknown rollback flag {other}"),
                }
                i += 1;
            }
            let bid = backup_id.context("usage: admin rollback <backup_id> [--world <name>]")?;
            Ok((
                "POST".into(),
                format!("/worlds/{world}/rollback"),
                AdminBody::Json(serde_json::json!({"backup_id": bid}).to_string()),
            ))
        }
        "lock" | "unlock" => {
            let locked = args[0] == "lock";
            let w = parse_world(&args[1..])?;
            Ok((
                "POST".into(),
                "/lock".into(),
                AdminBody::Json(serde_json::json!({"world": w, "locked": locked}).to_string()),
            ))
        }
        "grants" => {
            let w = parse_world(&args[1..])?;
            Ok(("GET".into(), format!("/worlds/{w}/grants"), AdminBody::None))
        }
        "grant" => {
            anyhow::ensure!(args.len() >= 4, "usage: admin grant <player_id> <form_id> <count> [--world <name>]");
            let pid: u32 = args[1].parse().context("player_id must be u32")?;
            let form_id: u32 = if let Some(h) = args[2].strip_prefix("0x").or_else(|| args[2].strip_prefix("0X")) {
                u32::from_str_radix(h, 16).context("form_id hex")?
            } else {
                args[2].parse().context("form_id must be u32 or 0xHEX")?
            };
            let count: i32 = args[3].parse().context("count must be i32")?;
            let w = parse_world(&args[4..])?;
            Ok((
                "POST".into(),
                format!("/worlds/{w}/grants"),
                AdminBody::Json(serde_json::json!({"player_id": pid, "form_id": form_id, "count": count}).to_string()),
            ))
        }
        "world-settings" => {
            let mut world = default_world.to_string();
            let mut world_set = false;
            let mut patch = serde_json::Map::new();
            let mut i = 1;
            while i < args.len() {
                match args[i].as_str() {
                    "--world" | "-w" => {
                        i += 1;
                        world = args.get(i).context("--world requires a value")?.clone();
                        world_set = true;
                    }
                    "--death-mode" => {
                        i += 1;
                        let v = args.get(i).context("--death-mode requires a value")?;
                        patch.insert("death_mode".into(), serde_json::Value::String(v.clone()));
                    }
                    "--bleedout-s" => {
                        i += 1;
                        let v: u32 = args.get(i).context("--bleedout-s requires a value")?.parse().context("bleedout-s must be u32")?;
                        patch.insert("bleedout_s".into(), serde_json::json!(v));
                    }
                    "--respawn-gold-penalty-pct" => {
                        i += 1;
                        let v: u8 = args.get(i).context("--respawn-gold-penalty-pct requires a value")?.parse().context("respawn-gold-penalty-pct must be u8")?;
                        patch.insert("respawn_gold_penalty_pct".into(), serde_json::json!(v));
                    }
                    "--leash-radius" | "--leash-radius-units" => {
                        i += 1;
                        let v: f32 = args.get(i).context("--leash-radius requires a value")?.parse().context("leash-radius must be f32")?;
                        patch.insert("leash_radius_units".into(), serde_json::json!(v));
                    }
                    "--leash-warn-s" => {
                        i += 1;
                        let v: u32 = args.get(i).context("--leash-warn-s requires a value")?.parse().context("leash-warn-s must be u32")?;
                        patch.insert("leash_warn_s".into(), serde_json::json!(v));
                    }
                    s if !world_set && !s.starts_with('-') => {
                        world = s.to_string();
                        world_set = true;
                    }
                    other => anyhow::bail!("unknown world-settings argument {other}"),
                }
                i += 1;
            }
            if patch.is_empty() {
                Ok(("GET".into(), format!("/worlds/{world}/settings"), AdminBody::None))
            } else {
                Ok((
                    "POST".into(),
                    format!("/worlds/{world}/settings"),
                    AdminBody::Json(serde_json::Value::Object(patch).to_string()),
                ))
            }
        }
        method => {
            anyhow::ensure!(args.len() >= 2 && args.len() <= 3, "usage: admin <METHOD> <PATH> [BODY]");
            let body = match args.get(2) {
                Some(b) => AdminBody::Json(b.clone()),
                None => AdminBody::None,
            };
            Ok((method.to_string(), args[1].clone(), body))
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn s(v: &[&str]) -> Vec<String> {
        v.iter().map(|x| x.to_string()).collect()
    }

    #[test]
    fn admin_cli_parsing() {
        assert_eq!(
            resolve_admin_args(&s(&["worldhost-status"]), "default").unwrap(),
            ("GET".into(), "/worlds/default/worldhost-status".into(), AdminBody::None)
        );
        assert_eq!(
            resolve_admin_args(&s(&["worldhost-status", "w2"]), "default").unwrap(),
            ("GET".into(), "/worlds/w2/worldhost-status".into(), AdminBody::None)
        );
        assert_eq!(
            resolve_admin_args(&s(&["snapshot-info"]), "default").unwrap(),
            ("GET".into(), "/worlds/default/snapshot-info".into(), AdminBody::None)
        );
        assert_eq!(
            resolve_admin_args(&s(&["snapshot-info", "w2"]), "default").unwrap(),
            ("GET".into(), "/worlds/w2/snapshot-info".into(), AdminBody::None)
        );
        assert_eq!(
            resolve_admin_args(&s(&["characters"]), "default").unwrap(),
            ("GET".into(), "/worlds/default/characters".into(), AdminBody::None)
        );
        assert_eq!(
            resolve_admin_args(&s(&["characters", "w2"]), "default").unwrap(),
            ("GET".into(), "/worlds/w2/characters".into(), AdminBody::None)
        );
        assert_eq!(
            resolve_admin_args(&s(&["unlock-character", "w2", "7"]), "default").unwrap(),
            ("POST".into(), "/worlds/w2/characters/7/unlock".into(), AdminBody::None)
        );
        assert_eq!(
            resolve_admin_args(&s(&["unlock-character", "7"]), "default").unwrap(),
            ("POST".into(), "/worlds/default/characters/7/unlock".into(), AdminBody::None)
        );
        assert_eq!(
            resolve_admin_args(&s(&["import-ess", "w2", "7", "/tmp/hero.ess"]), "default").unwrap(),
            (
                "POST".into(),
                "/worlds/w2/characters/7/import-ess".into(),
                AdminBody::BinaryFile(PathBuf::from("/tmp/hero.ess"))
            )
        );
        assert_eq!(
            resolve_admin_args(&s(&["backup"]), "default").unwrap(),
            ("POST".into(), "/worlds/default/backup".into(), AdminBody::None)
        );
        assert_eq!(
            resolve_admin_args(&s(&["backups", "--world", "w2"]), "default").unwrap(),
            ("GET".into(), "/worlds/w2/backups".into(), AdminBody::None)
        );
        let (m, p, b) = resolve_admin_args(&s(&["rollback", "123-abcd", "--world", "w2"]), "default").unwrap();
        assert_eq!((m.as_str(), p.as_str()), ("POST", "/worlds/w2/rollback"));
        let AdminBody::Json(jb) = b else { panic!("expected Json body") };
        assert_eq!(serde_json::from_str::<serde_json::Value>(&jb).unwrap()["backup_id"], "123-abcd");
        assert_eq!(
            resolve_admin_args(&s(&["GET", "/worlds/default"]), "default").unwrap(),
            ("GET".into(), "/worlds/default".into(), AdminBody::None)
        );
        let (m, p, b) = resolve_admin_args(&s(&["grant", "2", "0x0000000f", "50"]), "default").unwrap();
        assert_eq!((m.as_str(), p.as_str()), ("POST", "/worlds/default/grants"));
        let AdminBody::Json(jb) = b else { panic!("expected Json body") };
        let j: serde_json::Value = serde_json::from_str(&jb).unwrap();
        assert_eq!((j["player_id"].as_u64(), j["form_id"].as_u64(), j["count"].as_i64()), (Some(2), Some(15), Some(50)));

        // world-settings read and write
        assert_eq!(
            resolve_admin_args(&s(&["world-settings", "default"]), "default").unwrap(),
            ("GET".into(), "/worlds/default/settings".into(), AdminBody::None)
        );
        let (m, p, b) = resolve_admin_args(
            &s(&[
                "world-settings",
                "w2",
                "--death-mode",
                "revive",
                "--bleedout-s",
                "45",
                "--respawn-gold-penalty-pct",
                "15",
                "--leash-radius",
                "8192",
                "--leash-warn-s",
                "10",
            ]),
            "default",
        )
        .unwrap();
        assert_eq!((m.as_str(), p.as_str()), ("POST", "/worlds/w2/settings"));
        let AdminBody::Json(jb) = b else { panic!("expected Json body") };
        let j: serde_json::Value = serde_json::from_str(&jb).unwrap();
        assert_eq!(j["death_mode"], "revive");
        assert_eq!(j["bleedout_s"], 45);
        assert_eq!(j["respawn_gold_penalty_pct"], 15);
        assert_eq!(j["leash_radius_units"], 8192.0);
        assert_eq!(j["leash_warn_s"], 10);
    }
}

fn main() -> Result<()> {
    let cli = Cli::parse();
    let cfg = Config::load(Some(&cli.config))?;
    let rt = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build()?;
    rt.block_on(async move {
        match cli.cmd {
            Cmd::Serve { bootstrap_invite, bootstrap_uses } => {
                coop_server::init_logging(&cfg.log_level, &cfg.log_format);
                let h = coop_server::server::start(cfg.clone()).await?;
                println!("{}", serde_json::json!({"event": "listening", "addr": h.addr.to_string(), "fingerprint": h.fingerprint}));
                if let Some(p) = bootstrap_invite {
                    let uri = h.invite_uri(&cfg.default_world, bootstrap_uses, 86400);
                    coop_server::store::atomic_write_mode(&p, uri.as_bytes(), 0o600)?;
                    tracing::info!(path = %p.display(), "bootstrap invite written");
                }
                let mut term = tokio::signal::unix::signal(tokio::signal::unix::SignalKind::terminate())?;
                tokio::select! {
                    _ = tokio::signal::ctrl_c() => {},
                    _ = term.recv() => {},
                }
                h.shutdown().await;
                tracing::info!("stopped");
                Ok(())
            }
            Cmd::CheckConfig => {
                println!("config ok: {}", serde_json::to_string(&cfg)?);
                Ok(())
            }
            Cmd::Invite { uses, ttl, world, qr, snippet, player_name } => {
                let body = serde_json::json!({"uses": uses, "ttl_s": parse_ttl(&ttl)?, "world": world}).to_string();
                let (st, b) = coop_server::admin::http(&cfg.admin_listen, "POST", "/invite", Some(&admin_token(&cfg)?), Some(&body)).await?;
                if st != 200 {
                    print!("{b}");
                    anyhow::bail!("admin returned {st}");
                }
                if qr || snippet {
                    let inv = coop_server::invite_ux::InvitePayload::from_json(&b)
                        .context("parse /invite JSON response")?;
                    print!("{}", coop_server::invite_ux::format_invite_output(&inv, qr, snippet, &player_name)?);
                } else {
                    print!("{b}");
                }
                Ok(())
            }
            Cmd::Healthcheck => {
                let (st, _) = coop_server::admin::http(&cfg.admin_listen, "GET", "/healthz", None, None).await?;
                anyhow::ensure!(st == 200, "unhealthy ({st})");
                Ok(())
            }
            Cmd::Admin { args } => {
                let (method, path, body) = resolve_admin_args(&args, &cfg.default_world)?;
                let tok = admin_token(&cfg).ok();
                let (st, b) = match body {
                    AdminBody::None => {
                        coop_server::admin::http(&cfg.admin_listen, &method, &path, tok.as_deref(), None).await?
                    }
                    AdminBody::Json(s) => {
                        coop_server::admin::http(&cfg.admin_listen, &method, &path, tok.as_deref(), Some(&s)).await?
                    }
                    AdminBody::BinaryFile(p) => {
                        let raw = std::fs::read(&p).with_context(|| format!("read {}", p.display()))?;
                        coop_server::admin::http_bytes(
                            &cfg.admin_listen,
                            &method,
                            &path,
                            tok.as_deref(),
                            Some("application/octet-stream"),
                            &raw,
                        )
                        .await?
                    }
                };
                print!("{b}");
                anyhow::ensure!(st == 200, "admin returned {st}");
                Ok(())
            }
            Cmd::Fingerprint => {
                let c = coop_server::tls::load_or_generate(&cfg.cert_path(), &cfg.key_path())?;
                println!("{}", c.fingerprint);
                Ok(())
            }
        }
    })
}
