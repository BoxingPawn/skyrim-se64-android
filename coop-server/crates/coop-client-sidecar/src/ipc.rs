//! Byte-for-byte wire codec for `coop_client_ipc64.h` (AF_UNIX `SOCK_STREAM`).
//!
//! Frame layout (all integers and IEEE-754 floats little-endian):
//!   `u32 LE payload_len (0..=65536) | u8 kind | u8 payload[payload_len]`
//!
//! Strings are `u16 LE byte_len | utf8[byte_len]` (no NUL terminator, no ASCII control chars).
//! Packed U0 `PlayerState` / `NpcState` datagrams match `docs/PROTOCOL.md` §6 and
//! `coop_proto::datagram` verbatim.

use coop_proto::datagram::{Body, Datagram};
use std::os::unix::fs::PermissionsExt;
use std::path::Path;
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};
use tokio::net::UnixListener;

pub const CIPC_HDR_LEN: usize = 5;
pub const CIPC_MAX_PAYLOAD: usize = 65536;
pub const CIPC_MAX_DATAGRAM: usize = 1100;
pub const CIPC_MAX_CHAT: usize = 256;
pub const CIPC_MAX_PLATFORM: usize = 31;
pub const CIPC_MAX_BUILD_ID: usize = 63;
pub const CIPC_MAX_PATH: usize = 511;
pub const CIPC_MAX_URI: usize = 512;
pub const CIPC_MAX_WORLD: usize = 63;
pub const CIPC_MAX_NAME: usize = 24;
pub const CIPC_MAX_DLG_NPC_NAME: usize = 64;
pub const CIPC_MAX_DLG_LISTENERS: usize = 8;
pub const CIPC_MAX_DLG_SUBTITLE: usize = 512;
pub const CIPC_MAX_DLG_PROMPT: usize = 160;
pub const CIPC_MAX_DLG_CHOICES: usize = 16;
pub const CIPC_MAX_ARMOR_SLOTS: usize = 32;
pub const CIPC_MAX_HEAD_PARTS: usize = 16;
pub const CIPC_MAX_TINT_COLORS: usize = 32;
pub const CIPC_MAX_FACEGEN_MORPHS: usize = 2048;
pub const CIPC_MAX_APPEARANCE_NAME: usize = 64;
pub const CIPC_MAX_ANIM_EVENT_ID: u32 = 1024;
pub const CIPC_PROTO_MAJOR: u8 = 1;
pub const CIPC_PROTO_MINOR: u8 = 0;
pub const CIPC_MAX_COORD: f32 = 1_000_000.0;

#[derive(Debug, thiserror::Error, PartialEq, Eq)]
pub enum IpcError {
    #[error("payload length {0} exceeds max")]
    TooLarge(usize),
    #[error("unknown ipc frame kind 0x{0:02x}")]
    UnknownKind(u8),
    #[error("truncated payload")]
    Short,
    #[error("trailing bytes in payload")]
    Trailing,
    #[error("invalid utf-8 or control characters")]
    BadUtf8,
    #[error("invalid enum value {0}")]
    BadEnum(u8),
    #[error("invalid count or length {0}")]
    BadCount(usize),
    #[error("invalid or out-of-range float")]
    BadFloat,
    #[error("invalid U0 datagram: {0}")]
    BadDatagram(String),
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum C2sKind {
    Hello = 0x01,
    PlayerState = 0x02,
    CellChange = 0x03,
    ChatSend = 0x04,
    Revive = 0x05,
    JoinReady = 0x06,
    Leave = 0x07,
    Bg3DialogueSessionStart = 0x08,
    Bg3DialogueLine = 0x09,
    Bg3DialogueChoices = 0x0a,
    Bg3DialogueVote = 0x0b,
    Bg3DialogueChoicePicked = 0x0c,
    Bg3DialogueListenToggle = 0x0d,
    Bg3DialogueSessionEnd = 0x0e,
    Equipment = 0x0f,
    CharacterAppearance = 0x10,
    AnimEvent = 0x11,
    SpellCast = 0x12,
    NpcStateBatch = 0x13,
    HitRequest = 0x14,
    HealthUpdate = 0x15,
    Death = 0x16,
    WorldTime = 0x17,
    QuestStage = 0x18,
    RefState = 0x19,
    ActivateRequest = 0x1a,
    PickupRequest = 0x1b,
    ContainerOpen = 0x1c,
    ContainerDelta = 0x1d,
    ContainerClose = 0x1e,
    SnapshotUpload = 0x1f,
}

impl C2sKind {
    pub fn from_u8(v: u8) -> Result<Self, IpcError> {
        Ok(match v {
            0x01 => Self::Hello,
            0x02 => Self::PlayerState,
            0x03 => Self::CellChange,
            0x04 => Self::ChatSend,
            0x05 => Self::Revive,
            0x06 => Self::JoinReady,
            0x07 => Self::Leave,
            0x08 => Self::Bg3DialogueSessionStart,
            0x09 => Self::Bg3DialogueLine,
            0x0a => Self::Bg3DialogueChoices,
            0x0b => Self::Bg3DialogueVote,
            0x0c => Self::Bg3DialogueChoicePicked,
            0x0d => Self::Bg3DialogueListenToggle,
            0x0e => Self::Bg3DialogueSessionEnd,
            0x0f => Self::Equipment,
            0x10 => Self::CharacterAppearance,
            0x11 => Self::AnimEvent,
            0x12 => Self::SpellCast,
            0x13 => Self::NpcStateBatch,
            0x14 => Self::HitRequest,
            0x15 => Self::HealthUpdate,
            0x16 => Self::Death,
            0x17 => Self::WorldTime,
            0x18 => Self::QuestStage,
            0x19 => Self::RefState,
            0x1a => Self::ActivateRequest,
            0x1b => Self::PickupRequest,
            0x1c => Self::ContainerOpen,
            0x1d => Self::ContainerDelta,
            0x1e => Self::ContainerClose,
            0x1f => Self::SnapshotUpload,
            _ => return Err(IpcError::UnknownKind(v)),
        })
    }
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum S2cKind {
    Welcome = 0x81,
    RemotePlayerState = 0x82,
    NpcStateBatch = 0x83,
    WorldDelta = 0x84,
    ChatRecv = 0x85,
    ItemGrantRecv = 0x86,
    LeashStatus = 0x87,
    MemberUpdate = 0x88,
    PartyWipe = 0x89,
    Bg3DialogueSessionStart = 0x8a,
    Bg3DialogueLine = 0x8b,
    Bg3DialogueChoices = 0x8c,
    Bg3DialogueVote = 0x8d,
    Bg3DialogueChoicePicked = 0x8e,
    Bg3DialogueSessionEnd = 0x8f,
    Bg3DialogueListenToggle = 0x90,
    Equipment = 0x91,
    CharacterAppearance = 0x92,
    AnimEvent = 0x93,
    SpellCast = 0x94,
    HitRequest = 0x95,
    HealthUpdate = 0x96,
    Death = 0x97,
    RefState = 0x98,
    ActivateRequest = 0x99,
    PickupRequest = 0x9a,
    ContainerDelta = 0x9b,
    JoinGroupOffer = 0x9c,
    ContainerLease = 0x9d,
    SnapshotStatus = 0x9e,
}

impl S2cKind {
    pub fn from_u8(v: u8) -> Result<Self, IpcError> {
        Ok(match v {
            0x81 => Self::Welcome,
            0x82 => Self::RemotePlayerState,
            0x83 => Self::NpcStateBatch,
            0x84 => Self::WorldDelta,
            0x85 => Self::ChatRecv,
            0x86 => Self::ItemGrantRecv,
            0x87 => Self::LeashStatus,
            0x88 => Self::MemberUpdate,
            0x89 => Self::PartyWipe,
            0x8a => Self::Bg3DialogueSessionStart,
            0x8b => Self::Bg3DialogueLine,
            0x8c => Self::Bg3DialogueChoices,
            0x8d => Self::Bg3DialogueVote,
            0x8e => Self::Bg3DialogueChoicePicked,
            0x8f => Self::Bg3DialogueSessionEnd,
            0x90 => Self::Bg3DialogueListenToggle,
            0x91 => Self::Equipment,
            0x92 => Self::CharacterAppearance,
            0x93 => Self::AnimEvent,
            0x94 => Self::SpellCast,
            0x95 => Self::HitRequest,
            0x96 => Self::HealthUpdate,
            0x97 => Self::Death,
            0x98 => Self::RefState,
            0x99 => Self::ActivateRequest,
            0x9a => Self::PickupRequest,
            0x9b => Self::ContainerDelta,
            0x9c => Self::JoinGroupOffer,
            0x9d => Self::ContainerLease,
            0x9e => Self::SnapshotStatus,
            _ => return Err(IpcError::UnknownKind(v)),
        })
    }
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ReviveAction {
    Downed = 0,
    Start = 1,
    Cancel = 2,
    Done = 3,
    GiveUp = 4,
}

impl ReviveAction {
    pub fn from_u8(v: u8) -> Result<Self, IpcError> {
        Ok(match v {
            0 => Self::Downed,
            1 => Self::Start,
            2 => Self::Cancel,
            3 => Self::Done,
            4 => Self::GiveUp,
            _ => return Err(IpcError::BadEnum(v)),
        })
    }
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ReviveMethod {
    Spell = 0,
    Scroll = 1,
}

impl ReviveMethod {
    pub fn from_u8(v: u8) -> Result<Self, IpcError> {
        Ok(match v {
            0 => Self::Spell,
            1 => Self::Scroll,
            _ => return Err(IpcError::BadEnum(v)),
        })
    }
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MemberEventKind {
    Join = 0,
    Leave = 1,
    Update = 2,
}

impl MemberEventKind {
    pub fn from_u8(v: u8) -> Result<Self, IpcError> {
        Ok(match v {
            0 => Self::Join,
            1 => Self::Leave,
            2 => Self::Update,
            _ => return Err(IpcError::BadEnum(v)),
        })
    }
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MemberRole {
    Guest = 0,
    Authority = 1,
    Joining = 2,
}

impl MemberRole {
    pub fn from_u8(v: u8) -> Result<Self, IpcError> {
        Ok(match v {
            0 => Self::Guest,
            1 => Self::Authority,
            2 => Self::Joining,
            _ => return Err(IpcError::BadEnum(v)),
        })
    }
}

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PartyWipeAction {
    RespawnAll = 0,
    RollbackSolo = 1,
}

impl PartyWipeAction {
    pub fn from_u8(v: u8) -> Result<Self, IpcError> {
        Ok(match v {
            0 => Self::RespawnAll,
            1 => Self::RollbackSolo,
            _ => return Err(IpcError::BadEnum(v)),
        })
    }
}

#[derive(Clone, Debug, PartialEq)]
pub enum WorldDeltaPayload {
    QuestStage {
        quest_form_id: u32,
        quest_plugin_index: u32,
        quest_stage: u16,
    },
    WorldTime {
        game_hour: f32,
        days_passed: u32,
        timescale: f32,
        weather_form_id: u32,
    },
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Bg3DialogueChoice {
    pub topic_form_id: u32,
    pub topic_plugin_index: u32,
    pub topic_info_form_id: u32,
    pub topic_info_plugin_index: u32,
    pub said_before: bool,
    pub prompt_text: String,
}

/// Client -> Sidecar IPC frames (`0x01..=0x0E`).
#[derive(Clone, Debug, PartialEq)]
pub enum ClientMsg {
    Hello {
        proto_major: u8,
        proto_minor: u8,
        can_be_authority: bool,
        device_score: u16,
        compat_hash: [u8; 32],
        invite_uri: String,
        world_name: String,
        display_name: String,
        platform: String,
        build_id: String,
    },
    PlayerStateDatagram {
        raw_datagram: Vec<u8>,
    },
    CellChange {
        cell_form_id: u32,
        plugin_index: u32,
        pos: [f32; 3],
        rot_z: f32,
        via_load_door: bool,
        door_form_id: u32,
        door_plugin_index: u32,
    },
    ChatSend {
        text: String,
    },
    ReviveAction {
        action: ReviveAction,
        target_player_id: u32,
        method: ReviveMethod,
        health_pct: f32,
        pos: [f32; 3],
        bleedout_ms: u32,
    },
    JoinReady {
        loaded_snapshot_rev: u64,
    },
    Leave {
        reason: u8,
    },
    Bg3DialogueSessionStart {
        session_id: u64,
        npc_form_id: u32,
        npc_plugin_index: u32,
        auto_listen_nearby: bool,
        npc_name: String,
    },
    Bg3DialogueLine {
        session_id: u64,
        npc_form_id: u32,
        npc_plugin_index: u32,
        topic_form_id: u32,
        topic_plugin_index: u32,
        topic_info_form_id: u32,
        topic_info_plugin_index: u32,
        response_index: u32,
        duration_ms: u32,
        emotion_type: u32,
        subtitle_text: String,
    },
    Bg3DialogueChoices {
        session_id: u64,
        npc_form_id: u32,
        npc_plugin_index: u32,
        choices: Vec<Bg3DialogueChoice>,
    },
    Bg3DialogueVote {
        session_id: u64,
        topic_form_id: u32,
        topic_plugin_index: u32,
        topic_info_form_id: u32,
        topic_info_plugin_index: u32,
    },
    Bg3DialogueChoicePicked {
        session_id: u64,
        topic_form_id: u32,
        topic_plugin_index: u32,
        topic_info_form_id: u32,
        topic_info_plugin_index: u32,
        prompt_text: String,
    },
    Bg3DialogueListenToggle {
        session_id: u64,
        npc_form_id: u32,
        npc_plugin_index: u32,
        listening: bool,
    },
    Bg3DialogueSessionEnd {
        session_id: u64,
        npc_form_id: u32,
        npc_plugin_index: u32,
    },
    Equipment {
        player_id: u32,
        right_fid: u32,
        left_fid: u32,
        ammo_fid: u32,
        shout_fid: u32,
        revision: u32,
        armor_fids: Vec<u32>,
    },
    CharacterAppearance {
        player_id: u32,
        race_fid: u32,
        female: bool,
        weight: f32,
        height: f32,
        hair_fid: u32,
        eyes_fid: u32,
        hair_color: u32,
        skin_color: u32,
        blob_version: u32,
        name: String,
        head_part_fids: Vec<u32>,
        tint_colors: Vec<u32>,
        facegen_morphs: Vec<u8>,
    },
    AnimEvent {
        player_id: u32,
        event_id: u32,
        flags: u32,
        form_id: u32,
        tick: u32,
    },
    SpellCast {
        caster_id: u32,
        spell_fid: u32,
        hand: u32,
        phase: u32,
        target_pos: [f32; 3],
        target_id: u32,
        tick: u32,
    },
    NpcStateBatchDatagram {
        raw_datagram: Vec<u8>,
    },
    HitRequest {
        target_net_id: u32,
        weapon_fid: u32,
        weapon_plugin_index: u32,
        damage: f32,
        flags: u32,
        tick: u32,
    },
    HealthUpdate {
        target_net_id: u32,
        health: f32,
        health_max: f32,
        tick: u32,
    },
    Death {
        target_net_id: u32,
        killer_id: u32,
        tick: u32,
    },
    WorldTime {
        game_hour: f32,
        days_passed: u32,
        timescale: f32,
        weather_form_id: u32,
    },
    QuestStage {
        quest_form_id: u32,
        quest_plugin_index: u32,
        stage: u16,
    },
    RefState {
        ref_form_id: u32,
        ref_plugin_index: u32,
        enabled: bool,
        deleted: bool,
        lock_level: u8,
        open_state: u16,
        pos: [f32; 3],
    },
    ActivateRequest {
        ref_form_id: u32,
        ref_plugin_index: u32,
        kind: u32,
    },
    PickupRequest {
        ref_form_id: u32,
        ref_plugin_index: u32,
    },
    ContainerOpen {
        container_form_id: u32,
        container_plugin_index: u32,
    },
    ContainerDelta {
        container_form_id: u32,
        container_plugin_index: u32,
        by_player: u32,
        items: Vec<ContainerItemDelta>,
    },
    ContainerClose {
        container_form_id: u32,
        container_plugin_index: u32,
    },
    SnapshotUpload {
        game_hour: f32,
        days_passed: u32,
        path: String,
    },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ContainerItemDelta {
    pub item_form_id: u32,
    pub item_plugin_index: u32,
    pub delta: i32,
}

/// Sidecar -> Client IPC frames (`0x81..=0x9A`).
#[derive(Clone, Debug, PartialEq)]
pub enum SidecarMsg {
    Welcome {
        player_id: u32,
        slot: u16,
        authority_id: u32,
        lease_epoch: u64,
        server_time_us: u64,
        has_character: bool,
        world_name: String,
        snapshot_path: String,
    },
    RemotePlayerState {
        player_id: u32,
        raw_datagram: Vec<u8>,
    },
    NpcStateBatch {
        raw_datagram: Vec<u8>,
    },
    WorldDelta {
        delta_seq: u64,
        payload: WorldDeltaPayload,
    },
    ChatRecv {
        sender_player_id: u32,
        server_time_us: u64,
        sender_name: String,
        text: String,
    },
    ItemGrantRecv {
        grant_id: u64,
        form_id: u32,
        plugin_index: u32,
        count: i32,
        source: u8,
        quest_form_id: u32,
    },
    LeashStatus {
        active: bool,
        frozen_view: bool,
        warning_seconds: u32,
        group_cell_form_id: u32,
        group_pos: [f32; 3],
    },
    MemberUpdate {
        event_kind: MemberEventKind,
        player_id: u32,
        slot: u16,
        role: MemberRole,
        downed: bool,
        rtt_ms: u32,
        name: String,
        platform: String,
    },
    PartyWipeNotice {
        checkpoint_rev: u64,
        action: PartyWipeAction,
    },
    Bg3DialogueSessionStart {
        session_id: u64,
        npc_form_id: u32,
        npc_plugin_index: u32,
        speaker_player_id: u32,
        auto_listen_nearby: bool,
        listener_player_ids: Vec<u32>,
        npc_name: String,
    },
    Bg3DialogueLine {
        session_id: u64,
        npc_form_id: u32,
        npc_plugin_index: u32,
        speaker_player_id: u32,
        topic_form_id: u32,
        topic_plugin_index: u32,
        topic_info_form_id: u32,
        topic_info_plugin_index: u32,
        response_index: u32,
        duration_ms: u32,
        emotion_type: u32,
        subtitle_text: String,
    },
    Bg3DialogueChoices {
        session_id: u64,
        npc_form_id: u32,
        npc_plugin_index: u32,
        choices: Vec<Bg3DialogueChoice>,
    },
    Bg3DialogueVote {
        session_id: u64,
        voter_player_id: u32,
        topic_form_id: u32,
        topic_plugin_index: u32,
        topic_info_form_id: u32,
        topic_info_plugin_index: u32,
    },
    Bg3DialogueChoicePicked {
        session_id: u64,
        speaker_player_id: u32,
        topic_form_id: u32,
        topic_plugin_index: u32,
        topic_info_form_id: u32,
        topic_info_plugin_index: u32,
        prompt_text: String,
    },
    Bg3DialogueSessionEnd {
        session_id: u64,
        npc_form_id: u32,
        npc_plugin_index: u32,
        speaker_player_id: u32,
    },
    Bg3DialogueListenToggle {
        session_id: u64,
        npc_form_id: u32,
        npc_plugin_index: u32,
        player_id: u32,
        listening: bool,
    },
    Equipment {
        player_id: u32,
        right_fid: u32,
        left_fid: u32,
        ammo_fid: u32,
        shout_fid: u32,
        revision: u32,
        armor_fids: Vec<u32>,
    },
    CharacterAppearance {
        player_id: u32,
        race_fid: u32,
        female: bool,
        weight: f32,
        height: f32,
        hair_fid: u32,
        eyes_fid: u32,
        hair_color: u32,
        skin_color: u32,
        blob_version: u32,
        name: String,
        head_part_fids: Vec<u32>,
        tint_colors: Vec<u32>,
        facegen_morphs: Vec<u8>,
    },
    AnimEvent {
        player_id: u32,
        event_id: u32,
        flags: u32,
        form_id: u32,
        tick: u32,
    },
    SpellCast {
        caster_id: u32,
        spell_fid: u32,
        hand: u32,
        phase: u32,
        target_pos: [f32; 3],
        target_id: u32,
        tick: u32,
    },
    HitRequest {
        attacker_player_id: u32,
        target_net_id: u32,
        weapon_fid: u32,
        weapon_plugin_index: u32,
        damage: f32,
        flags: u32,
        tick: u32,
    },
    HealthUpdate {
        target_net_id: u32,
        health: f32,
        health_max: f32,
        tick: u32,
    },
    Death {
        target_net_id: u32,
        killer_id: u32,
        tick: u32,
    },
    RefState {
        ref_form_id: u32,
        ref_plugin_index: u32,
        enabled: bool,
        deleted: bool,
        lock_level: u8,
        open_state: u16,
        pos: [f32; 3],
    },
    ActivateRequest {
        requester_player_id: u32,
        ref_form_id: u32,
        ref_plugin_index: u32,
        kind: u32,
    },
    PickupRequest {
        requester_player_id: u32,
        ref_form_id: u32,
        ref_plugin_index: u32,
    },
    ContainerDelta {
        container_form_id: u32,
        container_plugin_index: u32,
        by_player: u32,
        items: Vec<ContainerItemDelta>,
    },
    JoinGroupOffer {
        lead_player_id: u32,
        target_cell_form_id: u32,
        target_cell_plugin_index: u32,
        target_pos: [f32; 3],
        door_ref_form_id: u32,
        door_ref_plugin_index: u32,
    },
    ContainerLease {
        container_form_id: u32,
        container_plugin_index: u32,
        holder_player_id: u32,
        granted: bool,
    },
    SnapshotStatus {
        rev: u64,
        covers_delta_seq: u64,
        flags: u8,
        path: String,
    },
}

// --------------------------------------------------------------------------- low-level helpers

struct Rd<'a> {
    b: &'a [u8],
    p: usize,
}

impl<'a> Rd<'a> {
    fn new(b: &'a [u8]) -> Self {
        Self { b, p: 0 }
    }
    fn take(&mut self, n: usize) -> Result<&'a [u8], IpcError> {
        if self.b.len().saturating_sub(self.p) < n {
            return Err(IpcError::Short);
        }
        let s = &self.b[self.p..self.p + n];
        self.p += n;
        Ok(s)
    }
    fn u8(&mut self) -> Result<u8, IpcError> {
        Ok(self.take(1)?[0])
    }
    fn bool01(&mut self) -> Result<bool, IpcError> {
        match self.u8()? {
            0 => Ok(false),
            1 => Ok(true),
            v => Err(IpcError::BadEnum(v)),
        }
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
    fn str_u16(&mut self, max_len: usize) -> Result<String, IpcError> {
        let len = self.u16()? as usize;
        if len > max_len {
            return Err(IpcError::TooLarge(len));
        }
        let bytes = self.take(len)?;
        let s = std::str::from_utf8(bytes).map_err(|_| IpcError::BadUtf8)?;
        if s.bytes().any(|b| b < 0x20 || b == 0x7f) {
            return Err(IpcError::BadUtf8);
        }
        Ok(s.to_string())
    }
    fn finish(&self) -> Result<(), IpcError> {
        if self.p != self.b.len() {
            return Err(IpcError::Trailing);
        }
        Ok(())
    }
}

/// Sanitize a string for safe C-client reception: replace ASCII control bytes with space
/// and truncate cleanly on a UTF-8 char boundary to `max_bytes`.
pub fn sanitize_ipc_str(s: &str, max_bytes: usize) -> String {
    let cleaned: String = s
        .chars()
        .map(|c| {
            let cp = c as u32;
            if cp < 0x20 || cp == 0x7f {
                ' '
            } else {
                c
            }
        })
        .collect();
    if cleaned.len() <= max_bytes {
        return cleaned;
    }
    let mut end = max_bytes;
    while end > 0 && !cleaned.is_char_boundary(end) {
        end -= 1;
    }
    cleaned[..end].to_string()
}

fn put_str_u16(out: &mut Vec<u8>, s: &str, max_bytes: usize) {
    let safe = sanitize_ipc_str(s, max_bytes);
    let b = safe.as_bytes();
    out.extend_from_slice(&(b.len() as u16).to_le_bytes());
    out.extend_from_slice(b);
}

fn clamp_coord(v: f32) -> f32 {
    if v.is_finite() {
        v.clamp(-CIPC_MAX_COORD, CIPC_MAX_COORD)
    } else {
        0.0
    }
}

// --------------------------------------------------------------------------- C2S decode/encode

impl ClientMsg {
    pub fn kind(&self) -> C2sKind {
        match self {
            ClientMsg::Hello { .. } => C2sKind::Hello,
            ClientMsg::PlayerStateDatagram { .. } => C2sKind::PlayerState,
            ClientMsg::CellChange { .. } => C2sKind::CellChange,
            ClientMsg::ChatSend { .. } => C2sKind::ChatSend,
            ClientMsg::ReviveAction { .. } => C2sKind::Revive,
            ClientMsg::JoinReady { .. } => C2sKind::JoinReady,
            ClientMsg::Leave { .. } => C2sKind::Leave,
            ClientMsg::Bg3DialogueSessionStart { .. } => C2sKind::Bg3DialogueSessionStart,
            ClientMsg::Bg3DialogueLine { .. } => C2sKind::Bg3DialogueLine,
            ClientMsg::Bg3DialogueChoices { .. } => C2sKind::Bg3DialogueChoices,
            ClientMsg::Bg3DialogueVote { .. } => C2sKind::Bg3DialogueVote,
            ClientMsg::Bg3DialogueChoicePicked { .. } => C2sKind::Bg3DialogueChoicePicked,
            ClientMsg::Bg3DialogueListenToggle { .. } => C2sKind::Bg3DialogueListenToggle,
            ClientMsg::Bg3DialogueSessionEnd { .. } => C2sKind::Bg3DialogueSessionEnd,
            ClientMsg::Equipment { .. } => C2sKind::Equipment,
            ClientMsg::CharacterAppearance { .. } => C2sKind::CharacterAppearance,
            ClientMsg::AnimEvent { .. } => C2sKind::AnimEvent,
            ClientMsg::SpellCast { .. } => C2sKind::SpellCast,
            ClientMsg::NpcStateBatchDatagram { .. } => C2sKind::NpcStateBatch,
            ClientMsg::HitRequest { .. } => C2sKind::HitRequest,
            ClientMsg::HealthUpdate { .. } => C2sKind::HealthUpdate,
            ClientMsg::Death { .. } => C2sKind::Death,
            ClientMsg::WorldTime { .. } => C2sKind::WorldTime,
            ClientMsg::QuestStage { .. } => C2sKind::QuestStage,
            ClientMsg::RefState { .. } => C2sKind::RefState,
            ClientMsg::ActivateRequest { .. } => C2sKind::ActivateRequest,
            ClientMsg::PickupRequest { .. } => C2sKind::PickupRequest,
            ClientMsg::ContainerOpen { .. } => C2sKind::ContainerOpen,
            ClientMsg::ContainerDelta { .. } => C2sKind::ContainerDelta,
            ClientMsg::ContainerClose { .. } => C2sKind::ContainerClose,
            ClientMsg::SnapshotUpload { .. } => C2sKind::SnapshotUpload,
        }
    }

