//! Scenario runner: starts the bots, drives the timeline, evaluates the acceptance checks.

use crate::bot::{run_bot, BotCtx, BotSpec, Cmd, Rec, LOOT_CONTAINER};
use crate::client::{local_us, player_state, Client, ClientOpts, Cred, Ev};
use crate::impair::ImpairCfg;
use coop_proto::msg::Msg;
use coop_proto::pb;
use serde::Serialize;
use std::collections::{BTreeMap, BTreeSet};
use std::net::SocketAddr;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use tokio::sync::mpsc;

#[derive(Clone)]
pub struct RunOpts {
    pub server: SocketAddr,
    pub fingerprint: String,
    pub world: String,
    pub invite: String,
    pub host_token: Option<String>,
    pub bots: usize,
    pub duration: Duration,
    pub impair: ImpairCfg,
    pub script: String,
    pub snapshot_size: usize,
    pub checkpoint_every_s: u64,
    pub compat: [u8; 32],
    pub name_prefix: String,
    pub token_file: Option<std::path::PathBuf>,
    pub admin_addr: Option<String>,
    pub admin_token: Option<String>,
}

#[derive(Serialize, Default, Debug)]
pub struct Check {
    pub name: String,
    pub pass: bool,
    pub value: String,
}

#[derive(Serialize, Default, Debug)]
pub struct Report {
    pub script: String,
    pub bots: usize,
    pub duration_s: f64,
    pub impairment: String,
    pub checks: Vec<Check>,
    pub stats: BTreeMap<String, serde_json::Value>,
    pub errors: Vec<String>,
    pub pass: bool,
}

impl Report {
    fn check(&mut self, name: &str, pass: bool, value: impl ToString) {
        self.checks.push(Check { name: name.into(), pass, value: value.to_string() });
    }
    fn stat(&mut self, k: &str, v: impl Into<serde_json::Value>) {
        self.stats.insert(k.into(), v.into());
    }
}

struct BotSlot {
    rec: Arc<Mutex<Rec>>,
    tx: mpsc::UnboundedSender<Cmd>,
    task: tokio::task::JoinHandle<()>,
}

fn spawn_bot(ctx: &Arc<BotCtx>, spec: BotSpec, until: Instant) -> BotSlot {
    let rec = Arc::new(Mutex::new(Rec { name: spec.name.clone(), ..Default::default() }));
    let (tx, rx) = mpsc::unbounded_channel();
    let task = tokio::spawn(run_bot(spec, ctx.clone(), rec.clone(), rx, until));
    BotSlot { rec, tx, task }
}

fn current_authority(slots: &[BotSlot]) -> Option<usize> {
    // Ask the live clients who holds the lease (majority view of the newest WorldInfo/AuthorityChanged).
    for s in slots {
        let r = s.rec.lock().unwrap();
        if let Some(c) = r.clients.last() {
            let st = c.lock().unwrap();
            if st.closed.is_none() && st.authority != 0 {
                let a = st.authority;
                drop(st);
                drop(r);
                return slots.iter().position(|x| x.rec.lock().unwrap().pid == a);
            }
        }
    }
    None
}

async fn wait_until(t0: Instant, frac: f64, d: Duration) {
    tokio::time::sleep_until((t0 + d.mul_f64(frac)).into()).await;
}

/// Abuse: a chat flood (rate-limit kick) or malformed frames (protocol kick).
async fn abuser(ctx: Arc<BotCtx>, invite: String, malformed: bool) -> (bool, f64, String) {
    let opts = ClientOpts {
        server: ctx.server,
        fingerprint: ctx.fingerprint.clone(),
        name: if malformed { "abuse-malformed".into() } else { "abuse-flood".into() },
        platform: "bot".into(),
        device_score: 0,
        can_be_authority: false,
        world: ctx.world.clone(),
        compat: ctx.compat,
        cred: Cred::Invite(invite),
        impair: ImpairCfg::default(),
    };
    let (c, _ev) = match Client::connect(opts).await {
        Ok(x) => x,
        Err(e) => return (false, 0.0, format!("connect failed: {e:#}")),
    };
    let t0 = Instant::now();
    if malformed {
        // Garbage datagrams first (strikes), then an undecodable frame (fatal).
        for _ in 0..20 {
            let _ = c.conn.send_datagram(bytes::Bytes::from_static(&[1, 0, 0, 0, 0xff, 0xff]));
        }
        let mut junk = 50u32.to_le_bytes().to_vec();
        junk.extend_from_slice(&[0xffu8; 50]);
        let _ = c.send_world_raw(&junk).await;
    } else {
        for i in 0..2000u32 {
            if c.is_closed() {
                break;
            }
            if c.send_chat(pb::Chat { player_id: 0, text: format!("spam {i}") }.into()).await.is_err() {
                break;
            }
            if i % 50 == 0 {
                tokio::time::sleep(Duration::from_millis(5)).await;
            }
        }
    }
    for _ in 0..100 {
        if c.is_closed() {
            break;
        }
        tokio::time::sleep(Duration::from_millis(50)).await;
    }
    let why = c.st.lock().unwrap().closed.clone().unwrap_or_default();
    (c.is_closed(), t0.elapsed().as_secs_f64(), why)
}

pub async fn run(o: RunOpts) -> Report {
    let ctx = Arc::new(BotCtx { server: o.server, fingerprint: o.fingerprint.clone(), world: o.world.clone(), compat: o.compat });
    if o.script == "gameplay" {
        return run_gameplay(&o, &ctx).await;
    }
    if o.script == "bg3_dialogue" {
        return run_bg3_dialogue(&o, &ctx).await;
    }
    let t0 = Instant::now();
    let until = t0 + o.duration;
    let mut rep = Report {
        script: o.script.clone(),
        bots: o.bots,
        duration_s: o.duration.as_secs_f64(),
        impairment: format!("{:?}", o.impair),
        ..Default::default()
    };
    let mut slots: Vec<BotSlot> = Vec::new();
    let mut late4: Option<BotSpec> = None;
    let prefix = if o.name_prefix.is_empty() { "bot" } else { o.name_prefix.as_str() };
    for i in 0..o.bots {
        let (cred, token_file) = if i == 0 {
            let loaded = o.token_file.as_ref().and_then(|p| {
                let s = std::fs::read_to_string(p).ok()?;
                let bytes = hex::decode(s.trim()).ok()?;
                <[u8; 32]>::try_from(bytes).ok()
            });
            let c = match loaded {
                Some(tok) => Cred::Token(tok),
                None => Cred::Invite(o.invite.clone()),
            };
            (c, o.token_file.clone())
        } else {
            (Cred::Invite(o.invite.clone()), None)
        };
        let spec = BotSpec {
            name: format!("{prefix}{i}"),
            device_score: 400 - (i as u32) * 10,
            can_be_authority: o.script != "grant_recv",
            cred,
            impair: o.impair.clone(),
            snapshot_size: o.snapshot_size,
            checkpoint_every_s: o.checkpoint_every_s,
            world_host: false,
            token_file,
        };
        if o.script == "acceptance" && i == 3 {
            late4 = Some(spec); // joins after the abuse test
            continue;
        }
        slots.push(spawn_bot(&ctx, spec, until));
        tokio::time::sleep(Duration::from_millis(300)).await;
    }
    let d = o.duration;
    let mut crash_at: Option<Instant> = None;
    let mut crash_pid = 0u32;
    let mut leave_at: Option<Instant> = None;
    let mut leave_pid = 0u32;
    let mut host_join_at: Option<Instant> = None;
    let mut abuse: Vec<(bool, f64, String)> = Vec::new();
    let mut rejoin_idx: Option<usize> = None;
    let mut rebind_idx: Option<usize> = None;
    let mut host_slot: Option<BotSlot> = None;
    let mut crash_idx: Option<usize> = None;
    let mut leave_idx: Option<usize> = None;
    match o.script.as_str() {
        "acceptance" => {
            // Abusers while only 3 players are online (the 4th slot is free for them).
            wait_until(t0, 0.06, d).await;
            abuse.push(abuser(ctx.clone(), o.invite.clone(), false).await);
            abuse.push(abuser(ctx.clone(), o.invite.clone(), true).await);
            if let Some(s) = late4.take() {
                slots.push(spawn_bot(&ctx, s, until));
            }
            wait_until(t0, 0.16, d).await;
            for s in &slots {
                let _ = s.tx.send(Cmd::OpenContainer); // loot race: all at once
            }
            wait_until(t0, 0.22, d).await;
            if let Some(a) = current_authority(&slots) {
                let _ = slots[a].tx.send(Cmd::Checkpoint);
            }
            wait_until(t0, 0.30, d).await;
            if slots.len() >= 2 {
                let a = current_authority(&slots).unwrap_or(0);
                let g = (0..slots.len()).find(|i| *i != a).unwrap();
                rejoin_idx = Some(g);
                let _ = slots[g].tx.send(Cmd::Rejoin { after: Duration::from_secs(7) });
            }
            wait_until(t0, 0.40, d).await;
            if slots.len() >= 3 {
                let a = current_authority(&slots).unwrap_or(0);
                let g = (0..slots.len()).rev().find(|i| *i != a && Some(*i) != rejoin_idx).unwrap();
                rebind_idx = Some(g);
                let _ = slots[g].tx.send(Cmd::Rebind);
            }
            wait_until(t0, 0.55, d).await;
            if let Some(a) = current_authority(&slots) {
                crash_idx = Some(a);
                crash_at = Some(Instant::now());
                crash_pid = slots[a].rec.lock().unwrap().pid;
                // Crash + app restart 9 s later (the server must time out the old connection first).
                let _ = slots[a].tx.send(Cmd::Rejoin { after: Duration::from_secs(9) });
            }
            wait_until(t0, 0.75, d).await;
            if let Some(a) = current_authority(&slots) {
                leave_idx = Some(a);
                leave_at = Some(Instant::now());
                leave_pid = slots[a].rec.lock().unwrap().pid;
                let _ = slots[a].tx.send(Cmd::Leave);
            }
            if let Some(ht) = &o.host_token {
                wait_until(t0, 0.85, d).await;
                host_join_at = Some(Instant::now());
                host_slot = Some(spawn_bot(
                    &ctx,
                    BotSpec {
                        name: "world-host".into(),
                        device_score: 1000,
                        can_be_authority: true,
                        cred: Cred::Host(ht.clone()),
                        impair: ImpairCfg::default(),
                        snapshot_size: o.snapshot_size,
                        checkpoint_every_s: 0,
                        world_host: true,
                        token_file: None,
                    },
                    until,
                ));
            }
        }
        "churn" => {
            let mut i = 0;
            while Instant::now() + Duration::from_secs(20) < until {
                tokio::time::sleep(Duration::from_secs(15)).await;
                let g = 1 + (i % o.bots.saturating_sub(1).max(1));
                if g < slots.len() {
                    let _ = slots[g].tx.send(Cmd::Rejoin { after: Duration::from_secs(6) });
                }
                i += 1;
            }
        }
        "last_leaves" => {
            // Everybody leaves (the authority checkpoints), the world goes dormant, one bot comes back.
            wait_until(t0, 0.4, d).await;
            let a = current_authority(&slots);
            for (i, s) in slots.iter().enumerate() {
                if Some(i) != a {
                    let _ = s.tx.send(Cmd::Leave);
                }
            }
            tokio::time::sleep(Duration::from_secs(2)).await;
            if let Some(a) = a {
                leave_at = Some(Instant::now());
                leave_pid = slots[a].rec.lock().unwrap().pid;
                let _ = slots[a].tx.send(Cmd::Leave);
            }
            wait_until(t0, 0.6, d).await;
            let tok = a.and_then(|a| slots[a].rec.lock().unwrap().token);
            if let Some(tok) = tok {
                slots.push(spawn_bot(
                    &ctx,
                    BotSpec {
                        name: "returner".into(),
                        device_score: 100,
                        can_be_authority: true,
                        cred: Cred::Token(tok),
                        impair: o.impair.clone(),
                        snapshot_size: o.snapshot_size,
                        checkpoint_every_s: 0,
                        world_host: false,
                        token_file: None,
                    },
                    until,
                ));
            }
        }
        "grant_recv" => {
            wait_until(t0, 0.80, d).await;
            for s in &slots {
                let _ = s.tx.send(Cmd::Leave);
            }
        }
        _ => {}
    }
    tokio::time::sleep_until(until.into()).await;
    // Use the instants at which the bots actually acted (they may have been busy).
    if let Some(i) = crash_idx {
        let r = slots[i].rec.lock().unwrap();
        if let Some(t) = r.dropped_at.iter().rev().find(|t| Some(**t) >= crash_at) {
            crash_at = Some(*t);
        }
    }
    if let Some(i) = leave_idx {
        if let Some(t) = slots[i].rec.lock().unwrap().leave_at {
            leave_at = Some(t);
        }
    }
    if let Some(h) = host_slot {
        slots.push(h);
    }
    // Let the last messages land, then evaluate.
    tokio::time::sleep(Duration::from_millis(1500)).await;
    for s in &slots {
        s.task.abort();
    }
    evaluate(&o, &slots, &mut rep, crash_at, crash_pid, leave_at, leave_pid, host_join_at, &abuse, rejoin_idx, rebind_idx);
    rep.pass = rep.checks.iter().all(|c| c.pass);
    rep
}

