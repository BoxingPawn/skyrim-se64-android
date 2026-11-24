//! In-process integration tests: real QUIC server + coop-bot clients on loopback.

use coop_bot::client::{parse_invite, Client, ClientOpts, Cred, Ev};
use coop_bot::impair::ImpairCfg;
use coop_bot::scenario::{run, RunOpts};
use coop_proto::msg::Msg;
use coop_proto::pb;
use coop_server::config::Config;
use coop_server::server::{start, ServerHandle};
use std::path::PathBuf;
use std::time::Duration;

const HOST_TOKEN: &str = "world-host-test-credential-0123456789abcdef";

fn tmpdir(tag: &str) -> PathBuf {
    let d = std::env::temp_dir().join(format!("coop-it-{tag}-{}", rand::random::<u64>()));
    std::fs::create_dir_all(&d).unwrap();
    d
}

fn cfg(dir: &PathBuf) -> Config {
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

async fn server(dir: &PathBuf) -> ServerHandle {
    start(cfg(dir)).await.expect("server start")
}

fn opts(h: &ServerHandle, name: &str, cred: Cred) -> ClientOpts {
    ClientOpts {
        server: h.addr,
        fingerprint: h.fingerprint.clone(),
        name: name.into(),
        platform: "bot".into(),
        device_score: 100,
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

fn run_opts(h: &ServerHandle, script: &str, secs: u64, impair: ImpairCfg) -> RunOpts {
    RunOpts {
        server: h.addr,
        fingerprint: h.fingerprint.clone(),
        world: "default".into(),
        invite: invite(h, 16),
        host_token: Some(HOST_TOKEN.into()),
        bots: 4,
        duration: Duration::from_secs(secs),
        impair,
        script: script.into(),
        snapshot_size: 128 * 1024,
        checkpoint_every_s: 20,
        compat: coop_bot::bot_compat_hash(),
        name_prefix: "bot".into(),
        token_file: None,
        admin_addr: None,
        admin_token: None,
    }
}

fn print_report(r: &coop_bot::scenario::Report) {
    eprintln!("{}", serde_json::to_string_pretty(r).unwrap());
}

/// S0/S1 acceptance (short): 4 bots under 5 % loss / 80 ms / 30 ms jitter; loot race, guest
/// rejoin (late join), rebind, two abusers, authority crash + restart, graceful hand-over,
/// world-host joining.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn acceptance_four_bots_impaired() {
    let dir = tmpdir("acc");
    let h = server(&dir).await;
    let impair = ImpairCfg { loss: 0.05, loss_in: 0.0, delay_ms: 80, jitter_ms: 30, dup: 0.01, reorder: 0.02 };
    let rep = run(run_opts(&h, "acceptance", 90, impair)).await;
    print_report(&rep);
    let m = &h.server.sh.metrics;
    let share = m.relay_share_above(5000);
    eprintln!("relay p99 bucket {:?} us, share >5ms {share}, count {}", m.relay_quantile_us(0.99), m.relay_count());
    assert!(share < 0.01, "server-added latency p99 must be < 5 ms");
    assert!(rep.pass, "acceptance checks failed");
    h.shutdown().await;
}

/// Unimpaired walk: clock sync across bots and full delivery.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn walk_unimpaired_clock() {
    let dir = tmpdir("walk");
    let h = server(&dir).await;
    let mut o = run_opts(&h, "walk", 25, ImpairCfg::default());
    o.host_token = None;
    let rep = run(o).await;
    print_report(&rep);
    assert!(rep.pass);
    h.shutdown().await;
}

/// All players leave (the authority checkpoints first); the dormant world is resumed by the
/// first returning player, who gets the lease with load_snapshot_first and the snapshot.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn last_leaves_and_first_rejoins() {
    let dir = tmpdir("dormant");
    let h = server(&dir).await;
    let mut o = run_opts(&h, "last_leaves", 40, ImpairCfg::default());
    o.host_token = None;
    o.checkpoint_every_s = 0;
    let rep = run(o).await;
    print_report(&rep);
    assert!(rep.pass);
    h.shutdown().await;
}

async fn wait_ev(rx: &mut tokio::sync::mpsc::UnboundedReceiver<Ev>, pred: impl Fn(&Ev) -> bool) -> Option<Ev> {
    let dl = tokio::time::Instant::now() + Duration::from_secs(5);
    loop {
        match tokio::time::timeout_at(dl, rx.recv()).await {
            Ok(Some(e)) if pred(&e) => return Some(e),
            Ok(Some(_)) => continue,
            _ => return None,
        }
    }
}

#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn rejects_and_fencing() {
    let dir = tmpdir("rej");
    let h = server(&dir).await;
    // Bad invite.
    let e = Client::connect(opts(&h, "x", Cred::Invite("00".repeat(16)))).await.err().unwrap();
    assert!(format!("{e:#}").contains("BAD_TOKEN"), "{e:#}");
    // Wrong pinned fingerprint: TLS fails.
    let mut o = opts(&h, "x", Cred::Invite(invite(&h, 1)));
    o.fingerprint = "00".repeat(32);
    assert!(Client::connect(o).await.is_err());
    // A (authority) + B.
    let tok = invite(&h, 8);
    let (a, mut aev) = Client::connect(opts(&h, "a", Cred::Invite(tok.clone()))).await.unwrap();
    assert!(wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.is_some(), "first joiner gets the lease");
    assert_eq!(a.epoch(), 1);
    // Compat mismatch.
    let mut o = opts(&h, "c", Cred::Invite(tok.clone()));
    o.compat = [9; 32];
    let e = Client::connect(o).await.err().unwrap();
    assert!(format!("{e:#}").contains("COMPAT_MISMATCH"), "{e:#}");
    let (b, mut bev) = Client::connect(opts(&h, "b", Cred::Invite(tok.clone()))).await.unwrap();
    // Guest sends an authority-only message: dropped with STALE_EPOCH notice, not relayed.
    b.send_world(pb::QuestStage { quest: None, stage: 10, delta_seq: 0 }.into()).await.unwrap();
    let n = wait_ev(&mut bev, |e| matches!(e, Ev::Notice(_))).await;
    assert!(matches!(n, Some(Ev::Notice(ref n)) if n.code == pb::NoticeCode::StaleEpoch as i32), "{n:?}");
    // Authority with a stale epoch is fenced too.
    a.send_world_epoch(pb::QuestStage { quest: None, stage: 20, delta_seq: 0 }.into(), 0).await.unwrap();
    let n = wait_ev(&mut aev, |e| matches!(e, Ev::Notice(_))).await;
    assert!(matches!(n, Some(Ev::Notice(ref n)) if n.code == pb::NoticeCode::StaleEpoch as i32), "{n:?}");
    // Correct epoch: accepted, logged as delta 1, echoed to the authority and relayed to B.
    a.send_world(pb::QuestStage { quest: None, stage: 30, delta_seq: 0 }.into()).await.unwrap();
    tokio::time::sleep(Duration::from_millis(300)).await;
    assert_eq!(b.st.lock().unwrap().last_delta, 1);
    assert_eq!(a.st.lock().unwrap().last_delta, 1, "authority receives the delta ack");
    // Forged player-owned message: violation notice.
    b.send_world(pb::Equipment { player_id: 999, ..Default::default() }.into()).await.unwrap();
    let n = wait_ev(&mut bev, |e| matches!(e, Ev::Notice(_))).await;
    assert!(matches!(n, Some(Ev::Notice(ref n)) if n.code == pb::NoticeCode::RejectedMessage as i32), "{n:?}");
    // Full: 4 players online max.
    let (_c, _) = Client::connect(opts(&h, "c", Cred::Invite(tok.clone()))).await.unwrap();
    let (_d, _) = Client::connect(opts(&h, "d", Cred::Invite(tok.clone()))).await.unwrap();
    let e = Client::connect(opts(&h, "e", Cred::Invite(tok.clone()))).await.err().unwrap();
    assert!(format!("{e:#}").contains("FULL"), "{e:#}");
    // Rotated token: the old one no longer works after a rejoin.
    let t1 = b.token().unwrap();
    b.close(0);
    tokio::time::sleep(Duration::from_millis(300)).await;
    let (b2, _) = Client::connect(opts(&h, "b", Cred::Token(t1))).await.unwrap();
    assert_eq!(b2.pid(), b.pid());
    b2.close(0);
    tokio::time::sleep(Duration::from_millis(300)).await;
    let e = Client::connect(opts(&h, "b", Cred::Token(t1))).await.err().unwrap();
    assert!(format!("{e:#}").contains("BAD_TOKEN"), "{e:#}");
    // Bad world-host credential.
    let e = Client::connect(opts(&h, "wh", Cred::Host("nope".into()))).await.err().unwrap();
    assert!(format!("{e:#}").contains("BAD_TOKEN"), "{e:#}");
    h.shutdown().await;
}

#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn character_roundtrip_and_restart_keeps_world() {
    let dir = tmpdir("persist");
    let h = server(&dir).await;
    let (a, mut aev) = Client::connect(opts(&h, "a", Cred::Invite(invite(&h, 2)))).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();
    // Character upload + download.
    let rec = pb::CharacterRecord { schema: 1, name: "Lydia".into(), level: 12, gold: 345, ..Default::default() };
    a.upload_character(rec.clone(), 0).await.unwrap();
    assert!(matches!(wait_ev(&mut aev, |e| matches!(e, Ev::CharacterStored(_))).await, Some(Ev::CharacterStored(1))));
    a.send_control(pb::CharacterDownload {}.into()).await.unwrap();
    match wait_ev(&mut aev, |e| matches!(e, Ev::Character(_))).await {
        Some(Ev::Character(r)) => {
            assert_eq!(r.rev, 1);
            assert_eq!(r.name, "Lydia");
            assert_eq!(r.gold, 345);
        }
        other => panic!("{other:?}"),
    }
    // A stale base_rev is a conflict.
    a.upload_character(rec, 0).await.unwrap();
    assert!(matches!(wait_ev(&mut aev, |e| matches!(e, Ev::Notice(_))).await, Some(Ev::Notice(n)) if n.code == pb::NoticeCode::Conflict as i32));
    // Two deltas and a snapshot.
    a.send_world(pb::QuestStage { quest: None, stage: 10, delta_seq: 0 }.into()).await.unwrap();
    a.send_world(pb::GlobalVar { global: None, value: 3.0 }.into()).await.unwrap();
    tokio::time::sleep(Duration::from_millis(300)).await;
    let snap = vec![7u8; 100_000];
    let sha = coop_bot::sha256(&snap);
    a.send_control(pb::SnapshotUploadBegin { base_rev: 0, lease_epoch: a.epoch(), covers_delta_seq: 1, size: snap.len() as u64, sha: sha.to_vec(), game_time: None, net_ids: vec![] }.into())
        .await
        .unwrap();
    let ack = match wait_ev(&mut aev, |e| matches!(e, Ev::UploadAck(_))).await {
        Some(Ev::UploadAck(a)) => a,
        o => panic!("{o:?}"),
    };
    // Resumable: send the first half, then begin again and get next_offset = half.
    let half = 50_000;
    a.send_bulk(pb::BulkHeader { kind: 1, sha256: sha.to_vec(), size: snap.len() as u64, chunk_size: 0, upload_id: ack.upload_id, offset: 0, rev: 0 }, &snap[..half]).await.unwrap();
    tokio::time::sleep(Duration::from_millis(300)).await;
    a.send_control(pb::SnapshotUploadBegin { base_rev: 0, lease_epoch: a.epoch(), covers_delta_seq: 1, size: snap.len() as u64, sha: sha.to_vec(), game_time: None, net_ids: vec![] }.into())
        .await
        .unwrap();
    let ack2 = match wait_ev(&mut aev, |e| matches!(e, Ev::UploadAck(_))).await {
        Some(Ev::UploadAck(a)) => a,
        o => panic!("{o:?}"),
    };
    assert_eq!((ack2.upload_id, ack2.next_offset), (ack.upload_id, half as u64), "resume from the partial upload");
    a.send_bulk(pb::BulkHeader { kind: 1, sha256: sha.to_vec(), size: snap.len() as u64, chunk_size: 0, upload_id: ack.upload_id, offset: half as u64, rev: 0 }, &snap[half..]).await.unwrap();
    let c = match wait_ev(&mut aev, |e| matches!(e, Ev::Committed(_))).await {
        Some(Ev::Committed(c)) => c,
        o => panic!("{o:?}"),
    };
    assert_eq!(c.rev, 1);
    let tok = a.token().unwrap();
    drop(a);
    h.shutdown().await;

    // Restart on the same /data.
    let h2 = server(&dir).await;
    let w = h2.world("default").unwrap();
    let info = w.info_now();
    assert_eq!(info.snapshot_rev, 1);
    assert_eq!(info.delta_seq, 2);
    assert_eq!(info.lease_epoch, 1, "epoch persisted");
    let (a2, mut ev2) = Client::connect(opts(&h2, "a", Cred::Token(tok))).await.unwrap();
    match wait_ev(&mut ev2, |e| matches!(e, Ev::Grant(_))).await {
        Some(Ev::Grant(g)) => {
            assert_eq!(g.lease_epoch, 2, "epoch grows across restarts");
            assert!(g.load_snapshot_first);
            assert_eq!(g.last_delta_seq, 2);
        }
        o => panic!("{o:?}"),
    }
    tokio::time::sleep(Duration::from_millis(300)).await;
    {
        let s = a2.st.lock().unwrap();
        // Delta tail after the snapshot (covers 1) = delta 2 only.
        assert_eq!(s.deltas.keys().copied().collect::<Vec<_>>(), vec![2]);
        assert!(matches!(Msg::from_envelope(&s.deltas[&2]), Ok(Msg::GlobalVar(_))));
    }
    a2.send_control(pb::SnapshotRequest { have_rev: 0, have_sha: vec![], offset: 0 }.into()).await.unwrap();
    wait_ev(&mut ev2, |e| matches!(e, Ev::SnapshotDone)).await.unwrap();
    let got = a2.st.lock().unwrap().snapshot.clone().unwrap();
    assert_eq!(got.2, snap, "snapshot byte-equal after restart");
    h2.shutdown().await;
}

