//! Offline binary Skyrim SE v12 `.ess` character transplant engine.
//!
//! Transplants a validated `coop_proto::pb::CharacterRecord` (`0x00000007` `NPC_` PlayerBase,
//! `0x00000014` `ACHR` PlayerRef, and header display metadata) into a target world `.ess`
//! snapshot while keeping 100% of the world's `PluginInfo`, `GlobalDataTable1/2/3` (quests,
//! globals, weather, calendar, Papyrus VM), non-player `ChangeForms`, and `VisitedWorldspace`
//! / `Unknown3Table` sections byte-for-byte intact.
//!
//! Key structural invariants maintained:
//! - Recomputes every `FileLocationTable` offset against the new `body_start` (because header
//!   `player_name` / `player_race_editor_id` string lengths may change) and new `ChangeForms` /
//!   `formIDArray` sizes.
//! - Structurally walks `0x00000007` (`NPC_`) and `0x00000014` (`ACHR` `initial_cell_ref`) to
//!   remap any `FormIdArrayIndex` (`0x00xxxxxx`) 3-byte `RefID`s from the source character's
//!   `source_form_id_map` into the target world's `formIDArray`, appending missing FormIDs when
//!   needed and shifting `unknown_table3_offset` cleanly.
//! - Recompresses with standard Skyrim SE raw LZ4 block compression (or preserves uncompressed
//!   mode if configured) and runs `parse_ess` on the final output bytes as a mandatory
//!   post-condition before returning.

use crate::character::extract_character_record;
use crate::error::EssError;
use crate::lz4;
use crate::parser::parse_ess;
use crate::reader::Cursor;
use crate::types::*;
use coop_proto::pb::{CharacterRecord, FormIdMapEntry};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, HashMap};

/// `NPC_` (`0x00000007`) change flag bits whose exact Skyrim SE v12 (form version 78) binary
/// layout is structurally modeled for exact `RefID` offset walking and remapping.
const CHANGE_ACTOR_BASE_DATA: u32 = 0x0000_0002;
const CHANGE_ACTOR_BASE_ATTRIBUTES: u32 = 0x0000_0004;
const CHANGE_ACTOR_BASE_AIDATA: u32 = 0x0000_0008;
const CHANGE_ACTOR_BASE_SPELLLIST: u32 = 0x0000_0010;
const CHANGE_ACTOR_BASE_FULLNAME: u32 = 0x0000_0020;
const CHANGE_ACTOR_BASE_FACTIONS: u32 = 0x0000_0040;
const CHANGE_ACTOR_BASE_AIPACKAGES: u32 = 0x0000_0100;
const CHANGE_NPC_CLASS: u32 = 0x0000_0400;
const CHANGE_NPC_FACE: u32 = 0x0000_0800;
const CHANGE_NPC_DEFAULT_OUTFIT: u32 = 0x0000_1000;
const CHANGE_NPC_SLEEP_OUTFIT: u32 = 0x0000_2000;
const CHANGE_NPC_GENDER: u32 = 0x0100_0000;
const CHANGE_NPC_RACE: u32 = 0x0200_0000;

const KNOWN_NPC_FLAGS: u32 = CHANGE_ACTOR_BASE_DATA
    | CHANGE_ACTOR_BASE_ATTRIBUTES
    | CHANGE_ACTOR_BASE_AIDATA
    | CHANGE_ACTOR_BASE_SPELLLIST
    | CHANGE_ACTOR_BASE_FULLNAME
    | CHANGE_ACTOR_BASE_FACTIONS
    | CHANGE_ACTOR_BASE_AIPACKAGES
    | CHANGE_NPC_CLASS
    | CHANGE_NPC_FACE
    | CHANGE_NPC_DEFAULT_OUTFIT
    | CHANGE_NPC_SLEEP_OUTFIT
    | CHANGE_NPC_GENDER
    | CHANGE_NPC_RACE;

/// `ACHR` (`0x00000014`) change flag bits for `initial_data` (`cell_ref + pos + rot` = 27 bytes).
const CHANGE_FORM_FLAGS: u32 = 0x0000_0001;
const CHANGE_REFR_MOVE: u32 = 0x0000_0002;
const ACHR_INITIAL_DATA_LEN: usize = 3 + 12 + 12; // 3B RefID + 3*f32 pos + 3*f32 rot

/// Options controlling `.ess` character transplantation.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TransplantOptions {
    /// Update `.ess` header metadata (`player_name`, `player_level`, `player_race_editor_id`,
    /// `player_sex`, `cur_exp`) from the transplanted `CharacterRecord`. Default: `true`.
    pub update_header_metadata: bool,
    /// Allow transplanting even when `character.plugin_compat_hash` differs from `world_ess`.
    /// Default: `false` (fail-closed).
    pub allow_compat_mismatch: bool,
    /// When `true`, preserve the world `.ess`'s 27-byte `ACHR` `initial_data` (`cell_ref`,
    /// position, rotation) in `0x00000014` so the transplanted character spawns at the world's
    /// location instead of their solo save's coordinates. Default: `false` (lossless `0x14`
    /// transplant).
    pub preserve_world_location: bool,
    /// Override output body compression (`None` preserves `world_ess`'s compression type).
    pub output_compression: Option<CompressionType>,
}

