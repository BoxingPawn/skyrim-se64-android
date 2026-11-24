//! QUIC endpoint, connection handling, world registry and graceful shutdown.

use crate::auth::{AdminToken, InviteStore};
use crate::config::Config;
use crate::metrics::Metrics;
use crate::players::Players;
use crate::ratelimit::{Class, Limiter};
use crate::shared::{close, BulkSrc, Out, Peer, Shared};
use crate::world::{Fault, Ident, JoinReq, World, CHUNK};
use anyhow::{Context, Result};
use coop_proto::frame::{encode_frame, read_frame, ReadError};
use coop_proto::msg::{channel_of, ChannelKind, Msg};
use coop_proto::pb;
use coop_proto::Channel;
use std::collections::{BTreeMap, HashMap, VecDeque};
use std::net::{IpAddr, SocketAddr};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::sync::mpsc;

pub struct Server {
    pub sh: Arc<Shared>,
    pub worlds: Mutex<BTreeMap<String, Arc<World>>>,
    next_conn: AtomicU64,
    ip_window: Mutex<HashMap<IpAddr, VecDeque<Instant>>>,
    pub stopping: AtomicBool,
    pub endpoint: quinn::Endpoint,
    pub public_addr: String,
}

/// Running server: addresses and a shutdown trigger (used by main and by tests).
pub struct ServerHandle {
    pub server: Arc<Server>,
    pub addr: SocketAddr,
    pub admin_addr: SocketAddr,
    pub fingerprint: String,
    shutdown_tx: tokio::sync::watch::Sender<bool>,
    tasks: Vec<tokio::task::JoinHandle<()>>,
}

impl ServerHandle {
    pub fn now_us(&self) -> u64 {
        self.server.sh.now_us()
    }
    pub fn world(&self, name: &str) -> Option<Arc<World>> {
        self.server.worlds.lock().unwrap().get(name).cloned()
    }
    pub async fn shutdown(self) {
        let _ = self.shutdown_tx.send(true);
        self.server.shutdown().await;
        for t in self.tasks {
            let _ = tokio::time::timeout(Duration::from_secs(3), t).await;
        }
    }
    pub fn invite_uri(&self, world: &str, uses: u32, ttl_s: u64) -> String {
        self.server.create_invite(world, uses, ttl_s).1
    }
}

fn transport(cfg: &Config) -> quinn::TransportConfig {
    let mut t = quinn::TransportConfig::default();
    t.max_idle_timeout(Some(quinn::IdleTimeout::try_from(Duration::from_secs(cfg.idle_timeout_s)).unwrap()));
    t.keep_alive_interval(Some(Duration::from_millis(cfg.keep_alive_ms)));
    t.datagram_receive_buffer_size(Some(256 * 1024));
    t.datagram_send_buffer_size(512 * 1024);
    t.max_concurrent_bidi_streams(1u32.into());
    t.max_concurrent_uni_streams(16u32.into());
    t
}

pub fn quic_server_config(cfg: &Config, cert: crate::tls::ServerCert) -> Result<quinn::ServerConfig> {
    let provider = Arc::new(rustls::crypto::ring::default_provider());
    let mut tls = rustls::ServerConfig::builder_with_provider(provider)
        .with_protocol_versions(&[&rustls::version::TLS13])?
        .with_no_client_auth()
        .with_single_cert(cert.chain, cert.key)?;
    tls.alpn_protocols = vec![coop_proto::ALPN.to_vec()];
    tls.max_early_data_size = 0;
    let qc = quinn::crypto::rustls::QuicServerConfig::try_from(tls)?;
    let mut sc = quinn::ServerConfig::with_crypto(Arc::new(qc));
    sc.transport_config(Arc::new(transport(cfg)));
    sc.migration(true);
    Ok(sc)
}

impl Server {
    pub fn create_invite(&self, world: &str, uses: u32, ttl_s: u64) -> (String, String) {
        let tok = self.sh.invites.lock().unwrap().create(world, uses, ttl_s);
        let _ = self.sh.invites.lock().unwrap().save();
        let uri = format!("se64coop://{}/{}?fp={}&w={}", self.public_addr, tok, self.sh.fingerprint, world);
        (tok, uri)
    }

