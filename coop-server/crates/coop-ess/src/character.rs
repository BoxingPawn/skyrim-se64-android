//! Build and validate a `coop_proto::pb::CharacterRecord` from a parsed Skyrim SE v12 `.ess` save.

use crate::error::EssError;
use crate::transplant::collect_referenced_form_id_map;
use crate::types::{form_id_to_form_ref, ParsedEss, PLAYER_BASE_FORM_ID, PLAYER_REF_FORM_ID};
use coop_proto::pb::{CharacterAppearance, CharacterRecord, FormRef, Vec3};
use coop_proto::validate::{
    self, MAX_COORD, MAX_NAME, MAX_PLAYER_BASE_CHANGEFORM, MAX_PLAYER_REF_CHANGEFORM,
    MAX_SHORT_TEXT,
};
use prost::Message;

/// Maximum serialized protobuf size accepted by `coop-server` (`1 MiB`).
pub const MAX_ENCODED_CHARACTER_BYTES: usize = 1024 * 1024;

/// Map vanilla Skyrim playable race EditorIDs to their canonical `Skyrim.esm` FormRef.
pub fn race_editor_id_to_form_ref(editor_id: &str) -> Option<FormRef> {
    let fid = match editor_id {
        "ArgonianRace" => 0x0001_3740,
        "BretonRace" => 0x0001_3741,
        "DarkElfRace" => 0x0001_3742,
        "HighElfRace" => 0x0001_3743,
        "ImperialRace" => 0x0001_3744,
        "KhajiitRace" => 0x0001_3745,
        "NordRace" => 0x0001_3746,
        "OrcRace" => 0x0001_3747,
        "RedguardRace" => 0x0001_3748,
        "WoodElfRace" => 0x0001_3749,
        "ArgonianRaceVampire" => 0x0008_883A,
        "BretonRaceVampire" => 0x0008_883C,
        "DarkElfRaceVampire" => 0x0008_883D,
        "HighElfRaceVampire" => 0x0008_8840,
        "ImperialRaceVampire" => 0x0008_8844,
        "KhajiitRaceVampire" => 0x0008_8845,
        "NordRaceVampire" => 0x0008_8794,
        "OrcRaceVampire" => 0x000A_82B9,
        "RedguardRaceVampire" => 0x0008_8846,
        "WoodElfRaceVampire" => 0x0008_8884,
        _ => return None,
    };
    Some(FormRef {
        form_id: fid,
        plugin_index: 0,
    })
}

/// Sanitize a display string by stripping ASCII/Unicode control characters and capping UTF-8 byte
/// length at `max_bytes` on a valid char boundary.
fn sanitize_bounded_text(s: &str, max_bytes: usize) -> String {
    let mut out = String::with_capacity(s.len().min(max_bytes));
    for ch in s.chars() {
        if ch.is_control() {
            continue;
        }
        if out.len() + ch.len_utf8() > max_bytes {
            break;
        }
        out.push(ch);
    }
    out
}

