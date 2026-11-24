//! A headless protocol client: connects with certificate pinning, keeps the received state
//! that the scenario checks need, and exposes send helpers. This is also the reference for
//! the later C client (see docs/PROTOCOL.md).

use crate::impair::{ImpairCfg, ImpairSocket, Knobs};
use anyhow::{bail, Context, Result};
use bytes::Bytes;
use coop_proto::datagram::{self, Body, Datagram, Header, Tag};
use coop_proto::frame::{encode_frame, read_frame};
use coop_proto::model::QuestModel;
use coop_proto::msg::Msg;
use coop_proto::pb::{self, MsgType};
use coop_proto::Channel;
use prost::Message;
use rustls::client::danger::{HandshakeSignatureValid, ServerCertVerified, ServerCertVerifier};
use rustls::pki_types::{CertificateDer, ServerName, UnixTime};
use rustls::{DigitallySignedStruct, SignatureScheme};
use std::collections::{BTreeMap, BTreeSet, HashMap, VecDeque};
use std::net::SocketAddr;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, Instant};
use tokio::sync::mpsc;

/// Process-wide monotonic clock for the bots.
pub fn local_us() -> u64 {
    static T0: OnceLock<Instant> = OnceLock::new();
    T0.get_or_init(Instant::now).elapsed().as_micros() as u64
}

#[derive(Clone, Debug)]
pub struct InviteUri {
    pub addr: String,
    pub token: String,
    pub fingerprint: String,
    pub world: String,
}

/// Parse `se64coop://host:port/<token>?fp=<sha256hex>&w=<world>`.
pub fn parse_invite(uri: &str) -> Result<InviteUri> {
    let rest = uri.trim().strip_prefix("se64coop://").context("invite must start with se64coop://")?;
    let (addr, rest) = rest.split_once('/').context("missing token")?;
    let (token, query) = rest.split_once('?').unwrap_or((rest, ""));
    let mut fp = String::new();
    let mut world = String::new();
    for kv in query.split('&') {
        if let Some(v) = kv.strip_prefix("fp=") {
            fp = v.to_string();
        } else if let Some(v) = kv.strip_prefix("w=") {
            world = v.to_string();
        }
    }
    anyhow::ensure!(fp.len() == 64, "invite needs fp=<64 hex chars>");
    Ok(InviteUri { addr: addr.into(), token: token.into(), fingerprint: fp, world })
}

#[derive(Clone)]
pub enum Cred {
    Invite(String),
    Token([u8; 32]),
    Host(String),
}

#[derive(Clone)]
pub struct ClientOpts {
    pub server: SocketAddr,
    pub fingerprint: String,
    pub name: String,
    pub platform: String,
    pub device_score: u32,
    pub can_be_authority: bool,
    pub world: String,
    pub compat: [u8; 32],
    pub cred: Cred,
    pub impair: ImpairCfg,
}

/// Pins the server certificate by the SHA-256 of its DER encoding (from the invite URI).
#[derive(Debug)]
struct Pinned {
    fp: [u8; 32],
    algs: rustls::crypto::WebPkiSupportedAlgorithms,
}