    pub fn create_world(&self, name: &str) -> Result<Arc<World>> {
        coop_proto::validate::world_name(name).map_err(|e| anyhow::anyhow!("{e}"))?;
        let mut ws = self.worlds.lock().unwrap();
        if let Some(w) = ws.get(name) {
            return Ok(w.clone());
        }
        let id = ws.len() as u64 + 1 + (crate::auth::now_unix() << 8);
        let w = World::open(self.sh.clone(), name, Some(id))?;
        ws.insert(name.to_string(), w.clone());
        Ok(w)
    }

    fn ip_allow(&self, ip: IpAddr) -> bool {
        let limit = self.sh.cfg.conn_per_ip_per_min as usize;
        let mut m = self.ip_window.lock().unwrap();
        let now = Instant::now();
        let q = m.entry(ip).or_default();
        while q.front().map(|t| now.duration_since(*t) > Duration::from_secs(60)).unwrap_or(false) {
            q.pop_front();
        }
        if q.len() >= limit {
            return false;
        }
        q.push_back(now);
        if m.len() > 10_000 {
            m.retain(|_, q| !q.is_empty());
        }
        true
    }

    pub async fn shutdown(&self) {
        if self.stopping.swap(true, Ordering::SeqCst) {
            return;
        }
        tracing::info!("shutting down: closing connections, persisting worlds");
        let worlds: Vec<Arc<World>> = self.worlds.lock().unwrap().values().cloned().collect();
        for w in worlds {
            w.shutdown();
        }
        let _ = self.sh.invites.lock().unwrap().save();
        let _ = self.sh.players.lock().unwrap().save();
        // Final numbers for offline inspection (the admin endpoint is loopback-only).
        let m = &self.sh.metrics;
        let stats = serde_json::json!({
            "stopped_unix": crate::auth::now_unix(),
            "uptime_s": self.sh.start.elapsed().as_secs(),
            "relay_count": m.relay_count(),
            "relay_latency_p50_bucket_us": m.relay_quantile_us(0.50),
            "relay_latency_p99_bucket_us": m.relay_quantile_us(0.99),
            "relay_share_above_5ms": m.relay_share_above(5000),
            "metrics": m.render(&[]),
        });
        let _ = crate::store::atomic_write(&self.sh.cfg.data_dir.join("last-run-stats.json"), serde_json::to_vec_pretty(&stats).unwrap_or_default().as_slice());
        self.endpoint.close(quinn::VarInt::from_u32(close::SHUTDOWN), b"server shutdown");
        let _ = tokio::time::timeout(Duration::from_secs(2), self.endpoint.wait_idle()).await;
    }
}

