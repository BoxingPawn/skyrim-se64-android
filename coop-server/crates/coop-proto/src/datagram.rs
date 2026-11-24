//! Packed little-endian datagrams (QUIC DATAGRAM frames, channel U0).
//!
//! Header (8 bytes): `u8 tag | u8 proto_minor | u16 sender_slot | u32 tick`.
//! The server overwrites `sender_slot` with the real slot of the sender on forward.
//! See docs/PROTOCOL.md for the byte layout of every body.

use crate::MAX_DATAGRAM;

pub const HEADER_LEN: usize = 8;
pub const MAX_ANIM_VARS: usize = 8;
pub const MAX_NPCS_PER_DATAGRAM: usize = 12;
pub const MAX_VOICE_PAYLOAD: usize = 640;
/// Fixed part of a PlayerState body (without anim vars).
pub const PLAYER_STATE_FIXED: usize = 50;

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Tag {
    PlayerState = 1,
    NpcState = 2,
    ClockPing = 3,
    ClockPong = 4,
    VoiceFrame = 5,
}

impl Tag {
    pub fn from_u8(v: u8) -> Option<Tag> {
        Some(match v {
            1 => Tag::PlayerState,
            2 => Tag::NpcState,
            3 => Tag::ClockPing,
            4 => Tag::ClockPong,
            5 => Tag::VoiceFrame,
            _ => return None,
        })
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Header {
    pub tag: Tag,
    pub proto_minor: u8,
    pub sender_slot: u16,
    pub tick: u32,
}

pub mod flags {
    pub const IN_INTERIOR: u8 = 1 << 0;
    pub const SNEAKING: u8 = 1 << 1;
    pub const SPRINTING: u8 = 1 << 2;
    pub const WEAPON_DRAWN: u8 = 1 << 3;
    pub const MOUNTED: u8 = 1 << 4;
    pub const SWIMMING: u8 = 1 << 5;
    pub const DEAD: u8 = 1 << 6;
    pub const IN_DIALOGUE: u8 = 1 << 7;
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub struct AnimVar {
    pub index: u8,
    pub value: u16,
}

#[derive(Clone, Debug, PartialEq, Default)]
pub struct PlayerState {
    pub sample_time_us: u64,
    pub cell: u32,
    pub flags: u8,
    pub pos: [f32; 3],
    pub rot_z: f32,
    pub rot_x: f32,
    pub vel: [i16; 3],
    pub move_dir: u8,
    pub speed: u8,
    pub anim_state_id: u16,
    pub anim_vars: Vec<AnimVar>,
    pub health_pct: u16,
    pub magicka_pct: u16,
    pub stamina_pct: u16,
}

#[derive(Clone, Debug, PartialEq, Default)]
pub struct NpcEntry {
    pub net_id: u32,
    pub state: PlayerState,
}

#[derive(Clone, Debug, PartialEq, Eq, Default)]
pub struct VoiceFrame {
    pub seq: u16,
    /// 0 = 16 kHz mono IMA-ADPCM (4-byte predictor/index header + packed nibbles).
    pub codec: u8,
    /// Bit 0 = sneaking/whisper, Bit 1 = shared dialogue boost.
    pub flags: u8,
    pub rms: u8,
    pub lip_open: u8,
    pub lip_round: u8,
    pub lip_fric: u8,
    pub payload: Vec<u8>,
}

#[derive(Clone, Debug, PartialEq)]
pub enum Body {
    PlayerState(PlayerState),
    NpcState(Vec<NpcEntry>),
    ClockPing { client_send_us: u64 },
    ClockPong { client_send_us: u64, server_recv_us: u64, server_send_us: u64 },
    VoiceFrame(VoiceFrame),
}

#[derive(Clone, Debug, PartialEq)]
pub struct Datagram {
    pub header: Header,
    pub body: Body,
}

#[derive(Debug, thiserror::Error, PartialEq, Eq)]
pub enum DgError {
    #[error("datagram too short")]
    Short,
    #[error("datagram too long")]
    TooLong,
    #[error("unknown tag {0}")]
    BadTag(u8),
    #[error("tag/body mismatch")]
    TagMismatch,
    #[error("bad count")]
    BadCount,
    #[error("trailing bytes")]
    Trailing,
}

struct Rd<'a> {
    b: &'a [u8],
    p: usize,
}
impl<'a> Rd<'a> {
    fn take(&mut self, n: usize) -> Result<&'a [u8], DgError> {
        if self.b.len() - self.p < n {
            return Err(DgError::Short);
        }
        let s = &self.b[self.p..self.p + n];
        self.p += n;
        Ok(s)
    }
    fn u8(&mut self) -> Result<u8, DgError> {
        Ok(self.take(1)?[0])
    }
    fn u16(&mut self) -> Result<u16, DgError> {
        Ok(u16::from_le_bytes(self.take(2)?.try_into().unwrap()))
    }
    fn i16(&mut self) -> Result<i16, DgError> {
        Ok(i16::from_le_bytes(self.take(2)?.try_into().unwrap()))
    }
    fn u32(&mut self) -> Result<u32, DgError> {
        Ok(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    fn u64(&mut self) -> Result<u64, DgError> {
        Ok(u64::from_le_bytes(self.take(8)?.try_into().unwrap()))
    }
    fn f32(&mut self) -> Result<f32, DgError> {
        Ok(f32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
}

fn put_ps(out: &mut Vec<u8>, s: &PlayerState) {
    out.extend_from_slice(&s.sample_time_us.to_le_bytes());
    out.extend_from_slice(&s.cell.to_le_bytes());
    out.push(s.flags);
    for v in s.pos {
        out.extend_from_slice(&v.to_le_bytes());
    }
    out.extend_from_slice(&s.rot_z.to_le_bytes());
    out.extend_from_slice(&s.rot_x.to_le_bytes());
    for v in s.vel {
        out.extend_from_slice(&v.to_le_bytes());
    }
    out.push(s.move_dir);
    out.push(s.speed);
    out.extend_from_slice(&s.anim_state_id.to_le_bytes());
    let n = s.anim_vars.len().min(MAX_ANIM_VARS);
    out.push(n as u8);
    for v in &s.anim_vars[..n] {
        out.push(v.index);
        out.extend_from_slice(&v.value.to_le_bytes());
    }
    out.extend_from_slice(&s.health_pct.to_le_bytes());
    out.extend_from_slice(&s.magicka_pct.to_le_bytes());
    out.extend_from_slice(&s.stamina_pct.to_le_bytes());
}

fn get_ps(r: &mut Rd) -> Result<PlayerState, DgError> {
    let mut s = PlayerState {
        sample_time_us: r.u64()?,
        cell: r.u32()?,
        flags: r.u8()?,
        ..Default::default()
    };
    for i in 0..3 {
        s.pos[i] = r.f32()?;
    }
    s.rot_z = r.f32()?;
    s.rot_x = r.f32()?;
    for i in 0..3 {
        s.vel[i] = r.i16()?;
    }
    s.move_dir = r.u8()?;
    s.speed = r.u8()?;
    s.anim_state_id = r.u16()?;
    let n = r.u8()? as usize;
    if n > MAX_ANIM_VARS {
        return Err(DgError::BadCount);
    }
    for _ in 0..n {
        s.anim_vars.push(AnimVar { index: r.u8()?, value: r.u16()? });
    }
    s.health_pct = r.u16()?;
    s.magicka_pct = r.u16()?;
    s.stamina_pct = r.u16()?;
    Ok(s)
}

impl Datagram {
    pub fn encode(&self) -> Vec<u8> {
        let mut out = Vec::with_capacity(96);
        out.push(self.header.tag as u8);
        out.push(self.header.proto_minor);
        out.extend_from_slice(&self.header.sender_slot.to_le_bytes());
        out.extend_from_slice(&self.header.tick.to_le_bytes());
        match &self.body {
            Body::PlayerState(s) => put_ps(&mut out, s),
            Body::NpcState(list) => {
                out.push(list.len().min(MAX_NPCS_PER_DATAGRAM) as u8);
                for e in list.iter().take(MAX_NPCS_PER_DATAGRAM) {
                    out.extend_from_slice(&e.net_id.to_le_bytes());
                    put_ps(&mut out, &e.state);
                }
            }
            Body::ClockPing { client_send_us } => out.extend_from_slice(&client_send_us.to_le_bytes()),
            Body::ClockPong { client_send_us, server_recv_us, server_send_us } => {
                out.extend_from_slice(&client_send_us.to_le_bytes());
                out.extend_from_slice(&server_recv_us.to_le_bytes());
                out.extend_from_slice(&server_send_us.to_le_bytes());
            }
            Body::VoiceFrame(v) => {
                let n = v.payload.len().min(MAX_VOICE_PAYLOAD);
                out.extend_from_slice(&v.seq.to_le_bytes());
                out.push(v.codec);
                out.push(v.flags);
                out.push(v.rms);
                out.push(v.lip_open);
                out.push(v.lip_round);
                out.push(v.lip_fric);
                out.extend_from_slice(&(n as u16).to_le_bytes());
                out.extend_from_slice(&v.payload[..n]);
            }
        }
        out
    }

    /// Strict structural decode: exact length, bounded counts. Never panics.
    pub fn decode(b: &[u8]) -> Result<Datagram, DgError> {
        if b.len() > MAX_DATAGRAM {
            return Err(DgError::TooLong);
        }
        let header = decode_header(b)?;
        let mut r = Rd { b, p: HEADER_LEN };
        let body = match header.tag {
            Tag::PlayerState => Body::PlayerState(get_ps(&mut r)?),
            Tag::NpcState => {
                let n = r.u8()? as usize;
                if n == 0 || n > MAX_NPCS_PER_DATAGRAM {
                    return Err(DgError::BadCount);
                }
                let mut v = Vec::with_capacity(n);
                for _ in 0..n {
                    v.push(NpcEntry { net_id: r.u32()?, state: get_ps(&mut r)? });
                }
                Body::NpcState(v)
            }
            Tag::ClockPing => Body::ClockPing { client_send_us: r.u64()? },
            Tag::ClockPong => Body::ClockPong {
                client_send_us: r.u64()?,
                server_recv_us: r.u64()?,
                server_send_us: r.u64()?,
            },
            Tag::VoiceFrame => {
                let seq = r.u16()?;
                let codec = r.u8()?;
                let flags = r.u8()?;
                let rms = r.u8()?;
                let lip_open = r.u8()?;
                let lip_round = r.u8()?;
                let lip_fric = r.u8()?;
                let plen = r.u16()? as usize;
                if plen == 0 || plen > MAX_VOICE_PAYLOAD {
                    return Err(DgError::BadCount);
                }
                let payload = r.take(plen)?.to_vec();
                Body::VoiceFrame(VoiceFrame {
                    seq,
                    codec,
                    flags,
                    rms,
                    lip_open,
                    lip_round,
                    lip_fric,
                    payload,
                })
            }
        };
        if r.p != b.len() {
            return Err(DgError::Trailing);
        }
        Ok(Datagram { header, body })
    }
}

pub fn decode_header(b: &[u8]) -> Result<Header, DgError> {
    if b.len() < HEADER_LEN {
        return Err(DgError::Short);
    }
    let tag = Tag::from_u8(b[0]).ok_or(DgError::BadTag(b[0]))?;
    Ok(Header {
        tag,
        proto_minor: b[1],
        sender_slot: u16::from_le_bytes([b[2], b[3]]),
        tick: u32::from_le_bytes([b[4], b[5], b[6], b[7]]),
    })
}

/// Overwrite the sender slot in an encoded datagram (server forward path).
pub fn stamp_sender_slot(b: &mut [u8], slot: u16) {
    if b.len() >= HEADER_LEN {
        b[2..4].copy_from_slice(&slot.to_le_bytes());
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample() -> PlayerState {
        PlayerState {
            sample_time_us: 0x0102030405060708,
            cell: 0x3c,
            flags: flags::SPRINTING | flags::WEAPON_DRAWN,
            pos: [1.5, -2.0, 1000.25],
            rot_z: 3.0,
            rot_x: -0.5,
            vel: [100, -200, 0],
            move_dir: 7,
            speed: 200,
            anim_state_id: 0x1234,
            anim_vars: vec![AnimVar { index: 1, value: 0xabcd }, AnimVar { index: 9, value: 2 }],
            health_pct: 10000,
            magicka_pct: 5000,
            stamina_pct: 1,
        }
    }

    /// Golden vector shared with the C client (docs/PROTOCOL.md). Do not change.
    pub const GOLDEN_PLAYER_STATE: &str = concat!(
        "01", "00", "0200", "2a000000",
        "0807060504030201", "3c000000", "0c",
        "0000c03f", "000000c0", "00107a44",
        "00004040", "000000bf",
        "6400", "38ff", "0000",
        "07", "c8", "3412",
        "02", "01cdab", "090200",
        "1027", "8813", "0100"
    );

    #[test]
    fn golden_player_state() {
        let d = Datagram {
            header: Header { tag: Tag::PlayerState, proto_minor: 0, sender_slot: 2, tick: 42 },
            body: Body::PlayerState(sample()),
        };
        let enc = d.encode();
        assert_eq!(hex::encode(&enc), GOLDEN_PLAYER_STATE);
        assert_eq!(enc.len(), HEADER_LEN + PLAYER_STATE_FIXED + 6);
        assert_eq!(Datagram::decode(&enc).unwrap(), d);
    }

    #[test]
    fn max_sizes_fit() {
        let mut s = sample();
        s.anim_vars = vec![AnimVar::default(); MAX_ANIM_VARS];
        let d = Datagram {
            header: Header { tag: Tag::NpcState, proto_minor: 0, sender_slot: 0, tick: 1 },
            body: Body::NpcState(vec![NpcEntry { net_id: 1, state: s }; MAX_NPCS_PER_DATAGRAM]),
        };
        let enc = d.encode();
        assert!(enc.len() <= MAX_DATAGRAM, "{}", enc.len());
        assert_eq!(Datagram::decode(&enc).unwrap(), d);
    }

    #[test]
    fn voice_frame_roundtrip() {
        let d = Datagram {
            header: Header { tag: Tag::VoiceFrame, proto_minor: 0, sender_slot: 1, tick: 77 },
            body: Body::VoiceFrame(VoiceFrame {
                seq: 77,
                codec: 0,
                flags: 0x03,
                rms: 180,
                lip_open: 210,
                lip_round: 95,
                lip_fric: 40,
                payload: vec![0x11, 0x22, 0x33, 0x44, 0x55, 0x66],
            }),
        };
        let enc = d.encode();
        assert_eq!(enc.len(), HEADER_LEN + 10 + 6);
        assert_eq!(Datagram::decode(&enc).unwrap(), d);
    }

    #[test]
    fn rejects() {
        assert_eq!(Datagram::decode(&[]), Err(DgError::Short));
        assert_eq!(Datagram::decode(&[9, 0, 0, 0, 0, 0, 0, 0]), Err(DgError::BadTag(9)));
        let mut p = Datagram {
            header: Header { tag: Tag::ClockPing, proto_minor: 0, sender_slot: 0, tick: 0 },
            body: Body::ClockPing { client_send_us: 5 },
        }
        .encode();
        p.push(0);
        assert_eq!(Datagram::decode(&p), Err(DgError::Trailing));
    }
}