/// Extract a validated `coop_proto::pb::CharacterRecord` from a parsed `.ess` save.
///
/// Requires both `PlayerCharacter` (`0x00000014`, `ACHR`) and base `Player` (`0x00000007`, `NPC_`)
/// changeforms to be present, uncompressed, and within `coop-proto`'s byte caps.
pub fn extract_character_record(ess: &ParsedEss) -> Result<CharacterRecord, EssError> {
    let ref_cf = ess
        .player_ref_changeform
        .as_ref()
        .ok_or(EssError::MissingPlayerCharacter("0x00000014 ACHR"))?;
    let base_cf = ess
        .player_base_changeform
        .as_ref()
        .ok_or(EssError::MissingPlayerCharacter("0x00000007 NPC_"))?;

    if ref_cf.is_compressed {
        return Err(EssError::CompressedPlayerChangeForm {
            form_id: PLAYER_REF_FORM_ID,
            uncompressed_len: ref_cf.uncompressed_len,
        });
    }
    if base_cf.is_compressed {
        return Err(EssError::CompressedPlayerChangeForm {
            form_id: PLAYER_BASE_FORM_ID,
            uncompressed_len: base_cf.uncompressed_len,
        });
    }

    if ref_cf.data.len() > MAX_PLAYER_REF_CHANGEFORM {
        return Err(EssError::CharacterRecordInvalid(format!(
            "player_ref_changeform {} B exceeds limit {} B",
            ref_cf.data.len(),
            MAX_PLAYER_REF_CHANGEFORM
        )));
    }
    if base_cf.data.len() > MAX_PLAYER_BASE_CHANGEFORM {
        return Err(EssError::CharacterRecordInvalid(format!(
            "player_base_changeform {} B exceeds limit {} B",
            base_cf.data.len(),
            MAX_PLAYER_BASE_CHANGEFORM
        )));
    }

    let clean_name = sanitize_bounded_text(&ess.header.player_name, MAX_NAME);
    let clean_location = sanitize_bounded_text(&ess.header.player_location, MAX_SHORT_TEXT);
    let clean_race = sanitize_bounded_text(&ess.header.player_race_editor_id, MAX_SHORT_TEXT);

    let (last_pos, last_cell) = match &ess.player_location {
        Some(pl) => {
            let valid_pos = pl
                .pos
                .iter()
                .all(|v| v.is_finite() && v.abs() <= MAX_COORD);
            let pos = if valid_pos {
                Some(Vec3 {
                    x: pl.pos[0],
                    y: pl.pos[1],
                    z: pl.pos[2],
                })
            } else {
                None
            };
            let cell = pl.world_space_2_form_id.map(form_id_to_form_ref);
            (pos, cell)
        }
        None => (None, None),
    };

    let xp = if ess.header.cur_exp.is_finite() {
        ess.header.cur_exp
    } else {
        0.0
    };

    let app = CharacterAppearance {
        race: race_editor_id_to_form_ref(&clean_race),
        female: ess.header.player_sex != 0,
        weight: 50.0,
        height: 1.0,
        facegen_morphs: Vec::new(),
        tint_colors: Vec::new(),
        hair: None,
        eyes: None,
        name: clean_name.clone(),
        blob_version: 1,
        player_id: 0,
        head_parts: Vec::new(),
        hair_color: 0,
        skin_color: 0,
    };

    let source_form_id_map = collect_referenced_form_id_map(
        &ess.form_id_array,
        Some(base_cf),
        Some(ref_cf),
    );

    let rec = CharacterRecord {
        schema: 1,
        rev: ess.header.save_number as u64,
        name: clean_name,
        app: Some(app),
        level: ess.header.player_level,
        xp,
        av: Vec::new(),
        perks: Vec::new(),
        spells: Vec::new(),
        shouts: Vec::new(),
        words: Vec::new(),
        items: Vec::new(),
        equipped: None,
        gold: 0,
        known_recipes: Vec::new(),
        last_pos,
        last_cell,
        downed: false,
        solo_origin_sha: ess.file_sha256.to_vec(),
        location_name: clean_location,
        race_editor_id: clean_race,
        plugin_compat_hash: ess.plugin_compat_hash.to_vec(),
        player_ref_changeform: ref_cf.data.clone(),
        player_base_changeform: base_cf.data.clone(),
        player_ref_change_flags: ref_cf.change_flags,
        player_base_change_flags: base_cf.change_flags,
        source_form_id_map,
    };

    validate::character_record(&rec)
        .map_err(|e| EssError::CharacterRecordInvalid(e.to_string()))?;

    let encoded_len = rec.encoded_len();
    if encoded_len > MAX_ENCODED_CHARACTER_BYTES {
        return Err(EssError::CharacterRecordInvalid(format!(
            "encoded CharacterRecord ({encoded_len} B) exceeds 1 MiB server limit"
        )));
    }

    Ok(rec)
}