impl ServerCertVerifier for Pinned {
    fn verify_server_cert(
        &self,
        end_entity: &CertificateDer<'_>,
        _intermediates: &[CertificateDer<'_>],
        _server_name: &ServerName<'_>,
        _ocsp: &[u8],
        _now: UnixTime,
    ) -> Result<ServerCertVerified, rustls::Error> {
        use sha2::Digest;
        let got: [u8; 32] = sha2::Sha256::digest(end_entity.as_ref()).into();
        if got == self.fp {
            Ok(ServerCertVerified::assertion())
        } else {
            Err(rustls::Error::General("server certificate fingerprint mismatch".into()))
        }
    }
    fn verify_tls12_signature(&self, _m: &[u8], _c: &CertificateDer<'_>, _d: &DigitallySignedStruct) -> Result<HandshakeSignatureValid, rustls::Error> {
        Err(rustls::Error::General("TLS 1.2 not allowed".into()))
    }
    fn verify_tls13_signature(&self, m: &[u8], c: &CertificateDer<'_>, d: &DigitallySignedStruct) -> Result<HandshakeSignatureValid, rustls::Error> {
        rustls::crypto::verify_tls13_signature(m, c, d, &self.algs)
    }
    fn supported_verify_schemes(&self) -> Vec<SignatureScheme> {
        self.algs.supported_schemes()
    }
}

pub fn client_config(fingerprint: &str) -> Result<quinn::ClientConfig> {
    let fp: [u8; 32] = hex::decode(fingerprint)?.try_into().map_err(|_| anyhow::anyhow!("fingerprint must be 32 bytes"))?;
    let provider = Arc::new(rustls::crypto::ring::default_provider());
    let algs = provider.signature_verification_algorithms;
    let mut tls = rustls::ClientConfig::builder_with_provider(provider)
        .with_protocol_versions(&[&rustls::version::TLS13])?
        .dangerous()
        .with_custom_certificate_verifier(Arc::new(Pinned { fp, algs }))
        .with_no_client_auth();
    tls.alpn_protocols = vec![coop_proto::ALPN.to_vec()];
    let qc = quinn::crypto::rustls::QuicClientConfig::try_from(tls)?;
    let mut cc = quinn::ClientConfig::new(Arc::new(qc));
    let mut t = quinn::TransportConfig::default();
    t.max_idle_timeout(Some(quinn::IdleTimeout::try_from(Duration::from_secs(5)).unwrap()));
    t.keep_alive_interval(Some(Duration::from_millis(1000)));
    t.datagram_receive_buffer_size(Some(512 * 1024));
    cc.transport_config(Arc::new(t));
    Ok(cc)
}

/// Things the bot driver reacts to.
#[derive(Debug)]
pub enum Ev {
    /// A message routed to this client because it is the authority (requests).
    Request(pb::Envelope, Msg),
    Grant(pb::AuthorityGrant),
    HandoverBegin(pb::AuthorityHandoverBegin),
    UploadAck(pb::SnapshotUploadAck),
    Committed(pb::SnapshotCommitted),
    Notice(pb::Notice),
    SnapshotDone,
    CharacterStored(u64),
    Character(pb::CharacterRecord),
    Lease(pb::ContainerLease),
    ItemGrant(pb::ItemGrant),
    PlayerDowned(pb::PlayerDowned),
    ReviveStart(pb::ReviveStart),
    ReviveCancel(pb::ReviveCancel),
    ReviveDone(pb::ReviveDone),
    PlayerOut(pb::PlayerOut),
    PartyWipe(pb::PartyWipe),
    DialogueLockGrant(pb::DialogueLockGrant),
    DialogueLockRelease(pb::DialogueLockRelease),
    DialogueTopic(pb::DialogueTopic),
    DialogueSessionStart(pb::DialogueSessionStart),
    DialogueLine(pb::DialogueLine),
    DialogueChoices(pb::DialogueChoices),
    DialogueVote(pb::DialogueVote),
    DialogueChoicePicked(pb::DialogueChoicePicked),
    DialogueListenToggle(pb::DialogueListenToggle),
    DialogueSessionEnd(pb::DialogueSessionEnd),
    LeashWarning(pb::LeashWarning),
    LeashCleared(pb::LeashCleared),
    JoinGroupOffer(pb::JoinGroupOffer),
    Equipment(pb::Equipment),
    CharacterAppearance(pb::CharacterAppearance),
    AnimEvent(pb::AnimEvent),
    SpellCast(pb::SpellCast),
}

#[derive(Default)]
pub struct CState {
    pub player_id: u32,
    pub slot: u32,
    pub authority: u32,
    pub lease_epoch: u64,
    pub info: Option<pb::WorldInfo>,
    pub slot_to_pid: HashMap<u32, u32>,
    /// All deltas received (DeltaTail + live), by delta_seq.
    pub deltas: BTreeMap<u64, pb::Envelope>,
    pub delta_from: Option<u64>,
    /// Last delta seq contained in the join-time DeltaTail.
    pub tail_last: Option<u64>,
    pub delta_gaps: u64,
    pub last_delta: u64,
    /// Per (sender, conn_gen): last seq seen on world / chat streams (order check).
    pub world_seq: HashMap<(u32, u32), u64>,
    pub chat_seq: HashMap<(u32, u32), u64>,
    pub seq_reorders: u64,
    pub chat_gaps: u64,
    pub chat_recv: u64,
    /// Equipment.revision per sender: broadcast-only R2 gap check.
    pub equip_rev: HashMap<u32, u32>,
    pub equip_gaps: u64,
    pub equip_recv: u64,
    /// PlayerState ticks received per sender player id.
    pub ps_ticks: HashMap<u32, Vec<u32>>,
    pub npc_datagrams: u64,
    pub e2e_latency_us: Vec<u32>,
    pub clock: VecDeque<i64>,
    pub notices: HashMap<i32, u64>,
    pub changes: Vec<(Instant, pb::AuthorityChanged)>,
    pub grants: Vec<(Instant, pb::AuthorityGrant)>,
    pub leases: Vec<pb::ContainerLease>,
    pub snapshot: Option<(u64, [u8; 32], Vec<u8>)>,
    pub snapshot_bad_sha: u64,
    pub offer: Option<pb::SnapshotOffer>,
    pub closed: Option<String>,
    pub joined_left: Vec<(Instant, Msg)>,
    pub grants_received: Vec<pb::ItemGrant>,
    pub seen_names: BTreeSet<String>,
    pub chat_messages: Vec<(u32, String)>,
    pub system_messages: Vec<String>,
    pub delta_senders: BTreeSet<u32>,
    pub party_wipes: Vec<pb::PartyWipe>,
    pub leash_warnings: Vec<pb::LeashWarning>,
    pub leash_clears: Vec<pb::LeashCleared>,
    pub join_group_offers: Vec<pb::JoinGroupOffer>,
    pub dialogue_grants: Vec<pb::DialogueLockGrant>,
    pub dialogue_topics: Vec<pb::DialogueTopic>,
}

impl CState {
    /// Clock offset estimate: median of the last 8 samples (server - local, microseconds).
    pub fn clock_offset_us(&self) -> Option<i64> {
        if self.clock.is_empty() {
            return None;
        }
        let mut v: Vec<i64> = self.clock.iter().copied().collect();
        v.sort();
        Some(v[v.len() / 2])
    }
    pub fn server_now_us(&self) -> u64 {
        (local_us() as i64 + self.clock_offset_us().unwrap_or(0)).max(0) as u64
    }

