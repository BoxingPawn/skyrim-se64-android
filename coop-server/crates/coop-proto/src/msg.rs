//! Typed messages carried in `Envelope.payload`, keyed by `Envelope.type`.

use crate::pb::{self, MsgType};
use prost::Message;

macro_rules! msgs {
    ($($var:ident => $ty:ident),* $(,)?) => {
        /// One decoded reliable message.
        #[derive(Clone, Debug, PartialEq)]
        pub enum Msg { $($var(pb::$ty)),* }

        impl Msg {
            pub fn msg_type(&self) -> MsgType {
                match self { $(Msg::$var(_) => MsgType::$var),* }
            }
            pub fn encode_payload(&self) -> Vec<u8> {
                match self { $(Msg::$var(m) => m.encode_to_vec()),* }
            }
            /// Decode a payload. Unknown types return `UnknownType` (callers decide
            /// whether to skip: forward-compatible clients skip, the server rejects).
            pub fn decode(ty: u32, payload: &[u8]) -> Result<Msg, MsgError> {
                let t = MsgType::try_from(ty as i32).map_err(|_| MsgError::UnknownType(ty))?;
                match t {
                    $(MsgType::$var => pb::$ty::decode(payload).map(Msg::$var).map_err(|e| MsgError::Decode(e.to_string())),)*
                    MsgType::MsgUnspecified => Err(MsgError::UnknownType(ty)),
                }
            }
        }
        $(impl From<pb::$ty> for Msg { fn from(m: pb::$ty) -> Msg { Msg::$var(m) } })*
    };
}

msgs! {
    Hello => Hello,
    Welcome => Welcome,
    Reject => Reject,
    WorldInfo => WorldInfo,
    PlayerJoined => PlayerJoined,
    PlayerLeft => PlayerLeft,
    JoinReady => JoinReady,
    Leave => Leave,
    Kick => Kick,
    Notice => Notice,
    AuthorityGrant => AuthorityGrant,
    AuthorityHandoverBegin => AuthorityHandoverBegin,
    AuthorityReleased => AuthorityReleased,
    AuthorityChanged => AuthorityChanged,
    SceneBusy => SceneBusy,
    SnapshotRequest => SnapshotRequest,
    SnapshotOffer => SnapshotOffer,
    SnapshotUploadBegin => SnapshotUploadBegin,
    SnapshotUploadAck => SnapshotUploadAck,
    SnapshotCommitted => SnapshotCommitted,
    SnapshotBad => SnapshotBad,
    DeltaTail => DeltaTail,
    LiveState => LiveState,
    BulkHeader => BulkHeader,
    CharacterUpload => CharacterUpload,
    CharacterDownload => CharacterDownload,
    CharacterStored => CharacterStored,
    CharacterRecord => CharacterRecord,
    Equipment => Equipment,
    SpellCast => SpellCast,
    CellChange => CellChange,
    CharacterAppearance => CharacterAppearance,
    HitRequest => HitRequest,
    HealthUpdate => HealthUpdate,
    Death => Death,
    PlayerHit => PlayerHit,
    PlayerDowned => PlayerDowned,
    ReviveStart => ReviveStart,
    ReviveCancel => ReviveCancel,
    ReviveDone => ReviveDone,
    PlayerOut => PlayerOut,
    PartyWipe => PartyWipe,
    ActivateRequest => ActivateRequest,
    ActivateResult => ActivateResult,
    ContainerOpenRequest => ContainerOpenRequest,
    ContainerLease => ContainerLease,
    ContainerDelta => ContainerDelta,
    ContainerClose => ContainerClose,
    PickupRequest => PickupRequest,
    PickupResult => PickupResult,
    DropItem => DropItem,
    QuestStage => QuestStage,
    QuestStageRequest => QuestStageRequest,
    QuestObjective => QuestObjective,
    GlobalVar => GlobalVar,
    RefState => RefState,
    QuestSnapshot => QuestSnapshot,
    WorldTime => WorldTime,
    DialogueLockRequest => DialogueLockRequest,
    DialogueLockGrant => DialogueLockGrant,
    DialogueLockRelease => DialogueLockRelease,
    DialogueTopic => DialogueTopic,
    Chat => Chat,
    Ping => Ping,
    RequestJoin => RequestJoin,
    ItemGrant => ItemGrant,
    ItemGrantAck => ItemGrantAck,
    LeashWarning => LeashWarning,
    LeashCleared => LeashCleared,
    JoinGroupOffer => JoinGroupOffer,
    DialogueSessionStart => DialogueSessionStart,
    DialogueLine => DialogueLine,
    DialogueChoices => DialogueChoices,
    DialogueVote => DialogueVote,
    DialogueChoicePicked => DialogueChoicePicked,
    DialogueListenToggle => DialogueListenToggle,
    DialogueSessionEnd => DialogueSessionEnd,
    AnimEvent => AnimEvent,
}

#[derive(Debug, thiserror::Error, PartialEq, Eq)]
pub enum MsgError {
    #[error("unknown message type {0}")]
    UnknownType(u32),
    #[error("payload decode: {0}")]
    Decode(String),
}

impl Msg {
    /// Build an envelope (seq/sender fields filled by the caller or server).
    pub fn to_envelope(&self, seq: u64) -> pb::Envelope {
        pb::Envelope {
            r#type: self.msg_type() as u32,
            seq,
            server_time_us: 0,
            payload: self.encode_payload(),
            ..Default::default()
        }
    }
    pub fn from_envelope(env: &pb::Envelope) -> Result<Msg, MsgError> {
        Msg::decode(env.r#type, &env.payload)
    }
}

/// Which reliable channel a message type belongs to.
pub fn channel_of(t: MsgType) -> ChannelKind {
    use MsgType::*;
    match t {
        Hello | Welcome | Reject | WorldInfo | PlayerJoined | PlayerLeft | JoinReady | Leave | Kick
        | Notice | AuthorityGrant | AuthorityHandoverBegin | AuthorityReleased | AuthorityChanged
        | SceneBusy | SnapshotRequest | SnapshotOffer | SnapshotUploadBegin | SnapshotUploadAck
        | SnapshotCommitted | SnapshotBad | CharacterDownload | CharacterStored | RequestJoin
        | MsgUnspecified => ChannelKind::Control,
        Chat | Ping => ChannelKind::Chat,
        BulkHeader | CharacterUpload | CharacterRecord => ChannelKind::Bulk,
        _ => ChannelKind::World,
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ChannelKind {
    Control,
    World,
    Chat,
    Bulk,
}
