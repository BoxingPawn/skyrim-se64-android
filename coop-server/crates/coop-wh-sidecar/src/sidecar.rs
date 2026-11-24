//! World-host sidecar event loop: bridges `coop-server` (QUIC) and headless SE64 C driver
//! (Unix domain socket IPC), handles exponential-backoff reconnects, checkpoint uploads,
//! snapshot downloads, and graceful `SIGTERM` handover.

use crate::ipc::{
    bind_ipc_socket, read_driver_msg, write_sidecar_msg, DriverMsg, IntentItemDelta, IntentPayload, PlayerStateEntry,
    ReviveSubkind, RevokeReason, SidecarMsg,
};
use crate::quic::{backoff_delay, sha256_file_and_size, ConnectParams, QuicEvent, QuicSession, WORLD_HOST_PID};
use anyhow::Result;
use coop_proto::msg::Msg;
use coop_proto::pb;
use prost::Message;
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};
use std::time::Duration;
use tokio::sync::{mpsc, watch};

#[derive(Clone, Debug)]
pub struct SidecarConfig {
    pub server: String,
    pub fingerprint: String,
    pub host_token: String,
    pub world: String,
    pub compat_hash: [u8; 32],
    pub name: String,
    pub build_id: String,
    pub ipc_socket: PathBuf,
    pub save_dir: PathBuf,
    pub health_file: Option<PathBuf>,
    pub handover_timeout: Duration,
}

/// Internal channel event delivering driver IPC messages & lifecycle changes.
enum IpcEv {
    Connected(mpsc::UnboundedSender<SidecarMsg>),
    Msg(DriverMsg),
    Disconnected,
}

/// Active driver IPC connection handle (outbound sender).
struct DriverConn {
    tx: mpsc::UnboundedSender<SidecarMsg>,
    ready: bool,
}

struct PendingUpload {
    path: PathBuf,
    size: u64,
    sha256: [u8; 32],
}

#[derive(Default)]
struct SessionState {
    lease_epoch: u64,
    last_delta_seq: u64,
    snapshot_rev: u64,
    snapshot_covers: u64,
    slot_to_pid: HashMap<u16, u32>,
    pending_upload: Option<PendingUpload>,
    handover_in_progress: Option<u64>,
    last_checkpoint_rev: u64,
    downloaded_snapshot: Option<(u64, u64, [u8; 32], PathBuf)>,
    pending_grant_for_driver: Option<(u64, u64, bool)>,
    ps_batch: Vec<PlayerStateEntry>,
}

