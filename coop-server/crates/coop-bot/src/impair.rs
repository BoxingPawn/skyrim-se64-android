//! In-process network impairment: a UDP socket wrapper under QUIC, so losses hit both
//! datagrams and reliable streams (QUIC retransmits). Loss/delay/jitter/duplication on
//! egress, loss on ingress, and a blackhole switch that simulates a killed process.

use quinn::udp::{RecvMeta, Transmit};
use quinn::{AsyncUdpSocket, UdpPoller};
use rand::{rngs::SmallRng, Rng, SeedableRng};
use std::io::{self, IoSliceMut};
use std::net::SocketAddr;
use std::pin::Pin;
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering::Relaxed};
use std::sync::{Arc, Mutex};
use std::task::{Context, Poll};
use std::time::Duration;

#[derive(Clone, Debug, Default)]
pub struct ImpairCfg {
    /// Egress loss probability 0..1.
    pub loss: f64,
    /// Ingress loss probability 0..1.
    pub loss_in: f64,
    /// Egress one-way delay.
    pub delay_ms: u32,
    /// Uniform +- jitter on the egress delay (causes reordering).
    pub jitter_ms: u32,
    /// Egress duplication probability.
    pub dup: f64,
    /// Egress reorder probability: the packet is held back by an extra delay so later
    /// packets overtake it. Without it, jitter keeps the packet order (like a real queue).
    pub reorder: f64,
}

#[derive(Debug)]
pub struct Knobs {
    loss_ppm: AtomicU32,
    loss_in_ppm: AtomicU32,
    delay_ms: AtomicU32,
    jitter_ms: AtomicU32,
    dup_ppm: AtomicU32,
    reorder_ppm: AtomicU32,
    pub blackhole: AtomicBool,
}

impl Knobs {
    pub fn new(c: &ImpairCfg) -> Arc<Knobs> {
        let ppm = |p: f64| (p.clamp(0.0, 1.0) * 1e6) as u32;
        Arc::new(Knobs {
            loss_ppm: AtomicU32::new(ppm(c.loss)),
            loss_in_ppm: AtomicU32::new(ppm(c.loss_in)),
            delay_ms: AtomicU32::new(c.delay_ms),
            jitter_ms: AtomicU32::new(c.jitter_ms),
            dup_ppm: AtomicU32::new(ppm(c.dup)),
            reorder_ppm: AtomicU32::new(ppm(c.reorder)),
            blackhole: AtomicBool::new(false),
        })
    }
}

struct Delayed {
    at: tokio::time::Instant,
    data: Vec<u8>,
    dest: SocketAddr,
    ecn: Option<quinn::udp::EcnCodepoint>,
    src_ip: Option<std::net::IpAddr>,
}

#[derive(Debug)]
pub struct ImpairSocket {
    inner: Arc<dyn AsyncUdpSocket>,
    knobs: Arc<Knobs>,
    rng: Mutex<SmallRng>,
    /// In-order delay line (one task), and the last scheduled send time.
    line: tokio::sync::mpsc::UnboundedSender<DelayedBox>,
    last_at: Mutex<Option<tokio::time::Instant>>,
}

pub struct DelayedBox(Delayed);
impl std::fmt::Debug for DelayedBox {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("Delayed")
    }
}

fn send_now(inner: &Arc<dyn AsyncUdpSocket>, d: &Delayed) {
    let tr = Transmit { destination: d.dest, ecn: d.ecn, contents: &d.data, segment_size: None, src_ip: d.src_ip };
    let _ = inner.try_send(&tr); // WouldBlock = an extra loss, acceptable here
}

