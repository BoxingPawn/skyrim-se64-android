//! QUIC client transport for `coop-wh-sidecar`:
//! DER SHA-256 certificate pinning, `Hello.host_token` auth (`MemberKind::WORLD_HOST`,
//! `player_id = 1_000_000`), bulk snapshot download/upload, and exponential backoff with jitter.

use anyhow::{bail, Context, Result};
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
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::sync::mpsc;

pub const WORLD_HOST_PID: u32 = 1_000_000;
const CHUNK: usize = 32 * 1024;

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
    t.max_idle_timeout(Some(quinn::IdleTimeout::try_from(Duration::from_secs(5)).unwrap()));
    t.keep_alive_interval(Some(Duration::from_millis(1000)));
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
    PlayerStateDgram { slot: u16, tick: u32, raw_body: Vec<u8> },
    SnapshotDownloaded { rev: u64, sha256: [u8; 32], path: PathBuf },
    Closed(String),
}

pub struct ConnectParams {
    pub server: String,
    pub fingerprint: String,
    pub host_token: String,
    pub world: String,
    pub compat_hash: [u8; 32],
    pub name: String,
    pub build_id: String,
    pub save_dir: PathBuf,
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
    pub async fn connect(p: &ConnectParams) -> Result<(Self, mpsc::UnboundedReceiver<QuicEvent>)> {
        let addr: SocketAddr = tokio::net::lookup_host(&p.server)
            .await
            .with_context(|| format!("resolve {}", p.server))?
            .next()
            .with_context(|| format!("no addresses for {}", p.server))?;
        let bind: SocketAddr = if addr.is_ipv6() { "[::]:0".parse()? } else { "0.0.0.0:0".parse()? };
        let mut endpoint = quinn::Endpoint::client(bind)?;
        endpoint.set_default_client_config(build_client_config(&p.fingerprint)?);

        let conn = tokio::time::timeout(Duration::from_secs(10), endpoint.connect(addr, "se64coop")?)
            .await
            .context("QUIC connect timeout")??;
        let (mut send, mut recv) = conn.open_bi().await?;
        let hello: Msg = pb::Hello {
            proto_major: coop_proto::PROTOCOL_MAJOR,
            proto_minor: coop_proto::PROTOCOL_MINOR,
            world_compat_hash: p.compat_hash.to_vec(),
            platform: "linux-x86_64".into(),
            build_id: p.build_id.clone(),
            device_model: "se64-worldhost".into(),
            device_score: 65535,
            can_be_authority: true,
            display_name: p.name.clone(),
            credential: Some(pb::hello::Credential::HostToken(p.host_token.clone())),
            world: p.world.clone(),
            join_trigger: None,
        }
        .into();
        send.write_all(&encode_frame(&hello.to_envelope(1))).await?;

        let (env, _) = tokio::time::timeout(Duration::from_secs(10), read_frame(&mut recv))
            .await
            .context("Welcome timeout")??
            .context("control stream closed before Welcome")?;
        let welcome = match Msg::from_envelope(&env)? {
            Msg::Welcome(w) => w,
            Msg::Reject(r) => bail!(
                "rejected by server: {} {}",
                pb::RejectCode::try_from(r.code).map(|c| c.as_str_name()).unwrap_or("?"),
                r.detail
            ),
            other => bail!("expected Welcome, got {:?}", other.msg_type()),
        };
        if welcome.player_id < WORLD_HOST_PID {
            bail!("server assigned non-world-host player_id {}", welcome.player_id);
        }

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
            let save_dir = p.save_dir.clone();
            tasks.push(tokio::spawn(async move {
                while let Ok(mut s) = conn.accept_uni().await {
                    let tx = tx.clone();
                    let save_dir = save_dir.clone();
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
                                if let Ok(path) = recv_snapshot_to_disk(&mut s, &save_dir, h.rev, h.size, want_sha).await {
                                    let _ = tx.send(QuicEvent::SnapshotDownloaded { rev: h.rev, sha256: want_sha, path });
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
                    if let Ok(d) = Datagram::decode(&b) {
                        if let Body::PlayerState(_) = d.body {
                            if b.len() > coop_proto::datagram::HEADER_LEN {
                                let _ = tx.send(QuicEvent::PlayerStateDgram {
                                    slot: d.header.sender_slot,
                                    tick: d.header.tick,
                                    raw_body: b[coop_proto::datagram::HEADER_LEN..].to_vec(),
                                });
                            }
                        }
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

    pub async fn send_world_raw_env(&self, mut env: pb::Envelope, epoch: u64) -> Result<()> {
        let mut g = self.world.lock().await;
        if g.is_none() {
            let mut s = self.conn.open_uni().await?;
            s.write_all(&[Channel::World as u8]).await?;
            *g = Some((s, 0));
        }
        let (s, seq) = g.as_mut().unwrap();
        *seq += 1;
        env.seq = *seq;
        env.lease_epoch = epoch;
        s.write_all(&encode_frame(&env)).await?;
        Ok(())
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

    /// Stream a file from disk over a bulk stream as `BulkKind::Snapshot`.
    pub async fn upload_snapshot_file(&self, upload_id: u64, offset: u64, size: u64, sha256: [u8; 32], path: &Path) -> Result<()> {
        let mut s = self.conn.open_uni().await?;
        s.write_all(&[Channel::Bulk as u8]).await?;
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
        s.write_all(&encode_frame(&hdr.to_envelope(1))).await?;
        let mut f = tokio::fs::File::open(path).await.with_context(|| format!("open {}", path.display()))?;
        tokio::io::AsyncSeekExt::seek(&mut f, std::io::SeekFrom::Start(offset)).await?;
        let mut left = size.saturating_sub(offset);
        let mut buf = vec![0u8; CHUNK];
        while left > 0 {
            let want = (left as usize).min(CHUNK);
            let n = f.read(&mut buf[..want]).await?;
            anyhow::ensure!(n > 0, "checkpoint file shorter than expected");
            s.write_all(&buf[..n]).await?;
            left -= n as u64;
        }
        s.finish()?;
        let _ = tokio::time::timeout(Duration::from_secs(30), s.stopped()).await;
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
    save_dir: &Path,
    rev: u64,
    size: u64,
    want_sha: [u8; 32],
) -> Result<PathBuf> {
    tokio::fs::create_dir_all(save_dir).await?;
    let tmp = save_dir.join(format!(".snap-{rev}.tmp-{}", std::process::id()));
    let dst = save_dir.join(format!("snap-{rev}.ess.zst"));
    let mut f = tokio::fs::File::create(&tmp).await?;
    let mut hasher = Sha256::new();
    let mut left = size;
    let mut buf = vec![0u8; CHUNK];
    while left > 0 {
        let want = (left as usize).min(CHUNK);
        let Some(n) = s.read(&mut buf[..want]).await? else {
            let _ = tokio::fs::remove_file(&tmp).await;
            bail!("truncated snapshot bulk stream");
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
        bail!("downloaded snapshot SHA-256 mismatch");
    }
    tokio::fs::rename(&tmp, &dst).await?;
    Ok(dst)
}

pub fn sha256_file_and_size(path: &Path) -> Result<([u8; 32], u64)> {
    let mut f = std::fs::File::open(path).with_context(|| format!("open {}", path.display()))?;
    let mut h = Sha256::new();
    let mut buf = vec![0u8; 64 * 1024];
    let mut total = 0u64;
    loop {
        let n = std::io::Read::read(&mut f, &mut buf)?;
        if n == 0 {
            break;
        }
        h.update(&buf[..n]);
        total += n as u64;
    }
    Ok((h.finalize().into(), total))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn backoff_is_bounded_and_growing() {
        let d0 = backoff_delay(0);
        let d6 = backoff_delay(6);
        let d20 = backoff_delay(20);
        assert!(d0 >= Duration::from_millis(150) && d0 <= Duration::from_millis(400));
        assert!(d6 >= Duration::from_millis(10_000) && d6 <= Duration::from_millis(19_000));
        assert!(d20 <= Duration::from_millis(19_000));
    }
}