#[allow(clippy::too_many_arguments)]
fn evaluate(
    o: &RunOpts,
    slots: &[BotSlot],
    rep: &mut Report,
    crash_at: Option<Instant>,
    crash_pid: u32,
    leave_at: Option<Instant>,
    leave_pid: u32,
    host_join_at: Option<Instant>,
    abuse: &[(bool, f64, String)],
    rejoin_idx: Option<usize>,
    rebind_idx: Option<usize>,
) {
    let recs: Vec<std::sync::MutexGuard<Rec>> = slots.iter().map(|s| s.rec.lock().unwrap()).collect();
    for r in &recs {
        for e in &r.errors {
            rep.errors.push(format!("{}: {e}", r.name));
        }
    }
    // Always record per-bot player IDs, received/acked grants, observed names, chat samples, and delta senders.
    let mut pids_map = BTreeMap::new();
    let mut grants_received_json = Vec::new();
    let mut grants_acked_all = Vec::new();
    let mut seen_names: BTreeSet<String> = BTreeSet::new();
    let mut chat_samples: Vec<serde_json::Value> = Vec::new();
    let mut delta_senders: BTreeSet<u32> = BTreeSet::new();
    for r in &recs {
        pids_map.insert(r.name.clone(), r.pid);
        grants_acked_all.extend(r.grants_acked.iter().copied());
        for c in &r.clients {
            let s = c.lock().unwrap();
            seen_names.extend(s.seen_names.iter().cloned());
            delta_senders.extend(s.delta_senders.iter().copied());
            for (sender, text) in &s.chat_messages {
                if chat_samples.len() < 256 {
                    chat_samples.push(serde_json::json!({"receiver": r.name, "sender_pid": sender, "text": text}));
                }
            }
            for g in &s.grants_received {
                grants_received_json.push(serde_json::json!({
                    "bot": r.name,
                    "player_id": r.pid,
                    "grant_id": g.grant_id,
                    "form_id": g.item.as_ref().map(|f| f.form_id).unwrap_or(0),
                    "plugin_index": g.item.as_ref().map(|f| f.plugin_index).unwrap_or(0),
                    "count": g.count,
                    "source": g.source,
                    "client_grant_key": g.client_grant_key,
                }));
            }
        }
    }
    rep.stat("player_ids", serde_json::to_value(&pids_map).unwrap());
    rep.stat("grants_received", serde_json::Value::Array(grants_received_json.clone()));
    rep.stat("grants_acked", serde_json::to_value(&grants_acked_all).unwrap());
    rep.stat("seen_names", serde_json::to_value(&seen_names).unwrap());
    rep.stat("chat_messages", serde_json::Value::Array(chat_samples));
    rep.stat("delta_senders", serde_json::to_value(&delta_senders).unwrap());

    if o.script == "grant_recv" {
        let all_clients: Vec<_> = recs.iter().flat_map(|r| r.clients.iter().map(|c| (r.name.clone(), r.pid, c.clone()))).collect();
        let (mut dg, mut ro) = (0u64, 0u64);
        let mut recv_ids: BTreeSet<u64> = BTreeSet::new();
        for (_, _, c) in &all_clients {
            let s = c.lock().unwrap();
            dg += s.delta_gaps;
            ro += s.seq_reorders;
            for g in &s.grants_received {
                recv_ids.insert(g.grant_id);
            }
        }
        let ack_set: BTreeSet<u64> = grants_acked_all.iter().copied().collect();
        let connected = !recs.is_empty() && recs.iter().all(|r| r.pid > 0);
        let all_acked = recv_ids.iter().all(|id| ack_set.contains(id));
        rep.check("connected", connected, format!("{pids_map:?}"));
        rep.check("no_errors", rep.errors.is_empty(), format!("{}", rep.errors.len()));
        rep.check("all_grants_acked", all_acked, format!("recv={} acked={}", recv_ids.len(), ack_set.len()));
        rep.check("r2_delta_gaps==0", dg == 0, dg);
        rep.check("r2_reorders==0", ro == 0, ro);
        return;
    }
    // ---- PlayerState delivery per (receiver, sender) over the time both were alive.
    let mut exp_total = 0u64;
    let mut got_total = 0u64;
    let mut worst = 1.0f64;
    let mut worst_pair = String::new();
    for (ri, r) in recs.iter().enumerate() {
        for (si, s) in recs.iter().enumerate() {
            if ri == si || s.pid == 0 || s.pid >= 1_000_000 {
                continue;
            }
            let mut got: BTreeSet<u32> = BTreeSet::new();
            for c in &r.clients {
                if let Some(v) = c.lock().unwrap().ps_ticks.get(&s.pid) {
                    got.extend(v.iter().copied());
                }
            }
            let mut exp = 0u64;
            let mut hit = 0u64;
            for &(t, tick) in &s.sends {
                let in_win = |w: &Vec<(u64, Option<u64>)>, a: u64, b: u64| {
                    w.iter().any(|(st, en)| t >= st + a && t + b <= en.unwrap_or(u64::MAX))
                };
                // Margins: 2 s after a join (snapshot/handshake), 1 s before a drop.
                if in_win(&r.alive, 2_000_000, 1_000_000) && in_win(&s.alive, 2_000_000, 1_000_000) {
                    exp += 1;
                    if got.contains(&tick) {
                        hit += 1;
                    }
                }
            }
            if exp >= 100 {
                let ratio = hit as f64 / exp as f64;
                if ratio < worst {
                    worst = ratio;
                    worst_pair = format!("{}<-{}", r.name, s.name);
                }
                exp_total += exp;
                got_total += hit;
            }
        }
    }
    let overall = if exp_total > 0 { got_total as f64 / exp_total as f64 } else { 0.0 };
    rep.stat("playerstate_expected", exp_total);
    rep.stat("playerstate_delivered", got_total);
    rep.stat("playerstate_worst_pair", format!("{worst_pair} {:.4}", worst));
    rep.check("playerstate_delivery>=0.94", overall >= 0.94 && exp_total > 0, format!("{overall:.4}"));

    // ---- R2 integrity.
    let all_clients: Vec<_> = recs.iter().flat_map(|r| r.clients.iter().map(|c| (r.name.clone(), r.pid, c.clone()))).collect();
    let (mut dg, mut ro, mut eg, mut cg, mut equip, mut chat) = (0, 0, 0, 0, 0, 0);
    for (_, _, c) in &all_clients {
        let s = c.lock().unwrap();
        dg += s.delta_gaps;
        ro += s.seq_reorders;
        eg += s.equip_gaps;
        cg += s.chat_gaps;
        equip += s.equip_recv;
        chat += s.chat_recv;
    }
    rep.stat("equipment_received", equip);
    rep.stat("chat_received", chat);
    rep.check("r2_delta_gaps==0", dg == 0, dg);
    rep.check("r2_reorders==0", ro == 0, ro);
    rep.check("r2_broadcast_gaps==0 (equipment revision per sender connection)", eg == 0 && equip > 0, eg);
    rep.check("r3_chat_gaps==0", cg == 0, cg);

    // ---- Quest state equal across the members online at the end (incl. the rejoined one).
    // Members online at the end: each bot's newest connection, if it is still open.
    let live: Vec<(String, Arc<Mutex<crate::client::CState>>)> = recs
        .iter()
        .filter(|r| r.kicked.is_none() && r.leave_at.is_none())
        .filter_map(|r| r.clients.last().map(|c| (r.name.clone(), c.clone())))
        .filter(|(_, c)| c.lock().unwrap().closed.is_none())
        .collect();
    let finals: Vec<(String, Vec<u8>, usize)> = live
        .iter()
        .map(|(n, c)| {
            let m = c.lock().unwrap().quest_model();
            (n.clone(), prost::Message::encode_to_vec(&m.to_snapshot()), m.len())
        })
        .collect();
    let equal = finals.windows(2).all(|w| w[0].1 == w[1].1);
    if !equal {
        let mut dbg = serde_json::Map::new();
        for (n, c) in &live {
            let st = c.lock().unwrap();
            let q = st.quest_model().to_snapshot();
            let stages: Vec<Vec<u32>> = q.quests.iter().map(|e| e.done_stages.clone()).collect();
            let covers = st.snapshot.as_ref().and_then(|s| crate::bot::parse_bot_snapshot(&s.2)).map(|x| x.1);
            dbg.insert(
                format!("{n}#{}", st.player_id),
                serde_json::json!({"stages": stages, "snapshot_covers": covers, "snapshot_rev": st.snapshot.as_ref().map(|s| s.0),
                    "delta_first": st.deltas.keys().next(), "delta_last": st.deltas.keys().last(), "n_deltas": st.deltas.len(), "delta_from": st.delta_from}),
            );
        }
        rep.stat("quest_debug", serde_json::Value::Object(dbg));
    }
    let nonempty = finals.first().map(|f| f.2 > 0).unwrap_or(false);
    rep.stat("quest_bytes", finals.first().map(|f| f.1.len()).unwrap_or(0));
    if o.script != "last_leaves" {
        rep.check("quest_state_byte_equal_across_online_members", equal && nonempty && finals.len() >= 2, format!("{} members", finals.len()));
    }
    if let Some(i) = rejoin_idx {
        let r = &recs[i];
        let ok = r.clients.len() >= 2 && r.rejoined_snapshot_ok == Some(true);
        let name = r.name.clone();
        let rejoined_equal = finals.iter().filter(|f| f.0 == name).all(|f| Some(&f.1) == finals.first().map(|x| &x.1));
        rep.check("late_join_snapshot_plus_delta_tail_reconstructs_world", ok && rejoined_equal, format!("connections={} snapshot_ok={:?}", r.clients.len(), r.rejoined_snapshot_ok));
    }

    // ---- Lease: never two authorities for one epoch; epochs only grow.
    let mut by_epoch: BTreeMap<u64, BTreeSet<u32>> = BTreeMap::new();
    let mut monotonic = true;
    for (_, _, c) in &all_clients {
        let s = c.lock().unwrap();
        let mut last = 0;
        for (_, ch) in &s.changes {
            if ch.new_authority != 0 {
                by_epoch.entry(ch.lease_epoch).or_default().insert(ch.new_authority);
                if ch.lease_epoch < last {
                    monotonic = false;
                }
                last = ch.lease_epoch;
            }
        }
    }
    let single = by_epoch.values().all(|v| v.len() == 1);
    rep.stat("lease_epochs", serde_json::to_value(&by_epoch).unwrap());
    rep.check("never_two_authorities_per_epoch", single && monotonic, format!("{} epochs", by_epoch.len()));

    // ---- Crash hand-over time.
    if let Some(t) = crash_at {
        let mut worst = 0.0f64;
        let mut seen = 0;
        for (_, pid, c) in &all_clients {
            if *pid == crash_pid {
                continue;
            }
            let s = c.lock().unwrap();
            if let Some((when, _)) = s.changes.iter().find(|(w, ch)| *w > t && ch.previous == crash_pid && ch.reason == pb::ChangeReason::Crash as i32) {
                worst = worst.max(when.duration_since(t).as_secs_f64());
                seen += 1;
            }
        }
        rep.check("crash_handover<=6s", seen > 0 && worst <= 6.0, format!("{worst:.2}s seen_by={seen}"));
    }
    if let (Some(t), false) = (leave_at, o.script == "last_leaves") {
        // Total = Leave -> checkpoint upload -> AuthorityReleased -> AuthorityChanged at the guests.
        // The server's part = AuthorityReleased -> AuthorityChanged.
        let rel = recs.iter().find(|r| r.pid == leave_pid).and_then(|r| r.released_at.iter().find(|x| **x >= t).copied());
        let (mut total, mut server_part, mut seen) = (0.0f64, 0.0f64, 0);
        for (_, pid, c) in &all_clients {
            if *pid == leave_pid {
                continue;
            }
            let s = c.lock().unwrap();
            if let Some((when, _)) = s.changes.iter().find(|(w, ch)| *w > t && ch.previous == leave_pid) {
                total = total.max(when.duration_since(t).as_secs_f64());
                if let Some(r) = rel {
                    server_part = server_part.max(when.saturating_duration_since(r).as_secs_f64());
                }
                seen += 1;
            }
        }
        rep.stat("graceful_handover_total_s (incl. checkpoint upload)", total);
        rep.check("graceful_handover_server_part<=1s (released->changed at all guests)", seen > 0 && rel.is_some() && server_part <= 1.0, format!("{server_part:.3}s seen_by={seen} total={total:.2}s"));
    }
    if let Some(t) = host_join_at {
        let mut ok = false;
        for (_, _, c) in &all_clients {
            let s = c.lock().unwrap();
            if s.changes.iter().any(|(w, ch)| *w > t && ch.new_authority >= 1_000_000) {
                ok = true;
            }
        }
        rep.check("world_host_takes_lease", ok, ok);
    }
    if o.script == "last_leaves" {
        let ret = recs.iter().find(|r| r.name == "returner");
        let ok = ret
            .and_then(|r| r.clients.first())
            .map(|c| {
                let s = c.lock().unwrap();
                s.grants.iter().any(|(_, g)| g.load_snapshot_first) && s.snapshot.is_some() && s.snapshot_bad_sha == 0
            })
            .unwrap_or(false);
        rep.check("dormant_world_resumed_by_first_rejoin(lease+snapshot)", ok, ok);
        // The returner's reconstructed world (snapshot + delta tail) equals what the last
        // authority had when it left.
        let left_model = recs
            .iter()
            .find(|r| r.pid == leave_pid && r.name != "returner")
            .and_then(|r| r.clients.last())
            .map(|c| prost::Message::encode_to_vec(&c.lock().unwrap().quest_model().to_snapshot()));
        let back_model = ret
            .and_then(|r| r.clients.first())
            .map(|c| {
                let s = c.lock().unwrap();
                prost::Message::encode_to_vec(&s.quest_model_upto(s.tail_last.unwrap_or(0)).to_snapshot())
            });
        let eq = left_model.is_some() && left_model == back_model && left_model.as_ref().map(|v| !v.is_empty()).unwrap_or(false);
        rep.check("dormant_world_state_byte_equal_after_resume", eq, format!("{} bytes", left_model.map(|v| v.len()).unwrap_or(0)));
    }

    // ---- Loot race: exactly one grant, exactly one item taken.
    if o.script == "acceptance" {
        let mut holders = BTreeSet::new();
        let mut denied = 0;
        for (_, _, c) in &all_clients {
            for l in &c.lock().unwrap().leases {
                if l.container.as_ref().map(|f| f.form_id) == Some(LOOT_CONTAINER) {
                    if l.granted {
                        holders.insert(l.holder);
                    } else {
                        denied += 1;
                    }
                }
            }
        }
        let mut taken: BTreeSet<u64> = BTreeSet::new();
        for (_, _, c) in &all_clients {
            for (seq, env) in &c.lock().unwrap().deltas {
                if let Ok(Msg::ContainerDelta(d)) = Msg::from_envelope(env) {
                    if d.container.as_ref().map(|f| f.form_id) == Some(LOOT_CONTAINER) {
                        taken.insert(*seq);
                    }
                }
            }
        }
        rep.check("loot_race_single_grant_no_dup", holders.len() == 1 && taken.len() == 1, format!("holders={holders:?} denied={denied} taken={}", taken.len()));
        for (i, (kicked, secs, why)) in abuse.iter().enumerate() {
            rep.check(&format!("abuser{i}_kicked"), *kicked, format!("{secs:.2}s {why}"));
        }
        if let Some(i) = rebind_idx {
            // After the rebind the bot must still be online on the same connection.
            let r = &recs[i];
            let ok = r.clients.len() == 1 && r.kicked.is_none();
            rep.check("ip_change_rebind_keeps_connection", ok, format!("connections={}", r.clients.len()));
        }
        let kicked_good: Vec<_> = recs.iter().filter(|r| r.kicked.is_some() && r.leave_at.is_none()).map(|r| format!("{}: {:?}", r.name, r.kicked)).collect();
        rep.check("no_wellbehaved_bot_kicked", kicked_good.is_empty(), format!("{kicked_good:?}"));
    }

    // ---- Clock and latency (informational unless unimpaired).
    let offs: Vec<i64> = all_clients.iter().filter_map(|(_, _, c)| c.lock().unwrap().clock_offset_us()).collect();
    if offs.len() >= 2 {
        let spread = offs.iter().max().unwrap() - offs.iter().min().unwrap();
        rep.stat("clock_offset_spread_us", spread);
        if o.impair.delay_ms == 0 && o.impair.jitter_ms == 0 {
            rep.check("clock_offset_spread<5ms (same host clock)", spread < 5000, format!("{spread}us"));
        }
    }
    let mut lat: Vec<u32> = all_clients.iter().flat_map(|(_, _, c)| c.lock().unwrap().e2e_latency_us.clone()).collect();
    lat.sort();
    if !lat.is_empty() {
        rep.stat("e2e_playerstate_latency_p50_ms", lat[lat.len() / 2] as f64 / 1000.0);
        rep.stat("e2e_playerstate_latency_p99_ms", lat[lat.len() * 99 / 100] as f64 / 1000.0);
    }
    let commits: u64 = recs.iter().map(|r| r.uploads_committed).sum();
    rep.stat("snapshot_commits", commits);
    let rel: Vec<u64> = recs.iter().flat_map(|r| r.handover_release_ms.clone()).collect();
    rep.stat("handover_release_ms", serde_json::to_value(rel).unwrap());
    let _ = local_us();
}