impl Default for TransplantOptions {
    fn default() -> Self {
        Self {
            update_header_metadata: true,
            allow_compat_mismatch: false,
            preserve_world_location: false,
            output_compression: None,
        }
    }
}

/// Machine-readable telemetry and audit summary of a completed `.ess` transplant.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct TransplantStats {
    pub world_sha256: String,
    pub output_sha256: String,
    pub output_size: usize,
    pub decompressed_body_size: usize,
    pub compression_type: String,
    pub header_updated: bool,
    pub world_location_preserved: bool,
    pub player_base_old_len: usize,
    pub player_base_new_len: usize,
    pub player_ref_old_len: usize,
    pub player_ref_new_len: usize,
    pub remapped_ref_ids: usize,
    pub appended_form_ids: Vec<u32>,
    pub form_id_array_count_before: u32,
    pub form_id_array_count_after: u32,
    pub warnings: Vec<String>,
}

/// Validated result of [`transplant_character_into_world_ess`].
#[derive(Debug, Clone)]
pub struct TransplantOutput {
    /// Final encoded Skyrim SE v12 `.ess` bytes (already verified by `parse_ess`).
    pub bytes: Vec<u8>,
    /// Post-condition parsed view of `bytes`.
    pub parsed: ParsedEss,
    /// Detailed transplant statistics and remapping audit.
    pub stats: TransplantStats,
}

/// Structurally locate the exact byte offsets of every 3-byte `RefID` inside a Skyrim SE v12
/// `NPC_` (`0x00000007`) ChangeForm payload.
///
/// Returns `Some(offsets)` ONLY when every flag bit in `change_flags` is modeled and the walk
/// terminates at exact `data.len()`. Returns `None` otherwise so callers never corrupt unknown
/// layouts.
pub fn locate_npc_ref_id_offsets(data: &[u8], change_flags: u32) -> Option<Vec<usize>> {
    if (change_flags & !KNOWN_NPC_FLAGS) != 0 {
        return None;
    }
    let mut cur = Cursor::new(data);
    let mut offsets = Vec::new();

    if (change_flags & CHANGE_ACTOR_BASE_DATA) != 0 {
        cur.skip(24, "npc.base_data").ok()?;
    }
    if (change_flags & CHANGE_ACTOR_BASE_ATTRIBUTES) != 0 {
        cur.skip(3, "npc.attributes").ok()?;
    }
    if (change_flags & CHANGE_ACTOR_BASE_AIDATA) != 0 {
        cur.skip(20, "npc.aidata").ok()?;
    }
    if (change_flags & CHANGE_ACTOR_BASE_SPELLLIST) != 0 {
        for _ in 0..3 {
            let cnt = cur.vsval("npc.spelllist.count").ok()? as usize;
            for _ in 0..cnt {
                offsets.push(cur.pos());
                cur.skip(3, "npc.spelllist.ref_id").ok()?;
            }
        }
    }
    // Verified directly against real Skyrim SE GOG 1.6.1179 saves (0x0860):
    // CHANGE_ACTOR_BASE_FACTIONS (0x40) precedes CHANGE_ACTOR_BASE_FULLNAME (0x20).
    if (change_flags & CHANGE_ACTOR_BASE_FACTIONS) != 0 {
        let cnt = cur.vsval("npc.factions.count").ok()? as usize;
        for _ in 0..cnt {
            offsets.push(cur.pos());
            cur.skip(3, "npc.factions.ref_id").ok()?;
            cur.skip(1, "npc.factions.rank").ok()?;
        }
    }
    if (change_flags & CHANGE_ACTOR_BASE_FULLNAME) != 0 {
        let len = cur.u16("npc.fullname.len").ok()? as usize;
        cur.skip(len, "npc.fullname.bytes").ok()?;
    }
    if (change_flags & CHANGE_ACTOR_BASE_AIPACKAGES) != 0 {
        let cnt = cur.vsval("npc.aipackages.count").ok()? as usize;
        for _ in 0..cnt {
            offsets.push(cur.pos());
            cur.skip(3, "npc.aipackages.ref_id").ok()?;
        }
    }
    if (change_flags & CHANGE_NPC_CLASS) != 0 {
        offsets.push(cur.pos());
        cur.skip(3, "npc.class").ok()?;
    }
    if (change_flags & CHANGE_NPC_FACE) != 0 {
        let present = cur.u8("npc.face.present").ok()?;
        if present != 0 {
            offsets.push(cur.pos());
            cur.skip(3, "npc.face.hair_color").ok()?;
            cur.skip(4, "npc.face.skin_color").ok()?;
            offsets.push(cur.pos());
            cur.skip(3, "npc.face.head_texture").ok()?;
            let hp_cnt = cur.vsval("npc.face.headpart_count").ok()? as usize;
            for _ in 0..hp_cnt {
                offsets.push(cur.pos());
                cur.skip(3, "npc.face.headpart").ok()?;
            }
            let has_morphs = cur.u8("npc.face.has_morphs").ok()?;
            if has_morphs != 0 {
                let morph_cnt = cur.u32("npc.face.morph_count").ok()? as usize;
                let morph_bytes = morph_cnt.checked_mul(4)?;
                cur.skip(morph_bytes, "npc.face.morphs").ok()?;
                let preset_cnt = cur.u32("npc.face.preset_count").ok()? as usize;
                let preset_bytes = preset_cnt.checked_mul(4)?;
                cur.skip(preset_bytes, "npc.face.presets").ok()?;
            }
        }
    }
    if (change_flags & CHANGE_NPC_DEFAULT_OUTFIT) != 0 {
        offsets.push(cur.pos());
        cur.skip(3, "npc.default_outfit").ok()?;
    }
    if (change_flags & CHANGE_NPC_SLEEP_OUTFIT) != 0 {
        offsets.push(cur.pos());
        cur.skip(3, "npc.sleep_outfit").ok()?;
    }
    if (change_flags & CHANGE_NPC_GENDER) != 0 {
        cur.skip(1, "npc.gender").ok()?;
    }
    if (change_flags & CHANGE_NPC_RACE) != 0 {
        offsets.push(cur.pos());
        cur.skip(3, "npc.race").ok()?;
        offsets.push(cur.pos());
        cur.skip(3, "npc.old_race").ok()?;
    }

    if cur.pos() != data.len() {
        return None;
    }
    Some(offsets)
}

