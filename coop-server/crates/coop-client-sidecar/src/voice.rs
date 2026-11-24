//! Local UDP loopback voice bridge & lock-free lip-sync SHM for Android `Se64VoiceEngine.java`
//! and the SE64 C engine (`coop_voice_lip64.h`).
//!
//! Wire format on `127.0.0.1:<port>` (port written atomically to `<run_dir>/coop-voice.port`):
//! - Java -> Sidecar heartbeat: `[b'C', b'V', b'H', b'B']` (4 bytes)
//! - Java -> Sidecar TX voice:
//!     `u32 'CVTX' | u16 seq | u8 codec | u8 flags | u8 rms | u8 lip_open | u8 lip_round | u8 lip_fric | u16 plen | payload[plen]`
//! - Sidecar -> Java RX voice:
//!     `u32 'CVRX' | u16 sender_slot | u16 seq | u8 codec | u8 flags | u8 rms | u8 lip_open | u8 lip_round | u8 lip_fric | u8 same_cell | i8 pan_i8 | u16 dist_dm | u16 plen | payload[plen]`
//!
//! Lip-sync SHM (`<run_dir>/coop-voice-lip.shm`, 128 bytes fixed POD, little-endian):
//!   offset 0:   u32 magic = 0x4C564553 ('SEVL')
//!   offset 4:   u32 version = 1
//!   offset 8:   u64 seq (monotonic update counter)
//!   offset 16:  u64 write_time_ms (monotonic epoch ms)
//!   offset 24:  4 x SlotEntry (24 bytes each = 96 bytes, total 120 bytes, padded to 128 bytes):
//!     +0:  u32 player_id
//!     +4:  u8  slot (0..3)
//!     +5:  u8  lip_open (0..255)
//!     +6:  u8  lip_round (0..255)
//!     +7:  u8  lip_fric (0..255)
//!     +8:  u8  rms (0..255)
//!     +9:  u8  flags (bit 0 = speaking, bit 1 = whispering)
//!     +10: u16 pad
//!     +12: u32 pad2
//!     +16: u64 updated_ms

use coop_proto::datagram::{flags as ps_flags, PlayerState, VoiceFrame, MAX_VOICE_PAYLOAD};
use std::fs::OpenOptions;
use std::io::Write;
use std::net::SocketAddr;
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};
use tokio::net::UdpSocket;

pub const MAGIC_CVHB: [u8; 4] = *b"CVHB";
pub const MAGIC_CVTX: [u8; 4] = *b"CVTX";
pub const MAGIC_CVRX: [u8; 4] = *b"CVRX";

pub const LIP_SHM_MAGIC: u32 = 0x4C56_4553; // 'SEVL'
pub const LIP_SHM_VERSION: u32 = 1;
pub const LIP_SHM_SIZE: usize = 128;
pub const MAX_SLOTS: usize = 4;

/// Skyrim uses ~70 world units per meter (matching `coop_client_loop64.h`).
const SKYRIM_UNITS_PER_METER: f32 = 70.0;

