//! State shared by all worlds and connections.

use crate::auth::{AdminToken, InviteStore};
use crate::config::Config;
use crate::metrics::Metrics;
use crate::players::Players;
use bytes::Bytes;
use coop_proto::pb;
use std::path::PathBuf;
use std::sync::Mutex;
use std::time::Instant;

/// QUIC application close codes.
pub mod close {
    pub const NORMAL: u32 = 0;
    pub const PROTOCOL: u32 = 1;
    pub const KICK: u32 = 2;
    pub const REPLACED: u32 = 3;
    pub const SHUTDOWN: u32 = 4;
    pub const RATE: u32 = 5;
    pub const REJECT: u32 = 6;
    pub const SLOW: u32 = 7;
}

/// The network side of one connection, abstracted for tests.
pub trait Peer: Send + Sync {
    fn send_datagram(&self, b: Bytes) -> bool;
    fn close(&self, code: u32, reason: &str);
    fn rtt_ms(&self) -> u32;
}

impl Peer for quinn::Connection {
    fn send_datagram(&self, b: Bytes) -> bool {
        quinn::Connection::send_datagram(self, b).is_ok()
    }
    fn close(&self, code: u32, reason: &str) {
        quinn::Connection::close(self, quinn::VarInt::from_u32(code), reason.as_bytes())
    }
    fn rtt_ms(&self) -> u32 {
        self.rtt().as_millis().min(u32::MAX as u128) as u32
    }
}

pub enum BulkSrc {
    File { path: PathBuf, offset: u64 },
    Bytes(Vec<u8>),
}

/// Outbound work for a connection's writer task.
pub enum Out {
    Control(pb::Envelope),
    World(pb::Envelope),
    Chat(pb::Envelope),
    Bulk { header: pb::BulkHeader, src: BulkSrc },
}

pub struct Shared {
    pub cfg: Config,
    pub metrics: Metrics,
    pub start: Instant,
    pub players: Mutex<Players>,
    pub invites: Mutex<InviteStore>,
    pub admin: AdminToken,
    /// SHA-256 of the world-host credential (None = world-hosts disabled).
    pub host_token: Option<[u8; 32]>,
    pub fingerprint: String,
}

impl Shared {
    pub fn now_us(&self) -> u64 {
        self.start.elapsed().as_micros() as u64
    }
}
