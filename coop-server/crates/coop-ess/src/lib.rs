//! `coop-ess`: Pure-Rust, panic-free Skyrim SE v12 `.ess` save parser, integrity validator,
//! save comparator, and `coop_proto::pb::CharacterRecord` extractor.

pub mod character;
pub mod compat;
pub mod error;
pub mod fixture;
pub mod lz4;
pub mod parser;
pub mod reader;
pub mod report;
pub mod transplant;
pub mod types;

pub use character::{extract_character_record, race_editor_id_to_form_ref, MAX_ENCODED_CHARACTER_BYTES};
pub use compat::{plugin_order_compat_hash, world_compat_hash_with_exe};
pub use error::{EssError, Lz4Error};
pub use parser::{parse_ess, parse_ess_with_limits, parse_header_only};
pub use report::{build_report, diff_ess, is_sleeping_giant_inn_location, EssDiff, EssReport};
pub use transplant::{
    collect_referenced_form_id_map, locate_npc_ref_id_offsets, rewrite_npc_fullname,
    transplant_character_into_world_ess, transplant_ess_into_world_ess, TransplantOptions,
    TransplantOutput, TransplantStats,
};
pub use types::*;