    pub fn encode_payload(&self) -> Result<Vec<u8>, IpcError> {
        let mut out = Vec::with_capacity(128);
        match self {
            ClientMsg::Hello {
                proto_major,
                proto_minor,
                can_be_authority,
                device_score,
                compat_hash,
                invite_uri,
                world_name,
                display_name,
                platform,
                build_id,
            } => {
                out.push(*proto_major);
                out.push(*proto_minor);
                out.push(u8::from(*can_be_authority));
                out.extend_from_slice(&device_score.to_le_bytes());
                out.extend_from_slice(compat_hash);
                put_str_u16(&mut out, invite_uri, CIPC_MAX_URI);
                put_str_u16(&mut out, world_name, CIPC_MAX_WORLD);
                put_str_u16(&mut out, display_name, CIPC_MAX_NAME);
                put_str_u16(&mut out, platform, CIPC_MAX_PLATFORM);
                put_str_u16(&mut out, build_id, CIPC_MAX_BUILD_ID);
            }
            ClientMsg::PlayerStateDatagram { raw_datagram } => {
                if raw_datagram.len() > CIPC_MAX_DATAGRAM {
                    return Err(IpcError::TooLarge(raw_datagram.len()));
                }
                out.extend_from_slice(raw_datagram);
            }
            ClientMsg::CellChange {
                cell_form_id,
                plugin_index,
                pos,
                rot_z,
                via_load_door,
                door_form_id,
                door_plugin_index,
            } => {
                if !pos.iter().all(|v| v.is_finite()) || !rot_z.is_finite() {
                    return Err(IpcError::BadFloat);
                }
                out.extend_from_slice(&cell_form_id.to_le_bytes());
                out.extend_from_slice(&plugin_index.to_le_bytes());
                for v in pos {
                    out.extend_from_slice(&v.to_le_bytes());
                }
                out.extend_from_slice(&rot_z.to_le_bytes());
                out.push(u8::from(*via_load_door));
                out.extend_from_slice(&door_form_id.to_le_bytes());
                out.extend_from_slice(&door_plugin_index.to_le_bytes());
            }
            ClientMsg::ChatSend { text } => {
                if text.is_empty() || text.len() > CIPC_MAX_CHAT {
                    return Err(IpcError::TooLarge(text.len()));
                }
                put_str_u16(&mut out, text, CIPC_MAX_CHAT);
            }
            ClientMsg::ReviveAction {
                action,
                target_player_id,
                method,
                health_pct,
                pos,
                bleedout_ms,
            } => {
                if !health_pct.is_finite()
                    || *health_pct < 0.0
                    || *health_pct > 1.0
                    || !pos.iter().all(|v| v.is_finite())
                {
                    return Err(IpcError::BadFloat);
                }
                out.push(*action as u8);
                out.extend_from_slice(&target_player_id.to_le_bytes());
                out.push(*method as u8);
                out.extend_from_slice(&health_pct.to_le_bytes());
                for v in pos {
                    out.extend_from_slice(&v.to_le_bytes());
                }
                out.extend_from_slice(&bleedout_ms.to_le_bytes());
            }
            ClientMsg::JoinReady { loaded_snapshot_rev } => {
                out.extend_from_slice(&loaded_snapshot_rev.to_le_bytes());
            }
            ClientMsg::Leave { reason } => {
                out.push(*reason);
            }
            ClientMsg::Bg3DialogueSessionStart {
                session_id,
                npc_form_id,
                npc_plugin_index,
                auto_listen_nearby,
                npc_name,
            } => {
                if npc_name.len() > CIPC_MAX_DLG_NPC_NAME {
                    return Err(IpcError::TooLarge(npc_name.len()));
                }
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&npc_form_id.to_le_bytes());
                out.extend_from_slice(&npc_plugin_index.to_le_bytes());
                out.push(u8::from(*auto_listen_nearby));
                put_str_u16(&mut out, npc_name, CIPC_MAX_DLG_NPC_NAME);
            }
            ClientMsg::Bg3DialogueLine {
                session_id,
                npc_form_id,
                npc_plugin_index,
                topic_form_id,
                topic_plugin_index,
                topic_info_form_id,
                topic_info_plugin_index,
                response_index,
                duration_ms,
                emotion_type,
                subtitle_text,
            } => {
                if subtitle_text.len() > CIPC_MAX_DLG_SUBTITLE {
                    return Err(IpcError::TooLarge(subtitle_text.len()));
                }
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&npc_form_id.to_le_bytes());
                out.extend_from_slice(&npc_plugin_index.to_le_bytes());
                out.extend_from_slice(&topic_form_id.to_le_bytes());
                out.extend_from_slice(&topic_plugin_index.to_le_bytes());
                out.extend_from_slice(&topic_info_form_id.to_le_bytes());
                out.extend_from_slice(&topic_info_plugin_index.to_le_bytes());
                out.extend_from_slice(&response_index.to_le_bytes());
                out.extend_from_slice(&duration_ms.to_le_bytes());
                out.extend_from_slice(&emotion_type.to_le_bytes());
                put_str_u16(&mut out, subtitle_text, CIPC_MAX_DLG_SUBTITLE);
            }
            ClientMsg::Bg3DialogueChoices {
                session_id,
                npc_form_id,
                npc_plugin_index,
                choices,
            } => {
                if choices.len() > CIPC_MAX_DLG_CHOICES {
                    return Err(IpcError::BadCount(choices.len()));
                }
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&npc_form_id.to_le_bytes());
                out.extend_from_slice(&npc_plugin_index.to_le_bytes());
                out.push(choices.len() as u8);
                for c in choices {
                    if c.prompt_text.len() > CIPC_MAX_DLG_PROMPT {
                        return Err(IpcError::TooLarge(c.prompt_text.len()));
                    }
                    out.extend_from_slice(&c.topic_form_id.to_le_bytes());
                    out.extend_from_slice(&c.topic_plugin_index.to_le_bytes());
                    out.extend_from_slice(&c.topic_info_form_id.to_le_bytes());
                    out.extend_from_slice(&c.topic_info_plugin_index.to_le_bytes());
                    out.push(u8::from(c.said_before));
                    put_str_u16(&mut out, &c.prompt_text, CIPC_MAX_DLG_PROMPT);
                }
            }
            ClientMsg::Bg3DialogueVote {
                session_id,
                topic_form_id,
                topic_plugin_index,
                topic_info_form_id,
                topic_info_plugin_index,
            } => {
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&topic_form_id.to_le_bytes());
                out.extend_from_slice(&topic_plugin_index.to_le_bytes());
                out.extend_from_slice(&topic_info_form_id.to_le_bytes());
                out.extend_from_slice(&topic_info_plugin_index.to_le_bytes());
            }
            ClientMsg::Bg3DialogueChoicePicked {
                session_id,
                topic_form_id,
                topic_plugin_index,
                topic_info_form_id,
                topic_info_plugin_index,
                prompt_text,
            } => {
                if prompt_text.len() > CIPC_MAX_DLG_PROMPT {
                    return Err(IpcError::TooLarge(prompt_text.len()));
                }
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&topic_form_id.to_le_bytes());
                out.extend_from_slice(&topic_plugin_index.to_le_bytes());
                out.extend_from_slice(&topic_info_form_id.to_le_bytes());
                out.extend_from_slice(&topic_info_plugin_index.to_le_bytes());
                put_str_u16(&mut out, prompt_text, CIPC_MAX_DLG_PROMPT);
            }
            ClientMsg::Bg3DialogueListenToggle {
                session_id,
                npc_form_id,
                npc_plugin_index,
                listening,
            } => {
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&npc_form_id.to_le_bytes());
                out.extend_from_slice(&npc_plugin_index.to_le_bytes());
                out.push(u8::from(*listening));
            }
            ClientMsg::Bg3DialogueSessionEnd {
                session_id,
                npc_form_id,
                npc_plugin_index,
            } => {
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&npc_form_id.to_le_bytes());
                out.extend_from_slice(&npc_plugin_index.to_le_bytes());
            }
            ClientMsg::Equipment {
                player_id,
                right_fid,
                left_fid,
                ammo_fid,
                shout_fid,
                revision,
                armor_fids,
            } => {
                if armor_fids.len() > CIPC_MAX_ARMOR_SLOTS {
                    return Err(IpcError::BadCount(armor_fids.len()));
                }
                out.extend_from_slice(&player_id.to_le_bytes());
                out.extend_from_slice(&right_fid.to_le_bytes());
                out.extend_from_slice(&left_fid.to_le_bytes());
                out.extend_from_slice(&ammo_fid.to_le_bytes());
                out.extend_from_slice(&shout_fid.to_le_bytes());
                out.extend_from_slice(&revision.to_le_bytes());
                out.push(armor_fids.len() as u8);
                for &fid in armor_fids {
                    out.extend_from_slice(&fid.to_le_bytes());
                }
            }
            ClientMsg::CharacterAppearance {
                player_id,
                race_fid,
                female,
                weight,
                height,
                hair_fid,
                eyes_fid,
                hair_color,
                skin_color,
                blob_version,
                name,
                head_part_fids,
                tint_colors,
                facegen_morphs,
            } => {
                if !weight.is_finite() || !height.is_finite() {
                    return Err(IpcError::BadFloat);
                }
                if head_part_fids.len() > CIPC_MAX_HEAD_PARTS {
                    return Err(IpcError::BadCount(head_part_fids.len()));
                }
                if tint_colors.len() > CIPC_MAX_TINT_COLORS {
                    return Err(IpcError::BadCount(tint_colors.len()));
                }
                if facegen_morphs.len() > CIPC_MAX_FACEGEN_MORPHS {
                    return Err(IpcError::TooLarge(facegen_morphs.len()));
                }
                if name.len() > CIPC_MAX_APPEARANCE_NAME {
                    return Err(IpcError::TooLarge(name.len()));
                }
                if name.bytes().any(|b| b < 0x20 || b == 0x7f) {
                    return Err(IpcError::BadUtf8);
                }
                out.extend_from_slice(&player_id.to_le_bytes());
                out.extend_from_slice(&race_fid.to_le_bytes());
                out.push(u8::from(*female));
                out.push(head_part_fids.len() as u8);
                out.push(tint_colors.len() as u8);
                out.push(0u8); // reserved
                out.extend_from_slice(&weight.to_le_bytes());
                out.extend_from_slice(&height.to_le_bytes());
                out.extend_from_slice(&hair_fid.to_le_bytes());
                out.extend_from_slice(&eyes_fid.to_le_bytes());
                out.extend_from_slice(&hair_color.to_le_bytes());
                out.extend_from_slice(&skin_color.to_le_bytes());
                out.extend_from_slice(&blob_version.to_le_bytes());
                out.extend_from_slice(&(facegen_morphs.len() as u16).to_le_bytes());
                out.push(name.len() as u8);
                out.extend_from_slice(name.as_bytes());
                for &fid in head_part_fids {
                    out.extend_from_slice(&fid.to_le_bytes());
                }
                for &rgba in tint_colors {
                    out.extend_from_slice(&rgba.to_le_bytes());
                }
                out.extend_from_slice(facegen_morphs);
            }
            ClientMsg::AnimEvent {
                player_id,
                event_id,
                flags,
                form_id,
                tick,
            } => {
                if *event_id > CIPC_MAX_ANIM_EVENT_ID {
                    return Err(IpcError::BadCount(*event_id as usize));
                }
                out.extend_from_slice(&player_id.to_le_bytes());
                out.extend_from_slice(&event_id.to_le_bytes());
                out.extend_from_slice(&flags.to_le_bytes());
                out.extend_from_slice(&form_id.to_le_bytes());
                out.extend_from_slice(&tick.to_le_bytes());
            }
            ClientMsg::SpellCast {
                caster_id,
                spell_fid,
                hand,
                phase,
                target_pos,
                target_id,
                tick,
            } => {
                if *hand > 3 {
                    return Err(IpcError::BadEnum((*hand).min(255) as u8));
                }
                if *phase > 2 {
                    return Err(IpcError::BadEnum((*phase).min(255) as u8));
                }
                if !target_pos.iter().all(|v| v.is_finite() && v.abs() <= CIPC_MAX_COORD) {
                    return Err(IpcError::BadFloat);
                }
                out.extend_from_slice(&caster_id.to_le_bytes());
                out.extend_from_slice(&spell_fid.to_le_bytes());
                out.extend_from_slice(&hand.to_le_bytes());
                out.extend_from_slice(&phase.to_le_bytes());
                for v in target_pos {
                    out.extend_from_slice(&v.to_le_bytes());
                }
                out.extend_from_slice(&target_id.to_le_bytes());
                out.extend_from_slice(&tick.to_le_bytes());
            }
            ClientMsg::NpcStateBatchDatagram { raw_datagram } => {
                if raw_datagram.len() > CIPC_MAX_DATAGRAM {
                    return Err(IpcError::TooLarge(raw_datagram.len()));
                }
                out.extend_from_slice(raw_datagram);
            }
            ClientMsg::HitRequest {
                target_net_id,
                weapon_fid,
                weapon_plugin_index,
                damage,
                flags,
                tick,
            } => {
                if !damage.is_finite() || *damage < 0.0 || *damage > 100_000.0 {
                    return Err(IpcError::BadFloat);
                }
                out.extend_from_slice(&target_net_id.to_le_bytes());
                out.extend_from_slice(&weapon_fid.to_le_bytes());
                out.extend_from_slice(&weapon_plugin_index.to_le_bytes());
                out.extend_from_slice(&damage.to_le_bytes());
                out.extend_from_slice(&flags.to_le_bytes());
                out.extend_from_slice(&tick.to_le_bytes());
            }
            ClientMsg::HealthUpdate {
                target_net_id,
                health,
                health_max,
                tick,
            } => {
                if !health.is_finite() || *health < 0.0 || !health_max.is_finite() || *health_max <= 0.0 {
                    return Err(IpcError::BadFloat);
                }
                out.extend_from_slice(&target_net_id.to_le_bytes());
                out.extend_from_slice(&health.to_le_bytes());
                out.extend_from_slice(&health_max.to_le_bytes());
                out.extend_from_slice(&tick.to_le_bytes());
            }
            ClientMsg::Death {
                target_net_id,
                killer_id,
                tick,
            } => {
                out.extend_from_slice(&target_net_id.to_le_bytes());
                out.extend_from_slice(&killer_id.to_le_bytes());
                out.extend_from_slice(&tick.to_le_bytes());
            }
            ClientMsg::WorldTime {
                game_hour,
                days_passed,
                timescale,
                weather_form_id,
            } => {
                if !game_hour.is_finite()
                    || *game_hour < 0.0
                    || *game_hour > 24.0
                    || !timescale.is_finite()
                    || *timescale < 0.0
                    || *timescale > 1000.0
                {
                    return Err(IpcError::BadFloat);
                }
                out.extend_from_slice(&game_hour.to_le_bytes());
                out.extend_from_slice(&days_passed.to_le_bytes());
                out.extend_from_slice(&timescale.to_le_bytes());
                out.extend_from_slice(&weather_form_id.to_le_bytes());
            }
            ClientMsg::QuestStage {
                quest_form_id,
                quest_plugin_index,
                stage,
            } => {
                out.extend_from_slice(&quest_form_id.to_le_bytes());
                out.extend_from_slice(&quest_plugin_index.to_le_bytes());
                out.extend_from_slice(&stage.to_le_bytes());
            }
            ClientMsg::RefState {
                ref_form_id,
                ref_plugin_index,
                enabled,
                deleted,
                lock_level,
                open_state,
                pos,
            } => {
                if !pos.iter().all(|v| v.is_finite() && v.abs() <= CIPC_MAX_COORD) {
                    return Err(IpcError::BadFloat);
                }
                let flags = u8::from(*enabled) | (u8::from(*deleted) << 1);
                out.extend_from_slice(&ref_form_id.to_le_bytes());
                out.extend_from_slice(&ref_plugin_index.to_le_bytes());
                out.push(flags);
                out.push(*lock_level);
                out.extend_from_slice(&open_state.to_le_bytes());
                for v in pos {
                    out.extend_from_slice(&v.to_le_bytes());
                }
            }
            ClientMsg::ActivateRequest {
                ref_form_id,
                ref_plugin_index,
                kind,
            } => {
                out.extend_from_slice(&ref_form_id.to_le_bytes());
                out.extend_from_slice(&ref_plugin_index.to_le_bytes());
                out.extend_from_slice(&kind.to_le_bytes());
            }
            ClientMsg::PickupRequest {
                ref_form_id,
                ref_plugin_index,
            } => {
                out.extend_from_slice(&ref_form_id.to_le_bytes());
                out.extend_from_slice(&ref_plugin_index.to_le_bytes());
            }
            ClientMsg::ContainerOpen {
                container_form_id,
                container_plugin_index,
            } => {
                out.extend_from_slice(&container_form_id.to_le_bytes());
                out.extend_from_slice(&container_plugin_index.to_le_bytes());
            }
            ClientMsg::ContainerDelta {
                container_form_id,
                container_plugin_index,
                by_player,
                items,
            } => {
                if items.len() > 32 {
                    return Err(IpcError::TooLarge(items.len()));
                }
                out.extend_from_slice(&container_form_id.to_le_bytes());
                out.extend_from_slice(&container_plugin_index.to_le_bytes());
                out.extend_from_slice(&by_player.to_le_bytes());
                out.push(items.len() as u8);
                for it in items {
                    out.extend_from_slice(&it.item_form_id.to_le_bytes());
                    out.extend_from_slice(&it.item_plugin_index.to_le_bytes());
                    out.extend_from_slice(&it.delta.to_le_bytes());
                }
            }
            ClientMsg::ContainerClose {
                container_form_id,
                container_plugin_index,
            } => {
                out.extend_from_slice(&container_form_id.to_le_bytes());
                out.extend_from_slice(&container_plugin_index.to_le_bytes());
            }
            ClientMsg::SnapshotUpload {
                game_hour,
                days_passed,
                path,
            } => {
                if !game_hour.is_finite() || *game_hour < 0.0 || *game_hour > 24.0 {
                    return Err(IpcError::BadFloat);
                }
                if path.is_empty() || path.len() > CIPC_MAX_PATH {
                    return Err(IpcError::TooLarge(path.len()));
                }
                out.extend_from_slice(&game_hour.to_le_bytes());
                out.extend_from_slice(&days_passed.to_le_bytes());
                put_str_u16(&mut out, path, CIPC_MAX_PATH);
            }
        }
        if out.len() > CIPC_MAX_PAYLOAD {
            return Err(IpcError::TooLarge(out.len()));
        }
        Ok(out)
    }

