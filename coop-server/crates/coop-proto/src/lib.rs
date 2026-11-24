//! SE64 co-op wire protocol (phase 1).
//!
//! * `pb`: prost types generated from `proto/coop.proto`.
//! * [`frame`]: reliable stream framing (`u32 LE len` + `Envelope`).
//! * [`msg`]: typed view over `Envelope.type` + payload.
//! * [`datagram`]: packed little-endian datagrams (PlayerState, NpcState, clock).
//! * [`validate`]: bounds checks applied to untrusted input.

pub mod pb {
    #![allow(clippy::all)]
    include!(concat!(env!("OUT_DIR"), "/se64coop.v1.rs"));
}

pub mod datagram;
pub mod frame;
pub mod model;
pub mod msg;
pub mod validate;

/// Major version: must match exactly.
pub const PROTOCOL_MAJOR: u32 = 1;
/// Minor version: negotiated as min(client, server).
pub const PROTOCOL_MINOR: u32 = 0;
/// QUIC ALPN.
pub const ALPN: &[u8] = b"se64coop/1";
/// Canonical default synthetic compatibility-hash seed shared by `coop-bot` and `coop-wh-sidecar`
/// when `COOP_WORLD_COMPAT_HASH` is not pinned to a real game EXE+ESM hash.
pub const DEFAULT_SYNTHETIC_COMPAT_SEED: &[u8] = b"se64coop-bot-compat-v1";
/// Max reliable frame body (Envelope) size.
pub const MAX_FRAME: usize = 64 * 1024;
/// Max datagram payload. UDP packets stay <= 1200 B (no IP fragmentation on mobile);
/// QUIC short header + DATAGRAM frame + AEAD tag need ~40 B of that.
pub const MAX_DATAGRAM: usize = 1100;

/// First byte of every unidirectional stream: which channel it carries.
#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Channel {
    World = 2,
    Chat = 3,
    Bulk = 4,
}

impl Channel {
    pub fn from_u8(v: u8) -> Option<Channel> {
        match v {
            2 => Some(Channel::World),
            3 => Some(Channel::Chat),
            4 => Some(Channel::Bulk),
            _ => None,
        }
    }
}