/// Structurally rewrite `CHANGE_ACTOR_BASE_FULLNAME` (`0x00000020`) inside a Skyrim SE v12
/// `NPC_` (`0x00000007`) ChangeForm payload.
///
/// Returns `Some(updated_bytes)` only when `CHANGE_ACTOR_BASE_FULLNAME` is set, the prefix layout
/// is verified, and the full `NPC_` payload parses cleanly to exact `data.len()`.
pub fn rewrite_npc_fullname(data: &[u8], change_flags: u32, new_name: &str) -> Option<Vec<u8>> {
    if (change_flags & CHANGE_ACTOR_BASE_FULLNAME) == 0 {
        return None;
    }
    // First confirm the entire NPC_ payload matches our exact structural model.
    locate_npc_ref_id_offsets(data, change_flags)?;
    let name_bytes = new_name.as_bytes();
    let name_len = u16::try_from(name_bytes.len()).ok()?;

    let mut cur = Cursor::new(data);
    if (change_flags & CHANGE_ACTOR_BASE_DATA) != 0 {
        cur.skip(24, "npc.base_data").ok()?;
    }
    if (change_flags & CHANGE_ACTOR_BASE_ATTRIBUTES) != 0 {
        cur.skip(3, "npc.attributes").ok()?;
    }
    if (change_flags & CHANGE_ACTOR_BASE_AIDATA) != 0 {
        cur.skip(20, "npc.aidata").ok()?;
    }
    if (change_flags & CHANGE_ACTOR_BASE_SPELLLIST) != 0 {
        for _ in 0..3 {
            let cnt = cur.vsval("npc.spelllist.count").ok()? as usize;
            cur.skip(cnt.checked_mul(3)?, "npc.spelllist").ok()?;
        }
    }
    if (change_flags & CHANGE_ACTOR_BASE_FACTIONS) != 0 {
        let cnt = cur.vsval("npc.factions.count").ok()? as usize;
        cur.skip(cnt.checked_mul(4)?, "npc.factions").ok()?;
    }

    let name_start = cur.pos();
    let old_len = cur.u16("npc.fullname.len").ok()? as usize;
    cur.skip(old_len, "npc.fullname.bytes").ok()?;
    let name_end = cur.pos();

    let mut out = Vec::with_capacity(data.len() - (name_end - name_start) + 2 + name_bytes.len());
    out.extend_from_slice(&data[..name_start]);
    out.extend_from_slice(&name_len.to_le_bytes());
    out.extend_from_slice(name_bytes);
    out.extend_from_slice(&data[name_end..]);
    Some(out)
}

/// Collect the sparse `1-based formIDArray index -> 32-bit FormID` map referenced by a parsed
/// save's `0x00000007` (`NPC_`) and `0x00000014` (`ACHR` `initial_cell_ref`) ChangeForms.
pub fn collect_referenced_form_id_map(
    form_id_array: &[u32],
    player_base: Option<&ChangeFormRecord>,
    player_ref: Option<&ChangeFormRecord>,
) -> Vec<FormIdMapEntry> {
    let mut entries = BTreeMap::<u32, u32>::new();

    let mut record_ref = |raw: [u8; 3]| {
        let rid = RefId::from_raw(raw);
        if rid.kind == RefIdKind::FormIdArrayIndex && rid.value > 0 {
            if let Some(&fid) = form_id_array.get((rid.value - 1) as usize) {
                entries.insert(rid.value, fid);
            }
        }
    };

    if let Some(base) = player_base {
        if let Some(offsets) = locate_npc_ref_id_offsets(&base.data, base.change_flags) {
            for off in offsets {
                record_ref([base.data[off], base.data[off + 1], base.data[off + 2]]);
            }
        }
    }

    if let Some(pref) = player_ref {
        if has_achr_initial_data(pref.change_flags, pref.data.len()) {
            record_ref([pref.data[0], pref.data[1], pref.data[2]]);
        }
    }

    entries
        .into_iter()
        .map(|(index, form_id)| FormIdMapEntry { index, form_id })
        .collect()
}