#[derive(Clone, Copy, Debug, Default)]
pub struct LipSlot {
    pub player_id: u32,
    pub slot: u8,
    pub lip_open: u8,
    pub lip_round: u8,
    pub lip_fric: u8,
    pub rms: u8,
    pub flags: u8,
    pub updated_ms: u64,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SpatialInfo {
    pub same_cell: u8,
    pub pan_i8: i8,
    pub dist_dm: u16,
    pub remote_sneaking: bool,
}

/// Compute 3D proximity distance (decimeters) and equal-angle stereo pan (-100..+100)
/// from Skyrim `PlayerState` coordinates and listener yaw (`rot_z`, radians).
pub fn compute_spatial(local: Option<&PlayerState>, remote: Option<&PlayerState>) -> SpatialInfo {
    let (Some(l), Some(r)) = (local, remote) else {
        return SpatialInfo {
            same_cell: 1,
            pan_i8: 0,
            dist_dm: 0xFFFF,
            remote_sneaking: remote.map(|s| (s.flags & ps_flags::SNEAKING) != 0).unwrap_or(false),
        };
    };
    let remote_sneaking = (r.flags & ps_flags::SNEAKING) != 0;
    let same_cell = if l.cell == 0 || r.cell == 0 || l.cell == r.cell { 1u8 } else { 0u8 };
    if same_cell == 0 {
        return SpatialInfo { same_cell: 0, pan_i8: 0, dist_dm: 0xFFFF, remote_sneaking };
    }
    let dx = r.pos[0] - l.pos[0];
    let dy = r.pos[1] - l.pos[1];
    let dz = r.pos[2] - l.pos[2];
    let dist_u = (dx * dx + dy * dy + dz * dz).sqrt();
    let dist_m = dist_u / SKYRIM_UNITS_PER_METER;
    let dist_dm = (dist_m * 10.0).round().clamp(0.0, 65534.0) as u16;

    // Skyrim Z rotation: yaw=0 faces +Y (north), +rot_z rotates clockwise toward +X (east).
    // Right unit vector in XY plane = (cos(rot_z), -sin(rot_z)).
    let horiz = (dx * dx + dy * dy).sqrt();
    let pan_f = if horiz < 15.0 {
        0.0
    } else {
        let right_x = l.rot_z.cos();
        let right_y = -l.rot_z.sin();
        ((dx * right_x + dy * right_y) / horiz.max(SKYRIM_UNITS_PER_METER)).clamp(-1.0, 1.0)
    };
    let pan_i8 = (pan_f * 100.0).round().clamp(-100.0, 100.0) as i8;
    SpatialInfo { same_cell, pan_i8, dist_dm, remote_sneaking }
}

pub enum LocalVoiceEvent {
    Heartbeat(SocketAddr),
    TxFrame { addr: SocketAddr, frame: VoiceFrame },
}

pub fn decode_local_udp(buf: &[u8], addr: SocketAddr) -> Option<LocalVoiceEvent> {
    if buf.len() < 4 {
        return None;
    }
    if buf[0..4] == MAGIC_CVHB {
        return Some(LocalVoiceEvent::Heartbeat(addr));
    }
    if buf[0..4] != MAGIC_CVTX || buf.len() < 14 {
        return None;
    }
    let seq = u16::from_le_bytes([buf[4], buf[5]]);
    let codec = buf[6];
    let flags = buf[7];
    let rms = buf[8];
    let lip_open = buf[9];
    let lip_round = buf[10];
    let lip_fric = buf[11];
    let plen = u16::from_le_bytes([buf[12], buf[13]]) as usize;
    if plen == 0 || plen > MAX_VOICE_PAYLOAD || buf.len() < 14 + plen {
        return None;
    }
    Some(LocalVoiceEvent::TxFrame {
        addr,
        frame: VoiceFrame {
            seq,
            codec,
            flags,
            rms,
            lip_open,
            lip_round,
            lip_fric,
            payload: buf[14..14 + plen].to_vec(),
        },
    })
}

pub fn encode_local_rx(sender_slot: u16, frame: &VoiceFrame, sp: SpatialInfo) -> Vec<u8> {
    let plen = frame.payload.len().min(MAX_VOICE_PAYLOAD);
    let mut out = Vec::with_capacity(20 + plen);
    let mut flags = frame.flags;
    if sp.remote_sneaking {
        flags |= 0x01;
    }
    out.extend_from_slice(&MAGIC_CVRX);
    out.extend_from_slice(&sender_slot.to_le_bytes());
    out.extend_from_slice(&frame.seq.to_le_bytes());
    out.push(frame.codec);
    out.push(flags);
    out.push(frame.rms);
    out.push(frame.lip_open);
    out.push(frame.lip_round);
    out.push(frame.lip_fric);
    out.push(sp.same_cell);
    out.push(sp.pan_i8 as u8);
    out.extend_from_slice(&sp.dist_dm.to_le_bytes());
    out.extend_from_slice(&(plen as u16).to_le_bytes());
    out.extend_from_slice(&frame.payload[..plen]);
    out
}

pub struct VoiceBridge {
    pub sock: UdpSocket,
    pub peer_addr: Option<SocketAddr>,
    port_file: PathBuf,
    lip_shm_file: PathBuf,
    lip_seq: u64,
    lip_slots: [LipSlot; MAX_SLOTS],
}

impl VoiceBridge {
    pub async fn bind(run_dir: &Path) -> std::io::Result<Self> {
        let sock = UdpSocket::bind("127.0.0.1:0").await?;
        let port = sock.local_addr()?.port();
        let port_file = run_dir.join("coop-voice.port");
        let lip_shm_file = run_dir.join("coop-voice-lip.shm");
        let tmp = run_dir.join("coop-voice.port.tmp");
        if let Ok(mut f) = OpenOptions::new().create(true).write(true).truncate(true).open(&tmp) {
            let _ = writeln!(f, "{port}");
            let _ = f.sync_all();
            let _ = std::fs::rename(&tmp, &port_file);
        }
        let vb = Self {
            sock,
            peer_addr: None,
            port_file,
            lip_shm_file,
            lip_seq: 0,
            lip_slots: [LipSlot::default(); MAX_SLOTS],
        };
        vb.flush_lip_shm();
        Ok(vb)
    }

