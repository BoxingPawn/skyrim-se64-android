//! Simulated players and the scenario runner with its acceptance checks.

use crate::client::{local_us, player_state, Client, ClientOpts, Cred, Ev};
use crate::impair::ImpairCfg;
use coop_proto::datagram::{self, Body, Datagram, Header, NpcEntry, Tag};
use coop_proto::model::QuestModel;
use coop_proto::msg::Msg;
use coop_proto::pb;
use prost::Message;
use rand::Rng;
use std::collections::{HashMap, VecDeque};
use std::net::SocketAddr;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use tokio::sync::mpsc;

const SNAP_MAGIC: &[u8; 12] = b"SE64BOTSNAP1";
pub const TEST_CELL: u32 = 0x3c; // a worldspace id; all bots share it
pub const LOOT_CONTAINER: u32 = 0x000b_0071;
pub const GOLD: u32 = 0xf;

/// Bot "world snapshot": magic | u64 covers_delta_seq | u32 len | QuestSnapshot | random padding.
pub fn make_bot_snapshot(model: &QuestModel, covers: u64, size: usize) -> Vec<u8> {
    let q = model.to_snapshot().encode_to_vec();
    let mut v = Vec::with_capacity(size.max(24 + q.len()));
    v.extend_from_slice(SNAP_MAGIC);
    v.extend_from_slice(&covers.to_le_bytes());
    v.extend_from_slice(&(q.len() as u32).to_le_bytes());
    v.extend_from_slice(&q);
    let mut rng = rand::thread_rng();
    while v.len() < size {
        v.push(rng.gen());
    }
    v
}

pub fn parse_bot_snapshot(b: &[u8]) -> Option<(QuestModel, u64)> {
    if b.len() < 24 || &b[..12] != SNAP_MAGIC {
        return None;
    }
    let covers = u64::from_le_bytes(b[12..20].try_into().ok()?);
    let len = u32::from_le_bytes(b[20..24].try_into().ok()?) as usize;
    let q = pb::QuestSnapshot::decode(b.get(24..24 + len)?).ok()?;
    let mut m = QuestModel::default();
    m.apply_snapshot(&q);
    Some((m, covers))
}

fn fr(id: u32) -> Option<pb::FormRef> {
    Some(pb::FormRef { form_id: id, plugin_index: 0 })
}

#[derive(Clone, Debug)]
pub enum Cmd {
    /// Drop the connection without Leave (TIMEOUT for guests), then rejoin after `after`.
    Rejoin { after: Duration },
    /// Simulated crash: blackhole; the bot stays dead.
    Crash,
    /// Graceful Leave; the authority checkpoints and hands over first.
    Leave,
    /// New local UDP port (QUIC migration).
    Rebind,
    OpenContainer,
    /// Upload a checkpoint now (authority only).
    Checkpoint,
}

/// What the runner records about one bot (for the delivery and timing checks).
#[derive(Default)]
pub struct Rec {
    pub name: String,
    pub pid: u32,
    pub token: Option<[u8; 32]>,
    /// (local_us, tick) of every PlayerState sent.
    pub sends: Vec<(u64, u32)>,
    /// Connected intervals (local_us start, end) where the bot was alive (not blackholed).
    pub alive: Vec<(u64, Option<u64>)>,
    pub crashed_at: Option<Instant>,
    pub leave_at: Option<Instant>,
    pub kicked: Option<String>,
    pub clients: Vec<Arc<Mutex<crate::client::CState>>>,
    pub errors: Vec<String>,
    pub uploads_committed: u64,
    pub handover_release_ms: Vec<u64>,
    pub rejoined_snapshot_ok: Option<bool>,
    /// When the bot actually went silent (crash / drop), for the hand-over timing checks.
    pub dropped_at: Vec<Instant>,
    /// When AuthorityReleased was sent.
    pub released_at: Vec<Instant>,
    /// Grant IDs acknowledged via ItemGrantAck.
    pub grants_acked: Vec<u64>,
}