    pub fn encode_frame(&self) -> Result<Vec<u8>, IpcError> {
        let payload = self.encode_payload()?;
        let mut frame = Vec::with_capacity(CIPC_HDR_LEN + payload.len());
        frame.extend_from_slice(&(payload.len() as u32).to_le_bytes());
        frame.push(self.kind() as u8);
        frame.extend_from_slice(&payload);
        Ok(frame)
    }

    pub fn decode(kind_raw: u8, payload: &[u8]) -> Result<Self, IpcError> {
        if payload.len() > CIPC_MAX_PAYLOAD {
            return Err(IpcError::TooLarge(payload.len()));
        }
        let kind = C2sKind::from_u8(kind_raw)?;
        let mut r = Rd::new(payload);
        let msg = match kind {
            C2sKind::Hello => {
                let proto_major = r.u8()?;
                let proto_minor = r.u8()?;
                let can_be_authority = r.bool01()?;
                let device_score = r.u16()?;
                let compat_hash: [u8; 32] = r.take(32)?.try_into().unwrap();
                let invite_uri = r.str_u16(CIPC_MAX_URI)?;
                let world_name = r.str_u16(CIPC_MAX_WORLD)?;
                let display_name = r.str_u16(CIPC_MAX_NAME)?;
                let platform = r.str_u16(CIPC_MAX_PLATFORM)?;
                let build_id = r.str_u16(CIPC_MAX_BUILD_ID)?;
                ClientMsg::Hello {
                    proto_major,
                    proto_minor,
                    can_be_authority,
                    device_score,
                    compat_hash,
                    invite_uri,
                    world_name,
                    display_name,
                    platform,
                    build_id,
                }
            }
            C2sKind::PlayerState => {
                if payload.len() > CIPC_MAX_DATAGRAM {
                    return Err(IpcError::TooLarge(payload.len()));
                }
                let dg = Datagram::decode(payload).map_err(|e| IpcError::BadDatagram(e.to_string()))?;
                match dg.body {
                    Body::PlayerState(ps) => {
                        if !ps.pos.iter().all(|v| v.is_finite() && v.abs() <= CIPC_MAX_COORD)
                            || !ps.rot_z.is_finite()
                            || !ps.rot_x.is_finite()
                        {
                            return Err(IpcError::BadFloat);
                        }
                        if ps.health_pct > 10000 || ps.magicka_pct > 10000 || ps.stamina_pct > 10000 {
                            return Err(IpcError::BadEnum(255));
                        }
                    }
                    _ => return Err(IpcError::BadDatagram("expected PlayerState tag=1".into())),
                }
                r.p = payload.len();
                ClientMsg::PlayerStateDatagram { raw_datagram: payload.to_vec() }
            }
            C2sKind::CellChange => {
                let cell_form_id = r.u32()?;
                let plugin_index = r.u32()?;
                let pos = [r.f32()?, r.f32()?, r.f32()?];
                let rot_z = r.f32()?;
                if !pos.iter().all(|v| v.is_finite()) || !rot_z.is_finite() {
                    return Err(IpcError::BadFloat);
                }
                let via_load_door = r.bool01()?;
                let door_form_id = r.u32()?;
                let door_plugin_index = r.u32()?;
                ClientMsg::CellChange {
                    cell_form_id,
                    plugin_index,
                    pos,
                    rot_z,
                    via_load_door,
                    door_form_id,
                    door_plugin_index,
                }
            }
            C2sKind::ChatSend => {
                let text = r.str_u16(CIPC_MAX_CHAT)?;
                if text.is_empty() {
                    return Err(IpcError::BadCount(0));
                }
                ClientMsg::ChatSend { text }
            }
            C2sKind::Revive => {
                let action = ReviveAction::from_u8(r.u8()?)?;
                let target_player_id = r.u32()?;
                let method = ReviveMethod::from_u8(r.u8()?)?;
                let health_pct = r.f32()?;
                let pos = [r.f32()?, r.f32()?, r.f32()?];
                let bleedout_ms = r.u32()?;
                if !health_pct.is_finite()
                    || !(0.0..=1.0).contains(&health_pct)
                    || !pos.iter().all(|v| v.is_finite())
                {
                    return Err(IpcError::BadFloat);
                }
                ClientMsg::ReviveAction {
                    action,
                    target_player_id,
                    method,
                    health_pct,
                    pos,
                    bleedout_ms,
                }
            }
            C2sKind::JoinReady => ClientMsg::JoinReady { loaded_snapshot_rev: r.u64()? },
            C2sKind::Leave => ClientMsg::Leave { reason: r.u8()? },
            C2sKind::Bg3DialogueSessionStart => ClientMsg::Bg3DialogueSessionStart {
                session_id: r.u64()?,
                npc_form_id: r.u32()?,
                npc_plugin_index: r.u32()?,
                auto_listen_nearby: r.bool01()?,
                npc_name: r.str_u16(CIPC_MAX_DLG_NPC_NAME)?,
            },
            C2sKind::Bg3DialogueLine => ClientMsg::Bg3DialogueLine {
                session_id: r.u64()?,
                npc_form_id: r.u32()?,
                npc_plugin_index: r.u32()?,
                topic_form_id: r.u32()?,
                topic_plugin_index: r.u32()?,
                topic_info_form_id: r.u32()?,
                topic_info_plugin_index: r.u32()?,
                response_index: r.u32()?,
                duration_ms: r.u32()?,
                emotion_type: r.u32()?,
                subtitle_text: r.str_u16(CIPC_MAX_DLG_SUBTITLE)?,
            },
            C2sKind::Bg3DialogueChoices => {
                let session_id = r.u64()?;
                let npc_form_id = r.u32()?;
                let npc_plugin_index = r.u32()?;
                let count = r.u8()? as usize;
                if count > CIPC_MAX_DLG_CHOICES {
                    return Err(IpcError::BadCount(count));
                }
                let mut choices = Vec::with_capacity(count);
                for _ in 0..count {
                    choices.push(Bg3DialogueChoice {
                        topic_form_id: r.u32()?,
                        topic_plugin_index: r.u32()?,
                        topic_info_form_id: r.u32()?,
                        topic_info_plugin_index: r.u32()?,
                        said_before: r.bool01()?,
                        prompt_text: r.str_u16(CIPC_MAX_DLG_PROMPT)?,
                    });
                }
                ClientMsg::Bg3DialogueChoices {
                    session_id,
                    npc_form_id,
                    npc_plugin_index,
                    choices,
                }
            }
            C2sKind::Bg3DialogueVote => ClientMsg::Bg3DialogueVote {
                session_id: r.u64()?,
                topic_form_id: r.u32()?,
                topic_plugin_index: r.u32()?,
                topic_info_form_id: r.u32()?,
                topic_info_plugin_index: r.u32()?,
            },
            C2sKind::Bg3DialogueChoicePicked => ClientMsg::Bg3DialogueChoicePicked {
                session_id: r.u64()?,
                topic_form_id: r.u32()?,
                topic_plugin_index: r.u32()?,
                topic_info_form_id: r.u32()?,
                topic_info_plugin_index: r.u32()?,
                prompt_text: r.str_u16(CIPC_MAX_DLG_PROMPT)?,
            },
            C2sKind::Bg3DialogueListenToggle => ClientMsg::Bg3DialogueListenToggle {
                session_id: r.u64()?,
                npc_form_id: r.u32()?,
                npc_plugin_index: r.u32()?,
                listening: r.bool01()?,
            },
            C2sKind::Bg3DialogueSessionEnd => ClientMsg::Bg3DialogueSessionEnd {
                session_id: r.u64()?,
                npc_form_id: r.u32()?,
                npc_plugin_index: r.u32()?,
            },
            C2sKind::Equipment => {
                let player_id = r.u32()?;
                let right_fid = r.u32()?;
                let left_fid = r.u32()?;
                let ammo_fid = r.u32()?;
                let shout_fid = r.u32()?;
                let revision = r.u32()?;
                let armor_count = r.u8()? as usize;
                if armor_count > CIPC_MAX_ARMOR_SLOTS {
                    return Err(IpcError::BadCount(armor_count));
                }
                let mut armor_fids = Vec::with_capacity(armor_count);
                for _ in 0..armor_count {
                    armor_fids.push(r.u32()?);
                }
                ClientMsg::Equipment {
                    player_id,
                    right_fid,
                    left_fid,
                    ammo_fid,
                    shout_fid,
                    revision,
                    armor_fids,
                }
            }
            C2sKind::CharacterAppearance => {
                let player_id = r.u32()?;
                let race_fid = r.u32()?;
                let female = r.bool01()?;
                let head_part_count = r.u8()? as usize;
                let tint_count = r.u8()? as usize;
                let _reserved = r.u8()?;
                if head_part_count > CIPC_MAX_HEAD_PARTS {
                    return Err(IpcError::BadCount(head_part_count));
                }
                if tint_count > CIPC_MAX_TINT_COLORS {
                    return Err(IpcError::BadCount(tint_count));
                }
                let weight = r.f32()?;
                let height = r.f32()?;
                if !weight.is_finite() || !height.is_finite() {
                    return Err(IpcError::BadFloat);
                }
                let hair_fid = r.u32()?;
                let eyes_fid = r.u32()?;
                let hair_color = r.u32()?;
                let skin_color = r.u32()?;
                let blob_version = r.u32()?;
                let morph_len = r.u16()? as usize;
                let name_len = r.u8()? as usize;
                if morph_len > CIPC_MAX_FACEGEN_MORPHS {
                    return Err(IpcError::TooLarge(morph_len));
                }
                if name_len > CIPC_MAX_APPEARANCE_NAME {
                    return Err(IpcError::TooLarge(name_len));
                }
                let name_bytes = r.take(name_len)?;
                let name_str = std::str::from_utf8(name_bytes).map_err(|_| IpcError::BadUtf8)?;
                if name_str.bytes().any(|b| b < 0x20 || b == 0x7f) {
                    return Err(IpcError::BadUtf8);
                }
                let name = name_str.to_string();
                let mut head_part_fids = Vec::with_capacity(head_part_count);
                for _ in 0..head_part_count {
                    head_part_fids.push(r.u32()?);
                }
                let mut tint_colors = Vec::with_capacity(tint_count);
                for _ in 0..tint_count {
                    tint_colors.push(r.u32()?);
                }
                let facegen_morphs = r.take(morph_len)?.to_vec();
                ClientMsg::CharacterAppearance {
                    player_id,
                    race_fid,
                    female,
                    weight,
                    height,
                    hair_fid,
                    eyes_fid,
                    hair_color,
                    skin_color,
                    blob_version,
                    name,
                    head_part_fids,
                    tint_colors,
                    facegen_morphs,
                }
            }
            C2sKind::AnimEvent => {
                let player_id = r.u32()?;
                let event_id = r.u32()?;
                if event_id > CIPC_MAX_ANIM_EVENT_ID {
                    return Err(IpcError::BadCount(event_id as usize));
                }
                let flags = r.u32()?;
                let form_id = r.u32()?;
                let tick = r.u32()?;
                ClientMsg::AnimEvent {
                    player_id,
                    event_id,
                    flags,
                    form_id,
                    tick,
                }
            }
            C2sKind::SpellCast => {
                let caster_id = r.u32()?;
                let spell_fid = r.u32()?;
                let hand = r.u32()?;
                let phase = r.u32()?;
                if hand > 3 {
                    return Err(IpcError::BadEnum(hand.min(255) as u8));
                }
                if phase > 2 {
                    return Err(IpcError::BadEnum(phase.min(255) as u8));
                }
                let target_pos = [r.f32()?, r.f32()?, r.f32()?];
                if !target_pos.iter().all(|v| v.is_finite() && v.abs() <= CIPC_MAX_COORD) {
                    return Err(IpcError::BadFloat);
                }
                let target_id = r.u32()?;
                let tick = r.u32()?;
                ClientMsg::SpellCast {
                    caster_id,
                    spell_fid,
                    hand,
                    phase,
                    target_pos,
                    target_id,
                    tick,
                }
            }
            C2sKind::NpcStateBatch => {
                if payload.len() > CIPC_MAX_DATAGRAM {
                    return Err(IpcError::TooLarge(payload.len()));
                }
                let dg = Datagram::decode(payload).map_err(|e| IpcError::BadDatagram(e.to_string()))?;
                match dg.body {
                    Body::NpcState(list) => {
                        if list.is_empty() || list.len() > 12 {
                            return Err(IpcError::BadCount(list.len()));
                        }
                        for e in &list {
                            let ps = &e.state;
                            if !ps.pos.iter().all(|v| v.is_finite() && v.abs() <= CIPC_MAX_COORD)
                                || !ps.rot_z.is_finite()
                                || !ps.rot_x.is_finite()
                            {
                                return Err(IpcError::BadFloat);
                            }
                            if ps.health_pct > 10000 || ps.magicka_pct > 10000 || ps.stamina_pct > 10000 {
                                return Err(IpcError::BadEnum(255));
                            }
                        }
                    }
                    _ => return Err(IpcError::BadDatagram("expected NpcState tag=2".into())),
                }
                r.p = payload.len();
                ClientMsg::NpcStateBatchDatagram { raw_datagram: payload.to_vec() }
            }
            C2sKind::HitRequest => {
                let target_net_id = r.u32()?;
                let weapon_fid = r.u32()?;
                let weapon_plugin_index = r.u32()?;
                let damage = r.f32()?;
                if !damage.is_finite() || damage < 0.0 || damage > 100_000.0 {
                    return Err(IpcError::BadFloat);
                }
                let flags = r.u32()?;
                let tick = r.u32()?;
                ClientMsg::HitRequest {
                    target_net_id,
                    weapon_fid,
                    weapon_plugin_index,
                    damage,
                    flags,
                    tick,
                }
            }
            C2sKind::HealthUpdate => {
                let target_net_id = r.u32()?;
                let health = r.f32()?;
                let health_max = r.f32()?;
                if !health.is_finite() || health < 0.0 || !health_max.is_finite() || health_max <= 0.0 {
                    return Err(IpcError::BadFloat);
                }
                let tick = r.u32()?;
                ClientMsg::HealthUpdate {
                    target_net_id,
                    health,
                    health_max,
                    tick,
                }
            }
            C2sKind::Death => {
                let target_net_id = r.u32()?;
                let killer_id = r.u32()?;
                let tick = r.u32()?;
                ClientMsg::Death {
                    target_net_id,
                    killer_id,
                    tick,
                }
            }
            C2sKind::WorldTime => {
                let game_hour = r.f32()?;
                let days_passed = r.u32()?;
                let timescale = r.f32()?;
                let weather_form_id = r.u32()?;
                if !game_hour.is_finite()
                    || game_hour < 0.0
                    || game_hour > 24.0
                    || !timescale.is_finite()
                    || timescale < 0.0
                    || timescale > 1000.0
                {
                    return Err(IpcError::BadFloat);
                }
                ClientMsg::WorldTime {
                    game_hour,
                    days_passed,
                    timescale,
                    weather_form_id,
                }
            }
            C2sKind::QuestStage => {
                let quest_form_id = r.u32()?;
                let quest_plugin_index = r.u32()?;
                let stage = r.u16()?;
                ClientMsg::QuestStage {
                    quest_form_id,
                    quest_plugin_index,
                    stage,
                }
            }
            C2sKind::RefState => {
                let ref_form_id = r.u32()?;
                let ref_plugin_index = r.u32()?;
                let flags = r.u8()?;
                let lock_level = r.u8()?;
                let open_state = r.u16()?;
                let pos = [r.f32()?, r.f32()?, r.f32()?];
                if !pos.iter().all(|v| v.is_finite() && v.abs() <= CIPC_MAX_COORD) {
                    return Err(IpcError::BadFloat);
                }
                ClientMsg::RefState {
                    ref_form_id,
                    ref_plugin_index,
                    enabled: (flags & 1) != 0,
                    deleted: (flags & 2) != 0,
                    lock_level,
                    open_state,
                    pos,
                }
            }
            C2sKind::ActivateRequest => {
                let ref_form_id = r.u32()?;
                let ref_plugin_index = r.u32()?;
                let kind = r.u32()?;
                ClientMsg::ActivateRequest {
                    ref_form_id,
                    ref_plugin_index,
                    kind,
                }
            }
            C2sKind::PickupRequest => {
                let ref_form_id = r.u32()?;
                let ref_plugin_index = r.u32()?;
                ClientMsg::PickupRequest {
                    ref_form_id,
                    ref_plugin_index,
                }
            }
            C2sKind::ContainerOpen => {
                let container_form_id = r.u32()?;
                let container_plugin_index = r.u32()?;
                ClientMsg::ContainerOpen {
                    container_form_id,
                    container_plugin_index,
                }
            }
            C2sKind::ContainerDelta => {
                let container_form_id = r.u32()?;
                let container_plugin_index = r.u32()?;
                let by_player = r.u32()?;
                let cnt = r.u8()? as usize;
                if cnt > 32 {
                    return Err(IpcError::TooLarge(cnt));
                }
                let mut items = Vec::with_capacity(cnt);
                for _ in 0..cnt {
                    let item_form_id = r.u32()?;
                    let item_plugin_index = r.u32()?;
                    let delta = r.i32()?;
                    items.push(ContainerItemDelta {
                        item_form_id,
                        item_plugin_index,
                        delta,
                    });
                }
                ClientMsg::ContainerDelta {
                    container_form_id,
                    container_plugin_index,
                    by_player,
                    items,
                }
            }
            C2sKind::ContainerClose => {
                let container_form_id = r.u32()?;
                let container_plugin_index = r.u32()?;
                ClientMsg::ContainerClose {
                    container_form_id,
                    container_plugin_index,
                }
            }
            C2sKind::SnapshotUpload => {
                let game_hour = r.f32()?;
                let days_passed = r.u32()?;
                if !game_hour.is_finite() || game_hour < 0.0 || game_hour > 24.0 {
                    return Err(IpcError::BadFloat);
                }
                let path = r.str_u16(CIPC_MAX_PATH)?;
                if path.is_empty() {
                    return Err(IpcError::BadCount(0));
                }
                ClientMsg::SnapshotUpload {
                    game_hour,
                    days_passed,
                    path,
                }
            }
        };
        r.finish()?;
        Ok(msg)
    }
}