async fn wait_ev(rx: &mut mpsc::UnboundedReceiver<Ev>, secs: u64, pred: impl Fn(&Ev) -> bool) -> Option<Ev> {
    let dl = tokio::time::Instant::now() + Duration::from_secs(secs);
    loop {
        match tokio::time::timeout_at(dl, rx.recv()).await {
            Ok(Some(e)) if pred(&e) => return Some(e),
            Ok(Some(_)) => continue,
            _ => return None,
        }
    }
}

async fn admin_http(
    addr: &str,
    method: &str,
    path: &str,
    token: &str,
    body: Option<&str>,
) -> anyhow::Result<(u16, String)> {
    use tokio::io::{AsyncReadExt, AsyncWriteExt};
    let mut s = tokio::time::timeout(Duration::from_secs(3), tokio::net::TcpStream::connect(addr)).await??;
    let bytes = body.unwrap_or("").as_bytes();
    let mut req = format!(
        "{method} {path} HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nAuthorization: Bearer {token}\r\nContent-Length: {}\r\n",
        bytes.len()
    );
    if !bytes.is_empty() {
        req.push_str("Content-Type: application/json\r\n");
    }
    req.push_str("\r\n");
    s.write_all(req.as_bytes()).await?;
    if !bytes.is_empty() {
        s.write_all(bytes).await?;
    }
    let mut buf = Vec::new();
    tokio::time::timeout(Duration::from_secs(10), s.read_to_end(&mut buf)).await??;
    let text = String::from_utf8_lossy(&buf).to_string();
    let status = text.split_whitespace().nth(1).and_then(|c| c.parse().ok()).unwrap_or(0);
    let resp_body = text.split_once("\r\n\r\n").map(|x| x.1.to_string()).unwrap_or_default();
    Ok((status, resp_body))
}

