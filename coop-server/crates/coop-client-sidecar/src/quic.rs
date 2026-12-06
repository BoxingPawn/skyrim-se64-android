//! QUIC client transport for `coop-client-sidecar`:
//! TLS 1.3 DER SHA-256 certificate pinning, invite/player_token authentication,
//! low-latency U0 datagram send/receive, reliable R1/R2/R3 streams, and SHA-256-verified
//! bulk snapshot download into `snapshot_cache/`.

use anyhow::{Context, Result};
use bytes::Bytes;
use coop_proto::datagram::{Body, Datagram, Header, Tag};
use coop_proto::frame::{encode_frame, read_frame};
use coop_proto::msg::Msg;
use coop_proto::pb;
use coop_proto::Channel;
use rand::Rng;
use rustls::client::danger::{HandshakeSignatureValid, ServerCertVerified, ServerCertVerifier};
use rustls::pki_types::{CertificateDer, ServerName, UnixTime};
use rustls::{DigitallySignedStruct, SignatureScheme};
use sha2::{Digest, Sha256};
use std::net::SocketAddr;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;
use tokio::io::{AsyncReadExt, AsyncSeekExt, AsyncWriteExt};
use tokio::sync::mpsc;

const CHUNK: usize = 32 * 1024;

#[derive(Clone, Debug)]
pub enum ClientCred {
    Invite(String),
    PlayerToken([u8; 32]),
}