/// Load state, bind the endpoint and the admin listener, spawn the tasks.
pub async fn start(cfg: Config) -> Result<ServerHandle> {
    std::fs::create_dir_all(&cfg.data_dir).with_context(|| format!("create {}", cfg.data_dir.display()))?;
    let cert = crate::tls::load_or_generate(&cfg.cert_path(), &cfg.key_path())?;
    let fingerprint = cert.fingerprint.clone();
    let sc = quic_server_config(&cfg, cert)?;
    let listen: SocketAddr = cfg.listen.parse()?;
    let endpoint = quinn::Endpoint::server(sc, listen).context("bind QUIC endpoint")?;
    let addr = endpoint.local_addr()?;
    let host_token = match &cfg.world_host_token_file {
        Some(p) => match std::fs::read_to_string(p) {
            Ok(s) if s.trim().len() >= 32 => Some(crate::auth::sha256(s.trim().as_bytes())),
            Ok(_) => anyhow::bail!("world-host token in {} must be >= 32 characters", p.display()),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => None,
            Err(e) => return Err(e.into()),
        },
        None => None,
    };
    let sh = Arc::new(Shared {
        admin: AdminToken::load(cfg.admin_token_file.as_deref())?,
        players: Mutex::new(Players::load(&cfg.data_dir.join("players.json"))?),
        invites: Mutex::new(InviteStore::load(&cfg.data_dir.join("invites.json"))?),
        metrics: Metrics::default(),
        start: Instant::now(),
        host_token,
        fingerprint: fingerprint.clone(),
        cfg: cfg.clone(),
    });
    let public_addr = cfg.public_addr(addr);
    let server = Arc::new(Server {
        sh: sh.clone(),
        worlds: Mutex::new(BTreeMap::new()),
        next_conn: AtomicU64::new(1),
        ip_window: Mutex::new(HashMap::new()),
        stopping: AtomicBool::new(false),
        endpoint: endpoint.clone(),
        public_addr,
    });
    // Restore worlds from disk; create the default world on first start.
    if let Ok(rd) = std::fs::read_dir(cfg.data_dir.join("worlds")) {
        for e in rd.flatten() {
            let name = e.file_name().to_string_lossy().to_string();
            if coop_proto::validate::world_name(&name).is_ok() && e.path().join("world.json").exists() {
                let w = World::open(sh.clone(), &name, None).with_context(|| format!("open world {name}"))?;
                server.worlds.lock().unwrap().insert(name, w);
            }
        }
    }
    if server.worlds.lock().unwrap().is_empty() {
        server.create_world(&cfg.default_world)?;
    }
    let admin_listener = tokio::net::TcpListener::bind(&cfg.admin_listen).await.context("bind admin")?;
    let admin_addr = admin_listener.local_addr()?;
    let (shutdown_tx, shutdown_rx) = tokio::sync::watch::channel(false);
    let mut tasks = Vec::new();
    // Accept loop.
    {
        let server = server.clone();
        let mut rx = shutdown_rx.clone();
        tasks.push(tokio::spawn(async move {
            loop {
                tokio::select! {
                    _ = rx.changed() => break,
                    inc = server.endpoint.accept() => {
                        let Some(inc) = inc else { break };
                        accept_one(server.clone(), inc);
                    }
                }
            }
        }));
    }
    // Housekeeping (1 Hz).
    {
        let server = server.clone();
        let mut rx = shutdown_rx.clone();
        tasks.push(tokio::spawn(async move {
            let mut iv = tokio::time::interval(Duration::from_secs(1));
            loop {
                tokio::select! {
                    _ = rx.changed() => break,
                    _ = iv.tick() => {
                        let ws: Vec<Arc<World>> = server.worlds.lock().unwrap().values().cloned().collect();
                        for w in ws { w.tick(); }
                    }
                }
            }
        }));
    }
    tasks.push(tokio::spawn(crate::admin::serve(server.clone(), admin_listener, shutdown_rx.clone())));
    tracing::info!(%addr, %admin_addr, fingerprint = %fingerprint, "coop-server listening");
    Ok(ServerHandle { server, addr, admin_addr, fingerprint, shutdown_tx, tasks })
}

fn accept_one(server: Arc<Server>, inc: quinn::Incoming) {
    if server.stopping.load(Ordering::Relaxed) {
        inc.refuse();
        return;
    }
    if server.sh.cfg.require_retry && !inc.remote_address_validated() {
        // QUIC address validation (anti-amplification, anti-spoofing).
        let _ = inc.retry();
        return;
    }
    let ip = inc.remote_address().ip();
    if !server.ip_allow(ip) {
        Metrics::inc(&server.sh.metrics.connections_refused_ip_limit);
        inc.refuse();
        return;
    }
    Metrics::inc(&server.sh.metrics.connections_total);
    tokio::spawn(async move {
        match inc.await {
            Ok(conn) => {
                if let Err(e) = handle_conn(server, conn).await {
                    tracing::debug!(error = %e, "connection ended");
                }
            }
            Err(e) => tracing::debug!(error = %e, "handshake failed"),
        }
    });
}

