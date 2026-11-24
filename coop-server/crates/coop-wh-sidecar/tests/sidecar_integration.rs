//! End-to-end integration tests for `coop-wh-sidecar` against a real `coop-server`,
//! real `coop-bot` clients, and a mock Unix domain socket IPC driver.

use coop_bot::client::{parse_invite, player_state, Client, ClientOpts, Cred, Ev};
use coop_bot::impair::ImpairCfg;
use coop_proto::pb;
use coop_server::config::Config;
use coop_server::server::{start, ServerHandle};
use coop_wh_sidecar::ipc::{
    read_sidecar_msg, write_driver_msg, ContainerItem, DriverMsg, IntentPayload, ReviveSubkind, RevokeReason, SidecarMsg,
};
use coop_wh_sidecar::sidecar::{run_sidecar, SidecarConfig};
use prost::Message;
use std::path::PathBuf;
use std::time::Duration;
use tokio::net::UnixStream;
use tokio::sync::watch;

const HOST_TOKEN: &str = "world-host-sidecar-test-token-0123456789abcdef";

fn tmpdir(tag: &str) -> PathBuf {
    let d = std::env::temp_dir().join(format!("coop-wh-it-{tag}-{}", rand::random::<u64>()));
    std::fs::create_dir_all(&d).unwrap();
    d
}

fn srv_cfg(dir: &PathBuf, listen: &str) -> Config {
    std::fs::write(dir.join("host_token"), HOST_TOKEN).unwrap();
    let mut c = Config::default();
    c.listen = listen.into();
    c.admin_listen = "127.0.0.1:0".into();
    c.data_dir = dir.clone();
    c.conn_per_ip_per_min = 1000;
    c.log_format = "text".into();
    c.world_host_token_file = Some(dir.join("host_token"));
    c
}

fn client_opts(h: &ServerHandle, name: &str, cred: Cred) -> ClientOpts {
    ClientOpts {
        server: h.addr,
        fingerprint: h.fingerprint.clone(),
        name: name.into(),
        platform: "bot".into(),
        device_score: 200,
        can_be_authority: true,
        world: "default".into(),
        compat: coop_bot::bot_compat_hash(),
        cred,
        impair: ImpairCfg::default(),
    }
}

fn invite(h: &ServerHandle, uses: u32) -> String {
    parse_invite(&h.invite_uri("default", uses, 3600)).unwrap().token
}