/// Run the sidecar until `shutdown` signals `true` (graceful SIGTERM handover -> exit 0).
pub async fn run_sidecar(cfg: SidecarConfig, mut shutdown: watch::Receiver<bool>) -> Result<()> {
    tokio::fs::create_dir_all(&cfg.save_dir).await?;
    let listener = bind_ipc_socket(&cfg.ipc_socket)?;
    tracing::info!(socket = %cfg.ipc_socket.display(), "wh-sidecar IPC listening (0600)");

    let (ipc_tx, mut ipc_rx) = mpsc::unbounded_channel::<IpcEv>();
    let (ipc_stop_tx, mut ipc_stop_rx) = watch::channel(false);
    let ipc_accept_task = tokio::spawn(async move {
        let mut active_reader: Option<tokio::task::JoinHandle<()>> = None;
        let mut active_writer: Option<tokio::task::JoinHandle<()>> = None;
        loop {
            tokio::select! {
                _ = ipc_stop_rx.changed() => break,
                res = listener.accept() => {
                    let Ok((stream, _)) = res else { break };
                    if let Some(t) = active_reader.take() { t.abort(); }
                    if let Some(t) = active_writer.take() { t.abort(); }
                    let (mut rd, mut wr) = stream.into_split();
                    let (out_tx, mut out_rx) = mpsc::unbounded_channel::<SidecarMsg>();
                    let _ = ipc_tx.send(IpcEv::Connected(out_tx));
                    let seq = AtomicU32::new(1);
                    active_writer = Some(tokio::spawn(async move {
                        while let Some(m) = out_rx.recv().await {
                            let s = seq.fetch_add(1, Ordering::Relaxed);
                            if write_sidecar_msg(&mut wr, s, &m).await.is_err() {
                                break;
                            }
                        }
                    }));
                    let ipc_tx2 = ipc_tx.clone();
                    active_reader = Some(tokio::spawn(async move {
                        while let Ok(Some((_, m))) = read_driver_msg(&mut rd).await {
                            let _ = ipc_tx2.send(IpcEv::Msg(m));
                        }
                        let _ = ipc_tx2.send(IpcEv::Disconnected);
                    }));
                }
            }
        }
        if let Some(t) = active_reader { t.abort(); }
        if let Some(t) = active_writer { t.abort(); }
    });

    let mut driver: Option<DriverConn> = None;
    let mut attempt: u32 = 0;

    let connect_params = ConnectParams {
        server: cfg.server.clone(),
        fingerprint: cfg.fingerprint.clone(),
        host_token: cfg.host_token.clone(),
        world: cfg.world.clone(),
        compat_hash: cfg.compat_hash,
        name: cfg.name.clone(),
        build_id: cfg.build_id.clone(),
        save_dir: cfg.save_dir.clone(),
    };

    'outer: loop {
        if *shutdown.borrow() {
            break 'outer;
        }

        // Drain any pending IPC connect/ready messages before dialing.
        while let Ok(ev) = ipc_rx.try_recv() {
            match ev {
                IpcEv::Connected(tx) => driver = Some(DriverConn { tx, ready: false }),
                IpcEv::Msg(DriverMsg::Ready { .. }) => {
                    if let Some(d) = driver.as_mut() {
                        d.ready = true;
                    }
                }
                IpcEv::Msg(_) => {}
                IpcEv::Disconnected => driver = None,
            }
        }

        let (session, mut qrx) = match QuicSession::connect(&connect_params).await {
            Ok(s) => {
                attempt = 0;
                tracing::info!(
                    server = %cfg.server,
                    world = %cfg.world,
                    pid = s.0.welcome.player_id,
                    "connected to coop-server as world-host"
                );
                s
            }
            Err(e) => {
                let wait = backoff_delay(attempt);
                attempt = attempt.saturating_add(1);
                tracing::warn!(error = %e, retry_ms = wait.as_millis() as u64, "connect to coop-server failed; backing off");
                tokio::select! {
                    _ = shutdown.changed() => break 'outer,
                    _ = tokio::time::sleep(wait) => continue 'outer,
                    Some(ev) = ipc_rx.recv() => {
                        match ev {
                            IpcEv::Connected(tx) => driver = Some(DriverConn { tx, ready: false }),
                            IpcEv::Msg(DriverMsg::Ready { .. }) => if let Some(d) = driver.as_mut() { d.ready = true; },
                            IpcEv::Msg(_) => {}
                            IpcEv::Disconnected => driver = None,
                        }
                        continue 'outer;
                    }
                }
            }
        };

        let mut st = SessionState::default();
        if let Some(w) = &session.welcome.world {
            st.snapshot_rev = w.snapshot_rev;
            st.snapshot_covers = w.snapshot_covers_delta_seq;
            st.last_delta_seq = w.delta_seq;
            for m in &w.online {
                st.slot_to_pid.insert(m.slot as u16, m.player_id);
            }
        }
        if driver.as_ref().map(|d| d.ready).unwrap_or(false) {
            let _ = session.send_control(pb::JoinReady {}.into()).await;
        }
        touch_health(&cfg.health_file);

        let mut ps_flush = tokio::time::interval(Duration::from_millis(20));
        ps_flush.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);

        // Connected session loop.
        loop {
            tokio::select! {
                _ = shutdown.changed() => {
                    if *shutdown.borrow() {
                        graceful_sigterm_handover(&session, &mut qrx, &mut ipc_rx, &mut driver, &mut st, cfg.handover_timeout).await;
                        break 'outer;
                    }
                }
                _ = ps_flush.tick() => {
                    if !st.ps_batch.is_empty() {
                        let states = std::mem::take(&mut st.ps_batch);
                        send_driver(&driver, SidecarMsg::PlayerStateBatch { states });
                    }
                }
                qev = qrx.recv() => {
                    let Some(qev) = qev else { break };
                    match qev {
                        QuicEvent::Closed(why) => {
                            tracing::warn!(reason = %why, "QUIC connection closed; will reconnect");
                            if st.lease_epoch != 0 {
                                send_driver(&driver, SidecarMsg::LeaseRevoked {
                                    epoch: st.lease_epoch,
                                    reason: RevokeReason::Lost,
                                    deadline_ms: 0,
                                });
                            }
                            break;
                        }
                        QuicEvent::PlayerStateDgram { slot, tick, raw_body } => {
                            let pid = st.slot_to_pid.get(&slot).copied().unwrap_or(0);
                            st.ps_batch.push(PlayerStateEntry { player_id: pid, slot, tick, raw_state: raw_body });
                            if st.ps_batch.len() >= 16 {
                                let states = std::mem::take(&mut st.ps_batch);
                                send_driver(&driver, SidecarMsg::PlayerStateBatch { states });
                            }
                        }
                        QuicEvent::SnapshotDownloaded { rev, sha256, path } => {
                            let cov = st.snapshot_covers;
                            st.downloaded_snapshot = Some((rev, cov, sha256, path.clone()));
                            send_driver(&driver, SidecarMsg::LoadSnapshot {
                                rev,
                                covers_delta_seq: cov,
                                sha256,
                                path: path.to_string_lossy().to_string(),
                            });
                        }
                        QuicEvent::Msg { env, msg, .. } => {
                            handle_server_msg(&session, &driver, &mut st, env, msg).await;
                        }
                    }
                }
                ipc_ev = ipc_rx.recv() => {
                    let Some(ipc_ev) = ipc_ev else { break 'outer };
                    match ipc_ev {
                        IpcEv::Connected(tx) => {
                            driver = Some(DriverConn { tx, ready: false });
                        }
                        IpcEv::Disconnected => {
                            tracing::info!("driver IPC disconnected");
                            driver = None;
                        }
                        IpcEv::Msg(dmsg) => {
                            handle_driver_msg(&session, &mut driver, &mut st, &cfg.health_file, dmsg).await;
                        }
                    }
                }
            }
        }

        // Reconnect pause before next attempt.
        let wait = backoff_delay(attempt);
        attempt = attempt.saturating_add(1);
        tokio::select! {
            _ = shutdown.changed() => break 'outer,
            _ = tokio::time::sleep(wait) => {}
        }
    }

    let _ = ipc_stop_tx.send(true);
    let _ = tokio::time::timeout(Duration::from_millis(500), ipc_accept_task).await;
    remove_health(&cfg.health_file);
    let _ = std::fs::remove_file(&cfg.ipc_socket);
    tracing::info!("wh-sidecar stopped cleanly");
    Ok(())
}

