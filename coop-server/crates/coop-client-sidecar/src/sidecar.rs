//! Client sidecar event loop: bridges the local C11 `coop_client_ipc64.h` Unix socket
//! and `coop-server` over QUIC (`se64coop/1`).

use crate::default_compat_hash;
use crate::invite::{parse_invite_uri, ParsedInvite};
use crate::ipc::{
    bind_ipc_socket, read_client_msg, write_sidecar_msg, Bg3DialogueChoice, ClientMsg,
    MemberEventKind, MemberRole, PartyWipeAction, ReviveAction, SidecarMsg, WorldDeltaPayload,
};
use crate::quic::{backoff_delay, ClientCred, ConnectError, ConnectParams, QuicEvent, QuicSession};
use crate::state::StateStore;
use crate::voice::{compute_spatial, decode_local_udp, LocalVoiceEvent, VoiceBridge};
use anyhow::Result;
use coop_proto::datagram::{flags as ps_flags, Body as DgBody, Datagram, Header as DgHeader, PlayerState, Tag as DgTag};
use coop_proto::msg::Msg;
use coop_proto::pb;
use sha2::{Digest, Sha256};
use std::collections::HashMap;
use std::path::PathBuf;
use std::time::{Duration, Instant};
use tokio::sync::{mpsc, oneshot, watch};

#[derive(Clone, Debug)]
pub struct ClientSidecarConfig {
    pub socket: PathBuf,
    pub invite: Option<ParsedInvite>,
    pub server_override: Option<String>,
    pub world_override: Option<String>,
    pub name_override: Option<String>,
    pub compat_hash_override: Option<[u8; 32]>,
    pub can_be_authority_override: Option<bool>,
    pub state_dir: PathBuf,
    pub health_file: Option<PathBuf>,
    pub voice_dir: Option<PathBuf>,
}

struct OutboundFrame {
    msg: SidecarMsg,
    delivered: Option<oneshot::Sender<bool>>,
}

enum IpcEv {
    Connected(mpsc::UnboundedSender<OutboundFrame>),
    Msg(ClientMsg),
    Disconnected,
}

#[derive(Clone, Debug)]
struct HelloParams {
    invite: ParsedInvite,
    world: String,
    display_name: String,
    platform: String,
    build_id: String,
    device_score: u32,
    can_be_authority: bool,
    compat_hash: [u8; 32],
}

#[derive(Clone, Debug)]
struct MemberInfo {
    player_id: u32,
    slot: u16,
    role: MemberRole,
    downed: bool,
    rtt_ms: u32,
    name: String,
    platform: String,
}

#[derive(Default)]
struct SessionStats {
    player_states_tx: u64,
    remote_states_rx: u64,
    npc_batches_rx: u64,
    world_deltas_rx: u64,
    chat_rx: u64,
    grants_acked: u64,
    leash_updates_rx: u64,
}

#[derive(Clone, Debug)]
struct PendingSnapshotUpload {
    path: PathBuf,
    size: u64,
    sha256: [u8; 32],
}

#[derive(Default)]
struct SessionState {
    local_player_id: u32,
    local_slot: u16,
    authority_id: u32,
    lease_epoch: u64,
    server_time_us: u64,
    has_character: bool,
    world_name: String,
    snapshot_path: String,
    latest_snapshot_rev: u64,
    latest_delta_seq: u64,
    pending_upload: Option<PendingSnapshotUpload>,
    pending_load_snapshot: bool,
    join_ready_sent: bool,
    slot_to_pid: HashMap<u16, u32>,
    members: HashMap<u32, MemberInfo>,
    remote_appearances: HashMap<u32, SidecarMsg>,
    remote_equipment: HashMap<u32, SidecarMsg>,
    local_ps: Option<PlayerState>,
    remote_ps: HashMap<u16, PlayerState>,
    stats: SessionStats,
}

impl SessionState {
    fn from_welcome(w: &pb::Welcome, snapshot_path: String) -> Self {
        let mut st = Self {
            local_player_id: w.player_id,
            local_slot: w.slot as u16,
            server_time_us: w.server_time_us,
            has_character: w.has_character,
            snapshot_path,
            ..Default::default()
        };
        if let Some(info) = &w.world {
            st.world_name = info.name.clone();
            st.authority_id = info.authority_player_id;
            st.lease_epoch = info.lease_epoch;
            st.latest_snapshot_rev = info.snapshot_rev;
            st.latest_delta_seq = info.delta_seq;
            for m in &info.online {
                let mi = member_from_pb(m);
                st.slot_to_pid.insert(mi.slot, mi.player_id);
                st.members.insert(mi.player_id, mi);
            }
        }
        st
    }

    fn welcome_msg(&self) -> SidecarMsg {
        SidecarMsg::Welcome {
            player_id: self.local_player_id,
            slot: self.local_slot,
            authority_id: self.authority_id,
            lease_epoch: self.lease_epoch,
            server_time_us: self.server_time_us,
            has_character: self.has_character,
            world_name: self.world_name.clone(),
            snapshot_path: self.snapshot_path.clone(),
        }
    }
}

fn member_from_pb(m: &pb::Member) -> MemberInfo {
    let role = match pb::Role::try_from(m.role) {
        Ok(pb::Role::Authority) => MemberRole::Authority,
        Ok(pb::Role::Joining) => MemberRole::Joining,
        _ => MemberRole::Guest,
    };
    MemberInfo {
        player_id: m.player_id,
        slot: m.slot as u16,
        role,
        downed: m.downed,
        rtt_ms: m.rtt_ms,
        name: m.name.clone(),
        platform: m.platform.clone(),
    }
}

fn member_update_msg(event_kind: MemberEventKind, m: &MemberInfo) -> SidecarMsg {
    SidecarMsg::MemberUpdate {
        event_kind,
        player_id: m.player_id,
        slot: m.slot,
        role: m.role,
        downed: m.downed,
        rtt_ms: m.rtt_ms,
        name: m.name.clone(),
        platform: m.platform.clone(),
    }
}

fn send_ipc(tx: &Option<mpsc::UnboundedSender<OutboundFrame>>, msg: SidecarMsg) {
    if let Some(tx) = tx {
        let _ = tx.send(OutboundFrame { msg, delivered: None });
    }
}

async fn send_ipc_and_confirm(tx: &Option<mpsc::UnboundedSender<OutboundFrame>>, msg: SidecarMsg) -> bool {
    let Some(tx) = tx else { return false };
    let (ack_tx, ack_rx) = oneshot::channel();
    if tx.send(OutboundFrame { msg, delivered: Some(ack_tx) }).is_err() {
        return false;
    }
    tokio::time::timeout(Duration::from_secs(2), ack_rx)
        .await
        .ok()
        .and_then(|r| r.ok())
        .unwrap_or(false)
}

fn resolve_hello_params(cfg: &ClientSidecarConfig, hello: &ClientMsg) -> Result<HelloParams> {
    let ClientMsg::Hello {
        can_be_authority,
        device_score,
        compat_hash,
        invite_uri,
        world_name,
        display_name,
        platform,
        build_id,
        ..
    } = hello
    else {
        anyhow::bail!("expected ClientHello");
    };

    let invite = if let Some(cli_inv) = &cfg.invite {
        cli_inv.clone()
    } else if !invite_uri.is_empty() {
        parse_invite_uri(invite_uri)?
    } else {
        anyhow::bail!("no invite URI provided via CLI (--invite/--config) or ClientHello");
    };

    let world = cfg
        .world_override
        .clone()
        .filter(|s| !s.is_empty())
        .or_else(|| if invite.has_explicit_world { Some(invite.world.clone()) } else { None })
        .or_else(|| if !world_name.is_empty() { Some(world_name.clone()) } else { None })
        .unwrap_or_else(|| invite.world.clone());

    let display_name = cfg
        .name_override
        .clone()
        .filter(|s| !s.is_empty())
        .or_else(|| if !display_name.is_empty() { Some(display_name.clone()) } else { None })
        .unwrap_or_else(|| "Player".to_string());

    let compat_hash = if let Some(h) = cfg.compat_hash_override {
        h
    } else if *compat_hash != [0u8; 32] {
        *compat_hash
    } else {
        default_compat_hash()
    };

    let platform = if platform.is_empty() {
        "linux-x86_64".to_string()
    } else {
        platform.clone()
    };
    let build_id = if build_id.is_empty() {
        "coop-client-sidecar-0.2".to_string()
    } else {
        build_id.clone()
    };

    Ok(HelloParams {
        invite,
        world,
        display_name,
        platform,
        build_id,
        device_score: *device_score as u32,
        can_be_authority: cfg.can_be_authority_override.unwrap_or(*can_be_authority),
        compat_hash,
    })
}