/// Per-connection context shared by its reader tasks.
struct Ctx {
    world: Arc<World>,
    pid: u32,
    conn_id: u64,
    conn: quinn::Connection,
    limiter: Mutex<Limiter>,
    left: Mutex<Option<pb::LeftReason>>,
    opened: Mutex<[bool; 3]>,
    sh: Arc<Shared>,
}

impl Ctx {
    fn fatal(&self, code: u32, why: &str) {
        tracing::info!(player = self.pid, why, "closing connection");
        *self.left.lock().unwrap() = Some(if code == close::NORMAL { pb::LeftReason::Quit } else { pb::LeftReason::KickReason });
        Metrics::inc(&self.sh.metrics.kicks_total);
        self.conn.close(quinn::VarInt::from_u32(code), why.as_bytes());
    }
    fn fault(&self, f: Fault) {
        match f {
            Fault::Fatal(why) => {
                Metrics::inc(&self.sh.metrics.protocol_errors);
                self.fatal(close::PROTOCOL, why)
            }
            Fault::Strike(p, why) => {
                Metrics::inc(&self.sh.metrics.protocol_errors);
                if self.limiter.lock().unwrap().strike(p) {
                    self.fatal(close::RATE, &format!("too many violations ({why})"));
                }
            }
        }
    }
    /// Rate limit; drops (with a strike) when over budget.
    fn admit(&self, class: Class, bytes: usize) -> bool {
        let mut l = self.limiter.lock().unwrap();
        if l.admit(class, bytes) {
            return true;
        }
        Metrics::inc(&self.sh.metrics.rate_limited_drops);
        if l.strike(1.0) {
            drop(l);
            self.fatal(close::RATE, "rate limit exceeded");
        }
        false
    }
}

async fn reject_and_close(conn: &quinn::Connection, mut send: quinn::SendStream, code: pb::RejectCode, detail: &str, sh: &Shared) {
    Metrics::inc(&sh.metrics.rejects_total);
    let m: Msg = pb::Reject { code: code as i32, detail: detail.into() }.into();
    let _ = send.write_all(&encode_frame(&m.to_envelope(1))).await;
    let _ = send.finish();
    // Give the client a moment to read the Reject before closing.
    let _ = tokio::time::timeout(Duration::from_millis(500), conn.closed()).await;
    conn.close(quinn::VarInt::from_u32(close::REJECT), detail.as_bytes());
}