fn send_driver(driver: &Option<DriverConn>, msg: SidecarMsg) {
    if let Some(d) = driver {
        let _ = d.tx.send(msg);
    }
}

async fn handle_server_msg(
    session: &QuicSession,
    driver: &Option<DriverConn>,
    st: &mut SessionState,
    env: pb::Envelope,
    msg: Msg,
) {
    if env.delta_seq > st.last_delta_seq {
        st.last_delta_seq = env.delta_seq;
    }
    match msg {
        Msg::WorldInfo(w) => {
            st.snapshot_rev = w.snapshot_rev;
            st.snapshot_covers = w.snapshot_covers_delta_seq;
            st.last_delta_seq = st.last_delta_seq.max(w.delta_seq);
            st.slot_to_pid.clear();
            for m in &w.online {
                st.slot_to_pid.insert(m.slot as u16, m.player_id);
            }
        }
        Msg::DeltaTail(t) => {
            for d in &t.deltas {
                if d.delta_seq > st.last_delta_seq {
                    st.last_delta_seq = d.delta_seq;
                }
            }
        }
        Msg::PlayerJoined(j) => {
            if let Some(m) = j.m {
                st.slot_to_pid.insert(m.slot as u16, m.player_id);
                send_driver(
                    driver,
                    SidecarMsg::PlayerJoined {
                        player_id: m.player_id,
                        slot: m.slot as u16,
                        kind: m.kind as u8,
                        name: m.name,
                    },
                );
            }
        }
        Msg::PlayerLeft(l) => {
            st.slot_to_pid.retain(|_, pid| *pid != l.player_id);
            send_driver(driver, SidecarMsg::PlayerLeft { player_id: l.player_id, reason: l.reason as u8 });
        }
        Msg::AuthorityGrant(g) => {
            st.lease_epoch = g.lease_epoch;
            st.last_delta_seq = st.last_delta_seq.max(g.last_delta_seq);
            st.handover_in_progress = None;
            st.pending_grant_for_driver = Some((g.lease_epoch, st.last_delta_seq, g.load_snapshot_first));
            if g.load_snapshot_first && st.snapshot_rev > 0 {
                let _ = session
                    .send_control(pb::SnapshotRequest { have_rev: 0, have_sha: vec![], offset: 0 }.into())
                    .await;
            }
            send_driver(
                driver,
                SidecarMsg::LeaseGranted {
                    epoch: g.lease_epoch,
                    last_delta_seq: st.last_delta_seq,
                    load_snapshot_first: g.load_snapshot_first,
                },
            );
        }
        Msg::AuthorityChanged(c) => {
            if c.new_authority != WORLD_HOST_PID && st.lease_epoch != 0 && c.lease_epoch >= st.lease_epoch {
                let prev = st.lease_epoch;
                st.lease_epoch = 0;
                st.pending_grant_for_driver = None;
                st.handover_in_progress = None;
                send_driver(
                    driver,
                    SidecarMsg::LeaseRevoked { epoch: prev, reason: RevokeReason::Lost, deadline_ms: 0 },
                );
            }
        }
        Msg::AuthorityHandoverBegin(h) => {
            st.handover_in_progress = Some(h.lease_epoch);
            let reason = match pb::HandoverReason::try_from(h.reason) {
                Ok(pb::HandoverReason::Leaving) => RevokeReason::HandoverLeaving,
                Ok(pb::HandoverReason::Background) => RevokeReason::HandoverBackground,
                Ok(pb::HandoverReason::BetterDevice) => RevokeReason::HandoverBetterDevice,
                Ok(pb::HandoverReason::Admin) => RevokeReason::HandoverAdmin,
                Ok(pb::HandoverReason::WorldHostOnline) => RevokeReason::HandoverWorldHostOnline,
                _ => RevokeReason::Lost,
            };
            if driver.is_some() {
                send_driver(
                    driver,
                    SidecarMsg::LeaseRevoked { epoch: h.lease_epoch, reason, deadline_ms: h.deadline_ms },
                );
            } else {
                // No driver attached: release cleanly right away.
                let _ = session
                    .send_control(
                        pb::AuthorityReleased {
                            lease_epoch: h.lease_epoch,
                            final_delta_seq: st.last_delta_seq,
                            checkpoint_rev: st.last_checkpoint_rev,
                        }
                        .into(),
                    )
                    .await;
                st.lease_epoch = 0;
                st.handover_in_progress = None;
            }
        }
        Msg::SnapshotOffer(o) => {
            st.snapshot_rev = o.rev;
            st.snapshot_covers = o.covers_delta_seq;
        }
        Msg::SnapshotUploadAck(ack) => {
            if let Some(up) = &st.pending_upload {
                let path = up.path.clone();
                let size = up.size;
                let sha = up.sha256;
                if let Err(e) = session.upload_snapshot_file(ack.upload_id, ack.next_offset, size, sha, &path).await {
                    tracing::error!(error = %e, "snapshot bulk upload failed");
                    st.pending_upload = None;
                }
            }
        }
        Msg::SnapshotCommitted(c) => {
            st.snapshot_rev = c.rev;
            st.snapshot_covers = c.covers_delta_seq;
            st.last_checkpoint_rev = c.rev;
            st.pending_upload = None;
            send_driver(
                driver,
                SidecarMsg::CheckpointCommitted { rev: c.rev, covers_delta_seq: c.covers_delta_seq },
            );
            if let Some(ep) = st.handover_in_progress.take() {
                let _ = session
                    .send_control(
                        pb::AuthorityReleased {
                            lease_epoch: ep,
                            final_delta_seq: st.last_delta_seq,
                            checkpoint_rev: c.rev,
                        }
                        .into(),
                    )
                    .await;
                st.lease_epoch = 0;
            }
        }
        Msg::Notice(n) => {
            tracing::warn!(code = n.code, detail = %n.detail, ref_type = n.ref_type, "server notice");
            if n.ref_type == pb::MsgType::SnapshotUploadBegin as u32 {
                st.pending_upload = None;
            }
        }
        // ---- Client intents forwarded to the driver
        Msg::ContainerOpenRequest(r) => {
            let f = r.container.unwrap_or_default();
            send_driver(
                driver,
                SidecarMsg::ClientIntent {
                    sender_player_id: if r.requester != 0 { r.requester } else { env.sender_player_id },
                    intent: IntentPayload::ContainerOpen { form_id: f.form_id, plugin_index: f.plugin_index },
                },
            );
        }
        Msg::ContainerDelta(d) if env.delta_seq == 0 => {
            let c = d.container.unwrap_or_default();
            let items = d
                .items
                .into_iter()
                .map(|it| {
                    let f = it.item.unwrap_or_default();
                    IntentItemDelta { form_id: f.form_id, plugin_index: f.plugin_index, delta: it.delta }
                })
                .collect();
            send_driver(
                driver,
                SidecarMsg::ClientIntent {
                    sender_player_id: if d.by_player != 0 { d.by_player } else { env.sender_player_id },
                    intent: IntentPayload::ContainerTake {
                        container_form_id: c.form_id,
                        container_plugin_index: c.plugin_index,
                        revision: d.revision,
                        items,
                    },
                },
            );
        }
        Msg::QuestStageRequest(q) => {
            let f = q.quest.unwrap_or_default();
            send_driver(
                driver,
                SidecarMsg::ClientIntent {
                    sender_player_id: if q.requester != 0 { q.requester } else { env.sender_player_id },
                    intent: IntentPayload::QuestTrigger {
                        quest_form_id: f.form_id,
                        quest_plugin_index: f.plugin_index,
                        stage: q.stage,
                        reason: q.reason,
                    },
                },
            );
        }
        Msg::ReviveStart(r) => {
            send_driver(
                driver,
                SidecarMsg::ClientIntent {
                    sender_player_id: env.sender_player_id,
                    intent: IntentPayload::Revive {
                        subkind: ReviveSubkind::Start,
                        reviver_pid: r.reviver,
                        target_pid: r.target,
                        method: r.method as u8,
                        health_pct: 0.0,
                    },
                },
            );
        }
        Msg::ReviveCancel(r) => {
            send_driver(
                driver,
                SidecarMsg::ClientIntent {
                    sender_player_id: env.sender_player_id,
                    intent: IntentPayload::Revive {
                        subkind: ReviveSubkind::Cancel,
                        reviver_pid: r.reviver,
                        target_pid: r.target,
                        method: 0,
                        health_pct: 0.0,
                    },
                },
            );
        }
        Msg::ReviveDone(r) => {
            send_driver(
                driver,
                SidecarMsg::ClientIntent {
                    sender_player_id: env.sender_player_id,
                    intent: IntentPayload::Revive {
                        subkind: ReviveSubkind::Done,
                        reviver_pid: r.reviver,
                        target_pid: r.target,
                        method: 0,
                        health_pct: r.health_pct,
                    },
                },
            );
        }
        Msg::Chat(c) => {
            send_driver(
                driver,
                SidecarMsg::ClientIntent {
                    sender_player_id: if c.player_id != 0 { c.player_id } else { env.sender_player_id },
                    intent: IntentPayload::Chat { text: c.text },
                },
            );
        }
        Msg::HitRequest(h) => {
            let w = h.weapon_or_spell.unwrap_or_default();
            send_driver(
                driver,
                SidecarMsg::ClientIntent {
                    sender_player_id: if h.attacker != 0 { h.attacker } else { env.sender_player_id },
                    intent: IntentPayload::Hit {
                        target_net_id: h.target,
                        weapon_form_id: w.form_id,
                        weapon_plugin_index: w.plugin_index,
                        damage_est: h.damage_local_estimate,
                        flags: h.flags,
                        tick: h.tick,
                    },
                },
            );
        }
        Msg::ActivateRequest(a) => {
            let f = a.r#ref.unwrap_or_default();
            send_driver(
                driver,
                SidecarMsg::ClientIntent {
                    sender_player_id: if a.requester != 0 { a.requester } else { env.sender_player_id },
                    intent: IntentPayload::Activate { ref_form_id: f.form_id, ref_plugin_index: f.plugin_index, kind: a.kind },
                },
            );
        }
        Msg::PickupRequest(p) => {
            let f = p.world_ref.unwrap_or_default();
            send_driver(
                driver,
                SidecarMsg::ClientIntent {
                    sender_player_id: if p.requester != 0 { p.requester } else { env.sender_player_id },
                    intent: IntentPayload::Pickup { ref_form_id: f.form_id, ref_plugin_index: f.plugin_index },
                },
            );
        }
        Msg::DialogueLockRequest(d) => {
            let f = d.npc_ref.unwrap_or_default();
            send_driver(
                driver,
                SidecarMsg::ClientIntent {
                    sender_player_id: if d.requester != 0 { d.requester } else { env.sender_player_id },
                    intent: IntentPayload::DialogueLock { npc_form_id: f.form_id, npc_plugin_index: f.plugin_index },
                },
            );
        }
        _ => {}
    }
}