pub struct BotSpec {
    pub name: String,
    pub device_score: u32,
    pub can_be_authority: bool,
    pub cred: Cred,
    pub impair: ImpairCfg,
    pub snapshot_size: usize,
    /// Upload a checkpoint every N seconds while authority (0 = only on hand-over).
    pub checkpoint_every_s: u64,
    pub world_host: bool,
    /// Optional path to persist the latest rotated 64-hex player token across runs.
    pub token_file: Option<std::path::PathBuf>,
}

pub struct BotCtx {
    pub server: SocketAddr,
    pub fingerprint: String,
    pub world: String,
    pub compat: [u8; 32],
}

/// Run one bot until `until` or until it crashes/leaves for good.
pub async fn run_bot(spec: BotSpec, ctx: Arc<BotCtx>, rec: Arc<Mutex<Rec>>, mut cmds: mpsc::UnboundedReceiver<Cmd>, until: Instant) {
    let mut cred = spec.cred.clone();
    let mut tick: u32 = 0;
    let mut equip_rev: u32 = 0;
    let mut rejoin_at: Option<Instant> = None;
    'outer: loop {
        if Instant::now() >= until {
            break;
        }
        if let Some(t) = rejoin_at.take() {
            tokio::time::sleep_until(t.into()).await;
        }
        let opts = ClientOpts {
            server: ctx.server,
            fingerprint: ctx.fingerprint.clone(),
            name: spec.name.clone(),
            platform: if spec.world_host { "linux-x86_64-worldhost".into() } else { "bot".into() },
            device_score: spec.device_score,
            can_be_authority: spec.can_be_authority,
            world: ctx.world.clone(),
            compat: ctx.compat,
            cred: cred.clone(),
            impair: spec.impair.clone(),
        };
        let (client, evs) = match Client::connect(opts).await {
            Ok(c) => c,
            Err(e) => {
                rec.lock().unwrap().errors.push(format!("connect: {e:#}"));
                tokio::time::sleep(Duration::from_millis(500)).await;
                if rec.lock().unwrap().errors.len() > 20 {
                    break;
                }
                continue;
            }
        };
        let rejoined = {
            let mut r = rec.lock().unwrap();
            let rejoined = !r.clients.is_empty();
            r.pid = client.pid();
            if let Some(t) = client.token() {
                r.token = Some(t);
                cred = Cred::Token(t);
                if let Some(tf) = &spec.token_file {
                    if let Err(e) = std::fs::write(tf, format!("{}\n", hex::encode(t))) {
                        r.errors.push(format!("write token_file {}: {e}", tf.display()));
                    }
                }
            }
            r.alive.push((local_us(), None));
            r.clients.push(client.st.clone());
            rejoined
        };
        let mut b = Driver {
            c: Arc::new(client),
            ckpt_tx: None,
            release: Arc::new(Mutex::new(None)),
            evs,
            pending: VecDeque::new(),
            spec: &spec,
            loaded: false,
            quest_next: HashMap::new(),
            pickups: HashMap::new(),
            npc_health: HashMap::new(),
            container_gold: HashMap::new(),
        };
        // Late join: download the snapshot (delta tail arrives on its own), then JoinReady.
        b.c.send_control(pb::SnapshotRequest { have_rev: 0, have_sha: vec![], offset: 0 }.into()).await.ok();
        b.wait(Duration::from_secs(20), |e| matches!(e, Ev::SnapshotDone)).await;
        b.c.send_control(pb::JoinReady {}.into()).await.ok();
        b.loaded = true;
        if rejoined {
            let ok = {
                let s = b.c.st.lock().unwrap();
                s.offer.as_ref().map(|o| o.rev == 0 || s.snapshot.as_ref().map(|x| x.0 == o.rev).unwrap_or(false)).unwrap_or(false)
            };
            rec.lock().unwrap().rejoined_snapshot_ok = Some(ok);
        }
        b.c.send_world(
            pb::CharacterAppearance { race: fr(0x13746), female: false, weight: 50.0, height: 1.0, name: spec.name.clone(), blob_version: 1, ..Default::default() }
                .into(),
        )
        .await
        .ok();
        let mut ps = tokio::time::interval(Duration::from_millis(50));
        let mut sec = tokio::time::interval(Duration::from_millis(250));
        let mut npc = tokio::time::interval(Duration::from_millis(100));
        for i in [&mut ps, &mut sec, &mut npc] {
            i.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Skip);
        }
        let mut n_sec: u64 = 0;
        let started = Instant::now();
        let mut last_checkpoint = Instant::now();
        loop {
            if Instant::now() >= until {
                break 'outer;
            }
            if b.c.is_closed() {
                let why = b.c.st.lock().unwrap().closed.clone().unwrap_or_default();
                let kicked = {
                    let mut r = rec.lock().unwrap();
                    if let Some(a) = r.alive.last_mut() {
                        a.1.get_or_insert(local_us());
                    }
                    if r.leave_at.is_none() && r.crashed_at.is_none() && rejoin_at.is_none() {
                        r.kicked = Some(why);
                        true
                    } else {
                        false
                    }
                };
                if kicked {
                    break 'outer;
                }
                if rejoin_at.is_some() {
                    continue 'outer;
                }
                break 'outer;
            }
            // Queued events first.
            while let Some(e) = b.pending.pop_front() {
                b.on_event(e, &rec).await;
            }
            tokio::select! {
                _ = ps.tick() => {
                    tick += 1;
                    let t = tick as f32 * 0.05;
                    let pos = [1000.0 + 300.0 * t.cos(), -2000.0 + 300.0 * t.sin(), 50.0];
                    let now = b.c.st.lock().unwrap().server_now_us();
                    if b.c.send_datagram(&player_state(b.c.welcome.slot, tick, now, pos, TEST_CELL)) {
                        rec.lock().unwrap().sends.push((local_us(), tick));
                    }
                }
                _ = npc.tick() => {
                    if b.c.is_authority() && b.loaded {
                        b.send_npcs(tick);
                    }
                }
                _ = sec.tick() => {
                    n_sec += 1;
                    let first5 = started.elapsed() < Duration::from_secs(5);
                    if first5 || n_sec % 4 == 0 { b.c.clock_ping(); }
                    if n_sec % 4 == 0 {
                        // 1 Hz player-owned world events.
                        equip_rev += 1;
                        let _ = b.c.send_world(pb::Equipment { player_id: 0, right: fr(0x12eb7), left: None, ammo: None, shout: None, armor: vec![pb::FormRef { form_id: 0x12e46, plugin_index: 0 }], revision: equip_rev }.into()).await;
                    }
                    if n_sec % 8 == 2 {
                        let _ = b.c.send_world(pb::SpellCast { caster: 0, spell: fr(0x12fcd), hand: 1, phase: 0, target_pos: Some(pb::Vec3 { x: 1.0, y: 2.0, z: 3.0 }), target: 0, tick }.into()).await;
                    }
                    if n_sec % 12 == 5 && !b.c.is_authority() {
                        let _ = b.c.send_world(pb::HitRequest { attacker: 0, target: 9000 + (n_sec % 4) as u32, weapon_or_spell: fr(0x12eb7), damage_local_estimate: 7.5, flags: 0, tick }.into()).await;
                    }
                    if n_sec % 40 == 7 {
                        let _ = b.c.send_chat(pb::Chat { player_id: 0, text: format!("hello from {}", spec.name) }.into()).await;
                    }
                    if b.c.is_authority() && b.loaded {
                        if n_sec % 8 == 0 {
                            let _ = b.c.send_world(pb::WorldTime { game_hour: (n_sec as f32 / 40.0) % 24.0, days_passed: 3, timescale: 20.0, weather: fr(0x10a241), weather_override: None }.into()).await;
                        }
                        if n_sec % 20 == 3 {
                            b.advance_quest().await;
                        }
                        if n_sec % 12 == 6 {
                            let _ = b.c.send_world(pb::GlobalVar { global: fr(0x38), value: n_sec as f32 }.into()).await;
                        }
                        if spec.checkpoint_every_s > 0 && last_checkpoint.elapsed() >= Duration::from_secs(spec.checkpoint_every_s) {
                            last_checkpoint = Instant::now();
                            b.spawn_checkpoint(&rec);
                        }
                    }
                }
                e = b.evs.recv() => {
                    if let Some(e) = e {
                        // Upload acks go to a running checkpoint task.
                        let fwd = matches!(e, Ev::UploadAck(_) | Ev::Committed(_) | Ev::Notice(_));
                        match (&b.ckpt_tx, fwd) {
                            (Some(tx), true) if !tx.is_closed() => { let _ = tx.send(e); }
                            _ => b.on_event(e, &rec).await,
                        }
                    }
                }
                c = cmds.recv() => {
                    let Some(c) = c else { continue };
                    match c {
                        Cmd::Rejoin { after } => {
                            rejoin_at = Some(Instant::now() + after);
                            {
                                let mut r = rec.lock().unwrap();
                                if let Some(a) = r.alive.last_mut() { a.1 = Some(local_us()); }
                                r.dropped_at.push(Instant::now());
                            }
                            // Silent drop: the server sees a timeout (TIMEOUT), like a lost phone.
                            b.c.blackhole();
                            drop(b);
                            continue 'outer;
                        }
                        Cmd::Crash => {
                            {
                                let mut r = rec.lock().unwrap();
                                if let Some(a) = r.alive.last_mut() { a.1 = Some(local_us()); }
                                r.crashed_at = Some(Instant::now());
                                r.dropped_at.push(Instant::now());
                            }
                            b.c.blackhole();
                            // Keep the dead connection object until the end (no close frame escapes).
                            tokio::time::sleep_until(until.into()).await;
                            break 'outer;
                        }
                        Cmd::Leave => {
                            rec.lock().unwrap().leave_at = Some(Instant::now());
                            let _ = b.c.send_control(pb::Leave { reason: 0 }.into()).await;
                            if !b.c.is_authority() {
                                tokio::time::sleep(Duration::from_millis(300)).await;
                                let mut r = rec.lock().unwrap();
                                if let Some(a) = r.alive.last_mut() { a.1 = Some(local_us()); }
                                break 'outer;
                            }
                            // The authority continues until the hand-over event closes it.
                        }
                        Cmd::Rebind => {
                            if let Err(e) = b.c.rebind() { rec.lock().unwrap().errors.push(format!("rebind: {e}")); }
                        }
                        Cmd::OpenContainer => {
                            let _ = b.c.send_world(pb::ContainerOpenRequest { container: fr(LOOT_CONTAINER), requester: 0 }.into()).await;
                        }
                        Cmd::Checkpoint => {
                            if b.c.is_authority() { b.spawn_checkpoint(&rec); }
                        }
                    }
                }
            }
        }
    }
    let mut r = rec.lock().unwrap();
    if let Some(a) = r.alive.last_mut() {
        a.1.get_or_insert(local_us());
    }
}