async fn connect_driver(sock: &PathBuf) -> UnixStream {
    for _ in 0..80 {
        if let Ok(s) = UnixStream::connect(sock).await {
            return s;
        }
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
    panic!("timed out connecting to IPC socket {}", sock.display());
}

async fn wait_ipc(
    rd: &mut tokio::net::unix::OwnedReadHalf,
    pred: impl Fn(&SidecarMsg) -> bool,
    secs: u64,
) -> SidecarMsg {
    let dl = tokio::time::Instant::now() + Duration::from_secs(secs);
    loop {
        match tokio::time::timeout_at(dl, read_sidecar_msg(rd)).await {
            Ok(Ok(Some((_, m)))) if pred(&m) => return m,
            Ok(Ok(Some(_))) => continue,
            other => panic!("wait_ipc failed: {other:?}"),
        }
    }
}

async fn wait_ev(rx: &mut tokio::sync::mpsc::UnboundedReceiver<Ev>, pred: impl Fn(&Ev) -> bool, secs: u64) -> Ev {
    let dl = tokio::time::Instant::now() + Duration::from_secs(secs);
    loop {
        match tokio::time::timeout_at(dl, rx.recv()).await {
            Ok(Some(e)) if pred(&e) => return e,
            Ok(Some(_)) => continue,
            other => panic!("wait_ev failed: {other:?}"),
        }
    }
}

/// Full S2 sidecar flow:
/// - Connects with cert pinning + host_token and preempts existing client authority
/// - Receives PlayerStateBatch + ClientIntents (container open, quest trigger, revive, chat)
/// - Sends ContainerGrant, WorldStateDelta, PlayerGrantItem, and CheckpointReady -> SnapshotCommitted
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn sidecar_preempts_authority_intents_checkpoint_and_grants() {
    let dir = tmpdir("full");
    let h = start(srv_cfg(&dir, "127.0.0.1:0")).await.unwrap();
    let tok = invite(&h, 8);

    // Client A becomes initial client authority.
    let (a, mut aev) = Client::connect(client_opts(&h, "alice", Cred::Invite(tok.clone()))).await.unwrap();
    let _ = wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_)), 5).await;
    assert_eq!(a.epoch(), 1);

    // Guest B joins.
    let (b, mut bev) = Client::connect(client_opts(&h, "bob", Cred::Invite(tok.clone()))).await.unwrap();
    let bob_pid = b.pid();

    // Launch sidecar.
    let sock = dir.join("wh.sock");
    let health = dir.join("wh-healthy");
    let (sh_tx, sh_rx) = watch::channel(false);
    let scfg = SidecarConfig {
        server: h.addr.to_string(),
        fingerprint: h.fingerprint.clone(),
        host_token: HOST_TOKEN.into(),
        world: "default".into(),
        compat_hash: coop_bot::bot_compat_hash(),
        name: "wh-1".into(),
        build_id: "test-wh".into(),
        ipc_socket: sock.clone(),
        save_dir: dir.join("saves"),
        health_file: Some(health.clone()),
        handover_timeout: Duration::from_secs(5),
    };
    let sc_task = tokio::spawn(run_sidecar(scfg, sh_rx));

    // Attach mock Unix IPC driver.
    let stream = connect_driver(&sock).await;
    let (mut ipc_rd, mut ipc_wr) = stream.into_split();
    write_driver_msg(
        &mut ipc_wr,
        1,
        &DriverMsg::Ready { world_name: "default".into(), build_id: "mock-driver".into() },
    )
    .await
    .unwrap();

    // Client A must be preempted with WORLD_HOST_ONLINE; A releases its lease.
    let Ev::HandoverBegin(hb) = wait_ev(&mut aev, |e| matches!(e, Ev::HandoverBegin(_)), 5).await else {
        unreachable!()
    };
    assert_eq!(hb.reason, pb::HandoverReason::WorldHostOnline as i32);
    a.send_control(
        pb::AuthorityReleased { lease_epoch: hb.lease_epoch, final_delta_seq: 0, checkpoint_rev: 0 }.into(),
    )
    .await
    .unwrap();

    // Mock driver receives LeaseGranted(epoch=2).
    let granted = wait_ipc(&mut ipc_rd, |m| matches!(m, SidecarMsg::LeaseGranted { .. }), 5).await;
    assert!(matches!(granted, SidecarMsg::LeaseGranted { epoch: 2, .. }), "{granted:?}");
    assert!(health.exists(), "health file must be touched");

    // Driver sends TickAck.
    write_driver_msg(&mut ipc_wr, 2, &DriverMsg::TickAck { tick: 10, sim_hz: 30.0, actors_active: 5 })
        .await
        .unwrap();

    // Guest B sends PlayerState datagram -> driver receives PlayerStateBatch.
    b.send_datagram(&player_state(b.welcome.slot, 42, 1000, [10.0, 20.0, 30.0], 0x3c));
    let batch = wait_ipc(&mut ipc_rd, |m| matches!(m, SidecarMsg::PlayerStateBatch { .. }), 5).await;
    match batch {
        SidecarMsg::PlayerStateBatch { states } => {
            assert!(!states.is_empty());
            assert_eq!(states[0].tick, 42);
            assert_eq!(states[0].player_id, bob_pid);
        }
        other => panic!("{other:?}"),
    }

    // Guest B sends ClientIntents: ContainerOpenRequest, QuestStageRequest, ReviveStart, Chat.
    b.send_world(
        pb::ContainerOpenRequest {
            container: Some(pb::FormRef { form_id: 0x12345, plugin_index: 0 }),
            requester: 0,
        }
        .into(),
    )
    .await
    .unwrap();
    let ci = wait_ipc(
        &mut ipc_rd,
        |m| matches!(m, SidecarMsg::ClientIntent { intent: IntentPayload::ContainerOpen { .. }, .. }),
        5,
    )
    .await;
    assert!(
        matches!(ci, SidecarMsg::ClientIntent { sender_player_id, intent: IntentPayload::ContainerOpen { form_id: 0x12345, .. } } if sender_player_id == bob_pid),
        "{ci:?}"
    );

    b.send_world(
        pb::QuestStageRequest {
            quest: Some(pb::FormRef { form_id: 0x3372b, plugin_index: 0 }),
            stage: 20,
            reason: "bleak_falls".into(),
            requester: 0,
        }
        .into(),
    )
    .await
    .unwrap();
    let qi = wait_ipc(
        &mut ipc_rd,
        |m| matches!(m, SidecarMsg::ClientIntent { intent: IntentPayload::QuestTrigger { .. }, .. }),
        5,
    )
    .await;
    assert!(
        matches!(qi, SidecarMsg::ClientIntent { intent: IntentPayload::QuestTrigger { stage: 20, .. }, .. }),
        "{qi:?}"
    );

    // Alice must enter downed state before Bob can start reviving her (server validates downed state).
    a.send_world(
        pb::PlayerDowned {
            player_id: a.pid(),
            killer: 9001,
            pos: Some(pb::Vec3 { x: 10.0, y: 20.0, z: 0.0 }),
            bleedout_ms: 90_000,
        }
        .into(),
    )
    .await
    .unwrap();
    let _ = wait_ev(&mut bev, |e| matches!(e, Ev::PlayerDowned(_)), 5).await;

    b.send_world(
        pb::ReviveStart { reviver: bob_pid, target: a.pid(), method: pb::ReviveMethod::Spell as i32 }.into(),
    )
    .await
    .unwrap();
    let ri = wait_ipc(
        &mut ipc_rd,
        |m| matches!(m, SidecarMsg::ClientIntent { intent: IntentPayload::Revive { subkind: ReviveSubkind::Start, .. }, .. }),
        5,
    )
    .await;
    assert!(matches!(ri, SidecarMsg::ClientIntent { .. }));

    b.send_chat(pb::Chat { player_id: 0, text: "hello wh".into() }.into()).await.unwrap();
    let ch = wait_ipc(
        &mut ipc_rd,
        |m| matches!(m, SidecarMsg::ClientIntent { intent: IntentPayload::Chat { ref text }, .. } if text == "hello wh"),
        5,
    )
    .await;
    assert!(matches!(ch, SidecarMsg::ClientIntent { sender_player_id, .. } if sender_player_id == bob_pid));

    // Mock driver replies with ContainerGrant -> Bob receives ContainerLease.
    write_driver_msg(
        &mut ipc_wr,
        3,
        &DriverMsg::ContainerGrant {
            container_form_id: 0x12345,
            container_plugin_index: 0,
            holder_pid: bob_pid,
            requester_pid: bob_pid,
            granted: true,
            revision: 1,
            contents: vec![ContainerItem { form_id: 0xf, plugin_index: 0, count: 50, quest_item: false }],
        },
    )
    .await
    .unwrap();
    let Ev::Lease(lease) = wait_ev(&mut bev, |e| matches!(e, Ev::Lease(_)), 5).await else { unreachable!() };
    assert!(lease.granted);
    assert_eq!(lease.holder, bob_pid);
    assert_eq!(lease.contents.len(), 1);

    // Mock driver emits WorldStateDelta (QuestStage) -> server logs delta 1 and relays to Bob.
    let qs = pb::QuestStage { quest: Some(pb::FormRef { form_id: 0x3372b, plugin_index: 0 }), stage: 20, delta_seq: 0 };
    write_driver_msg(
        &mut ipc_wr,
        4,
        &DriverMsg::WorldStateDelta { msg_type: pb::MsgType::QuestStage as u32, payload: qs.encode_to_vec() },
    )
    .await
    .unwrap();
    tokio::time::sleep(Duration::from_millis(250)).await;
    assert_eq!(b.st.lock().unwrap().last_delta, 1);

    // Mock driver emits PlayerGrantItem for Bob -> Bob receives ItemGrant with monotonic grant_id.
    write_driver_msg(
        &mut ipc_wr,
        5,
        &DriverMsg::PlayerGrantItem {
            target_pid: bob_pid,
            form_id: 0x39644,
            plugin_index: 0,
            count: 1,
            source: pb::GrantSource::GrantQuestStage as u8,
            client_grant_key: 777,
        },
    )
    .await
    .unwrap();
    let Ev::ItemGrant(g) = wait_ev(&mut bev, |e| matches!(e, Ev::ItemGrant(_)), 5).await else { unreachable!() };
    assert_eq!(g.grant_id, 1);
    assert_eq!(g.item.unwrap().form_id, 0x39644);
    b.send_world(pb::ItemGrantAck { grant_id: g.grant_id }.into()).await.unwrap();

    // Mock driver writes a checkpoint file and sends CheckpointReady -> sidecar uploads SnapshotUpload -> CheckpointCommitted!
    let cp_path = dir.join("checkpoint-1.ess.zst");
    let cp_bytes = vec![0x5au8; 64 * 1024];
    std::fs::write(&cp_path, &cp_bytes).unwrap();
    write_driver_msg(
        &mut ipc_wr,
        6,
        &DriverMsg::CheckpointReady { path: cp_path.to_string_lossy().to_string(), covers_delta_seq: 1 },
    )
    .await
    .unwrap();
    let committed = wait_ipc(&mut ipc_rd, |m| matches!(m, SidecarMsg::CheckpointCommitted { .. }), 8).await;
    assert_eq!(committed, SidecarMsg::CheckpointCommitted { rev: 1, covers_delta_seq: 1 });
    assert_eq!(h.world("default").unwrap().info_now().snapshot_rev, 1);

    let _ = sh_tx.send(true);
    let _ = tokio::time::timeout(Duration::from_secs(5), sc_task).await;
    drop(a);
    drop(b);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Sidecar reconnects automatically after a server restart, downloads the persisted snapshot,
