//! One-shot helper mode: downloads the latest world snapshot `.ess` from `coop-server`
//! over the QUIC bulk stream and invokes `coop_ess::transplant_character_into_world_ess`
//! so a player can join a running co-op world with their own solo character in one command.

use crate::default_compat_hash;
use crate::invite::ParsedInvite;
use crate::quic::{ClientCred, ConnectParams, QuicEvent, QuicSession};
use crate::state::{write_atomic_file, StateStore};
use anyhow::{bail, Context, Result};
use coop_ess::{extract_character_record, parse_ess, transplant_character_into_world_ess, TransplantOptions};
use coop_proto::msg::Msg;
use coop_proto::pb;
use serde::Serialize;
use std::path::PathBuf;
use std::time::Duration;

#[derive(Clone, Debug)]
pub struct TransplantModeConfig {
    pub invite: ParsedInvite,
    pub server_override: Option<String>,
    pub world_override: Option<String>,
    pub name: String,
    pub compat_hash_override: Option<[u8; 32]>,
    pub state_dir: PathBuf,
    pub solo_ess: PathBuf,
    pub out_ess: PathBuf,
    pub preserve_world_location: bool,
    pub allow_compat_mismatch: bool,
}

#[derive(Debug, Serialize)]
pub struct TransplantSummary {
    pub world: String,
    pub world_snapshot_rev: u64,
    pub world_snapshot_path: String,
    pub out_ess: String,
    pub output_sha256: String,
    pub output_size: usize,
    pub remapped_ref_ids: usize,
    pub player_name: String,
}

pub async fn run_transplant_mode(cfg: TransplantModeConfig) -> Result<TransplantSummary> {
    let store = StateStore::new(cfg.state_dir.clone());
    store.ensure_dirs()?;

    // Validate solo .ess upfront before touching network.
    let solo_bytes = std::fs::read(&cfg.solo_ess)
        .with_context(|| format!("read solo save {}", cfg.solo_ess.display()))?;
    let parsed_solo = parse_ess(&solo_bytes).context("parse solo .ess")?;
    let char_rec = extract_character_record(&parsed_solo).context("extract CharacterRecord from solo .ess")?;

    let world = cfg
        .world_override
        .clone()
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| cfg.invite.world.clone());
    let server = cfg.server_override.clone().unwrap_or_else(|| cfg.invite.addr());
    let compat_hash = cfg.compat_hash_override.unwrap_or_else(default_compat_hash);

    let cred = match store.load_player_token(&world) {
        Some(tok) => ClientCred::PlayerToken(tok),
        None => ClientCred::Invite(cfg.invite.invite_token.clone()),
    };

    let cparams = ConnectParams {
        server,
        fingerprint: cfg.invite.fingerprint.clone(),
        cred,
        world: world.clone(),
        compat_hash,
        display_name: if cfg.name.is_empty() {
            char_rec.name.chars().take(24).collect()
        } else {
            cfg.name.clone()
        },
        platform: "linux-x86_64".into(),
        build_id: "coop-client-sidecar-transplant".into(),
        device_score: 100,
        can_be_authority: false,
        snapshot_cache_dir: store.snapshot_cache_dir(),
    };

    let (session, mut qrx) = QuicSession::connect(&cparams)
        .await
        .map_err(|e| anyhow::anyhow!("connect for snapshot download: {e}"))?;

    if session.welcome.player_token.len() == 32 {
        let tok: [u8; 32] = session.welcome.player_token.clone().try_into().unwrap();
        let _ = store.save_player_token(&world, &tok);
    }

    let snap_rev = session.welcome.world.as_ref().map(|w| w.snapshot_rev).unwrap_or(0);
    if snap_rev == 0 {
        let _ = session.send_control(pb::Leave { reason: pb::LeaveReason::LeaveQuit as i32 }.into()).await;
        session.close_normal(b"no-snapshot");
        bail!("world '{world}' has no committed snapshot yet (snapshot_rev=0)");
    }

    let snap_path = if let Some(cached) = store.cached_snapshot_path(snap_rev) {
        cached
    } else {
        session
            .send_control(pb::SnapshotRequest { have_rev: 0, have_sha: vec![], offset: 0 }.into())
            .await?;
        let dl = tokio::time::Instant::now() + Duration::from_secs(60);
        loop {
            match tokio::time::timeout_at(dl, qrx.recv()).await {
                Ok(Some(QuicEvent::SnapshotDownloaded { rev, path, .. })) if rev == snap_rev => break path,
                Ok(Some(QuicEvent::Msg { msg: Msg::Notice(n), .. })) => {
                    bail!("server notice during snapshot download: code={} {}", n.code, n.detail);
                }
                Ok(Some(QuicEvent::Closed(why))) => bail!("connection closed during snapshot download: {why}"),
                Ok(Some(_)) => continue,
                Ok(None) => bail!("QUIC event channel closed"),
                Err(_) => bail!("timed out waiting for world snapshot rev={snap_rev}"),
            }
        }
    };

    let _ = session.send_control(pb::Leave { reason: pb::LeaveReason::LeaveQuit as i32 }.into()).await;
    tokio::time::sleep(Duration::from_millis(30)).await;
    session.close_normal(b"transplant-done");

    let world_bytes = std::fs::read(&snap_path)
        .with_context(|| format!("read downloaded world snapshot {}", snap_path.display()))?;
    let opts = TransplantOptions {
        update_header_metadata: true,
        allow_compat_mismatch: cfg.allow_compat_mismatch,
        preserve_world_location: cfg.preserve_world_location,
        output_compression: None,
    };
    let out = transplant_character_into_world_ess(&world_bytes, &char_rec, &opts)
        .context("transplant solo character into world snapshot")?;

    let tmp = cfg.out_ess.with_extension(format!("ess.tmp-{}", std::process::id()));
    write_atomic_file(&tmp, &cfg.out_ess, &out.bytes, 0o644)?;

    Ok(TransplantSummary {
        world,
        world_snapshot_rev: snap_rev,
        world_snapshot_path: snap_path.to_string_lossy().to_string(),
        out_ess: cfg.out_ess.to_string_lossy().to_string(),
        output_sha256: out.stats.output_sha256,
        output_size: out.stats.output_size,
        remapped_ref_ids: out.stats.remapped_ref_ids,
        player_name: char_rec.name,
    })
}