impl ImpairSocket {
    /// Must be called inside a tokio runtime (spawns the delay line).
    pub fn new(inner: Arc<dyn AsyncUdpSocket>, knobs: Arc<Knobs>) -> Arc<ImpairSocket> {
        let (tx, mut rx) = tokio::sync::mpsc::unbounded_channel::<DelayedBox>();
        let i2 = inner.clone();
        tokio::spawn(async move {
            while let Some(DelayedBox(d)) = rx.recv().await {
                tokio::time::sleep_until(d.at).await;
                send_now(&i2, &d);
            }
        });
        Arc::new(ImpairSocket { inner, knobs, rng: Mutex::new(SmallRng::from_entropy()), line: tx, last_at: Mutex::new(None) })
    }
    fn roll(&self, ppm: u32) -> bool {
        ppm > 0 && self.rng.lock().unwrap().gen_range(0..1_000_000) < ppm
    }
}

impl AsyncUdpSocket for ImpairSocket {
    fn create_io_poller(self: Arc<Self>) -> Pin<Box<dyn UdpPoller>> {
        self.inner.clone().create_io_poller()
    }

    fn try_send(&self, t: &Transmit) -> io::Result<()> {
        let k = &self.knobs;
        if k.blackhole.load(Relaxed) || self.roll(k.loss_ppm.load(Relaxed)) {
            return Ok(()); // dropped
        }
        let copies = if self.roll(k.dup_ppm.load(Relaxed)) { 2 } else { 1 };
        let base = k.delay_ms.load(Relaxed) as i64;
        let jit = k.jitter_ms.load(Relaxed) as i64;
        let reorder = self.roll(k.reorder_ppm.load(Relaxed));
        for _ in 0..copies {
            let d = if jit > 0 { base + self.rng.lock().unwrap().gen_range(-jit..=jit) } else { base }.max(0);
            if d == 0 && !reorder {
                self.inner.try_send(t)?;
                continue;
            }
            let pkt = Delayed {
                at: tokio::time::Instant::now() + Duration::from_millis(d as u64),
                data: t.contents.to_vec(),
                dest: t.destination,
                ecn: t.ecn,
                src_ip: t.src_ip,
            };
            if reorder {
                // Held back by an extra delay on its own timer: later packets overtake it.
                let inner = self.inner.clone();
                let extra = Duration::from_millis((jit.max(10) * 2) as u64);
                tokio::spawn(async move {
                    tokio::time::sleep_until(pkt.at + extra).await;
                    send_now(&inner, &pkt);
                });
            } else {
                // Jitter without reordering: never earlier than the previous packet.
                let mut last = self.last_at.lock().unwrap();
                let at = match *last {
                    Some(l) if l > pkt.at => l,
                    _ => pkt.at,
                };
                *last = Some(at);
                let _ = self.line.send(DelayedBox(Delayed { at, ..pkt }));
            }
        }
        Ok(())
    }

    fn poll_recv(&self, cx: &mut Context, bufs: &mut [IoSliceMut<'_>], meta: &mut [RecvMeta]) -> Poll<io::Result<usize>> {
        loop {
            match self.inner.poll_recv(cx, bufs, meta) {
                Poll::Ready(Ok(n)) => {
                    if self.knobs.blackhole.load(Relaxed) {
                        continue;
                    }
                    let ppm = self.knobs.loss_in_ppm.load(Relaxed);
                    let mut kept = 0;
                    for i in 0..n {
                        if self.roll(ppm) {
                            continue;
                        }
                        if kept != i {
                            let len = meta[i].len;
                            let (a, b) = bufs.split_at_mut(i);
                            a[kept][..len].copy_from_slice(&b[0][..len]);
                            meta[kept] = meta[i];
                        }
                        kept += 1;
                    }
                    if kept == 0 {
                        continue;
                    }
                    return Poll::Ready(Ok(kept));
                }
                other => return other,
            }
        }
    }

    fn local_addr(&self) -> io::Result<SocketAddr> {
        self.inner.local_addr()
    }
    fn max_transmit_segments(&self) -> usize {
        1
    }
    fn max_receive_segments(&self) -> usize {
        self.inner.max_receive_segments()
    }
    fn may_fragment(&self) -> bool {
        self.inner.may_fragment()
    }
}