    /// Reconstructed quest state: snapshot model (bot snapshot format) + deltas after it.
    pub fn quest_model(&self) -> QuestModel {
        self.quest_model_upto(u64::MAX)
    }

    pub fn quest_model_upto(&self, upto: u64) -> QuestModel {
        let (mut m, covers) = self.snapshot.as_ref().and_then(|s| crate::bot::parse_bot_snapshot(&s.2)).unwrap_or_default();
        for (seq, env) in &self.deltas {
            if *seq <= covers {
                continue;
            }
            if *seq > upto {
                break;
            }
            apply_delta(&mut m, env);
        }
        m
    }
}

pub fn apply_delta(m: &mut QuestModel, env: &pb::Envelope) {
    match Msg::from_envelope(env) {
        Ok(Msg::QuestStage(q)) => m.apply_stage(&q.quest, q.stage),
        Ok(Msg::QuestObjective(o)) => m.apply_objective(&o.quest, o.objective, o.state),
        _ => {}
    }
}

pub struct Client {
    pub conn: quinn::Connection,
    pub endpoint: quinn::Endpoint,
    pub knobs: Arc<Knobs>,
    pub welcome: pb::Welcome,
    pub st: Arc<Mutex<CState>>,
    ctrl: tokio::sync::Mutex<(quinn::SendStream, u64)>,
    world: tokio::sync::Mutex<Option<(quinn::SendStream, u64)>>,
    chat: tokio::sync::Mutex<Option<(quinn::SendStream, u64)>>,
    tasks: Vec<tokio::task::JoinHandle<()>>,
    opts: ClientOpts,
    req_id: AtomicU64,
}

fn make_socket(knobs: &Arc<Knobs>, server: &SocketAddr) -> Result<Arc<ImpairSocket>> {
    let bind: SocketAddr = if server.is_ipv6() { "[::]:0".parse()? } else { "0.0.0.0:0".parse()? };
    let std_sock = std::net::UdpSocket::bind(bind)?;
    let inner = quinn::Runtime::wrap_udp_socket(&quinn::TokioRuntime, std_sock)?;
    Ok(ImpairSocket::new(inner, knobs.clone()))
}

impl Client {
    /// Connect, send Hello, wait for Welcome (or Reject).
    pub async fn connect(opts: ClientOpts) -> Result<(Client, mpsc::UnboundedReceiver<Ev>)> {
        let knobs = Knobs::new(&opts.impair);
        let sock = make_socket(&knobs, &opts.server)?;
        let mut endpoint = quinn::Endpoint::new_with_abstract_socket(quinn::EndpointConfig::default(), None, sock, Arc::new(quinn::TokioRuntime))?;
        endpoint.set_default_client_config(client_config(&opts.fingerprint)?);
        let conn = tokio::time::timeout(Duration::from_secs(10), endpoint.connect(opts.server, "se64coop")?)
            .await
            .context("connect timeout")??;
        let (mut send, mut recv) = conn.open_bi().await?;
        let cred = match &opts.cred {
            Cred::Invite(t) => pb::hello::Credential::InviteToken(t.clone()),
            Cred::Token(t) => pb::hello::Credential::PlayerToken(t.to_vec()),
            Cred::Host(t) => pb::hello::Credential::HostToken(t.clone()),
        };
        let hello: Msg = pb::Hello {
            proto_major: coop_proto::PROTOCOL_MAJOR,
            proto_minor: coop_proto::PROTOCOL_MINOR,
            world_compat_hash: opts.compat.to_vec(),
            platform: opts.platform.clone(),
            build_id: "coop-bot".into(),
            device_model: "bot".into(),
            device_score: opts.device_score,
            can_be_authority: opts.can_be_authority,
            display_name: opts.name.clone(),
            credential: Some(cred),
            world: opts.world.clone(),
            join_trigger: None,
        }
        .into();
        tokio::io::AsyncWriteExt::write_all(&mut send, &encode_frame(&hello.to_envelope(1))).await?;
        let (env, _) = tokio::time::timeout(Duration::from_secs(10), read_frame(&mut recv))
            .await
            .context("welcome timeout")??
            .context("stream closed before Welcome")?;
        let welcome = match Msg::from_envelope(&env)? {
            Msg::Welcome(w) => w,
            Msg::Reject(r) => bail!(
                "rejected: {} {}",
                pb::RejectCode::try_from(r.code).map(|c| c.as_str_name()).unwrap_or("?"),
                r.detail
            ),
            other => bail!("expected Welcome, got {:?}", other.msg_type()),
        };
        let st = Arc::new(Mutex::new(CState {
            player_id: welcome.player_id,
            slot: welcome.slot,
            info: welcome.world.clone(),
            ..Default::default()
        }));
        if let Some(i) = &welcome.world {
            let mut s = st.lock().unwrap();
            s.authority = i.authority_player_id;
            for m in &i.online {
                s.slot_to_pid.insert(m.slot, m.player_id);
                s.seen_names.insert(m.name.clone());
            }
        }
        let (etx, erx) = mpsc::unbounded_channel();
        let mut tasks = Vec::new();
        tasks.push(tokio::spawn(control_loop(recv, st.clone(), etx.clone())));
        tasks.push(tokio::spawn(uni_loop(conn.clone(), st.clone(), etx.clone())));
        tasks.push(tokio::spawn(dgram_loop(conn.clone(), st.clone())));
        {
            let st = st.clone();
            let c = conn.clone();
            tasks.push(tokio::spawn(async move {
                let e = c.closed().await;
                st.lock().unwrap().closed = Some(e.to_string());
            }));
        }
        Ok((
            Client {
                conn,
                endpoint,
                knobs,
                welcome,
                st,
                ctrl: tokio::sync::Mutex::new((send, 1)),
                world: tokio::sync::Mutex::new(None),
                chat: tokio::sync::Mutex::new(None),
                tasks,
                opts,
                req_id: AtomicU64::new(1),
            },
            erx,
        ))
    }