// --------------------------------------------------------------------------- S2C encode/decode

impl SidecarMsg {
    pub fn kind(&self) -> S2cKind {
        match self {
            SidecarMsg::Welcome { .. } => S2cKind::Welcome,
            SidecarMsg::RemotePlayerState { .. } => S2cKind::RemotePlayerState,
            SidecarMsg::NpcStateBatch { .. } => S2cKind::NpcStateBatch,
            SidecarMsg::WorldDelta { .. } => S2cKind::WorldDelta,
            SidecarMsg::ChatRecv { .. } => S2cKind::ChatRecv,
            SidecarMsg::ItemGrantRecv { .. } => S2cKind::ItemGrantRecv,
            SidecarMsg::LeashStatus { .. } => S2cKind::LeashStatus,
            SidecarMsg::MemberUpdate { .. } => S2cKind::MemberUpdate,
            SidecarMsg::PartyWipeNotice { .. } => S2cKind::PartyWipe,
            SidecarMsg::Bg3DialogueSessionStart { .. } => S2cKind::Bg3DialogueSessionStart,
            SidecarMsg::Bg3DialogueLine { .. } => S2cKind::Bg3DialogueLine,
            SidecarMsg::Bg3DialogueChoices { .. } => S2cKind::Bg3DialogueChoices,
            SidecarMsg::Bg3DialogueVote { .. } => S2cKind::Bg3DialogueVote,
            SidecarMsg::Bg3DialogueChoicePicked { .. } => S2cKind::Bg3DialogueChoicePicked,
            SidecarMsg::Bg3DialogueSessionEnd { .. } => S2cKind::Bg3DialogueSessionEnd,
            SidecarMsg::Bg3DialogueListenToggle { .. } => S2cKind::Bg3DialogueListenToggle,
            SidecarMsg::Equipment { .. } => S2cKind::Equipment,
            SidecarMsg::CharacterAppearance { .. } => S2cKind::CharacterAppearance,
            SidecarMsg::AnimEvent { .. } => S2cKind::AnimEvent,
            SidecarMsg::SpellCast { .. } => S2cKind::SpellCast,
            SidecarMsg::HitRequest { .. } => S2cKind::HitRequest,
            SidecarMsg::HealthUpdate { .. } => S2cKind::HealthUpdate,
            SidecarMsg::Death { .. } => S2cKind::Death,
            SidecarMsg::RefState { .. } => S2cKind::RefState,
            SidecarMsg::ActivateRequest { .. } => S2cKind::ActivateRequest,
            SidecarMsg::PickupRequest { .. } => S2cKind::PickupRequest,
            SidecarMsg::ContainerDelta { .. } => S2cKind::ContainerDelta,
            SidecarMsg::JoinGroupOffer { .. } => S2cKind::JoinGroupOffer,
            SidecarMsg::ContainerLease { .. } => S2cKind::ContainerLease,
            SidecarMsg::SnapshotStatus { .. } => S2cKind::SnapshotStatus,
        }
    }