async fn handle_driver_msg(
    session: &QuicSession,
    driver: &mut Option<DriverConn>,
    st: &mut SessionState,
    health_file: &Option<PathBuf>,
    msg: DriverMsg,
) {
    match msg {
        DriverMsg::Ready { world_name, build_id } => {
            tracing::info!(world = %world_name, build_id = %build_id, "SE64 driver ready");
            if let Some(d) = driver.as_mut() {
                d.ready = true;
            }
            let _ = session.send_control(pb::JoinReady {}.into()).await;
            // Re-deliver any downloaded snapshot and active lease to a newly-ready driver.
            if let Some((rev, cov, sha, path)) = &st.downloaded_snapshot {
                send_driver(
                    driver,
                    SidecarMsg::LoadSnapshot {
                        rev: *rev,
                        covers_delta_seq: *cov,
                        sha256: *sha,
                        path: path.to_string_lossy().to_string(),
                    },
                );
            }
            if let Some((epoch, seq, load_first)) = st.pending_grant_for_driver {
                send_driver(
                    driver,
                    SidecarMsg::LeaseGranted { epoch, last_delta_seq: seq, load_snapshot_first: load_first },
                );
            }
            touch_health(health_file);
        }
        DriverMsg::TickAck { tick, sim_hz, actors_active } => {
            tracing::trace!(tick, sim_hz, actors_active, "driver tick ack");
            touch_health(health_file);
        }
        DriverMsg::WorldStateDelta { msg_type, payload } => {
            if st.lease_epoch == 0 {
                tracing::debug!("dropping WorldStateDelta while not lease holder");
                return;
            }
            if msg_type == 0 {
                if let Ok(env) = pb::Envelope::decode(payload.as_slice()) {
                    let _ = session.send_world_raw_env(env, st.lease_epoch).await;
                }
            } else if let Ok(m) = Msg::decode(msg_type, &payload) {
                let _ = session.send_world(m, st.lease_epoch).await;
            }
        }
        DriverMsg::CheckpointReady { path, covers_delta_seq } => {
            start_checkpoint_upload(session, st, Path::new(&path), covers_delta_seq).await;
        }
        DriverMsg::ContainerGrant {
            container_form_id,
            container_plugin_index,
            holder_pid,
            requester_pid,
            granted,
            revision,
            contents,
        } => {
            if st.lease_epoch == 0 {
                return;
            }
            let m: Msg = pb::ContainerLease {
                container: Some(pb::FormRef { form_id: container_form_id, plugin_index: container_plugin_index }),
                holder: holder_pid,
                granted,
                revision,
                contents: contents
                    .into_iter()
                    .map(|c| pb::InvItem {
                        form: Some(pb::FormRef { form_id: c.form_id, plugin_index: c.plugin_index }),
                        count: c.count,
                        extra: vec![],
                        quest_item: c.quest_item,
                    })
                    .collect(),
                requester: requester_pid,
            }
            .into();
            let _ = session.send_world(m, st.lease_epoch).await;
        }
        DriverMsg::ContainerDelta {
            container_form_id,
            container_plugin_index,
            by_player,
            revision,
            items,
        } => {
            if st.lease_epoch == 0 {
                return;
            }
            let m: Msg = pb::ContainerDelta {
                container: Some(pb::FormRef { form_id: container_form_id, plugin_index: container_plugin_index }),
                items: items
                    .into_iter()
                    .map(|i| pb::ItemDelta {
                        item: Some(pb::FormRef { form_id: i.form_id, plugin_index: i.plugin_index }),
                        delta: i.delta,
                        extra: vec![],
                    })
                    .collect(),
                by_player,
                revision,
            }
            .into();
            let _ = session.send_world(m, st.lease_epoch).await;
        }
        DriverMsg::NpcStateDatagram { raw_datagram, .. } => {
            if st.lease_epoch != 0 {
                let _ = session.send_datagram_raw(raw_datagram);
            }
        }
        DriverMsg::PlayerGrantItem { target_pid, form_id, plugin_index, count, source, client_grant_key } => {
            if st.lease_epoch == 0 {
                return;
            }
            let m: Msg = pb::ItemGrant {
                grant_id: 0,
                target_player_id: target_pid,
                item: Some(pb::FormRef { form_id, plugin_index }),
                count,
                extra: vec![],
                source: source as i32,
                quest: None,
                client_grant_key,
            }
            .into();
            let _ = session.send_world(m, st.lease_epoch).await;
        }
    }
}