    pub fn token(&self) -> Option<[u8; 32]> {
        self.welcome.player_token.clone().try_into().ok()
    }
    pub fn pid(&self) -> u32 {
        self.welcome.player_id
    }
    pub fn is_closed(&self) -> bool {
        self.st.lock().unwrap().closed.is_some()
    }
    pub fn epoch(&self) -> u64 {
        self.st.lock().unwrap().lease_epoch
    }
    pub fn is_authority(&self) -> bool {
        let s = self.st.lock().unwrap();
        s.authority == s.player_id
    }

    pub async fn send_control(&self, m: Msg) -> Result<()> {
        let mut g = self.ctrl.lock().await;
        g.1 += 1;
        let env = m.to_envelope(g.1);
        tokio::io::AsyncWriteExt::write_all(&mut g.0, &encode_frame(&env)).await?;
        Ok(())
    }

    async fn send_on(&self, slot: &tokio::sync::Mutex<Option<(quinn::SendStream, u64)>>, ch: Channel, m: Msg, epoch: u64) -> Result<()> {
        let mut g = slot.lock().await;
        if g.is_none() {
            let mut s = self.conn.open_uni().await?;
            tokio::io::AsyncWriteExt::write_all(&mut s, &[ch as u8]).await?;
            *g = Some((s, 0));
        }
        let (s, seq) = g.as_mut().unwrap();
        *seq += 1;
        let mut env = m.to_envelope(*seq);
        env.lease_epoch = epoch;
        tokio::io::AsyncWriteExt::write_all(s, &encode_frame(&env)).await?;
        Ok(())
    }