async fn handle_conn(server: Arc<Server>, conn: quinn::Connection) -> Result<()> {
    let sh = server.sh.clone();
    let (send, mut recv) = tokio::time::timeout(Duration::from_secs(5), conn.accept_bi()).await.context("no control stream")??;
    let first = tokio::time::timeout(Duration::from_secs(5), read_frame(&mut recv)).await.context("hello timeout")?;
    let env = match first {
        Ok(Some((env, _))) => env,
        _ => {
            reject_and_close(&conn, send, pb::RejectCode::ProtocolError, "expected Hello", &sh).await;
            return Ok(());
        }
    };
    let hello = match Msg::from_envelope(&env) {
        Ok(Msg::Hello(h)) if env.seq == 1 => h,
        _ => {
            reject_and_close(&conn, send, pb::RejectCode::ProtocolError, "expected Hello with seq 1", &sh).await;
            return Ok(());
        }
    };
    if let Err(e) = coop_proto::validate::message(&Msg::Hello(hello.clone())) {
        reject_and_close(&conn, send, pb::RejectCode::ProtocolError, &e.to_string(), &sh).await;
        return Ok(());
    }
    if hello.proto_major != coop_proto::PROTOCOL_MAJOR {
        reject_and_close(&conn, send, pb::RejectCode::VersionMismatch, "protocol major differs", &sh).await;
        return Ok(());
    }
    // Pick the world: the invite names it; tokens / world-hosts use Hello.world or the default.
    let (world_name, ident) = match &hello.credential {
        Some(pb::hello::Credential::InviteToken(t)) => match { let w = sh.invites.lock().unwrap().world_of(t); w } {
            Some(w) => (w, Ident::Invite(t.clone())),
            None => {
                reject_and_close(&conn, send, pb::RejectCode::BadToken, "invalid or expired invite", &sh).await;
                return Ok(());
            }
        },
        Some(pb::hello::Credential::PlayerToken(t)) => {
            let w = if hello.world.is_empty() { sh.cfg.default_world.clone() } else { hello.world.clone() };
            (w, Ident::Token(t.clone().try_into().unwrap()))
        }
        Some(pb::hello::Credential::HostToken(t)) => {
            let ok = sh.host_token.map(|h| crate::auth::ct_eq32(&h, &crate::auth::sha256(t.as_bytes()))).unwrap_or(false);
            if !ok {
                reject_and_close(&conn, send, pb::RejectCode::BadToken, "bad world-host credential", &sh).await;
                return Ok(());
            }
            let w = if hello.world.is_empty() { sh.cfg.default_world.clone() } else { hello.world.clone() };
            (w, Ident::Host)
        }
        None => unreachable!("validated"),
    };
    let world = server.worlds.lock().unwrap().get(&world_name).cloned();
    let Some(world) = world else {
        reject_and_close(&conn, send, pb::RejectCode::UnknownWorld, "unknown world", &sh).await;
        return Ok(());
    };
    let conn_id = server.next_conn.fetch_add(1, Ordering::Relaxed);
    let (tx, rx) = mpsc::channel::<Out>(sh.cfg.limits.send_queue);
    // Start the writer before join() so Welcome goes out as the first frame.
    let writer = tokio::spawn(writer_task(conn.clone(), send, rx));
    let peer: Arc<dyn Peer> = Arc::new(conn.clone());
    let joined = match world.join(JoinReq { hello: hello.clone(), peer, tx: tx.clone(), conn_id }, ident) {
        Ok(j) => j,
        Err(rej) => {
            Metrics::inc(&sh.metrics.rejects_total);
            tracing::info!(code = rej.code, detail = %rej.detail, "join rejected");
            // The writer owns the control stream: hand it the Reject, let it finish, then close.
            let m: Msg = rej.clone().into();
            let _ = tx.send(Out::Control(m.to_envelope(1))).await;
            drop(tx);
            let _ = tokio::time::timeout(Duration::from_secs(2), writer).await;
            let _ = tokio::time::timeout(Duration::from_millis(500), conn.closed()).await;
            conn.close(quinn::VarInt::from_u32(close::REJECT), b"rejected");
            return Ok(());
        }
    };
    drop(tx);
    if !joined.world_host && matches!(hello.credential, Some(pb::hello::Credential::PlayerToken(_))) {
        Metrics::inc(&sh.metrics.resumes_total);
    }
    tracing::info!(world = %world.name, player = joined.player_id, slot = joined.slot, platform = %hello.platform, "joined");
    let ctx = Arc::new(Ctx {
        world: world.clone(),
        pid: joined.player_id,
        conn_id,
        conn: conn.clone(),
        limiter: Mutex::new(Limiter::new(&sh.cfg.limits)),
        left: Mutex::new(None),
        opened: Mutex::new([false; 3]),
        sh: sh.clone(),
    });
    let control = tokio::spawn(control_reader(ctx.clone(), recv));
    let unis = tokio::spawn(uni_acceptor(ctx.clone()));
    let dgrams = tokio::spawn(datagram_reader(ctx.clone()));
    let reason = conn.closed().await;
    control.abort();
    unis.abort();
    dgrams.abort();
    writer.abort();
    let left = ctx.left.lock().unwrap().unwrap_or(match &reason {
        quinn::ConnectionError::ApplicationClosed(a) if a.error_code == quinn::VarInt::from_u32(close::NORMAL) => pb::LeftReason::Quit,
        quinn::ConnectionError::LocallyClosed => {
            if server.stopping.load(Ordering::Relaxed) {
                pb::LeftReason::Shutdown
            } else {
                pb::LeftReason::KickReason
            }
        }
        quinn::ConnectionError::ApplicationClosed(a) if a.error_code == quinn::VarInt::from_u32(close::REPLACED) => {
            pb::LeftReason::ReplacedConn
        }
        _ => pb::LeftReason::Timeout,
    });
    tracing::info!(world = %world.name, player = joined.player_id, reason = left.as_str_name(), "left");
    world.disconnect(joined.player_id, conn_id, left);
    Ok(())
}