#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn world_host_preempts_and_crash_falls_back() {
    let dir = tmpdir("wh");
    let h = server(&dir).await;
    let (a, mut aev) = Client::connect(opts(&h, "a", Cred::Invite(invite(&h, 2)))).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();
    let (wh, mut wev) = Client::connect(opts(&h, "wh", Cred::Host(HOST_TOKEN.into()))).await.unwrap();
    assert!(wh.pid() >= 1_000_000);
    // The client authority is asked to hand over; it releases.
    let hb = match wait_ev(&mut aev, |e| matches!(e, Ev::HandoverBegin(_))).await {
        Some(Ev::HandoverBegin(h)) => h,
        o => panic!("{o:?}"),
    };
    assert_eq!(hb.reason, pb::HandoverReason::WorldHostOnline as i32);
    a.send_control(pb::AuthorityReleased { lease_epoch: hb.lease_epoch, final_delta_seq: 0, checkpoint_rev: 0 }.into()).await.unwrap();
    match wait_ev(&mut wev, |e| matches!(e, Ev::Grant(_))).await {
        Some(Ev::Grant(g)) => assert_eq!(g.lease_epoch, 2),
        o => panic!("{o:?}"),
    }
    // World-host crashes: the client gets the lease back within the idle timeout (+1 s).
    let t = std::time::Instant::now();
    wh.blackhole();
    let g = wait_ev_long(&mut aev, |e| matches!(e, Ev::Grant(_)), 8).await;
    assert!(matches!(g, Some(Ev::Grant(ref g)) if g.lease_epoch == 3), "{g:?}");
    assert!(t.elapsed() <= Duration::from_secs(6), "crash hand-over took {:?}", t.elapsed());
    h.shutdown().await;
}

async fn wait_ev_long(rx: &mut tokio::sync::mpsc::UnboundedReceiver<Ev>, pred: impl Fn(&Ev) -> bool, secs: u64) -> Option<Ev> {
    let dl = tokio::time::Instant::now() + Duration::from_secs(secs);
    loop {
        match tokio::time::timeout_at(dl, rx.recv()).await {
            Ok(Some(e)) if pred(&e) => return Some(e),
            Ok(Some(_)) => continue,
            _ => return None,
        }
    }
}

/// Deterministic regression test for the loot-race bug (`holders={auth} denied=3 taken=0`):
/// verifies BOTH the authority-wins-race path (server grants ContainerLease directly with empty
/// contents) AND the guest-wins-race path, plus sequential reopen after close (no item dup).
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn loot_race_authority_and_guest_winners() {
    use coop_bot::bot::{run_bot, BotCtx, BotSpec, Cmd, Rec, LOOT_CONTAINER};
    use std::collections::BTreeSet;
    use std::sync::{Arc, Mutex};

    async fn run_case(authority_first: bool) {
        let dir = tmpdir(if authority_first { "loot-auth" } else { "loot-guest" });
        let h = server(&dir).await;
        let tok = invite(&h, 4);
        let ctx = Arc::new(BotCtx {
            server: h.addr,
            fingerprint: h.fingerprint.clone(),
            world: "default".into(),
            compat: coop_bot::bot_compat_hash(),
        });
        let until = std::time::Instant::now() + Duration::from_secs(15);
        let spawn = |name: &str, score: u32| {
            let rec = Arc::new(Mutex::new(Rec { name: name.into(), ..Default::default() }));
            let (tx, rx) = tokio::sync::mpsc::unbounded_channel();
            let spec = BotSpec {
                name: name.into(),
                device_score: score,
                can_be_authority: true,
                cred: Cred::Invite(tok.clone()),
                impair: ImpairCfg::default(),
                snapshot_size: 4096,
                checkpoint_every_s: 0,
                world_host: false,
                token_file: None,
            };
            let task = tokio::spawn(run_bot(spec, ctx.clone(), rec.clone(), rx, until));
            (rec, tx, task)
        };
        let (auth_rec, auth_tx, auth_task) = spawn("auth", 400);
        tokio::time::sleep(Duration::from_millis(400)).await;
        let (guest_rec, guest_tx, guest_task) = spawn("guest", 300);
        // Wait until both bots are connected and auth holds the lease.
        for _ in 0..40 {
            let a_ok = auth_rec.lock().unwrap().clients.last().map(|c| {
                let s = c.lock().unwrap();
                s.authority == s.player_id && s.player_id != 0
            }).unwrap_or(false);
            let g_ok = guest_rec.lock().unwrap().pid != 0;
            if a_ok && g_ok {
                break;
            }
            tokio::time::sleep(Duration::from_millis(50)).await;
        }
        let auth_pid = auth_rec.lock().unwrap().pid;
        let guest_pid = guest_rec.lock().unwrap().pid;
        assert!(auth_pid != 0 && guest_pid != 0 && auth_pid != guest_pid);
        let expected_winner = if authority_first { auth_pid } else { guest_pid };

        // Deterministic ordering: winner sends OpenContainer first, loser 80 ms later while lease is held.
        if authority_first {
            auth_tx.send(Cmd::OpenContainer).unwrap();
            tokio::time::sleep(Duration::from_millis(80)).await;
            guest_tx.send(Cmd::OpenContainer).unwrap();
        } else {
            guest_tx.send(Cmd::OpenContainer).unwrap();
            tokio::time::sleep(Duration::from_millis(80)).await;
            auth_tx.send(Cmd::OpenContainer).unwrap();
        }
        // Let the delta land and the 1.5 s hold + ContainerClose finish.
        tokio::time::sleep(Duration::from_millis(2200)).await;

        let inspect = || {
            let mut holders = BTreeSet::new();
            let mut denied = 0usize;
            let mut taken: BTreeSet<(u64, u32)> = BTreeSet::new();
            for rec in [&auth_rec, &guest_rec] {
                let r = rec.lock().unwrap();
                for c in &r.clients {
                    let s = c.lock().unwrap();
                    for l in &s.leases {
                        if l.container.as_ref().map(|f| f.form_id) == Some(LOOT_CONTAINER) {
                            if l.granted {
                                holders.insert(l.holder);
                            } else {
                                denied += 1;
                            }
                        }
                    }
                    for (seq, env) in &s.deltas {
                        if let Ok(Msg::ContainerDelta(d)) = Msg::from_envelope(env) {
                            if d.container.as_ref().map(|f| f.form_id) == Some(LOOT_CONTAINER) {
                                taken.insert((*seq, d.by_player));
                            }
                        }
                    }
                }
            }
            (holders, denied, taken)
        };

        let (holders, denied, taken) = inspect();
        assert_eq!(holders, BTreeSet::from([expected_winner]), "case authority_first={authority_first}: wrong holders");
        assert_eq!(denied, 1, "case authority_first={authority_first}: loser must be denied");
        assert_eq!(taken.len(), 1, "case authority_first={authority_first}: expected exactly 1 ContainerDelta, got {taken:?}");
        let (_, by_player) = *taken.iter().next().unwrap();
        assert_eq!(by_player, expected_winner, "case authority_first={authority_first}: ContainerDelta.by_player must match winner");

        // Sequential reopen after ContainerClose: must NOT duplicate the item.
        if authority_first {
            guest_tx.send(Cmd::OpenContainer).unwrap();
        } else {
            auth_tx.send(Cmd::OpenContainer).unwrap();
        }
        tokio::time::sleep(Duration::from_millis(400)).await;
        let (_, _, taken_after) = inspect();
        assert_eq!(taken_after.len(), 1, "case authority_first={authority_first}: sequential reopen must not duplicate item");

        auth_task.abort();
        guest_task.abort();
        h.shutdown().await;
    }

    run_case(true).await;
    run_case(false).await;
}

