//! End-to-end integration tests for `coop-client-sidecar` against a real in-process `coop-server`,
//! real Unix domain socket IPC, and real QUIC (`se64coop/1`).

use coop_bot::client::{player_state, Client, ClientOpts, Cred, Ev};
use coop_bot::impair::ImpairCfg;
use coop_client_sidecar::invite::parse_invite_uri;
use coop_client_sidecar::ipc::{
    read_sidecar_msg, write_client_msg, Bg3DialogueChoice, ClientMsg, MemberEventKind,
    PartyWipeAction, ReviveAction, ReviveMethod, SidecarMsg, WorldDeltaPayload,
};
use coop_client_sidecar::sidecar::{run_client_sidecar, ClientSidecarConfig};
use coop_client_sidecar::state::StateStore;
use coop_client_sidecar::transplant::{run_transplant_mode, TransplantModeConfig};
use coop_ess::fixture::{build_synthetic_ess, SyntheticEssSpec};
use coop_ess::parse_ess;
use coop_proto::datagram::{Body, Datagram, Header, NpcEntry, PlayerState, Tag};
use coop_proto::pb;
use coop_server::config::{Config, WorldSettingsPatch};
use coop_server::server::{start, ServerHandle};
use sha2::{Digest, Sha256};
use std::path::PathBuf;
use std::time::Duration;
use tokio::net::UnixStream;
use tokio::sync::watch;

const HOST_TOKEN: &str = "client-sidecar-test-wh-token-0123456789abcdef";

fn tmpdir(tag: &str) -> PathBuf {
    let d = std::env::temp_dir().join(format!("coop-client-it-{tag}-{}", rand::random::<u64>()));
    std::fs::create_dir_all(&d).unwrap();
    d
}

fn srv_cfg(dir: &PathBuf) -> Config {
    std::fs::write(dir.join("host_token"), HOST_TOKEN).unwrap();
    let mut c = Config::default();
    c.listen = "127.0.0.1:0".into();
    c.admin_listen = "127.0.0.1:0".into();
    c.data_dir = dir.clone();
    c.conn_per_ip_per_min = 1000;
    c.log_format = "text".into();
    c.world_host_token_file = Some(dir.join("host_token"));
    c
}

async fn connect_ipc(sock: &PathBuf) -> UnixStream {
    for _ in 0..80 {
        if let Ok(s) = UnixStream::connect(sock).await {
            return s;
        }
        tokio::time::sleep(Duration::from_millis(25)).await;
    }
    panic!("timed out connecting to client-sidecar socket {}", sock.display());
}

async fn wait_s2c(
    rd: &mut tokio::net::unix::OwnedReadHalf,
    pred: impl Fn(&SidecarMsg) -> bool,
    secs: u64,
) -> SidecarMsg {
    let dl = tokio::time::Instant::now() + Duration::from_secs(secs);
    loop {
        match tokio::time::timeout_at(dl, read_sidecar_msg(rd)).await {
            Ok(Ok(Some(m))) if pred(&m) => return m,
            Ok(Ok(Some(_))) => continue,
            other => panic!("wait_s2c failed: {other:?}"),
        }
    }
}

fn hello_msg(name: &str, invite_uri: &str) -> ClientMsg {
    ClientMsg::Hello {
        proto_major: 1,
        proto_minor: 0,
        can_be_authority: false,
        device_score: 500,
        compat_hash: [0u8; 32],
        invite_uri: invite_uri.into(),
        world_name: "default".into(),
        display_name: name.into(),
        platform: "linux-x86_64".into(),
        build_id: "test-c1b".into(),
    }
}

async fn connect_world_host(h: &ServerHandle) -> (Client, tokio::sync::mpsc::UnboundedReceiver<Ev>) {
    let opts = ClientOpts {
        server: h.addr,
        fingerprint: h.fingerprint.clone(),
        name: "wh-test".into(),
        platform: "linux-x86_64".into(),
        device_score: 65535,
        can_be_authority: true,
        world: "default".into(),
        compat: coop_client_sidecar::default_compat_hash(),
        cred: Cred::Host(HOST_TOKEN.into()),
        impair: ImpairCfg::default(),
    };
    let (wh, mut ev) = Client::connect(opts).await.unwrap();
    let dl = tokio::time::Instant::now() + Duration::from_secs(5);
    loop {
        match tokio::time::timeout_at(dl, ev.recv()).await {
            Ok(Some(Ev::Grant(_))) => break,
            Ok(Some(_)) => continue,
            other => panic!("world-host did not receive AuthorityGrant: {other:?}"),
        }
    }
    (wh, ev)
}

