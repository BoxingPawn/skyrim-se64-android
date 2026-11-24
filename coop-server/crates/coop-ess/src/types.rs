//! Data model for parsed Skyrim SE v12 `.ess` saves.

use serde::{Deserialize, Serialize};

/// 13-byte ASCII file magic at offset 0 of every Skyrim `.ess` save.
pub const ESS_MAGIC: &[u8; 13] = b"TESV_SAVEGAME";

/// Skyrim Special Edition / Anniversary Edition `.ess` save header version.
pub const SE_SAVE_VERSION: u32 = 12;

/// Skyrim SE 1.5+ / 1.6+ form version (supports ESL light plugins).
pub const SE_FORM_VERSION_ESL: u8 = 78;

/// Canonical Skyrim.esm FormID of `PlayerCharacter` (`ACHR`).
pub const PLAYER_REF_FORM_ID: u32 = 0x0000_0014;

/// Canonical Skyrim.esm FormID of base `Player` (`NPC_`).
pub const PLAYER_BASE_FORM_ID: u32 = 0x0000_0007;

/// Canonical Skyrim.esm interior cell FormID of `RiverwoodSleepingGiantInn`.
pub const SLEEPING_GIANT_INN_CELL_FORM_ID: u32 = 0x0001_33C6;

/// Canonical Skyrim.esm GlobalVariable FormIDs for in-game time.
pub const GLOBAL_GAME_HOUR_FORM_ID: u32 = 0x0000_0038;
pub const GLOBAL_GAME_DAYS_PASSED_FORM_ID: u32 = 0x0000_0039;
pub const GLOBAL_TIME_SCALE_FORM_ID: u32 = 0x0000_003A;

/// ChangeForm type code for `ACHR` (Actor reference).
pub const CHANGE_FORM_TYPE_ACHR: u8 = 1;
/// ChangeForm type code for `NPC_` (Actor base).
pub const CHANGE_FORM_TYPE_NPC: u8 = 9;

/// Soft warning threshold (64 MiB) for raw or decompressed save size.
pub const WARN_SAVE_BYTES: usize = 64 * 1024 * 1024;
/// Hard safety limit (128 MiB) for raw or decompressed save size.
pub const MAX_SAVE_BYTES: usize = 128 * 1024 * 1024;

/// Body compression mode declared in the SE v12 header.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum CompressionType {
    None,
    Zlib,
    Lz4,
    Unknown(u16),
}

impl CompressionType {
    pub fn from_u16(v: u16) -> Self {
        match v {
            0 => Self::None,
            1 => Self::Zlib,
            2 => Self::Lz4,
            other => Self::Unknown(other),
        }
    }

    pub fn as_u16(self) -> u16 {
        match self {
            Self::None => 0,
            Self::Zlib => 1,
            Self::Lz4 => 2,
            Self::Unknown(v) => v,
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::None => "none",
            Self::Zlib => "zlib",
            Self::Lz4 => "lz4",
            Self::Unknown(_) => "unknown",
        }
    }
}

/// Parsed `TESV_SAVEGAME` v12 file header.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct EssHeader {
    pub header_size: u32,
    pub version: u32,
    pub save_number: u32,
    pub player_name: String,
    pub player_level: u32,
    pub player_location: String,
    pub game_date: String,
    pub player_race_editor_id: String,
    pub player_sex: u16,
    pub cur_exp: f32,
    pub lvl_up_exp: f32,
    pub filetime: u64,
    pub shot_width: u32,
    pub shot_height: u32,
    pub compression_type: CompressionType,
    pub screenshot_offset: usize,
    pub screenshot_bytes: usize,
}

impl EssHeader {
    pub fn sex_label(&self) -> &'static str {
        match self.player_sex {
            0 => "male",
            1 => "female",
            _ => "other",
        }
    }
}

/// Active plugin list parsed from the decompressed body.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct PluginInfo {
    pub form_version: u8,
    pub plugins: Vec<String>,
    pub light_plugins: Vec<String>,
}

/// Skyrim SE `FileLocationTable` (all offsets are stored as `offset_base + body_offset`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct FileLocationTable {
    /// Byte offset of the body start in the raw file (`17 + header_size + screenshot_bytes`).
    pub offset_base: usize,
    pub form_id_array_count_offset: u32,
    pub unknown_table3_offset: u32,
    pub global_data_table1_offset: u32,
    pub global_data_table2_offset: u32,
    pub change_forms_offset: u32,
    pub global_data_table3_offset: u32,
    pub global_data_table1_count: u32,
    pub global_data_table2_count: u32,
    pub global_data_table3_count: u32,
    pub change_form_count: u32,
}

/// 3-byte Skyrim save `RefID` kind (top 2 bits of byte 0).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum RefIdKind {
    FormIdArrayIndex,
    Default,
    Created,
    Reserved,
}

/// 3-byte Skyrim save `RefID`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub struct RefId {
    pub raw: [u8; 3],
    pub kind: RefIdKind,
    pub value: u32,
}