async fn writer_task(conn: quinn::Connection, mut control: quinn::SendStream, mut rx: mpsc::Receiver<Out>) {
    let mut world: Option<quinn::SendStream> = None;
    let mut chat: Option<quinn::SendStream> = None;
    async fn open(conn: &quinn::Connection, ch: Channel) -> Option<quinn::SendStream> {
        let mut s = conn.open_uni().await.ok()?;
        s.write_all(&[ch as u8]).await.ok()?;
        Some(s)
    }
    while let Some(out) = rx.recv().await {
        let ok = match out {
            Out::Control(env) => control.write_all(&encode_frame(&env)).await.is_ok(),
            Out::World(env) => {
                if world.is_none() {
                    world = open(&conn, Channel::World).await;
                }
                match world.as_mut() {
                    Some(s) => s.write_all(&encode_frame(&env)).await.is_ok(),
                    None => false,
                }
            }
            Out::Chat(env) => {
                if chat.is_none() {
                    chat = open(&conn, Channel::Chat).await;
                }
                match chat.as_mut() {
                    Some(s) => s.write_all(&encode_frame(&env)).await.is_ok(),
                    None => false,
                }
            }
            Out::Bulk { header, src } => {
                // Each bulk transfer gets its own stream so it never blocks control/world traffic.
                let conn = conn.clone();
                tokio::spawn(async move {
                    if let Err(e) = send_bulk(&conn, header, src).await {
                        tracing::debug!(error = %e, "bulk send failed");
                    }
                });
                true
            }
        };
        if !ok {
            break;
        }
    }
    let _ = control.finish();
}

async fn send_bulk(conn: &quinn::Connection, header: pb::BulkHeader, src: BulkSrc) -> Result<()> {
    let mut s = conn.open_uni().await?;
    s.write_all(&[Channel::Bulk as u8]).await?;
    let hdr: Msg = header.clone().into();
    s.write_all(&encode_frame(&hdr.to_envelope(1))).await?;
    match src {
        BulkSrc::Bytes(b) => s.write_all(&b).await?,
        BulkSrc::File { path, offset } => {
            let mut f = tokio::fs::File::open(&path).await?;
            tokio::io::AsyncSeekExt::seek(&mut f, std::io::SeekFrom::Start(offset)).await?;
            let mut left = header.size - offset;
            let mut buf = vec![0u8; CHUNK as usize];
            while left > 0 {
                let n = f.read(&mut buf[..(left.min(CHUNK as u64) as usize)]).await?;
                anyhow::ensure!(n > 0, "snapshot file shorter than recorded");
                s.write_all(&buf[..n]).await?;
                left -= n as u64;
            }
        }
    }
    s.finish()?;
    let _ = s.stopped().await;
    Ok(())
}

/// Expected next seq for one inbound stream; strict +1 from 1.
struct SeqCheck(u64);
impl SeqCheck {
    fn check(&mut self, seq: u64) -> bool {
        if seq == self.0 + 1 {
            self.0 = seq;
            true
        } else {
            false
        }
    }
}