struct Driver<'a> {
    c: Arc<Client>,
    ckpt_tx: Option<mpsc::UnboundedSender<Ev>>,
    /// Set by AuthorityHandoverBegin: (lease_epoch, leaving). Sent after the checkpoint.
    release: Arc<Mutex<Option<(u64, bool)>>>,
    evs: mpsc::UnboundedReceiver<Ev>,
    pending: VecDeque<Ev>,
    spec: &'a BotSpec,
    loaded: bool,
    quest_next: HashMap<u32, u32>,
    pickups: HashMap<u32, u32>,
    npc_health: HashMap<u32, f32>,
    /// Authority-side remaining item count per shared container (prevents duplicate loot).
    container_gold: HashMap<u32, i32>,
}

impl Driver<'_> {
    /// Wait for a matching event; others are queued for later.
    async fn wait(&mut self, timeout: Duration, pred: impl Fn(&Ev) -> bool) -> Option<Ev> {
        if let Some(pos) = self.pending.iter().position(&pred) {
            return self.pending.remove(pos);
        }
        let deadline = Instant::now() + timeout;
        loop {
            let left = deadline.saturating_duration_since(Instant::now());
            if left.is_zero() || self.c.is_closed() {
                return None;
            }
            match tokio::time::timeout(left.min(Duration::from_millis(200)), self.evs.recv()).await {
                Ok(Some(e)) => {
                    if pred(&e) {
                        return Some(e);
                    }
                    self.pending.push_back(e);
                }
                Ok(None) => return None,
                Err(_) => {}
            }
        }
    }

    fn send_npcs(&self, tick: u32) {
        let t = tick as f32 * 0.02;
        let all: Vec<NpcEntry> = (0..32u32)
            .map(|i| NpcEntry {
                net_id: 9000 + i,
                state: datagram::PlayerState {
                    sample_time_us: 0,
                    cell: TEST_CELL,
                    pos: [i as f32 * 10.0 + t.sin(), 50.0, 0.0],
                    rot_z: t,
                    health_pct: 10000,
                    magicka_pct: 10000,
                    stamina_pct: 10000,
                    ..Default::default()
                },
            })
            .collect();
        for chunk in all.chunks(datagram::MAX_NPCS_PER_DATAGRAM) {
            self.c.send_datagram(&Datagram {
                header: Header { tag: Tag::NpcState, proto_minor: 0, sender_slot: 0, tick },
                body: Body::NpcState(chunk.to_vec()),
            });
        }
    }

    async fn advance_quest(&mut self) {
        // Continue from the replicated model so a new authority picks up where the last stopped.
        let model = self.c.st.lock().unwrap().quest_model();
        let q = 0x0003_372b; // a quest id (numbers only)
        let next = model.max_stage(&fr(q)).map(|s| s + 10).unwrap_or(10);
        let n = self.quest_next.entry(q).or_insert(next);
        *n = (*n).max(next);
        let stage = *n;
        *n += 10;
        let _ = self.c.send_world(pb::QuestStage { quest: fr(q), stage, delta_seq: 0 }.into()).await;
        let _ = self.c.send_world(pb::QuestObjective { quest: fr(q), objective: stage, state: 1 }.into()).await;
    }

    /// Upload a checkpoint in the background (the bot keeps sending state meanwhile).
    fn spawn_checkpoint(&mut self, rec: &Arc<Mutex<Rec>>) {
        if self.ckpt_tx.as_ref().map(|t| !t.is_closed()).unwrap_or(false) {
            return; // one at a time; a pending release is sent when it ends
        }
        let (tx, rx) = mpsc::unbounded_channel();
        self.ckpt_tx = Some(tx);
        let (c, rec, release, size) = (self.c.clone(), rec.clone(), self.release.clone(), self.spec.snapshot_size);
        tokio::spawn(async move {
            let t0 = Instant::now();
            let rev = checkpoint(&c, rx, size).await;
            if rev.is_some() {
                rec.lock().unwrap().uploads_committed += 1;
            }
            let rel = release.lock().unwrap().take();
            if let Some((epoch, leaving)) = rel {
                let fin = c.st.lock().unwrap().last_delta;
                let _ = c
                    .send_control(pb::AuthorityReleased { lease_epoch: epoch, final_delta_seq: fin, checkpoint_rev: rev.unwrap_or(0) }.into())
                    .await;
                {
                    let mut r = rec.lock().unwrap();
                    r.handover_release_ms.push(t0.elapsed().as_millis() as u64);
                    r.released_at.push(Instant::now());
                }
                if leaving {
                    tokio::time::sleep(Duration::from_millis(200)).await;
                    c.close(0);
                }
            }
        });
    }

    async fn on_event(&mut self, e: Ev, rec: &Arc<Mutex<Rec>>) {
        match e {
            Ev::Grant(g) => {
                if g.load_snapshot_first {
                    let have = self.c.st.lock().unwrap().snapshot.is_some();
                    if !have {
                        let _ = self.c.send_control(pb::SnapshotRequest { have_rev: 0, have_sha: vec![], offset: 0 }.into()).await;
                        self.wait(Duration::from_secs(20), |e| matches!(e, Ev::SnapshotDone)).await;
                    }
                }
            }
            Ev::HandoverBegin(h) => {
                let leaving = rec.lock().unwrap().leave_at.is_some();
                *self.release.lock().unwrap() = Some((h.lease_epoch, leaving));
                self.spawn_checkpoint(rec);
            }
            Ev::Request(env, m) => {
                if !self.c.is_authority() {
                    return;
                }
                let requester = env.sender_player_id;
                match m {
                    Msg::ContainerOpenRequest(r) => {
                        let cid = r.container.as_ref().map(|f| f.form_id).unwrap_or(0);
                        let left = *self.container_gold.entry(cid).or_insert(1);
                        let contents = if left > 0 {
                            vec![pb::InvItem { form: fr(GOLD), count: left, extra: vec![], quest_item: false }]
                        } else {
                            vec![]
                        };
                        let _ = self
                            .c
                            .send_world(
                                pb::ContainerLease {
                                    container: r.container,
                                    holder: requester,
                                    granted: true,
                                    revision: 1,
                                    contents,
                                    requester,
                                }
                                .into(),
                            )
                            .await;
                    }
                    Msg::ContainerDelta(d) => {
                        // Apply against the authority's container inventory and publish as a delta
                        // only while items remain (prevents duplication on sequential opens).
                        let cid = d.container.as_ref().map(|f| f.form_id).unwrap_or(0);
                        let left = self.container_gold.entry(cid).or_insert(1);
                        let take: i32 = d.items.iter().filter(|i| i.delta < 0).map(|i| -i.delta).sum();
                        if take > 0 && *left >= take {
                            *left -= take;
                            let _ = self.c.send_world(pb::ContainerDelta { by_player: requester, ..d }.into()).await;
                        }
                    }
                    Msg::ActivateRequest(a) => {
                        let _ = self.c.send_world(pb::ActivateResult { r#ref: a.r#ref, allowed: true, new_state: 1, requester }.into()).await;
                    }
                    Msg::PickupRequest(p) => {
                        let k = p.world_ref.as_ref().map(|f| f.form_id).unwrap_or(0);
                        let first = *self.pickups.entry(k).or_insert(requester);
                        let _ = self.c.send_world(pb::PickupResult { world_ref: p.world_ref, granted: first == requester, to_player: first }.into()).await;
                    }
                    Msg::HitRequest(h) => {
                        let hp = self.npc_health.entry(h.target).or_insert(100.0);
                        *hp = (*hp - h.damage_local_estimate).max(0.0);
                        let v = *hp;
                        let _ = self.c.send_world(pb::HealthUpdate { target: h.target, health: v, health_max: 100.0, tick: h.tick }.into()).await;
                    }
                    Msg::DialogueLockRequest(d) => {
                        let _ = self.c.send_world(pb::DialogueLockGrant { npc_ref: d.npc_ref, player_id: requester, granted: true }.into()).await;
                    }
                    _ => {}
                }
            }
            Ev::Lease(l) => {
                // Lease holder for our own container lease: take one item if available, then close.
                let me = self.c.pid();
                if l.granted && l.holder == me {
                    let cid = l.container.as_ref().map(|f| f.form_id).unwrap_or(0);
                    let should_take = if self.c.is_authority() {
                        // When the authority opens a container itself, the server broadcasts
                        // ContainerLease directly with empty contents (the authority owns the
                        // world and already knows the contents locally).
                        let left = self.container_gold.entry(cid).or_insert(1);
                        if *left > 0 {
                            *left -= 1;
                            true
                        } else {
                            false
                        }
                    } else {
                        !l.contents.is_empty()
                    };
                    if should_take {
                        let _ = self
                            .c
                            .send_world(
                                pb::ContainerDelta {
                                    container: l.container,
                                    items: vec![pb::ItemDelta { item: fr(GOLD), delta: -1, extra: vec![] }],
                                    by_player: 0,
                                    revision: 2,
                                }
                                .into(),
                            )
                            .await;
                    }
                    // Hold the lease briefly before closing so concurrent openers under impaired
                    // latency/loss overlap on the server lease table, without blocking on_event.
                    let c = self.c.clone();
                    let container = l.container;
                    tokio::spawn(async move {
                        tokio::time::sleep(Duration::from_millis(1500)).await;
                        let _ = c.send_world(pb::ContainerClose { container, revision: 2, by_player: 0 }.into()).await;
                    });
                }
            }
            Ev::ItemGrant(g) => {
                tracing::info!(
                    bot = %self.spec.name,
                    player_id = self.c.pid(),
                    grant_id = g.grant_id,
                    form_id = g.item.as_ref().map(|f| f.form_id).unwrap_or(0),
                    count = g.count,
                    source = g.source,
                    client_grant_key = g.client_grant_key,
                    "received ItemGrant; sending ItemGrantAck"
                );
                if self.c.send_world(pb::ItemGrantAck { grant_id: g.grant_id }.into()).await.is_ok() {
                    rec.lock().unwrap().grants_acked.push(g.grant_id);
                }
            }
            _ => {}
        }
    }
}


/// Checkpoint: SnapshotUploadBegin -> Ack -> bulk stream -> Committed.
async fn checkpoint(c: &Arc<Client>, mut rx: mpsc::UnboundedReceiver<Ev>, size: usize) -> Option<u64> {
    let (covers, snap, base, epoch) = {
        let s = c.st.lock().unwrap();
        let covers = s.last_delta;
        let model = s.quest_model();
        let base = s.info.as_ref().map(|i| i.snapshot_rev).unwrap_or(0);
        (covers, make_bot_snapshot(&model, covers, size), base, s.lease_epoch)
    };
    let sha = crate::sha256(&snap);
    let begin = pb::SnapshotUploadBegin {
        base_rev: base,
        lease_epoch: epoch,
        covers_delta_seq: covers,
        size: snap.len() as u64,
        sha: sha.to_vec(),
        game_time: Some(pb::GameTime { game_hour: 8.0, days_passed: 3 }),
        net_ids: vec![],
    };
    c.send_control(begin.into()).await.ok()?;
    let ack = loop {
        match tokio::time::timeout(Duration::from_secs(5), rx.recv()).await {
            Ok(Some(Ev::UploadAck(a))) => break a,
            Ok(Some(Ev::Notice(n))) if n.ref_type == pb::MsgType::SnapshotUploadBegin as u32 => return None,
            Ok(Some(_)) => continue,
            _ => return None,
        }
    };
    let off = ack.next_offset as usize;
    c.send_bulk(
        pb::BulkHeader {
            kind: pb::BulkKind::Snapshot as i32,
            sha256: sha.to_vec(),
            size: snap.len() as u64,
            chunk_size: ack.chunk_size,
            upload_id: ack.upload_id,
            offset: ack.next_offset,
            rev: 0,
        },
        &snap[off..],
    )
    .await
    .ok()?;
    loop {
        match tokio::time::timeout(Duration::from_secs(15), rx.recv()).await {
            Ok(Some(Ev::Committed(cm))) => return Some(cm.rev),
            Ok(Some(Ev::Notice(n))) if n.ref_type == pb::MsgType::SnapshotUploadBegin as u32 => return None,
            Ok(Some(_)) => continue,
            _ => return None,
        }
    }
}