async fn start_checkpoint_upload(session: &QuicSession, st: &mut SessionState, path: &Path, covers_delta_seq: u64) {
    if st.lease_epoch == 0 {
        tracing::warn!("CheckpointReady ignored: not lease holder");
        return;
    }
    let p = path.to_path_buf();
    let res = tokio::task::spawn_blocking(move || sha256_file_and_size(&p)).await;
    let Ok(Ok((sha, size))) = res else {
        tracing::error!(path = %path.display(), "failed to read/hash checkpoint file");
        return;
    };
    let cov = covers_delta_seq.max(st.snapshot_covers).min(st.last_delta_seq);
    st.pending_upload = Some(PendingUpload { path: path.to_path_buf(), size, sha256: sha });
    let begin: Msg = pb::SnapshotUploadBegin {
        base_rev: st.snapshot_rev,
        lease_epoch: st.lease_epoch,
        covers_delta_seq: cov,
        size,
        sha: sha.to_vec(),
        game_time: None,
        net_ids: vec![],
    }
    .into();
    if let Err(e) = session.send_control(begin).await {
        tracing::error!(error = %e, "failed to send SnapshotUploadBegin");
        st.pending_upload = None;
    }
}

/// Graceful `SIGTERM` handover:
/// 1. Tell the driver `LeaseRevoked(ShutdownSigterm)` so it writes a final checkpoint.
/// 2. Send `Leave(LEAVE_QUIT)` to `coop-server`.
/// 3. Wait up to `timeout` for `CheckpointReady` -> upload snapshot -> `SnapshotCommitted`.
/// 4. Send `AuthorityReleased` cleanly and close QUIC with normal code 0.
async fn graceful_sigterm_handover(
    session: &QuicSession,
    qrx: &mut mpsc::UnboundedReceiver<QuicEvent>,
    ipc_rx: &mut mpsc::UnboundedReceiver<IpcEv>,
    driver: &mut Option<DriverConn>,
    st: &mut SessionState,
    timeout: Duration,
) {
    tracing::info!(epoch = st.lease_epoch, "graceful SIGTERM handover starting");
    if st.lease_epoch == 0 {
        let _ = session.send_control(pb::Leave { reason: pb::LeaveReason::LeaveQuit as i32 }.into()).await;
        tokio::time::sleep(Duration::from_millis(80)).await;
        session.close_normal(b"sigterm");
        return;
    }

    let epoch = st.lease_epoch;
    let dl_ms = timeout.as_millis().min(u32::MAX as u128) as u32;
    send_driver(
        driver,
        SidecarMsg::LeaseRevoked { epoch, reason: RevokeReason::ShutdownSigterm, deadline_ms: dl_ms },
    );
    let _ = session.send_control(pb::Leave { reason: pb::LeaveReason::LeaveQuit as i32 }.into()).await;

    let deadline = tokio::time::Instant::now() + timeout;
    let mut checkpoint_rev = st.last_checkpoint_rev;

    if driver.is_some() {
        loop {
            let now = tokio::time::Instant::now();
            if now >= deadline {
                tracing::warn!("SIGTERM handover deadline reached before checkpoint completed");
                break;
            }
            tokio::select! {
                _ = tokio::time::sleep_until(deadline) => break,
                ipc_ev = ipc_rx.recv() => {
                    match ipc_ev {
                        Some(IpcEv::Msg(DriverMsg::CheckpointReady { path, covers_delta_seq })) => {
                            start_checkpoint_upload(session, st, Path::new(&path), covers_delta_seq).await;
                        }
                        Some(IpcEv::Disconnected) | None => break,
                        _ => {}
                    }
                }
                qev = qrx.recv() => {
                    match qev {
                        Some(QuicEvent::Msg { msg: Msg::SnapshotUploadAck(ack), .. }) => {
                            if let Some(up) = &st.pending_upload {
                                let _ = session
                                    .upload_snapshot_file(ack.upload_id, ack.next_offset, up.size, up.sha256, &up.path)
                                    .await;
                            }
                        }
                        Some(QuicEvent::Msg { msg: Msg::SnapshotCommitted(c), .. }) => {
                            checkpoint_rev = c.rev;
                            st.snapshot_rev = c.rev;
                            st.pending_upload = None;
                            send_driver(driver, SidecarMsg::CheckpointCommitted { rev: c.rev, covers_delta_seq: c.covers_delta_seq });
                            break;
                        }
                        Some(QuicEvent::Closed(_)) | None => return,
                        _ => {}
                    }
                }
            }
        }
    }

    let _ = session
        .send_control(
            pb::AuthorityReleased {
                lease_epoch: epoch,
                final_delta_seq: st.last_delta_seq,
                checkpoint_rev,
            }
            .into(),
        )
        .await;
    tokio::time::sleep(Duration::from_millis(120)).await;
    session.close_normal(b"graceful-shutdown");
}

fn touch_health(path: &Option<PathBuf>) {
    if let Some(p) = path {
        let _ = std::fs::write(p, format!("{}\n", std::process::id()));
    }
}

fn remove_health(path: &Option<PathBuf>) {
    if let Some(p) = path {
        let _ = std::fs::remove_file(p);
    }
}