fn has_achr_initial_data(change_flags: u32, payload_len: usize) -> bool {
    (change_flags & CHANGE_FORM_FLAGS) == 0
        && (change_flags & CHANGE_REFR_MOVE) != 0
        && payload_len >= ACHR_INITIAL_DATA_LEN
}

/// Convenience wrapper: extract `CharacterRecord` from `char_ess` and transplant it into
/// `world_ess` in one call.
pub fn transplant_ess_into_world_ess(
    world_ess: &[u8],
    char_ess: &[u8],
    opts: &TransplantOptions,
) -> Result<TransplantOutput, EssError> {
    let parsed_char = parse_ess(char_ess)?;
    let rec = extract_character_record(&parsed_char)?;
    transplant_character_into_world_ess(world_ess, &rec, opts)
}

/// Transplant a validated `CharacterRecord` into a Skyrim SE v12 world `.ess` snapshot.
pub fn transplant_character_into_world_ess(
    world_ess: &[u8],
    character: &CharacterRecord,
    opts: &TransplantOptions,
) -> Result<TransplantOutput, EssError> {
    // 1. Validate world .ess strictly.
    let world = parse_ess(world_ess)?;
    let world_base_cf = world
        .player_base_changeform
        .as_ref()
        .ok_or(EssError::MissingPlayerCharacter("0x00000007 NPC_"))?;
    let world_ref_cf = world
        .player_ref_changeform
        .as_ref()
        .ok_or(EssError::MissingPlayerCharacter("0x00000014 ACHR"))?;

    // 2. Validate CharacterRecord strictly.
    coop_proto::validate::character_record(character)
        .map_err(|e| EssError::CharacterRecordInvalid(e.to_string()))?;
    if character.player_base_changeform.is_empty() {
        return Err(EssError::MissingPlayerCharacter(
            "CharacterRecord.player_base_changeform (0x00000007)",
        ));
    }
    if character.player_ref_changeform.is_empty() {
        return Err(EssError::MissingPlayerCharacter(
            "CharacterRecord.player_ref_changeform (0x00000014)",
        ));
    }

    if !character.plugin_compat_hash.is_empty()
        && character.plugin_compat_hash.as_slice() != world.plugin_compat_hash.as_slice()
        && !opts.allow_compat_mismatch
    {
        return Err(EssError::CompatHashMismatch {
            world: hex::encode(world.plugin_compat_hash),
            character: hex::encode(&character.plugin_compat_hash),
        });
    }

    let out_compression = opts
        .output_compression
        .unwrap_or(world.header.compression_type);
    if !matches!(
        out_compression,
        CompressionType::None | CompressionType::Lz4
    ) {
        return Err(EssError::UnsupportedCompression(out_compression.as_u16()));
    }

    // 3. Decompress the world body and slice exact structural regions.
    let orig_body_start = world
        .header
        .screenshot_offset
        .checked_add(world.header.screenshot_bytes)
        .ok_or(EssError::ScreenshotOverflow {
            width: world.header.shot_width,
            height: world.header.shot_height,
        })?;
    let orig_body = extract_world_body(world_ess, &world.header, orig_body_start)?;

    let mut bcur = Cursor::new(&orig_body);
    let _form_version = bcur.u8("transplant.form_version")?;
    let plugin_info_size = bcur.u32("transplant.plugin_info_size")? as usize;
    bcur.skip(plugin_info_size, "transplant.plugin_info")?;
    let flt_off = bcur.pos();
    let flt_end = flt_off
        .checked_add(100)
        .ok_or(EssError::InvalidFileLocationTable("flt end overflow"))?;
    if flt_end > orig_body.len() {
        return Err(EssError::InvalidFileLocationTable("flt out of bounds"));
    }

    let flt = &world.file_location_table;
    let to_rel = |file_off: u32, label: &'static str| -> Result<usize, EssError> {
        let rel = (file_off as usize)
            .checked_sub(orig_body_start)
            .ok_or(EssError::InvalidFileLocationTable(label))?;
        if rel > orig_body.len() {
            return Err(EssError::InvalidFileLocationTable(label));
        }
        Ok(rel)
    };

    let gdt1_off = to_rel(flt.global_data_table1_offset, "global_data_table1_offset")?;
    let gdt2_off = to_rel(flt.global_data_table2_offset, "global_data_table2_offset")?;
    let cf_off = to_rel(flt.change_forms_offset, "change_forms_offset")?;
    let gdt3_off = to_rel(flt.global_data_table3_offset, "global_data_table3_offset")?;
    let fid_off = to_rel(flt.form_id_array_count_offset, "form_id_array_count_offset")?;
    let unk3_off = to_rel(flt.unknown_table3_offset, "unknown_table3_offset")?;

    let fid_bytes = (world.form_id_array.len())
        .checked_mul(4)
        .ok_or(EssError::InvalidFileLocationTable("form_id_array overflow"))?;
    let orig_after_fids = fid_off
        .checked_add(4)
        .and_then(|v| v.checked_add(fid_bytes))
        .ok_or(EssError::InvalidFileLocationTable("after_fids overflow"))?;
    if orig_after_fids > orig_body.len() {
        return Err(EssError::InvalidFileLocationTable(
            "form_id_array exceeds body length",
        ));
    }
    let unk3_delta_from_after_fids = unk3_off
        .checked_sub(orig_after_fids)
        .ok_or(EssError::InvalidFileLocationTable(
            "unknown_table3_offset precedes end of form_id_array",
        ))?;

    let prefix_raw = &orig_body[..flt_off];
    let flt_unused_raw = &orig_body[flt_off + 40..flt_end];
    let between_flt_and_gdt1 = &orig_body[flt_end..gdt1_off];
    let gdt1_raw = &orig_body[gdt1_off..gdt2_off];
    let gdt2_raw = &orig_body[gdt2_off..cf_off];
    let cfs_raw = &orig_body[cf_off..gdt3_off];
    let gdt3_raw = &orig_body[gdt3_off..fid_off];
    let post_fids_tail = &orig_body[orig_after_fids..];

    // 4. Prepare formIDArray remapping structures and candidate payloads.
    let mut world_fids = world.form_id_array.clone();
    let form_id_array_count_before = world_fids.len() as u32;
    let mut world_fid_to_index: HashMap<u32, u32> = HashMap::with_capacity(world_fids.len());
    for (i, &fid) in world_fids.iter().enumerate() {
        // Keep the first occurrence if duplicates exist, matching Skyrim's lookup behavior.
        world_fid_to_index.entry(fid).or_insert((i + 1) as u32);
    }

    let mut src_idx_to_fid: HashMap<u32, u32> =
        HashMap::with_capacity(character.source_form_id_map.len());
    for e in &character.source_form_id_map {
        src_idx_to_fid.insert(e.index, e.form_id);
    }

    let mut remapped_ref_ids = 0usize;
    let mut appended_form_ids = Vec::new();
    let mut warnings = Vec::new();

    let mut remap_ref_at = |buf: &mut [u8], off: usize, context: &str| -> Result<(), EssError> {
        let raw = [buf[off], buf[off + 1], buf[off + 2]];
        let rid = RefId::from_raw(raw);
        if rid.kind != RefIdKind::FormIdArrayIndex || rid.value == 0 {
            return Ok(());
        }
        if let Some(&full_fid) = src_idx_to_fid.get(&rid.value) {
            let target_idx = if let Some(&existing_idx) = world_fid_to_index.get(&full_fid) {
                existing_idx
            } else {
                let new_idx = u32::try_from(world_fids.len() + 1).map_err(|_| {
                    EssError::TransplantError("formIDArray index overflowed u32".into())
                })?;
                if new_idx > 0x003F_FFFF {
                    return Err(EssError::TransplantError(format!(
                        "formIDArray exceeded 22-bit RefID limit ({new_idx})"
                    )));
                }
                world_fids.push(full_fid);
                world_fid_to_index.insert(full_fid, new_idx);
                appended_form_ids.push(full_fid);
                new_idx
            };
            if target_idx != rid.value {
                let encoded = RefId::form_id_array_index(target_idx).ok_or_else(|| {
                    EssError::TransplantError(format!(
                        "failed to encode formIDArray RefID index {target_idx}"
                    ))
                })?;
                buf[off..off + 3].copy_from_slice(&encoded);
                remapped_ref_ids += 1;
            }
        } else if (rid.value as usize) > world_fids.len() {
            warnings.push(format!(
                "{context}: unmapped FormIdArrayIndex {:#x} exceeds world formIDArray len {}",
                rid.value,
                world_fids.len()
            ));
        }
        Ok(())
    };

    // Prepare 0x00000007 (PlayerBase NPC_) payload & structurally remap any indexed RefIDs.
    let mut new_base_data = character.player_base_changeform.clone();
    let new_base_flags = character.player_base_change_flags;
    let mut base_layout_warning = None;
    if let Some(offsets) = locate_npc_ref_id_offsets(&new_base_data, new_base_flags) {
        for off in offsets {
            remap_ref_at(&mut new_base_data, off, "0x00000007 NPC_")?;
        }
    } else if !character.source_form_id_map.is_empty() {
        base_layout_warning = Some(format!(
            "0x00000007 NPC_ layout (flags={new_base_flags:#010x}, len={}) not structurally walked; copied verbatim",
            new_base_data.len()
        ));
    }

    // Prepare 0x00000014 (PlayerRef ACHR) payload.
    let mut new_ref_data = character.player_ref_changeform.clone();
    let new_ref_flags = character.player_ref_change_flags;
    let mut world_location_preserved = false;
    if opts.preserve_world_location
        && has_achr_initial_data(world_ref_cf.change_flags, world_ref_cf.data.len())
        && has_achr_initial_data(new_ref_flags, new_ref_data.len())
    {
        new_ref_data[..ACHR_INITIAL_DATA_LEN]
            .copy_from_slice(&world_ref_cf.data[..ACHR_INITIAL_DATA_LEN]);
        world_location_preserved = true;
    } else if has_achr_initial_data(new_ref_flags, new_ref_data.len()) {
        remap_ref_at(&mut new_ref_data, 0, "0x00000014 ACHR.initial_cell_ref")?;
    }
    drop(remap_ref_at);
    if let Some(w) = base_layout_warning {
        warnings.push(w);
    }

    // 5. Rewrite ChangeForms stream: replace ONLY 0x00000007 and 0x00000014; copy every other
    //    ChangeForm byte-for-byte verbatim.
    let mut new_cfs = Vec::with_capacity(
        cfs_raw
            .len()
            .saturating_add(new_ref_data.len())
            .saturating_add(new_base_data.len()),
    );
    let mut ccur = Cursor::new(cfs_raw);
    let mut replaced_base = false;
    let mut replaced_ref = false;

    for idx in 0..(flt.change_form_count as usize) {
        let cf_start = ccur.pos();
        let ref_id = ccur.ref_id("transplant.cf.ref_id")?;
        let _change_flags = ccur.u32("transplant.cf.change_flags")?;
        let type_byte = ccur.u8("transplant.cf.type_byte")?;
        let form_type = type_byte & 0x3F;
        let size_code = type_byte >> 6;
        let version = ccur.u8("transplant.cf.version")?;
        let (stored_len, _uncompressed_len) = match size_code {
            0 => (
                ccur.u8("transplant.cf.len1_u8")? as u32,
                ccur.u8("transplant.cf.len2_u8")? as u32,
            ),
            1 => (
                ccur.u16("transplant.cf.len1_u16")? as u32,
                ccur.u16("transplant.cf.len2_u16")? as u32,
            ),
            2 => (
                ccur.u32("transplant.cf.len1_u32")?,
                ccur.u32("transplant.cf.len2_u32")?,
            ),
            _ => {
                return Err(EssError::InvalidChangeForm {
                    index: idx,
                    reason: "invalid length size_code (3)",
                });
            }
        };
        ccur.skip(stored_len as usize, "transplant.cf.data")?;
        let cf_end = ccur.pos();

        if !replaced_base && idx == world_base_cf.index {
            write_uncompressed_changeform(
                &mut new_cfs,
                ref_id.raw,
                new_base_flags,
                if form_type == CHANGE_FORM_TYPE_NPC {
                    form_type
                } else {
                    CHANGE_FORM_TYPE_NPC
                },
                version,
                &new_base_data,
            )?;
            replaced_base = true;
        } else if !replaced_ref && idx == world_ref_cf.index {
            write_uncompressed_changeform(
                &mut new_cfs,
                ref_id.raw,
                new_ref_flags,
                if form_type == CHANGE_FORM_TYPE_ACHR {
                    form_type
                } else {
                    CHANGE_FORM_TYPE_ACHR
                },
                version,
                &new_ref_data,
            )?;
            replaced_ref = true;
        } else {
            new_cfs.extend_from_slice(&cfs_raw[cf_start..cf_end]);
        }
    }

    if ccur.pos() != cfs_raw.len() {
        return Err(EssError::InvalidFileLocationTable(
            "change_forms stream length mismatch during transplant",
        ));
    }
    if !replaced_base {
        return Err(EssError::MissingPlayerCharacter("0x00000007 NPC_"));
    }
    if !replaced_ref {
        return Err(EssError::MissingPlayerCharacter("0x00000014 ACHR"));
    }

    // 6. Build updated header.
    let mut new_hdr = world.header.clone();
    new_hdr.compression_type = out_compression;
    if opts.update_header_metadata {
        if !character.name.is_empty() {
            new_hdr.player_name = character.name.clone();
        }
        new_hdr.player_level = character.level;
        if !character.race_editor_id.is_empty() {
            new_hdr.player_race_editor_id = character.race_editor_id.clone();
        }
        if let Some(app) = &character.app {
            new_hdr.player_sex = if app.female { 1 } else { 0 };
        }
        if character.xp.is_finite() {
            new_hdr.cur_exp = character.xp;
        }
    }

    let hdr_bytes = encode_header(&new_hdr)?;
    let screenshot_slice = &world_ess
        [world.header.screenshot_offset..world.header.screenshot_offset + world.header.screenshot_bytes];
    let new_body_start = ESS_MAGIC
        .len()
        .checked_add(4)
        .and_then(|v| v.checked_add(hdr_bytes.len()))
        .and_then(|v| v.checked_add(screenshot_slice.len()))
        .ok_or_else(|| EssError::TransplantError("new body_start overflow".into()))?;

    // 7. Recompute ALL FileLocationTable offsets cleanly.
    let new_gdt1_rel = flt_end + between_flt_and_gdt1.len();
    let new_gdt2_rel = new_gdt1_rel + gdt1_raw.len();
    let new_cf_rel = new_gdt2_rel + gdt2_raw.len();
    let new_gdt3_rel = new_cf_rel + new_cfs.len();
    let new_fid_rel = new_gdt3_rel + gdt3_raw.len();
    let new_after_fids_rel = new_fid_rel
        .checked_add(4)
        .and_then(|v| v.checked_add(world_fids.len().checked_mul(4)?))
        .ok_or_else(|| EssError::TransplantError("new formIDArray end overflow".into()))?;
    let new_unk3_rel = new_after_fids_rel
        .checked_add(unk3_delta_from_after_fids)
        .ok_or_else(|| EssError::TransplantError("new unknown_table3_offset overflow".into()))?;

    let to_file_u32 = |rel: usize, label: &str| -> Result<u32, EssError> {
        let abs = new_body_start
            .checked_add(rel)
            .ok_or_else(|| EssError::TransplantError(format!("{label} overflow")))?;
        u32::try_from(abs).map_err(|_| {
            EssError::TransplantError(format!("{label} ({abs}) exceeds u32 FileLocationTable limit"))
        })
    };

    let new_flt_fields: [u32; 10] = [
        to_file_u32(new_fid_rel, "form_id_array_count_offset")?,
        to_file_u32(new_unk3_rel, "unknown_table3_offset")?,
        to_file_u32(new_gdt1_rel, "global_data_table1_offset")?,
        to_file_u32(new_gdt2_rel, "global_data_table2_offset")?,
        to_file_u32(new_cf_rel, "change_forms_offset")?,
        to_file_u32(new_gdt3_rel, "global_data_table3_offset")?,
        flt.global_data_table1_count,
        flt.global_data_table2_count,
        flt.global_data_table3_count,
        flt.change_form_count,
    ];

    // 8. Assemble new decompressed body.
    let total_body_len = new_after_fids_rel
        .checked_add(post_fids_tail.len())
        .ok_or_else(|| EssError::TransplantError("new body length overflow".into()))?;
    if total_body_len > MAX_SAVE_BYTES {
        return Err(EssError::DecompressedSizeLimit {
            declared: total_body_len,
            limit: MAX_SAVE_BYTES,
        });
    }

    let mut new_body = Vec::with_capacity(total_body_len);
    new_body.extend_from_slice(prefix_raw);
    for f in new_flt_fields {
        new_body.extend_from_slice(&f.to_le_bytes());
    }
    new_body.extend_from_slice(flt_unused_raw);
    new_body.extend_from_slice(between_flt_and_gdt1);
    new_body.extend_from_slice(gdt1_raw);
    new_body.extend_from_slice(gdt2_raw);
    new_body.extend_from_slice(&new_cfs);
    new_body.extend_from_slice(gdt3_raw);
    let new_fid_count = u32::try_from(world_fids.len())
        .map_err(|_| EssError::TransplantError("formIDArray count overflow".into()))?;
    new_body.extend_from_slice(&new_fid_count.to_le_bytes());
    for fid in &world_fids {
        new_body.extend_from_slice(&fid.to_le_bytes());
    }
    new_body.extend_from_slice(post_fids_tail);
    debug_assert_eq!(new_body.len(), total_body_len);

    // 9. Assemble final .ess file bytes (with LZ4 block compression or raw body).
    let mut out_bytes = Vec::with_capacity(new_body_start + new_body.len() / 2);
    out_bytes.extend_from_slice(ESS_MAGIC);
    let hdr_len_u32 = u32::try_from(hdr_bytes.len())
        .map_err(|_| EssError::TransplantError("header_size overflow".into()))?;
    out_bytes.extend_from_slice(&hdr_len_u32.to_le_bytes());
    out_bytes.extend_from_slice(&hdr_bytes);
    out_bytes.extend_from_slice(screenshot_slice);

    match out_compression {
        CompressionType::None => out_bytes.extend_from_slice(&new_body),
        CompressionType::Lz4 => {
            let compressed = lz4::compress_block(&new_body);
            let ulen = u32::try_from(new_body.len())
                .map_err(|_| EssError::TransplantError("uncompressed_len overflow".into()))?;
            let clen = u32::try_from(compressed.len())
                .map_err(|_| EssError::TransplantError("compressed_len overflow".into()))?;
            out_bytes.extend_from_slice(&ulen.to_le_bytes());
            out_bytes.extend_from_slice(&clen.to_le_bytes());
            out_bytes.extend_from_slice(&compressed);
        }
        other => return Err(EssError::UnsupportedCompression(other.as_u16())),
    }

    // 10. Built-in strict post-condition verification with our own parser!
    let parsed = parse_ess(&out_bytes)?;
    if !parsed.exact_decompressed_size {
        return Err(EssError::TransplantError(
            "post-condition check failed: decompressed size mismatch".into(),
        ));
    }
    if parsed.plugin_compat_hash != world.plugin_compat_hash {
        return Err(EssError::TransplantError(
            "post-condition check failed: plugin_compat_hash drifted".into(),
        ));
    }
    if parsed.change_form_count != world.change_form_count {
        return Err(EssError::TransplantError(
            "post-condition check failed: change_form_count drifted".into(),
        ));
    }
    let out_base = parsed
        .player_base_changeform
        .as_ref()
        .ok_or_else(|| EssError::TransplantError("post-condition: missing 0x00000007".into()))?;
    let out_ref = parsed
        .player_ref_changeform
        .as_ref()
        .ok_or_else(|| EssError::TransplantError("post-condition: missing 0x00000014".into()))?;
    if out_base.data != new_base_data || out_base.change_flags != new_base_flags {
        return Err(EssError::TransplantError(
            "post-condition check failed: 0x00000007 payload/flags mismatch".into(),
        ));
    }
    if out_ref.data != new_ref_data || out_ref.change_flags != new_ref_flags {
        return Err(EssError::TransplantError(
            "post-condition check failed: 0x00000014 payload/flags mismatch".into(),
        ));
    }

    let output_sha256: [u8; 32] = Sha256::digest(&out_bytes).into();
    let stats = TransplantStats {
        world_sha256: hex::encode(world.file_sha256),
        output_sha256: hex::encode(output_sha256),
        output_size: out_bytes.len(),
        decompressed_body_size: new_body.len(),
        compression_type: out_compression.label().to_owned(),
        header_updated: opts.update_header_metadata,
        world_location_preserved,
        player_base_old_len: world_base_cf.data.len(),
        player_base_new_len: new_base_data.len(),
        player_ref_old_len: world_ref_cf.data.len(),
        player_ref_new_len: new_ref_data.len(),
        remapped_ref_ids,
        appended_form_ids,
        form_id_array_count_before,
        form_id_array_count_after: new_fid_count,
        warnings,
    };

    Ok(TransplantOutput {
        bytes: out_bytes,
        parsed,
        stats,
    })
}