fn decode_checked(ctx: &Ctx, env: &pb::Envelope, expect: ChannelKind) -> Option<Msg> {
    let msg = match Msg::from_envelope(env) {
        Ok(m) => m,
        Err(_) => {
            ctx.fault(Fault::Fatal("undecodable or unknown message type"));
            return None;
        }
    };
    if channel_of(msg.msg_type()) != expect {
        ctx.fault(Fault::Strike(5.0, "message on the wrong stream"));
        return None;
    }
    if coop_proto::validate::message(&msg).is_err() {
        ctx.world_notice_invalid(env.r#type);
        ctx.fault(Fault::Strike(5.0, "invalid message values"));
        return None;
    }
    Some(msg)
}

impl Ctx {
    fn world_notice_invalid(&self, _t: u32) {
        Metrics::inc(&self.sh.metrics.authority_rejects);
    }
}

async fn control_reader(ctx: Arc<Ctx>, mut recv: quinn::RecvStream) {
    let mut seq = SeqCheck(1); // Hello was seq 1
    loop {
        match read_frame(&mut recv).await {
            Ok(Some((env, n))) => {
                Metrics::inc(&ctx.sh.metrics.reliable_in);
                if !seq.check(env.seq) {
                    return ctx.fault(Fault::Fatal("control seq gap"));
                }
                if !ctx.admit(Class::Control, n) {
                    continue;
                }
                let Some(msg) = decode_checked(&ctx, &env, ChannelKind::Control) else { continue };
                if let Err(f) = ctx.world.on_control(ctx.pid, ctx.conn_id, &env, msg) {
                    ctx.fault(f);
                }
            }
            Ok(None) => return,
            Err(ReadError::Frame(_)) => return ctx.fault(Fault::Fatal("bad frame on control stream")),
            Err(ReadError::Io(_)) => return,
        }
    }
}

async fn uni_acceptor(ctx: Arc<Ctx>) {
    while let Ok(mut s) = ctx.conn.accept_uni().await {
        let ctx = ctx.clone();
        tokio::spawn(async move {
            let mut ch = [0u8; 1];
            if s.read_exact(&mut ch).await.is_err() {
                return;
            }
            match Channel::from_u8(ch[0]) {
                Some(Channel::World) => stream_reader(ctx, s, 0, Class::World, ChannelKind::World).await,
                Some(Channel::Chat) => stream_reader(ctx, s, 1, Class::Chat, ChannelKind::Chat).await,
                Some(Channel::Bulk) => bulk_reader(ctx, s).await,
                None => ctx.fault(Fault::Fatal("unknown stream channel")),
            }
        });
    }
}

async fn stream_reader(ctx: Arc<Ctx>, mut s: quinn::RecvStream, idx: usize, class: Class, kind: ChannelKind) {
    {
        let mut o = ctx.opened.lock().unwrap();
        if o[idx] {
            return ctx.fault(Fault::Fatal("second stream for the same channel"));
        }
        o[idx] = true;
    }
    let mut seq = SeqCheck(0);
    loop {
        match read_frame(&mut s).await {
            Ok(Some((env, n))) => {
                Metrics::inc(&ctx.sh.metrics.reliable_in);
                if !seq.check(env.seq) {
                    return ctx.fault(Fault::Fatal("stream seq gap"));
                }
                if !ctx.admit(class, n) {
                    continue;
                }
                let Some(msg) = decode_checked(&ctx, &env, kind) else { continue };
                if let Err(f) = ctx.world.on_world(ctx.pid, ctx.conn_id, &env, msg) {
                    ctx.fault(f);
                }
            }
            Ok(None) => return,
            Err(ReadError::Frame(_)) => return ctx.fault(Fault::Fatal("bad frame")),
            Err(ReadError::Io(_)) => return,
        }
    }
}

/// Inbound bulk stream: BulkHeader frame, then raw bytes (snapshot or character upload).
async fn bulk_reader(ctx: Arc<Ctx>, mut s: quinn::RecvStream) {
    let env = match read_frame(&mut s).await {
        Ok(Some((env, _))) => env,
        _ => return ctx.fault(Fault::Fatal("bad bulk header")),
    };
    let Ok(Msg::BulkHeader(h)) = Msg::from_envelope(&env) else {
        return ctx.fault(Fault::Fatal("bulk stream must start with BulkHeader"));
    };
    if h.sha256.len() != 32 {
        return ctx.fault(Fault::Fatal("bulk sha256 must be 32 bytes"));
    }
    let sha: [u8; 32] = h.sha256.clone().try_into().unwrap();
    match pb::BulkKind::try_from(h.kind) {
        Ok(pb::BulkKind::Snapshot) => {
            let (path, remaining) = match ctx.world.snapshot_bulk_target(ctx.pid, &h) {
                Ok(t) => t,
                Err(why) => {
                    ctx.fault(Fault::Strike(5.0, why));
                    return;
                }
            };
            let mut f = match tokio::fs::OpenOptions::new().append(true).open(&path).await {
                Ok(f) => f,
                Err(_) => return,
            };
            let mut left = remaining;
            let mut buf = vec![0u8; CHUNK as usize];
            while left > 0 {
                let want = left.min(CHUNK as u64) as usize;
                let n = match s.read(&mut buf[..want]).await {
                    Ok(Some(n)) => n,
                    _ => {
                        // Interrupted: the part file keeps what arrived; the client resumes later.
                        let _ = f.flush().await;
                        return;
                    }
                };
                if !ctx.admit_bulk(n).await {
                    return;
                }
                if f.write_all(&buf[..n]).await.is_err() {
                    return;
                }
                Metrics::add(&ctx.sh.metrics.blob_bytes_in, n as u64);
                left -= n as u64;
            }
            let _ = f.sync_all().await;
            drop(f);
            let p2 = path.clone();
            let world = ctx.world.clone();
            let pid = ctx.pid;
            let upload_id = h.upload_id;
            let _ = tokio::task::spawn_blocking(move || {
                let len = std::fs::metadata(&p2).map(|m| m.len()).unwrap_or(0);
                if let Ok(digest) = crate::store::sha256_file(&p2) {
                    world.snapshot_finish(pid, upload_id, digest, len);
                }
            })
            .await;
        }
        Ok(pb::BulkKind::Character) => {
            if h.size == 0 || h.size > ctx.sh.cfg.character_max_bytes {
                return ctx.fault(Fault::Strike(5.0, "character size out of range"));
            }
            let mut data = vec![0u8; h.size as usize];
            let mut got = 0usize;
            while got < data.len() {
                match s.read(&mut data[got..]).await {
                    Ok(Some(n)) => {
                        if !ctx.admit_bulk(n).await {
                            return;
                        }
                        got += n;
                    }
                    _ => return,
                }
            }
            Metrics::add(&ctx.sh.metrics.blob_bytes_in, h.size);
            if crate::auth::sha256(&data) != sha {
                return ctx.fault(Fault::Strike(5.0, "character SHA-256 mismatch"));
            }
            let up = match <pb::CharacterUpload as prost::Message>::decode(&data[..]) {
                Ok(u) => u,
                Err(_) => return ctx.fault(Fault::Strike(5.0, "character upload does not decode")),
            };
            if let Err(e) = coop_proto::validate::message(&Msg::CharacterUpload(up.clone())) {
                ctx.world.send_notice(
                    ctx.pid,
                    pb::NoticeCode::RejectedMessage,
                    e.0,
                    pb::MsgType::CharacterUpload as u32,
                );
                return ctx.fault(Fault::Strike(5.0, "invalid character record"));
            }
            ctx.world.character_store(ctx.pid, up);
        }
        _ => ctx.fault(Fault::Fatal("unknown bulk kind")),
    }
}

impl Ctx {
    /// Bulk bytes are throttled (wait), not dropped: they are reliable.
    async fn admit_bulk(&self, n: usize) -> bool {
        for _ in 0..600 {
            if self.limiter.lock().unwrap().admit(Class::Bulk, n) {
                return true;
            }
            tokio::time::sleep(Duration::from_millis(50)).await;
        }
        self.fatal(close::RATE, "bulk transfer stalled");
        false
    }
}

async fn datagram_reader(ctx: Arc<Ctx>) {
    while let Ok(d) = ctx.conn.read_datagram().await {
        let t0 = Instant::now();
        Metrics::inc(&ctx.sh.metrics.datagrams_in);
        if !ctx.admit(Class::Datagram, d.len()) {
            continue;
        }
        if let Err(f) = ctx.world.on_datagram(ctx.pid, ctx.conn_id, d, t0) {
            ctx.fault(f);
        }
    }
}