    pub fn update_lip(&mut self, slot: u16, player_id: u32, frame: &VoiceFrame) {
        let idx = slot as usize;
        if idx >= MAX_SLOTS {
            return;
        }
        let now_ms = now_epoch_ms();
        self.lip_slots[idx] = LipSlot {
            player_id,
            slot: slot as u8,
            lip_open: frame.lip_open,
            lip_round: frame.lip_round,
            lip_fric: frame.lip_fric,
            rms: frame.rms,
            flags: if frame.rms > 4 { 1 } else { 0 } | ((frame.flags & 1) << 1),
            updated_ms: now_ms,
        };
        self.lip_seq = self.lip_seq.wrapping_add(1);
        self.flush_lip_shm();
    }

    pub fn clear_slot(&mut self, slot: u16) {
        let idx = slot as usize;
        if idx >= MAX_SLOTS {
            return;
        }
        self.lip_slots[idx] = LipSlot::default();
        self.lip_seq = self.lip_seq.wrapping_add(1);
        self.flush_lip_shm();
    }

    fn flush_lip_shm(&self) {
        let mut buf = [0u8; LIP_SHM_SIZE];
        buf[0..4].copy_from_slice(&LIP_SHM_MAGIC.to_le_bytes());
        buf[4..8].copy_from_slice(&LIP_SHM_VERSION.to_le_bytes());
        buf[8..16].copy_from_slice(&self.lip_seq.to_le_bytes());
        buf[16..24].copy_from_slice(&now_epoch_ms().to_le_bytes());
        for (i, s) in self.lip_slots.iter().enumerate() {
            let o = 24 + i * 24;
            buf[o..o + 4].copy_from_slice(&s.player_id.to_le_bytes());
            buf[o + 4] = s.slot;
            buf[o + 5] = s.lip_open;
            buf[o + 6] = s.lip_round;
            buf[o + 7] = s.lip_fric;
            buf[o + 8] = s.rms;
            buf[o + 9] = s.flags;
            buf[o + 16..o + 24].copy_from_slice(&s.updated_ms.to_le_bytes());
        }
        // Single 128-byte write into existing file (atomic at page-cache level on Linux/Android).
        if let Ok(mut f) = OpenOptions::new().create(true).write(true).open(&self.lip_shm_file) {
            let _ = f.write_all(&buf);
        }
    }

    pub async fn send_rx(&self, sender_slot: u16, frame: &VoiceFrame, sp: SpatialInfo) {
        let Some(addr) = self.peer_addr else { return };
        let pkt = encode_local_rx(sender_slot, frame, sp);
        let _ = self.sock.send_to(&pkt, addr).await;
    }
}

impl Drop for VoiceBridge {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.port_file);
        let _ = std::fs::remove_file(&self.lip_shm_file);
    }
}

fn now_epoch_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spatial_pan_and_distance() {
        let l = PlayerState { cell: 100, pos: [0.0, 0.0, 0.0], rot_z: 0.0, ..Default::default() };
        // Facing +Y (north): peer at +X (700 units = 10 m) is full right (+100)
        let r_right = PlayerState { cell: 100, pos: [700.0, 0.0, 0.0], ..Default::default() };
        let sp = compute_spatial(Some(&l), Some(&r_right));
        assert_eq!(sp.same_cell, 1);
        assert_eq!(sp.dist_dm, 100); // 10.0 m
        assert_eq!(sp.pan_i8, 100);

        // Different cell -> silent
        let r_other = PlayerState { cell: 200, pos: [0.0, 0.0, 0.0], ..Default::default() };
        let sp2 = compute_spatial(Some(&l), Some(&r_other));
        assert_eq!(sp2.same_cell, 0);
        assert_eq!(sp2.dist_dm, 0xFFFF);
    }
}