    pub fn encode_payload(&self) -> Result<Vec<u8>, IpcError> {
        let mut out = Vec::with_capacity(128);
        match self {
            SidecarMsg::Welcome {
                player_id,
                slot,
                authority_id,
                lease_epoch,
                server_time_us,
                has_character,
                world_name,
                snapshot_path,
            } => {
                out.extend_from_slice(&player_id.to_le_bytes());
                out.extend_from_slice(&slot.to_le_bytes());
                out.extend_from_slice(&authority_id.to_le_bytes());
                out.extend_from_slice(&lease_epoch.to_le_bytes());
                out.extend_from_slice(&server_time_us.to_le_bytes());
                out.push(u8::from(*has_character));
                put_str_u16(&mut out, world_name, CIPC_MAX_WORLD);
                put_str_u16(&mut out, snapshot_path, CIPC_MAX_PATH);
            }
            SidecarMsg::RemotePlayerState { player_id, raw_datagram } => {
                if raw_datagram.len() > CIPC_MAX_DATAGRAM {
                    return Err(IpcError::TooLarge(raw_datagram.len()));
                }
                out.extend_from_slice(&player_id.to_le_bytes());
                out.extend_from_slice(&(raw_datagram.len() as u16).to_le_bytes());
                out.extend_from_slice(raw_datagram);
            }
            SidecarMsg::NpcStateBatch { raw_datagram } => {
                if raw_datagram.len() > CIPC_MAX_DATAGRAM {
                    return Err(IpcError::TooLarge(raw_datagram.len()));
                }
                out.extend_from_slice(&(raw_datagram.len() as u16).to_le_bytes());
                out.extend_from_slice(raw_datagram);
            }
            SidecarMsg::WorldDelta { delta_seq, payload } => match payload {
                WorldDeltaPayload::QuestStage {
                    quest_form_id,
                    quest_plugin_index,
                    quest_stage,
                } => {
                    out.push(1u8);
                    out.extend_from_slice(&delta_seq.to_le_bytes());
                    out.extend_from_slice(&quest_form_id.to_le_bytes());
                    out.extend_from_slice(&quest_plugin_index.to_le_bytes());
                    out.extend_from_slice(&quest_stage.to_le_bytes());
                }
                WorldDeltaPayload::WorldTime {
                    game_hour,
                    days_passed,
                    timescale,
                    weather_form_id,
                } => {
                    let gh = if game_hour.is_finite() { game_hour.clamp(0.0, 24.0) } else { 0.0 };
                    let ts = if timescale.is_finite() { timescale.clamp(0.0, 10000.0) } else { 20.0 };
                    out.push(2u8);
                    out.extend_from_slice(&delta_seq.to_le_bytes());
                    out.extend_from_slice(&gh.to_le_bytes());
                    out.extend_from_slice(&days_passed.to_le_bytes());
                    out.extend_from_slice(&ts.to_le_bytes());
                    out.extend_from_slice(&weather_form_id.to_le_bytes());
                }
            },
            SidecarMsg::ChatRecv {
                sender_player_id,
                server_time_us,
                sender_name,
                text,
            } => {
                out.extend_from_slice(&sender_player_id.to_le_bytes());
                out.extend_from_slice(&server_time_us.to_le_bytes());
                put_str_u16(&mut out, sender_name, CIPC_MAX_NAME);
                put_str_u16(&mut out, text, CIPC_MAX_CHAT);
            }
            SidecarMsg::ItemGrantRecv {
                grant_id,
                form_id,
                plugin_index,
                count,
                source,
                quest_form_id,
            } => {
                if *source > 5 {
                    return Err(IpcError::BadEnum(*source));
                }
                out.extend_from_slice(&grant_id.to_le_bytes());
                out.extend_from_slice(&form_id.to_le_bytes());
                out.extend_from_slice(&plugin_index.to_le_bytes());
                out.extend_from_slice(&count.to_le_bytes());
                out.push(*source);
                out.extend_from_slice(&quest_form_id.to_le_bytes());
            }
            SidecarMsg::LeashStatus {
                active,
                frozen_view,
                warning_seconds,
                group_cell_form_id,
                group_pos,
            } => {
                out.push(u8::from(*active));
                out.push(u8::from(*frozen_view));
                out.extend_from_slice(&warning_seconds.to_le_bytes());
                out.extend_from_slice(&group_cell_form_id.to_le_bytes());
                for &v in group_pos {
                    out.extend_from_slice(&clamp_coord(v).to_le_bytes());
                }
            }
            SidecarMsg::MemberUpdate {
                event_kind,
                player_id,
                slot,
                role,
                downed,
                rtt_ms,
                name,
                platform,
            } => {
                out.push(*event_kind as u8);
                out.extend_from_slice(&player_id.to_le_bytes());
                out.extend_from_slice(&slot.to_le_bytes());
                out.push(*role as u8);
                out.push(u8::from(*downed));
                out.extend_from_slice(&rtt_ms.to_le_bytes());
                put_str_u16(&mut out, name, CIPC_MAX_NAME);
                put_str_u16(&mut out, platform, CIPC_MAX_PLATFORM);
            }
            SidecarMsg::PartyWipeNotice { checkpoint_rev, action } => {
                out.extend_from_slice(&checkpoint_rev.to_le_bytes());
                out.push(*action as u8);
            }
            SidecarMsg::Bg3DialogueSessionStart {
                session_id,
                npc_form_id,
                npc_plugin_index,
                speaker_player_id,
                auto_listen_nearby,
                listener_player_ids,
                npc_name,
            } => {
                let count = listener_player_ids.len().min(CIPC_MAX_DLG_LISTENERS);
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&npc_form_id.to_le_bytes());
                out.extend_from_slice(&npc_plugin_index.to_le_bytes());
                out.extend_from_slice(&speaker_player_id.to_le_bytes());
                out.push(u8::from(*auto_listen_nearby));
                out.push(count as u8);
                for &lp in listener_player_ids.iter().take(count) {
                    out.extend_from_slice(&lp.to_le_bytes());
                }
                put_str_u16(&mut out, npc_name, CIPC_MAX_DLG_NPC_NAME);
            }
            SidecarMsg::Bg3DialogueLine {
                session_id,
                npc_form_id,
                npc_plugin_index,
                speaker_player_id,
                topic_form_id,
                topic_plugin_index,
                topic_info_form_id,
                topic_info_plugin_index,
                response_index,
                duration_ms,
                emotion_type,
                subtitle_text,
            } => {
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&npc_form_id.to_le_bytes());
                out.extend_from_slice(&npc_plugin_index.to_le_bytes());
                out.extend_from_slice(&speaker_player_id.to_le_bytes());
                out.extend_from_slice(&topic_form_id.to_le_bytes());
                out.extend_from_slice(&topic_plugin_index.to_le_bytes());
                out.extend_from_slice(&topic_info_form_id.to_le_bytes());
                out.extend_from_slice(&topic_info_plugin_index.to_le_bytes());
                out.extend_from_slice(&response_index.to_le_bytes());
                out.extend_from_slice(&duration_ms.to_le_bytes());
                out.extend_from_slice(&emotion_type.to_le_bytes());
                put_str_u16(&mut out, subtitle_text, CIPC_MAX_DLG_SUBTITLE);
            }
            SidecarMsg::Bg3DialogueChoices {
                session_id,
                npc_form_id,
                npc_plugin_index,
                choices,
            } => {
                let count = choices.len().min(CIPC_MAX_DLG_CHOICES);
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&npc_form_id.to_le_bytes());
                out.extend_from_slice(&npc_plugin_index.to_le_bytes());
                out.push(count as u8);
                for c in choices.iter().take(count) {
                    out.extend_from_slice(&c.topic_form_id.to_le_bytes());
                    out.extend_from_slice(&c.topic_plugin_index.to_le_bytes());
                    out.extend_from_slice(&c.topic_info_form_id.to_le_bytes());
                    out.extend_from_slice(&c.topic_info_plugin_index.to_le_bytes());
                    out.push(u8::from(c.said_before));
                    put_str_u16(&mut out, &c.prompt_text, CIPC_MAX_DLG_PROMPT);
                }
            }
            SidecarMsg::Bg3DialogueVote {
                session_id,
                voter_player_id,
                topic_form_id,
                topic_plugin_index,
                topic_info_form_id,
                topic_info_plugin_index,
            } => {
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&voter_player_id.to_le_bytes());
                out.extend_from_slice(&topic_form_id.to_le_bytes());
                out.extend_from_slice(&topic_plugin_index.to_le_bytes());
                out.extend_from_slice(&topic_info_form_id.to_le_bytes());
                out.extend_from_slice(&topic_info_plugin_index.to_le_bytes());
            }
            SidecarMsg::Bg3DialogueChoicePicked {
                session_id,
                speaker_player_id,
                topic_form_id,
                topic_plugin_index,
                topic_info_form_id,
                topic_info_plugin_index,
                prompt_text,
            } => {
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&speaker_player_id.to_le_bytes());
                out.extend_from_slice(&topic_form_id.to_le_bytes());
                out.extend_from_slice(&topic_plugin_index.to_le_bytes());
                out.extend_from_slice(&topic_info_form_id.to_le_bytes());
                out.extend_from_slice(&topic_info_plugin_index.to_le_bytes());
                put_str_u16(&mut out, prompt_text, CIPC_MAX_DLG_PROMPT);
            }
            SidecarMsg::Bg3DialogueSessionEnd {
                session_id,
                npc_form_id,
                npc_plugin_index,
                speaker_player_id,
            } => {
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&npc_form_id.to_le_bytes());
                out.extend_from_slice(&npc_plugin_index.to_le_bytes());
                out.extend_from_slice(&speaker_player_id.to_le_bytes());
            }
            SidecarMsg::Bg3DialogueListenToggle {
                session_id,
                npc_form_id,
                npc_plugin_index,
                player_id,
                listening,
            } => {
                out.extend_from_slice(&session_id.to_le_bytes());
                out.extend_from_slice(&npc_form_id.to_le_bytes());
                out.extend_from_slice(&npc_plugin_index.to_le_bytes());
                out.extend_from_slice(&player_id.to_le_bytes());
                out.push(u8::from(*listening));
            }
            SidecarMsg::Equipment {
                player_id,
                right_fid,
                left_fid,
                ammo_fid,
                shout_fid,
                revision,
                armor_fids,
            } => {
                let count = armor_fids.len().min(CIPC_MAX_ARMOR_SLOTS);
                out.extend_from_slice(&player_id.to_le_bytes());
                out.extend_from_slice(&right_fid.to_le_bytes());
                out.extend_from_slice(&left_fid.to_le_bytes());
                out.extend_from_slice(&ammo_fid.to_le_bytes());
                out.extend_from_slice(&shout_fid.to_le_bytes());
                out.extend_from_slice(&revision.to_le_bytes());
                out.push(count as u8);
                for &fid in armor_fids.iter().take(count) {
                    out.extend_from_slice(&fid.to_le_bytes());
                }
            }
            SidecarMsg::CharacterAppearance {
                player_id,
                race_fid,
                female,
                weight,
                height,
                hair_fid,
                eyes_fid,
                hair_color,
                skin_color,
                blob_version,
                name,
                head_part_fids,
                tint_colors,
                facegen_morphs,
            } => {
                let hp_count = head_part_fids.len().min(CIPC_MAX_HEAD_PARTS);
                let tint_count = tint_colors.len().min(CIPC_MAX_TINT_COLORS);
                let morph_len = facegen_morphs.len().min(CIPC_MAX_FACEGEN_MORPHS);
                let safe_name = sanitize_ipc_str(name, CIPC_MAX_APPEARANCE_NAME);
                let w = if weight.is_finite() { *weight } else { 50.0 };
                let h = if height.is_finite() { *height } else { 1.0 };
                out.extend_from_slice(&player_id.to_le_bytes());
                out.extend_from_slice(&race_fid.to_le_bytes());
                out.push(u8::from(*female));
                out.push(hp_count as u8);
                out.push(tint_count as u8);
                out.push(0u8); // reserved
                out.extend_from_slice(&w.to_le_bytes());
                out.extend_from_slice(&h.to_le_bytes());
                out.extend_from_slice(&hair_fid.to_le_bytes());
                out.extend_from_slice(&eyes_fid.to_le_bytes());
                out.extend_from_slice(&hair_color.to_le_bytes());
                out.extend_from_slice(&skin_color.to_le_bytes());
                out.extend_from_slice(&blob_version.to_le_bytes());
                out.extend_from_slice(&(morph_len as u16).to_le_bytes());
                out.push(safe_name.len() as u8);
                out.extend_from_slice(safe_name.as_bytes());
                for &fid in head_part_fids.iter().take(hp_count) {
                    out.extend_from_slice(&fid.to_le_bytes());
                }
                for &rgba in tint_colors.iter().take(tint_count) {
                    out.extend_from_slice(&rgba.to_le_bytes());
                }
                out.extend_from_slice(&facegen_morphs[..morph_len]);
            }
            SidecarMsg::AnimEvent {
                player_id,
                event_id,
                flags,
                form_id,
                tick,
            } => {
                if *event_id > CIPC_MAX_ANIM_EVENT_ID {
                    return Err(IpcError::BadCount(*event_id as usize));
                }
                out.extend_from_slice(&player_id.to_le_bytes());
                out.extend_from_slice(&event_id.to_le_bytes());
                out.extend_from_slice(&flags.to_le_bytes());
                out.extend_from_slice(&form_id.to_le_bytes());
                out.extend_from_slice(&tick.to_le_bytes());
            }
            SidecarMsg::SpellCast {
                caster_id,
                spell_fid,
                hand,
                phase,
                target_pos,
                target_id,
                tick,
            } => {
                let h = (*hand).min(3);
                let p = (*phase).min(2);
                out.extend_from_slice(&caster_id.to_le_bytes());
                out.extend_from_slice(&spell_fid.to_le_bytes());
                out.extend_from_slice(&h.to_le_bytes());
                out.extend_from_slice(&p.to_le_bytes());
                for &v in target_pos {
                    out.extend_from_slice(&clamp_coord(v).to_le_bytes());
                }
                out.extend_from_slice(&target_id.to_le_bytes());
                out.extend_from_slice(&tick.to_le_bytes());
            }
            SidecarMsg::HitRequest {
                attacker_player_id,
                target_net_id,
                weapon_fid,
                weapon_plugin_index,
                damage,
                flags,
                tick,
            } => {
                let dmg = if damage.is_finite() && *damage >= 0.0 {
                    damage.min(100_000.0)
                } else {
                    0.0
                };
                out.extend_from_slice(&attacker_player_id.to_le_bytes());
                out.extend_from_slice(&target_net_id.to_le_bytes());
                out.extend_from_slice(&weapon_fid.to_le_bytes());
                out.extend_from_slice(&weapon_plugin_index.to_le_bytes());
                out.extend_from_slice(&dmg.to_le_bytes());
                out.extend_from_slice(&flags.to_le_bytes());
                out.extend_from_slice(&tick.to_le_bytes());
            }
            SidecarMsg::HealthUpdate {
                target_net_id,
                health,
                health_max,
                tick,
            } => {
                let hm = if health_max.is_finite() && *health_max > 0.0 {
                    *health_max
                } else {
                    100.0
                };
                let h = if health.is_finite() && *health >= 0.0 { *health } else { 0.0 };
                out.extend_from_slice(&target_net_id.to_le_bytes());
                out.extend_from_slice(&h.to_le_bytes());
                out.extend_from_slice(&hm.to_le_bytes());
                out.extend_from_slice(&tick.to_le_bytes());
            }
            SidecarMsg::Death {
                target_net_id,
                killer_id,
                tick,
            } => {
                out.extend_from_slice(&target_net_id.to_le_bytes());
                out.extend_from_slice(&killer_id.to_le_bytes());
                out.extend_from_slice(&tick.to_le_bytes());
            }
            SidecarMsg::RefState {
                ref_form_id,
                ref_plugin_index,
                enabled,
                deleted,
                lock_level,
                open_state,
                pos,
            } => {
                let flags = u8::from(*enabled) | (u8::from(*deleted) << 1);
                out.extend_from_slice(&ref_form_id.to_le_bytes());
                out.extend_from_slice(&ref_plugin_index.to_le_bytes());
                out.push(flags);
                out.push(*lock_level);
                out.extend_from_slice(&open_state.to_le_bytes());
                for &v in pos {
                    out.extend_from_slice(&clamp_coord(v).to_le_bytes());
                }
            }
            SidecarMsg::ActivateRequest {
                requester_player_id,
                ref_form_id,
                ref_plugin_index,
                kind,
            } => {
                out.extend_from_slice(&requester_player_id.to_le_bytes());
                out.extend_from_slice(&ref_form_id.to_le_bytes());
                out.extend_from_slice(&ref_plugin_index.to_le_bytes());
                out.extend_from_slice(&kind.to_le_bytes());
            }
            SidecarMsg::PickupRequest {
                requester_player_id,
                ref_form_id,
                ref_plugin_index,
            } => {
                out.extend_from_slice(&requester_player_id.to_le_bytes());
                out.extend_from_slice(&ref_form_id.to_le_bytes());
                out.extend_from_slice(&ref_plugin_index.to_le_bytes());
            }
            SidecarMsg::ContainerDelta {
                container_form_id,
                container_plugin_index,
                by_player,
                items,
            } => {
                let cnt = items.len().min(32);
                out.extend_from_slice(&container_form_id.to_le_bytes());
                out.extend_from_slice(&container_plugin_index.to_le_bytes());
                out.extend_from_slice(&by_player.to_le_bytes());
                out.push(cnt as u8);
                for it in &items[..cnt] {
                    out.extend_from_slice(&it.item_form_id.to_le_bytes());
                    out.extend_from_slice(&it.item_plugin_index.to_le_bytes());
                    out.extend_from_slice(&it.delta.to_le_bytes());
                }
            }
            SidecarMsg::JoinGroupOffer {
                lead_player_id,
                target_cell_form_id,
                target_cell_plugin_index,
                target_pos,
                door_ref_form_id,
                door_ref_plugin_index,
            } => {
                out.extend_from_slice(&lead_player_id.to_le_bytes());
                out.extend_from_slice(&target_cell_form_id.to_le_bytes());
                out.extend_from_slice(&target_cell_plugin_index.to_le_bytes());
                for f in target_pos {
                    if !f.is_finite() {
                        return Err(IpcError::BadFloat);
                    }
                    out.extend_from_slice(&f.to_le_bytes());
                }
                out.extend_from_slice(&door_ref_form_id.to_le_bytes());
                out.extend_from_slice(&door_ref_plugin_index.to_le_bytes());
            }
            SidecarMsg::ContainerLease {
                container_form_id,
                container_plugin_index,
                holder_player_id,
                granted,
            } => {
                out.extend_from_slice(&container_form_id.to_le_bytes());
                out.extend_from_slice(&container_plugin_index.to_le_bytes());
                out.extend_from_slice(&holder_player_id.to_le_bytes());
                out.push(if *granted { 1 } else { 0 });
            }
            SidecarMsg::SnapshotStatus {
                rev,
                covers_delta_seq,
                flags,
                path,
            } => {
                out.extend_from_slice(&rev.to_le_bytes());
                out.extend_from_slice(&covers_delta_seq.to_le_bytes());
                out.push(*flags);
                put_str_u16(&mut out, path, CIPC_MAX_PATH);
            }
        }
        if out.len() > CIPC_MAX_PAYLOAD {
            return Err(IpcError::TooLarge(out.len()));
        }
        Ok(out)
    }

    pub fn encode_frame(&self) -> Result<Vec<u8>, IpcError> {
        let payload = self.encode_payload()?;
        let mut frame = Vec::with_capacity(CIPC_HDR_LEN + payload.len());
        frame.extend_from_slice(&(payload.len() as u32).to_le_bytes());
        frame.push(self.kind() as u8);
        frame.extend_from_slice(&payload);
        Ok(frame)
    }

    pub fn decode(kind_raw: u8, payload: &[u8]) -> Result<Self, IpcError> {
        if payload.len() > CIPC_MAX_PAYLOAD {
            return Err(IpcError::TooLarge(payload.len()));
        }
        let kind = S2cKind::from_u8(kind_raw)?;
        let mut r = Rd::new(payload);
        let msg = match kind {
            S2cKind::Welcome => SidecarMsg::Welcome {
                player_id: r.u32()?,
                slot: r.u16()?,
                authority_id: r.u32()?,
                lease_epoch: r.u64()?,
                server_time_us: r.u64()?,
                has_character: r.bool01()?,
                world_name: r.str_u16(CIPC_MAX_WORLD)?,
                snapshot_path: r.str_u16(CIPC_MAX_PATH)?,
            },
            S2cKind::RemotePlayerState => {
                let player_id = r.u32()?;
                let raw_len = r.u16()? as usize;
                if raw_len > CIPC_MAX_DATAGRAM {
                    return Err(IpcError::TooLarge(raw_len));
                }
                let raw = r.take(raw_len)?.to_vec();
                let dg = Datagram::decode(&raw).map_err(|e| IpcError::BadDatagram(e.to_string()))?;
                if !matches!(dg.body, Body::PlayerState(_)) {
                    return Err(IpcError::BadDatagram("expected PlayerState".into()));
                }
                SidecarMsg::RemotePlayerState { player_id, raw_datagram: raw }
            }
            S2cKind::NpcStateBatch => {
                let raw_len = r.u16()? as usize;
                if raw_len > CIPC_MAX_DATAGRAM {
                    return Err(IpcError::TooLarge(raw_len));
                }
                let raw = r.take(raw_len)?.to_vec();
                let dg = Datagram::decode(&raw).map_err(|e| IpcError::BadDatagram(e.to_string()))?;
                if !matches!(dg.body, Body::NpcState(_)) {
                    return Err(IpcError::BadDatagram("expected NpcState".into()));
                }
                SidecarMsg::NpcStateBatch { raw_datagram: raw }
            }
            S2cKind::WorldDelta => {
                let dkind = r.u8()?;
                let delta_seq = r.u64()?;
                let payload = match dkind {
                    1 => WorldDeltaPayload::QuestStage {
                        quest_form_id: r.u32()?,
                        quest_plugin_index: r.u32()?,
                        quest_stage: r.u16()?,
                    },
                    2 => {
                        let game_hour = r.f32()?;
                        let days_passed = r.u32()?;
                        let timescale = r.f32()?;
                        let weather_form_id = r.u32()?;
                        if !game_hour.is_finite()
                            || !(0.0..=24.0).contains(&game_hour)
                            || !timescale.is_finite()
                            || !(0.0..=10000.0).contains(&timescale)
                        {
                            return Err(IpcError::BadFloat);
                        }
                        WorldDeltaPayload::WorldTime {
                            game_hour,
                            days_passed,
                            timescale,
                            weather_form_id,
                        }
                    }
                    other => return Err(IpcError::BadEnum(other)),
                };
                SidecarMsg::WorldDelta { delta_seq, payload }
            }
            S2cKind::ChatRecv => SidecarMsg::ChatRecv {
                sender_player_id: r.u32()?,
                server_time_us: r.u64()?,
                sender_name: r.str_u16(CIPC_MAX_NAME)?,
                text: r.str_u16(CIPC_MAX_CHAT)?,
            },
            S2cKind::ItemGrantRecv => {
                let grant_id = r.u64()?;
                let form_id = r.u32()?;
                let plugin_index = r.u32()?;
                let count = r.i32()?;
                let source = r.u8()?;
                if source > 5 {
                    return Err(IpcError::BadEnum(source));
                }
                let quest_form_id = r.u32()?;
                SidecarMsg::ItemGrantRecv {
                    grant_id,
                    form_id,
                    plugin_index,
                    count,
                    source,
                    quest_form_id,
                }
            }
            S2cKind::LeashStatus => {
                let active = r.bool01()?;
                let frozen_view = r.bool01()?;
                let warning_seconds = r.u32()?;
                let group_cell_form_id = r.u32()?;
                let group_pos = [r.f32()?, r.f32()?, r.f32()?];
                if !group_pos.iter().all(|v| v.is_finite() && v.abs() <= CIPC_MAX_COORD) {
                    return Err(IpcError::BadFloat);
                }
                SidecarMsg::LeashStatus {
                    active,
                    frozen_view,
                    warning_seconds,
                    group_cell_form_id,
                    group_pos,
                }
            }
            S2cKind::MemberUpdate => SidecarMsg::MemberUpdate {
                event_kind: MemberEventKind::from_u8(r.u8()?)?,
                player_id: r.u32()?,
                slot: r.u16()?,
                role: MemberRole::from_u8(r.u8()?)?,
                downed: r.bool01()?,
                rtt_ms: r.u32()?,
                name: r.str_u16(CIPC_MAX_NAME)?,
                platform: r.str_u16(CIPC_MAX_PLATFORM)?,
            },
            S2cKind::PartyWipe => SidecarMsg::PartyWipeNotice {
                checkpoint_rev: r.u64()?,
                action: PartyWipeAction::from_u8(r.u8()?)?,
            },
            S2cKind::Bg3DialogueSessionStart => {
                let session_id = r.u64()?;
                let npc_form_id = r.u32()?;
                let npc_plugin_index = r.u32()?;
                let speaker_player_id = r.u32()?;
                let auto_listen_nearby = r.bool01()?;
                let count = r.u8()? as usize;
                if count > CIPC_MAX_DLG_LISTENERS {
                    return Err(IpcError::BadCount(count));
                }
                let mut listener_player_ids = Vec::with_capacity(count);
                for _ in 0..count {
                    listener_player_ids.push(r.u32()?);
                }
                let npc_name = r.str_u16(CIPC_MAX_DLG_NPC_NAME)?;
                SidecarMsg::Bg3DialogueSessionStart {
                    session_id,
                    npc_form_id,
                    npc_plugin_index,
                    speaker_player_id,
                    auto_listen_nearby,
                    listener_player_ids,
                    npc_name,
                }
            }
            S2cKind::Bg3DialogueLine => SidecarMsg::Bg3DialogueLine {
                session_id: r.u64()?,
                npc_form_id: r.u32()?,
                npc_plugin_index: r.u32()?,
                speaker_player_id: r.u32()?,
                topic_form_id: r.u32()?,
                topic_plugin_index: r.u32()?,
                topic_info_form_id: r.u32()?,
                topic_info_plugin_index: r.u32()?,
                response_index: r.u32()?,
                duration_ms: r.u32()?,
                emotion_type: r.u32()?,
                subtitle_text: r.str_u16(CIPC_MAX_DLG_SUBTITLE)?,
            },
            S2cKind::Bg3DialogueChoices => {
                let session_id = r.u64()?;
                let npc_form_id = r.u32()?;
                let npc_plugin_index = r.u32()?;
                let count = r.u8()? as usize;
                if count > CIPC_MAX_DLG_CHOICES {
                    return Err(IpcError::BadCount(count));
                }
                let mut choices = Vec::with_capacity(count);
                for _ in 0..count {
                    choices.push(Bg3DialogueChoice {
                        topic_form_id: r.u32()?,
                        topic_plugin_index: r.u32()?,
                        topic_info_form_id: r.u32()?,
                        topic_info_plugin_index: r.u32()?,
                        said_before: r.bool01()?,
                        prompt_text: r.str_u16(CIPC_MAX_DLG_PROMPT)?,
                    });
                }
                SidecarMsg::Bg3DialogueChoices {
                    session_id,
                    npc_form_id,
                    npc_plugin_index,
                    choices,
                }
            }
            S2cKind::Bg3DialogueVote => SidecarMsg::Bg3DialogueVote {
                session_id: r.u64()?,
                voter_player_id: r.u32()?,
                topic_form_id: r.u32()?,
                topic_plugin_index: r.u32()?,
                topic_info_form_id: r.u32()?,
                topic_info_plugin_index: r.u32()?,
            },
            S2cKind::Bg3DialogueChoicePicked => SidecarMsg::Bg3DialogueChoicePicked {
                session_id: r.u64()?,
                speaker_player_id: r.u32()?,
                topic_form_id: r.u32()?,
                topic_plugin_index: r.u32()?,
                topic_info_form_id: r.u32()?,
                topic_info_plugin_index: r.u32()?,
                prompt_text: r.str_u16(CIPC_MAX_DLG_PROMPT)?,
            },
            S2cKind::Bg3DialogueSessionEnd => SidecarMsg::Bg3DialogueSessionEnd {
                session_id: r.u64()?,
                npc_form_id: r.u32()?,
                npc_plugin_index: r.u32()?,
                speaker_player_id: r.u32()?,
            },
            S2cKind::Bg3DialogueListenToggle => SidecarMsg::Bg3DialogueListenToggle {
                session_id: r.u64()?,
                npc_form_id: r.u32()?,
                npc_plugin_index: r.u32()?,
                player_id: r.u32()?,
                listening: r.bool01()?,
            },
            S2cKind::Equipment => {
                let player_id = r.u32()?;
                let right_fid = r.u32()?;
                let left_fid = r.u32()?;
                let ammo_fid = r.u32()?;
                let shout_fid = r.u32()?;
                let revision = r.u32()?;
                let armor_count = r.u8()? as usize;
                if armor_count > CIPC_MAX_ARMOR_SLOTS {
                    return Err(IpcError::BadCount(armor_count));
                }
                let mut armor_fids = Vec::with_capacity(armor_count);
                for _ in 0..armor_count {
                    armor_fids.push(r.u32()?);
                }
                SidecarMsg::Equipment {
                    player_id,
                    right_fid,
                    left_fid,
                    ammo_fid,
                    shout_fid,
                    revision,
                    armor_fids,
                }
            }
            S2cKind::CharacterAppearance => {
                let player_id = r.u32()?;
                let race_fid = r.u32()?;
                let female = r.bool01()?;
                let head_part_count = r.u8()? as usize;
                let tint_count = r.u8()? as usize;
                let _reserved = r.u8()?;
                if head_part_count > CIPC_MAX_HEAD_PARTS {
                    return Err(IpcError::BadCount(head_part_count));
                }
                if tint_count > CIPC_MAX_TINT_COLORS {
                    return Err(IpcError::BadCount(tint_count));
                }
                let weight = r.f32()?;
                let height = r.f32()?;
                if !weight.is_finite() || !height.is_finite() {
                    return Err(IpcError::BadFloat);
                }
                let hair_fid = r.u32()?;
                let eyes_fid = r.u32()?;
                let hair_color = r.u32()?;
                let skin_color = r.u32()?;
                let blob_version = r.u32()?;
                let morph_len = r.u16()? as usize;
                let name_len = r.u8()? as usize;
                if morph_len > CIPC_MAX_FACEGEN_MORPHS {
                    return Err(IpcError::TooLarge(morph_len));
                }
                if name_len > CIPC_MAX_APPEARANCE_NAME {
                    return Err(IpcError::TooLarge(name_len));
                }
                let name_bytes = r.take(name_len)?;
                let name_str = std::str::from_utf8(name_bytes).map_err(|_| IpcError::BadUtf8)?;
                if name_str.bytes().any(|b| b < 0x20 || b == 0x7f) {
                    return Err(IpcError::BadUtf8);
                }
                let name = name_str.to_string();
                let mut head_part_fids = Vec::with_capacity(head_part_count);
                for _ in 0..head_part_count {
                    head_part_fids.push(r.u32()?);
                }
                let mut tint_colors = Vec::with_capacity(tint_count);
                for _ in 0..tint_count {
                    tint_colors.push(r.u32()?);
                }
                let facegen_morphs = r.take(morph_len)?.to_vec();
                SidecarMsg::CharacterAppearance {
                    player_id,
                    race_fid,
                    female,
                    weight,
                    height,
                    hair_fid,
                    eyes_fid,
                    hair_color,
                    skin_color,
                    blob_version,
                    name,
                    head_part_fids,
                    tint_colors,
                    facegen_morphs,
                }
            }
            S2cKind::AnimEvent => {
                let player_id = r.u32()?;
                let event_id = r.u32()?;
                if event_id > CIPC_MAX_ANIM_EVENT_ID {
                    return Err(IpcError::BadCount(event_id as usize));
                }
                let flags = r.u32()?;
                let form_id = r.u32()?;
                let tick = r.u32()?;
                SidecarMsg::AnimEvent {
                    player_id,
                    event_id,
                    flags,
                    form_id,
                    tick,
                }
            }
            S2cKind::SpellCast => {
                let caster_id = r.u32()?;
                let spell_fid = r.u32()?;
                let hand = r.u32()?;
                let phase = r.u32()?;
                if hand > 3 {
                    return Err(IpcError::BadEnum(hand.min(255) as u8));
                }
                if phase > 2 {
                    return Err(IpcError::BadEnum(phase.min(255) as u8));
                }
                let target_pos = [r.f32()?, r.f32()?, r.f32()?];
                if !target_pos.iter().all(|v| v.is_finite() && v.abs() <= CIPC_MAX_COORD) {
                    return Err(IpcError::BadFloat);
                }
                let target_id = r.u32()?;
                let tick = r.u32()?;
                SidecarMsg::SpellCast {
                    caster_id,
                    spell_fid,
                    hand,
                    phase,
                    target_pos,
                    target_id,
                    tick,
                }
            }
            S2cKind::HitRequest => {
                let attacker_player_id = r.u32()?;
                let target_net_id = r.u32()?;
                let weapon_fid = r.u32()?;
                let weapon_plugin_index = r.u32()?;
                let damage = r.f32()?;
                if !damage.is_finite() || damage < 0.0 || damage > 100_000.0 {
                    return Err(IpcError::BadFloat);
                }
                let flags = r.u32()?;
                let tick = r.u32()?;
                SidecarMsg::HitRequest {
                    attacker_player_id,
                    target_net_id,
                    weapon_fid,
                    weapon_plugin_index,
                    damage,
                    flags,
                    tick,
                }
            }
            S2cKind::HealthUpdate => {
                let target_net_id = r.u32()?;
                let health = r.f32()?;
                let health_max = r.f32()?;
                if !health.is_finite() || health < 0.0 || !health_max.is_finite() || health_max <= 0.0 {
                    return Err(IpcError::BadFloat);
                }
                let tick = r.u32()?;
                SidecarMsg::HealthUpdate {
                    target_net_id,
                    health,
                    health_max,
                    tick,
                }
            }
            S2cKind::Death => {
                let target_net_id = r.u32()?;
                let killer_id = r.u32()?;
                let tick = r.u32()?;
                SidecarMsg::Death {
                    target_net_id,
                    killer_id,
                    tick,
                }
            }
            S2cKind::RefState => {
                let ref_form_id = r.u32()?;
                let ref_plugin_index = r.u32()?;
                let flags = r.u8()?;
                let lock_level = r.u8()?;
                let open_state = r.u16()?;
                let pos = [r.f32()?, r.f32()?, r.f32()?];
                if !pos.iter().all(|v| v.is_finite() && v.abs() <= CIPC_MAX_COORD) {
                    return Err(IpcError::BadFloat);
                }
                SidecarMsg::RefState {
                    ref_form_id,
                    ref_plugin_index,
                    enabled: (flags & 1) != 0,
                    deleted: (flags & 2) != 0,
                    lock_level,
                    open_state,
                    pos,
                }
            }
            S2cKind::ActivateRequest => {
                let requester_player_id = r.u32()?;
                let ref_form_id = r.u32()?;
                let ref_plugin_index = r.u32()?;
                let kind = r.u32()?;
                SidecarMsg::ActivateRequest {
                    requester_player_id,
                    ref_form_id,
                    ref_plugin_index,
                    kind,
                }
            }
            S2cKind::PickupRequest => {
                let requester_player_id = r.u32()?;
                let ref_form_id = r.u32()?;
                let ref_plugin_index = r.u32()?;
                SidecarMsg::PickupRequest {
                    requester_player_id,
                    ref_form_id,
                    ref_plugin_index,
                }
            }
            S2cKind::ContainerDelta => {
                let container_form_id = r.u32()?;
                let container_plugin_index = r.u32()?;
                let by_player = r.u32()?;
                let cnt = r.u8()? as usize;
                if cnt > 32 {
                    return Err(IpcError::TooLarge(cnt));
                }
                let mut items = Vec::with_capacity(cnt);
                for _ in 0..cnt {
                    let item_form_id = r.u32()?;
                    let item_plugin_index = r.u32()?;
                    let delta = r.i32()?;
                    items.push(ContainerItemDelta {
                        item_form_id,
                        item_plugin_index,
                        delta,
                    });
                }
                SidecarMsg::ContainerDelta {
                    container_form_id,
                    container_plugin_index,
                    by_player,
                    items,
                }
            }
            S2cKind::JoinGroupOffer => {
                let lead_player_id = r.u32()?;
                let target_cell_form_id = r.u32()?;
                let target_cell_plugin_index = r.u32()?;
                let target_pos = [r.f32()?, r.f32()?, r.f32()?];
                let door_ref_form_id = r.u32()?;
                let door_ref_plugin_index = r.u32()?;
                SidecarMsg::JoinGroupOffer {
                    lead_player_id,
                    target_cell_form_id,
                    target_cell_plugin_index,
                    target_pos,
                    door_ref_form_id,
                    door_ref_plugin_index,
                }
            }
            S2cKind::ContainerLease => {
                let container_form_id = r.u32()?;
                let container_plugin_index = r.u32()?;
                let holder_player_id = r.u32()?;
                let granted = r.u8()? != 0;
                SidecarMsg::ContainerLease {
                    container_form_id,
                    container_plugin_index,
                    holder_player_id,
                    granted,
                }
            }
            S2cKind::SnapshotStatus => {
                let rev = r.u64()?;
                let covers_delta_seq = r.u64()?;
                let flags = r.u8()?;
                let path = r.str_u16(CIPC_MAX_PATH)?;
                SidecarMsg::SnapshotStatus {
                    rev,
                    covers_delta_seq,
                    flags,
                    path,
                }
            }
        };
        r.finish()?;
        Ok(msg)
    }
}

