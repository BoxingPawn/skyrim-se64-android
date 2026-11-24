//! C-friendly binary framing over local Unix domain socket (`/run-dir/wh.sock`, chmod `0600`).
//!
//! Wire format (`WH-IPC v1`, all integers little-endian):
//! ```text
//! struct wh_ipc_hdr {
//!     uint32_t payload_len;   // 0..=65536
//!     uint16_t msg_type;      // 0x0101..0x0108 (Sidecar->Driver), 0x0201..0x0208 (Driver->Sidecar)
//!     uint16_t version;       // 1 (WH_IPC_VERSION)
//!     uint32_t seq;           // monotonic per-direction sequence number
//! };
//! uint8_t payload[payload_len];
//! ```
//! See `docs/WH-IPC.md` for the full C struct definitions and byte layouts.

use std::os::unix::fs::PermissionsExt;
use std::path::Path;
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};
use tokio::net::UnixListener;

pub const WH_IPC_VERSION: u16 = 1;
pub const WH_IPC_HDR_LEN: usize = 12;
pub const WH_IPC_MAX_PAYLOAD: usize = 65536;
pub const MAX_BATCH_STATES: usize = 64;
pub const MAX_IPC_ITEMS: usize = 256;
pub const MAX_IPC_STR: usize = 4096;

#[derive(Debug, thiserror::Error, PartialEq, Eq)]
pub enum IpcError {
    #[error("unsupported ipc version {0}")]
    BadVersion(u16),
    #[error("payload length {0} exceeds max")]
    TooLarge(usize),
    #[error("unknown ipc message type 0x{0:04x}")]
    UnknownType(u16),
    #[error("truncated payload")]
    Short,
    #[error("trailing bytes in payload")]
    Trailing,
    #[error("invalid utf-8 string")]
    BadUtf8,
    #[error("invalid enum value {0}")]
    BadEnum(u8),
    #[error("count {0} exceeds limit")]
    BadCount(usize),
}

#[repr(u16)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SidecarMsgType {
    LeaseGranted = 0x0101,
    LeaseRevoked = 0x0102,
    PlayerJoined = 0x0103,
    PlayerLeft = 0x0104,
    PlayerStateBatch = 0x0105,
    ClientIntent = 0x0106,
    LoadSnapshot = 0x0107,
    CheckpointCommitted = 0x0108,
}

#[repr(u16)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DriverMsgType {
    Ready = 0x0201,
    TickAck = 0x0202,
    WorldStateDelta = 0x0203,
    CheckpointReady = 0x0204,
    ContainerGrant = 0x0205,
    ContainerDelta = 0x0206,
    NpcStateDatagram = 0x0207,
    PlayerGrantItem = 0x0208,
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RevokeReason {
    Lost = 0,
    HandoverLeaving = 1,
    HandoverBackground = 2,
    HandoverBetterDevice = 3,
    HandoverAdmin = 4,
    HandoverWorldHostOnline = 5,
    ShutdownSigterm = 6,
}