impl RefId {
    /// Resolve this 3-byte `RefID` to a full 32-bit FormID using `form_id_array`.
    pub fn resolve(&self, form_id_array: &[u32]) -> Option<u32> {
        match self.kind {
            RefIdKind::Default => Some(self.value),
            RefIdKind::Created => Some(0xFF00_0000 | self.value),
            RefIdKind::FormIdArrayIndex => {
                if self.value == 0 {
                    Some(0)
                } else {
                    form_id_array.get((self.value - 1) as usize).copied()
                }
            }
            RefIdKind::Reserved => None,
        }
    }

    /// Encode a default (`Skyrim.esm`, `0x00xxxxxx`) 22-bit FormID into a 3-byte `RefID`.
    pub fn default_form(form_id: u32) -> [u8; 3] {
        let v = form_id & 0x003F_FFFF;
        [
            0x40 | ((v >> 16) as u8 & 0x3F),
            ((v >> 8) & 0xFF) as u8,
            (v & 0xFF) as u8,
        ]
    }

    /// Encode a 1-based `formIDArray` index (`0..=0x003F_FFFF`) into a 3-byte `RefID`.
    pub fn form_id_array_index(index: u32) -> Option<[u8; 3]> {
        if index > 0x003F_FFFF {
            return None;
        }
        Some([
            ((index >> 16) & 0x3F) as u8,
            ((index >> 8) & 0xFF) as u8,
            (index & 0xFF) as u8,
        ])
    }

    /// Decode a 3-byte `RefID` directly from raw bytes.
    pub fn from_raw(b: [u8; 3]) -> Self {
        let kind = match b[0] >> 6 {
            0 => RefIdKind::FormIdArrayIndex,
            1 => RefIdKind::Default,
            2 => RefIdKind::Created,
            _ => RefIdKind::Reserved,
        };
        let value = (((b[0] & 0x3F) as u32) << 16) | ((b[1] as u32) << 8) | (b[2] as u32);
        Self {
            raw: b,
            kind,
            value,
        }
    }
}

/// Convert a full 32-bit Skyrim FormID into a `coop_proto::pb::FormRef`.
pub fn form_id_to_form_ref(full_id: u32) -> coop_proto::pb::FormRef {
    coop_proto::pb::FormRef {
        form_id: full_id & 0x00FF_FFFF,
        plugin_index: full_id >> 24,
    }
}

/// Metadata summary of a single `GlobalDataTable` block.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct GlobalDataEntry {
    pub data_type: u32,
    pub length: u32,
}

/// Parsed `GlobalDataTable1` Type 1 (`PlayerLocation`).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct PlayerLocation {
    pub next_object_id: u32,
    pub world_space_1: RefId,
    pub world_space_1_form_id: Option<u32>,
    pub coor_x: i32,
    pub coor_y: i32,
    pub world_space_2: RefId,
    pub world_space_2_form_id: Option<u32>,
    pub pos: [f32; 3],
    pub unknown_tail: Option<u8>,
}

/// Parsed `ChangeForm` entry (captured in full for player `0x14`/`0x07` records).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ChangeFormRecord {
    pub index: usize,
    pub ref_id: RefId,
    pub resolved_form_id: Option<u32>,
    pub change_flags: u32,
    pub form_type: u8,
    pub version: u8,
    /// Stored byte length in the save (`length1`).
    pub stored_len: u32,
    /// Uncompressed length (`length2`); `0` indicates `data` is stored uncompressed.
    pub uncompressed_len: u32,
    /// `true` iff `length2 != 0` (payload is zlib-compressed).
    pub is_compressed: bool,
    /// SHA-256 of the raw stored payload bytes.
    pub data_sha256: [u8; 32],
    /// Raw stored payload bytes.
    #[serde(skip_serializing)]
    pub data: Vec<u8>,
}

/// Complete parsed representation of a Skyrim SE v12 `.ess` save.
#[derive(Debug, Clone, PartialEq)]
pub struct ParsedEss {
    pub file_size: usize,
    pub file_sha256: [u8; 32],
    pub header: EssHeader,
    pub compressed_body_size: Option<usize>,
    pub decompressed_body_size: usize,
    pub exact_decompressed_size: bool,
    pub plugin_info: PluginInfo,
    pub plugin_compat_hash: [u8; 32],
    pub file_location_table: FileLocationTable,
    pub global_data_table1: Vec<GlobalDataEntry>,
    pub global_data_table2: Vec<GlobalDataEntry>,
    pub global_data_table3: Vec<GlobalDataEntry>,
    pub player_location: Option<PlayerLocation>,
    pub global_vars_count: usize,
    pub game_hour: Option<f32>,
    pub game_days_passed: Option<f32>,
    pub time_scale: Option<f32>,
    pub change_form_count: u32,
    pub form_id_array_count: u32,
    pub form_id_array: Vec<u32>,
    pub player_ref_changeform: Option<ChangeFormRecord>,
    pub player_base_changeform: Option<ChangeFormRecord>,
}