fn extract_world_body(
    raw: &[u8],
    header: &EssHeader,
    body_start: usize,
) -> Result<Vec<u8>, EssError> {
    let mut cur = Cursor::new(raw);
    cur.seek(body_start, "transplant.body_start")?;
    match header.compression_type {
        CompressionType::None => {
            let rem = cur.remaining();
            if rem > MAX_SAVE_BYTES {
                return Err(EssError::DecompressedSizeLimit {
                    declared: rem,
                    limit: MAX_SAVE_BYTES,
                });
            }
            Ok(cur.bytes(rem, "transplant.raw_body")?.to_vec())
        }
        CompressionType::Lz4 => {
            let ulen = cur.u32("transplant.lz4_ulen")? as usize;
            let clen = cur.u32("transplant.lz4_clen")? as usize;
            if ulen > MAX_SAVE_BYTES {
                return Err(EssError::DecompressedSizeLimit {
                    declared: ulen,
                    limit: MAX_SAVE_BYTES,
                });
            }
            let comp = cur.bytes(clen, "transplant.lz4_payload")?;
            Ok(lz4::decompress_block(comp, ulen, MAX_SAVE_BYTES)?)
        }
        other => Err(EssError::UnsupportedCompression(other.as_u16())),
    }
}

fn push_wstring(out: &mut Vec<u8>, s: &str, context: &str) -> Result<(), EssError> {
    let bytes = s.as_bytes();
    let len = u16::try_from(bytes.len())
        .map_err(|_| EssError::TransplantError(format!("{context} exceeds u16 wstring limit")))?;
    out.extend_from_slice(&len.to_le_bytes());
    out.extend_from_slice(bytes);
    Ok(())
}