    /// World-channel message; carries the current lease epoch (fencing).
    pub async fn send_world(&self, m: Msg) -> Result<()> {
        let e = self.epoch();
        self.send_on(&self.world, Channel::World, m, e).await
    }
    /// For tests: send with an explicit (possibly stale) lease epoch.
    pub async fn send_world_epoch(&self, m: Msg, epoch: u64) -> Result<()> {
        self.send_on(&self.world, Channel::World, m, epoch).await
    }
    pub async fn send_chat(&self, m: Msg) -> Result<()> {
        self.send_on(&self.chat, Channel::Chat, m, 0).await
    }
    /// Raw bytes on the world stream (abuse tests).
    pub async fn send_world_raw(&self, raw: &[u8]) -> Result<()> {
        let mut g = self.world.lock().await;
        if g.is_none() {
            let mut s = self.conn.open_uni().await?;
            tokio::io::AsyncWriteExt::write_all(&mut s, &[Channel::World as u8]).await?;
            *g = Some((s, 0));
        }
        tokio::io::AsyncWriteExt::write_all(&mut g.as_mut().unwrap().0, raw).await?;
        Ok(())
    }

    pub fn send_datagram(&self, d: &Datagram) -> bool {
        self.conn.send_datagram(Bytes::from(d.encode())).is_ok()
    }

    pub fn clock_ping(&self) {
        let d = Datagram {
            header: Header { tag: Tag::ClockPing, proto_minor: 0, sender_slot: 0, tick: 0 },
            body: Body::ClockPing { client_send_us: local_us() },
        };
        self.send_datagram(&d);
    }

    /// Upload a bulk stream: BulkHeader frame + raw bytes.
    pub async fn send_bulk(&self, header: pb::BulkHeader, data: &[u8]) -> Result<()> {
        let mut s = self.conn.open_uni().await?;
        tokio::io::AsyncWriteExt::write_all(&mut s, &[Channel::Bulk as u8]).await?;
        let h: Msg = header.into();
        tokio::io::AsyncWriteExt::write_all(&mut s, &encode_frame(&h.to_envelope(1))).await?;
        tokio::io::AsyncWriteExt::write_all(&mut s, data).await?;
        s.finish()?;
        let _ = tokio::time::timeout(Duration::from_secs(30), s.stopped()).await;
        Ok(())
    }

    pub async fn upload_character(&self, rec: pb::CharacterRecord, base_rev: u64) -> Result<()> {
        let body = pb::CharacterUpload { rec: Some(rec), base_rev }.encode_to_vec();
        let sha = crate::sha256(&body);
        self.send_bulk(
            pb::BulkHeader { kind: pb::BulkKind::Character as i32, sha256: sha.to_vec(), size: body.len() as u64, chunk_size: 0, upload_id: 0, offset: 0, rev: 0 },
            &body,
        )
        .await
    }

    pub fn next_request_id(&self) -> u64 {
        self.req_id.fetch_add(1, Ordering::Relaxed)
    }

    /// Rebind the UDP socket (new local port): QUIC connection migration / IP change.
    pub fn rebind(&self) -> Result<()> {
        let sock = make_socket(&self.knobs, &self.opts.server)?;
        self.endpoint.rebind_abstract(sock)?;
        Ok(())
    }

    /// Simulate a killed process: all packets vanish both ways.
    pub fn blackhole(&self) {
        self.knobs.blackhole.store(true, Ordering::Relaxed);
    }

    pub fn close(&self, code: u32) {
        self.conn.close(quinn::VarInt::from_u32(code), b"bye");
    }