/// Run the client sidecar until `shutdown` signals `true` (clean `Leave` + exit 0).
pub async fn run_client_sidecar(cfg: ClientSidecarConfig, mut shutdown: watch::Receiver<bool>) -> Result<()> {
    let store = StateStore::new(cfg.state_dir.clone());
    store.ensure_dirs()?;

    let listener = bind_ipc_socket(&cfg.socket)?;
    tracing::info!(socket = %cfg.socket.display(), "client-sidecar IPC listening (0600)");

    let voice_dir = cfg
        .voice_dir
        .clone()
        .or_else(|| std::env::current_dir().ok())
        .unwrap_or_else(|| cfg.state_dir.clone());
    let mut voice_bridge = match VoiceBridge::bind(&voice_dir).await {
        Ok(vb) => {
            tracing::info!(dir = %voice_dir.display(), "local UDP voice bridge listening");
            Some(vb)
        }
        Err(e) => {
            tracing::warn!(error = %e, "voice bridge bind failed; continuing without voice");
            None
        }
    };
    let mut voice_rx_buf = vec![0u8; 1500];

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
                    let (out_tx, mut out_rx) = mpsc::unbounded_channel::<OutboundFrame>();
                    let _ = ipc_tx.send(IpcEv::Connected(out_tx));
                    active_writer = Some(tokio::spawn(async move {
                        while let Some(frame) = out_rx.recv().await {
                            let ok = write_sidecar_msg(&mut wr, &frame.msg).await.is_ok();
                            if let Some(ack) = frame.delivered {
                                let _ = ack.send(ok);
                            }
                            if !ok {
                                break;
                            }
                        }
                    }));
                    let ipc_tx2 = ipc_tx.clone();
                    active_reader = Some(tokio::spawn(async move {
                        loop {
                            match read_client_msg(&mut rd).await {
                                Ok(Some(m)) => {
                                    if ipc_tx2.send(IpcEv::Msg(m)).is_err() {
                                        break;
                                    }
                                }
                                Ok(None) => break,
                                Err(e) => {
                                    tracing::warn!(error = %e, "client IPC read error; closing local connection");
                                    break;
                                }
                            }
                        }
                        let _ = ipc_tx2.send(IpcEv::Disconnected);
                    }));
                }
            }
        }
        if let Some(t) = active_reader { t.abort(); }
        if let Some(t) = active_writer { t.abort(); }
    });

    let mut client_tx: Option<mpsc::UnboundedSender<OutboundFrame>> = None;
    let mut hello_params: Option<HelloParams> = None;
    let mut attempt: u32 = 0;
    let t0 = Instant::now();
    let mut total_stats = SessionStats::default();

    'outer: loop {
        if *shutdown.borrow() {
            break 'outer;
        }

        // Wait until we have a ClientHello (gives us display_name, platform, build_id, invite_uri).
        while hello_params.is_none() {
            tokio::select! {
                _ = shutdown.changed() => {
                    if *shutdown.borrow() {
                        break 'outer;
                    }
                }
                ev = ipc_rx.recv() => {
                    let Some(ev) = ev else { break 'outer };
                    match ev {
                        IpcEv::Connected(tx) => {
                            client_tx = Some(tx);
                            tracing::info!("C client connected to IPC socket");
                        }
                        IpcEv::Disconnected => {
                            client_tx = None;
                            tracing::info!("C client disconnected before ClientHello");
                        }
                        IpcEv::Msg(m @ ClientMsg::Hello { .. }) => {
                            match resolve_hello_params(&cfg, &m) {
                                Ok(hp) => {
                                    tracing::info!(
                                        world = %hp.world,
                                        name = %hp.display_name,
                                        platform = %hp.platform,
                                        server = %cfg.server_override.as_deref().unwrap_or(&hp.invite.addr()),
                                        "ClientHello accepted"
                                    );
                                    hello_params = Some(hp);
                                }
                                Err(e) => {
                                    tracing::error!(error = %e, "invalid ClientHello / invite config");
                                }
                            }
                        }
                        IpcEv::Msg(_) => {}
                    }
                }
            }
        }

        let hp = hello_params.clone().unwrap();
        let server_addr = cfg.server_override.clone().unwrap_or_else(|| hp.invite.addr());
        let saved_tok = store.load_player_token(&hp.world);
        let cred = match saved_tok {
            Some(tok) => ClientCred::PlayerToken(tok),
            None => ClientCred::Invite(hp.invite.invite_token.clone()),
        };

        let cparams = ConnectParams {
            server: server_addr.clone(),
            fingerprint: hp.invite.fingerprint.clone(),
            cred: cred.clone(),
            world: hp.world.clone(),
            compat_hash: hp.compat_hash,
            display_name: hp.display_name.clone(),
            platform: hp.platform.clone(),
            build_id: hp.build_id.clone(),
            device_score: hp.device_score,
            can_be_authority: hp.can_be_authority,
            snapshot_cache_dir: store.snapshot_cache_dir(),
        };

        let (session, mut qrx) = match QuicSession::connect(&cparams).await {
            Ok(s) => {
                attempt = 0;
                s
            }
            Err(ConnectError::Rejected { code: pb::RejectCode::BadToken, detail })
                if matches!(cred, ClientCred::PlayerToken(_)) =>
            {
                tracing::warn!(detail = %detail, "stored player_token rejected; falling back to invite_token");
                store.clear_player_token(&hp.world);
                continue 'outer;
            }
            Err(e) => {
                let wait = backoff_delay(attempt);
                attempt = attempt.saturating_add(1);
                tracing::warn!(error = %e, server = %server_addr, retry_ms = wait.as_millis() as u64, "connect to coop-server failed; backing off");
                tokio::select! {
                    _ = shutdown.changed() => break 'outer,
                    _ = tokio::time::sleep(wait) => continue 'outer,
                    Some(ev) = ipc_rx.recv() => {
                        match ev {
                            IpcEv::Connected(tx) => client_tx = Some(tx),
                            IpcEv::Disconnected => client_tx = None,
                            IpcEv::Msg(m @ ClientMsg::Hello { .. }) => {
                                if let Ok(new_hp) = resolve_hello_params(&cfg, &m) {
                                    hello_params = Some(new_hp);
                                }
                            }
                            IpcEv::Msg(ClientMsg::Leave { .. }) => {
                                hello_params = None;
                            }
                            IpcEv::Msg(_) => {}
                        }
                        continue 'outer;
                    }
                }
            }
        };

        // Persist rotated player_token atomically.
        if session.welcome.player_token.len() == 32 {
            let tok: [u8; 32] = session.welcome.player_token.clone().try_into().unwrap();
            if let Err(e) = store.save_player_token(&hp.world, &tok) {
                tracing::warn!(error = %e, "failed to persist rotated player_token");
            }
        }

        let cached_snap = session
            .welcome
            .world
            .as_ref()
            .and_then(|w| if w.snapshot_rev > 0 { store.cached_snapshot_path(w.snapshot_rev) } else { None })
            .map(|p| p.to_string_lossy().to_string())
            .unwrap_or_default();

        let mut st = SessionState::from_welcome(&session.welcome, cached_snap);
        tracing::info!(
            pid = st.local_player_id,
            slot = st.local_slot,
            auth = st.authority_id,
            epoch = st.lease_epoch,
            world = %st.world_name,
            online = st.members.len(),
            "connected to coop-server"
        );
        touch_health(&cfg.health_file);

        // Deliver ClientWelcome + initial online roster to C client.
        send_ipc(&client_tx, st.welcome_msg());
        for m in st.members.values() {
            send_ipc(&client_tx, member_update_msg(MemberEventKind::Join, m));
        }

        let mut clock_ping_iv = tokio::time::interval(Duration::from_secs(2));
        clock_ping_iv.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);

        let mut client_requested_leave = false;

        // Connected session loop.
        loop {
            tokio::select! {
                _ = shutdown.changed() => {
                    if *shutdown.borrow() {
                        let _ = session.send_control(pb::Leave { reason: pb::LeaveReason::LeaveQuit as i32 }.into()).await;
                        tokio::time::sleep(Duration::from_millis(50)).await;
                        session.close_normal(b"sigterm");
                        break 'outer;
                    }
                }
                _ = clock_ping_iv.tick() => {
                    let us = t0.elapsed().as_micros() as u64;
                    session.send_clock_ping(us);
                }
                v_res = async {
                    match voice_bridge.as_ref() {
                        Some(vb) => vb.sock.recv_from(&mut voice_rx_buf).await.ok(),
                        None => std::future::pending().await,
                    }
                } => {
                    if let Some((n, addr)) = v_res {
                        if let Some(ev) = decode_local_udp(&voice_rx_buf[..n], addr) {
                            match ev {
                                LocalVoiceEvent::Heartbeat(a) => {
                                    if let Some(vb) = voice_bridge.as_mut() {
                                        vb.peer_addr = Some(a);
                                    }
                                }
                                LocalVoiceEvent::TxFrame { addr: a, mut frame } => {
                                    if let Some(vb) = voice_bridge.as_mut() {
                                        vb.peer_addr = Some(a);
                                    }
                                    if let Some(lps) = st.local_ps.as_ref() {
                                        if (lps.flags & ps_flags::SNEAKING) != 0 {
                                            frame.flags |= 0x01;
                                        }
                                        if (lps.flags & ps_flags::IN_DIALOGUE) != 0 {
                                            frame.flags |= 0x02;
                                        }
                                    }
                                    let dg = Datagram {
                                        header: DgHeader {
                                            tag: DgTag::VoiceFrame,
                                            proto_minor: 0,
                                            sender_slot: st.local_slot,
                                            tick: frame.seq as u32,
                                        },
                                        body: DgBody::VoiceFrame(frame),
                                    };
                                    session.send_datagram_raw(dg.encode());
                                }
                            }
                        }
                    }
                }
                qev = qrx.recv() => {
                    let Some(qev) = qev else { break };
                    match qev {
                        QuicEvent::Closed(why) => {
                            tracing::warn!(reason = %why, "QUIC connection closed; will reconnect");
                            break;
                        }
                        QuicEvent::PlayerStateDgram { sender_slot, raw } => {
                            if let Ok(dg) = Datagram::decode(&raw) {
                                if let DgBody::PlayerState(ps) = dg.body {
                                    st.remote_ps.insert(sender_slot, ps);
                                }
                            }
                            if let Some(&pid) = st.slot_to_pid.get(&sender_slot) {
                                if pid != st.local_player_id && pid != 0 {
                                    st.stats.remote_states_rx += 1;
                                    total_stats.remote_states_rx += 1;
                                    send_ipc(&client_tx, SidecarMsg::RemotePlayerState {
                                        player_id: pid,
                                        raw_datagram: raw,
                                    });
                                }
                            }
                        }
                        QuicEvent::VoiceFrameDgram { sender_slot, frame } => {
                            let pid = st.slot_to_pid.get(&sender_slot).copied().unwrap_or(0);
                            if pid != st.local_player_id {
                                let sp = compute_spatial(st.local_ps.as_ref(), st.remote_ps.get(&sender_slot));
                                if let Some(vb) = voice_bridge.as_mut() {
                                    if sp.same_cell != 0 || (frame.flags & 0x02) != 0 {
                                        vb.update_lip(sender_slot, pid, &frame);
                                    }
                                    vb.send_rx(sender_slot, &frame, sp).await;
                                }
                            }
                        }
                        QuicEvent::NpcStateDgram { raw } => {
                            st.stats.npc_batches_rx += 1;
                            total_stats.npc_batches_rx += 1;
                            send_ipc(&client_tx, SidecarMsg::NpcStateBatch { raw_datagram: raw });
                        }
                        QuicEvent::ClockPong { .. } => {
                            touch_health(&cfg.health_file);
                        }
                        QuicEvent::SnapshotDownloaded { rev, path, .. } => {
                            st.latest_snapshot_rev = st.latest_snapshot_rev.max(rev);
                            st.snapshot_path = path.to_string_lossy().to_string();
                            let flags = if st.pending_load_snapshot { 2u8 } else { 0u8 };
                            st.pending_load_snapshot = false;
                            tracing::info!(rev, flags, path = %st.snapshot_path, "world snapshot cached");
                            send_ipc(
                                &client_tx,
                                SidecarMsg::SnapshotStatus {
                                    rev,
                                    covers_delta_seq: st.latest_delta_seq,
                                    flags,
                                    path: st.snapshot_path.clone(),
                                },
                            );
                        }
                        QuicEvent::Msg { env, msg, .. } => {
                            handle_server_msg(&session, &client_tx, &mut st, &mut total_stats, env, msg).await;
                        }
                    }
                }
                ipc_ev = ipc_rx.recv() => {
                    let Some(ipc_ev) = ipc_ev else { break 'outer };
                    match ipc_ev {
                        IpcEv::Connected(tx) => {
                            client_tx = Some(tx);
                            tracing::info!("C client reconnected to IPC socket; replaying Welcome + roster + cached appearance/equipment");
                            send_ipc(&client_tx, st.welcome_msg());
                            for m in st.members.values() {
                                send_ipc(&client_tx, member_update_msg(MemberEventKind::Join, m));
                            }
                            for app in st.remote_appearances.values() {
                                send_ipc(&client_tx, app.clone());
                            }
                            for eq in st.remote_equipment.values() {
                                send_ipc(&client_tx, eq.clone());
                            }
                        }
                        IpcEv::Disconnected => {
                            tracing::info!("C client IPC disconnected");
                            client_tx = None;
                        }
                        IpcEv::Msg(cmsg) => {
                            match handle_client_msg(&cfg, &session, &client_tx, &mut st, &mut total_stats, cmsg).await {
                                ClientAction::Continue => {}
                                ClientAction::UpdateHello(new_hp) => {
                                    hello_params = Some(new_hp);
                                }
                                ClientAction::Leave => {
                                    client_requested_leave = true;
                                    hello_params = None;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }

        if client_requested_leave {
            // Wait for next ClientHello (or shutdown) without immediately redialing.
            continue 'outer;
        }

        // Reconnect pause after unexpected QUIC drop.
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
    let _ = std::fs::remove_file(&cfg.socket);
    tracing::info!(
        player_states_tx = total_stats.player_states_tx,
        remote_states_rx = total_stats.remote_states_rx,
        npc_batches_rx = total_stats.npc_batches_rx,
        world_deltas_rx = total_stats.world_deltas_rx,
        chat_rx = total_stats.chat_rx,
        grants_acked = total_stats.grants_acked,
        leash_updates_rx = total_stats.leash_updates_rx,
        "client-sidecar stopped cleanly"
    );
    Ok(())
}

enum ClientAction {
    Continue,
    UpdateHello(HelloParams),
    Leave,
}

async fn handle_client_msg(
    cfg: &ClientSidecarConfig,
    session: &QuicSession,
    client_tx: &Option<mpsc::UnboundedSender<OutboundFrame>>,
    st: &mut SessionState,
    total_stats: &mut SessionStats,
    msg: ClientMsg,
) -> ClientAction {
    match msg {
        ClientMsg::Hello { .. } => {
            // Client re-sent Hello on an active session: replay Welcome + roster + cached appearance/equipment.
            send_ipc(client_tx, st.welcome_msg());
            for m in st.members.values() {
                send_ipc(client_tx, member_update_msg(MemberEventKind::Join, m));
            }
            for app in st.remote_appearances.values() {
                send_ipc(client_tx, app.clone());
            }
            for eq in st.remote_equipment.values() {
                send_ipc(client_tx, eq.clone());
            }
            if let Ok(new_hp) = resolve_hello_params(cfg, &msg) {
                return ClientAction::UpdateHello(new_hp);
            }
        }
        ClientMsg::PlayerStateDatagram { raw_datagram } => {
            if let Ok(dg) = Datagram::decode(&raw_datagram) {
                if let DgBody::PlayerState(ps) = dg.body {
                    st.local_ps = Some(ps);
                }
            }
            if !st.join_ready_sent {
                // C client (`coop_client_loop64.h`) begins streaming once in-world; ensure server promotes JOINING -> GUEST.
                st.join_ready_sent = true;
                let _ = session.send_control(pb::JoinReady {}.into()).await;
            }
            if session.send_datagram_raw(raw_datagram) {
                st.stats.player_states_tx += 1;
                total_stats.player_states_tx += 1;
            }
        }
        ClientMsg::CellChange {
            cell_form_id,
            plugin_index,
            pos,
            rot_z,
            via_load_door,
            door_form_id,
            door_plugin_index,
        } => {
            let m: Msg = pb::CellChange {
                player_id: st.local_player_id,
                cell_or_ws: Some(pb::FormRef { form_id: cell_form_id, plugin_index }),
                pos: Some(pb::Vec3 { x: pos[0], y: pos[1], z: pos[2] }),
                rot_z,
                via_load_door,
                door_ref: if via_load_door || door_form_id != 0 {
                    Some(pb::FormRef { form_id: door_form_id, plugin_index: door_plugin_index })
                } else {
                    None
                },
            }
            .into();
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::ChatSend { text } => {
            let m: Msg = pb::Chat { player_id: st.local_player_id, text }.into();
            let _ = session.send_chat(m).await;
        }
        ClientMsg::ReviveAction {
            action,
            target_player_id,
            method,
            health_pct,
            pos,
            bleedout_ms,
        } => {
            let m: Msg = match action {
                ReviveAction::Downed => pb::PlayerDowned {
                    player_id: st.local_player_id,
                    killer: target_player_id,
                    pos: Some(pb::Vec3 { x: pos[0], y: pos[1], z: pos[2] }),
                    bleedout_ms,
                }
                .into(),
                ReviveAction::Start => pb::ReviveStart {
                    reviver: st.local_player_id,
                    target: target_player_id,
                    method: method as i32,
                }
                .into(),
                ReviveAction::Cancel => pb::ReviveCancel {
                    reviver: st.local_player_id,
                    target: target_player_id,
                }
                .into(),
                ReviveAction::Done => pb::ReviveDone {
                    target: target_player_id,
                    health_pct,
                    reviver: st.local_player_id,
                }
                .into(),
                ReviveAction::GiveUp => pb::PlayerOut {
                    player_id: st.local_player_id,
                    reason: pb::OutReason::GaveUp as i32,
                }
                .into(),
            };
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::JoinReady { .. } => {
            st.join_ready_sent = true;
            let _ = session.send_control(pb::JoinReady {}.into()).await;
        }
        ClientMsg::Leave { reason } => {
            let r = if reason == 1 {
                pb::LeaveReason::LeaveBackground
            } else {
                pb::LeaveReason::LeaveQuit
            };
            let _ = session.send_control(pb::Leave { reason: r as i32 }.into()).await;
            tokio::time::sleep(Duration::from_millis(50)).await;
            session.close_normal(b"client-leave");
            return ClientAction::Leave;
        }
        ClientMsg::Bg3DialogueSessionStart {
            session_id,
            npc_form_id,
            npc_plugin_index,
            auto_listen_nearby,
            npc_name,
        } => {
            let m: Msg = pb::DialogueSessionStart {
                session_id,
                npc_ref: Some(pb::FormRef { form_id: npc_form_id, plugin_index: npc_plugin_index }),
                speaker_player_id: st.local_player_id,
                npc_name,
                listener_player_ids: vec![],
                auto_listen_nearby,
            }
            .into();
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::Bg3DialogueLine {
            session_id,
            npc_form_id,
            npc_plugin_index,
            topic_form_id,
            topic_plugin_index,
            topic_info_form_id,
            topic_info_plugin_index,
            response_index,
            duration_ms,
            emotion_type,
            subtitle_text,
        } => {
            let m: Msg = pb::DialogueLine {
                session_id,
                npc_ref: Some(pb::FormRef { form_id: npc_form_id, plugin_index: npc_plugin_index }),
                speaker_player_id: st.local_player_id,
                topic_form: Some(pb::FormRef { form_id: topic_form_id, plugin_index: topic_plugin_index }),
                topic_info_form: Some(pb::FormRef {
                    form_id: topic_info_form_id,
                    plugin_index: topic_info_plugin_index,
                }),
                response_index,
                subtitle_text,
                duration_ms,
                emotion_type,
            }
            .into();
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::Bg3DialogueChoices {
            session_id,
            npc_form_id,
            npc_plugin_index,
            choices,
        } => {
            let pb_choices = choices
                .into_iter()
                .map(|c| pb::DialogueChoice {
                    topic_form: Some(pb::FormRef {
                        form_id: c.topic_form_id,
                        plugin_index: c.topic_plugin_index,
                    }),
                    topic_info_form: Some(pb::FormRef {
                        form_id: c.topic_info_form_id,
                        plugin_index: c.topic_info_plugin_index,
                    }),
                    prompt_text: c.prompt_text,
                    said_before: c.said_before,
                })
                .collect();
            let m: Msg = pb::DialogueChoices {
                session_id,
                npc_ref: Some(pb::FormRef { form_id: npc_form_id, plugin_index: npc_plugin_index }),
                choices: pb_choices,
            }
            .into();
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::Bg3DialogueVote {
            session_id,
            topic_form_id,
            topic_plugin_index,
            topic_info_form_id,
            topic_info_plugin_index,
        } => {
            let m: Msg = pb::DialogueVote {
                session_id,
                voter_player_id: st.local_player_id,
                topic_form: Some(pb::FormRef { form_id: topic_form_id, plugin_index: topic_plugin_index }),
                topic_info_form: Some(pb::FormRef {
                    form_id: topic_info_form_id,
                    plugin_index: topic_info_plugin_index,
                }),
            }
            .into();
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::Bg3DialogueChoicePicked {
            session_id,
            topic_form_id,
            topic_plugin_index,
            topic_info_form_id,
            topic_info_plugin_index,
            prompt_text,
        } => {
            let m: Msg = pb::DialogueChoicePicked {
                session_id,
                speaker_player_id: st.local_player_id,
                topic_form: Some(pb::FormRef { form_id: topic_form_id, plugin_index: topic_plugin_index }),
                topic_info_form: Some(pb::FormRef {
                    form_id: topic_info_form_id,
                    plugin_index: topic_info_plugin_index,
                }),
                prompt_text,
            }
            .into();
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::Bg3DialogueListenToggle {
            session_id,
            npc_form_id,
            npc_plugin_index,
            listening,
        } => {
            let m: Msg = pb::DialogueListenToggle {
                session_id,
                npc_ref: Some(pb::FormRef { form_id: npc_form_id, plugin_index: npc_plugin_index }),
                player_id: st.local_player_id,
                listening,
            }
            .into();
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::Bg3DialogueSessionEnd {
            session_id,
            npc_form_id,
            npc_plugin_index,
        } => {
            let m: Msg = pb::DialogueSessionEnd {
                session_id,
                npc_ref: Some(pb::FormRef { form_id: npc_form_id, plugin_index: npc_plugin_index }),
                speaker_player_id: st.local_player_id,
            }
            .into();
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::Equipment {
            right_fid,
            left_fid,
            ammo_fid,
            shout_fid,
            revision,
            armor_fids,
            ..
        } => {
            let opt_fr = |fid: u32| {
                if fid == 0 {
                    None
                } else {
                    Some(pb::FormRef { form_id: fid, plugin_index: 0 })
                }
            };
            let m: Msg = pb::Equipment {
                player_id: st.local_player_id,
                right: opt_fr(right_fid),
                left: opt_fr(left_fid),
                ammo: opt_fr(ammo_fid),
                shout: opt_fr(shout_fid),
                armor: armor_fids
                    .into_iter()
                    .map(|form_id| pb::FormRef { form_id, plugin_index: 0 })
                    .collect(),
                revision,
            }
            .into();
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::CharacterAppearance {
            race_fid,
            female,
            weight,
            height,
            hair_fid,
            eyes_fid,
            hair_color,
            skin_color,
            blob_version,
            name,
            head_part_fids,
            tint_colors,
            facegen_morphs,
            ..
        } => {
            let opt_fr = |fid: u32| {
                if fid == 0 {
                    None
                } else {
                    Some(pb::FormRef { form_id: fid, plugin_index: 0 })
                }
            };
            let m: Msg = pb::CharacterAppearance {
                race: opt_fr(race_fid),
                female,
                weight,
                height,
                facegen_morphs,
                tint_colors,
                hair: opt_fr(hair_fid),
                eyes: opt_fr(eyes_fid),
                name,
                blob_version,
                player_id: st.local_player_id,
                head_parts: head_part_fids
                    .into_iter()
                    .map(|form_id| pb::FormRef { form_id, plugin_index: 0 })
                    .collect(),
                hair_color,
                skin_color,
            }
            .into();
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::AnimEvent {
            event_id,
            flags,
            form_id,
            tick,
            ..
        } => {
            let m: Msg = pb::AnimEvent {
                player_id: st.local_player_id,
                event_id,
                flags,
                form_id,
                tick,
            }
            .into();
            let _ = session.send_world(m, 0).await;
        }
        ClientMsg::SpellCast {
            caster_id,
            spell_fid,
            hand,
            phase,
            target_pos,
            target_id,
            tick,
        } => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            let caster = if is_auth && caster_id != 0 {
                caster_id
            } else {
                st.local_player_id
            };
            let epoch = if is_auth { st.lease_epoch } else { 0 };
            let m: Msg = pb::SpellCast {
                caster,
                spell: if spell_fid == 0 {
                    None
                } else {
                    Some(pb::FormRef { form_id: spell_fid, plugin_index: 0 })
                },
                hand,
                phase,
                target_pos: Some(pb::Vec3 {
                    x: target_pos[0],
                    y: target_pos[1],
                    z: target_pos[2],
                }),
                target: target_id,
                tick,
            }
            .into();
            let _ = session.send_world(m, epoch).await;
        }
        ClientMsg::NpcStateBatchDatagram { raw_datagram } => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            if is_auth {
                let _ = session.send_datagram_raw(raw_datagram);
            }
        }
        ClientMsg::HitRequest {
            target_net_id,
            weapon_fid,
            weapon_plugin_index,
            damage,
            flags,
            tick,
        } => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            if !is_auth && target_net_id != 0 {
                let m: Msg = pb::HitRequest {
                    attacker: st.local_player_id,
                    target: target_net_id,
                    weapon_or_spell: if weapon_fid == 0 {
                        None
                    } else {
                        Some(pb::FormRef { form_id: weapon_fid, plugin_index: weapon_plugin_index })
                    },
                    damage_local_estimate: damage,
                    flags,
                    tick,
                }
                .into();
                let _ = session.send_world(m, 0).await;
            }
        }
        ClientMsg::HealthUpdate {
            target_net_id,
            health,
            health_max,
            tick,
        } => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            if target_net_id != 0 && (is_auth || target_net_id == st.local_player_id) {
                let epoch = if is_auth { st.lease_epoch } else { 0 };
                let m: Msg = pb::HealthUpdate {
                    target: target_net_id,
                    health,
                    health_max,
                    tick,
                }
                .into();
                let _ = session.send_world(m, epoch).await;
            }
        }
        ClientMsg::Death {
            target_net_id,
            killer_id,
            tick,
        } => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            if target_net_id != 0 && (is_auth || target_net_id == st.local_player_id) {
                let epoch = if is_auth { st.lease_epoch } else { 0 };
                let m: Msg = pb::Death {
                    target: target_net_id,
                    killer: killer_id,
                    tick,
                }
                .into();
                let _ = session.send_world(m, epoch).await;
            }
        }
        ClientMsg::WorldTime {
            game_hour,
            days_passed,
            timescale,
            weather_form_id,
        } => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            if is_auth {
                let m: Msg = pb::WorldTime {
                    game_hour,
                    days_passed,
                    timescale,
                    weather: if weather_form_id == 0 {
                        None
                    } else {
                        Some(pb::FormRef { form_id: weather_form_id, plugin_index: 0 })
                    },
                    weather_override: None,
                }
                .into();
                let _ = session.send_world(m, st.lease_epoch).await;
            }
        }
        ClientMsg::QuestStage {
            quest_form_id,
            quest_plugin_index,
            stage,
        } => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            if is_auth && quest_form_id != 0 {
                let m: Msg = pb::QuestStage {
                    quest: Some(pb::FormRef { form_id: quest_form_id, plugin_index: quest_plugin_index }),
                    stage: stage as u32,
                    delta_seq: 0,
                }
                .into();
                let _ = session.send_world(m, st.lease_epoch).await;
            }
        }
        ClientMsg::RefState {
            ref_form_id,
            ref_plugin_index,
            enabled,
            deleted,
            lock_level,
            open_state,
            pos,
        } => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            if is_auth && ref_form_id != 0 {
                let m: Msg = pb::RefState {
                    r#ref: Some(pb::FormRef { form_id: ref_form_id, plugin_index: ref_plugin_index }),
                    enabled,
                    deleted,
                    lock_level: lock_level as u32,
                    open_state: open_state as u32,
                    pos: Some(pb::Vec3 { x: pos[0], y: pos[1], z: pos[2] }),
                }
                .into();
                let _ = session.send_world(m, st.lease_epoch).await;
            }
        }
        ClientMsg::ActivateRequest {
            ref_form_id,
            ref_plugin_index,
            kind,
        } => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            if !is_auth && ref_form_id != 0 {
                let m: Msg = pb::ActivateRequest {
                    r#ref: Some(pb::FormRef { form_id: ref_form_id, plugin_index: ref_plugin_index }),
                    kind,
                    requester: st.local_player_id,
                }
                .into();
                let _ = session.send_world(m, 0).await;
            }
        }
        ClientMsg::PickupRequest {
            ref_form_id,
            ref_plugin_index,
        } => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            if !is_auth && ref_form_id != 0 {
                let m: Msg = pb::PickupRequest {
                    world_ref: Some(pb::FormRef { form_id: ref_form_id, plugin_index: ref_plugin_index }),
                    requester: st.local_player_id,
                }
                .into();
                let _ = session.send_world(m, 0).await;
            }
        }
        ClientMsg::ContainerOpen {
            container_form_id,
            container_plugin_index,
        } => {
            if container_form_id != 0 {
                let m: Msg = pb::ContainerOpenRequest {
                    container: Some(pb::FormRef {
                        form_id: container_form_id,
                        plugin_index: container_plugin_index,
                    }),
                    requester: st.local_player_id,
                }
                .into();
                let _ = session.send_world(m, 0).await;
            }
        }
        ClientMsg::ContainerDelta {
            container_form_id,
            container_plugin_index,
            by_player,
            items,
        } => {
            if container_form_id != 0 && !items.is_empty() {
                let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
                let epoch = if is_auth { st.lease_epoch } else { 0 };
                let actor_pid = if is_auth && by_player != 0 { by_player } else { st.local_player_id };
                let pb_items = items
                    .into_iter()
                    .map(|it| pb::ItemDelta {
                        item: Some(pb::FormRef {
                            form_id: it.item_form_id,
                            plugin_index: it.item_plugin_index,
                        }),
                        delta: it.delta,
                        extra: Vec::new(),
                    })
                    .collect();
                let m: Msg = pb::ContainerDelta {
                    container: Some(pb::FormRef {
                        form_id: container_form_id,
                        plugin_index: container_plugin_index,
                    }),
                    items: pb_items,
                    by_player: actor_pid,
                    revision: 0,
                }
                .into();
                let _ = session.send_world(m, epoch).await;
            }
        }
        ClientMsg::ContainerClose {
            container_form_id,
            container_plugin_index,
        } => {
            if container_form_id != 0 {
                let m: Msg = pb::ContainerClose {
                    container: Some(pb::FormRef {
                        form_id: container_form_id,
                        plugin_index: container_plugin_index,
                    }),
                    revision: 0,
                    by_player: st.local_player_id,
                }
                .into();
                let _ = session.send_world(m, 0).await;
            }
        }
        ClientMsg::SnapshotUpload {
            game_hour,
            days_passed,
            path,
        } => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            if !is_auth {
                tracing::warn!("SnapshotUpload ignored: local player is not authority");
            } else {
                let pb_path = PathBuf::from(&path);
                match tokio::fs::read(&pb_path).await {
                    Ok(bytes) if !bytes.is_empty() => {
                        let size = bytes.len() as u64;
                        let sha256: [u8; 32] = Sha256::digest(&bytes).into();
                        st.pending_upload = Some(PendingSnapshotUpload {
                            path: pb_path,
                            size,
                            sha256,
                        });
                        let begin: Msg = pb::SnapshotUploadBegin {
                            base_rev: st.latest_snapshot_rev,
                            lease_epoch: st.lease_epoch,
                            covers_delta_seq: st.latest_delta_seq,
                            size,
                            sha: sha256.to_vec(),
                            game_time: Some(pb::GameTime { game_hour, days_passed }),
                            net_ids: Vec::new(),
                        }
                        .into();
                        if let Err(e) = session.send_control(begin).await {
                            tracing::warn!(error = %e, "send SnapshotUploadBegin failed");
                            st.pending_upload = None;
                        }
                    }
                    Ok(_) => {
                        tracing::warn!(path = %path, "SnapshotUpload ignored: empty file");
                    }
                    Err(e) => {
                        tracing::warn!(path = %path, error = %e, "SnapshotUpload read failed");
                    }
                }
            }
        }
    }
    ClientAction::Continue
}

async fn handle_server_msg(
    session: &QuicSession,
    client_tx: &Option<mpsc::UnboundedSender<OutboundFrame>>,
    st: &mut SessionState,
    total_stats: &mut SessionStats,
    env: pb::Envelope,
    msg: Msg,
) {
    if env.delta_seq > st.latest_delta_seq {
        st.latest_delta_seq = env.delta_seq;
    }
    match msg {
        Msg::WorldInfo(info) => {
            st.world_name = info.name.clone();
            st.authority_id = info.authority_player_id;
            st.lease_epoch = info.lease_epoch;
            st.latest_snapshot_rev = st.latest_snapshot_rev.max(info.snapshot_rev);
            st.latest_delta_seq = st.latest_delta_seq.max(info.delta_seq);
            st.slot_to_pid.clear();
            let mut next_members = HashMap::new();
            for m in &info.online {
                let mi = member_from_pb(m);
                st.slot_to_pid.insert(mi.slot, mi.player_id);
                let ev_kind = if st.members.contains_key(&mi.player_id) {
                    MemberEventKind::Update
                } else {
                    MemberEventKind::Join
                };
                send_ipc(client_tx, member_update_msg(ev_kind, &mi));
                next_members.insert(mi.player_id, mi);
            }
            for (old_pid, old_m) in &st.members {
                if !next_members.contains_key(old_pid) {
                    send_ipc(client_tx, member_update_msg(MemberEventKind::Leave, old_m));
                }
            }
            st.members = next_members;
        }
        Msg::PlayerJoined(j) => {
            if let Some(m) = j.m {
                let mi = member_from_pb(&m);
                st.slot_to_pid.insert(mi.slot, mi.player_id);
                st.members.insert(mi.player_id, mi.clone());
                send_ipc(client_tx, member_update_msg(MemberEventKind::Join, &mi));
            }
        }
        Msg::PlayerLeft(l) => {
            st.slot_to_pid.retain(|_, pid| *pid != l.player_id);
            st.remote_appearances.remove(&l.player_id);
            st.remote_equipment.remove(&l.player_id);
            let mi = st.members.remove(&l.player_id).unwrap_or(MemberInfo {
                player_id: l.player_id,
                slot: 0,
                role: MemberRole::Guest,
                downed: false,
                rtt_ms: 0,
                name: String::new(),
                platform: String::new(),
            });
            send_ipc(client_tx, member_update_msg(MemberEventKind::Leave, &mi));
        }
        Msg::AuthorityGrant(g) => {
            st.authority_id = st.local_player_id;
            st.lease_epoch = g.lease_epoch;
            st.latest_delta_seq = st.latest_delta_seq.max(g.last_delta_seq);
            tracing::info!(
                epoch = g.lease_epoch,
                last_delta_seq = g.last_delta_seq,
                load_snapshot_first = g.load_snapshot_first,
                "AuthorityGrant received"
            );
            if let Some(m) = st.members.get_mut(&st.local_player_id) {
                if m.role != MemberRole::Authority {
                    m.role = MemberRole::Authority;
                    let mc = m.clone();
                    send_ipc(client_tx, member_update_msg(MemberEventKind::Update, &mc));
                }
            } else if st.local_player_id != 0 {
                let mi = MemberInfo {
                    player_id: st.local_player_id,
                    slot: st.local_slot,
                    role: MemberRole::Authority,
                    downed: false,
                    rtt_ms: 0,
                    name: String::new(),
                    platform: String::new(),
                };
                st.members.insert(st.local_player_id, mi.clone());
                send_ipc(client_tx, member_update_msg(MemberEventKind::Update, &mi));
            }
            if g.load_snapshot_first {
                st.pending_load_snapshot = true;
                let req: Msg = pb::SnapshotRequest {
                    have_rev: 0,
                    have_sha: Vec::new(),
                    offset: 0,
                }
                .into();
                let _ = session.send_control(req).await;
            }
        }
        Msg::AuthorityChanged(c) => {
            st.authority_id = c.new_authority;
            st.lease_epoch = c.lease_epoch;
            let mut updates = Vec::new();
            for m in st.members.values_mut() {
                let new_role = if m.player_id == c.new_authority {
                    MemberRole::Authority
                } else if m.role == MemberRole::Authority {
                    MemberRole::Guest
                } else {
                    m.role
                };
                if new_role != m.role {
                    m.role = new_role;
                    updates.push(m.clone());
                }
            }
            for u in updates {
                send_ipc(client_tx, member_update_msg(MemberEventKind::Update, &u));
            }
        }
        Msg::PlayerDowned(d) => {
            if let Some(m) = st.members.get_mut(&d.player_id) {
                m.downed = true;
                let mc = m.clone();
                send_ipc(client_tx, member_update_msg(MemberEventKind::Update, &mc));
            }
        }
        Msg::ReviveDone(r) => {
            if let Some(m) = st.members.get_mut(&r.target) {
                m.downed = false;
                let mc = m.clone();
                send_ipc(client_tx, member_update_msg(MemberEventKind::Update, &mc));
            }
        }
        Msg::PlayerOut(o) => {
            if let Some(m) = st.members.get_mut(&o.player_id) {
                m.downed = true;
                let mc = m.clone();
                send_ipc(client_tx, member_update_msg(MemberEventKind::Update, &mc));
            }
        }
        Msg::DeltaTail(tail) => {
            for d_env in tail.deltas {
                if d_env.delta_seq > st.latest_delta_seq {
                    st.latest_delta_seq = d_env.delta_seq;
                }
                if let Ok(inner) = Msg::from_envelope(&d_env) {
                    if forward_world_delta(client_tx, d_env.delta_seq, inner) {
                        st.stats.world_deltas_rx += 1;
                        total_stats.world_deltas_rx += 1;
                    }
                }
            }
        }
        m @ (Msg::QuestStage(_) | Msg::WorldTime(_) | Msg::RefState(_)) => {
            if forward_world_delta(client_tx, env.delta_seq, m) {
                st.stats.world_deltas_rx += 1;
                total_stats.world_deltas_rx += 1;
            }
        }
        Msg::Chat(c) => {
            let sender_pid = if c.player_id != 0 { c.player_id } else { env.sender_player_id };
            let sender_name = if sender_pid == 0 {
                "System".to_string()
            } else {
                st.members
                    .get(&sender_pid)
                    .map(|m| m.name.clone())
                    .filter(|n| !n.is_empty())
                    .unwrap_or_else(|| format!("Player{sender_pid}"))
            };
            st.stats.chat_rx += 1;
            total_stats.chat_rx += 1;
            send_ipc(
                client_tx,
                SidecarMsg::ChatRecv {
                    sender_player_id: sender_pid,
                    server_time_us: env.server_time_us,
                    sender_name,
                    text: c.text,
                },
            );
        }
        Msg::ItemGrant(g) => {
            let item = g.item.unwrap_or_default();
            let quest_fid = g.quest.map(|q| q.form_id).unwrap_or(0);
            let source = (g.source as u8).min(5);
            let delivered = send_ipc_and_confirm(
                client_tx,
                SidecarMsg::ItemGrantRecv {
                    grant_id: g.grant_id,
                    form_id: item.form_id,
                    plugin_index: item.plugin_index,
                    count: g.count,
                    source,
                    quest_form_id: quest_fid,
                },
            )
            .await;
            if delivered {
                st.stats.grants_acked += 1;
                total_stats.grants_acked += 1;
                tracing::info!(
                    grant_id = g.grant_id,
                    form_id = format!("0x{:x}", item.form_id),
                    count = g.count,
                    "ItemGrant delivered to C client IPC; sending ItemGrantAck"
                );
                let _ = session
                    .send_world(pb::ItemGrantAck { grant_id: g.grant_id }.into(), 0)
                    .await;
            } else {
                tracing::warn!(
                    grant_id = g.grant_id,
                    "ItemGrant NOT delivered (no C client IPC attached); deferring ACK"
                );
            }
        }
        Msg::LeashWarning(w) => {
            let pos = w.group_pos.unwrap_or_default();
            let cell = w.group_cell.map(|c| c.form_id).unwrap_or(0);
            st.stats.leash_updates_rx += 1;
            total_stats.leash_updates_rx += 1;
            send_ipc(
                client_tx,
                SidecarMsg::LeashStatus {
                    active: true,
                    frozen_view: w.frozen_view,
                    warning_seconds: w.seconds_left,
                    group_cell_form_id: cell,
                    group_pos: [pos.x, pos.y, pos.z],
                },
            );
        }
        Msg::LeashCleared(_) => {
            st.stats.leash_updates_rx += 1;
            total_stats.leash_updates_rx += 1;
            send_ipc(
                client_tx,
                SidecarMsg::LeashStatus {
                    active: false,
                    frozen_view: false,
                    warning_seconds: 0,
                    group_cell_form_id: 0,
                    group_pos: [0.0; 3],
                },
            );
        }
        Msg::PartyWipe(w) => {
            let action = match pb::WipeAction::try_from(w.action) {
                Ok(pb::WipeAction::RollbackSolo) => PartyWipeAction::RollbackSolo,
                _ => PartyWipeAction::RespawnAll,
            };
            send_ipc(
                client_tx,
                SidecarMsg::PartyWipeNotice { checkpoint_rev: w.checkpoint_rev, action },
            );
        }
        Msg::DialogueSessionStart(d) => {
            let npc = d.npc_ref.unwrap_or_default();
            send_ipc(
                client_tx,
                SidecarMsg::Bg3DialogueSessionStart {
                    session_id: d.session_id,
                    npc_form_id: npc.form_id,
                    npc_plugin_index: npc.plugin_index,
                    speaker_player_id: d.speaker_player_id,
                    auto_listen_nearby: d.auto_listen_nearby,
                    listener_player_ids: d.listener_player_ids,
                    npc_name: d.npc_name,
                },
            );
        }
        Msg::DialogueLine(d) => {
            let npc = d.npc_ref.unwrap_or_default();
            let tf = d.topic_form.unwrap_or_default();
            let tif = d.topic_info_form.unwrap_or_default();
            send_ipc(
                client_tx,
                SidecarMsg::Bg3DialogueLine {
                    session_id: d.session_id,
                    npc_form_id: npc.form_id,
                    npc_plugin_index: npc.plugin_index,
                    speaker_player_id: d.speaker_player_id,
                    topic_form_id: tf.form_id,
                    topic_plugin_index: tf.plugin_index,
                    topic_info_form_id: tif.form_id,
                    topic_info_plugin_index: tif.plugin_index,
                    response_index: d.response_index,
                    duration_ms: d.duration_ms,
                    emotion_type: d.emotion_type,
                    subtitle_text: d.subtitle_text,
                },
            );
        }
        Msg::DialogueChoices(d) => {
            let npc = d.npc_ref.unwrap_or_default();
            let choices = d
                .choices
                .into_iter()
                .map(|c| {
                    let tf = c.topic_form.unwrap_or_default();
                    let tif = c.topic_info_form.unwrap_or_default();
                    Bg3DialogueChoice {
                        topic_form_id: tf.form_id,
                        topic_plugin_index: tf.plugin_index,
                        topic_info_form_id: tif.form_id,
                        topic_info_plugin_index: tif.plugin_index,
                        said_before: c.said_before,
                        prompt_text: c.prompt_text,
                    }
                })
                .collect();
            send_ipc(
                client_tx,
                SidecarMsg::Bg3DialogueChoices {
                    session_id: d.session_id,
                    npc_form_id: npc.form_id,
                    npc_plugin_index: npc.plugin_index,
                    choices,
                },
            );
        }
        Msg::DialogueVote(d) => {
            let tf = d.topic_form.unwrap_or_default();
            let tif = d.topic_info_form.unwrap_or_default();
            send_ipc(
                client_tx,
                SidecarMsg::Bg3DialogueVote {
                    session_id: d.session_id,
                    voter_player_id: d.voter_player_id,
                    topic_form_id: tf.form_id,
                    topic_plugin_index: tf.plugin_index,
                    topic_info_form_id: tif.form_id,
                    topic_info_plugin_index: tif.plugin_index,
                },
            );
        }
        Msg::DialogueChoicePicked(d) => {
            let tf = d.topic_form.unwrap_or_default();
            let tif = d.topic_info_form.unwrap_or_default();
            send_ipc(
                client_tx,
                SidecarMsg::Bg3DialogueChoicePicked {
                    session_id: d.session_id,
                    speaker_player_id: d.speaker_player_id,
                    topic_form_id: tf.form_id,
                    topic_plugin_index: tf.plugin_index,
                    topic_info_form_id: tif.form_id,
                    topic_info_plugin_index: tif.plugin_index,
                    prompt_text: d.prompt_text,
                },
            );
        }
        Msg::DialogueSessionEnd(d) => {
            let npc = d.npc_ref.unwrap_or_default();
            send_ipc(
                client_tx,
                SidecarMsg::Bg3DialogueSessionEnd {
                    session_id: d.session_id,
                    npc_form_id: npc.form_id,
                    npc_plugin_index: npc.plugin_index,
                    speaker_player_id: d.speaker_player_id,
                },
            );
        }
        Msg::DialogueListenToggle(d) => {
            let npc = d.npc_ref.unwrap_or_default();
            send_ipc(
                client_tx,
                SidecarMsg::Bg3DialogueListenToggle {
                    session_id: d.session_id,
                    npc_form_id: npc.form_id,
                    npc_plugin_index: npc.plugin_index,
                    player_id: d.player_id,
                    listening: d.listening,
                },
            );
        }
        Msg::Equipment(e) => {
            let pid = if e.player_id != 0 { e.player_id } else { env.sender_player_id };
            let out = SidecarMsg::Equipment {
                player_id: pid,
                right_fid: e.right.map(|f| f.form_id).unwrap_or(0),
                left_fid: e.left.map(|f| f.form_id).unwrap_or(0),
                ammo_fid: e.ammo.map(|f| f.form_id).unwrap_or(0),
                shout_fid: e.shout.map(|f| f.form_id).unwrap_or(0),
                revision: e.revision,
                armor_fids: e.armor.into_iter().map(|f| f.form_id).collect(),
            };
            if pid != 0 && pid != st.local_player_id {
                st.remote_equipment.insert(pid, out.clone());
            }
            send_ipc(client_tx, out);
        }
        Msg::CharacterAppearance(a) => {
            let pid = if a.player_id != 0 { a.player_id } else { env.sender_player_id };
            let out = SidecarMsg::CharacterAppearance {
                player_id: pid,
                race_fid: a.race.map(|f| f.form_id).unwrap_or(0),
                female: a.female,
                weight: a.weight,
                height: a.height,
                hair_fid: a.hair.map(|f| f.form_id).unwrap_or(0),
                eyes_fid: a.eyes.map(|f| f.form_id).unwrap_or(0),
                hair_color: a.hair_color,
                skin_color: a.skin_color,
                blob_version: a.blob_version,
                name: a.name,
                head_part_fids: a.head_parts.into_iter().map(|f| f.form_id).collect(),
                tint_colors: a.tint_colors,
                facegen_morphs: a.facegen_morphs,
            };
            if pid != 0 && pid != st.local_player_id {
                st.remote_appearances.insert(pid, out.clone());
            }
            send_ipc(client_tx, out);
        }
        Msg::AnimEvent(a) => {
            let pid = if a.player_id != 0 { a.player_id } else { env.sender_player_id };
            send_ipc(
                client_tx,
                SidecarMsg::AnimEvent {
                    player_id: pid,
                    event_id: a.event_id,
                    flags: a.flags,
                    form_id: a.form_id,
                    tick: a.tick,
                },
            );
        }
        Msg::SpellCast(s) => {
            let caster_id = if s.caster != 0 { s.caster } else { env.sender_player_id };
            let pos = s.target_pos.unwrap_or_default();
            send_ipc(
                client_tx,
                SidecarMsg::SpellCast {
                    caster_id,
                    spell_fid: s.spell.map(|f| f.form_id).unwrap_or(0),
                    hand: s.hand,
                    phase: s.phase,
                    target_pos: [pos.x, pos.y, pos.z],
                    target_id: s.target,
                    tick: s.tick,
                },
            );
        }
        Msg::HitRequest(h) => {
            let attacker_player_id = if h.attacker != 0 { h.attacker } else { env.sender_player_id };
            let wf = h.weapon_or_spell.unwrap_or_default();
            send_ipc(
                client_tx,
                SidecarMsg::HitRequest {
                    attacker_player_id,
                    target_net_id: h.target,
                    weapon_fid: wf.form_id,
                    weapon_plugin_index: wf.plugin_index,
                    damage: h.damage_local_estimate,
                    flags: h.flags,
                    tick: h.tick,
                },
            );
        }
        Msg::HealthUpdate(h) => {
            send_ipc(
                client_tx,
                SidecarMsg::HealthUpdate {
                    target_net_id: h.target,
                    health: h.health,
                    health_max: h.health_max,
                    tick: h.tick,
                },
            );
        }
        Msg::Death(d) => {
            send_ipc(
                client_tx,
                SidecarMsg::Death {
                    target_net_id: d.target,
                    killer_id: d.killer,
                    tick: d.tick,
                },
            );
        }
        Msg::ActivateRequest(a) => {
            let rf = a.r#ref.unwrap_or_default();
            let req_pid = if a.requester != 0 { a.requester } else { env.sender_player_id };
            send_ipc(
                client_tx,
                SidecarMsg::ActivateRequest {
                    requester_player_id: req_pid,
                    ref_form_id: rf.form_id,
                    ref_plugin_index: rf.plugin_index,
                    kind: a.kind,
                },
            );
        }
        Msg::PickupRequest(p) => {
            let rf = p.world_ref.unwrap_or_default();
            let req_pid = if p.requester != 0 { p.requester } else { env.sender_player_id };
            send_ipc(
                client_tx,
                SidecarMsg::PickupRequest {
                    requester_player_id: req_pid,
                    ref_form_id: rf.form_id,
                    ref_plugin_index: rf.plugin_index,
                },
            );
        }
        Msg::ContainerOpenRequest(req) => {
            let is_auth = st.authority_id == st.local_player_id && st.local_player_id != 0;
            if is_auth {
                let req_pid = if req.requester != 0 { req.requester } else { env.sender_player_id };
                let lease: Msg = pb::ContainerLease {
                    container: req.container,
                    holder: req_pid,
                    granted: true,
                    revision: 0,
                    contents: Vec::new(),
                    requester: req_pid,
                }
                .into();
                let _ = session.send_world(lease, st.lease_epoch).await;
            }
        }
        Msg::ContainerLease(l) => {
            let cf = l.container.unwrap_or_default();
            if cf.form_id != 0 {
                send_ipc(
                    client_tx,
                    SidecarMsg::ContainerLease {
                        container_form_id: cf.form_id,
                        container_plugin_index: cf.plugin_index,
                        holder_player_id: l.holder,
                        granted: l.granted,
                    },
                );
            }
        }
        Msg::ContainerDelta(cd) => {
            if env.sender_player_id != st.local_player_id {
                let cf = cd.container.unwrap_or_default();
                let by_pid = if cd.by_player != 0 { cd.by_player } else { env.sender_player_id };
                let items: Vec<crate::ipc::ContainerItemDelta> = cd
                    .items
                    .into_iter()
                    .filter_map(|it| {
                        let f = it.item?;
                        if f.form_id == 0 || it.delta == 0 {
                            None
                        } else {
                            Some(crate::ipc::ContainerItemDelta {
                                item_form_id: f.form_id,
                                item_plugin_index: f.plugin_index,
                                delta: it.delta,
                            })
                        }
                    })
                    .take(32)
                    .collect();
                if cf.form_id != 0 && !items.is_empty() {
                    send_ipc(
                        client_tx,
                        SidecarMsg::ContainerDelta {
                            container_form_id: cf.form_id,
                            container_plugin_index: cf.plugin_index,
                            by_player: by_pid,
                            items,
                        },
                    );
                }
            }
        }
        Msg::JoinGroupOffer(o) => {
            let tc = o.target_cell.unwrap_or_default();
            let pos = o.target_pos.unwrap_or_default();
            let dr = o.door_ref.unwrap_or_default();
            if tc.form_id != 0 {
                send_ipc(
                    client_tx,
                    SidecarMsg::JoinGroupOffer {
                        lead_player_id: o.lead_player_id,
                        target_cell_form_id: tc.form_id,
                        target_cell_plugin_index: tc.plugin_index,
                        target_pos: [pos.x, pos.y, pos.z],
                        door_ref_form_id: dr.form_id,
                        door_ref_plugin_index: dr.plugin_index,
                    },
                );
            }
        }
        Msg::SnapshotOffer(o) => {
            st.latest_snapshot_rev = st.latest_snapshot_rev.max(o.rev);
            st.latest_delta_seq = st.latest_delta_seq.max(o.covers_delta_seq);
            if o.up_to_date && !st.snapshot_path.is_empty() && st.pending_load_snapshot {
                st.pending_load_snapshot = false;
                send_ipc(
                    client_tx,
                    SidecarMsg::SnapshotStatus {
                        rev: o.rev,
                        covers_delta_seq: o.covers_delta_seq,
                        flags: 2,
                        path: st.snapshot_path.clone(),
                    },
                );
            }
        }
        Msg::SnapshotUploadAck(ack) => {
            if let Some(up) = st.pending_upload.clone() {
                tracing::info!(
                    upload_id = ack.upload_id,
                    next_offset = ack.next_offset,
                    size = up.size,
                    "SnapshotUploadAck received; streaming snapshot bulk"
                );
                if let Err(e) = session
                    .upload_snapshot_bulk(ack.upload_id, ack.next_offset, up.size, up.sha256, &up.path)
                    .await
                {
                    tracing::warn!(upload_id = ack.upload_id, error = %e, "snapshot bulk upload failed");
                    st.pending_upload = None;
                }
            }
        }
        Msg::SnapshotCommitted(c) => {
            st.latest_snapshot_rev = st.latest_snapshot_rev.max(c.rev);
            st.latest_delta_seq = st.latest_delta_seq.max(c.covers_delta_seq);
            st.pending_upload = None;
            tracing::info!(rev = c.rev, size = c.size, covers_delta_seq = c.covers_delta_seq, "SnapshotCommitted");
            send_ipc(
                client_tx,
                SidecarMsg::SnapshotStatus {
                    rev: c.rev,
                    covers_delta_seq: c.covers_delta_seq,
                    flags: 1,
                    path: String::new(),
                },
            );
        }
        Msg::SnapshotBad(b) => {
            tracing::warn!(rev = b.rev, detail = %b.detail, "SnapshotBad from server");
            st.pending_upload = None;
        }
        Msg::Notice(n) => {
            tracing::warn!(code = n.code, detail = %n.detail, ref_type = n.ref_type, "server notice");
        }
        _ => {}
    }
}

fn forward_world_delta(client_tx: &Option<mpsc::UnboundedSender<OutboundFrame>>, delta_seq: u64, msg: Msg) -> bool {
    match msg {
        Msg::QuestStage(q) => {
            let f = q.quest.unwrap_or_default();
            let seq = if delta_seq != 0 { delta_seq } else { q.delta_seq };
            send_ipc(
                client_tx,
                SidecarMsg::WorldDelta {
                    delta_seq: seq,
                    payload: WorldDeltaPayload::QuestStage {
                        quest_form_id: f.form_id,
                        quest_plugin_index: f.plugin_index,
                        quest_stage: q.stage.min(u16::MAX as u32) as u16,
                    },
                },
            );
            true
        }
        Msg::WorldTime(wt) => {
            send_ipc(
                client_tx,
                SidecarMsg::WorldDelta {
                    delta_seq,
                    payload: WorldDeltaPayload::WorldTime {
                        game_hour: wt.game_hour,
                        days_passed: wt.days_passed,
                        timescale: wt.timescale,
                        weather_form_id: wt.weather.map(|w| w.form_id).unwrap_or(0),
                    },
                },
            );
            true
        }
        Msg::RefState(rs) => {
            let rf = rs.r#ref.unwrap_or_default();
            let pos = rs.pos.unwrap_or_default();
            if rf.form_id != 0 {
                send_ipc(
                    client_tx,
                    SidecarMsg::RefState {
                        ref_form_id: rf.form_id,
                        ref_plugin_index: rf.plugin_index,
                        enabled: rs.enabled,
                        deleted: rs.deleted,
                        lock_level: rs.lock_level.min(255) as u8,
                        open_state: rs.open_state.min(u16::MAX as u32) as u16,
                        pos: [pos.x, pos.y, pos.z],
                    },
                );
                true
            } else {
                false
            }
        }
        Msg::ContainerDelta(cd) => {
            let cf = cd.container.unwrap_or_default();
            let items: Vec<crate::ipc::ContainerItemDelta> = cd
                .items
                .into_iter()
                .filter_map(|it| {
                    let f = it.item?;
                    if f.form_id == 0 || it.delta == 0 {
                        None
                    } else {
                        Some(crate::ipc::ContainerItemDelta {
                            item_form_id: f.form_id,
                            item_plugin_index: f.plugin_index,
                            delta: it.delta,
                        })
                    }
                })
                .take(32)
                .collect();
            if cf.form_id != 0 && !items.is_empty() {
                send_ipc(
                    client_tx,
                    SidecarMsg::ContainerDelta {
                        container_form_id: cf.form_id,
                        container_plugin_index: cf.plugin_index,
                        by_player: cd.by_player,
                        items,
                    },
                );
                true
            } else {
                false
            }
        }
        _ => false,
    }
}

fn touch_health(path: &Option<PathBuf>) {
    if let Some(p) = path {
        let _ = std::fs::write(p, b"ok\n");
    }
}

fn remove_health(path: &Option<PathBuf>) {
    if let Some(p) = path {
        let _ = std::fs::remove_file(p);
    }
}