/// Verify loopback admin HTTP API, bearer auth, Prometheus /metrics and world-host visibility.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn admin_api_and_metrics() {
    use coop_server::admin::http;

    let dir = tmpdir("admin");
    let admin_tok = "admin-test-secret-0123456789abcdef0123456789";
    std::fs::write(dir.join("admin_token"), admin_tok).unwrap();
    let mut c = cfg(&dir);
    c.admin_token_file = Some(dir.join("admin_token"));
    let h = start(c).await.expect("server start");
    let addr = h.admin_addr.to_string();

    let (st, body) = http(&addr, "GET", "/healthz", None, None).await.unwrap();
    assert_eq!((st, body.as_str()), (200, "ok\n"));
    let (st, body) = http(&addr, "GET", "/readyz", None, None).await.unwrap();
    assert_eq!((st, body.as_str()), (200, "ready\n"));
    let (st, body) = http(&addr, "GET", "/metrics", None, None).await.unwrap();
    assert_eq!(st, 200);
    assert!(body.contains("se64coop_worlds_total 1"), "{body}");
    assert!(body.contains("se64coop_relay_latency_us_bucket"), "{body}");

    // Protected routes reject missing / wrong bearer token.
    let (st, _) = http(&addr, "GET", "/worlds", None, None).await.unwrap();
    assert_eq!(st, 401);
    let (st, _) = http(&addr, "GET", "/worlds", Some("wrong-token"), None).await.unwrap();
    assert_eq!(st, 401);

    // Protected routes succeed with valid bearer token.
    let (st, body) = http(&addr, "GET", "/worlds", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200);
    let ws: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(ws[0]["name"], "default");
    assert_eq!(ws[0]["state"], "DORMANT");

    let (st, body) = http(&addr, "POST", "/invite", Some(admin_tok), Some(r#"{"uses":2,"ttl_s":3600}"#)).await.unwrap();
    assert_eq!(st, 200);
    let inv: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert!(inv["uri"].as_str().unwrap().starts_with("se64coop://"));

    // Connect a world-host and verify it shows up as authority + active in admin JSON and metrics.
    let (wh, mut wev) = Client::connect(opts(&h, "wh-1", Cred::Host(HOST_TOKEN.into()))).await.unwrap();
    assert!(wait_ev(&mut wev, |e| matches!(e, Ev::Grant(_))).await.is_some());
    let (st, body) = http(&addr, "GET", "/worlds/default", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200);
    let wd: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(wd["state"], "ACTIVE");
    assert_eq!(wd["authority"], 1_000_000);
    assert_eq!(wd["online"][0]["world_host"], true);

    let (st, mbody) = http(&addr, "GET", "/metrics", None, None).await.unwrap();
    assert_eq!(st, 200);
    assert!(mbody.contains("se64coop_members_online 1"), "{mbody}");

    drop(wh);
    h.shutdown().await;
}

/// Offline ItemGrant queue:
/// - Grant while target player is offline (both from authority and admin API) + idempotent dedup
/// - Survives server restart (`/data/worlds/default/pending_grants/<pid>.bin`)
/// - Delivered automatically on rejoin
/// - Unacked grants redeliver on reconnect; acked grants are removed and never duplicated
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn offline_item_grant_queue_survives_restart_dedup_and_redelivery() {
    use coop_server::admin::http;

    let dir = tmpdir("grants");
    let admin_tok = "admin-grants-secret-0123456789abcdef0123456789";
    std::fs::write(dir.join("admin_token"), admin_tok).unwrap();
    let mut c = cfg(&dir);
    c.admin_token_file = Some(dir.join("admin_token"));
    let h = start(c.clone()).await.unwrap();
    let tok = invite(&h, 8);

    // Player A (authority) and Player B register; then B goes offline.
    let (a, mut aev) = Client::connect(opts(&h, "alice", Cred::Invite(tok.clone()))).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();
    let (b, _bev) = Client::connect(opts(&h, "bob", Cred::Invite(tok.clone()))).await.unwrap();
    let bob_pid = b.pid();
    let bob_tok1 = b.token().unwrap();
    let alice_tok = a.token().unwrap();
    b.close(0);
    drop(b);
    tokio::time::sleep(Duration::from_millis(300)).await;

    // Authority A grants an item to offline Bob twice with the same client_grant_key (must deduplicate!).
    let grant_msg = pb::ItemGrant {
        grant_id: 0,
        target_player_id: bob_pid,
        item: Some(pb::FormRef { form_id: 0x39644, plugin_index: 0 }),
        count: 1,
        extra: vec![1, 2, 3],
        source: pb::GrantSource::GrantQuestStage as i32,
        quest: Some(pb::FormRef { form_id: 0x3372b, plugin_index: 0 }),
        client_grant_key: 12345,
    };
    a.send_world(grant_msg.clone().into()).await.unwrap();
    a.send_world(grant_msg.clone().into()).await.unwrap();
    tokio::time::sleep(Duration::from_millis(250)).await;

    // Admin API posts a second grant for offline Bob.
    let addr = h.admin_addr.to_string();
    let (st, body) = http(
        &addr,
        "POST",
        "/worlds/default/grants",
        Some(admin_tok),
        Some(&serde_json::json!({"player_id": bob_pid, "form_id": 0xf, "count": 250, "client_grant_key": 99999}).to_string()),
    )
    .await
    .unwrap();
    assert_eq!(st, 200, "{body}");
    let gj: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(gj["grant_id"], 2);
    assert_eq!(gj["delivered_now"], false);

    // Verify durable file exists on disk and GET /worlds/default/grants shows both grants.
    assert!(dir.join("worlds/default/pending_grants").join(format!("{bob_pid}.bin")).exists());
    let (st, list_body) = http(&addr, "GET", "/worlds/default/grants", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200);
    let lg: serde_json::Value = serde_json::from_str(&list_body).unwrap();
    assert_eq!(lg[bob_pid.to_string()].as_array().unwrap().len(), 2);

    // Restart the server!
    drop(a);
    h.shutdown().await;
    let h2 = start(c).await.unwrap();

    // Bob rejoins -> automatically receives grants 1 and 2.
    let (b2, mut bev2) = Client::connect(opts(&h2, "bob", Cred::Token(bob_tok1))).await.unwrap();
    let bob_tok2 = b2.token().unwrap();
    let mut got = Vec::new();
    for _ in 0..2 {
        let Some(Ev::ItemGrant(g)) = wait_ev(&mut bev2, |e| matches!(e, Ev::ItemGrant(_))).await else {
            panic!("expected pending ItemGrant after restart");
        };
        got.push(g);
    }
    assert_eq!(got.iter().map(|g| g.grant_id).collect::<Vec<_>>(), vec![1, 2]);
    assert_eq!(got[0].item.unwrap().form_id, 0x39644);
    assert_eq!(got[1].count, 250);

    // Bob acks ONLY grant 1, leaves grant 2 unacked, and disconnects.
    b2.send_world(pb::ItemGrantAck { grant_id: 1 }.into()).await.unwrap();
    tokio::time::sleep(Duration::from_millis(200)).await;
    b2.close(0);
    drop(b2);
    tokio::time::sleep(Duration::from_millis(250)).await;

    // Bob rejoins -> ONLY unacked grant 2 is redelivered (grant 1 is gone).
    let (b3, mut bev3) = Client::connect(opts(&h2, "bob", Cred::Token(bob_tok2))).await.unwrap();
    let bob_tok3 = b3.token().unwrap();
    let Some(Ev::ItemGrant(g_redeliv)) = wait_ev(&mut bev3, |e| matches!(e, Ev::ItemGrant(_))).await else {
        panic!("expected unacked grant 2 redelivery");
    };
    assert_eq!(g_redeliv.grant_id, 2);
    tokio::time::sleep(Duration::from_millis(200)).await;
    assert_eq!(b3.st.lock().unwrap().grants_received.len(), 1, "grant 1 must not be redelivered");

    // Bob sends ItemGrantAck(2) twice (duplicate ack is harmless) and rejoins -> 0 grants delivered.
    b3.send_world(pb::ItemGrantAck { grant_id: 2 }.into()).await.unwrap();
    b3.send_world(pb::ItemGrantAck { grant_id: 2 }.into()).await.unwrap();
    tokio::time::sleep(Duration::from_millis(200)).await;
    b3.close(0);
    drop(b3);
    tokio::time::sleep(Duration::from_millis(250)).await;

    let (b4, _bev4) = Client::connect(opts(&h2, "bob", Cred::Token(bob_tok3))).await.unwrap();
    tokio::time::sleep(Duration::from_millis(300)).await;
    assert_eq!(b4.st.lock().unwrap().grants_received.len(), 0, "0 duplicates after ack");

    // Re-sending already-acked client_grant_key=12345 from authority is idempotently ignored.
    let (a2, mut aev2) = Client::connect(opts(&h2, "alice", Cred::Token(alice_tok))).await.unwrap();
    let _ = wait_ev(&mut aev2, |e| matches!(e, Ev::Grant(_))).await;
    if a2.is_authority() {
        a2.send_world(grant_msg.into()).await.unwrap();
    } else {
        b4.send_world(grant_msg.into()).await.unwrap();
    }
    tokio::time::sleep(Duration::from_millis(250)).await;
    assert_eq!(b4.st.lock().unwrap().grants_received.len(), 0, "already-acked key must not redeliver");

    drop(a2);
    drop(b4);
    h2.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// World `/backup` and `/rollback` Admin API:
/// - Create backup with SHA-256 manifest, list backups
/// - Mutate world state (deltas, character rev, pending grants)
/// - Rollback refused while unlocked (409)
/// - Lock world -> corrupted backup refused (422) without touching live state
/// - Valid backup restores exact snapshots + deltas + characters + pending grants and bumps epoch!
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn backup_and_rollback_admin_api() {
    use coop_server::admin::http;

    let dir = tmpdir("backup");
    let admin_tok = "admin-backup-secret-0123456789abcdef0123456789";
    std::fs::write(dir.join("admin_token"), admin_tok).unwrap();
    let mut c = cfg(&dir);
    c.admin_token_file = Some(dir.join("admin_token"));
    c.keep_backups = 3;
    let h = start(c).await.unwrap();
    let addr = h.admin_addr.to_string();

    // Populate initial world state: delta 1, snapshot rev 1, character rev 1, 1 offline grant.
    let (a, mut aev) = Client::connect(opts(&h, "alice", Cred::Invite(invite(&h, 4)))).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();
    let alice_tok = a.token().unwrap();

    a.send_world(pb::QuestStage { quest: Some(pb::FormRef { form_id: 0x3372b, plugin_index: 0 }), stage: 10, delta_seq: 0 }.into())
        .await
        .unwrap();
    tokio::time::sleep(Duration::from_millis(200)).await;

    let snap1 = vec![0x11u8; 16 * 1024];
    let sha1 = coop_bot::sha256(&snap1);
    a.send_control(
        pb::SnapshotUploadBegin {
            base_rev: 0,
            lease_epoch: a.epoch(),
            covers_delta_seq: 1,
            size: snap1.len() as u64,
            sha: sha1.to_vec(),
            game_time: None,
            net_ids: vec![],
        }
        .into(),
    )
    .await
    .unwrap();
    let Some(Ev::UploadAck(ack)) = wait_ev(&mut aev, |e| matches!(e, Ev::UploadAck(_))).await else { panic!() };
    a.send_bulk(
        pb::BulkHeader { kind: 1, sha256: sha1.to_vec(), size: snap1.len() as u64, chunk_size: 0, upload_id: ack.upload_id, offset: 0, rev: 0 },
        &snap1,
    )
    .await
    .unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Committed(_))).await.unwrap();

    let rec1 = pb::CharacterRecord { schema: 1, name: "Lydia".into(), level: 5, gold: 100, ..Default::default() };
    a.upload_character(rec1, 0).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::CharacterStored(1))).await.unwrap();

    // Enqueue 1 pending grant for player 99.
    let (st, _) = http(
        &addr,
        "POST",
        "/worlds/default/grants",
        Some(admin_tok),
        Some(r#"{"player_id":99,"form_id":15,"count":50}"#),
    )
    .await
    .unwrap();
    assert_eq!(st, 200);

    // Create backup!
    let (st, body) = http(&addr, "POST", "/worlds/default/backup", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200, "{body}");
    let bk: serde_json::Value = serde_json::from_str(&body).unwrap();
    let backup_id = bk["backup_id"].as_str().unwrap().to_string();
    assert_eq!(bk["sha256"].as_str().unwrap().len(), 64);
    assert!(bk["bytes"].as_u64().unwrap() >= snap1.len() as u64);

    // List backups -> contains backup_id.
    let (st, body) = http(&addr, "GET", "/worlds/default/backups", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200);
    let list: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(list.as_array().unwrap().len(), 1);
    assert_eq!(list[0]["backup_id"], backup_id);

    // Mutate world state after backup: delta 2, character rev 2, extra pending grant.
    a.send_world(pb::GlobalVar { global: Some(pb::FormRef { form_id: 0x38, plugin_index: 0 }), value: 9.0 }.into())
        .await
        .unwrap();
    let rec2 = pb::CharacterRecord { schema: 1, name: "Lydia".into(), level: 9, gold: 9999, ..Default::default() };
    a.upload_character(rec2, 1).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::CharacterStored(2))).await.unwrap();
    let (st, _) = http(
        &addr,
        "POST",
        "/worlds/default/grants",
        Some(admin_tok),
        Some(r#"{"player_id":99,"form_id":15,"count":777}"#),
    )
    .await
    .unwrap();
    assert_eq!(st, 200);
    tokio::time::sleep(Duration::from_millis(150)).await;
    assert_eq!(h.world("default").unwrap().info_now().delta_seq, 2);

    // Rollback while UNLOCKED must be REFUSED (409 Conflict)!
    let rb_body = serde_json::json!({"backup_id": backup_id}).to_string();
    let (st, _) = http(&addr, "POST", "/worlds/default/rollback", Some(admin_tok), Some(&rb_body)).await.unwrap();
    assert_eq!(st, 409, "rollback must be refused when world is unlocked");

    // Lock world for maintenance (kicks online members).
    let (st, _) = http(&addr, "POST", "/lock", Some(admin_tok), Some(r#"{"locked":true}"#)).await.unwrap();
    assert_eq!(st, 200);
    tokio::time::sleep(Duration::from_millis(300)).await;
    drop(a);

    // Create a corrupted backup copy -> rollback must refuse (422) without touching live files!
    let bad_id = format!("{backup_id}_tampered");
    let src_bk = dir.join("worlds/default/backups").join(&backup_id);
    let bad_bk = dir.join("worlds/default/backups").join(&bad_id);
    std::fs::create_dir_all(bad_bk.join("snapshots")).unwrap();
    let mut bad_manifest: serde_json::Value =
        serde_json::from_slice(&std::fs::read(src_bk.join("manifest.json")).unwrap()).unwrap();
    bad_manifest["backup_id"] = serde_json::Value::String(bad_id.clone());
    std::fs::write(bad_bk.join("manifest.json"), serde_json::to_vec_pretty(&bad_manifest).unwrap()).unwrap();
    std::fs::copy(src_bk.join("world.json"), bad_bk.join("world.json")).unwrap();
    std::fs::write(bad_bk.join("snapshots/1.ess.zst"), vec![0xffu8; snap1.len()]).unwrap();

    let (st, _) = http(
        &addr,
        "POST",
        "/worlds/default/rollback",
        Some(admin_tok),
        Some(&serde_json::json!({"backup_id": bad_id}).to_string()),
    )
    .await
    .unwrap();
    assert_eq!(st, 422, "corrupted backup must be refused");
    assert_eq!(h.world("default").unwrap().info_now().delta_seq, 2, "live state must be untouched after failed rollback");
    let _ = std::fs::remove_dir_all(&bad_bk);

    // Valid rollback succeeds and bumps world epoch!
    let pre_epoch = h.world("default").unwrap().info_now().lease_epoch;
    let (st, body) = http(&addr, "POST", "/worlds/default/rollback", Some(admin_tok), Some(&rb_body)).await.unwrap();
    assert_eq!(st, 200, "{body}");
    let rb: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(rb["ok"], true);
    assert_eq!(rb["backup_id"], backup_id);
    let new_epoch = rb["new_epoch"].as_u64().unwrap();
    assert!(new_epoch > pre_epoch, "epoch must bump on rollback ({new_epoch} <= {pre_epoch})");

    // Verify restored live state: delta_seq == 1, snapshot_rev == 1, pending grants == 1.
    let info = h.world("default").unwrap().info_now();
    assert_eq!(info.delta_seq, 1);
    assert_eq!(info.snapshot_rev, 1);
    let (st, gbody) = http(&addr, "GET", "/worlds/default/grants", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200);
    let gj: serde_json::Value = serde_json::from_str(&gbody).unwrap();
    assert_eq!(gj["99"].as_array().unwrap().len(), 1);
    assert_eq!(gj["99"][0]["count"], 50);

    // Unlock and reconnect Alice -> verify restored character rev 1 (gold == 100) and bumped lease epoch!
    let (st, _) = http(&addr, "POST", "/lock", Some(admin_tok), Some(r#"{"locked":false}"#)).await.unwrap();
    assert_eq!(st, 200);
    let (a2, mut aev2) = Client::connect(opts(&h, "alice", Cred::Token(alice_tok))).await.unwrap();
    let Some(Ev::Grant(g)) = wait_ev(&mut aev2, |e| matches!(e, Ev::Grant(_))).await else { panic!() };
    assert_eq!(g.lease_epoch, new_epoch + 1);
    a2.send_control(pb::CharacterDownload {}.into()).await.unwrap();
    let Some(Ev::Character(r)) = wait_ev(&mut aev2, |e| matches!(e, Ev::Character(_))).await else { panic!() };
    assert_eq!(r.rev, 1);
    assert_eq!(r.gold, 100);

    drop(a2);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

async fn upload_snapshot_blob(
    client: &Client,
    ev: &mut tokio::sync::mpsc::UnboundedReceiver<Ev>,
    base_rev: u64,
    covers_delta_seq: u64,
    blob: &[u8],
) -> Ev {
    let sha = coop_bot::sha256(blob);
    client
        .send_control(
            pb::SnapshotUploadBegin {
                base_rev,
                lease_epoch: client.epoch(),
                covers_delta_seq,
                size: blob.len() as u64,
                sha: sha.to_vec(),
                game_time: None,
                net_ids: vec![],
            }
            .into(),
        )
        .await
        .unwrap();
    let Some(Ev::UploadAck(ack)) = wait_ev(ev, |e| matches!(e, Ev::UploadAck(_))).await else {
        panic!("expected SnapshotUploadAck");
    };
    client
        .send_bulk(
            pb::BulkHeader {
                kind: pb::BulkKind::Snapshot as i32,
                sha256: sha.to_vec(),
                size: blob.len() as u64,
                chunk_size: 0,
                upload_id: ack.upload_id,
                offset: 0,
                rev: 0,
            },
            blob,
        )
        .await
        .unwrap();
    wait_ev(ev, |e| matches!(e, Ev::Committed(_) | Ev::Notice(_)))
        .await
        .expect("expected SnapshotCommitted or UploadFailed Notice")
}

/// Smart fail-closed `.ess` snapshot validation & `GET /worlds/{name}/snapshot-info`:
/// - Before any snapshot: 404.
/// - Default `strict_ess_snapshots = false`: synthetic non-ESS blob commits cleanly (`is_ess: false`).
/// - Valid LZ4-compressed `TESV_SAVEGAME` commits cleanly and `snapshot-info` returns full metadata.
/// - Corrupted LZ4 `TESV_SAVEGAME` and truncated `TESV_SAVEGAME` are REJECTED without overwriting
///   the prior good snapshot!
/// - After server restart, `snapshot-info` still reports exact `is_ess: true` metadata.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn ess_snapshot_validation_and_admin_snapshot_info() {
    use coop_server::admin::http;

    let dir = tmpdir("ess-snap");
    let admin_tok = "admin-ess-secret-0123456789abcdef0123456789";
    std::fs::write(dir.join("admin_token"), admin_tok).unwrap();
    let mut c = cfg(&dir);
    c.admin_token_file = Some(dir.join("admin_token"));
    assert!(!c.strict_ess_snapshots, "strict_ess_snapshots must default to false");
    let h = start(c.clone()).await.unwrap();
    let addr = h.admin_addr.to_string();

    // No snapshot committed yet -> 404.
    let (st, _) = http(&addr, "GET", "/worlds/default/snapshot-info", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 404);
    // Auth required.
    let (st, _) = http(&addr, "GET", "/worlds/default/snapshot-info", None, None).await.unwrap();
    assert_eq!(st, 401);

    let (a, mut aev) = Client::connect(opts(&h, "alice", Cred::Invite(invite(&h, 4)))).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();

    // 1. Synthetic non-ESS blob passes when strict_ess_snapshots = false.
    let synth = vec![0x42u8; 8192];
    let synth_sha = hex::encode(coop_bot::sha256(&synth));
    match upload_snapshot_blob(&a, &mut aev, 0, 0, &synth).await {
        Ev::Committed(cm) => assert_eq!(cm.rev, 1),
        other => panic!("expected synthetic snapshot commit, got {other:?}"),
    }
    let (st, body) = http(&addr, "GET", "/worlds/default/snapshot-info", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200, "{body}");
    let j: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(j["rev"], 1);
    assert_eq!(j["size"], synth.len() as u64);
    assert_eq!(j["sha256"], synth_sha);
    assert_eq!(j["is_ess"], false);

    // 2. Valid LZ4-compressed TESV_SAVEGAME commits cleanly and exposes full metadata!
    let mut spec = coop_ess::fixture::SyntheticEssSpec::default();
    spec.player_name = "Odin".into();
    spec.player_level = 14;
    spec.player_location = "Dragonsreach".into();
    spec.game_hour = 18.25;
    spec.time_scale = 20.0;
    let ess_bytes = coop_ess::fixture::build_synthetic_ess(&spec);
    let parsed = coop_ess::parse_ess(&ess_bytes).unwrap();
    let expected_compat = hex::encode(parsed.plugin_compat_hash);
    let ess_sha = hex::encode(coop_bot::sha256(&ess_bytes));

    match upload_snapshot_blob(&a, &mut aev, 1, 0, &ess_bytes).await {
        Ev::Committed(cm) => assert_eq!(cm.rev, 2),
        other => panic!("expected valid .ess commit, got {other:?}"),
    }
    let (st, body) = http(&addr, "GET", "/worlds/default/snapshot-info", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200, "{body}");
    let j: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(j["rev"], 2);
    assert_eq!(j["size"], ess_bytes.len() as u64);
    assert_eq!(j["sha256"], ess_sha);
    assert_eq!(j["is_ess"], true);
    assert_eq!(j["player_name"], "Odin");
    assert_eq!(j["player_level"], 14);
    assert_eq!(j["player_location"], "Dragonsreach");
    assert_eq!(j["game_hour"], 18.25);
    assert_eq!(j["timescale"], 20.0);
    assert_eq!(j["form_version"], 78);
    assert_eq!(j["plugin_count"], spec.plugins.len());
    assert_eq!(j["esl_count"], spec.light_plugins.len());
    assert_eq!(j["plugin_compat_hash"], expected_compat);
    assert_eq!(j["decompressed_bytes"], parsed.decompressed_body_size);
    assert_eq!(j["coop_ready"], true);

    // 3. Corrupted LZ4 TESV_SAVEGAME (valid magic + corrupted LZ4 body) is REJECTED, prior rev 2 intact!
    let mut corrupt_ess = ess_bytes.clone();
    let len = corrupt_ess.len();
    for b in &mut corrupt_ess[len.saturating_sub(64)..] {
        *b ^= 0xFF;
    }
    match upload_snapshot_blob(&a, &mut aev, 2, 0, &corrupt_ess).await {
        Ev::Notice(n) => {
            assert_eq!(n.code, pb::NoticeCode::UploadFailed as i32, "{n:?}");
            assert!(n.detail.contains("TESV_SAVEGAME"), "unexpected detail: {}", n.detail);
        }
        other => panic!("corrupted .ess must be rejected, got {other:?}"),
    }
    // 4. Truncated TESV_SAVEGAME is REJECTED too!
    let trunc_ess = &ess_bytes[..64];
    match upload_snapshot_blob(&a, &mut aev, 2, 0, trunc_ess).await {
        Ev::Notice(n) => assert_eq!(n.code, pb::NoticeCode::UploadFailed as i32, "{n:?}"),
        other => panic!("truncated .ess must be rejected, got {other:?}"),
    }

    // Prior committed snapshot rev 2 must remain 100% intact!
    let info = h.world("default").unwrap().info_now();
    assert_eq!(info.snapshot_rev, 2);
    assert_eq!(hex::encode(&info.snapshot_sha), ess_sha);
    let (st, body) = http(&addr, "GET", "/worlds/default/snapshot-info", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200);
    let j2: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(j2, j);

    // Verify metrics recorded 1 verified and 2 rejected ESS snapshots.
    let (st, mbody) = http(&addr, "GET", "/metrics", None, None).await.unwrap();
    assert_eq!(st, 200);
    assert!(mbody.contains("se64coop_ess_snapshots_verified 1"), "{mbody}");
    assert!(mbody.contains("se64coop_ess_snapshots_rejected 2"), "{mbody}");

    // Restart server and verify snapshot-info still reports rev 2 accurately (including on-demand parse if uncached).
    drop(a);
    h.shutdown().await;
    let h2 = start(c).await.unwrap();
    let (st, body) = http(&h2.admin_addr.to_string(), "GET", "/worlds/default/snapshot-info", Some(admin_tok), None)
        .await
        .unwrap();
    assert_eq!(st, 200, "{body}");
    assert_eq!(serde_json::from_str::<serde_json::Value>(&body).unwrap(), j);
    h2.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// With `strict_ess_snapshots = true`, non-`TESV_SAVEGAME` synthetic blobs are REJECTED while
/// valid `TESV_SAVEGAME` snapshots commit cleanly.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn strict_ess_snapshots_rejects_synthetic_and_accepts_valid_ess() {
    use coop_server::admin::http;

    let dir = tmpdir("strict-ess");
    let admin_tok = "admin-strict-secret-0123456789abcdef0123456789";
    std::fs::write(dir.join("admin_token"), admin_tok).unwrap();
    let mut c = cfg(&dir);
    c.admin_token_file = Some(dir.join("admin_token"));
    c.strict_ess_snapshots = true;
    let h = start(c).await.unwrap();
    let addr = h.admin_addr.to_string();

    let (a, mut aev) = Client::connect(opts(&h, "alice", Cred::Invite(invite(&h, 2)))).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();

    // Non-ESS synthetic blob must be REJECTED!
    let synth = vec![0x99u8; 4096];
    match upload_snapshot_blob(&a, &mut aev, 0, 0, &synth).await {
        Ev::Notice(n) => {
            assert_eq!(n.code, pb::NoticeCode::UploadFailed as i32, "{n:?}");
            assert!(n.detail.contains("strict_ess_snapshots"), "unexpected detail: {}", n.detail);
        }
        other => panic!("synthetic blob must be rejected under strict_ess_snapshots, got {other:?}"),
    }
    assert_eq!(h.world("default").unwrap().info_now().snapshot_rev, 0);
    let (st, _) = http(&addr, "GET", "/worlds/default/snapshot-info", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 404);

    // Valid LZ4 TESV_SAVEGAME commits cleanly!
    let spec = coop_ess::fixture::SyntheticEssSpec::default();
    let ess_bytes = coop_ess::fixture::build_synthetic_ess(&spec);
    match upload_snapshot_blob(&a, &mut aev, 0, 0, &ess_bytes).await {
        Ev::Committed(cm) => assert_eq!(cm.rev, 1),
        other => panic!("expected valid .ess commit, got {other:?}"),
    }
    let (st, body) = http(&addr, "GET", "/worlds/default/snapshot-info", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200, "{body}");
    let j: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(j["rev"], 1);
    assert_eq!(j["is_ess"], true);
    assert_eq!(j["player_location"], "Riverwood");
    assert_eq!(j["coop_ready"], true);

    drop(a);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Hardened `CharacterRecord` validation on `coop-server` including proto3 fields 20..26:
/// - `coop_ess::extract_character_record` uploads & downloads byte-for-byte with fields 20..26 intact.
/// - Oversized `player_ref_changeform` (> 512 KiB), oversized `player_base_changeform` (> 64 KiB),
///   malformed `plugin_compat_hash` length, and mismatched mod-list `plugin_compat_hash` are rejected cleanly.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn character_upload_fields_20_26_roundtrip_and_validation() {
    let dir = tmpdir("char-ess");
    let h = server(&dir).await;

    // Extract a real CharacterRecord with fields 20..26 from a synthetic LZ4 .ess.
    let spec = coop_ess::fixture::SyntheticEssSpec::default();
    let ess_bytes = coop_ess::fixture::build_synthetic_ess(&spec);
    let parsed = coop_ess::parse_ess(&ess_bytes).unwrap();
    let extracted = coop_ess::extract_character_record(&parsed).unwrap();
    assert_eq!(extracted.location_name, "Riverwood");
    assert_eq!(extracted.race_editor_id, "NordRace");
    assert_eq!(extracted.plugin_compat_hash.len(), 32);
    assert_eq!(extracted.player_ref_changeform.len(), 256);
    assert_eq!(extracted.player_base_changeform.len(), 64);

    // Connect Alice with matching world compat hash for this plugin list.
    let mut o = opts(&h, "alice", Cred::Invite(invite(&h, 2)));
    o.compat = parsed.plugin_compat_hash;
    let (a, mut aev) = Client::connect(o).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();

    a.upload_character(extracted.clone(), 0).await.unwrap();
    assert!(matches!(
        wait_ev(&mut aev, |e| matches!(e, Ev::CharacterStored(_))).await,
        Some(Ev::CharacterStored(1))
    ));
    a.send_control(pb::CharacterDownload {}.into()).await.unwrap();
    match wait_ev(&mut aev, |e| matches!(e, Ev::Character(_))).await {
        Some(Ev::Character(r)) => {
            assert_eq!(r.rev, 1);
            assert_eq!(r.location_name, extracted.location_name);
            assert_eq!(r.race_editor_id, extracted.race_editor_id);
            assert_eq!(r.plugin_compat_hash, extracted.plugin_compat_hash);
            assert_eq!(r.player_ref_changeform, extracted.player_ref_changeform);
            assert_eq!(r.player_base_changeform, extracted.player_base_changeform);
            assert_eq!(r.player_ref_change_flags, extracted.player_ref_change_flags);
            assert_eq!(r.player_base_change_flags, extracted.player_base_change_flags);
        }
        other => panic!("expected Character download, got {other:?}"),
    }

    // Oversized player_ref_changeform (> 512 KiB, still < 1 MiB bulk limit) must be REJECTED.
    let mut bad_ref = extracted.clone();
    bad_ref.player_ref_changeform = vec![0xAA; coop_proto::validate::MAX_PLAYER_REF_CHANGEFORM + 1];
    a.upload_character(bad_ref, 1).await.unwrap();
    match wait_ev(&mut aev, |e| matches!(e, Ev::Notice(_))).await {
        Some(Ev::Notice(n)) => assert_eq!(n.code, pb::NoticeCode::RejectedMessage as i32, "{n:?}"),
        other => panic!("oversized player_ref_changeform must be rejected, got {other:?}"),
    }

    // Oversized player_base_changeform (> 64 KiB) must be REJECTED.
    let mut bad_base = extracted.clone();
    bad_base.player_base_changeform = vec![0xBB; coop_proto::validate::MAX_PLAYER_BASE_CHANGEFORM + 1];
    a.upload_character(bad_base, 1).await.unwrap();
    match wait_ev(&mut aev, |e| matches!(e, Ev::Notice(_))).await {
        Some(Ev::Notice(n)) => assert_eq!(n.code, pb::NoticeCode::RejectedMessage as i32, "{n:?}"),
        other => panic!("oversized player_base_changeform must be rejected, got {other:?}"),
    }

    // Malformed plugin_compat_hash (16 bytes instead of 32) must be REJECTED.
    let mut bad_hash = extracted.clone();
    bad_hash.plugin_compat_hash = vec![0x11; 16];
    a.upload_character(bad_hash, 1).await.unwrap();
    match wait_ev(&mut aev, |e| matches!(e, Ev::Notice(_))).await {
        Some(Ev::Notice(n)) => assert_eq!(n.code, pb::NoticeCode::RejectedMessage as i32, "{n:?}"),
        other => panic!("malformed plugin_compat_hash must be rejected, got {other:?}"),
    }

    // Mismatched non-zero 32-byte plugin_compat_hash must be REJECTED (fail-closed mod-list check).
    let mut wrong_mod_hash = extracted.clone();
    wrong_mod_hash.plugin_compat_hash = vec![0xAB; 32];
    a.upload_character(wrong_mod_hash, 1).await.unwrap();
    match wait_ev(&mut aev, |e| matches!(e, Ev::Notice(_))).await {
        Some(Ev::Notice(n)) => {
            assert_eq!(n.code, pb::NoticeCode::RejectedMessage as i32, "{n:?}");
            assert!(n.detail.contains("plugin_compat_hash"), "unexpected detail: {}", n.detail);
        }
        other => panic!("mismatched plugin_compat_hash must be rejected, got {other:?}"),
    }

    // Stored revision must remain untouched at rev 1.
    assert_eq!(h.world("default").unwrap().store.char_current(a.pid()), Some(1));

    drop(a);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Fixed-character-per-world binding invariant (COOP-PLAN §0 Decision 10 & §6.6):
/// - First CharacterUpload binds and locks identity (`name` + `race_editor_id` + `sex`).
/// - Same-character progression update (level, gold, changeform, pos) succeeds and updates roster.
/// - Attempting to swap to a different name, race, or sex is REJECTED (`RejectedMessage`:
///   `"character locked to world"`).
/// - Admin `POST /worlds/{name}/characters/{pid}/unlock` allows cleanly rebinding and re-locking.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn character_world_binding_lock_progression_reject_swap_and_admin_unlock() {
    use coop_server::admin::http;

    let dir = tmpdir("char-bind");
    let admin_tok = "admin-charbind-secret-0123456789abcdef01234567";
    std::fs::write(dir.join("admin_token"), admin_tok).unwrap();
    let mut c = cfg(&dir);
    c.admin_token_file = Some(dir.join("admin_token"));
    let h = start(c).await.unwrap();
    let addr = h.admin_addr.to_string();

    // Auth required on roster & unlock routes.
    let (st, _) = http(&addr, "GET", "/worlds/default/characters", None, None).await.unwrap();
    assert_eq!(st, 401);
    let (st, _) = http(&addr, "POST", "/worlds/default/characters/1/unlock", None, None).await.unwrap();
    assert_eq!(st, 401);

    let (a, mut aev) = Client::connect(opts(&h, "alice", Cred::Invite(invite(&h, 2)))).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();
    let pid = a.pid();

    // Unlocking before any character is bound -> 404.
    let (st, _) = http(&addr, "POST", &format!("/worlds/default/characters/{pid}/unlock"), Some(admin_tok), None)
        .await
        .unwrap();
    assert_eq!(st, 404);

    // 1. First CharacterUpload binds and locks the character.
    let mut hero = pb::CharacterRecord {
        schema: 1,
        name: "Dovahkiin".into(),
        race_editor_id: "NordRace".into(),
        app: Some(pb::CharacterAppearance {
            female: false,
            weight: 50.0,
            height: 1.0,
            name: "Dovahkiin".into(),
            blob_version: 1,
            ..Default::default()
        }),
        level: 5,
        gold: 120,
        location_name: "Sleeping Giant Inn".into(),
        player_ref_changeform: vec![0x11; 200],
        player_base_changeform: vec![0x22; 64],
        ..Default::default()
    };
    a.upload_character(hero.clone(), 0).await.unwrap();
    assert!(matches!(
        wait_ev(&mut aev, |e| matches!(e, Ev::CharacterStored(_))).await,
        Some(Ev::CharacterStored(1))
    ));

    // Verify GET /worlds/default/characters roster reflects locked binding.
    let (st, body) = http(&addr, "GET", "/worlds/default/characters", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200, "{body}");
    let roster: serde_json::Value = serde_json::from_str(&body).unwrap();
    let arr = roster.as_array().unwrap();
    assert_eq!(arr.len(), 1);
    assert_eq!(arr[0]["player_id"], pid);
    assert_eq!(arr[0]["character_name"], "Dovahkiin");
    assert_eq!(arr[0]["level"], 5);
    assert_eq!(arr[0]["race"], "NordRace");
    assert_eq!(arr[0]["sex"], "male");
    assert_eq!(arr[0]["locked"], true);
    assert_eq!(arr[0]["ref_changeform_bytes"], 200);
    assert_eq!(arr[0]["base_changeform_bytes"], 64);
    assert_eq!(arr[0]["in_sleeping_giant_inn"], true);
    let initial_bound_at = arr[0]["bound_at"].as_u64().unwrap();
    assert!(initial_bound_at > 0);
    assert!(arr[0]["updated_at"].as_u64().unwrap() >= initial_bound_at);

    // 2. Same-character progression update (level, gold, changeform, location) succeeds!
    hero.level = 12;
    hero.gold = 950;
    hero.location_name = "Whiterun".into();
    hero.player_ref_changeform = vec![0x33; 400];
    a.upload_character(hero.clone(), 1).await.unwrap();
    assert!(matches!(
        wait_ev(&mut aev, |e| matches!(e, Ev::CharacterStored(_))).await,
        Some(Ev::CharacterStored(2))
    ));
    let (st, body) = http(&addr, "GET", "/worlds/default/characters", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200);
    let roster2: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(roster2[0]["level"], 12);
    assert_eq!(roster2[0]["rev"], 2);
    assert_eq!(roster2[0]["ref_changeform_bytes"], 400);
    assert_eq!(roster2[0]["bound_at"], initial_bound_at, "bound_at must remain immutable on progression update");
    assert_eq!(roster2[0]["locked"], true);

    // 3. Attempting to swap character (different name, race, OR sex) is REJECTED!
    let mut diff_name = hero.clone();
    diff_name.name = "AltThief".into();
    a.upload_character(diff_name, 2).await.unwrap();
    match wait_ev(&mut aev, |e| matches!(e, Ev::Notice(_))).await {
        Some(Ev::Notice(n)) => {
            assert_eq!(n.code, pb::NoticeCode::RejectedMessage as i32, "{n:?}");
            assert_eq!(n.detail, "character locked to world");
        }
        other => panic!("different name swap must be rejected, got {other:?}"),
    }

    let mut diff_race = hero.clone();
    diff_race.race_editor_id = "HighElfRace".into();
    a.upload_character(diff_race, 2).await.unwrap();
    match wait_ev(&mut aev, |e| matches!(e, Ev::Notice(_))).await {
        Some(Ev::Notice(n)) => {
            assert_eq!(n.code, pb::NoticeCode::RejectedMessage as i32, "{n:?}");
            assert_eq!(n.detail, "character locked to world");
        }
        other => panic!("different race swap must be rejected, got {other:?}"),
    }

    let mut diff_sex = hero.clone();
    diff_sex.app.as_mut().unwrap().female = true;
    a.upload_character(diff_sex, 2).await.unwrap();
    match wait_ev(&mut aev, |e| matches!(e, Ev::Notice(_))).await {
        Some(Ev::Notice(n)) => {
            assert_eq!(n.code, pb::NoticeCode::RejectedMessage as i32, "{n:?}");
            assert_eq!(n.detail, "character locked to world");
        }
        other => panic!("different sex swap must be rejected, got {other:?}"),
    }

    // Revision must remain untouched at 2, and metrics must record 3 swap rejects.
    assert_eq!(h.world("default").unwrap().store.char_current(pid), Some(2));
    let (st, mbody) = http(&addr, "GET", "/metrics", None, None).await.unwrap();
    assert_eq!(st, 200);
    assert!(mbody.contains("se64coop_character_swap_rejects 3"), "{mbody}");

    // 4. Admin unlocks player's character binding -> rebind succeeds and re-locks!
    let (st, ubody) = http(&addr, "POST", &format!("/worlds/default/characters/{pid}/unlock"), Some(admin_tok), None)
        .await
        .unwrap();
    assert_eq!(st, 200, "{ubody}");
    let uj: serde_json::Value = serde_json::from_str(&ubody).unwrap();
    assert_eq!(uj["ok"], true);
    assert_eq!(uj["player_id"], pid);
    assert_eq!(uj["locked"], false);

    let (st, body) = http(&addr, "GET", "/worlds/default/characters", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200);
    assert_eq!(serde_json::from_str::<serde_json::Value>(&body).unwrap()[0]["locked"], false);

    let new_char = pb::CharacterRecord {
        schema: 1,
        name: "Freya".into(),
        race_editor_id: "BretonRace".into(),
        app: Some(pb::CharacterAppearance {
            female: true,
            weight: 40.0,
            height: 1.0,
            name: "Freya".into(),
            blob_version: 1,
            ..Default::default()
        }),
        level: 3,
        gold: 50,
        player_ref_changeform: vec![0x55; 180],
        player_base_changeform: vec![0x66; 48],
        ..Default::default()
    };
    a.upload_character(new_char, 2).await.unwrap();
    assert!(matches!(
        wait_ev(&mut aev, |e| matches!(e, Ev::CharacterStored(_))).await,
        Some(Ev::CharacterStored(3))
    ));

    // Roster now shows Freya re-locked, and swapping back to Dovahkiin is REJECTED!
    let (st, body) = http(&addr, "GET", "/worlds/default/characters", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200);
    let r3: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(r3[0]["character_name"], "Freya");
    assert_eq!(r3[0]["race"], "BretonRace");
    assert_eq!(r3[0]["sex"], "female");
    assert_eq!(r3[0]["locked"], true);
    assert_eq!(r3[0]["rev"], 3);

    a.upload_character(hero, 3).await.unwrap();
    match wait_ev(&mut aev, |e| matches!(e, Ev::Notice(_))).await {
        Some(Ev::Notice(n)) => {
            assert_eq!(n.code, pb::NoticeCode::RejectedMessage as i32, "{n:?}");
            assert_eq!(n.detail, "character locked to world");
        }
        other => panic!("re-locked character must reject swap back, got {other:?}"),
    }

    drop(a);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Admin `.ess` character import (`POST /worlds/{name}/characters/{pid}/import-ess`):
/// - Synthetic LZ4 `.ess` in Sleeping Giant Inn (cell `0x000133C6`) succeeds, sets
///   `in_sleeping_giant_inn: true`, shows up in `GET /worlds/{name}/characters`, and downloads over QUIC.
/// - Corrupt / truncated / non-`coop_ready` `.ess` payloads are rejected (422).
/// - Mod-list mismatch (`plugin_compat_hash`) and locked character swap are rejected (409).
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn admin_import_ess_sleeping_giant_inn_and_corrupt_rejection() {
    use coop_server::admin::{http, http_bytes};

    let dir = tmpdir("import-ess");
    let admin_tok = "admin-import-secret-0123456789abcdef0123456789";
    std::fs::write(dir.join("admin_token"), admin_tok).unwrap();
    let mut c = cfg(&dir);
    c.admin_token_file = Some(dir.join("admin_token"));
    let h = start(c).await.unwrap();
    let addr = h.admin_addr.to_string();

    // Build a synthetic LZ4 .ess placed in Sleeping Giant Inn (cell FormID 0x000133C6).
    let mut spec = coop_ess::fixture::SyntheticEssSpec::default();
    spec.player_name = "Astrid".into();
    spec.player_level = 8;
    spec.player_race = "BretonRace".into();
    spec.player_sex = 1;
    spec.player_location = "Sleeping Giant Inn".into();
    spec.world_space_form_id = coop_ess::SLEEPING_GIANT_INN_CELL_FORM_ID;
    let ess_inn = coop_ess::fixture::build_synthetic_ess(&spec);
    let parsed_inn = coop_ess::parse_ess(&ess_inn).unwrap();

    // Connect Alice with matching compat hash so pid 1 exists and world compat_hash is set.
    let mut o = opts(&h, "alice", Cred::Invite(invite(&h, 2)));
    o.compat = parsed_inn.plugin_compat_hash;
    let (a, mut aev) = Client::connect(o).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();
    let pid = a.pid();

    // 1. Import valid Sleeping Giant Inn .ess for player 1 -> 200 OK.
    let (st, body) = http_bytes(
        &addr,
        "POST",
        &format!("/worlds/default/characters/{pid}/import-ess"),
        Some(admin_tok),
        Some("application/octet-stream"),
        &ess_inn,
    )
    .await
    .unwrap();
    assert_eq!(st, 200, "{body}");
    let imp: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(imp["ok"], true);
    assert_eq!(imp["player_id"], pid);
    assert_eq!(imp["rev"], 1);
    assert_eq!(imp["character_name"], "Astrid");
    assert_eq!(imp["level"], 8);
    assert_eq!(imp["race"], "BretonRace");
    assert_eq!(imp["sex"], "female");
    assert_eq!(imp["in_sleeping_giant_inn"], true);
    assert_eq!(imp["coop_ready"], true);
    assert_eq!(imp["locked"], true);
    assert_eq!(imp["ref_changeform_bytes"], 256);
    assert_eq!(imp["base_changeform_bytes"], 64);

    // 2. Roster lists the imported character, and QUIC CharacterDownload returns it!
    let (st, rbody) = http(&addr, "GET", "/worlds/default/characters", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200, "{rbody}");
    let roster: serde_json::Value = serde_json::from_str(&rbody).unwrap();
    assert_eq!(roster.as_array().unwrap().len(), 1);
    assert_eq!(roster[0]["character_name"], "Astrid");
    assert_eq!(roster[0]["in_sleeping_giant_inn"], true);
    assert_eq!(roster[0]["locked"], true);

    a.send_control(pb::CharacterDownload {}.into()).await.unwrap();
    match wait_ev(&mut aev, |e| matches!(e, Ev::Character(_))).await {
        Some(Ev::Character(rec)) => {
            assert_eq!(rec.rev, 1);
            assert_eq!(rec.name, "Astrid");
            assert_eq!(rec.level, 8);
            assert_eq!(rec.race_editor_id, "BretonRace");
            assert_eq!(rec.app.as_ref().map(|x| x.female), Some(true));
            assert_eq!(rec.player_ref_changeform.len(), 256);
            assert_eq!(rec.player_base_changeform.len(), 64);
        }
        other => panic!("expected CharacterDownload to return imported .ess record, got {other:?}"),
    }

    // 3. Corrupt LZ4 .ess, truncated .ess, empty body, and non-coop_ready .ess are REJECTED!
    let mut corrupt = ess_inn.clone();
    let n = corrupt.len();
    for b in &mut corrupt[n.saturating_sub(48)..] {
        *b ^= 0xFF;
    }
    let (st, _) = http_bytes(
        &addr,
        "POST",
        &format!("/worlds/default/characters/{pid}/import-ess"),
        Some(admin_tok),
        Some("application/octet-stream"),
        &corrupt,
    )
    .await
    .unwrap();
    assert_eq!(st, 422, "corrupt .ess must be rejected with 422");

    let (st, _) = http_bytes(
        &addr,
        "POST",
        &format!("/worlds/default/characters/{pid}/import-ess"),
        Some(admin_tok),
        Some("application/octet-stream"),
        &ess_inn[..40],
    )
    .await
    .unwrap();
    assert_eq!(st, 422, "truncated .ess must be rejected with 422");

    let (st, _) = http_bytes(
        &addr,
        "POST",
        &format!("/worlds/default/characters/{pid}/import-ess"),
        Some(admin_tok),
        Some("application/octet-stream"),
        &[],
    )
    .await
    .unwrap();
    assert_eq!(st, 400, "empty .ess body must be rejected with 400");

    let mut not_ready_spec = spec.clone();
    not_ready_spec.player_ref_payload = None;
    let not_ready_ess = coop_ess::fixture::build_synthetic_ess(&not_ready_spec);
    let (st, _) = http_bytes(
        &addr,
        "POST",
        &format!("/worlds/default/characters/{pid}/import-ess"),
        Some(admin_tok),
        Some("application/octet-stream"),
        &not_ready_ess,
    )
    .await
    .unwrap();
    assert_eq!(st, 422, "non-coop_ready .ess (missing 0x14) must be rejected with 422");

    // 4. Mismatched mod list (.ess with extra plugin) is REJECTED (409 Conflict)!
    let mut bad_mod_spec = spec.clone();
    bad_mod_spec.plugins.push("UnofficialExtraMod.esp".into());
    let bad_mod_ess = coop_ess::fixture::build_synthetic_ess(&bad_mod_spec);
    let (st, _) = http_bytes(
        &addr,
        "POST",
        &format!("/worlds/default/characters/{pid}/import-ess"),
        Some(admin_tok),
        Some("application/octet-stream"),
        &bad_mod_ess,
    )
    .await
    .unwrap();
    assert_eq!(st, 409, "mismatched plugin_compat_hash must be rejected with 409");

    // 5. Importing a DIFFERENT character while locked is REJECTED (409), then succeeds after unlock!
    let mut other_spec = spec.clone();
    other_spec.player_name = "Vilkas".into();
    other_spec.player_race = "NordRace".into();
    other_spec.player_sex = 0;
    let other_ess = coop_ess::fixture::build_synthetic_ess(&other_spec);
    let (st, err_body) = http_bytes(
        &addr,
        "POST",
        &format!("/worlds/default/characters/{pid}/import-ess"),
        Some(admin_tok),
        Some("application/octet-stream"),
        &other_ess,
    )
    .await
    .unwrap();
    assert_eq!(st, 409, "different character import while locked must fail: {err_body}");
    assert!(err_body.contains("character locked to world"), "{err_body}");

    let (st, _) = http(&addr, "POST", &format!("/worlds/default/characters/{pid}/unlock"), Some(admin_tok), None)
        .await
        .unwrap();
    assert_eq!(st, 200);
    let (st, ok_body) = http_bytes(
        &addr,
        "POST",
        &format!("/worlds/default/characters/{pid}/import-ess"),
        Some(admin_tok),
        Some("application/octet-stream"),
        &other_ess,
    )
    .await
    .unwrap();
    assert_eq!(st, 200, "{ok_body}");
    let imp2: serde_json::Value = serde_json::from_str(&ok_body).unwrap();
    assert_eq!(imp2["character_name"], "Vilkas");
    assert_eq!(imp2["rev"], 2);
    assert_eq!(imp2["locked"], true);

    drop(a);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Backup + rollback preserves character binding locks and identity metadata atomically.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn backup_and_rollback_preserves_character_bindings() {
    use coop_server::admin::http;

    let dir = tmpdir("char-rb");
    let admin_tok = "admin-charrb-secret-0123456789abcdef0123456789";
    std::fs::write(dir.join("admin_token"), admin_tok).unwrap();
    let mut c = cfg(&dir);
    c.admin_token_file = Some(dir.join("admin_token"));
    let h = start(c).await.unwrap();
    let addr = h.admin_addr.to_string();

    let (a, mut aev) = Client::connect(opts(&h, "alice", Cred::Invite(invite(&h, 4)))).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();
    let pid = a.pid();
    let alice_tok = a.token().unwrap();

    let char_a = pb::CharacterRecord {
        schema: 1,
        name: "NordHero".into(),
        race_editor_id: "NordRace".into(),
        app: Some(pb::CharacterAppearance { female: false, weight: 50.0, height: 1.0, name: "NordHero".into(), blob_version: 1, ..Default::default() }),
        level: 6,
        gold: 200,
        ..Default::default()
    };
    a.upload_character(char_a.clone(), 0).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::CharacterStored(1))).await.unwrap();

    // Take backup while bound & locked to NordHero.
    let (st, bk_body) = http(&addr, "POST", "/worlds/default/backup", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200, "{bk_body}");
    let backup_id = serde_json::from_str::<serde_json::Value>(&bk_body).unwrap()["backup_id"]
        .as_str()
        .unwrap()
        .to_string();

    // Admin unlocks & player rebinds to MageAlt (rev 2).
    let (st, _) = http(&addr, "POST", &format!("/worlds/default/characters/{pid}/unlock"), Some(admin_tok), None)
        .await
        .unwrap();
    assert_eq!(st, 200);
    let char_b = pb::CharacterRecord {
        schema: 1,
        name: "MageAlt".into(),
        race_editor_id: "HighElfRace".into(),
        app: Some(pb::CharacterAppearance { female: true, weight: 50.0, height: 1.0, name: "MageAlt".into(), blob_version: 1, ..Default::default() }),
        level: 10,
        gold: 500,
        ..Default::default()
    };
    a.upload_character(char_b.clone(), 1).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::CharacterStored(2))).await.unwrap();

    // Lock, rollback to pre-rebind backup, unlock world.
    let (st, _) = http(&addr, "POST", "/lock", Some(admin_tok), Some(r#"{"locked":true}"#)).await.unwrap();
    assert_eq!(st, 200);
    tokio::time::sleep(Duration::from_millis(250)).await;
    drop(a);

    let (st, rb_body) = http(
        &addr,
        "POST",
        "/worlds/default/rollback",
        Some(admin_tok),
        Some(&serde_json::json!({"backup_id": backup_id}).to_string()),
    )
    .await
    .unwrap();
    assert_eq!(st, 200, "{rb_body}");

    // Roster MUST reflect restored NordHero binding (locked: true, rev: 1)!
    let (st, rbody) = http(&addr, "GET", "/worlds/default/characters", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200);
    let roster: serde_json::Value = serde_json::from_str(&rbody).unwrap();
    assert_eq!(roster[0]["character_name"], "NordHero");
    assert_eq!(roster[0]["race"], "NordRace");
    assert_eq!(roster[0]["sex"], "male");
    assert_eq!(roster[0]["locked"], true);
    assert_eq!(roster[0]["rev"], 1);

    // Unlock world & reconnect -> MageAlt swap is REJECTED, NordHero progression update succeeds!
    let (st, _) = http(&addr, "POST", "/lock", Some(admin_tok), Some(r#"{"locked":false}"#)).await.unwrap();
    assert_eq!(st, 200);
    let (a2, mut aev2) = Client::connect(opts(&h, "alice", Cred::Token(alice_tok))).await.unwrap();
    wait_ev(&mut aev2, |e| matches!(e, Ev::Grant(_))).await.unwrap();

    a2.upload_character(char_b, 1).await.unwrap();
    match wait_ev(&mut aev2, |e| matches!(e, Ev::Notice(_))).await {
        Some(Ev::Notice(n)) => {
            assert_eq!(n.code, pb::NoticeCode::RejectedMessage as i32, "{n:?}");
            assert_eq!(n.detail, "character locked to world");
        }
        other => panic!("restored binding must reject MageAlt, got {other:?}"),
    }

    let mut char_a_prog = char_a;
    char_a_prog.level = 7;
    a2.upload_character(char_a_prog, 1).await.unwrap();
    assert!(matches!(
        wait_ev(&mut aev2, |e| matches!(e, Ev::CharacterStored(_))).await,
        Some(Ev::CharacterStored(2))
    ));

    drop(a2);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Phase S2+/H2 full gameplay completeness E2E via `coop-bot --script gameplay`:
/// downed -> revive cancel on PlayerHit -> revive done, bleedout -> PlayerOut + multi-player
/// PartyWipe(RESPAWN_ALL) vs solo PartyWipe(ROLLBACK_SOLO), dialogue lock contention + topic gate
/// + disconnect release, soft-leash countdown -> frozen_view=true -> LeashCleared + JoinGroupOffer,
/// system Chat notices, and live admin world-settings update.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn gameplay_scenario_e2e_with_admin_settings() {
    let dir = tmpdir("gameplay");
    let admin_tok = "admin-gameplay-secret-0123456789abcdef01234567";
    std::fs::write(dir.join("admin_token"), admin_tok).unwrap();
    let mut c = cfg(&dir);
    c.admin_token_file = Some(dir.join("admin_token"));
    let h = start(c).await.unwrap();

    let mut o = run_opts(&h, "gameplay", 60, ImpairCfg::default());
    o.bots = 2;
    o.host_token = None;
    o.admin_addr = Some(h.admin_addr.to_string());
    o.admin_token = Some(admin_tok.into());
    let rep = run(o).await;
    print_report(&rep);
    assert!(rep.pass, "gameplay scenario failed: {:?}", rep.errors);

    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

/// Admin `/worlds/{name}/settings` persistence across restart, validation, `GET /worlds/{name}`
/// exposure, `vanilla_respawn` mode, and checkpoint-commit system Chat notice.
#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn world_settings_persistence_vanilla_respawn_and_checkpoint_system_chat() {
    use coop_server::admin::http;

    let dir = tmpdir("wsettings");
    let admin_tok = "admin-wsettings-secret-0123456789abcdef0123456";
    std::fs::write(dir.join("admin_token"), admin_tok).unwrap();
    let mut c = cfg(&dir);
    c.admin_token_file = Some(dir.join("admin_token"));
    let h = start(c.clone()).await.unwrap();
    let addr = h.admin_addr.to_string();

    // Auth required.
    let (st, _) = http(&addr, "GET", "/worlds/default/settings", None, None).await.unwrap();
    assert_eq!(st, 401);

    // Defaults exposed in both GET /worlds/default/settings and GET /worlds/default.
    let (st, body) = http(&addr, "GET", "/worlds/default/settings", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200, "{body}");
    let s0: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(s0["death_mode"], "revive");
    assert_eq!(s0["bleedout_s"], 90);
    assert_eq!(s0["respawn_gold_penalty_pct"], 10);
    assert_eq!(s0["leash_radius_units"], 12288.0);
    assert_eq!(s0["leash_warn_s"], 30);

    // Invalid updates return 400 and do not mutate state.
    let (st, _) = http(&addr, "POST", "/worlds/default/settings", Some(admin_tok), Some(r#"{"respawn_gold_penalty_pct":101}"#)).await.unwrap();
    assert_eq!(st, 400);
    let (st, _) = http(&addr, "POST", "/worlds/default/settings", Some(admin_tok), Some(r#"{"death_mode":"invalid"}"#)).await.unwrap();
    assert_eq!(st, 400);

    // Valid update persists across server restart!
    let (st, body) = http(
        &addr,
        "POST",
        "/worlds/default/settings",
        Some(admin_tok),
        Some(r#"{"death_mode":"vanilla_respawn","bleedout_s":5,"respawn_gold_penalty_pct":15,"leash_radius_units":8192.0,"leash_warn_s":12}"#),
    )
    .await
    .unwrap();
    assert_eq!(st, 200, "{body}");
    let s1: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(s1["death_mode"], "vanilla_respawn");
    assert_eq!(s1["bleedout_s"], 10, "bleedout_s must clamp to >= 10");
    assert_eq!(s1["respawn_gold_penalty_pct"], 15);
    assert_eq!(s1["leash_radius_units"], 8192.0);
    assert_eq!(s1["leash_warn_s"], 12);

    h.shutdown().await;
    let h2 = start(c).await.unwrap();
    let addr2 = h2.admin_addr.to_string();
    let (st, body) = http(&addr2, "GET", "/worlds/default", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200);
    let wj: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(wj["settings"]["death_mode"], "vanilla_respawn");
    assert_eq!(wj["settings"]["respawn_gold_penalty_pct"], 15);
    assert_eq!(wj["settings"]["leash_warn_s"], 12);

    // Verify vanilla_respawn mode immediately emits PlayerOut + PartyWipe(ROLLBACK_SOLO) for solo player,
    // and checkpoint commit emits a system Chat notice (player_id=0).
    let (a, mut aev) = Client::connect(opts(&h2, "solo", Cred::Invite(invite(&h2, 2)))).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();
    let blob = vec![0x33u8; 4096];
    match upload_snapshot_blob(&a, &mut aev, 0, 0, &blob).await {
        Ev::Committed(cm) => assert_eq!(cm.rev, 1),
        other => panic!("expected Committed, got {other:?}"),
    }
    tokio::time::sleep(Duration::from_millis(150)).await;
    assert!(
        a.st.lock().unwrap().system_messages.iter().any(|m| m.contains("Checkpoint rev 1 saved")),
        "expected system chat notice on checkpoint commit: {:?}",
        a.st.lock().unwrap().system_messages
    );

    a.send_world(pb::PlayerDowned { player_id: a.pid(), killer: 1, pos: None, bleedout_ms: 90_000 }.into())
        .await
        .unwrap();
    assert!(wait_ev(&mut aev, |e| matches!(e, Ev::PlayerOut(o) if o.player_id == a.pid())).await.is_some());
    assert!(
        wait_ev(&mut aev, |e| matches!(e, Ev::PartyWipe(w) if w.action == pb::WipeAction::RollbackSolo as i32 && w.checkpoint_rev == 1))
            .await
            .is_some()
    );

    drop(a);
    h2.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn admin_worldhost_status_and_invite_qr_snippet_ux() {
    use coop_server::admin::http;
    use coop_server::invite_ux::{format_invite_output, InvitePayload};

    let dir = tmpdir("whstatus");
    let admin_tok = "whstatus-admin-token-0123456789abcdef";
    std::fs::write(dir.join("admin_token"), admin_tok).unwrap();
    let mut c = cfg(&dir);
    c.admin_token_file = Some(dir.join("admin_token"));
    let h = start(c).await.unwrap();
    let addr = h.admin_addr.to_string();

    // Auth required
    let (st, _) = http(&addr, "GET", "/worlds/default/worldhost-status", None, None).await.unwrap();
    assert_eq!(st, 401);

    // Offline world-host status
    let (st, body) = http(&addr, "GET", "/worlds/default/worldhost-status", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200, "{body}");
    let j0: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(j0["world"], "default");
    assert_eq!(j0["connected"], false);
    assert_eq!(j0["authority_is_worldhost"], false);
    assert!(j0["world_host"].is_null());

    // Invite creation + pure-Rust QR + se64.coop snippet generation
    let (st, ibody) = http(
        &addr,
        "POST",
        "/invite",
        Some(admin_tok),
        Some(r#"{"world":"default","uses":3,"ttl_s":7200}"#),
    )
    .await
    .unwrap();
    assert_eq!(st, 200, "{ibody}");
    let inv = InvitePayload::from_json(&ibody).unwrap();
    let rendered = format_invite_output(&inv, true, true, "Odin").unwrap();
    assert!(rendered.contains(&inv.uri));
    assert!(rendered.contains("invite=se64coop://"));
    assert!(rendered.contains("name=Odin\n"));
    assert!(rendered.contains("--- QR Code"));

    // Connect a world-host + a human player, send anchor position, check live worldhost-status!
    let mut wh_opts = opts(&h, "wh-anchor", Cred::Host(HOST_TOKEN.into()));
    wh_opts.device_score = 65535;
    let (wh, mut whev) = Client::connect(wh_opts).await.unwrap();
    wait_ev(&mut whev, |e| matches!(e, Ev::Grant(_))).await.unwrap();
    wh.send_world(
        pb::CellChange {
            player_id: wh.pid(),
            cell_or_ws: Some(pb::FormRef { form_id: 0x3C, plugin_index: 0 }),
            pos: Some(pb::Vec3 { x: 100.0, y: 200.0, z: 50.0 }),
            rot_z: 1.0,
            via_load_door: false,
            door_ref: None,
        }
        .into(),
    )
    .await
    .unwrap();

    let (p1, _p1ev) = Client::connect(opts(&h, "guest1", Cred::Invite(inv.token))).await.unwrap();
    tokio::time::sleep(Duration::from_millis(120)).await;

    let (st, body) = http(&addr, "GET", "/worlds/default/worldhost-status", Some(admin_tok), None).await.unwrap();
    assert_eq!(st, 200, "{body}");
    let j1: serde_json::Value = serde_json::from_str(&body).unwrap();
    assert_eq!(j1["connected"], true);
    assert_eq!(j1["authority_is_worldhost"], true);
    assert_eq!(j1["online_players"], 1);
    assert_eq!(j1["world_host"]["name"], "wh-anchor");
    assert_eq!(j1["world_host"]["slot"], 4);
    assert_eq!(j1["world_host"]["anchor_cell"]["form_id"], 0x3C);
    assert_eq!(j1["world_host"]["anchor_pos"][0], 100.0);
    assert_eq!(j1["world_host"]["region_lead_player_id"], p1.pid());

    drop(p1);
    drop(wh);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn appearance_equipment_join_catchup_and_live_anim_spell_relay() {
    let dir = tmpdir("equip-app-anim");
    let h = start(cfg(&dir)).await.unwrap();
    let inv = invite(&h, 4);
    let fr = |f: u32| Some(pb::FormRef { form_id: f, plugin_index: 0 });

    // Peer A joins first and publishes real CharacterAppearance + Equipment BEFORE Peer B joins.
    let (a, mut aev) = Client::connect(opts(&h, "PeerA", Cred::Invite(inv.clone()))).await.unwrap();
    wait_ev(&mut aev, |e| matches!(e, Ev::Grant(_))).await.unwrap();
    let pid_a = a.pid();

    a.send_world(
        pb::CharacterAppearance {
            race: fr(0x0001_3746),
            female: true,
            weight: 68.5,
            height: 1.04,
            facegen_morphs: vec![0x10, 0x20, 0x30, 0x40],
            tint_colors: vec![0x80ff_2233, 0x4011_4466],
            hair: fr(0x0005_1618),
            eyes: fr(0x0005_1509),
            name: "Aela".into(),
            blob_version: 2,
            player_id: 0, // server must stamp pid_a
            head_parts: vec![
                pb::FormRef { form_id: 0x0005_1618, plugin_index: 0 },
                pb::FormRef { form_id: 0x0005_1509, plugin_index: 0 },
            ],
            hair_color: 0xff55_2211,
            skin_color: 0xffe8_c8a8,
        }
        .into(),
    )
    .await
    .unwrap();
    a.send_world(
        pb::Equipment {
            player_id: 0, // server must stamp pid_a
            right: fr(0x0001_39b9),
            left: fr(0x0001_39b8),
            ammo: fr(0x0001_397f),
            shout: fr(0x0001_3e07),
            armor: vec![
                pb::FormRef { form_id: 0x0001_2e49, plugin_index: 0 },
                pb::FormRef { form_id: 0x0001_2e46, plugin_index: 0 },
            ],
            revision: 7,
        }
        .into(),
    )
    .await
    .unwrap();
    tokio::time::sleep(Duration::from_millis(120)).await;

    // Peer B joins AFTER Peer A sent appearance + equipment -> MUST immediately receive catch-up!
    let (b, mut bev) = Client::connect(opts(&h, "PeerB", Cred::Invite(inv))).await.unwrap();
    let mut got_app: Option<pb::CharacterAppearance> = None;
    let mut got_eq: Option<pb::Equipment> = None;
    let dl = tokio::time::Instant::now() + Duration::from_secs(5);
    while got_app.is_none() || got_eq.is_none() {
        match tokio::time::timeout_at(dl, bev.recv()).await {
            Ok(Some(Ev::CharacterAppearance(app))) => got_app = Some(app),
            Ok(Some(Ev::Equipment(eq))) => got_eq = Some(eq),
            Ok(Some(_)) => continue,
            other => panic!("late joiner missing catch-up app/eq: app={got_app:?} eq={got_eq:?} other={other:?}"),
        }
    }
    let app = got_app.unwrap();
    assert_eq!(app.player_id, pid_a);
    assert_eq!(app.name, "Aela");
    assert!(app.female);
    assert_eq!(app.weight, 68.5);
    assert_eq!(app.height, 1.04);
    assert_eq!(app.hair_color, 0xff55_2211);
    assert_eq!(app.skin_color, 0xffe8_c8a8);
    assert_eq!(app.head_parts.len(), 2);
    assert_eq!(app.tint_colors, vec![0x80ff_2233, 0x4011_4466]);
    assert_eq!(app.facegen_morphs, vec![0x10, 0x20, 0x30, 0x40]);

    let eq = got_eq.unwrap();
    assert_eq!(eq.player_id, pid_a);
    assert_eq!(eq.right.unwrap().form_id, 0x0001_39b9);
    assert_eq!(eq.left.unwrap().form_id, 0x0001_39b8);
    assert_eq!(eq.ammo.unwrap().form_id, 0x0001_397f);
    assert_eq!(eq.shout.unwrap().form_id, 0x0001_3e07);
    assert_eq!(eq.revision, 7);
    assert_eq!(eq.armor.len(), 2);

    // Live AnimEvent + SpellCast relayed immediately from Peer A -> Peer B with server-stamped IDs.
    a.send_world(
        pb::AnimEvent {
            player_id: 0,
            event_id: 5,
            flags: 0x3,
            form_id: 0x0001_39b9,
            tick: 777,
        }
        .into(),
    )
    .await
    .unwrap();
    a.send_world(
        pb::SpellCast {
            caster: 0,
            spell: fr(0x0001_2fcd),
            hand: 1,
            phase: 2,
            target_pos: Some(pb::Vec3 { x: 10.0, y: 20.0, z: 30.0 }),
            target: 42,
            tick: 778,
        }
        .into(),
    )
    .await
    .unwrap();

    let mut got_anim: Option<pb::AnimEvent> = None;
    let mut got_spell: Option<pb::SpellCast> = None;
    let dl2 = tokio::time::Instant::now() + Duration::from_secs(5);
    while got_anim.is_none() || got_spell.is_none() {
        match tokio::time::timeout_at(dl2, bev.recv()).await {
            Ok(Some(Ev::AnimEvent(ae))) => got_anim = Some(ae),
            Ok(Some(Ev::SpellCast(sc))) => got_spell = Some(sc),
            Ok(Some(_)) => continue,
            other => panic!("missing live anim/spell: anim={got_anim:?} spell={got_spell:?} other={other:?}"),
        }
    }
    let ae = got_anim.unwrap();
    assert_eq!(ae.player_id, pid_a);
    assert_eq!(ae.event_id, 5);
    assert_eq!(ae.flags, 0x3);
    assert_eq!(ae.form_id, 0x0001_39b9);
    assert_eq!(ae.tick, 777);

    let sc = got_spell.unwrap();
    assert_eq!(sc.caster, pid_a);
    assert_eq!(sc.spell.unwrap().form_id, 0x0001_2fcd);
    assert_eq!(sc.hand, 1);
    assert_eq!(sc.phase, 2);
    assert_eq!(sc.target, 42);
    assert_eq!(sc.tick, 778);

    // Forged AnimEvent from Peer B about another player must be rejected cleanly with Notice.
    b.send_world(pb::AnimEvent { player_id: 999, event_id: 1, ..Default::default() }.into())
        .await
        .unwrap();
    let notice = wait_ev(&mut bev, |e| matches!(e, Ev::Notice(_))).await.unwrap();
    assert!(matches!(notice, Ev::Notice(n) if n.code == pb::NoticeCode::RejectedMessage as i32));

    drop(b);
    drop(a);
    h.shutdown().await;
    let _ = std::fs::remove_dir_all(&dir);
}