/// Full 2-client-sidecar + 1-world-host + real coop-server integration test over Unix IPC + QUIC:
/// - PlayerState (C1 <-> C2), NpcStateBatch (WH -> C1/C2), WorldDelta (QuestStage + WorldTime)
/// - ChatSend -> ChatRecv, ItemGrant -> ItemGrantRecv + auto ItemGrantAck (0 pending on server)
/// - LeashWarning + LeashCleared -> LeashStatus
/// - MemberUpdate (Join, Downed/Revive, Leave) + PartyWipeNotice
/// - Rotated player_token persisted atomically and reused on reconnect without burning invite
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn two_client_sidecars_full_multiplayer_relay() {
    let dir = tmpdir("2client");
    let h = start(srv_cfg(&dir)).await.unwrap();
    let world = h.world("default").unwrap();

    // Configure tight leash radius so soft-leash triggers deterministically in-test.
    world
        .admin_update_settings(&WorldSettingsPatch {
            leash_radius_units: Some(1000.0),
            leash_warn_s: Some(15),
            ..Default::default()
        })
        .unwrap();

    // Start World-Host authority first.
    let (wh, _whev) = connect_world_host(&h).await;

    // Mint two single-use invites (also proves reconnect reuses persisted player_token!).
    let inv1_uri = h.invite_uri("default", 1, 3600);
    let inv2_uri = h.invite_uri("default", 1, 3600);

    // Sidecar 1 gets invite via CLI; Sidecar 2 gets invite via ClientHello!
    let sock1 = dir.join("c1.sock");
    let state1 = dir.join("state1");
    let (sh1_tx, sh1_rx) = watch::channel(false);
    let sc1 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock1.clone(),
            invite: Some(parse_invite_uri(&inv1_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: None,
            state_dir: state1.clone(),
            health_file: Some(dir.join("c1.healthy")),
                    voice_dir: None,
        },
        sh1_rx,
    ));

    let sock2 = dir.join("c2.sock");
    let state2 = dir.join("state2");
    let (sh2_tx, sh2_rx) = watch::channel(false);
    let sc2 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock2.clone(),
            invite: None, // supplied inside ClientHello!
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: None,
            state_dir: state2.clone(),
            health_file: Some(dir.join("c2.healthy")),
                    voice_dir: None,
        },
        sh2_rx,
    ));

    // Attach mock C clients 1 and 2 over Unix sockets.
    let (mut rd1, mut wr1) = connect_ipc(&sock1).await.into_split();
    let (mut rd2, mut wr2) = connect_ipc(&sock2).await.into_split();

    write_client_msg(&mut wr1, &hello_msg("NordOne", "")).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid1, slot: slot1, authority_id: auth1, .. } =
        wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };
    assert_eq!(auth1, 1_000_000);
    write_client_msg(&mut wr1, &ClientMsg::JoinReady { loaded_snapshot_rev: 0 })
        .await
        .unwrap();

    // Verify rotated player_token persisted atomically for client 1.
    assert!(StateStore::new(state1.clone()).load_player_token("default").is_some());

    write_client_msg(&mut wr2, &hello_msg("NordTwo", &inv2_uri)).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid2, slot: slot2, authority_id: auth2, .. } =
        wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };
    assert_eq!(auth2, 1_000_000);
    assert_ne!(pid1, pid2);
    assert_ne!(slot1, slot2);
    write_client_msg(&mut wr2, &ClientMsg::JoinReady { loaded_snapshot_rev: 0 })
        .await
        .unwrap();

    // Client 1 must see MemberUpdate(Join) for Client 2.
    let mu = wait_s2c(
        &mut rd1,
        |m| matches!(m, SidecarMsg::MemberUpdate { event_kind: MemberEventKind::Join, player_id, .. } if *player_id == pid2),
        5,
    )
    .await;
    assert!(matches!(mu, SidecarMsg::MemberUpdate { ref name, .. } if name == "NordTwo"), "{mu:?}");

    // 1. Bidirectional U0 PlayerState relay (C1 <-> C2)
    let ps1 = player_state(slot1 as u32, 10, 100_000, [16000.0, -83000.0, 8700.0], 0x984a).encode();
    let ps2 = player_state(slot2 as u32, 20, 100_500, [16100.0, -83100.0, 8700.0], 0x984a).encode();
    write_client_msg(&mut wr1, &ClientMsg::PlayerStateDatagram { raw_datagram: ps1 })
        .await
        .unwrap();
    write_client_msg(&mut wr2, &ClientMsg::PlayerStateDatagram { raw_datagram: ps2 })
        .await
        .unwrap();

    let rx_on_2 = wait_s2c(
        &mut rd2,
        |m| matches!(m, SidecarMsg::RemotePlayerState { player_id, .. } if *player_id == pid1),
        5,
    )
    .await;
    let SidecarMsg::RemotePlayerState { raw_datagram, .. } = rx_on_2 else { unreachable!() };
    let dg = Datagram::decode(&raw_datagram).unwrap();
    assert_eq!(dg.header.tick, 10);

    let rx_on_1 = wait_s2c(
        &mut rd1,
        |m| matches!(m, SidecarMsg::RemotePlayerState { player_id, .. } if *player_id == pid2),
        5,
    )
    .await;
    let SidecarMsg::RemotePlayerState { raw_datagram, .. } = rx_on_1 else { unreachable!() };
    assert_eq!(Datagram::decode(&raw_datagram).unwrap().header.tick, 20);

    // 2. World-Host NpcState datagram -> NpcStateBatch on Client 1 & Client 2
    let npc_dg = Datagram {
        header: Header { tag: Tag::NpcState, proto_minor: 0, sender_slot: 4, tick: 77 },
        body: Body::NpcState(vec![NpcEntry {
            net_id: 0x00013482,
            state: PlayerState {
                sample_time_us: 200_000,
                cell: 0x984a,
                pos: [16050.0, -83050.0, 8700.0],
                health_pct: 10000,
                magicka_pct: 10000,
                stamina_pct: 10000,
                ..Default::default()
            },
        }]),
    };
    assert!(wh.send_datagram(&npc_dg));
    let n1 = wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::NpcStateBatch { .. }), 5).await;
    let n2 = wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::NpcStateBatch { .. }), 5).await;
    assert!(matches!(n1, SidecarMsg::NpcStateBatch { .. }) && matches!(n2, SidecarMsg::NpcStateBatch { .. }));

    // 3. World-Host WorldDelta (QuestStage + WorldTime) -> Client 1
    wh.send_world(
        pb::QuestStage {
            quest: Some(pb::FormRef { form_id: 0x3372b, plugin_index: 0 }),
            stage: 160,
            delta_seq: 0,
        }
        .into(),
    )
    .await
    .unwrap();
    let qd = wait_s2c(
        &mut rd1,
        |m| matches!(m, SidecarMsg::WorldDelta { payload: WorldDeltaPayload::QuestStage { quest_stage: 160, .. }, .. }),
        5,
    )
    .await;
    assert!(matches!(qd, SidecarMsg::WorldDelta { delta_seq, .. } if delta_seq >= 1));

    // 4. Chat relay (Client 1 -> Client 2 with sender_name = "NordOne")
    write_client_msg(&mut wr1, &ClientMsg::ChatSend { text: "Fus Ro Dah!".into() })
        .await
        .unwrap();
    let ch = wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::ChatRecv { .. }), 5).await;
    assert!(
        matches!(ch, SidecarMsg::ChatRecv { sender_player_id, ref sender_name, ref text, .. }
            if sender_player_id == pid1 && sender_name == "NordOne" && text == "Fus Ro Dah!"),
        "{ch:?}"
    );

    // 5. Admin ItemGrant -> delivered to Client 1 IPC + auto-ACKed (0 pending grants on server)
    let (gid, delivered_now, _) = world
        .admin_enqueue_grant(
            pid1,
            pb::ItemGrant {
                grant_id: 0,
                target_player_id: pid1,
                item: Some(pb::FormRef { form_id: 0x0000000f, plugin_index: 0 }),
                count: 500,
                extra: vec![],
                source: pb::GrantSource::GrantAdmin as i32,
                quest: None,
                client_grant_key: 0,
            },
        )
        .unwrap();
    assert!(delivered_now);
    let ig = wait_s2c(
        &mut rd1,
        |m| matches!(m, SidecarMsg::ItemGrantRecv { grant_id, .. } if *grant_id == gid),
        5,
    )
    .await;
    assert!(matches!(ig, SidecarMsg::ItemGrantRecv { form_id: 0xf, count: 500, source: 5, .. }));

    // Poll until server processes automatic ItemGrantAck -> 0 pending grants across all players.
    let mut acked = false;
    for _ in 0..40 {
        let gjson = world.admin_list_grants();
        let pending: usize = gjson
            .as_object()
            .map(|m| m.values().filter_map(|v| v.as_array().map(|a| a.len())).sum())
            .unwrap_or(99);
        if pending == 0 {
            acked = true;
            break;
        }
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
    assert!(acked, "expected server pending_grants to drop to 0 after automatic ItemGrantAck");

    // 6. Soft-leash warning & cleared: C2 moves 5000 units away (leash_radius=1000), then returns!
    let ps1_stay = player_state(slot1 as u32, 30, 300_000, [16000.0, -83000.0, 8700.0], 0x984a).encode();
    let ps2_far = player_state(slot2 as u32, 31, 300_000, [21500.0, -83000.0, 8700.0], 0x984a).encode();
    write_client_msg(&mut wr1, &ClientMsg::PlayerStateDatagram { raw_datagram: ps1_stay })
        .await
        .unwrap();
    write_client_msg(&mut wr2, &ClientMsg::PlayerStateDatagram { raw_datagram: ps2_far })
        .await
        .unwrap();
    let lw = wait_s2c(
        &mut rd2,
        |m| matches!(m, SidecarMsg::LeashStatus { active: true, .. }),
        5,
    )
    .await;
    assert!(matches!(lw, SidecarMsg::LeashStatus { active: true, warning_seconds: 15, .. }), "{lw:?}");

    let ps2_back = player_state(slot2 as u32, 32, 310_000, [16050.0, -83000.0, 8700.0], 0x984a).encode();
    write_client_msg(&mut wr2, &ClientMsg::PlayerStateDatagram { raw_datagram: ps2_back })
        .await
        .unwrap();
    let lc = wait_s2c(
        &mut rd2,
        |m| matches!(m, SidecarMsg::LeashStatus { active: false, .. }),
        5,
    )
    .await;
    assert!(matches!(lc, SidecarMsg::LeashStatus { active: false, .. }));

    // 7. Downed -> MemberUpdate(downed=true) -> PartyWipeNotice when both players are out!
    write_client_msg(
        &mut wr1,
        &ClientMsg::ReviveAction {
            action: ReviveAction::Downed,
            target_player_id: 9001,
            method: ReviveMethod::Spell,
            health_pct: 0.0,
            pos: [16000.0, -83000.0, 8700.0],
            bleedout_ms: 90_000,
        },
    )
    .await
    .unwrap();
    let _ = wait_s2c(
        &mut rd2,
        |m| matches!(m, SidecarMsg::MemberUpdate { player_id, downed: true, .. } if *player_id == pid1),
        5,
    )
    .await;

    write_client_msg(
        &mut wr2,
        &ClientMsg::ReviveAction {
            action: ReviveAction::Downed,
            target_player_id: 9001,
            method: ReviveMethod::Spell,
            health_pct: 0.0,
            pos: [16050.0, -83000.0, 8700.0],
            bleedout_ms: 90_000,
        },
    )
    .await
    .unwrap();
    let wipe = wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::PartyWipeNotice { .. }), 5).await;
    assert!(matches!(wipe, SidecarMsg::PartyWipeNotice { action: PartyWipeAction::RespawnAll, .. }), "{wipe:?}");

    // 8. Clean Leave & reconnect using persisted player_token (single-use invite already consumed!)
    write_client_msg(&mut wr1, &ClientMsg::Leave { reason: 0 }).await.unwrap();
    let _ = wait_s2c(
        &mut rd2,
        |m| matches!(m, SidecarMsg::MemberUpdate { event_kind: MemberEventKind::Leave, player_id, .. } if *player_id == pid1),
        5,
    )
    .await;
    // Re-send ClientHello on C1; sidecar must authenticate via persisted player_token and keep same pid1!
    write_client_msg(&mut wr1, &hello_msg("NordOne", "")).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid1_rejoin, .. } =
        wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };
    assert_eq!(pid1_rejoin, pid1);

    // Shutdown cleanly
    let _ = sh1_tx.send(true);
    let _ = sh2_tx.send(true);
    tokio::time::timeout(Duration::from_secs(5), sc1).await.unwrap().unwrap().unwrap();
    tokio::time::timeout(Duration::from_secs(5), sc2).await.unwrap().unwrap().unwrap();
    wh.close(0);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// One-shot `--transplant-solo-ess` helper mode downloads the latest world snapshot from