fn encode_header(h: &EssHeader) -> Result<Vec<u8>, EssError> {
    let mut out = Vec::with_capacity(128);
    out.extend_from_slice(&h.version.to_le_bytes());
    out.extend_from_slice(&h.save_number.to_le_bytes());
    push_wstring(&mut out, &h.player_name, "header.player_name")?;
    out.extend_from_slice(&h.player_level.to_le_bytes());
    push_wstring(&mut out, &h.player_location, "header.player_location")?;
    push_wstring(&mut out, &h.game_date, "header.game_date")?;
    push_wstring(
        &mut out,
        &h.player_race_editor_id,
        "header.player_race_editor_id",
    )?;
    out.extend_from_slice(&h.player_sex.to_le_bytes());
    out.extend_from_slice(&h.cur_exp.to_le_bytes());
    out.extend_from_slice(&h.lvl_up_exp.to_le_bytes());
    out.extend_from_slice(&h.filetime.to_le_bytes());
    out.extend_from_slice(&h.shot_width.to_le_bytes());
    out.extend_from_slice(&h.shot_height.to_le_bytes());
    out.extend_from_slice(&h.compression_type.as_u16().to_le_bytes());
    Ok(out)
}

fn write_uncompressed_changeform(
    out: &mut Vec<u8>,
    ref_id: [u8; 3],
    change_flags: u32,
    form_type: u8,
    version: u8,
    data: &[u8],
) -> Result<(), EssError> {
    let len = u32::try_from(data.len())
        .map_err(|_| EssError::TransplantError("changeform payload exceeds u32".into()))?;
    out.extend_from_slice(&ref_id);
    out.extend_from_slice(&change_flags.to_le_bytes());
    let sz_code: u8 = if len <= u8::MAX as u32 {
        0
    } else if len <= u16::MAX as u32 {
        1
    } else {
        2
    };
    out.push((sz_code << 6) | (form_type & 0x3F));
    out.push(version);
    match sz_code {
        0 => {
            out.push(len as u8);
            out.push(0u8);
        }
        1 => {
            out.extend_from_slice(&(len as u16).to_le_bytes());
            out.extend_from_slice(&0u16.to_le_bytes());
        }
        _ => {
            out.extend_from_slice(&len.to_le_bytes());
            out.extend_from_slice(&0u32.to_le_bytes());
        }
    }
    out.extend_from_slice(data);
    Ok(())
}