/// and sends `LoadSnapshot(path)` to the driver with byte-equal contents.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn sidecar_reconnects_after_server_restart_and_loads_snapshot() {
    let dir = tmpdir("reconn");
    let h1 = start(srv_cfg(&dir, "127.0.0.1:0")).await.unwrap();
    let fixed_addr = h1.addr;
    let fp = h1.fingerprint.clone();

    let sock = dir.join("wh.sock");
    let (sh_tx, sh_rx) = watch::channel(false);
    let scfg = SidecarConfig {
        server: fixed_addr.to_string(),
        fingerprint: fp.clone(),
        host_token: HOST_TOKEN.into(),
        world: "default".into(),
        compat_hash: coop_bot::bot_compat_hash(),
        name: "wh-reconn".into(),
        build_id: "test-wh".into(),
        ipc_socket: sock.clone(),
        save_dir: dir.join("saves"),
        health_file: None,
        handover_timeout: Duration::from_secs(4),
    };
    let sc_task = tokio::spawn(run_sidecar(scfg, sh_rx));

    let stream = connect_driver(&sock).await;
    let (mut ipc_rd, mut ipc_wr) = stream.into_split();
    write_driver_msg(&mut ipc_wr, 1, &DriverMsg::Ready { world_name: "default".into(), build_id: "mock".into() })
        .await
        .unwrap();
    let g1 = wait_ipc(&mut ipc_rd, |m| matches!(m, SidecarMsg::LeaseGranted { .. }), 5).await;
    assert!(matches!(g1, SidecarMsg::LeaseGranted { epoch: 1, .. }));

    // Upload a checkpoint before server restarts.
    let snap_bytes: Vec<u8> = (0..(48 * 1024)).map(|i| (i % 251) as u8).collect();
    let cp_path = dir.join("pre-restart.ess.zst");
    std::fs::write(&cp_path, &snap_bytes).unwrap();
    write_driver_msg(
        &mut ipc_wr,
        2,
        &DriverMsg::CheckpointReady { path: cp_path.to_string_lossy().to_string(), covers_delta_seq: 0 },
    )
    .await
    .unwrap();
    let c1 = wait_ipc(&mut ipc_rd, |m| matches!(m, SidecarMsg::CheckpointCommitted { .. }), 8).await;
    assert_eq!(c1, SidecarMsg::CheckpointCommitted { rev: 1, covers_delta_seq: 0 });

    // Shut down server -> sidecar notifies LeaseRevoked(Lost) and backs off.
    h1.shutdown().await;
    let rev = wait_ipc(&mut ipc_rd, |m| matches!(m, SidecarMsg::LeaseRevoked { reason: RevokeReason::Lost, .. }), 8).await;
    assert!(matches!(rev, SidecarMsg::LeaseRevoked { epoch: 1, .. }));

    // Restart server on the exact same UDP port + data_dir!
    let h2 = start(srv_cfg(&dir, &fixed_addr.to_string())).await.unwrap();

    // Sidecar must automatically reconnect, get epoch 2 with load_snapshot_first=true,
    // download the snapshot, and emit LoadSnapshot(path).
    let g2 = wait_ipc(&mut ipc_rd, |m| matches!(m, SidecarMsg::LeaseGranted { epoch: 2, .. }), 10).await;
    assert!(matches!(g2, SidecarMsg::LeaseGranted { epoch: 2, load_snapshot_first: true, .. }), "{g2:?}");
    let ls = wait_ipc(&mut ipc_rd, |m| matches!(m, SidecarMsg::LoadSnapshot { .. }), 10).await;
    match ls {
        SidecarMsg::LoadSnapshot { rev, path, .. } => {
            assert_eq!(rev, 1);
            let got = std::fs::read(&path).unwrap();
            assert_eq!(got, snap_bytes, "downloaded snapshot must be byte-equal");
        }
        other => panic!("{other:?}"),
    }

    let _ = sh_tx.send(true);
    let _ = tokio::time::timeout(Duration::from_secs(5), sc_task).await;
    h2.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Graceful SIGTERM handover:
/// - Sidecar receives shutdown signal while holding lease
/// - Notifies driver `LeaseRevoked(ShutdownSigterm, deadline_ms > 0)`
/// - Driver writes final checkpoint and sends `CheckpointReady`
/// - Sidecar uploads checkpoint, releases lease (`AuthorityReleased`), and exits cleanly (Ok)
/// - Remaining guest receives `AuthorityGrant` cleanly (Graceful, not Crash) and snapshot rev is committed!
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn sidecar_graceful_sigterm_handover() {
    let dir = tmpdir("sigterm");
    let h = start(srv_cfg(&dir, "127.0.0.1:0")).await.unwrap();
    let tok = invite(&h, 4);

    let sock = dir.join("wh.sock");
    let health = dir.join("wh-healthy");
    let (sh_tx, sh_rx) = watch::channel(false);
    let scfg = SidecarConfig {
        server: h.addr.to_string(),
        fingerprint: h.fingerprint.clone(),
        host_token: HOST_TOKEN.into(),
        world: "default".into(),
        compat_hash: coop_bot::bot_compat_hash(),
        name: "wh-term".into(),
        build_id: "test-wh".into(),
        ipc_socket: sock.clone(),
        save_dir: dir.join("saves"),
        health_file: Some(health.clone()),
        handover_timeout: Duration::from_secs(5),
    };
    let sc_task = tokio::spawn(run_sidecar(scfg, sh_rx));

    let stream = connect_driver(&sock).await;
    let (mut ipc_rd, mut ipc_wr) = stream.into_split();
    write_driver_msg(&mut ipc_wr, 1, &DriverMsg::Ready { world_name: "default".into(), build_id: "mock".into() })
        .await
        .unwrap();
    let _ = wait_ipc(&mut ipc_rd, |m| matches!(m, SidecarMsg::LeaseGranted { epoch: 1, .. }), 5).await;

    // Guest connects while world-host holds authority.
    let (guest, mut gev) = Client::connect(client_opts(&h, "guest", Cred::Invite(tok))).await.unwrap();
    tokio::time::sleep(Duration::from_millis(200)).await;
    assert!(!guest.is_authority());

    // Trigger SIGTERM handover.
    let t0 = std::time::Instant::now();
    sh_tx.send(true).unwrap();

    // Driver receives LeaseRevoked(ShutdownSigterm) -> writes final checkpoint -> CheckpointReady.
    let rev = wait_ipc(
        &mut ipc_rd,
        |m| matches!(m, SidecarMsg::LeaseRevoked { reason: RevokeReason::ShutdownSigterm, .. }),
        5,
    )
    .await;
    assert!(matches!(rev, SidecarMsg::LeaseRevoked { epoch: 1, deadline_ms, .. } if deadline_ms > 0));

    let final_cp = dir.join("final-checkpoint.ess.zst");
    std::fs::write(&final_cp, vec![0x99u8; 32 * 1024]).unwrap();
    write_driver_msg(
        &mut ipc_wr,
        2,
        &DriverMsg::CheckpointReady { path: final_cp.to_string_lossy().to_string(), covers_delta_seq: 0 },
    )
    .await
    .unwrap();

    // Sidecar uploads snapshot, commits it, sends AuthorityReleased, and exits Ok(()).
    let res = tokio::time::timeout(Duration::from_secs(6), sc_task).await.expect("sidecar exit timeout");
    assert!(res.unwrap().is_ok(), "sidecar must exit cleanly");
    assert!(!health.exists(), "health file removed on clean exit");
    assert!(!sock.exists(), "IPC socket cleaned up on clean exit");

    // Guest must receive graceful AuthorityGrant (fast, well under 5s crash timeout!) and snapshot rev 1 exists!
    let Ev::Grant(g) = wait_ev(&mut gev, |e| matches!(e, Ev::Grant(_)), 5).await else { unreachable!() };
    assert_eq!(g.lease_epoch, 2);
    assert!(t0.elapsed() < Duration::from_secs(4), "graceful handover took {:?}", t0.elapsed());
    assert_eq!(h.world("default").unwrap().info_now().snapshot_rev, 1, "final checkpoint must be committed");
    let changes = guest.st.lock().unwrap().changes.clone();
    assert!(
        changes.iter().any(|(_, c)| c.lease_epoch == 2 && c.reason == pb::ChangeReason::Graceful as i32),
        "expected ChangeReason::Graceful, got {changes:?}"
    );

    drop(guest);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn default_compat_hash_matches_bot() {
    use sha2::{Digest, Sha256};
    let wh = coop_wh_sidecar::default_compat_hash();
    let bot = coop_bot::bot_compat_hash();
    let expected: [u8; 32] = Sha256::digest(b"se64coop-bot-compat-v1").into();
    assert_eq!(wh, bot, "coop-wh-sidecar and coop-bot must share identical default compat hash");
    assert_eq!(wh, expected, "default compat hash must match SHA-256 of se64coop-bot-compat-v1");
}