/// `coop-server` and transplants the solo `.ess` character into it cleanly.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn transplant_solo_ess_helper_downloads_world_snapshot_and_transplants() {
    let dir = tmpdir("transplant");
    let h = start(srv_cfg(&dir)).await.unwrap();
    let (wh, mut whev) = connect_world_host(&h).await;

    // Upload a valid synthetic Skyrim SE v12 .ess world snapshot via World-Host.
    let mut world_spec = SyntheticEssSpec::default();
    world_spec.player_name = "WorldHost".into();
    world_spec.player_level = 1;
    let world_ess = build_synthetic_ess(&world_spec);
    let world_sha: [u8; 32] = Sha256::digest(&world_ess).into();

    wh.send_control(
        pb::SnapshotUploadBegin {
            base_rev: 0,
            lease_epoch: wh.epoch(),
            covers_delta_seq: 0,
            size: world_ess.len() as u64,
            sha: world_sha.to_vec(),
            game_time: None,
            net_ids: vec![],
        }
        .into(),
    )
    .await
    .unwrap();

    let upload_id = loop {
        match tokio::time::timeout(Duration::from_secs(5), whev.recv()).await {
            Ok(Some(Ev::UploadAck(a))) => break a.upload_id,
            Ok(Some(_)) => continue,
            other => panic!("expected UploadAck, got {other:?}"),
        }
    };
    wh.send_bulk(
        pb::BulkHeader {
            kind: pb::BulkKind::Snapshot as i32,
            sha256: world_sha.to_vec(),
            size: world_ess.len() as u64,
            chunk_size: 32768,
            upload_id,
            offset: 0,
            rev: 0,
        },
        &world_ess,
    )
    .await
    .unwrap();
    loop {
        match tokio::time::timeout(Duration::from_secs(5), whev.recv()).await {
            Ok(Some(Ev::Committed(c))) if c.rev == 1 => break,
            Ok(Some(_)) => continue,
            other => panic!("expected Committed rev=1, got {other:?}"),
        }
    }

    // Create solo character save with distinct name & level.
    let mut solo_spec = SyntheticEssSpec::default();
    solo_spec.player_name = "SoloHero".into();
    solo_spec.player_level = 27;
    let solo_path = dir.join("solo.ess");
    let out_path = dir.join("joined.ess");
    std::fs::write(&solo_path, build_synthetic_ess(&solo_spec)).unwrap();

    let inv_uri = h.invite_uri("default", 2, 3600);
    let summary = run_transplant_mode(TransplantModeConfig {
        invite: parse_invite_uri(&inv_uri).unwrap(),
        server_override: None,
        world_override: None,
        name: "SoloHero".into(),
        compat_hash_override: None,
        state_dir: dir.join("client-state"),
        solo_ess: solo_path,
        out_ess: out_path.clone(),
        preserve_world_location: true,
        allow_compat_mismatch: false,
    })
    .await
    .unwrap();

    assert_eq!(summary.world_snapshot_rev, 1);
    assert_eq!(summary.player_name, "SoloHero");
    let joined_bytes = std::fs::read(&out_path).unwrap();
    let parsed = parse_ess(&joined_bytes).unwrap();
    assert_eq!(parsed.header.player_name, "SoloHero");
    assert_eq!(parsed.header.player_level, 27);

    wh.close(0);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Live 2-client-sidecar BG3 shared dialogue integration test over real QUIC + Unix IPC:
/// P1 starts session with Orgnar (auto_listen_nearby=true) -> P2 auto-enrolled ->
/// P1 sends DialogueLine + DialogueChoices -> P2 receives both -> P2 votes ->
/// P1 receives vote -> P1 picks choice -> P2 receives ChoicePicked -> P1 ends session ->
/// P2 receives SessionEnd.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn two_client_sidecars_bg3_dialogue_live_relay() {
    let dir = tmpdir("bg3-2sc");
    let h = start(srv_cfg(&dir)).await.unwrap();
    let inv1_uri = h.invite_uri("default", 1, 3600);
    let inv2_uri = h.invite_uri("default", 1, 3600);

    let sock1 = dir.join("c1.sock");
    let sock2 = dir.join("c2.sock");
    let (sh1_tx, sh1_rx) = watch::channel(false);
    let (sh2_tx, sh2_rx) = watch::channel(false);

    let sc1 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock1.clone(),
            invite: Some(parse_invite_uri(&inv1_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(true),
            state_dir: dir.join("state1"),
            health_file: None,
                    voice_dir: None,
        },
        sh1_rx,
    ));
    let sc2 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock2.clone(),
            invite: Some(parse_invite_uri(&inv2_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(false),
            state_dir: dir.join("state2"),
            health_file: None,
                    voice_dir: None,
        },
        sh2_rx,
    ));

    let (mut rd1, mut wr1) = connect_ipc(&sock1).await.into_split();
    let (mut rd2, mut wr2) = connect_ipc(&sock2).await.into_split();

    write_client_msg(&mut wr1, &hello_msg("SpeakerOne", "")).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid1, .. } =
        wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };
    write_client_msg(&mut wr2, &hello_msg("ListenerTwo", "")).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid2, .. } =
        wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };

    // Place both players nearby in Sleeping Giant Inn cell (distance = 150 <= 1400).
    write_client_msg(
        &mut wr1,
        &ClientMsg::CellChange {
            cell_form_id: 0x0001_33c6,
            plugin_index: 0,
            pos: [100.0, 200.0, 0.0],
            rot_z: 0.0,
            via_load_door: false,
            door_form_id: 0,
            door_plugin_index: 0,
        },
    )
    .await
    .unwrap();
    write_client_msg(
        &mut wr2,
        &ClientMsg::CellChange {
            cell_form_id: 0x0001_33c6,
            plugin_index: 0,
            pos: [250.0, 200.0, 0.0],
            rot_z: 0.0,
            via_load_door: false,
            door_form_id: 0,
            door_plugin_index: 0,
        },
    )
    .await
    .unwrap();
    tokio::time::sleep(Duration::from_millis(150)).await;

    // 1. P1 starts BG3 dialogue with Orgnar (0x13483), auto_listen_nearby=true -> P2 enrolled!
    write_client_msg(
        &mut wr1,
        &ClientMsg::Bg3DialogueSessionStart {
            session_id: 0,
            npc_form_id: 0x0001_3483,
            npc_plugin_index: 0,
            auto_listen_nearby: true,
            npc_name: "Orgnar".into(),
        },
    )
    .await
    .unwrap();

    let SidecarMsg::Bg3DialogueSessionStart { session_id: sid, .. } =
        wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::Bg3DialogueSessionStart { .. }), 5).await
    else {
        unreachable!()
    };
    assert!(sid >= 1);

    let start2 = wait_s2c(
        &mut rd2,
        |m| matches!(m, SidecarMsg::Bg3DialogueSessionStart { session_id, .. } if *session_id == sid),
        5,
    )
    .await;
    assert!(
        matches!(start2, SidecarMsg::Bg3DialogueSessionStart {
            npc_form_id: 0x0001_3483,
            speaker_player_id,
            ref listener_player_ids,
            ref npc_name,
            ..
        } if speaker_player_id == pid1 && listener_player_ids.contains(&pid2) && npc_name == "Orgnar"),
        "{start2:?}"
    );

    // 2. P1 sends DialogueLine + DialogueChoices -> P2 receives exact payloads!
    write_client_msg(
        &mut wr1,
        &ClientMsg::Bg3DialogueLine {
            session_id: sid,
            npc_form_id: 0x0001_3483,
            npc_plugin_index: 0,
            topic_form_id: 0x5001,
            topic_plugin_index: 0,
            topic_info_form_id: 0x6001,
            topic_info_plugin_index: 0,
            response_index: 0,
            duration_ms: 3000,
            emotion_type: 1,
            subtitle_text: "Welcome to the Sleeping Giant Inn!".into(),
        },
    )
    .await
    .unwrap();
    let line2 = wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::Bg3DialogueLine { .. }), 5).await;
    assert!(
        matches!(line2, SidecarMsg::Bg3DialogueLine {
            session_id,
            speaker_player_id,
            topic_form_id: 0x5001,
            topic_info_form_id: 0x6001,
            ref subtitle_text,
            ..
        } if session_id == sid && speaker_player_id == pid1 && subtitle_text == "Welcome to the Sleeping Giant Inn!"),
        "{line2:?}"
    );

    let choices = vec![
        Bg3DialogueChoice {
            topic_form_id: 0x7001,
            topic_plugin_index: 0,
            topic_info_form_id: 0x8001,
            topic_info_plugin_index: 0,
            said_before: false,
            prompt_text: "What have you got for sale?".into(),
        },
        Bg3DialogueChoice {
            topic_form_id: 0x7002,
            topic_plugin_index: 0,
            topic_info_form_id: 0x8002,
            topic_info_plugin_index: 0,
            said_before: false,
            prompt_text: "Heard any rumors lately?".into(),
        },
    ];
    write_client_msg(
        &mut wr1,
        &ClientMsg::Bg3DialogueChoices {
            session_id: sid,
            npc_form_id: 0x0001_3483,
            npc_plugin_index: 0,
            choices: choices.clone(),
        },
    )
    .await
    .unwrap();
    let ch2 = wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::Bg3DialogueChoices { .. }), 5).await;
    assert!(
        matches!(ch2, SidecarMsg::Bg3DialogueChoices { session_id, choices: ref got, .. }
            if session_id == sid && *got == choices),
        "{ch2:?}"
    );

    // 3. P2 votes for choice 1 -> P1 receives exact DialogueVote!
    write_client_msg(
        &mut wr2,
        &ClientMsg::Bg3DialogueVote {
            session_id: sid,
            topic_form_id: 0x7002,
            topic_plugin_index: 0,
            topic_info_form_id: 0x8002,
            topic_info_plugin_index: 0,
        },
    )
    .await
    .unwrap();
    let vote1 = wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::Bg3DialogueVote { .. }), 5).await;
    assert!(
        matches!(vote1, SidecarMsg::Bg3DialogueVote {
            session_id,
            voter_player_id,
            topic_form_id: 0x7002,
            topic_info_form_id: 0x8002,
            ..
        } if session_id == sid && voter_player_id == pid2),
        "{vote1:?}"
    );

    // 4. P1 picks choice 1 -> P2 receives exact DialogueChoicePicked!
    write_client_msg(
        &mut wr1,
        &ClientMsg::Bg3DialogueChoicePicked {
            session_id: sid,
            topic_form_id: 0x7002,
            topic_plugin_index: 0,
            topic_info_form_id: 0x8002,
            topic_info_plugin_index: 0,
            prompt_text: "Heard any rumors lately?".into(),
        },
    )
    .await
    .unwrap();
    let picked2 = wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::Bg3DialogueChoicePicked { .. }), 5).await;
    assert!(
        matches!(picked2, SidecarMsg::Bg3DialogueChoicePicked {
            session_id,
            speaker_player_id,
            topic_form_id: 0x7002,
            ref prompt_text,
            ..
        } if session_id == sid && speaker_player_id == pid1 && prompt_text == "Heard any rumors lately?"),
        "{picked2:?}"
    );

    // 5. P1 ends session -> P2 receives DialogueSessionEnd!
    write_client_msg(
        &mut wr1,
        &ClientMsg::Bg3DialogueSessionEnd {
            session_id: sid,
            npc_form_id: 0x0001_3483,
            npc_plugin_index: 0,
        },
    )
    .await
    .unwrap();
    let end2 = wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::Bg3DialogueSessionEnd { .. }), 5).await;
    assert!(
        matches!(end2, SidecarMsg::Bg3DialogueSessionEnd {
            session_id,
            npc_form_id: 0x0001_3483,
            speaker_player_id,
            ..
        } if session_id == sid && speaker_player_id == pid1),
        "{end2:?}"
    );

    let _ = sh1_tx.send(true);
    let _ = sh2_tx.send(true);
    tokio::time::timeout(Duration::from_secs(5), sc1).await.unwrap().unwrap().unwrap();
    tokio::time::timeout(Duration::from_secs(5), sc2).await.unwrap().unwrap().unwrap();
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}
/// Late-joiner catch-up & live companion sync test over real QUIC + Unix IPC:
/// Peer A sends CharacterAppearance (0x10) + Equipment (0x0F) BEFORE Peer B connects.
/// Peer B then joins and immediately receives Peer A's cached CharacterAppearance (0x92) +
/// Equipment (0x91) without Peer A re-sending, followed by live AnimEvent (0x11 -> 0x93),
/// live SpellCast (0x12 -> 0x94), and U0 PlayerState with anim_vars[0..8] preserved intact!
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn late_joiner_receives_cached_appearance_equipment_plus_live_anim_spell_and_u0_anim_vars() {
    use coop_proto::datagram::{flags, AnimVar};

    let dir = tmpdir("sync-catchup");
    let h = start(srv_cfg(&dir)).await.unwrap();
    let inv1_uri = h.invite_uri("default", 1, 3600);
    let inv2_uri = h.invite_uri("default", 1, 3600);

    let sock1 = dir.join("peer_a.sock");
    let sock2 = dir.join("peer_b.sock");
    let (sh1_tx, sh1_rx) = watch::channel(false);
    let (sh2_tx, sh2_rx) = watch::channel(false);

    // Start Peer A sidecar first.
    let sc1 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock1.clone(),
            invite: Some(parse_invite_uri(&inv1_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(true),
            state_dir: dir.join("state_a"),
            health_file: None,
                    voice_dir: None,
        },
        sh1_rx,
    ));

    let (mut rd1, mut wr1) = connect_ipc(&sock1).await.into_split();
    write_client_msg(&mut wr1, &hello_msg("PeerA", "")).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid1, slot: slot1, .. } =
        wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };

    // Peer A sends CharacterAppearance (0x10) + Equipment (0x0F) BEFORE Peer B joins!
    write_client_msg(
        &mut wr1,
        &ClientMsg::CharacterAppearance {
            player_id: 0,
            race_fid: 0x0001_3746,
            female: true,
            weight: 72.5,
            height: 1.03,
            hair_fid: 0x0005_1618,
            eyes_fid: 0x0005_1509,
            hair_color: 0xff66_3311,
            skin_color: 0xffe8_c8a8,
            blob_version: 2,
            name: "Lydia".into(),
            head_part_fids: vec![0x0005_1618, 0x0005_1509, 0x0008_555f],
            tint_colors: vec![0x80ff_1122, 0x40aa_bbcc],
            facegen_morphs: vec![11, 22, 33, 44, 55, 66],
        },
    )
    .await
    .unwrap();
    write_client_msg(
        &mut wr1,
        &ClientMsg::Equipment {
            player_id: 0,
            right_fid: 0x0001_39b9,
            left_fid: 0x0001_39b8,
            ammo_fid: 0x0001_397f,
            shout_fid: 0x0001_3e07,
            revision: 3,
            armor_fids: vec![0x0001_2e49, 0x0001_2e46, 0x0001_2e4b, 0x0001_2e4d],
        },
    )
    .await
    .unwrap();
    tokio::time::sleep(Duration::from_millis(150)).await;

    // Now start Peer B sidecar and join AFTER Peer A has sent appearance + gear.
    let sc2 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock2.clone(),
            invite: Some(parse_invite_uri(&inv2_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(false),
            state_dir: dir.join("state_b"),
            health_file: None,
                    voice_dir: None,
        },
        sh2_rx,
    ));

    let (mut rd2, mut wr2) = connect_ipc(&sock2).await.into_split();
    write_client_msg(&mut wr2, &hello_msg("PeerB", "")).await.unwrap();

    // Peer B must receive Welcome + cached CharacterAppearance (0x92) + cached Equipment (0x91).
    let mut got_welcome = false;
    let mut got_app = None;
    let mut got_eq = None;
    let dl = tokio::time::Instant::now() + Duration::from_secs(5);
    while !got_welcome || got_app.is_none() || got_eq.is_none() {
        match tokio::time::timeout_at(dl, read_sidecar_msg(&mut rd2)).await {
            Ok(Ok(Some(SidecarMsg::Welcome { .. }))) => got_welcome = true,
            Ok(Ok(Some(m @ SidecarMsg::CharacterAppearance { .. }))) => got_app = Some(m),
            Ok(Ok(Some(m @ SidecarMsg::Equipment { .. }))) => got_eq = Some(m),
            Ok(Ok(Some(_))) => continue,
            other => panic!("Peer B failed to receive join catch-up: welcome={got_welcome} app={got_app:?} eq={got_eq:?} other={other:?}"),
        }
    }
    assert!(
        matches!(got_app.unwrap(), SidecarMsg::CharacterAppearance {
            player_id,
            race_fid: 0x0001_3746,
            female: true,
            hair_fid: 0x0005_1618,
            eyes_fid: 0x0005_1509,
            hair_color: 0xff66_3311,
            skin_color: 0xffe8_c8a8,
            blob_version: 2,
            ref name,
            ref head_part_fids,
            ref tint_colors,
            ref facegen_morphs,
            ..
        } if player_id == pid1
            && name == "Lydia"
            && head_part_fids == &[0x0005_1618, 0x0005_1509, 0x0008_555f]
            && tint_colors == &[0x80ff_1122, 0x40aa_bbcc]
            && facegen_morphs == &[11, 22, 33, 44, 55, 66])
    );
    assert!(
        matches!(got_eq.unwrap(), SidecarMsg::Equipment {
            player_id,
            right_fid: 0x0001_39b9,
            left_fid: 0x0001_39b8,
            ammo_fid: 0x0001_397f,
            shout_fid: 0x0001_3e07,
            revision: 3,
            ref armor_fids,
        } if player_id == pid1 && armor_fids == &[0x0001_2e49, 0x0001_2e46, 0x0001_2e4b, 0x0001_2e4d])
    );

    // Peer A sends live AnimEvent (0x11) + live SpellCast (0x12) + U0 PlayerState with anim_vars -> Peer B receives all three!
    write_client_msg(
        &mut wr1,
        &ClientMsg::AnimEvent {
            player_id: 0,
            event_id: 14,
            flags: 0x5,
            form_id: 0x0001_39b9,
            tick: 901,
        },
    )
    .await
    .unwrap();
    write_client_msg(
        &mut wr1,
        &ClientMsg::SpellCast {
            caster_id: 0,
            spell_fid: 0x0001_2fcd,
            hand: 0,
            phase: 1,
            target_pos: [16100.0, -83100.0, 8700.0],
            target_id: 0x0001_3482,
            tick: 902,
        },
    )
    .await
    .unwrap();

    let rich_ps = Datagram {
        header: Header { tag: Tag::PlayerState, proto_minor: 0, sender_slot: slot1, tick: 903 },
        body: Body::PlayerState(PlayerState {
            sample_time_us: 555_000,
            cell: 0x984a,
            flags: flags::SPRINTING | flags::WEAPON_DRAWN,
            pos: [16120.0, -83050.0, 8710.0],
            rot_z: 1.25,
            rot_x: -0.1,
            vel: [120, -45, 5],
            move_dir: 3,
            speed: 220,
            anim_state_id: 0x0042,
            anim_vars: vec![
                AnimVar { index: 0, value: 1 },
                AnimVar { index: 1, value: 500 },
                AnimVar { index: 2, value: 1000 },
            ],
            health_pct: 9500,
            magicka_pct: 8000,
            stamina_pct: 7000,
        }),
    }
    .encode();
    write_client_msg(&mut wr1, &ClientMsg::PlayerStateDatagram { raw_datagram: rich_ps })
        .await
        .unwrap();

    let mut got_anim = None;
    let mut got_spell = None;
    let mut got_ps = None;
    let dl2 = tokio::time::Instant::now() + Duration::from_secs(5);
    while got_anim.is_none() || got_spell.is_none() || got_ps.is_none() {
        match tokio::time::timeout_at(dl2, read_sidecar_msg(&mut rd2)).await {
            Ok(Ok(Some(m @ SidecarMsg::AnimEvent { .. }))) => got_anim = Some(m),
            Ok(Ok(Some(m @ SidecarMsg::SpellCast { .. }))) => got_spell = Some(m),
            Ok(Ok(Some(m @ SidecarMsg::RemotePlayerState { .. }))) => got_ps = Some(m),
            Ok(Ok(Some(_))) => continue,
            other => panic!("Peer B missing live events: anim={got_anim:?} spell={got_spell:?} ps={got_ps:?} other={other:?}"),
        }
    }
    assert!(matches!(
        got_anim.unwrap(),
        SidecarMsg::AnimEvent { player_id, event_id: 14, flags: 0x5, form_id: 0x0001_39b9, tick: 901 }
            if player_id == pid1
    ));
    assert!(matches!(
        got_spell.unwrap(),
        SidecarMsg::SpellCast { caster_id, spell_fid: 0x0001_2fcd, hand: 0, phase: 1, target_id: 0x0001_3482, tick: 902, .. }
            if caster_id == pid1
    ));
    let SidecarMsg::RemotePlayerState { player_id, raw_datagram } = got_ps.unwrap() else { unreachable!() };
    assert_eq!(player_id, pid1);
    let Body::PlayerState(ps) = Datagram::decode(&raw_datagram).unwrap().body else { unreachable!() };
    assert_eq!(ps.flags, flags::SPRINTING | flags::WEAPON_DRAWN);
    assert_eq!(ps.vel, [120, -45, 5]);
    assert_eq!(ps.move_dir, 3);
    assert_eq!(ps.speed, 220);
    assert_eq!(ps.anim_state_id, 0x0042);
    assert_eq!(ps.anim_vars.len(), 3);
    assert_eq!(ps.anim_vars[1], AnimVar { index: 1, value: 500 });

    let _ = sh1_tx.send(true);
    let _ = sh2_tx.send(true);
    tokio::time::timeout(Duration::from_secs(5), sc1).await.unwrap().unwrap().unwrap();
    tokio::time::timeout(Duration::from_secs(5), sc2).await.unwrap().unwrap().unwrap();
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Live 2-sidecar end-to-end NPC streaming, shared combat (HitRequest -> HealthUpdate -> Death),
/// and WorldTime delta relay over real QUIC + Unix IPC.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn two_client_sidecars_npc_combat_and_world_time_live_relay() {
    use coop_proto::datagram::{flags, NpcEntry};

    let dir = tmpdir("npc-combat-wt-2sc");
    let h = start(srv_cfg(&dir)).await.unwrap();
    let inv1_uri = h.invite_uri("default", 1, 3600);
    let inv2_uri = h.invite_uri("default", 1, 3600);

    let sock1 = dir.join("c1.sock");
    let sock2 = dir.join("c2.sock");
    let (sh1_tx, sh1_rx) = watch::channel(false);
    let (sh2_tx, sh2_rx) = watch::channel(false);

    let sc1 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock1.clone(),
            invite: Some(parse_invite_uri(&inv1_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(true),
            state_dir: dir.join("state1"),
            health_file: None,
            voice_dir: None,
        },
        sh1_rx,
    ));
    let sc2 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock2.clone(),
            invite: Some(parse_invite_uri(&inv2_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(false),
            state_dir: dir.join("state2"),
            health_file: None,
            voice_dir: None,
        },
        sh2_rx,
    ));

    let (mut rd1, mut wr1) = connect_ipc(&sock1).await.into_split();
    let (mut rd2, mut wr2) = connect_ipc(&sock2).await.into_split();

    write_client_msg(&mut wr1, &hello_msg("AuthHost", "")).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid1, slot: slot1, .. } =
        wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };
    write_client_msg(&mut wr1, &ClientMsg::JoinReady { loaded_snapshot_rev: 0 }).await.unwrap();
    // Wait for Peer 1 to be promoted from JOINING -> AUTHORITY.
    let _ = wait_s2c(
        &mut rd1,
        |m| matches!(m, SidecarMsg::MemberUpdate { player_id, role: coop_client_sidecar::ipc::MemberRole::Authority, .. } if *player_id == pid1),
        5,
    )
    .await;

    write_client_msg(&mut wr2, &hello_msg("GuestHero", "")).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid2, authority_id: auth2, .. } =
        wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };
    assert_eq!(auth2, pid1);
    write_client_msg(&mut wr2, &ClientMsg::JoinReady { loaded_snapshot_rev: 0 }).await.unwrap();
    tokio::time::sleep(Duration::from_millis(100)).await;

    // 1. Authority streams NpcStateBatch -> Guest receives S2C NpcStateBatch.
    let npc_dg = Datagram {
        header: Header { tag: Tag::NpcState, proto_minor: 0, sender_slot: slot1, tick: 77 },
        body: Body::NpcState(vec![NpcEntry {
            net_id: 0x0001_a695,
            state: PlayerState {
                sample_time_us: 999_000,
                cell: 0x0000_96a0,
                flags: flags::WEAPON_DRAWN,
                pos: [120.0, -45.0, 10.0],
                rot_z: 0.75,
                rot_x: 0.0,
                vel: [80, 0, 0],
                move_dir: 0,
                speed: 55,
                anim_state_id: 0,
                anim_vars: vec![],
                health_pct: 10000,
                magicka_pct: 10000,
                stamina_pct: 10000,
            },
        }]),
    }
    .encode();
    write_client_msg(&mut wr1, &ClientMsg::NpcStateBatchDatagram { raw_datagram: npc_dg })
        .await
        .unwrap();
    let SidecarMsg::NpcStateBatch { raw_datagram } =
        wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::NpcStateBatch { .. }), 5).await
    else {
        unreachable!()
    };
    let Body::NpcState(npcs) = Datagram::decode(&raw_datagram).unwrap().body else { unreachable!() };
    assert_eq!(npcs.len(), 1);
    assert_eq!(npcs[0].net_id, 0x0001_a695);

    // 2. Guest reports HitRequest -> Authority receives S2C HitRequest with stamped attacker pid2.
    write_client_msg(
        &mut wr2,
        &ClientMsg::HitRequest {
            target_net_id: 0x0001_a695,
            weapon_fid: 0x0001_2eb7,
            weapon_plugin_index: 0,
            damage: 25.0,
            flags: 0,
            tick: 78,
        },
    )
    .await
    .unwrap();
    let hit = wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::HitRequest { .. }), 5).await;
    assert!(matches!(
        hit,
        SidecarMsg::HitRequest { attacker_player_id, target_net_id: 0x0001_a695, weapon_fid: 0x0001_2eb7, damage, .. }
            if attacker_player_id == pid2 && (damage - 25.0).abs() < 1e-4
    ));

    // 3. Authority broadcasts HealthUpdate, Death, and WorldTime -> Guest receives all three!
    write_client_msg(
        &mut wr1,
        &ClientMsg::HealthUpdate {
            target_net_id: 0x0001_a695,
            health: 75.0,
            health_max: 100.0,
            tick: 79,
        },
    )
    .await
    .unwrap();
    write_client_msg(
        &mut wr1,
        &ClientMsg::Death {
            target_net_id: 0x0001_a695,
            killer_id: pid2,
            tick: 80,
        },
    )
    .await
    .unwrap();
    write_client_msg(
        &mut wr1,
        &ClientMsg::WorldTime {
            game_hour: 15.75,
            days_passed: 4,
            timescale: 20.0,
            weather_form_id: 0x0000_081a,
        },
    )
    .await
    .unwrap();

    let mut got_hp = false;
    let mut got_death = false;
    let mut got_wt = false;
    let dl = tokio::time::Instant::now() + Duration::from_secs(5);
    while !(got_hp && got_death && got_wt) {
        match tokio::time::timeout_at(dl, read_sidecar_msg(&mut rd2)).await {
            Ok(Ok(Some(SidecarMsg::HealthUpdate { target_net_id: 0x0001_a695, health, health_max, .. }))) => {
                assert!((health - 75.0).abs() < 1e-4 && (health_max - 100.0).abs() < 1e-4);
                got_hp = true;
            }
            Ok(Ok(Some(SidecarMsg::Death { target_net_id: 0x0001_a695, killer_id, .. }))) => {
                assert_eq!(killer_id, pid2);
                got_death = true;
            }
            Ok(Ok(Some(SidecarMsg::WorldDelta {
                payload: coop_client_sidecar::ipc::WorldDeltaPayload::WorldTime { game_hour, days_passed, timescale, weather_form_id },
                ..
            }))) => {
                assert!((game_hour - 15.75).abs() < 1e-4);
                assert_eq!(days_passed, 4);
                assert!((timescale - 20.0).abs() < 1e-4);
                assert_eq!(weather_form_id, 0x0000_081a);
                got_wt = true;
            }
            Ok(Ok(Some(_))) => continue,
            other => panic!("missing guest combat/wt relay: hp={got_hp} death={got_death} wt={got_wt} got={other:?}"),
        }
    }

    let _ = sh1_tx.send(true);
    let _ = sh2_tx.send(true);
    tokio::time::timeout(Duration::from_secs(5), sc1).await.unwrap().unwrap().unwrap();
    tokio::time::timeout(Duration::from_secs(5), sc2).await.unwrap().unwrap().unwrap();
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Live 2-sidecar end-to-end Wave 16 test over real QUIC + Unix IPC:
/// 1. Authority broadcasts QuestStage (0x18) + RefState (0x19) -> persisted in durable delta log.
/// 2. Guest joins AFTERWARDS and receives both via DeltaTail catch-up (WorldDelta::QuestStage + RefState 0x98).
/// 3. Guest sends ActivateRequest (0x1A) + PickupRequest (0x1B) -> Authority receives 0x99 + 0x9A with stamped pid2.
/// 4. Authority broadcasts updated RefState (0x19) -> Guest receives live RefState (0x98).
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn two_client_sidecars_quests_and_world_refs_plus_late_joiner_delta_tail() {
    let dir = tmpdir("quests-refs-2sc");
    let h = start(srv_cfg(&dir)).await.unwrap();
    let inv1_uri = h.invite_uri("default", 1, 3600);
    let inv2_uri = h.invite_uri("default", 1, 3600);

    let sock1 = dir.join("c1.sock");
    let sock2 = dir.join("c2.sock");
    let (sh1_tx, sh1_rx) = watch::channel(false);
    let (sh2_tx, sh2_rx) = watch::channel(false);

    let sc1 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock1.clone(),
            invite: Some(parse_invite_uri(&inv1_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(true),
            state_dir: dir.join("state1"),
            health_file: None,
            voice_dir: None,
        },
        sh1_rx,
    ));

    let (mut rd1, mut wr1) = connect_ipc(&sock1).await.into_split();
    write_client_msg(&mut wr1, &hello_msg("AuthHost", "")).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid1, .. } =
        wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };
    write_client_msg(&mut wr1, &ClientMsg::JoinReady { loaded_snapshot_rev: 0 }).await.unwrap();
    let _ = wait_s2c(
        &mut rd1,
        |m| matches!(m, SidecarMsg::MemberUpdate { player_id, role: coop_client_sidecar::ipc::MemberRole::Authority, .. } if *player_id == pid1),
        5,
    )
    .await;

    // 1. Authority emits QuestStage (MQ101 stage 390) + RefState (door opened & unlocked) BEFORE Peer 2 joins!
    write_client_msg(
        &mut wr1,
        &ClientMsg::QuestStage {
            quest_form_id: 0x0003_372b,
            quest_plugin_index: 0,
            stage: 390,
        },
    )
    .await
    .unwrap();
    write_client_msg(
        &mut wr1,
        &ClientMsg::RefState {
            ref_form_id: 0x0009_1234,
            ref_plugin_index: 0,
            enabled: true,
            deleted: false,
            lock_level: 0,
            open_state: 1,
            pos: [120.5, -45.25, 10.0],
        },
    )
    .await
    .unwrap();
    tokio::time::sleep(Duration::from_millis(150)).await;

    // 2. Late-joining Guest connects -> must receive both durable deltas via DeltaTail!
    let sc2 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock2.clone(),
            invite: Some(parse_invite_uri(&inv2_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(false),
            state_dir: dir.join("state2"),
            health_file: None,
            voice_dir: None,
        },
        sh2_rx,
    ));
    let (mut rd2, mut wr2) = connect_ipc(&sock2).await.into_split();
    write_client_msg(&mut wr2, &hello_msg("LateGuest", "")).await.unwrap();

    let mut pid2 = 0u32;
    let mut got_quest = false;
    let mut got_ref_tail = false;
    let dl = tokio::time::Instant::now() + Duration::from_secs(5);
    while pid2 == 0 || !got_quest || !got_ref_tail {
        match tokio::time::timeout_at(dl, read_sidecar_msg(&mut rd2)).await {
            Ok(Ok(Some(SidecarMsg::Welcome { player_id, authority_id, .. }))) => {
                assert_eq!(authority_id, pid1);
                pid2 = player_id;
                write_client_msg(&mut wr2, &ClientMsg::JoinReady { loaded_snapshot_rev: 0 }).await.unwrap();
            }
            Ok(Ok(Some(SidecarMsg::WorldDelta {
                payload: coop_client_sidecar::ipc::WorldDeltaPayload::QuestStage { quest_form_id: 0x0003_372b, quest_stage: 390, .. },
                ..
            }))) => {
                got_quest = true;
            }
            Ok(Ok(Some(SidecarMsg::RefState {
                ref_form_id: 0x0009_1234,
                enabled: true,
                deleted: false,
                lock_level: 0,
                open_state: 1,
                pos,
                ..
            }))) => {
                assert!((pos[0] - 120.5).abs() < 1e-3);
                got_ref_tail = true;
            }
            Ok(Ok(Some(_))) => continue,
            other => panic!("late joiner missing DeltaTail: pid2={pid2} q={got_quest} ref={got_ref_tail} got={other:?}"),
        }
    }

    // 3. Guest sends ActivateRequest (0x1A) + PickupRequest (0x1B) -> Authority receives 0x99 & 0x9A!
    write_client_msg(
        &mut wr2,
        &ClientMsg::ActivateRequest {
            ref_form_id: 0x0009_5555,
            ref_plugin_index: 0,
            kind: 3, // unlock
        },
    )
    .await
    .unwrap();
    write_client_msg(
        &mut wr2,
        &ClientMsg::PickupRequest {
            ref_form_id: 0x0009_7777,
            ref_plugin_index: 0,
        },
    )
    .await
    .unwrap();

    let mut got_act = false;
    let mut got_pick = false;
    let dl2 = tokio::time::Instant::now() + Duration::from_secs(5);
    while !(got_act && got_pick) {
        match tokio::time::timeout_at(dl2, read_sidecar_msg(&mut rd1)).await {
            Ok(Ok(Some(SidecarMsg::ActivateRequest {
                requester_player_id,
                ref_form_id: 0x0009_5555,
                kind: 3,
                ..
            }))) => {
                assert_eq!(requester_player_id, pid2);
                got_act = true;
            }
            Ok(Ok(Some(SidecarMsg::PickupRequest {
                requester_player_id,
                ref_form_id: 0x0009_7777,
                ..
            }))) => {
                assert_eq!(requester_player_id, pid2);
                got_pick = true;
            }
            Ok(Ok(Some(_))) => continue,
            other => panic!("authority missing guest ref requests: act={got_act} pick={got_pick} got={other:?}"),
        }
    }

    // 4. Authority broadcasts RefState(enabled=false) for the picked-up item -> Guest receives live 0x98!
    write_client_msg(
        &mut wr1,
        &ClientMsg::RefState {
            ref_form_id: 0x0009_7777,
            ref_plugin_index: 0,
            enabled: false,
            deleted: false,
            lock_level: 0,
            open_state: 0,
            pos: [10.0, 20.0, 30.0],
        },
    )
    .await
    .unwrap();
    let live_ref = wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::RefState { ref_form_id: 0x0009_7777, .. }), 5).await;
    assert!(matches!(
        live_ref,
        SidecarMsg::RefState { ref_form_id: 0x0009_7777, enabled: false, deleted: false, .. }
    ));

    let _ = sh1_tx.send(true);
    let _ = sh2_tx.send(true);
    tokio::time::timeout(Duration::from_secs(5), sc1).await.unwrap().unwrap().unwrap();
    tokio::time::timeout(Duration::from_secs(5), sc2).await.unwrap().unwrap().unwrap();
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Live 2-sidecar end-to-end Wave 17 test over real QUIC + Unix IPC:
/// 1. Authority loots container 0x000a1000 -> persisted in durable delta log.
/// 2. Late-joining Guest receives ContainerDelta via DeltaTail catch-up!
/// 3. Guest acquires lease via ContainerOpen(0x000a2000) -> receives ContainerLease(granted=true)
///    -> sends ContainerDelta -> Authority receives ContainerDelta(by_player=pid2) & broadcasts durable delta
///    -> Guest releases lease via ContainerClose.
/// 4. Authority sends CellChange(via_load_door=true) -> Guest receives JoinGroupOffer!
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn two_client_sidecars_shared_containers_and_load_door_join_offer() {
    use coop_client_sidecar::ipc::ContainerItemDelta;

    let dir = tmpdir("containers-join-2sc");
    let h = start(srv_cfg(&dir)).await.unwrap();
    let inv1_uri = h.invite_uri("default", 1, 3600);
    let inv2_uri = h.invite_uri("default", 1, 3600);

    let sock1 = dir.join("c1.sock");
    let sock2 = dir.join("c2.sock");
    let (sh1_tx, sh1_rx) = watch::channel(false);
    let (sh2_tx, sh2_rx) = watch::channel(false);

    let sc1 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock1.clone(),
            invite: Some(parse_invite_uri(&inv1_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(true),
            state_dir: dir.join("state1"),
            health_file: None,
            voice_dir: None,
        },
        sh1_rx,
    ));

    let (mut rd1, mut wr1) = connect_ipc(&sock1).await.into_split();
    write_client_msg(&mut wr1, &hello_msg("AuthHost", "")).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid1, .. } =
        wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };
    write_client_msg(&mut wr1, &ClientMsg::JoinReady { loaded_snapshot_rev: 0 }).await.unwrap();
    let _ = wait_s2c(
        &mut rd1,
        |m| matches!(m, SidecarMsg::MemberUpdate { player_id, role: coop_client_sidecar::ipc::MemberRole::Authority, .. } if *player_id == pid1),
        5,
    )
    .await;

    // 1. Authority loots 50 gold from chest 0x000a1000 BEFORE Guest joins!
    write_client_msg(
        &mut wr1,
        &ClientMsg::ContainerDelta {
            container_form_id: 0x000a_1000,
            container_plugin_index: 0,
            by_player: 0,
            items: vec![ContainerItemDelta {
                item_form_id: 0x0000_000f,
                item_plugin_index: 0,
                delta: -50,
            }],
        },
    )
    .await
    .unwrap();
    tokio::time::sleep(Duration::from_millis(150)).await;

    // 2. Late-joining Guest joins -> must receive chest 0x000a1000 delta via DeltaTail!
    let sc2 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock2.clone(),
            invite: Some(parse_invite_uri(&inv2_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(false),
            state_dir: dir.join("state2"),
            health_file: None,
            voice_dir: None,
        },
        sh2_rx,
    ));
    let (mut rd2, mut wr2) = connect_ipc(&sock2).await.into_split();
    write_client_msg(&mut wr2, &hello_msg("LootGuest", "")).await.unwrap();

    let mut pid2 = 0u32;
    let mut got_tail_delta = false;
    let dl = tokio::time::Instant::now() + Duration::from_secs(5);
    while pid2 == 0 || !got_tail_delta {
        match tokio::time::timeout_at(dl, read_sidecar_msg(&mut rd2)).await {
            Ok(Ok(Some(SidecarMsg::Welcome { player_id, authority_id, .. }))) => {
                assert_eq!(authority_id, pid1);
                pid2 = player_id;
                write_client_msg(&mut wr2, &ClientMsg::JoinReady { loaded_snapshot_rev: 0 }).await.unwrap();
            }
            Ok(Ok(Some(SidecarMsg::ContainerDelta {
                container_form_id: 0x000a_1000,
                items,
                ..
            }))) => {
                assert_eq!(items.len(), 1);
                assert_eq!(items[0].item_form_id, 0x0000_000f);
                assert_eq!(items[0].delta, -50);
                got_tail_delta = true;
            }
            Ok(Ok(Some(_))) => continue,
            other => panic!("late joiner missing ContainerDelta DeltaTail: pid2={pid2} got={other:?}"),
        }
    }

    // 3. Guest opens chest 0x000a2000 -> gets lease -> loots Iron Sword (-1) -> Authority receives it!
    write_client_msg(
        &mut wr2,
        &ClientMsg::ContainerOpen {
            container_form_id: 0x000a_2000,
            container_plugin_index: 0,
        },
    )
    .await
    .unwrap();
    let lease = wait_s2c(
        &mut rd2,
        |m| matches!(m, SidecarMsg::ContainerLease { container_form_id: 0x000a_2000, .. }),
        5,
    )
    .await;
    assert!(matches!(
        lease,
        SidecarMsg::ContainerLease { container_form_id: 0x000a_2000, holder_player_id, granted: true, .. }
            if holder_player_id == pid2
    ));

    write_client_msg(
        &mut wr2,
        &ClientMsg::ContainerDelta {
            container_form_id: 0x000a_2000,
            container_plugin_index: 0,
            by_player: 0,
            items: vec![ContainerItemDelta {
                item_form_id: 0x0001_2eb7,
                item_plugin_index: 0,
                delta: -1,
            }],
        },
    )
    .await
    .unwrap();

    let auth_cd = wait_s2c(
        &mut rd1,
        |m| matches!(m, SidecarMsg::ContainerDelta { container_form_id: 0x000a_2000, .. }),
        5,
    )
    .await;
    assert!(matches!(
        auth_cd,
        SidecarMsg::ContainerDelta { container_form_id: 0x000a_2000, by_player, ref items, .. }
            if by_player == pid2 && items.len() == 1 && items[0].item_form_id == 0x0001_2eb7 && items[0].delta == -1
    ));

    // Authority broadcasts authoritative delta preserving by_player=pid2; Guest closes chest.
    write_client_msg(
        &mut wr1,
        &ClientMsg::ContainerDelta {
            container_form_id: 0x000a_2000,
            container_plugin_index: 0,
            by_player: pid2,
            items: vec![ContainerItemDelta {
                item_form_id: 0x0001_2eb7,
                item_plugin_index: 0,
                delta: -1,
            }],
        },
    )
    .await
    .unwrap();
    write_client_msg(
        &mut wr2,
        &ClientMsg::ContainerClose {
            container_form_id: 0x000a_2000,
            container_plugin_index: 0,
        },
    )
    .await
    .unwrap();

    let guest_ack_cd = wait_s2c(
        &mut rd2,
        |m| matches!(m, SidecarMsg::ContainerDelta { container_form_id: 0x000a_2000, .. }),
        5,
    )
    .await;
    assert!(matches!(
        guest_ack_cd,
        SidecarMsg::ContainerDelta { container_form_id: 0x000a_2000, by_player, .. } if by_player == pid2
    ));

    // 4. Authority enters a load door (CellChange via_load_door=true) -> Guest receives JoinGroupOffer!
    write_client_msg(
        &mut wr1,
        &ClientMsg::CellChange {
            cell_form_id: 0x0001_65a4,
            plugin_index: 0,
            pos: [512.0, -128.0, 64.0],
            rot_z: 1.5,
            via_load_door: true,
            door_form_id: 0x0009_abcd,
            door_plugin_index: 0,
        },
    )
    .await
    .unwrap();
    let offer = wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::JoinGroupOffer { .. }), 5).await;
    assert!(matches!(
        offer,
        SidecarMsg::JoinGroupOffer {
            lead_player_id,
            target_cell_form_id: 0x0001_65a4,
            door_ref_form_id: 0x0009_abcd,
            target_pos,
            ..
        } if lead_player_id == pid1 && (target_pos[0] - 512.0).abs() < 1e-3
    ));

    let _ = sh1_tx.send(true);
    let _ = sh2_tx.send(true);
    tokio::time::timeout(Duration::from_secs(5), sc1).await.unwrap().unwrap().unwrap();
    tokio::time::timeout(Duration::from_secs(5), sc2).await.unwrap().unwrap().unwrap();
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Live 2-sidecar end-to-end Wave 18-20 test over real QUIC + Unix IPC:
/// 1. Authority uploads a snapshot checkpoint (C2S 0x1F SnapshotUpload -> SnapshotUploadBegin
///    -> SnapshotUploadAck -> Channel::Bulk stream -> SnapshotCommitted -> S2C 0x9E SnapshotStatus rev=1).
/// 2. Peer 2 joins with can_be_authority=true.
/// 3. Authority leaves cleanly -> server migrates Authority lease to Peer 2
///    (AuthorityGrant + AuthorityChanged -> Peer 2 receives MemberUpdate role=Authority).
/// 4. New Authority (Peer 2) uploads checkpoint rev=2 -> S2C 0x9E SnapshotStatus rev=2!
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn two_client_sidecars_snapshot_upload_and_host_migration() {
    let dir = tmpdir("snap-migrate-2sc");
    let h = start(srv_cfg(&dir)).await.unwrap();
    let inv1_uri = h.invite_uri("default", 1, 3600);
    let inv2_uri = h.invite_uri("default", 1, 3600);

    let sock1 = dir.join("c1.sock");
    let sock2 = dir.join("c2.sock");
    let (sh1_tx, sh1_rx) = watch::channel(false);
    let (sh2_tx, sh2_rx) = watch::channel(false);

    let sc1 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock1.clone(),
            invite: Some(parse_invite_uri(&inv1_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(true),
            state_dir: dir.join("state1"),
            health_file: None,
            voice_dir: None,
        },
        sh1_rx,
    ));

    let (mut rd1, mut wr1) = connect_ipc(&sock1).await.into_split();
    write_client_msg(&mut wr1, &hello_msg("AuthOne", "")).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid1, .. } =
        wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };
    write_client_msg(&mut wr1, &ClientMsg::JoinReady { loaded_snapshot_rev: 0 }).await.unwrap();
    let _ = wait_s2c(
        &mut rd1,
        |m| matches!(m, SidecarMsg::MemberUpdate { player_id, role: coop_client_sidecar::ipc::MemberRole::Authority, .. } if *player_id == pid1),
        5,
    )
    .await;

    // 1. Authority 1 uploads checkpoint rev 1 via C2S 0x1F SnapshotUpload.
    let ckpt1 = dir.join("se64_coop_ckpt1.bin");
    std::fs::write(&ckpt1, vec![0x55u8; 4096]).unwrap();
    write_client_msg(
        &mut wr1,
        &ClientMsg::SnapshotUpload {
            game_hour: 13.25,
            days_passed: 5,
            path: ckpt1.to_string_lossy().to_string(),
        },
    )
    .await
    .unwrap();
    let st1 = wait_s2c(&mut rd1, |m| matches!(m, SidecarMsg::SnapshotStatus { .. }), 5).await;
    assert!(matches!(st1, SidecarMsg::SnapshotStatus { rev: 1, flags: 1, .. }));

    // 2. Peer 2 joins with can_be_authority=true.
    let sc2 = tokio::spawn(run_client_sidecar(
        ClientSidecarConfig {
            socket: sock2.clone(),
            invite: Some(parse_invite_uri(&inv2_uri).unwrap()),
            server_override: None,
            world_override: None,
            name_override: None,
            compat_hash_override: None,
            can_be_authority_override: Some(true),
            state_dir: dir.join("state2"),
            health_file: None,
            voice_dir: None,
        },
        sh2_rx,
    ));
    let (mut rd2, mut wr2) = connect_ipc(&sock2).await.into_split();
    write_client_msg(&mut wr2, &hello_msg("BackupHost", "")).await.unwrap();
    let SidecarMsg::Welcome { player_id: pid2, authority_id, .. } =
        wait_s2c(&mut rd2, |m| matches!(m, SidecarMsg::Welcome { .. }), 5).await
    else {
        unreachable!()
    };
    assert_eq!(authority_id, pid1);
    write_client_msg(&mut wr2, &ClientMsg::JoinReady { loaded_snapshot_rev: 1 }).await.unwrap();
    tokio::time::sleep(Duration::from_millis(150)).await;

    // 3. Authority 1 leaves -> server migrates authority lease to Peer 2!
    write_client_msg(&mut wr1, &ClientMsg::Leave { reason: 0 }).await.unwrap();
    let promoted = wait_s2c(
        &mut rd2,
        |m| matches!(m, SidecarMsg::MemberUpdate { player_id, role: coop_client_sidecar::ipc::MemberRole::Authority, .. } if *player_id == pid2),
        5,
    )
    .await;
    assert!(matches!(
        promoted,
        SidecarMsg::MemberUpdate { player_id, role: coop_client_sidecar::ipc::MemberRole::Authority, .. }
            if player_id == pid2
    ));

    // 4. New Authority (Peer 2) uploads checkpoint rev 2 -> committed!
    let ckpt2 = dir.join("se64_coop_ckpt2.bin");
    std::fs::write(&ckpt2, vec![0xAAu8; 8192]).unwrap();
    write_client_msg(
        &mut wr2,
        &ClientMsg::SnapshotUpload {
            game_hour: 15.5,
            days_passed: 6,
            path: ckpt2.to_string_lossy().to_string(),
        },
    )
    .await
    .unwrap();
    let st2 = wait_s2c(
        &mut rd2,
        |m| matches!(m, SidecarMsg::SnapshotStatus { rev: 2, flags: 1, .. }),
        5,
    )
    .await;
    assert!(matches!(st2, SidecarMsg::SnapshotStatus { rev: 2, flags: 1, .. }));

    let _ = sh1_tx.send(true);
    let _ = sh2_tx.send(true);
    tokio::time::timeout(Duration::from_secs(5), sc1).await.unwrap().unwrap().unwrap();
    tokio::time::timeout(Duration::from_secs(5), sc2).await.unwrap().unwrap().unwrap();
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}