/// Phase S2+/H2 Gameplay Completeness scenario:
/// 1) downed -> revive cancel on PlayerHit -> revive done
/// 2) bleedout -> PlayerOut + multi-player PartyWipe(RESPAWN_ALL) vs solo PartyWipe(ROLLBACK_SOLO)
/// 3) dialogue lock contention (race same NPC -> 1 granted, 1 denied -> holder-only topic -> disconnect release -> 2nd granted)
/// 4) soft-leash countdown -> frozen_view=true -> LeashCleared + JoinGroupOffer on lead load-door CellChange
/// 5) admin world-settings live update (when --admin-addr & --admin-token-file are provided)
async fn run_gameplay(o: &RunOpts, ctx: &Arc<BotCtx>) -> Report {
    let t0 = Instant::now();
    let mut rep = Report {
        script: o.script.clone(),
        bots: 2,
        duration_s: 0.0,
        impairment: format!("{:?}", o.impair),
        ..Default::default()
    };
    let fr = |id: u32| Some(pb::FormRef { form_id: id, plugin_index: 0 });
    let v3 = |x: f32, y: f32, z: f32| Some(pb::Vec3 { x, y, z });
    let prefix = if o.name_prefix.is_empty() { "gp" } else { o.name_prefix.as_str() };
    let world_name = if ctx.world.is_empty() { "default" } else { ctx.world.as_str() };

    // Step 0 / Check 5: Admin world-settings live update (if admin endpoint is reachable).
    if let (Some(addr), Some(tok)) = (&o.admin_addr, &o.admin_token) {
        let patch = serde_json::json!({
            "death_mode": "revive",
            "respawn_gold_penalty_pct": 15,
            "bleedout_s": 10,
            "leash_radius_units": 12288.0,
            "leash_warn_s": 5
        })
        .to_string();
        let res = admin_http(addr, "POST", &format!("/worlds/{world_name}/settings"), tok, Some(&patch)).await;
        let get_w = admin_http(addr, "GET", &format!("/worlds/{world_name}"), tok, None).await;
        let ok = match (res, get_w) {
            (Ok((200, pb)), Ok((200, wb))) => {
                let pj: serde_json::Value = serde_json::from_str(&pb).unwrap_or_default();
                let wj: serde_json::Value = serde_json::from_str(&wb).unwrap_or_default();
                pj["death_mode"] == "revive"
                    && pj["respawn_gold_penalty_pct"] == 15
                    && pj["bleedout_s"] == 10
                    && pj["leash_warn_s"] == 5
                    && wj["settings"]["respawn_gold_penalty_pct"] == 15
                    && wj["settings"]["death_mode"] == "revive"
            }
            (r1, r2) => {
                rep.errors.push(format!("admin world-settings failed: post={r1:?} get={r2:?}"));
                false
            }
        };
        rep.check("admin_world_settings_live_update", ok, format!("ok={ok}"));
    }

    let mk_opts = |name: String, score: u32, cred: Cred| ClientOpts {
        server: ctx.server,
        fingerprint: ctx.fingerprint.clone(),
        name,
        platform: "bot".into(),
        device_score: score,
        can_be_authority: true,
        world: ctx.world.clone(),
        compat: ctx.compat,
        cred,
        impair: o.impair.clone(),
    };

    let (a, mut aev) = match Client::connect(mk_opts(format!("{prefix}0"), 400, Cred::Invite(o.invite.clone()))).await {
        Ok(x) => x,
        Err(e) => {
            rep.errors.push(format!("connect a: {e:#}"));
            rep.pass = false;
            return rep;
        }
    };
    let a_pid = a.pid();
    let a_tok1 = a.token().unwrap();
    let a_got_grant = wait_ev(&mut aev, 5, |e| matches!(e, Ev::Grant(_))).await.is_some();
    if !a_got_grant {
        rep.errors.push("player A never received AuthorityGrant".into());
    }
    let (b, mut bev) = match Client::connect(mk_opts(format!("{prefix}1"), 300, Cred::Invite(o.invite.clone()))).await {
        Ok(x) => x,
        Err(e) => {
            rep.errors.push(format!("connect b: {e:#}"));
            rep.pass = false;
            return rep;
        }
    };
    let b_pid = b.pid();
    let b_tok1 = b.token().unwrap();
    tokio::time::sleep(Duration::from_millis(200)).await;

    // ------------------------------------------------------------------
    // 1) Downed -> ReviveStart -> cancel on PlayerHit -> ReviveStart -> ReviveDone
    // ------------------------------------------------------------------
    let mut step1_ok = true;
    let _ = b
        .send_world(
            pb::PlayerDowned {
                player_id: b_pid,
                killer: 9001,
                pos: v3(100.0, 200.0, 0.0),
                bleedout_ms: 999_999, // must be clamped to world policy
            }
            .into(),
        )
        .await;
    let downed_ev = wait_ev(&mut aev, 5, |e| matches!(e, Ev::PlayerDowned(d) if d.player_id == b_pid)).await;
    let clamped_ms = match downed_ev {
        Some(Ev::PlayerDowned(d)) => d.bleedout_ms,
        _ => {
            step1_ok = false;
            0
        }
    };
    if clamped_ms == 0 || clamped_ms > 600_000 {
        step1_ok = false;
        rep.errors.push(format!("step1 bleedout_ms not clamped: {clamped_ms}"));
    }

    let _ = a
        .send_world(pb::ReviveStart { reviver: a_pid, target: b_pid, method: pb::ReviveMethod::Spell as i32 }.into())
        .await;
    if wait_ev(&mut bev, 5, |e| matches!(e, Ev::ReviveStart(r) if r.reviver == a_pid && r.target == b_pid))
        .await
        .is_none()
    {
        step1_ok = false;
        rep.errors.push("step1 missing ReviveStart".into());
    }

    // Authority sends PlayerHit targeting reviver A -> server must auto-emit ReviveCancel!
    let _ = a
        .send_world(pb::PlayerHit { victim_player: a_pid, attacker_npc: 9001, damage: 12.0, source: fr(0x12eb7) }.into())
        .await;
    if wait_ev(&mut bev, 5, |e| matches!(e, Ev::ReviveCancel(r) if r.reviver == a_pid && r.target == b_pid))
        .await
        .is_none()
    {
        step1_ok = false;
        rep.errors.push("step1 missing ReviveCancel after PlayerHit".into());
    }

    // ReviveDone after cancel (no active reviver) must be rejected cleanly with Notice.
    let _ = b.send_world(pb::ReviveDone { target: b_pid, health_pct: 0.3, reviver: a_pid }.into()).await;
    if wait_ev(&mut bev, 3, |e| matches!(e, Ev::Notice(n) if n.code == pb::NoticeCode::RejectedMessage as i32))
        .await
        .is_none()
    {
        step1_ok = false;
        rep.errors.push("step1 expected Notice rejecting ReviveDone after cancel".into());
    }

    // Restart revive and complete it!
    let _ = a
        .send_world(pb::ReviveStart { reviver: a_pid, target: b_pid, method: pb::ReviveMethod::Scroll as i32 }.into())
        .await;
    let _ = wait_ev(&mut bev, 5, |e| matches!(e, Ev::ReviveStart(_))).await;
    let _ = b.send_world(pb::ReviveDone { target: b_pid, health_pct: 0.3, reviver: a_pid }.into()).await;
    if wait_ev(&mut aev, 5, |e| matches!(e, Ev::ReviveDone(r) if r.target == b_pid && r.reviver == a_pid))
        .await
        .is_none()
    {
        step1_ok = false;
        rep.errors.push("step1 missing ReviveDone".into());
    }
    rep.check("downed_revive_cancel_on_hit_then_done", step1_ok, format!("clamped_ms={clamped_ms}"));

    // ------------------------------------------------------------------
    // 2a) Bleedout expiry -> PlayerOut + multi-player PartyWipe(RESPAWN_ALL)
    // ------------------------------------------------------------------
    let mut step2_multi_ok = true;
    let _ = b
        .send_world(
            pb::PlayerDowned {
                player_id: b_pid,
                killer: 9002,
                pos: v3(100.0, 200.0, 0.0),
                bleedout_ms: 2_000,
            }
            .into(),
        )
        .await;
    let _ = wait_ev(&mut aev, 5, |e| matches!(e, Ev::PlayerDowned(d) if d.player_id == b_pid)).await;
    // Wait for 1 Hz housekeeping bleedout expiry -> PlayerOut(BLEEDOUT_EXPIRED).
    let out_ev = wait_ev(
        &mut aev,
        6,
        |e| matches!(e, Ev::PlayerOut(o) if o.player_id == b_pid && o.reason == pb::OutReason::BleedoutExpired as i32),
    )
    .await;
    if out_ev.is_none() {
        step2_multi_ok = false;
        rep.errors.push("step2a missing PlayerOut(BLEEDOUT_EXPIRED)".into());
    }
    if !a.st.lock().unwrap().party_wipes.is_empty() {
        step2_multi_ok = false;
        rep.errors.push("step2a premature PartyWipe while A still alive".into());
    }
    // Now A goes downed while B is Out -> PartyWipe(RESPAWN_ALL)!
    let _ = a
        .send_world(
            pb::PlayerDowned {
                player_id: a_pid,
                killer: 9002,
                pos: v3(110.0, 200.0, 0.0),
                bleedout_ms: 10_000,
            }
            .into(),
        )
        .await;
    let wipe_multi = wait_ev(
        &mut bev,
        5,
        |e| matches!(e, Ev::PartyWipe(w) if w.action == pb::WipeAction::RespawnAll as i32),
    )
    .await;
    let _ = wait_ev(
        &mut aev,
        5,
        |e| matches!(e, Ev::PartyWipe(w) if w.action == pb::WipeAction::RespawnAll as i32),
    )
    .await;
    if wipe_multi.is_none() {
        step2_multi_ok = false;
        rep.errors.push("step2a missing PartyWipe(RESPAWN_ALL)".into());
    }
    tokio::time::sleep(Duration::from_millis(250)).await;
    if a.st.lock().unwrap().party_wipes.len() != 1 {
        step2_multi_ok = false;
        rep.errors.push(format!("step2a expected 1 wipe, got {}", a.st.lock().unwrap().party_wipes.len()));
    }
    rep.check("bleedout_player_out_and_party_wipe_respawn_all", step2_multi_ok, format!("ok={step2_multi_ok}"));

    // ------------------------------------------------------------------
    // 2b) Solo PartyWipe(ROLLBACK_SOLO)
    // ------------------------------------------------------------------
    b.close(0);
    drop(b);
    drop(bev);
    for _ in 0..30 {
        let online = a.st.lock().unwrap().info.as_ref().map(|i| i.online.len()).unwrap_or(0);
        if online == 1 {
            break;
        }
        tokio::time::sleep(Duration::from_millis(100)).await;
    }

    let mut step2_solo_ok = true;
    let _ = a
        .send_world(
            pb::PlayerDowned {
                player_id: a_pid,
                killer: 9003,
                pos: v3(110.0, 200.0, 0.0),
                bleedout_ms: 10_000,
            }
            .into(),
        )
        .await;
    let wipe_solo = wait_ev(
        &mut aev,
        5,
        |e| matches!(e, Ev::PartyWipe(w) if w.action == pb::WipeAction::RollbackSolo as i32),
    )
    .await;
    if wipe_solo.is_none() {
        step2_solo_ok = false;
        rep.errors.push("step2b missing solo PartyWipe(ROLLBACK_SOLO)".into());
    }
    tokio::time::sleep(Duration::from_millis(200)).await;
    if a.st.lock().unwrap().party_wipes.len() != 2 {
        step2_solo_ok = false;
        rep.errors.push(format!("step2b expected 2 total wipes, got {}", a.st.lock().unwrap().party_wipes.len()));
    }
    rep.check("solo_party_wipe_rollback_solo", step2_solo_ok, format!("ok={step2_solo_ok}"));

    // ------------------------------------------------------------------
    // 3) Dialogue lock contention -> holder-only topic -> release on disconnect -> 2nd granted
    // ------------------------------------------------------------------
    let (b2, mut bev2) = match Client::connect(mk_opts(format!("{prefix}1"), 300, Cred::Token(b_tok1))).await {
        Ok(x) => x,
        Err(e) => {
            rep.errors.push(format!("reconnect b2: {e:#}"));
            rep.pass = false;
            return rep;
        }
    };
    tokio::time::sleep(Duration::from_millis(200)).await;

    let mut step3_ok = true;
    let npc = fr(0x0001_3478);
    let _ = a.send_world(pb::DialogueLockRequest { npc_ref: npc, requester: 0 }.into()).await;
    let g1 = wait_ev(&mut aev, 5, |e| matches!(e, Ev::DialogueLockGrant(g) if g.granted && g.player_id == a_pid)).await;
    if g1.is_none() {
        step3_ok = false;
        rep.errors.push("step3 A did not receive DialogueLockGrant(granted=true)".into());
    }
    let _ = b2.send_world(pb::DialogueLockRequest { npc_ref: npc, requester: 0 }.into()).await;
    let g2 = wait_ev(&mut bev2, 5, |e| matches!(e, Ev::DialogueLockGrant(g) if !g.granted && g.player_id == a_pid)).await;
    if g2.is_none() {
        step3_ok = false;
        rep.errors.push("step3 B did not receive DialogueLockGrant(granted=false, holder=A)".into());
    }
    // Non-holder B tries to send DialogueTopic -> must be rejected cleanly with Notice!
    let _ = b2.send_world(pb::DialogueTopic { npc_ref: npc, topic_info: fr(0x5555) }.into()).await;
    let rej_topic = wait_ev(&mut bev2, 3, |e| matches!(e, Ev::Notice(n) if n.code == pb::NoticeCode::RejectedMessage as i32)).await;
    if rej_topic.is_none() {
        step3_ok = false;
        rep.errors.push("step3 non-holder DialogueTopic was not rejected".into());
    }
    // Holder A sends DialogueTopic -> forwarded to B2!
    let _ = a.send_world(pb::DialogueTopic { npc_ref: npc, topic_info: fr(0x7777) }.into()).await;
    let got_topic = wait_ev(&mut bev2, 5, |e| matches!(e, Ev::DialogueTopic(t) if t.topic_info.map(|f| f.form_id) == Some(0x7777))).await;
    if got_topic.is_none() {
        step3_ok = false;
        rep.errors.push("step3 holder DialogueTopic was not forwarded to peer".into());
    }
    // Snapshot system messages seen by A before A disconnects.
    let sys_msgs_a = a.st.lock().unwrap().system_messages.clone();
    // Disconnect A -> B2 must receive DialogueLockRelease and then be granted the lock!
    a.close(0);
    drop(a);
    drop(aev);
    let rel_ev = wait_ev(&mut bev2, 5, |e| matches!(e, Ev::DialogueLockRelease(r) if r.npc_ref == npc)).await;
    if rel_ev.is_none() {
        step3_ok = false;
        rep.errors.push("step3 missing DialogueLockRelease after holder disconnect".into());
    }
    let _ = b2.send_world(pb::DialogueLockRequest { npc_ref: npc, requester: 0 }.into()).await;
    let g3 = wait_ev(&mut bev2, 5, |e| matches!(e, Ev::DialogueLockGrant(g) if g.granted && g.player_id == b_pid)).await;
    if g3.is_none() {
        step3_ok = false;
        rep.errors.push("step3 B2 did not receive DialogueLockGrant after A disconnect".into());
    }
    let _ = b2.send_world(pb::DialogueLockRelease { npc_ref: npc }.into()).await;
    rep.check("dialogue_lock_contention_topic_gate_and_disconnect_release", step3_ok, format!("ok={step3_ok}"));

    // ------------------------------------------------------------------
    // 4) Soft-leash warning countdown -> frozen_view=true -> LeashCleared + JoinGroupOffer
    // ------------------------------------------------------------------
    // Reconnect A2 (now B2 has been online longer than A2, so B2 is the region lead!).
    let (a2, mut aev2) = match Client::connect(mk_opts(format!("{prefix}0"), 400, Cred::Token(a_tok1))).await {
        Ok(x) => x,
        Err(e) => {
            rep.errors.push(format!("reconnect a2: {e:#}"));
            rep.pass = false;
            return rep;
        }
    };
    tokio::time::sleep(Duration::from_millis(200)).await;

    let mut step4_leash_ok = true;
    // Place lead B2 at (1000, 1000, 0) in cell 0x3c, and non-lead A2 far away at (50000, 50000, 0).
    let _ = b2
        .send_world(
            pb::CellChange {
                player_id: b_pid,
                cell_or_ws: fr(0x3c),
                pos: v3(1000.0, 1000.0, 0.0),
                rot_z: 0.0,
                via_load_door: false,
                door_ref: None,
            }
            .into(),
        )
        .await;
    a2.send_datagram(&player_state(a2.welcome.slot, 1, 0, [50_000.0, 50_000.0, 0.0], 0x3c));

    let warn_countdown = wait_ev(&mut aev2, 5, |e| matches!(e, Ev::LeashWarning(w) if !w.frozen_view && w.seconds_left > 0)).await;
    if warn_countdown.is_none() {
        step4_leash_ok = false;
        rep.errors.push("step4 missing initial LeashWarning countdown".into());
    }
    let warn_frozen = wait_ev(&mut aev2, 40, |e| matches!(e, Ev::LeashWarning(w) if w.frozen_view && w.seconds_left == 0)).await;
    if warn_frozen.is_none() {
        step4_leash_ok = false;
        rep.errors.push("step4 missing LeashWarning(frozen_view=true)".into());
    }

    // Move A2 back within leash radius & same cell -> expect LeashCleared!
    a2.send_datagram(&player_state(a2.welcome.slot, 2, 0, [1050.0, 1000.0, 0.0], 0x3c));
    let cleared = wait_ev(&mut aev2, 5, |e| matches!(e, Ev::LeashCleared(c) if c.player_id == a_pid)).await;
    if cleared.is_none() {
        step4_leash_ok = false;
        rep.errors.push("step4 missing LeashCleared after returning to group".into());
    }
    rep.check("soft_leash_countdown_frozen_and_cleared", step4_leash_ok, format!("ok={step4_leash_ok}"));

    // Lead B2 crosses a load door -> non-lead A2 must receive JoinGroupOffer!
    let _ = b2
        .send_world(
            pb::CellChange {
                player_id: b_pid,
                cell_or_ws: fr(0x133c6),
                pos: v3(10.0, 20.0, 0.0),
                rot_z: 1.5,
                via_load_door: true,
                door_ref: fr(0x22222),
            }
            .into(),
        )
        .await;
    let offer = wait_ev(
        &mut aev2,
        5,
        |e| matches!(e, Ev::JoinGroupOffer(o) if o.lead_player_id == b_pid && o.target_cell.map(|f| f.form_id) == Some(0x133c6) && o.door_ref.map(|f| f.form_id) == Some(0x22222)),
    )
    .await;
    let offer_ok = offer.is_some();
    if !offer_ok {
        rep.errors.push("step4 missing JoinGroupOffer on lead load-door CellChange".into());
    }
    rep.check("join_group_offer_on_lead_load_door", offer_ok, format!("ok={offer_ok}"));

    // Check system chat notices (join, downed, revived, party wipe, left).
    let mut all_sys = sys_msgs_a;
    all_sys.extend(b2.st.lock().unwrap().system_messages.clone());
    all_sys.extend(a2.st.lock().unwrap().system_messages.clone());
    let has_join = all_sys.iter().any(|m| m.contains("joined"));
    let has_downed = all_sys.iter().any(|m| m.contains("downed"));
    let has_revived = all_sys.iter().any(|m| m.contains("revived"));
    let has_wipe = all_sys.iter().any(|m| m.contains("Party wipe"));
    let has_left = all_sys.iter().any(|m| m.contains("left"));
    let sys_ok = has_join && has_downed && has_revived && has_wipe && has_left;
    rep.stat("system_messages", serde_json::to_value(&all_sys).unwrap());
    rep.check(
        "system_chat_notices",
        sys_ok,
        format!("join={has_join} downed={has_downed} revived={has_revived} wipe={has_wipe} left={has_left}"),
    );
    rep.check("no_errors", rep.errors.is_empty(), rep.errors.len());

    a2.close(0);
    b2.close(0);
    rep.duration_s = t0.elapsed().as_secs_f64();
    rep.pass = rep.checks.iter().all(|c| c.pass);
    rep
}