    pub fn opts(&self) -> &ClientOpts {
        &self.opts
    }
}

impl Drop for Client {
    fn drop(&mut self) {
        for t in &self.tasks {
            t.abort();
        }
    }
}

fn track_order(map: &mut HashMap<(u32, u32), u64>, env: &pb::Envelope) -> (bool, bool) {
    let k = (env.sender_player_id, env.sender_conn_gen);
    let last = map.get(&k).copied();
    map.insert(k, env.seq);
    match last {
        Some(l) => (env.seq > l, env.seq == l + 1),
        None => (true, true),
    }
}

fn handle_msg(env: pb::Envelope, st: &Arc<Mutex<CState>>, ev: &mpsc::UnboundedSender<Ev>, stream: Option<Channel>) {
    let Ok(msg) = Msg::from_envelope(&env) else { return };
    let mut s = st.lock().unwrap();
    // Order checks for client-originated forwards.
    if env.sender_player_id != 0 {
        match stream {
            Some(Channel::World) => {
                let (ordered, _) = track_order(&mut s.world_seq, &env);
                if !ordered {
                    s.seq_reorders += 1;
                }
            }
            Some(Channel::Chat) => {
                let (ordered, contiguous) = track_order(&mut s.chat_seq, &env);
                if !ordered {
                    s.seq_reorders += 1;
                }
                if !contiguous {
                    s.chat_gaps += 1;
                }
            }
            _ => {}
        }
    }
    if env.delta_seq != 0 {
        if s.last_delta != 0 && env.delta_seq != s.last_delta + 1 {
            s.delta_gaps += 1;
        }
        if env.sender_player_id != 0 {
            s.delta_senders.insert(env.sender_player_id);
        }
        s.last_delta = env.delta_seq;
        s.deltas.insert(env.delta_seq, env.clone());
    }
    match msg {
        Msg::WorldInfo(i) => {
            s.authority = i.authority_player_id;
            for m in &i.online {
                s.slot_to_pid.insert(m.slot, m.player_id);
                s.seen_names.insert(m.name.clone());
            }
            s.info = Some(i);
        }
        Msg::PlayerJoined(j) => {
            if let Some(m) = &j.m {
                s.slot_to_pid.insert(m.slot, m.player_id);
                s.seen_names.insert(m.name.clone());
            }
            s.joined_left.push((Instant::now(), Msg::PlayerJoined(j)));
        }
        Msg::PlayerLeft(l) => s.joined_left.push((Instant::now(), Msg::PlayerLeft(l))),
        Msg::AuthorityGrant(g) => {
            s.lease_epoch = g.lease_epoch;
            s.authority = s.player_id;
            s.grants.push((Instant::now(), g.clone()));
            let _ = ev.send(Ev::Grant(g));
        }
        Msg::AuthorityChanged(c) => {
            s.authority = c.new_authority;
            if c.new_authority != s.player_id {
                // Lost the lease (or never had it): world mutation stops.
                if s.lease_epoch < c.lease_epoch {
                    s.lease_epoch = 0;
                }
            }
            s.changes.push((Instant::now(), c));
        }
        Msg::AuthorityHandoverBegin(h) => {
            let _ = ev.send(Ev::HandoverBegin(h));
        }
        Msg::SnapshotUploadAck(a) => {
            let _ = ev.send(Ev::UploadAck(a));
        }
        Msg::SnapshotCommitted(c) => {
            let _ = ev.send(Ev::Committed(c));
        }
        Msg::SnapshotOffer(o) => {
            if o.up_to_date {
                let _ = ev.send(Ev::SnapshotDone);
            }
            s.offer = Some(o);
        }
        Msg::CharacterStored(c) => {
            let _ = ev.send(Ev::CharacterStored(c.rev));
        }
        Msg::Notice(n) => {
            *s.notices.entry(n.code).or_default() += 1;
            let _ = ev.send(Ev::Notice(n));
        }
        Msg::DeltaTail(t) => {
            if s.delta_from.is_none() {
                s.delta_from = Some(t.from_seq);
            }
            let is_last = t.last;
            for d in t.deltas {
                if s.last_delta != 0 && d.delta_seq != s.last_delta + 1 {
                    s.delta_gaps += 1;
                }
                if d.sender_player_id != 0 {
                    s.delta_senders.insert(d.sender_player_id);
                }
                s.last_delta = d.delta_seq;
                s.deltas.insert(d.delta_seq, d);
            }
            if is_last && s.tail_last.is_none() {
                s.tail_last = Some(s.last_delta);
            }
        }
        Msg::Equipment(e) => {
            s.equip_recv += 1;
            let prev = s.equip_rev.insert(e.player_id, e.revision);
            if let Some(p) = prev {
                if e.revision != p + 1 {
                    s.equip_gaps += 1;
                }
            }
            let _ = ev.send(Ev::Equipment(e));
        }
        Msg::CharacterAppearance(a) => {
            let _ = ev.send(Ev::CharacterAppearance(a));
        }
        Msg::AnimEvent(a) => {
            let _ = ev.send(Ev::AnimEvent(a));
        }
        Msg::SpellCast(sc) => {
            let _ = ev.send(Ev::SpellCast(sc));
        }
        Msg::Chat(c) => {
            s.chat_recv += 1;
            if c.player_id == 0 {
                if s.system_messages.len() < 256 {
                    s.system_messages.push(c.text);
                }
            } else if s.chat_messages.len() < 256 {
                s.chat_messages.push((c.player_id, c.text));
            }
        }
        Msg::ContainerLease(l) => {
            s.leases.push(l.clone());
            let _ = ev.send(Ev::Lease(l));
        }
        m @ (Msg::HitRequest(_)
        | Msg::ActivateRequest(_)
        | Msg::PickupRequest(_)
        | Msg::DialogueLockRequest(_)
        | Msg::QuestStageRequest(_)
        | Msg::ContainerOpenRequest(_)) => {
            let _ = ev.send(Ev::Request(env, m));
        }
        Msg::ContainerDelta(d) if env.delta_seq == 0 => {
            let _ = ev.send(Ev::Request(env, Msg::ContainerDelta(d)));
        }
        Msg::ItemGrant(g) => {
            s.grants_received.push(g.clone());
            let _ = ev.send(Ev::ItemGrant(g));
        }
        Msg::PlayerDowned(d) => {
            let _ = ev.send(Ev::PlayerDowned(d));
        }
        Msg::ReviveStart(r) => {
            let _ = ev.send(Ev::ReviveStart(r));
        }
        Msg::ReviveCancel(r) => {
            let _ = ev.send(Ev::ReviveCancel(r));
        }
        Msg::ReviveDone(r) => {
            let _ = ev.send(Ev::ReviveDone(r));
        }
        Msg::PlayerOut(o) => {
            let _ = ev.send(Ev::PlayerOut(o));
        }
        Msg::PartyWipe(w) => {
            s.party_wipes.push(w.clone());
            let _ = ev.send(Ev::PartyWipe(w));
        }
        Msg::DialogueLockGrant(g) => {
            s.dialogue_grants.push(g.clone());
            let _ = ev.send(Ev::DialogueLockGrant(g));
        }
        Msg::DialogueLockRelease(r) => {
            let _ = ev.send(Ev::DialogueLockRelease(r));
        }
        Msg::DialogueTopic(t) => {
            s.dialogue_topics.push(t.clone());
            let _ = ev.send(Ev::DialogueTopic(t));
        }
        Msg::DialogueSessionStart(d) => {
            let _ = ev.send(Ev::DialogueSessionStart(d));
        }
        Msg::DialogueLine(d) => {
            let _ = ev.send(Ev::DialogueLine(d));
        }
        Msg::DialogueChoices(d) => {
            let _ = ev.send(Ev::DialogueChoices(d));
        }
        Msg::DialogueVote(d) => {
            let _ = ev.send(Ev::DialogueVote(d));
        }
        Msg::DialogueChoicePicked(d) => {
            let _ = ev.send(Ev::DialogueChoicePicked(d));
        }
        Msg::DialogueListenToggle(d) => {
            let _ = ev.send(Ev::DialogueListenToggle(d));
        }
        Msg::DialogueSessionEnd(d) => {
            let _ = ev.send(Ev::DialogueSessionEnd(d));
        }
        Msg::LeashWarning(w) => {
            s.leash_warnings.push(w.clone());
            let _ = ev.send(Ev::LeashWarning(w));
        }
        Msg::LeashCleared(c) => {
            s.leash_clears.push(c.clone());
            let _ = ev.send(Ev::LeashCleared(c));
        }
        Msg::JoinGroupOffer(o) => {
            s.join_group_offers.push(o.clone());
            let _ = ev.send(Ev::JoinGroupOffer(o));
        }
        _ => {}
    }
}

async fn control_loop(mut recv: quinn::RecvStream, st: Arc<Mutex<CState>>, ev: mpsc::UnboundedSender<Ev>) {
    while let Ok(Some((env, _))) = read_frame(&mut recv).await {
        handle_msg(env, &st, &ev, None);
    }
}

async fn uni_loop(conn: quinn::Connection, st: Arc<Mutex<CState>>, ev: mpsc::UnboundedSender<Ev>) {
    while let Ok(mut s) = conn.accept_uni().await {
        let st = st.clone();
        let ev = ev.clone();
        tokio::spawn(async move {
            let mut ch = [0u8; 1];
            if s.read_exact(&mut ch).await.is_err() {
                return;
            }
            match Channel::from_u8(ch[0]) {
                Some(c @ (Channel::World | Channel::Chat)) => {
                    while let Ok(Some((env, _))) = read_frame(&mut s).await {
                        handle_msg(env, &st, &ev, Some(c));
                    }
                }
                Some(Channel::Bulk) => {
                    let Ok(Some((env, _))) = read_frame(&mut s).await else { return };
                    let Ok(Msg::BulkHeader(h)) = Msg::from_envelope(&env) else { return };
                    let mut data = vec![0u8; (h.size - h.offset) as usize];
                    if s.read_exact(&mut data).await.is_err() {
                        return;
                    }
                    match pb::BulkKind::try_from(h.kind) {
                        Ok(pb::BulkKind::Snapshot) => {
                            let ok = h.offset == 0 && crate::sha256(&data).to_vec() == h.sha256;
                            let mut g = st.lock().unwrap();
                            if ok {
                                g.snapshot = Some((h.rev, h.sha256.clone().try_into().unwrap(), data));
                            } else {
                                g.snapshot_bad_sha += 1;
                            }
                            drop(g);
                            let _ = ev.send(Ev::SnapshotDone);
                        }
                        Ok(pb::BulkKind::Character) => {
                            if crate::sha256(&data).to_vec() == h.sha256 {
                                if let Ok(r) = pb::CharacterRecord::decode(&data[..]) {
                                    let _ = ev.send(Ev::Character(r));
                                }
                            }
                        }
                        _ => {}
                    }
                }
                None => {}
            }
        });
    }
}

async fn dgram_loop(conn: quinn::Connection, st: Arc<Mutex<CState>>) {
    while let Ok(b) = conn.read_datagram().await {
        let Ok(d) = Datagram::decode(&b) else { continue };
        let mut s = st.lock().unwrap();
        match d.body {
            Body::ClockPong { client_send_us, server_recv_us, server_send_us } => {
                let t3 = local_us() as i64;
                let off = ((server_recv_us as i64 - client_send_us as i64) + (server_send_us as i64 - t3)) / 2;
                s.clock.push_back(off);
                while s.clock.len() > 8 {
                    s.clock.pop_front();
                }
            }
            Body::PlayerState(ps) => {
                let pid = s.slot_to_pid.get(&(d.header.sender_slot as u32)).copied().unwrap_or(10_000 + d.header.sender_slot as u32);
                s.ps_ticks.entry(pid).or_default().push(d.header.tick);
                if s.clock_offset_us().is_some() {
                    let now = s.server_now_us();
                    if now > ps.sample_time_us {
                        let lat = (now - ps.sample_time_us).min(u32::MAX as u64) as u32;
                        s.e2e_latency_us.push(lat);
                    }
                }
            }
            Body::NpcState(_) => s.npc_datagrams += 1,
            Body::ClockPing { .. } => {}
            Body::VoiceFrame(_) => {}
        }
    }
}

/// Encode a PlayerState datagram.
pub fn player_state(slot: u32, tick: u32, server_us: u64, pos: [f32; 3], cell: u32) -> Datagram {
    Datagram {
        header: Header { tag: Tag::PlayerState, proto_minor: 0, sender_slot: slot as u16, tick },
        body: Body::PlayerState(datagram::PlayerState {
            sample_time_us: server_us,
            cell,
            flags: 0,
            pos,
            rot_z: (tick as f32 * 0.05) % 6.28,
            rot_x: 0.0,
            vel: [100, 0, 0],
            move_dir: 0,
            speed: 128,
            anim_state_id: 1,
            anim_vars: vec![datagram::AnimVar { index: 0, value: 300 }],
            health_pct: 10000,
            magicka_pct: 10000,
            stamina_pct: 9000,
        }),
    }
}

pub fn msg_type(m: &Msg) -> MsgType {
    m.msg_type()
}