impl RevokeReason {
    pub fn from_u8(v: u8) -> Result<Self, IpcError> {
        Ok(match v {
            0 => Self::Lost,
            1 => Self::HandoverLeaving,
            2 => Self::HandoverBackground,
            3 => Self::HandoverBetterDevice,
            4 => Self::HandoverAdmin,
            5 => Self::HandoverWorldHostOnline,
            6 => Self::ShutdownSigterm,
            _ => return Err(IpcError::BadEnum(v)),
        })
    }
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ReviveSubkind {
    Start = 0,
    Cancel = 1,
    Done = 2,
}

impl ReviveSubkind {
    pub fn from_u8(v: u8) -> Result<Self, IpcError> {
        Ok(match v {
            0 => Self::Start,
            1 => Self::Cancel,
            2 => Self::Done,
            _ => return Err(IpcError::BadEnum(v)),
        })
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PlayerStateEntry {
    pub player_id: u32,
    pub slot: u16,
    pub tick: u32,
    /// Exact packed U0 PlayerState body bytes (PROTOCOL.md §6).
    pub raw_state: Vec<u8>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct IntentItemDelta {
    pub form_id: u32,
    pub plugin_index: u32,
    pub delta: i32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ContainerItem {
    pub form_id: u32,
    pub plugin_index: u32,
    pub count: i32,
    pub quest_item: bool,
}

#[derive(Clone, Debug, PartialEq)]
pub enum IntentPayload {
    ContainerOpen { form_id: u32, plugin_index: u32 },
    ContainerTake { container_form_id: u32, container_plugin_index: u32, revision: u64, items: Vec<IntentItemDelta> },
    QuestTrigger { quest_form_id: u32, quest_plugin_index: u32, stage: u32, reason: String },
    Revive { subkind: ReviveSubkind, reviver_pid: u32, target_pid: u32, method: u8, health_pct: f32 },
    Chat { text: String },
    Hit { target_net_id: u32, weapon_form_id: u32, weapon_plugin_index: u32, damage_est: f32, flags: u32, tick: u32 },
    Activate { ref_form_id: u32, ref_plugin_index: u32, kind: u32 },
    Pickup { ref_form_id: u32, ref_plugin_index: u32 },
    DialogueLock { npc_form_id: u32, npc_plugin_index: u32 },
}

/// Messages sent from `coop-wh-sidecar` to the headless SE64 C driver.
#[derive(Clone, Debug, PartialEq)]
pub enum SidecarMsg {
    LeaseGranted { epoch: u64, last_delta_seq: u64, load_snapshot_first: bool },
    LeaseRevoked { epoch: u64, reason: RevokeReason, deadline_ms: u32 },
    PlayerJoined { player_id: u32, slot: u16, kind: u8, name: String },
    PlayerLeft { player_id: u32, reason: u8 },
    PlayerStateBatch { states: Vec<PlayerStateEntry> },
    ClientIntent { sender_player_id: u32, intent: IntentPayload },
    LoadSnapshot { rev: u64, covers_delta_seq: u64, sha256: [u8; 32], path: String },
    CheckpointCommitted { rev: u64, covers_delta_seq: u64 },
}

/// Messages sent from the headless SE64 C driver to `coop-wh-sidecar`.
#[derive(Clone, Debug, PartialEq)]
pub enum DriverMsg {
    Ready { world_name: String, build_id: String },
    TickAck { tick: u64, sim_hz: f32, actors_active: u32 },
    /// `msg_type` is `pb::MsgType` (e.g. 70=QuestStage, 73=GlobalVar); if 0, `payload` is a full `pb::Envelope`.
    WorldStateDelta { msg_type: u32, payload: Vec<u8> },
    CheckpointReady { path: String, covers_delta_seq: u64 },
    ContainerGrant {
        container_form_id: u32,
        container_plugin_index: u32,
        holder_pid: u32,
        requester_pid: u32,
        granted: bool,
        revision: u64,
        contents: Vec<ContainerItem>,
    },
    ContainerDelta {
        container_form_id: u32,
        container_plugin_index: u32,
        by_player: u32,
        revision: u64,
        items: Vec<IntentItemDelta>,
    },
    NpcStateDatagram { tick: u32, raw_datagram: Vec<u8> },
    PlayerGrantItem {
        target_pid: u32,
        form_id: u32,
        plugin_index: u32,
        count: i32,
        source: u8,
        client_grant_key: u64,
    },
}

// ------------------------------------------------------------------ binary reader/writer

struct Rd<'a> {
    b: &'a [u8],
    p: usize,
}

impl<'a> Rd<'a> {
    fn new(b: &'a [u8]) -> Self {
        Self { b, p: 0 }
    }
    fn take(&mut self, n: usize) -> Result<&'a [u8], IpcError> {
        if self.b.len() - self.p < n {
            return Err(IpcError::Short);
        }
        let s = &self.b[self.p..self.p + n];
        self.p += n;
        Ok(s)
    }
    fn u8(&mut self) -> Result<u8, IpcError> {
        Ok(self.take(1)?[0])
    }
    fn u16(&mut self) -> Result<u16, IpcError> {
        Ok(u16::from_le_bytes(self.take(2)?.try_into().unwrap()))
    }
    fn u32(&mut self) -> Result<u32, IpcError> {
        Ok(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    fn i32(&mut self) -> Result<i32, IpcError> {
        Ok(i32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    fn u64(&mut self) -> Result<u64, IpcError> {
        Ok(u64::from_le_bytes(self.take(8)?.try_into().unwrap()))
    }
    fn f32(&mut self) -> Result<f32, IpcError> {
        Ok(f32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    fn str_u16(&mut self) -> Result<String, IpcError> {
        let len = self.u16()? as usize;
        if len > MAX_IPC_STR {
            return Err(IpcError::TooLarge(len));
        }
        let bytes = self.take(len)?;
        String::from_utf8(bytes.to_vec()).map_err(|_| IpcError::BadUtf8)
    }
    fn finish(&self) -> Result<(), IpcError> {
        if self.p == self.b.len() {
            Ok(())
        } else {
            Err(IpcError::Trailing)
        }
    }
}

fn put_str_u16(out: &mut Vec<u8>, s: &str) {
    let b = s.as_bytes();
    let len = b.len().min(MAX_IPC_STR) as u16;
    out.extend_from_slice(&len.to_le_bytes());
    out.extend_from_slice(&b[..len as usize]);
}

fn wrap_frame(msg_type: u16, seq: u32, payload: &[u8]) -> Result<Vec<u8>, IpcError> {
    if payload.len() > WH_IPC_MAX_PAYLOAD {
        return Err(IpcError::TooLarge(payload.len()));
    }
    let mut out = Vec::with_capacity(WH_IPC_HDR_LEN + payload.len());
    out.extend_from_slice(&(payload.len() as u32).to_le_bytes());
    out.extend_from_slice(&msg_type.to_le_bytes());
    out.extend_from_slice(&WH_IPC_VERSION.to_le_bytes());
    out.extend_from_slice(&seq.to_le_bytes());
    out.extend_from_slice(payload);
    Ok(out)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FrameHdr {
    pub payload_len: usize,
    pub msg_type: u16,
    pub version: u16,
    pub seq: u32,
}

pub fn decode_hdr(hdr: &[u8; WH_IPC_HDR_LEN]) -> Result<FrameHdr, IpcError> {
    let payload_len = u32::from_le_bytes(hdr[0..4].try_into().unwrap()) as usize;
    let msg_type = u16::from_le_bytes(hdr[4..6].try_into().unwrap());
    let version = u16::from_le_bytes(hdr[6..8].try_into().unwrap());
    let seq = u32::from_le_bytes(hdr[8..12].try_into().unwrap());
    if version != WH_IPC_VERSION {
        return Err(IpcError::BadVersion(version));
    }
    if payload_len > WH_IPC_MAX_PAYLOAD {
        return Err(IpcError::TooLarge(payload_len));
    }
    Ok(FrameHdr { payload_len, msg_type, version, seq })
}

impl SidecarMsg {
    pub fn msg_type(&self) -> SidecarMsgType {
        match self {
            SidecarMsg::LeaseGranted { .. } => SidecarMsgType::LeaseGranted,
            SidecarMsg::LeaseRevoked { .. } => SidecarMsgType::LeaseRevoked,
            SidecarMsg::PlayerJoined { .. } => SidecarMsgType::PlayerJoined,
            SidecarMsg::PlayerLeft { .. } => SidecarMsgType::PlayerLeft,
            SidecarMsg::PlayerStateBatch { .. } => SidecarMsgType::PlayerStateBatch,
            SidecarMsg::ClientIntent { .. } => SidecarMsgType::ClientIntent,
            SidecarMsg::LoadSnapshot { .. } => SidecarMsgType::LoadSnapshot,
            SidecarMsg::CheckpointCommitted { .. } => SidecarMsgType::CheckpointCommitted,
        }
    }

    pub fn encode_frame(&self, seq: u32) -> Result<Vec<u8>, IpcError> {
        let mut p = Vec::with_capacity(64);
        match self {
            SidecarMsg::LeaseGranted { epoch, last_delta_seq, load_snapshot_first } => {
                p.extend_from_slice(&epoch.to_le_bytes());
                p.extend_from_slice(&last_delta_seq.to_le_bytes());
                p.push(u8::from(*load_snapshot_first));
            }
            SidecarMsg::LeaseRevoked { epoch, reason, deadline_ms } => {
                p.extend_from_slice(&epoch.to_le_bytes());
                p.push(*reason as u8);
                p.extend_from_slice(&deadline_ms.to_le_bytes());
            }
            SidecarMsg::PlayerJoined { player_id, slot, kind, name } => {
                p.extend_from_slice(&player_id.to_le_bytes());
                p.extend_from_slice(&slot.to_le_bytes());
                p.push(*kind);
                put_str_u16(&mut p, name);
            }
            SidecarMsg::PlayerLeft { player_id, reason } => {
                p.extend_from_slice(&player_id.to_le_bytes());
                p.push(*reason);
            }
            SidecarMsg::PlayerStateBatch { states } => {
                let n = states.len().min(MAX_BATCH_STATES) as u16;
                p.extend_from_slice(&n.to_le_bytes());
                for s in states.iter().take(n as usize) {
                    p.extend_from_slice(&s.player_id.to_le_bytes());
                    p.extend_from_slice(&s.slot.to_le_bytes());
                    p.extend_from_slice(&s.tick.to_le_bytes());
                    p.extend_from_slice(&(s.raw_state.len() as u16).to_le_bytes());
                    p.extend_from_slice(&s.raw_state);
                }
            }
            SidecarMsg::ClientIntent { sender_player_id, intent } => {
                p.extend_from_slice(&sender_player_id.to_le_bytes());
                match intent {
                    IntentPayload::ContainerOpen { form_id, plugin_index } => {
                        p.push(1);
                        p.extend_from_slice(&form_id.to_le_bytes());
                        p.extend_from_slice(&plugin_index.to_le_bytes());
                    }
                    IntentPayload::ContainerTake { container_form_id, container_plugin_index, revision, items } => {
                        p.push(2);
                        p.extend_from_slice(&container_form_id.to_le_bytes());
                        p.extend_from_slice(&container_plugin_index.to_le_bytes());
                        p.extend_from_slice(&revision.to_le_bytes());
                        let n = items.len().min(MAX_IPC_ITEMS) as u16;
                        p.extend_from_slice(&n.to_le_bytes());
                        for it in items.iter().take(n as usize) {
                            p.extend_from_slice(&it.form_id.to_le_bytes());
                            p.extend_from_slice(&it.plugin_index.to_le_bytes());
                            p.extend_from_slice(&it.delta.to_le_bytes());
                        }
                    }
                    IntentPayload::QuestTrigger { quest_form_id, quest_plugin_index, stage, reason } => {
                        p.push(3);
                        p.extend_from_slice(&quest_form_id.to_le_bytes());
                        p.extend_from_slice(&quest_plugin_index.to_le_bytes());
                        p.extend_from_slice(&stage.to_le_bytes());
                        put_str_u16(&mut p, reason);
                    }
                    IntentPayload::Revive { subkind, reviver_pid, target_pid, method, health_pct } => {
                        p.push(4);
                        p.push(*subkind as u8);
                        p.extend_from_slice(&reviver_pid.to_le_bytes());
                        p.extend_from_slice(&target_pid.to_le_bytes());
                        p.push(*method);
                        p.extend_from_slice(&health_pct.to_le_bytes());
                    }
                    IntentPayload::Chat { text } => {
                        p.push(5);
                        put_str_u16(&mut p, text);
                    }
                    IntentPayload::Hit { target_net_id, weapon_form_id, weapon_plugin_index, damage_est, flags, tick } => {
                        p.push(6);
                        p.extend_from_slice(&target_net_id.to_le_bytes());
                        p.extend_from_slice(&weapon_form_id.to_le_bytes());
                        p.extend_from_slice(&weapon_plugin_index.to_le_bytes());
                        p.extend_from_slice(&damage_est.to_le_bytes());
                        p.extend_from_slice(&flags.to_le_bytes());
                        p.extend_from_slice(&tick.to_le_bytes());
                    }
                    IntentPayload::Activate { ref_form_id, ref_plugin_index, kind } => {
                        p.push(7);
                        p.extend_from_slice(&ref_form_id.to_le_bytes());
                        p.extend_from_slice(&ref_plugin_index.to_le_bytes());
                        p.extend_from_slice(&kind.to_le_bytes());
                    }
                    IntentPayload::Pickup { ref_form_id, ref_plugin_index } => {
                        p.push(8);
                        p.extend_from_slice(&ref_form_id.to_le_bytes());
                        p.extend_from_slice(&ref_plugin_index.to_le_bytes());
                    }
                    IntentPayload::DialogueLock { npc_form_id, npc_plugin_index } => {
                        p.push(9);
                        p.extend_from_slice(&npc_form_id.to_le_bytes());
                        p.extend_from_slice(&npc_plugin_index.to_le_bytes());
                    }
                }
            }
            SidecarMsg::LoadSnapshot { rev, covers_delta_seq, sha256, path } => {
                p.extend_from_slice(&rev.to_le_bytes());
                p.extend_from_slice(&covers_delta_seq.to_le_bytes());
                p.extend_from_slice(sha256);
                put_str_u16(&mut p, path);
            }
            SidecarMsg::CheckpointCommitted { rev, covers_delta_seq } => {
                p.extend_from_slice(&rev.to_le_bytes());
                p.extend_from_slice(&covers_delta_seq.to_le_bytes());
            }
        }
        wrap_frame(self.msg_type() as u16, seq, &p)
    }

    pub fn decode_payload(msg_type: u16, payload: &[u8]) -> Result<Self, IpcError> {
        let mut r = Rd::new(payload);
        let m = match msg_type {
            0x0101 => {
                let epoch = r.u64()?;
                let last_delta_seq = r.u64()?;
                let load_snapshot_first = match r.u8()? {
                    0 => false,
                    1 => true,
                    v => return Err(IpcError::BadEnum(v)),
                };
                SidecarMsg::LeaseGranted { epoch, last_delta_seq, load_snapshot_first }
            }
            0x0102 => {
                let epoch = r.u64()?;
                let reason = RevokeReason::from_u8(r.u8()?)?;
                let deadline_ms = r.u32()?;
                SidecarMsg::LeaseRevoked { epoch, reason, deadline_ms }
            }
            0x0103 => {
                let player_id = r.u32()?;
                let slot = r.u16()?;
                let kind = r.u8()?;
                let name = r.str_u16()?;
                SidecarMsg::PlayerJoined { player_id, slot, kind, name }
            }
            0x0104 => {
                let player_id = r.u32()?;
                let reason = r.u8()?;
                SidecarMsg::PlayerLeft { player_id, reason }
            }
            0x0105 => {
                let n = r.u16()? as usize;
                if n > MAX_BATCH_STATES {
                    return Err(IpcError::BadCount(n));
                }
                let mut states = Vec::with_capacity(n);
                for _ in 0..n {
                    let player_id = r.u32()?;
                    let slot = r.u16()?;
                    let tick = r.u32()?;
                    let raw_len = r.u16()? as usize;
                    if raw_len > coop_proto::MAX_DATAGRAM {
                        return Err(IpcError::TooLarge(raw_len));
                    }
                    let raw_state = r.take(raw_len)?.to_vec();
                    states.push(PlayerStateEntry { player_id, slot, tick, raw_state });
                }
                SidecarMsg::PlayerStateBatch { states }
            }
            0x0106 => {
                let sender_player_id = r.u32()?;
                let kind = r.u8()?;
                let intent = match kind {
                    1 => IntentPayload::ContainerOpen { form_id: r.u32()?, plugin_index: r.u32()? },
                    2 => {
                        let container_form_id = r.u32()?;
                        let container_plugin_index = r.u32()?;
                        let revision = r.u64()?;
                        let n = r.u16()? as usize;
                        if n > MAX_IPC_ITEMS {
                            return Err(IpcError::BadCount(n));
                        }
                        let mut items = Vec::with_capacity(n);
                        for _ in 0..n {
                            items.push(IntentItemDelta {
                                form_id: r.u32()?,
                                plugin_index: r.u32()?,
                                delta: r.i32()?,
                            });
                        }
                        IntentPayload::ContainerTake { container_form_id, container_plugin_index, revision, items }
                    }
                    3 => IntentPayload::QuestTrigger {
                        quest_form_id: r.u32()?,
                        quest_plugin_index: r.u32()?,
                        stage: r.u32()?,
                        reason: r.str_u16()?,
                    },
                    4 => IntentPayload::Revive {
                        subkind: ReviveSubkind::from_u8(r.u8()?)?,
                        reviver_pid: r.u32()?,
                        target_pid: r.u32()?,
                        method: r.u8()?,
                        health_pct: r.f32()?,
                    },
                    5 => IntentPayload::Chat { text: r.str_u16()? },
                    6 => IntentPayload::Hit {
                        target_net_id: r.u32()?,
                        weapon_form_id: r.u32()?,
                        weapon_plugin_index: r.u32()?,
                        damage_est: r.f32()?,
                        flags: r.u32()?,
                        tick: r.u32()?,
                    },
                    7 => IntentPayload::Activate {
                        ref_form_id: r.u32()?,
                        ref_plugin_index: r.u32()?,
                        kind: r.u32()?,
                    },
                    8 => IntentPayload::Pickup { ref_form_id: r.u32()?, ref_plugin_index: r.u32()? },
                    9 => IntentPayload::DialogueLock { npc_form_id: r.u32()?, npc_plugin_index: r.u32()? },
                    other => return Err(IpcError::BadEnum(other)),
                };
                SidecarMsg::ClientIntent { sender_player_id, intent }
            }
            0x0107 => {
                let rev = r.u64()?;
                let covers_delta_seq = r.u64()?;
                let sha256: [u8; 32] = r.take(32)?.try_into().unwrap();
                let path = r.str_u16()?;
                SidecarMsg::LoadSnapshot { rev, covers_delta_seq, sha256, path }
            }
            0x0108 => SidecarMsg::CheckpointCommitted { rev: r.u64()?, covers_delta_seq: r.u64()? },
            other => return Err(IpcError::UnknownType(other)),
        };
        r.finish()?;
        Ok(m)
    }
}

impl DriverMsg {
    pub fn msg_type(&self) -> DriverMsgType {
        match self {
            DriverMsg::Ready { .. } => DriverMsgType::Ready,
            DriverMsg::TickAck { .. } => DriverMsgType::TickAck,
            DriverMsg::WorldStateDelta { .. } => DriverMsgType::WorldStateDelta,
            DriverMsg::CheckpointReady { .. } => DriverMsgType::CheckpointReady,
            DriverMsg::ContainerGrant { .. } => DriverMsgType::ContainerGrant,
            DriverMsg::ContainerDelta { .. } => DriverMsgType::ContainerDelta,
            DriverMsg::NpcStateDatagram { .. } => DriverMsgType::NpcStateDatagram,
            DriverMsg::PlayerGrantItem { .. } => DriverMsgType::PlayerGrantItem,
        }
    }

    pub fn encode_frame(&self, seq: u32) -> Result<Vec<u8>, IpcError> {
        let mut p = Vec::with_capacity(64);
        match self {
            DriverMsg::Ready { world_name, build_id } => {
                put_str_u16(&mut p, world_name);
                put_str_u16(&mut p, build_id);
            }
            DriverMsg::TickAck { tick, sim_hz, actors_active } => {
                p.extend_from_slice(&tick.to_le_bytes());
                p.extend_from_slice(&sim_hz.to_le_bytes());
                p.extend_from_slice(&actors_active.to_le_bytes());
            }
            DriverMsg::WorldStateDelta { msg_type, payload } => {
                p.extend_from_slice(&msg_type.to_le_bytes());
                p.extend_from_slice(&(payload.len() as u32).to_le_bytes());
                p.extend_from_slice(payload);
            }
            DriverMsg::CheckpointReady { path, covers_delta_seq } => {
                p.extend_from_slice(&covers_delta_seq.to_le_bytes());
                put_str_u16(&mut p, path);
            }
            DriverMsg::ContainerGrant {
                container_form_id,
                container_plugin_index,
                holder_pid,
                requester_pid,
                granted,
                revision,
                contents,
            } => {
                p.extend_from_slice(&container_form_id.to_le_bytes());
                p.extend_from_slice(&container_plugin_index.to_le_bytes());
                p.extend_from_slice(&holder_pid.to_le_bytes());
                p.extend_from_slice(&requester_pid.to_le_bytes());
                p.push(u8::from(*granted));
                p.extend_from_slice(&revision.to_le_bytes());
                let n = contents.len().min(MAX_IPC_ITEMS) as u16;
                p.extend_from_slice(&n.to_le_bytes());
                for c in contents.iter().take(n as usize) {
                    p.extend_from_slice(&c.form_id.to_le_bytes());
                    p.extend_from_slice(&c.plugin_index.to_le_bytes());
                    p.extend_from_slice(&c.count.to_le_bytes());
                    p.push(u8::from(c.quest_item));
                }
            }
            DriverMsg::ContainerDelta { container_form_id, container_plugin_index, by_player, revision, items } => {
                p.extend_from_slice(&container_form_id.to_le_bytes());
                p.extend_from_slice(&container_plugin_index.to_le_bytes());
                p.extend_from_slice(&by_player.to_le_bytes());
                p.extend_from_slice(&revision.to_le_bytes());
                let n = items.len().min(MAX_IPC_ITEMS) as u16;
                p.extend_from_slice(&n.to_le_bytes());
                for it in items.iter().take(n as usize) {
                    p.extend_from_slice(&it.form_id.to_le_bytes());
                    p.extend_from_slice(&it.plugin_index.to_le_bytes());
                    p.extend_from_slice(&it.delta.to_le_bytes());
                }
            }
            DriverMsg::NpcStateDatagram { tick, raw_datagram } => {
                p.extend_from_slice(&tick.to_le_bytes());
                p.extend_from_slice(&(raw_datagram.len() as u16).to_le_bytes());
                p.extend_from_slice(raw_datagram);
            }
            DriverMsg::PlayerGrantItem { target_pid, form_id, plugin_index, count, source, client_grant_key } => {
                p.extend_from_slice(&target_pid.to_le_bytes());
                p.extend_from_slice(&form_id.to_le_bytes());
                p.extend_from_slice(&plugin_index.to_le_bytes());
                p.extend_from_slice(&count.to_le_bytes());
                p.push(*source);
                p.extend_from_slice(&client_grant_key.to_le_bytes());
            }
        }
        wrap_frame(self.msg_type() as u16, seq, &p)
    }

    pub fn decode_payload(msg_type: u16, payload: &[u8]) -> Result<Self, IpcError> {
        let mut r = Rd::new(payload);
        let m = match msg_type {
            0x0201 => DriverMsg::Ready { world_name: r.str_u16()?, build_id: r.str_u16()? },
            0x0202 => DriverMsg::TickAck { tick: r.u64()?, sim_hz: r.f32()?, actors_active: r.u32()? },
            0x0203 => {
                let msg_type = r.u32()?;
                let len = r.u32()? as usize;
                if len > WH_IPC_MAX_PAYLOAD {
                    return Err(IpcError::TooLarge(len));
                }
                let payload = r.take(len)?.to_vec();
                DriverMsg::WorldStateDelta { msg_type, payload }
            }
            0x0204 => {
                let covers_delta_seq = r.u64()?;
                let path = r.str_u16()?;
                DriverMsg::CheckpointReady { path, covers_delta_seq }
            }
            0x0205 => {
                let container_form_id = r.u32()?;
                let container_plugin_index = r.u32()?;
                let holder_pid = r.u32()?;
                let requester_pid = r.u32()?;
                let granted = match r.u8()? {
                    0 => false,
                    1 => true,
                    v => return Err(IpcError::BadEnum(v)),
                };
                let revision = r.u64()?;
                let n = r.u16()? as usize;
                if n > MAX_IPC_ITEMS {
                    return Err(IpcError::BadCount(n));
                }
                let mut contents = Vec::with_capacity(n);
                for _ in 0..n {
                    let form_id = r.u32()?;
                    let plugin_index = r.u32()?;
                    let count = r.i32()?;
                    let quest_item = match r.u8()? {
                        0 => false,
                        1 => true,
                        v => return Err(IpcError::BadEnum(v)),
                    };
                    contents.push(ContainerItem { form_id, plugin_index, count, quest_item });
                }
                DriverMsg::ContainerGrant {
                    container_form_id,
                    container_plugin_index,
                    holder_pid,
                    requester_pid,
                    granted,
                    revision,
                    contents,
                }
            }
            0x0206 => {
                let container_form_id = r.u32()?;
                let container_plugin_index = r.u32()?;
                let by_player = r.u32()?;
                let revision = r.u64()?;
                let n = r.u16()? as usize;
                if n > MAX_IPC_ITEMS {
                    return Err(IpcError::BadCount(n));
                }
                let mut items = Vec::with_capacity(n);
                for _ in 0..n {
                    items.push(IntentItemDelta {
                        form_id: r.u32()?,
                        plugin_index: r.u32()?,
                        delta: r.i32()?,
                    });
                }
                DriverMsg::ContainerDelta {
                    container_form_id,
                    container_plugin_index,
                    by_player,
                    revision,
                    items,
                }
            }
            0x0207 => {
                let tick = r.u32()?;
                let len = r.u16()? as usize;
                if len > coop_proto::MAX_DATAGRAM {
                    return Err(IpcError::TooLarge(len));
                }
                let raw_datagram = r.take(len)?.to_vec();
                DriverMsg::NpcStateDatagram { tick, raw_datagram }
            }
            0x0208 => DriverMsg::PlayerGrantItem {
                target_pid: r.u32()?,
                form_id: r.u32()?,
                plugin_index: r.u32()?,
                count: r.i32()?,
                source: r.u8()?,
                client_grant_key: r.u64()?,
            },
            other => return Err(IpcError::UnknownType(other)),
        };
        r.finish()?;
        Ok(m)
    }
}

// ------------------------------------------------------------------ async stream I/O

#[derive(Debug, thiserror::Error)]
pub enum IpcIoError {
    #[error("ipc codec: {0}")]
    Codec(#[from] IpcError),
    #[error("io: {0}")]
    Io(#[from] std::io::Error),
}

async fn read_raw_frame<R: AsyncRead + Unpin>(r: &mut R) -> Result<Option<(FrameHdr, Vec<u8>)>, IpcIoError> {
    let mut hdr = [0u8; WH_IPC_HDR_LEN];
    let mut got = 0usize;
    while got < WH_IPC_HDR_LEN {
        let n = r.read(&mut hdr[got..]).await?;
        if n == 0 {
            if got == 0 {
                return Ok(None);
            }
            return Err(std::io::Error::from(std::io::ErrorKind::UnexpectedEof).into());
        }
        got += n;
    }
    let h = decode_hdr(&hdr)?;
    let mut body = vec![0u8; h.payload_len];
    if h.payload_len > 0 {
        r.read_exact(&mut body).await?;
    }
    Ok(Some((h, body)))
}

pub async fn write_sidecar_msg<W: AsyncWrite + Unpin>(w: &mut W, seq: u32, msg: &SidecarMsg) -> Result<(), IpcIoError> {
    let bytes = msg.encode_frame(seq)?;
    w.write_all(&bytes).await?;
    Ok(())
}

pub async fn read_sidecar_msg<R: AsyncRead + Unpin>(r: &mut R) -> Result<Option<(u32, SidecarMsg)>, IpcIoError> {
    let Some((h, body)) = read_raw_frame(r).await? else { return Ok(None) };
    let msg = SidecarMsg::decode_payload(h.msg_type, &body)?;
    Ok(Some((h.seq, msg)))
}

pub async fn write_driver_msg<W: AsyncWrite + Unpin>(w: &mut W, seq: u32, msg: &DriverMsg) -> Result<(), IpcIoError> {
    let bytes = msg.encode_frame(seq)?;
    w.write_all(&bytes).await?;
    Ok(())
}

pub async fn read_driver_msg<R: AsyncRead + Unpin>(r: &mut R) -> Result<Option<(u32, DriverMsg)>, IpcIoError> {
    let Some((h, body)) = read_raw_frame(r).await? else { return Ok(None) };
    let msg = DriverMsg::decode_payload(h.msg_type, &body)?;
    Ok(Some((h.seq, msg)))
}

/// Bind a local Unix domain socket at `path` with strict `0600` permissions.
pub fn bind_ipc_socket(path: &Path) -> std::io::Result<UnixListener> {
    if let Some(parent) = path.parent() {
        std::fs::create_dir_all(parent)?;
    }
    if path.exists() {
        let _ = std::fs::remove_file(path);
    }
    let listener = UnixListener::bind(path)?;
    std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o600))?;
    Ok(listener)
}

#[cfg(test)]
mod tests {
    use super::*;
    use proptest::prelude::*;

    #[test]
    fn all_sidecar_and_driver_messages_roundtrip() {
        let sidecar_samples = vec![
            SidecarMsg::LeaseGranted { epoch: 7, last_delta_seq: 42, load_snapshot_first: true },
            SidecarMsg::LeaseRevoked { epoch: 7, reason: RevokeReason::ShutdownSigterm, deadline_ms: 8000 },
            SidecarMsg::PlayerJoined { player_id: 2, slot: 1, kind: 0, name: "Dovahkiin".into() },
            SidecarMsg::PlayerLeft { player_id: 2, reason: 0 },
            SidecarMsg::PlayerStateBatch {
                states: vec![PlayerStateEntry { player_id: 2, slot: 1, tick: 99, raw_state: vec![1, 2, 3, 4] }],
            },
            SidecarMsg::ClientIntent {
                sender_player_id: 2,
                intent: IntentPayload::ContainerOpen { form_id: 0x12345, plugin_index: 0 },
            },
            SidecarMsg::ClientIntent {
                sender_player_id: 2,
                intent: IntentPayload::ContainerTake {
                    container_form_id: 0x12345,
                    container_plugin_index: 0,
                    revision: 4,
                    items: vec![IntentItemDelta { form_id: 0xf, plugin_index: 0, delta: -10 }],
                },
            },
            SidecarMsg::ClientIntent {
                sender_player_id: 2,
                intent: IntentPayload::QuestTrigger {
                    quest_form_id: 0x3372b,
                    quest_plugin_index: 0,
                    stage: 30,
                    reason: "trigger".into(),
                },
            },
            SidecarMsg::ClientIntent {
                sender_player_id: 2,
                intent: IntentPayload::Revive {
                    subkind: ReviveSubkind::Done,
                    reviver_pid: 3,
                    target_pid: 2,
                    method: 1,
                    health_pct: 0.3,
                },
            },
            SidecarMsg::ClientIntent {
                sender_player_id: 2,
                intent: IntentPayload::Chat { text: "Fus Ro Dah!".into() },
            },
            SidecarMsg::ClientIntent {
                sender_player_id: 2,
                intent: IntentPayload::Hit {
                    target_net_id: 77,
                    weapon_form_id: 0x139b9,
                    weapon_plugin_index: 0,
                    damage_est: 25.0,
                    flags: 1,
                    tick: 120,
                },
            },
            SidecarMsg::ClientIntent {
                sender_player_id: 2,
                intent: IntentPayload::Activate { ref_form_id: 0x44, ref_plugin_index: 0, kind: 1 },
            },
            SidecarMsg::ClientIntent {
                sender_player_id: 2,
                intent: IntentPayload::Pickup { ref_form_id: 0x55, ref_plugin_index: 0 },
            },
            SidecarMsg::ClientIntent {
                sender_player_id: 2,
                intent: IntentPayload::DialogueLock { npc_form_id: 0x13478, npc_plugin_index: 0 },
            },
            SidecarMsg::LoadSnapshot {
                rev: 3,
                covers_delta_seq: 19,
                sha256: [0xab; 32],
                path: "/run-dir/saves/snap-3.ess.zst".into(),
            },
            SidecarMsg::CheckpointCommitted { rev: 4, covers_delta_seq: 25 },
        ];
        for (i, m) in sidecar_samples.iter().enumerate() {
            let f = m.encode_frame(i as u32 + 1).unwrap();
            let hdr = decode_hdr(f[..WH_IPC_HDR_LEN].try_into().unwrap()).unwrap();
            assert_eq!(hdr.seq, i as u32 + 1);
            assert_eq!(hdr.payload_len, f.len() - WH_IPC_HDR_LEN);
            let dec = SidecarMsg::decode_payload(hdr.msg_type, &f[WH_IPC_HDR_LEN..]).unwrap();
            assert_eq!(&dec, m);
        }

        let driver_samples = vec![
            DriverMsg::Ready { world_name: "default".into(), build_id: "nt61-x86_64".into() },
            DriverMsg::TickAck { tick: 1234, sim_hz: 30.0, actors_active: 42 },
            DriverMsg::WorldStateDelta { msg_type: 70, payload: vec![1, 2, 3] },
            DriverMsg::CheckpointReady { path: "/run-dir/saves/cp.ess.zst".into(), covers_delta_seq: 55 },
            DriverMsg::ContainerGrant {
                container_form_id: 0x12345,
                container_plugin_index: 0,
                holder_pid: 2,
                requester_pid: 2,
                granted: true,
                revision: 1,
                contents: vec![ContainerItem { form_id: 0xf, plugin_index: 0, count: 100, quest_item: false }],
            },
            DriverMsg::ContainerDelta {
                container_form_id: 0x12345,
                container_plugin_index: 0,
                by_player: 2,
                revision: 2,
                items: vec![IntentItemDelta { form_id: 0xf, plugin_index: 0, delta: -10 }],
            },
            DriverMsg::NpcStateDatagram { tick: 55, raw_datagram: vec![2, 0, 0, 0] },
            DriverMsg::PlayerGrantItem {
                target_pid: 2,
                form_id: 0x39644,
                plugin_index: 0,
                count: 1,
                source: 2,
                client_grant_key: 999,
            },
        ];
        for (i, m) in driver_samples.iter().enumerate() {
            let f = m.encode_frame(i as u32 + 1).unwrap();
            let hdr = decode_hdr(f[..WH_IPC_HDR_LEN].try_into().unwrap()).unwrap();
            let dec = DriverMsg::decode_payload(hdr.msg_type, &f[WH_IPC_HDR_LEN..]).unwrap();
            assert_eq!(&dec, m);
        }
    }

    #[test]
    fn bind_sets_0600_mode() {
        let rt = tokio::runtime::Builder::new_current_thread().enable_all().build().unwrap();
        rt.block_on(async {
            let p = std::env::temp_dir().join(format!("wh-ipc-{}.sock", rand::random::<u64>()));
            let _l = bind_ipc_socket(&p).unwrap();
            let mode = std::fs::metadata(&p).unwrap().permissions().mode() & 0o777;
            assert_eq!(mode, 0o600);
            let _ = std::fs::remove_file(&p);
        });
    }

    proptest! {
        #[test]
        fn arbitrary_ipc_bytes_never_panic(ty in any::<u16>(), data in prop::collection::vec(any::<u8>(), 0..512)) {
            let _ = SidecarMsg::decode_payload(ty, &data);
            let _ = DriverMsg::decode_payload(ty, &data);
        }
    }
}