/// BG3-style Shared Co-op Dialogue E2E scenario covering all 6 flows:
/// 1. Player 1 locks Orgnar (0x00013483) & starts DialogueSessionStart -> nearby Player 2 auto-enrolled;
/// 2. Distant Player 3 sends DialogueLockRequest(0x00013483) -> receives granted=false AND auto-enrolled with catch-up line + choices;
/// 3. Player 1 sends DialogueLine & DialogueChoices (3 options) -> both listeners receive exact payload;
/// 4. Player 2 & Player 3 vote (DialogueVote), Player 2 changes vote -> Player 1 receives exact updated votes;
/// 5. Player 1 picks option (DialogueChoicePicked) -> listeners see it; Player 2 opts out (DialogueListenToggle(false)) & misses next DialogueLine;
/// 6. Player 1 disconnects -> DialogueSessionEnd broadcast, lock freed, Player 2 immediately starts a new conversation with Orgnar!
async fn run_bg3_dialogue(o: &RunOpts, ctx: &Arc<BotCtx>) -> Report {
    let t0 = Instant::now();
    let mut rep = Report {
        script: o.script.clone(),
        bots: 3,
        duration_s: 0.0,
        impairment: format!("{:?}", o.impair),
        ..Default::default()
    };
    let fr = |id: u32| Some(pb::FormRef { form_id: id, plugin_index: 0 });
    let v3 = |x: f32, y: f32, z: f32| Some(pb::Vec3 { x, y, z });
    let prefix = if o.name_prefix.is_empty() { "bg3" } else { o.name_prefix.as_str() };
    let world_name = if ctx.world.is_empty() { "default" } else { ctx.world.as_str() };

    let mk_opts = |name: String, score: u32, cred: Cred| ClientOpts {
        server: ctx.server,
        fingerprint: ctx.fingerprint.clone(),
        name,
        platform: "bot".into(),
        device_score: score,
        can_be_authority: true,
        world: ctx.world.clone(),
        compat: ctx.compat,
        cred,
        impair: o.impair.clone(),
    };

    let (p1, mut ev1) = match Client::connect(mk_opts(format!("{prefix}1"), 400, Cred::Invite(o.invite.clone()))).await {
        Ok(x) => x,
        Err(e) => {
            rep.errors.push(format!("connect p1: {e:#}"));
            rep.pass = false;
            return rep;
        }
    };
    let (p2, mut ev2) = match Client::connect(mk_opts(format!("{prefix}2"), 300, Cred::Invite(o.invite.clone()))).await {
        Ok(x) => x,
        Err(e) => {
            rep.errors.push(format!("connect p2: {e:#}"));
            rep.pass = false;
            return rep;
        }
    };
    let (p3, mut ev3) = match Client::connect(mk_opts(format!("{prefix}3"), 200, Cred::Invite(o.invite.clone()))).await {
        Ok(x) => x,
        Err(e) => {
            rep.errors.push(format!("connect p3: {e:#}"));
            rep.pass = false;
            return rep;
        }
    };

    let p1_id = p1.pid();
    let p2_id = p2.pid();
    let p3_id = p3.pid();
    let orgnar = fr(0x0001_3483);
    let inn_cell = fr(0x0001_33c6);

    // Position P1 at (0,0,0), P2 nearby at (200,0,0) <= 1400, P3 distant at (5000,0,0) > 1400.
    let _ = p1
        .send_world(
            pb::CellChange {
                player_id: p1_id,
                cell_or_ws: inn_cell,
                pos: v3(0.0, 0.0, 0.0),
                rot_z: 0.0,
                via_load_door: false,
                door_ref: None,
            }
            .into(),
        )
        .await;
    let _ = p2
        .send_world(
            pb::CellChange {
                player_id: p2_id,
                cell_or_ws: inn_cell,
                pos: v3(200.0, 0.0, 0.0),
                rot_z: 0.0,
                via_load_door: false,
                door_ref: None,
            }
            .into(),
        )
        .await;
    let _ = p3
        .send_world(
            pb::CellChange {
                player_id: p3_id,
                cell_or_ws: inn_cell,
                pos: v3(5000.0, 0.0, 0.0),
                rot_z: 0.0,
                via_load_door: false,
                door_ref: None,
            }
            .into(),
        )
        .await;
    tokio::time::sleep(Duration::from_millis(250)).await;

    // ------------------------------------------------------------------
    // Flow 1: P1 locks Orgnar (0x00013483) & starts DialogueSessionStart -> nearby P2 auto-enrolled
    // ------------------------------------------------------------------
    let mut flow1_ok = true;
    let _ = p1.send_world(pb::DialogueLockRequest { npc_ref: orgnar, requester: 0 }.into()).await;
    if wait_ev(&mut ev1, 5, |e| matches!(e, Ev::DialogueLockGrant(g) if g.granted && g.player_id == p1_id))
        .await
        .is_none()
    {
        flow1_ok = false;
        rep.errors.push("flow1 P1 did not receive DialogueLockGrant(granted=true)".into());
    }
    let _ = p1
        .send_world(
            pb::DialogueSessionStart {
                session_id: 0,
                npc_ref: orgnar,
                speaker_player_id: p1_id,
                npc_name: "Orgnar".into(),
                listener_player_ids: vec![],
                auto_listen_nearby: true,
            }
            .into(),
        )
        .await;
    let sid = match wait_ev(&mut ev1, 5, |e| matches!(e, Ev::DialogueSessionStart(s) if s.speaker_player_id == p1_id && s.npc_name == "Orgnar")).await {
        Some(Ev::DialogueSessionStart(s)) => s.session_id,
        _ => {
            flow1_ok = false;
            rep.errors.push("flow1 P1 missing DialogueSessionStart".into());
            0
        }
    };
    let p2_start = wait_ev(
        &mut ev2,
        5,
        |e| matches!(e, Ev::DialogueSessionStart(s) if s.session_id == sid && s.listener_player_ids.contains(&p2_id) && !s.listener_player_ids.contains(&p3_id)),
    )
    .await;
    if p2_start.is_none() {
        flow1_ok = false;
        rep.errors.push("flow1 nearby P2 was not auto-enrolled in DialogueSessionStart".into());
    }
    let p3_hud = wait_ev(
        &mut ev3,
        5,
        |e| matches!(e, Ev::DialogueSessionStart(s) if s.session_id == sid && !s.listener_player_ids.contains(&p3_id)),
    )
    .await;
    if p3_hud.is_none() {
        flow1_ok = false;
        rep.errors.push("flow1 distant P3 did not receive lightweight DialogueSessionStart HUD prompt".into());
    }
    if let (Some(addr), Some(tok)) = (&o.admin_addr, &o.admin_token) {
        if let Ok((200, wb)) = admin_http(addr, "GET", &format!("/worlds/{world_name}"), tok, None).await {
            let wj: serde_json::Value = serde_json::from_str(&wb).unwrap_or_default();
            if wj["active_dialogue_sessions"] != 1 {
                flow1_ok = false;
                rep.errors.push(format!("flow1 admin active_dialogue_sessions expected 1, got {}", wj["active_dialogue_sessions"]));
            }
        }
    }
    rep.check("flow1_lock_and_auto_listen_nearby", flow1_ok, format!("session_id={sid}"));

    // ------------------------------------------------------------------
    // Flow 2: P1 sends initial line + choices, then distant P3 sends DialogueLockRequest(Orgnar)
    //         -> receives granted=false AND auto-enrolled with catch-up line & choices
    // ------------------------------------------------------------------
    let mut flow2_ok = true;
    let init_choices = vec![
        pb::DialogueChoice { topic_form: fr(0x5101), topic_info_form: fr(0x6101), prompt_text: "What have you got for sale?".into(), said_before: false },
        pb::DialogueChoice { topic_form: fr(0x5102), topic_info_form: fr(0x6102), prompt_text: "Heard any rumors lately?".into(), said_before: false },
    ];
    let _ = p1
        .send_world(
            pb::DialogueLine {
                session_id: sid,
                npc_ref: orgnar,
                speaker_player_id: p1_id,
                topic_form: fr(0x5000),
                topic_info_form: fr(0x6000),
                response_index: 0,
                subtitle_text: "Welcome to the Sleeping Giant Inn, traveler.".into(),
                duration_ms: 2800,
                emotion_type: 1,
            }
            .into(),
        )
        .await;
    let _ = p1
        .send_world(pb::DialogueChoices { session_id: sid, npc_ref: orgnar, choices: init_choices.clone() }.into())
        .await;
    if wait_ev(&mut ev2, 5, |e| matches!(e, Ev::DialogueLine(l) if l.subtitle_text.contains("Sleeping Giant"))).await.is_none() {
        flow2_ok = false;
        rep.errors.push("flow2 P2 missing initial DialogueLine".into());
    }
    if wait_ev(&mut ev2, 5, |e| matches!(e, Ev::DialogueChoices(c) if c.choices == init_choices)).await.is_none() {
        flow2_ok = false;
        rep.errors.push("flow2 P2 missing initial DialogueChoices".into());
    }

    // Distant P3 attempts to talk to Orgnar -> denied lock AND auto-enrolled with full catch-up!
    let _ = p3.send_world(pb::DialogueLockRequest { npc_ref: orgnar, requester: 0 }.into()).await;
    if wait_ev(&mut ev3, 5, |e| matches!(e, Ev::DialogueLockGrant(g) if !g.granted && g.player_id == p1_id)).await.is_none() {
        flow2_ok = false;
        rep.errors.push("flow2 P3 missing DialogueLockGrant(granted=false, holder=P1)".into());
    }
    if wait_ev(&mut ev3, 5, |e| matches!(e, Ev::DialogueSessionStart(s) if s.session_id == sid && s.listener_player_ids.contains(&p3_id))).await.is_none() {
        flow2_ok = false;
        rep.errors.push("flow2 P3 missing catch-up DialogueSessionStart".into());
    }
    if wait_ev(&mut ev3, 5, |e| matches!(e, Ev::DialogueLine(l) if l.session_id == sid && l.subtitle_text.contains("Sleeping Giant"))).await.is_none() {
        flow2_ok = false;
        rep.errors.push("flow2 P3 missing catch-up DialogueLine".into());
    }
    if wait_ev(&mut ev3, 5, |e| matches!(e, Ev::DialogueChoices(c) if c.session_id == sid && c.choices == init_choices)).await.is_none() {
        flow2_ok = false;
        rep.errors.push("flow2 P3 missing catch-up DialogueChoices".into());
    }
    rep.check("flow2_distant_lock_denied_auto_enroll_catchup", flow2_ok, format!("ok={flow2_ok}"));

    // ------------------------------------------------------------------
    // Flow 3: P1 sends DialogueLine + DialogueChoices (3 options) -> both listeners receive exact payload
    // ------------------------------------------------------------------
    let mut flow3_ok = true;
    let choices3 = vec![
        pb::DialogueChoice { topic_form: fr(0x7001), topic_info_form: fr(0x8001), prompt_text: "I'd like to rent a room. (10 gold)".into(), said_before: false },
        pb::DialogueChoice { topic_form: fr(0x7002), topic_info_form: fr(0x8002), prompt_text: "What's the latest gossip in Riverwood?".into(), said_before: false },
        pb::DialogueChoice { topic_form: fr(0x7003), topic_info_form: fr(0x8003), prompt_text: "I'm looking for Delphine.".into(), said_before: true },
    ];
    let line2 = pb::DialogueLine {
        session_id: sid,
        npc_ref: orgnar,
        speaker_player_id: p1_id,
        topic_form: fr(0x7000),
        topic_info_form: fr(0x8000),
        response_index: 1,
        subtitle_text: "Delphine's in the back room if you need anything else.".into(),
        duration_ms: 3400,
        emotion_type: 2,
    };
    let _ = p1.send_world(line2.clone().into()).await;
    let _ = p1.send_world(pb::DialogueChoices { session_id: sid, npc_ref: orgnar, choices: choices3.clone() }.into()).await;

    for (name, ev) in [("P2", &mut ev2), ("P3", &mut ev3)] {
        if wait_ev(ev, 5, |e| matches!(e, Ev::DialogueLine(l) if l == &line2)).await.is_none() {
            flow3_ok = false;
            rep.errors.push(format!("flow3 {name} missing exact DialogueLine #2"));
        }
        if wait_ev(ev, 5, |e| matches!(e, Ev::DialogueChoices(c) if c.session_id == sid && c.choices == choices3)).await.is_none() {
            flow3_ok = false;
            rep.errors.push(format!("flow3 {name} missing exact 3-option DialogueChoices"));
        }
    }
    // Non-speaker authority check: P2 cannot spoof DialogueLine.
    let _ = p2
        .send_world(pb::DialogueLine { session_id: sid, npc_ref: orgnar, subtitle_text: "illegal".into(), ..Default::default() }.into())
        .await;
    if wait_ev(&mut ev2, 3, |e| matches!(e, Ev::Notice(n) if n.code == pb::NoticeCode::RejectedMessage as i32)).await.is_none() {
        flow3_ok = false;
        rep.errors.push("flow3 non-speaker DialogueLine was not rejected with Notice(REJECTED_MESSAGE)".into());
    }
    rep.check("flow3_line_and_3_choices_exact_mirror", flow3_ok, format!("ok={flow3_ok}"));

    // ------------------------------------------------------------------
    // Flow 4: P2 & P3 vote, P2 changes vote -> P1 receives exact updated votes
    // ------------------------------------------------------------------
    let mut flow4_ok = true;
    let _ = p2.send_world(pb::DialogueVote { session_id: sid, voter_player_id: 0, topic_form: fr(0x7001), topic_info_form: fr(0x8001) }.into()).await;
    let _ = p3.send_world(pb::DialogueVote { session_id: sid, voter_player_id: 0, topic_form: fr(0x7002), topic_info_form: fr(0x8002) }.into()).await;
    // P2 and P3 send over independent QUIC connections, so accept their votes in either arrival order.
    let (mut got_p2_v1, mut got_p3_v1) = (false, false);
    let vote_dl = tokio::time::Instant::now() + Duration::from_secs(5);
    while !(got_p2_v1 && got_p3_v1) {
        match tokio::time::timeout_at(vote_dl, ev1.recv()).await {
            Ok(Some(Ev::DialogueVote(v))) if v.session_id == sid => {
                if v.voter_player_id == p2_id && v.topic_form == fr(0x7001) {
                    got_p2_v1 = true;
                } else if v.voter_player_id == p3_id && v.topic_form == fr(0x7002) {
                    got_p3_v1 = true;
                }
            }
            Ok(Some(_)) => continue,
            _ => break,
        }
    }
    if !got_p2_v1 {
        flow4_ok = false;
        rep.errors.push("flow4 P1 missing P2 initial vote".into());
    }
    if !got_p3_v1 {
        flow4_ok = false;
        rep.errors.push("flow4 P1 missing P3 vote".into());
    }
    // P2 changes vote to option 2 (0x7003 / 0x8003).
    let _ = p2.send_world(pb::DialogueVote { session_id: sid, voter_player_id: 0, topic_form: fr(0x7003), topic_info_form: fr(0x8003) }.into()).await;
    if wait_ev(&mut ev1, 5, |e| matches!(e, Ev::DialogueVote(v) if v.session_id == sid && v.voter_player_id == p2_id && v.topic_form == fr(0x7003) && v.topic_info_form == fr(0x8003))).await.is_none() {
        flow4_ok = false;
        rep.errors.push("flow4 P1 missing P2 updated vote".into());
    }
    rep.check("flow4_listener_voting_and_vote_change", flow4_ok, format!("ok={flow4_ok}"));

    // ------------------------------------------------------------------
    // Flow 5: P1 picks option -> listeners see ChoicePicked; P2 opts out & misses next DialogueLine
    // ------------------------------------------------------------------
    let mut flow5_ok = true;
    let picked = pb::DialogueChoicePicked {
        session_id: sid,
        speaker_player_id: p1_id,
        topic_form: fr(0x7003),
        topic_info_form: fr(0x8003),
        prompt_text: "I'm looking for Delphine.".into(),
    };
    let _ = p1.send_world(picked.clone().into()).await;
    for (name, ev) in [("P2", &mut ev2), ("P3", &mut ev3)] {
        if wait_ev(ev, 5, |e| matches!(e, Ev::DialogueChoicePicked(p) if p == &picked)).await.is_none() {
            flow5_ok = false;
            rep.errors.push(format!("flow5 {name} missing DialogueChoicePicked"));
        }
    }
    // P2 opts out of listening.
    let _ = p2
        .send_world(pb::DialogueListenToggle { session_id: sid, npc_ref: orgnar, player_id: 0, listening: false }.into())
        .await;
    if wait_ev(&mut ev2, 5, |e| matches!(e, Ev::DialogueListenToggle(t) if t.session_id == sid && t.player_id == p2_id && !t.listening)).await.is_none() {
        flow5_ok = false;
        rep.errors.push("flow5 P2 missing opt-out DialogueListenToggle confirmation".into());
    }
    // P1 sends DialogueLine #3 -> P3 MUST receive it, P2 MUST NOT receive it!
    let _ = p1
        .send_world(
            pb::DialogueLine {
                session_id: sid,
                npc_ref: orgnar,
                speaker_player_id: p1_id,
                topic_form: fr(0x7003),
                topic_info_form: fr(0x8003),
                response_index: 0,
                subtitle_text: "She's right through that door on the left.".into(),
                duration_ms: 2100,
                emotion_type: 0,
            }
            .into(),
        )
        .await;
    if wait_ev(&mut ev3, 5, |e| matches!(e, Ev::DialogueLine(l) if l.subtitle_text.contains("through that door"))).await.is_none() {
        flow5_ok = false;
        rep.errors.push("flow5 P3 missing DialogueLine #3 after P2 opt-out".into());
    }
    // Confirm P2 does NOT receive DialogueLine #3 within a short quiet window.
    let leaked_to_p2 = wait_ev(&mut ev2, 1, |e| matches!(e, Ev::DialogueLine(l) if l.subtitle_text.contains("through that door"))).await;
    if leaked_to_p2.is_some() {
        flow5_ok = false;
        rep.errors.push("flow5 P2 received DialogueLine #3 despite opting out".into());
    }
    rep.check("flow5_choice_picked_and_listen_opt_out", flow5_ok, format!("ok={flow5_ok}"));

    // ------------------------------------------------------------------
    // Flow 6: P1 disconnects -> DialogueSessionEnd broadcast, lock freed, P2 starts new session!
    // ------------------------------------------------------------------
    let mut flow6_ok = true;
    p1.close(0);
    drop(p1);
    drop(ev1);
    for (name, ev) in [("P2", &mut ev2), ("P3", &mut ev3)] {
        if wait_ev(ev, 5, |e| matches!(e, Ev::DialogueSessionEnd(end) if end.session_id == sid && end.npc_ref == orgnar && end.speaker_player_id == p1_id)).await.is_none() {
            flow6_ok = false;
            rep.errors.push(format!("flow6 {name} missing DialogueSessionEnd on P1 disconnect"));
        }
    }
    // P2 immediately locks Orgnar & starts a brand-new conversation with monotonic session_id > sid!
    let _ = p2.send_world(pb::DialogueLockRequest { npc_ref: orgnar, requester: 0 }.into()).await;
    if wait_ev(&mut ev2, 5, |e| matches!(e, Ev::DialogueLockGrant(g) if g.granted && g.player_id == p2_id)).await.is_none() {
        flow6_ok = false;
        rep.errors.push("flow6 P2 did not receive DialogueLockGrant after P1 disconnect".into());
    }
    let _ = p2
        .send_world(
            pb::DialogueSessionStart {
                session_id: 0,
                npc_ref: orgnar,
                speaker_player_id: p2_id,
                npc_name: "Orgnar".into(),
                listener_player_ids: vec![],
                auto_listen_nearby: false,
            }
            .into(),
        )
        .await;
    let sid2 = match wait_ev(&mut ev2, 5, |e| matches!(e, Ev::DialogueSessionStart(s) if s.speaker_player_id == p2_id && s.session_id > sid)).await {
        Some(Ev::DialogueSessionStart(s)) => s.session_id,
        _ => {
            flow6_ok = false;
            rep.errors.push("flow6 P2 did not start new BG3 dialogue session after P1 disconnect".into());
            0
        }
    };
    let _ = p2.send_world(pb::DialogueSessionEnd { session_id: sid2, npc_ref: orgnar, speaker_player_id: p2_id }.into()).await;
    let _ = wait_ev(&mut ev3, 5, |e| matches!(e, Ev::DialogueSessionEnd(e) if e.session_id == sid2)).await;
    rep.check("flow6_disconnect_ends_session_and_p2_restarts", flow6_ok, format!("sid1={sid} sid2={sid2}"));
    rep.check("no_errors", rep.errors.is_empty(), rep.errors.len());

    p2.close(0);
    p3.close(0);
    rep.duration_s = t0.elapsed().as_secs_f64();
    rep.pass = rep.checks.iter().all(|c| c.pass);
    rep
}