// --------------------------------------------------------------------------- async stream IO

#[derive(Debug, thiserror::Error)]
pub enum IpcReadError {
    #[error("ipc codec: {0}")]
    Codec(#[from] IpcError),
    #[error("io: {0}")]
    Io(#[from] std::io::Error),
}

async fn read_raw_frame<R: AsyncRead + Unpin>(r: &mut R) -> Result<Option<(u8, Vec<u8>)>, IpcReadError> {
    let mut hdr = [0u8; CIPC_HDR_LEN];
    let mut got = 0;
    while got < CIPC_HDR_LEN {
        let n = r.read(&mut hdr[got..]).await?;
        if n == 0 {
            if got == 0 {
                return Ok(None);
            }
            return Err(std::io::Error::from(std::io::ErrorKind::UnexpectedEof).into());
        }
        got += n;
    }
    let plen = u32::from_le_bytes(hdr[0..4].try_into().unwrap()) as usize;
    let kind = hdr[4];
    if plen > CIPC_MAX_PAYLOAD {
        return Err(IpcError::TooLarge(plen).into());
    }
    let mut payload = vec![0u8; plen];
    if plen > 0 {
        r.read_exact(&mut payload).await?;
    }
    Ok(Some((kind, payload)))
}

pub async fn read_client_msg<R: AsyncRead + Unpin>(r: &mut R) -> Result<Option<ClientMsg>, IpcReadError> {
    let Some((kind, payload)) = read_raw_frame(r).await? else {
        return Ok(None);
    };
    Ok(Some(ClientMsg::decode(kind, &payload)?))
}

pub async fn write_sidecar_msg<W: AsyncWrite + Unpin>(w: &mut W, msg: &SidecarMsg) -> Result<(), IpcReadError> {
    let frame = msg.encode_frame()?;
    w.write_all(&frame).await?;
    w.flush().await?;
    Ok(())
}

pub async fn read_sidecar_msg<R: AsyncRead + Unpin>(r: &mut R) -> Result<Option<SidecarMsg>, IpcReadError> {
    let Some((kind, payload)) = read_raw_frame(r).await? else {
        return Ok(None);
    };
    Ok(Some(SidecarMsg::decode(kind, &payload)?))
}

pub async fn write_client_msg<W: AsyncWrite + Unpin>(w: &mut W, msg: &ClientMsg) -> Result<(), IpcReadError> {
    let frame = msg.encode_frame()?;
    w.write_all(&frame).await?;
    w.flush().await?;
    Ok(())
}

/// Bind a local Unix domain socket with restrictive `0600` permissions (removing stale socket).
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
    use coop_proto::datagram::{AnimVar, Header, NpcEntry, PlayerState, Tag};
    use proptest::prelude::*;

    fn golden_u0_ps_bytes() -> Vec<u8> {
        let d = Datagram {
            header: Header { tag: Tag::PlayerState, proto_minor: 0, sender_slot: 2, tick: 42 },
            body: Body::PlayerState(PlayerState {
                sample_time_us: 0x0102030405060708,
                cell: 0x3c,
                flags: 0x0c,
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
            }),
        };
        let enc = d.encode();
        assert_eq!(enc.len(), 64);
        assert_eq!(
            hex::encode(&enc),
            concat!(
                "01", "00", "0200", "2a000000",
                "0807060504030201", "3c000000", "0c",
                "0000c03f", "000000c0", "00107a44",
                "00004040", "000000bf",
                "6400", "38ff", "0000",
                "07", "c8", "3412",
                "02", "01cdab", "090200",
                "1027", "8813", "0100"
            )
        );
        enc
    }

    fn sample_npc_dgram() -> Vec<u8> {
        Datagram {
            header: Header { tag: Tag::NpcState, proto_minor: 0, sender_slot: 4, tick: 99 },
            body: Body::NpcState(vec![NpcEntry {
                net_id: 0x00013482,
                state: PlayerState {
                    sample_time_us: 123456,
                    cell: 0x3c,
                    flags: 0,
                    pos: [10.0, 20.0, 30.0],
                    rot_z: 1.0,
                    rot_x: 0.0,
                    vel: [0, 0, 0],
                    move_dir: 0,
                    speed: 0,
                    anim_state_id: 0,
                    anim_vars: vec![],
                    health_pct: 10000,
                    magicka_pct: 10000,
                    stamina_pct: 10000,
                },
            }]),
        }
        .encode()
    }

    #[test]
    fn golden_c11_wire_layouts_match_coop_client_ipc64_h() {
        // 1. C2S ClientHello exact byte layout (matches se64_coop_cipc_send_hello64)
        let mut raw_hello = Vec::new();
        raw_hello.push(1u8); // proto_major
        raw_hello.push(0u8); // proto_minor
        raw_hello.push(0u8); // can_be_authority
        raw_hello.extend_from_slice(&1000u16.to_le_bytes()); // device_score
        raw_hello.extend_from_slice(&[0xaa; 32]); // compat_hash
        for s in ["se64coop://127.0.0.1:27500/tok?fp=0000000000000000000000000000000000000000000000000000000000000000", "default", "Nord", "linux-x86_64", "se64-coop-client-c1a"] {
            raw_hello.extend_from_slice(&(s.len() as u16).to_le_bytes());
            raw_hello.extend_from_slice(s.as_bytes());
        }
        let decoded = ClientMsg::decode(0x01, &raw_hello).unwrap();
        assert_eq!(decoded.encode_payload().unwrap(), raw_hello);

        // 2. C2S CellChange exact 33-byte layout (matches se64_coop_cipc_send_cell_change64)
        let cc = ClientMsg::CellChange {
            cell_form_id: 0x0000984a,
            plugin_index: 0,
            pos: [16154.0, -83504.0, 8722.0],
            rot_z: 1.5,
            via_load_door: true,
            door_form_id: 0x12345,
            door_plugin_index: 2,
        };
        let ccb = cc.encode_payload().unwrap();
        assert_eq!(ccb.len(), 33);
        assert_eq!(u32::from_le_bytes(ccb[0..4].try_into().unwrap()), 0x984a);
        assert_eq!(ccb[24], 1);
        assert_eq!(u32::from_le_bytes(ccb[25..29].try_into().unwrap()), 0x12345);
        assert_eq!(ClientMsg::decode(0x03, &ccb).unwrap(), cc);

        // 3. C2S ReviveAction exact 26-byte layout (matches se64_coop_cipc_send_revive64)
        let rv = ClientMsg::ReviveAction {
            action: ReviveAction::Done,
            target_player_id: 7,
            method: ReviveMethod::Scroll,
            health_pct: 0.5,
            pos: [1.0, 2.0, 3.0],
            bleedout_ms: 90_000,
        };
        let rvb = rv.encode_payload().unwrap();
        assert_eq!(rvb.len(), 26);
        assert_eq!(rvb[0], 3);
        assert_eq!(rvb[5], 1);
        assert_eq!(ClientMsg::decode(0x05, &rvb).unwrap(), rv);

        // 4. S2C ItemGrantRecv exact 25-byte layout (matches mock_sidecar.py struct.pack("<QIIiBI", ...))
        let ig = SidecarMsg::ItemGrantRecv {
            grant_id: 101,
            form_id: 0x0000000f,
            plugin_index: 0,
            count: 500,
            source: 5,
            quest_form_id: 0x0004e50d,
        };
        let igb = ig.encode_payload().unwrap();
        assert_eq!(igb.len(), 25);
        assert_eq!(u64::from_le_bytes(igb[0..8].try_into().unwrap()), 101);
        assert_eq!(u32::from_le_bytes(igb[8..12].try_into().unwrap()), 0x0f);
        assert_eq!(i32::from_le_bytes(igb[16..20].try_into().unwrap()), 500);
        assert_eq!(igb[20], 5);
        assert_eq!(u32::from_le_bytes(igb[21..25].try_into().unwrap()), 0x0004e50d);
        assert_eq!(SidecarMsg::decode(0x86, &igb).unwrap(), ig);

        // 5. S2C LeashStatus exact 22-byte layout (matches mock_sidecar.py struct.pack("<BBII3f", ...))
        let ls = SidecarMsg::LeashStatus {
            active: true,
            frozen_view: false,
            warning_seconds: 25,
            group_cell_form_id: 0x973c,
            group_pos: [120.0, 240.0, 30.0],
        };
        let lsb = ls.encode_payload().unwrap();
        assert_eq!(lsb.len(), 22);
        assert_eq!(SidecarMsg::decode(0x87, &lsb).unwrap(), ls);

        // 6. S2C PartyWipe exact 9-byte layout
        let pw = SidecarMsg::PartyWipeNotice { checkpoint_rev: 12, action: PartyWipeAction::RollbackSolo };
        let pwb = pw.encode_payload().unwrap();
        assert_eq!(pwb.len(), 9);
        assert_eq!(SidecarMsg::decode(0x89, &pwb).unwrap(), pw);

        // 7. C2S 0x0F / S2C 0x91 Equipment exact byte layout: 25 + 4*N bytes
        let eq = ClientMsg::Equipment {
            player_id: 7,
            right_fid: 0x0001_39b9,
            left_fid: 0x0001_39b8,
            ammo_fid: 0x0001_397f,
            shout_fid: 0x0001_3e07,
            revision: 4,
            armor_fids: vec![0x0001_2e49, 0x0001_2e46, 0x0001_2e4b],
        };
        let eqb = eq.encode_payload().unwrap();
        assert_eq!(eqb.len(), 25 + 3 * 4);
        assert_eq!(u32::from_le_bytes(eqb[0..4].try_into().unwrap()), 7);
        assert_eq!(u32::from_le_bytes(eqb[4..8].try_into().unwrap()), 0x0001_39b9);
        assert_eq!(u32::from_le_bytes(eqb[8..12].try_into().unwrap()), 0x0001_39b8);
        assert_eq!(u32::from_le_bytes(eqb[12..16].try_into().unwrap()), 0x0001_397f);
        assert_eq!(u32::from_le_bytes(eqb[16..20].try_into().unwrap()), 0x0001_3e07);
        assert_eq!(u32::from_le_bytes(eqb[20..24].try_into().unwrap()), 4);
        assert_eq!(eqb[24], 3);
        assert_eq!(u32::from_le_bytes(eqb[25..29].try_into().unwrap()), 0x0001_2e49);
        assert_eq!(ClientMsg::decode(0x0f, &eqb).unwrap(), eq);

        // 8. C2S 0x10 / S2C 0x92 CharacterAppearance exact byte layout: 43 B fixed header + variable sections
        let app = ClientMsg::CharacterAppearance {
            player_id: 3,
            race_fid: 0x0001_3746,
            female: true,
            weight: 62.5,
            height: 1.03,
            hair_fid: 0x0005_1618,
            eyes_fid: 0x0005_1509,
            hair_color: 0xff44_2211,
            skin_color: 0xffe8_c8a8,
            blob_version: 2,
            name: "Lydia".into(),
            head_part_fids: vec![0x0005_1618, 0x0005_1509],
            tint_colors: vec![0x80ff_0011, 0x4022_3344],
            facegen_morphs: vec![1, 2, 3, 4, 5],
        };
        let appb = app.encode_payload().unwrap();
        assert_eq!(appb.len(), 43 + 5 + 2 * 4 + 2 * 4 + 5);
        assert_eq!(u32::from_le_bytes(appb[0..4].try_into().unwrap()), 3);
        assert_eq!(u32::from_le_bytes(appb[4..8].try_into().unwrap()), 0x0001_3746);
        assert_eq!(appb[8], 1); // female
        assert_eq!(appb[9], 2); // head_part_count
        assert_eq!(appb[10], 2); // tint_count
        assert_eq!(appb[11], 0); // reserved
        assert_eq!(f32::from_le_bytes(appb[12..16].try_into().unwrap()), 62.5);
        assert_eq!(f32::from_le_bytes(appb[16..20].try_into().unwrap()), 1.03);
        assert_eq!(u32::from_le_bytes(appb[20..24].try_into().unwrap()), 0x0005_1618);
        assert_eq!(u32::from_le_bytes(appb[24..28].try_into().unwrap()), 0x0005_1509);
        assert_eq!(u32::from_le_bytes(appb[28..32].try_into().unwrap()), 0xff44_2211);
        assert_eq!(u32::from_le_bytes(appb[32..36].try_into().unwrap()), 0xffe8_c8a8);
        assert_eq!(u32::from_le_bytes(appb[36..40].try_into().unwrap()), 2);
        assert_eq!(u16::from_le_bytes(appb[40..42].try_into().unwrap()), 5); // morph_len
        assert_eq!(appb[42], 5); // name_len
        assert_eq!(&appb[43..48], b"Lydia");
        assert_eq!(u32::from_le_bytes(appb[48..52].try_into().unwrap()), 0x0005_1618);
        assert_eq!(u32::from_le_bytes(appb[56..60].try_into().unwrap()), 0x80ff_0011);
        assert_eq!(&appb[64..69], &[1, 2, 3, 4, 5]);
        assert_eq!(ClientMsg::decode(0x10, &appb).unwrap(), app);

        // 9. C2S 0x11 / S2C 0x93 AnimEvent exact 20-byte fixed layout
        let ae = ClientMsg::AnimEvent {
            player_id: 2,
            event_id: 17,
            flags: 0x0000_0005,
            form_id: 0x0001_39b9,
            tick: 1234,
        };
        let aeb = ae.encode_payload().unwrap();
        assert_eq!(aeb.len(), 20);
        assert_eq!(u32::from_le_bytes(aeb[0..4].try_into().unwrap()), 2);
        assert_eq!(u32::from_le_bytes(aeb[4..8].try_into().unwrap()), 17);
        assert_eq!(u32::from_le_bytes(aeb[16..20].try_into().unwrap()), 1234);
        assert_eq!(ClientMsg::decode(0x11, &aeb).unwrap(), ae);

        // 10. C2S 0x12 / S2C 0x94 SpellCast exact 36-byte fixed layout
        let sc = ClientMsg::SpellCast {
            caster_id: 2,
            spell_fid: 0x0001_2fcd,
            hand: 1,
            phase: 2,
            target_pos: [100.5, -200.25, 50.0],
            target_id: 0x0001_3482,
            tick: 555,
        };
        let scb = sc.encode_payload().unwrap();
        assert_eq!(scb.len(), 36);
        assert_eq!(u32::from_le_bytes(scb[0..4].try_into().unwrap()), 2);
        assert_eq!(u32::from_le_bytes(scb[4..8].try_into().unwrap()), 0x0001_2fcd);
        assert_eq!(u32::from_le_bytes(scb[8..12].try_into().unwrap()), 1);
        assert_eq!(u32::from_le_bytes(scb[12..16].try_into().unwrap()), 2);
        assert_eq!(f32::from_le_bytes(scb[16..20].try_into().unwrap()), 100.5);
        assert_eq!(u32::from_le_bytes(scb[28..32].try_into().unwrap()), 0x0001_3482);
        assert_eq!(u32::from_le_bytes(scb[32..36].try_into().unwrap()), 555);
        assert_eq!(ClientMsg::decode(0x12, &scb).unwrap(), sc);
    }

    #[test]
    fn all_c2s_and_s2c_roundtrip() {
        let c2s_cases = vec![
            ClientMsg::Hello {
                proto_major: 1,
                proto_minor: 0,
                can_be_authority: true,
                device_score: 500,
                compat_hash: [0x11; 32],
                invite_uri: String::new(),
                world_name: "tamriel".into(),
                display_name: "Alice".into(),
                platform: "linux-x86_64".into(),
                build_id: "c1a".into(),
            },
            ClientMsg::PlayerStateDatagram { raw_datagram: golden_u0_ps_bytes() },
            ClientMsg::CellChange {
                cell_form_id: 0x3c,
                plugin_index: 0,
                pos: [1.0, 2.0, 3.0],
                rot_z: -1.0,
                via_load_door: false,
                door_form_id: 0,
                door_plugin_index: 0,
            },
            ClientMsg::ChatSend { text: "Hello Tamriel!".into() },
            ClientMsg::ReviveAction {
                action: ReviveAction::Downed,
                target_player_id: 0,
                method: ReviveMethod::Spell,
                health_pct: 0.0,
                pos: [10.0, 20.0, 30.0],
                bleedout_ms: 90_000,
            },
            ClientMsg::JoinReady { loaded_snapshot_rev: 3 },
            ClientMsg::Leave { reason: 0 },
            ClientMsg::Bg3DialogueSessionStart {
                session_id: 0,
                npc_form_id: 0x0001_3483,
                npc_plugin_index: 0,
                auto_listen_nearby: true,
                npc_name: "Orgnar".into(),
            },
            ClientMsg::Bg3DialogueLine {
                session_id: 7,
                npc_form_id: 0x0001_3483,
                npc_plugin_index: 0,
                topic_form_id: 0x1111,
                topic_plugin_index: 0,
                topic_info_form_id: 0x2222,
                topic_info_plugin_index: 0,
                response_index: 1,
                duration_ms: 3500,
                emotion_type: 2,
                subtitle_text: "Welcome to the Sleeping Giant Inn.".into(),
            },
            ClientMsg::Bg3DialogueChoices {
                session_id: 7,
                npc_form_id: 0x0001_3483,
                npc_plugin_index: 0,
                choices: vec![
                    Bg3DialogueChoice {
                        topic_form_id: 0x3001,
                        topic_plugin_index: 0,
                        topic_info_form_id: 0x4001,
                        topic_info_plugin_index: 0,
                        said_before: false,
                        prompt_text: "What have you got for sale?".into(),
                    },
                    Bg3DialogueChoice {
                        topic_form_id: 0x3002,
                        topic_plugin_index: 0,
                        topic_info_form_id: 0x4002,
                        topic_info_plugin_index: 0,
                        said_before: true,
                        prompt_text: "Heard any rumors lately?".into(),
                    },
                ],
            },
            ClientMsg::Bg3DialogueVote {
                session_id: 7,
                topic_form_id: 0x3001,
                topic_plugin_index: 0,
                topic_info_form_id: 0x4001,
                topic_info_plugin_index: 0,
            },
            ClientMsg::Bg3DialogueChoicePicked {
                session_id: 7,
                topic_form_id: 0x3001,
                topic_plugin_index: 0,
                topic_info_form_id: 0x4001,
                topic_info_plugin_index: 0,
                prompt_text: "What have you got for sale?".into(),
            },
            ClientMsg::Bg3DialogueListenToggle {
                session_id: 7,
                npc_form_id: 0x0001_3483,
                npc_plugin_index: 0,
                listening: false,
            },
            ClientMsg::Bg3DialogueSessionEnd {
                session_id: 7,
                npc_form_id: 0x0001_3483,
                npc_plugin_index: 0,
            },
            ClientMsg::Equipment {
                player_id: 1,
                right_fid: 0x0001_2eb7,
                left_fid: 0x0001_2eb6,
                ammo_fid: 0x0001_397f,
                shout_fid: 0x0001_3e07,
                revision: 3,
                armor_fids: vec![0x0001_2e49, 0x0001_2e46],
            },
            ClientMsg::CharacterAppearance {
                player_id: 1,
                race_fid: 0x0001_3746,
                female: false,
                weight: 50.0,
                height: 1.0,
                hair_fid: 0x0005_1618,
                eyes_fid: 0x0005_1509,
                hair_color: 0xff33_2211,
                skin_color: 0xffe0_c0a0,
                blob_version: 1,
                name: "Dovahkiin".into(),
                head_part_fids: vec![0x0005_1618],
                tint_colors: vec![0x80ff_3344],
                facegen_morphs: vec![1, 2, 3, 4],
            },
            ClientMsg::AnimEvent {
                player_id: 1,
                event_id: 4,
                flags: 1,
                form_id: 0x0001_2eb7,
                tick: 88,
            },
            ClientMsg::SpellCast {
                caster_id: 1,
                spell_fid: 0x0001_2fcd,
                hand: 0,
                phase: 1,
                target_pos: [10.0, 20.0, 30.0],
                target_id: 0,
                tick: 89,
            },
        ];
        for msg in c2s_cases {
            let f = msg.encode_frame().unwrap();
            let plen = u32::from_le_bytes(f[0..4].try_into().unwrap()) as usize;
            assert_eq!(plen, f.len() - CIPC_HDR_LEN);
            let dec = ClientMsg::decode(f[4], &f[CIPC_HDR_LEN..]).unwrap();
            assert_eq!(dec, msg);
            // Trailing byte must fail
            let mut trailing = f[CIPC_HDR_LEN..].to_vec();
            trailing.push(0);
            assert!(ClientMsg::decode(f[4], &trailing).is_err());
        }

        let s2c_cases = vec![
            SidecarMsg::Welcome {
                player_id: 2,
                slot: 0,
                authority_id: 1_000_000,
                lease_epoch: 1,
                server_time_us: 999_000,
                has_character: false,
                world_name: "default".into(),
                snapshot_path: "/run-dir/snap-1.ess.zst".into(),
            },
            SidecarMsg::RemotePlayerState { player_id: 3, raw_datagram: golden_u0_ps_bytes() },
            SidecarMsg::NpcStateBatch { raw_datagram: sample_npc_dgram() },
            SidecarMsg::WorldDelta {
                delta_seq: 5,
                payload: WorldDeltaPayload::QuestStage {
                    quest_form_id: 0x3372b,
                    quest_plugin_index: 0,
                    quest_stage: 160,
                },
            },
            SidecarMsg::WorldDelta {
                delta_seq: 6,
                payload: WorldDeltaPayload::WorldTime {
                    game_hour: 18.5,
                    days_passed: 3,
                    timescale: 20.0,
                    weather_form_id: 0x81a,
                },
            },
            SidecarMsg::ChatRecv {
                sender_player_id: 3,
                server_time_us: 5000,
                sender_name: "Bob".into(),
                text: "On my way!".into(),
            },
            SidecarMsg::ItemGrantRecv {
                grant_id: 1,
                form_id: 0xf,
                plugin_index: 0,
                count: 100,
                source: 5,
                quest_form_id: 0,
            },
            SidecarMsg::LeashStatus {
                active: false,
                frozen_view: false,
                warning_seconds: 0,
                group_cell_form_id: 0,
                group_pos: [0.0; 3],
            },
            SidecarMsg::MemberUpdate {
                event_kind: MemberEventKind::Join,
                player_id: 3,
                slot: 1,
                role: MemberRole::Guest,
                downed: false,
                rtt_ms: 14,
                name: "Bob".into(),
                platform: "android-arm64".into(),
            },
            SidecarMsg::PartyWipeNotice { checkpoint_rev: 2, action: PartyWipeAction::RespawnAll },
            SidecarMsg::Bg3DialogueSessionStart {
                session_id: 7,
                npc_form_id: 0x0001_3483,
                npc_plugin_index: 0,
                speaker_player_id: 1,
                auto_listen_nearby: true,
                listener_player_ids: vec![2, 3],
                npc_name: "Orgnar".into(),
            },
            SidecarMsg::Bg3DialogueLine {
                session_id: 7,
                npc_form_id: 0x0001_3483,
                npc_plugin_index: 0,
                speaker_player_id: 1,
                topic_form_id: 0x1111,
                topic_plugin_index: 0,
                topic_info_form_id: 0x2222,
                topic_info_plugin_index: 0,
                response_index: 0,
                duration_ms: 2800,
                emotion_type: 1,
                subtitle_text: "Care for a mug of Nord mead?".into(),
            },
            SidecarMsg::Bg3DialogueChoices {
                session_id: 7,
                npc_form_id: 0x0001_3483,
                npc_plugin_index: 0,
                choices: vec![Bg3DialogueChoice {
                    topic_form_id: 0x3001,
                    topic_plugin_index: 0,
                    topic_info_form_id: 0x4001,
                    topic_info_plugin_index: 0,
                    said_before: false,
                    prompt_text: "I'd like to rent a room.".into(),
                }],
            },
            SidecarMsg::Bg3DialogueVote {
                session_id: 7,
                voter_player_id: 2,
                topic_form_id: 0x3001,
                topic_plugin_index: 0,
                topic_info_form_id: 0x4001,
                topic_info_plugin_index: 0,
            },
            SidecarMsg::Bg3DialogueChoicePicked {
                session_id: 7,
                speaker_player_id: 1,
                topic_form_id: 0x3001,
                topic_plugin_index: 0,
                topic_info_form_id: 0x4001,
                topic_info_plugin_index: 0,
                prompt_text: "I'd like to rent a room.".into(),
            },
            SidecarMsg::Bg3DialogueSessionEnd {
                session_id: 7,
                npc_form_id: 0x0001_3483,
                npc_plugin_index: 0,
                speaker_player_id: 1,
            },
            SidecarMsg::Bg3DialogueListenToggle {
                session_id: 7,
                npc_form_id: 0x0001_3483,
                npc_plugin_index: 0,
                player_id: 2,
                listening: true,
            },
            SidecarMsg::Equipment {
                player_id: 2,
                right_fid: 0x0001_2eb7,
                left_fid: 0x0001_2eb6,
                ammo_fid: 0x0001_397f,
                shout_fid: 0x0001_3e07,
                revision: 3,
                armor_fids: vec![0x0001_2e49, 0x0001_2e46],
            },
            SidecarMsg::CharacterAppearance {
                player_id: 2,
                race_fid: 0x0001_3746,
                female: true,
                weight: 45.0,
                height: 1.0,
                hair_fid: 0x0005_1618,
                eyes_fid: 0x0005_1509,
                hair_color: 0xff33_2211,
                skin_color: 0xffe0_c0a0,
                blob_version: 1,
                name: "Freya".into(),
                head_part_fids: vec![0x0005_1618],
                tint_colors: vec![0x80ff_3344],
                facegen_morphs: vec![9, 8, 7],
            },
            SidecarMsg::AnimEvent {
                player_id: 2,
                event_id: 9,
                flags: 2,
                form_id: 0x0001_2eb7,
                tick: 90,
            },
            SidecarMsg::SpellCast {
                caster_id: 2,
                spell_fid: 0x0001_2fcd,
                hand: 1,
                phase: 2,
                target_pos: [1.5, -2.5, 3.5],
                target_id: 77,
                tick: 91,
            },
        ];
        for msg in s2c_cases {
            let f = msg.encode_frame().unwrap();
            let plen = u32::from_le_bytes(f[0..4].try_into().unwrap()) as usize;
            assert_eq!(plen, f.len() - CIPC_HDR_LEN);
            let dec = SidecarMsg::decode(f[4], &f[CIPC_HDR_LEN..]).unwrap();
            assert_eq!(dec, msg);
            let mut trailing = f[CIPC_HDR_LEN..].to_vec();
            trailing.push(0);
            assert!(SidecarMsg::decode(f[4], &trailing).is_err());
        }
    }

    #[test]
    fn sanitizes_control_chars_and_truncates_utf8_safely() {
        let s = sanitize_ipc_str("hi\x00\n\x7fworld", 24);
        assert_eq!(s, "hi   world");
        let trunc = sanitize_ipc_str("äöüäöüäöüäöüäöü", 7);
        assert!(trunc.len() <= 7);
        assert!(std::str::from_utf8(trunc.as_bytes()).is_ok());
    }

    proptest! {
        #[test]
        fn random_bytes_never_panic_decoders(kind in any::<u8>(), data in prop::collection::vec(any::<u8>(), 0..256)) {
            let _ = ClientMsg::decode(kind, &data);
            let _ = SidecarMsg::decode(kind, &data);
        }
    }
}