#[derive(Debug, thiserror::Error)]
pub enum ConnectError {
    #[error("rejected by server ({code:?}): {detail}")]
    Rejected { code: pb::RejectCode, detail: String },
    #[error("{0:#}")]
    Other(#[from] anyhow::Error),
}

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
        let got: [u8; 32] = Sha256::digest(end_entity.as_ref()).into();
        if got == self.fp {
            Ok(ServerCertVerified::assertion())
        } else {
            Err(rustls::Error::General("server certificate fingerprint mismatch".into()))
        }
    }
    fn verify_tls12_signature(
        &self,
        _m: &[u8],
        _c: &CertificateDer<'_>,
        _d: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, rustls::Error> {
        Err(rustls::Error::General("TLS 1.2 not allowed".into()))
    }
    fn verify_tls13_signature(
        &self,
        m: &[u8],
        c: &CertificateDer<'_>,
        d: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, rustls::Error> {
        rustls::crypto::verify_tls13_signature(m, c, d, &self.algs)
    }
    fn supported_verify_schemes(&self) -> Vec<SignatureScheme> {
        self.algs.supported_schemes()
    }
}

pub fn build_client_config(fingerprint: &str) -> Result<quinn::ClientConfig> {
    let fp: [u8; 32] = hex::decode(fingerprint.trim())
        .context("decode fingerprint hex")?
        .try_into()
        .map_err(|_| anyhow::anyhow!("fingerprint must be 64 hex chars (32 bytes)"))?;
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
    t.max_idle_timeout(Some(quinn::IdleTimeout::try_from(Duration::from_secs(20)).unwrap()));
    t.keep_alive_interval(Some(Duration::from_millis(3000)));
    t.datagram_receive_buffer_size(Some(512 * 1024));
    cc.transport_config(Arc::new(t));
    Ok(cc)
}

/// Exponential backoff with +/- 25% jitter (base 250 ms, cap 15 s).
pub fn backoff_delay(attempt: u32) -> Duration {
    let exp = 250u64.saturating_mul(1u64 << attempt.min(6)).min(15_000);
    let mut rng = rand::thread_rng();
    let jitter_pct: f64 = rng.gen_range(0.75..=1.25);
    Duration::from_millis(((exp as f64) * jitter_pct).max(50.0) as u64)
}

/// Events emitted by an active QUIC session to the sidecar coordinator.
#[derive(Debug)]
pub enum QuicEvent {
    Msg { channel: Option<Channel>, env: pb::Envelope, msg: Msg },
    PlayerStateDgram { sender_slot: u16, raw: Vec<u8> },
    NpcStateDgram { raw: Vec<u8> },
    VoiceFrameDgram { sender_slot: u16, frame: coop_proto::datagram::VoiceFrame },
    ClockPong { client_send_us: u64, server_recv_us: u64, server_send_us: u64 },
    SnapshotDownloaded { rev: u64, sha256: [u8; 32], path: PathBuf },
    Closed(String),
}

#[derive(Clone, Debug)]
pub struct ConnectParams {
    pub server: String,
    pub fingerprint: String,
    pub cred: ClientCred,
    pub world: String,
    pub compat_hash: [u8; 32],
    pub display_name: String,
    pub platform: String,
    pub build_id: String,
    pub device_score: u32,
    pub can_be_authority: bool,
    pub snapshot_cache_dir: PathBuf,
}

pub struct QuicSession {
    pub conn: quinn::Connection,
    pub endpoint: quinn::Endpoint,
    pub welcome: pb::Welcome,
    ctrl: tokio::sync::Mutex<(quinn::SendStream, u64)>,
    world: tokio::sync::Mutex<Option<(quinn::SendStream, u64)>>,
    chat: tokio::sync::Mutex<Option<(quinn::SendStream, u64)>>,
    tasks: Vec<tokio::task::JoinHandle<()>>,
}

impl QuicSession {
    pub async fn connect(p: &ConnectParams) -> Result<(Self, mpsc::UnboundedReceiver<QuicEvent>), ConnectError> {
        let mut addrs: Vec<SocketAddr> = tokio::net::lookup_host(&p.server)
            .await
            .with_context(|| format!("resolve {}", p.server))?
            .collect();
        if addrs.is_empty() {
            return Err(ConnectError::Other(anyhow::anyhow!("no addresses for {}", p.server)));
        }
        // Prefer IPv4 first on dual-stack Android / residential ISPs, fall back to IPv6.
        addrs.sort_by_key(|a| if a.is_ipv4() { 0u8 } else { 1u8 });
        addrs.dedup();
        let client_cfg = build_client_config(&p.fingerprint)?;
        let mut last_err: Option<anyhow::Error> = None;
        let mut connected: Option<(quinn::Endpoint, quinn::Connection)> = None;
        for addr in addrs {
            let bind: SocketAddr = if addr.is_ipv6() { "[::]:0".parse().unwrap() } else { "0.0.0.0:0".parse().unwrap() };
            let mut ep = match quinn::Endpoint::client(bind) {
                Ok(e) => e,
                Err(e) => { last_err = Some(anyhow::anyhow!("bind UDP for {addr}: {e}")); continue; }
            };
            ep.set_default_client_config(client_cfg.clone());
            let connecting = match ep.connect(addr, "se64coop") {
                Ok(c) => c,
                Err(e) => { last_err = Some(anyhow::anyhow!("start QUIC connect to {addr}: {e}")); continue; }
            };
            match tokio::time::timeout(Duration::from_secs(8), connecting).await {
                Ok(Ok(conn)) => {
                    connected = Some((ep, conn));
                    break;
                }
                Ok(Err(e)) => { last_err = Some(anyhow::anyhow!("QUIC connect to {addr} failed: {e}")); }
                Err(_) => { last_err = Some(anyhow::anyhow!("QUIC connect to {addr} timed out")); }
            }
        }
        let (endpoint, conn) = match connected {
            Some(pair) => pair,
            None => return Err(ConnectError::Other(last_err.unwrap_or_else(|| anyhow::anyhow!("QUIC connect failed")))),
        };
        let (mut send, mut recv) = conn.open_bi().await.context("open control stream")?;

        let cred = match &p.cred {
            ClientCred::Invite(tok) => pb::hello::Credential::InviteToken(tok.clone()),
            ClientCred::PlayerToken(tok) => pb::hello::Credential::PlayerToken(tok.to_vec()),
        };
        let hello: Msg = pb::Hello {
            proto_major: coop_proto::PROTOCOL_MAJOR,
            proto_minor: coop_proto::PROTOCOL_MINOR,
            world_compat_hash: p.compat_hash.to_vec(),
            platform: p.platform.clone(),
            build_id: p.build_id.clone(),
            device_model: p.platform.clone(),
            device_score: p.device_score,
            can_be_authority: p.can_be_authority,
            display_name: p.display_name.clone(),
            credential: Some(cred),
            world: p.world.clone(),
            join_trigger: None,
        }
        .into();
        send.write_all(&encode_frame(&hello.to_envelope(1)))
            .await
            .context("send Hello")?;

        let (env, _) = tokio::time::timeout(Duration::from_secs(10), read_frame(&mut recv))
            .await
            .context("Welcome timeout")?
            .context("read Welcome")?
            .context("control stream closed before Welcome")?;
        let welcome = match Msg::from_envelope(&env).context("decode Welcome")? {
            Msg::Welcome(w) => w,
            Msg::Reject(r) => {
                let code = pb::RejectCode::try_from(r.code).unwrap_or(pb::RejectCode::RejectUnspecified);
                return Err(ConnectError::Rejected { code, detail: r.detail });
            }
            other => {
                return Err(ConnectError::Other(anyhow::anyhow!(
                    "expected Welcome, got {:?}",
                    other.msg_type()
                )));
            }
        };

        let (tx, rx) = mpsc::unbounded_channel();
        let mut tasks = Vec::new();
        {
            let tx = tx.clone();
            tasks.push(tokio::spawn(async move {
                while let Ok(Some((env, _))) = read_frame(&mut recv).await {
                    if let Ok(msg) = Msg::from_envelope(&env) {
                        let _ = tx.send(QuicEvent::Msg { channel: None, env, msg });
                    }
                }
            }));
        }
        {
            let conn = conn.clone();
            let tx = tx.clone();
            let cache_dir = p.snapshot_cache_dir.clone();
            tasks.push(tokio::spawn(async move {
                while let Ok(mut s) = conn.accept_uni().await {
                    let tx = tx.clone();
                    let cache_dir = cache_dir.clone();
                    tokio::spawn(async move {
                        let mut ch = [0u8; 1];
                        if s.read_exact(&mut ch).await.is_err() {
                            return;
                        }
                        match Channel::from_u8(ch[0]) {
                            Some(c @ (Channel::World | Channel::Chat)) => {
                                while let Ok(Some((env, _))) = read_frame(&mut s).await {
                                    if let Ok(msg) = Msg::from_envelope(&env) {
                                        let _ = tx.send(QuicEvent::Msg { channel: Some(c), env, msg });
                                    }
                                }
                            }
                            Some(Channel::Bulk) => {
                                let Ok(Some((env, _))) = read_frame(&mut s).await else { return };
                                let Ok(Msg::BulkHeader(h)) = Msg::from_envelope(&env) else { return };
                                if pb::BulkKind::try_from(h.kind) != Ok(pb::BulkKind::Snapshot) || h.offset != 0 {
                                    return;
                                }
                                if h.sha256.len() != 32 {
                                    return;
                                }
                                let want_sha: [u8; 32] = h.sha256.clone().try_into().unwrap();
                                match recv_snapshot_to_disk(&mut s, &cache_dir, h.rev, h.size, want_sha).await {
                                    Ok(path) => {
                                        let _ = tx.send(QuicEvent::SnapshotDownloaded {
                                            rev: h.rev,
                                            sha256: want_sha,
                                            path,
                                        });
                                    }
                                    Err(e) => {
                                        tracing::warn!(error = %e, rev = h.rev, "snapshot download failed");
                                    }
                                }
                            }
                            None => {}
                        }
                    });
                }
            }));
        }
        {
            let conn = conn.clone();
            let tx = tx.clone();
            tasks.push(tokio::spawn(async move {
                while let Ok(b) = conn.read_datagram().await {
                    let Ok(d) = Datagram::decode(&b) else { continue };
                    match d.body {
                        Body::PlayerState(_) => {
                            let _ = tx.send(QuicEvent::PlayerStateDgram {
                                sender_slot: d.header.sender_slot,
                                raw: b.to_vec(),
                            });
                        }
                        Body::NpcState(_) => {
                            let _ = tx.send(QuicEvent::NpcStateDgram { raw: b.to_vec() });
                        }
                        Body::ClockPong {
                            client_send_us,
                            server_recv_us,
                            server_send_us,
                        } => {
                            let _ = tx.send(QuicEvent::ClockPong {
                                client_send_us,
                                server_recv_us,
                                server_send_us,
                            });
                        }
                        Body::VoiceFrame(frame) => {
                            let _ = tx.send(QuicEvent::VoiceFrameDgram {
                                sender_slot: d.header.sender_slot,
                                frame,
                            });
                        }
                        Body::ClockPing { .. } => {}
                    }
                }
            }));
        }
        {
            let conn = conn.clone();
            tasks.push(tokio::spawn(async move {
                let e = conn.closed().await;
                let _ = tx.send(QuicEvent::Closed(e.to_string()));
            }));
        }

        Ok((
            Self {
                conn,
                endpoint,
                welcome,
                ctrl: tokio::sync::Mutex::new((send, 1)),
                world: tokio::sync::Mutex::new(None),
                chat: tokio::sync::Mutex::new(None),
                tasks,
            },
            rx,
        ))
    }

    pub async fn send_control(&self, m: Msg) -> Result<()> {
        let mut g = self.ctrl.lock().await;
        g.1 += 1;
        let env = m.to_envelope(g.1);
        g.0.write_all(&encode_frame(&env)).await?;
        Ok(())
    }

    async fn send_on(
        &self,
        slot: &tokio::sync::Mutex<Option<(quinn::SendStream, u64)>>,
        ch: Channel,
        m: Msg,
        epoch: u64,
    ) -> Result<()> {
        let mut g = slot.lock().await;
        if g.is_none() {
            let mut s = self.conn.open_uni().await?;
            s.write_all(&[ch as u8]).await?;
            *g = Some((s, 0));
        }
        let (s, seq) = g.as_mut().unwrap();
        *seq += 1;
        let mut env = m.to_envelope(*seq);
        env.lease_epoch = epoch;
        s.write_all(&encode_frame(&env)).await?;
        Ok(())
    }

    pub async fn send_world(&self, m: Msg, epoch: u64) -> Result<()> {
        self.send_on(&self.world, Channel::World, m, epoch).await
    }

    pub async fn send_chat(&self, m: Msg) -> Result<()> {
        self.send_on(&self.chat, Channel::Chat, m, 0).await
    }

    pub fn send_datagram_raw(&self, raw: Vec<u8>) -> bool {
        self.conn.send_datagram(Bytes::from(raw)).is_ok()
    }

    pub fn send_clock_ping(&self, client_send_us: u64) {
        let d = Datagram {
            header: Header { tag: Tag::ClockPing, proto_minor: 0, sender_slot: 0, tick: 0 },
            body: Body::ClockPing { client_send_us },
        };
        let _ = self.conn.send_datagram(Bytes::from(d.encode()));
    }

    pub async fn upload_snapshot_bulk(
        &self,
        upload_id: u64,
        offset: u64,
        size: u64,
        sha256: [u8; 32],
        path: &Path,
    ) -> Result<()> {
        let mut s = self.conn.open_uni().await.context("open snapshot bulk stream")?;
        s.write_all(&[Channel::Bulk as u8]).await.context("write bulk channel tag")?;
        let hdr: Msg = pb::BulkHeader {
            kind: pb::BulkKind::Snapshot as i32,
            sha256: sha256.to_vec(),
            size,
            chunk_size: CHUNK as u32,
            upload_id,
            offset,
            rev: 0,
        }
        .into();
        s.write_all(&encode_frame(&hdr.to_envelope(1)))
            .await
            .context("write snapshot BulkHeader")?;

        let mut f = tokio::fs::File::open(path)
            .await
            .with_context(|| format!("open snapshot {}", path.display()))?;
        if offset > 0 {
            f.seek(std::io::SeekFrom::Start(offset))
                .await
                .context("seek snapshot offset")?;
        }
        let mut left = size.saturating_sub(offset);
        let mut buf = vec![0u8; CHUNK];
        while left > 0 {
            let want = (left as usize).min(CHUNK);
            let n = f.read(&mut buf[..want]).await.context("read snapshot chunk")?;
            if n == 0 {
                anyhow::bail!("unexpected EOF reading snapshot {}", path.display());
            }
            s.write_all(&buf[..n]).await.context("write snapshot chunk")?;
            left -= n as u64;
        }
        s.finish().context("finish snapshot bulk stream")?;
        Ok(())
    }

    pub fn close_normal(&self, reason: &[u8]) {
        self.conn.close(quinn::VarInt::from_u32(0), reason);
    }
}

impl Drop for QuicSession {
    fn drop(&mut self) {
        for t in &self.tasks {
            t.abort();
        }
    }
}

async fn recv_snapshot_to_disk(
    s: &mut quinn::RecvStream,
    cache_dir: &Path,
    rev: u64,
    size: u64,
    want_sha: [u8; 32],
) -> Result<PathBuf> {
    tokio::fs::create_dir_all(cache_dir).await?;
    let tmp = cache_dir.join(format!(".snap-{rev}.tmp-{}-{}", std::process::id(), rand::random::<u32>()));
    let dst = cache_dir.join(format!("snap-{rev}.ess.zst"));
    let mut f = tokio::fs::File::create(&tmp).await?;
    let mut hasher = Sha256::new();
    let mut left = size;
    let mut buf = vec![0u8; CHUNK];
    while left > 0 {
        let want = (left as usize).min(CHUNK);
        let Some(n) = s.read(&mut buf[..want]).await? else {
            let _ = tokio::fs::remove_file(&tmp).await;
            anyhow::bail!("truncated snapshot bulk stream");
        };
        f.write_all(&buf[..n]).await?;
        hasher.update(&buf[..n]);
        left -= n as u64;
    }
    f.sync_all().await?;
    drop(f);
    let got: [u8; 32] = hasher.finalize().into();
    if got != want_sha {
        let _ = tokio::fs::remove_file(&tmp).await;
        anyhow::bail!("downloaded snapshot SHA-256 mismatch");
    }
    tokio::fs::rename(&tmp, &dst).await?;
    Ok(dst)
}
