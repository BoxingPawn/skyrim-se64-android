//! Save health reporting (`EssReport`) and two-save comparison (`EssDiff`).

use crate::types::{
    ParsedEss, PlayerLocation, MAX_SAVE_BYTES, SLEEPING_GIANT_INN_CELL_FORM_ID, WARN_SAVE_BYTES,
};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;

/// Health & co-op readiness report for a parsed Skyrim SE v12 `.ess` save.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct EssReport {
    pub valid_header: bool,
    pub coop_ready: bool,
    pub file_size: usize,
    pub file_sha256: String,
    pub compressed_body_size: Option<usize>,
    pub decompressed_body_size: usize,
    pub exact_decompressed_size: bool,
    pub save_version: u32,
    pub form_version: u8,
    pub compression_type: String,
    pub save_number: u32,
    pub player_name: String,
    pub player_level: u32,
    pub player_location: String,
    pub in_sleeping_giant_inn: bool,
    pub game_date: String,
    pub player_race: String,
    pub player_sex: String,
    pub filetime: u64,
    pub screenshot_dims: [u32; 2],
    pub plugin_count: usize,
    pub plugins: Vec<String>,
    pub esl_count: usize,
    pub light_plugins: Vec<String>,
    pub plugin_compat_hash: String,
    pub world_compat_match: Option<bool>,
    pub player_location_detail: Option<PlayerLocation>,
    pub game_hour: Option<f32>,
    pub game_days_passed: Option<f32>,
    pub time_scale: Option<f32>,
    pub change_form_count: u32,
    pub form_id_array_count: u32,
    pub player_ref_found: bool,
    pub player_ref_size: Option<usize>,
    pub player_ref_change_flags: Option<u32>,
    pub player_ref_compressed: Option<bool>,
    pub player_ref_sha256: Option<String>,
    pub player_base_found: bool,
    pub player_base_size: Option<usize>,
    pub player_base_change_flags: Option<u32>,
    pub player_base_compressed: Option<bool>,
    pub player_base_sha256: Option<String>,
    pub warnings: Vec<String>,
    pub errors: Vec<String>,
}

/// Build an [`EssReport`] from a parsed save, optionally validating against an expected
/// 32-byte `plugin_compat_hash`.
pub fn build_report(ess: &ParsedEss, expected_compat: Option<&[u8; 32]>) -> EssReport {
    let mut warnings = Vec::new();
    let mut errors = Vec::new();

    if ess.file_size > MAX_SAVE_BYTES {
        errors.push(format!(
            "file_size {} exceeds 128 MiB hard limit",
            ess.file_size
        ));
    } else if ess.file_size > WARN_SAVE_BYTES {
        warnings.push(format!(
            "file_size {} exceeds 64 MiB soft threshold",
            ess.file_size
        ));
    }

    if ess.decompressed_body_size > MAX_SAVE_BYTES {
        errors.push(format!(
            "decompressed_body_size {} exceeds 128 MiB hard limit",
            ess.decompressed_body_size
        ));
    } else if ess.decompressed_body_size > WARN_SAVE_BYTES {
        warnings.push(format!(
            "decompressed_body_size {} exceeds 64 MiB soft threshold",
            ess.decompressed_body_size
        ));
    }

    if !ess.exact_decompressed_size {
        errors.push("decompressed body length did not match declared uncompressed length".into());
    }

    if ess.plugin_info.plugins.is_empty()
        || !ess.plugin_info.plugins[0].eq_ignore_ascii_case("Skyrim.esm")
    {
        errors.push("plugin index 0 is not Skyrim.esm".into());
    }

    if ess.player_ref_changeform.is_none() {
        errors.push("missing PlayerCharacter (FormID 0x00000014) changeform".into());
    }
    if ess.player_base_changeform.is_none() {
        errors.push("missing base Player (FormID 0x00000007) changeform".into());
    }
    if ess.player_location.is_none() {
        warnings.push("GlobalDataTable1 PlayerLocation (type 1) missing or truncated".into());
    }

    if let Some(cf) = &ess.player_ref_changeform {
        if cf.data.len() > coop_proto::validate::MAX_PLAYER_REF_CHANGEFORM {
            errors.push(format!(
                "PlayerCharacter 0x14 changeform ({} B) exceeds coop-proto limit ({} B)",
                cf.data.len(),
                coop_proto::validate::MAX_PLAYER_REF_CHANGEFORM
            ));
        }
    }
    if let Some(cf) = &ess.player_base_changeform {
        if cf.data.len() > coop_proto::validate::MAX_PLAYER_BASE_CHANGEFORM {
            errors.push(format!(
                "Player base 0x07 changeform ({} B) exceeds coop-proto limit ({} B)",
                cf.data.len(),
                coop_proto::validate::MAX_PLAYER_BASE_CHANGEFORM
            ));
        }
    }

    let world_compat_match = expected_compat.map(|exp| {
        let eq = *exp == ess.plugin_compat_hash;
        if !eq {
            errors.push(format!(
                "plugin_compat_hash mismatch: save={} expected={}",
                hex::encode(ess.plugin_compat_hash),
                hex::encode(exp)
            ));
        }
        eq
    });

    let coop_ready = errors.is_empty();
    let in_sleeping_giant_inn =
        check_sleeping_giant_inn(&ess.header.player_location, ess.player_location.as_ref());

    EssReport {
        valid_header: true,
        coop_ready,
        file_size: ess.file_size,
        file_sha256: hex::encode(ess.file_sha256),
        compressed_body_size: ess.compressed_body_size,
        decompressed_body_size: ess.decompressed_body_size,
        exact_decompressed_size: ess.exact_decompressed_size,
        save_version: ess.header.version,
        form_version: ess.plugin_info.form_version,
        compression_type: ess.header.compression_type.label().to_owned(),
        save_number: ess.header.save_number,
        player_name: ess.header.player_name.clone(),
        player_level: ess.header.player_level,
        player_location: ess.header.player_location.clone(),
        in_sleeping_giant_inn,
        game_date: ess.header.game_date.clone(),
        player_race: ess.header.player_race_editor_id.clone(),
        player_sex: ess.header.sex_label().to_owned(),
        filetime: ess.header.filetime,
        screenshot_dims: [ess.header.shot_width, ess.header.shot_height],
        plugin_count: ess.plugin_info.plugins.len(),
        plugins: ess.plugin_info.plugins.clone(),
        esl_count: ess.plugin_info.light_plugins.len(),
        light_plugins: ess.plugin_info.light_plugins.clone(),
        plugin_compat_hash: hex::encode(ess.plugin_compat_hash),
        world_compat_match,
        player_location_detail: ess.player_location.clone(),
        game_hour: ess.game_hour,
        game_days_passed: ess.game_days_passed,
        time_scale: ess.time_scale,
        change_form_count: ess.change_form_count,
        form_id_array_count: ess.form_id_array_count,
        player_ref_found: ess.player_ref_changeform.is_some(),
        player_ref_size: ess.player_ref_changeform.as_ref().map(|c| c.data.len()),
        player_ref_change_flags: ess.player_ref_changeform.as_ref().map(|c| c.change_flags),
        player_ref_compressed: ess.player_ref_changeform.as_ref().map(|c| c.is_compressed),
        player_ref_sha256: ess
            .player_ref_changeform
            .as_ref()
            .map(|c| hex::encode(c.data_sha256)),
        player_base_found: ess.player_base_changeform.is_some(),
        player_base_size: ess.player_base_changeform.as_ref().map(|c| c.data.len()),
        player_base_change_flags: ess.player_base_changeform.as_ref().map(|c| c.change_flags),
        player_base_compressed: ess.player_base_changeform.as_ref().map(|c| c.is_compressed),
        player_base_sha256: ess
            .player_base_changeform
            .as_ref()
            .map(|c| hex::encode(c.data_sha256)),
        warnings,
        errors,
    }
}

/// Returns `true` if `report` places the player in Riverwood's Sleeping Giant Inn — either via
/// `PlayerLocation` cell FormID `0x000133C6` (`RiverwoodSleepingGiantInn`) or via a header
/// `player_location` matching `"Sleeping Giant Inn"` case-insensitively.
pub fn is_sleeping_giant_inn_location(report: &EssReport) -> bool {
    check_sleeping_giant_inn(&report.player_location, report.player_location_detail.as_ref())
}

fn check_sleeping_giant_inn(location_name: &str, detail: Option<&PlayerLocation>) -> bool {
    if let Some(pl) = detail {
        if pl.world_space_1_form_id == Some(SLEEPING_GIANT_INN_CELL_FORM_ID)
            || pl.world_space_2_form_id == Some(SLEEPING_GIANT_INN_CELL_FORM_ID)
        {
            return true;
        }
    }
    location_name.trim().eq_ignore_ascii_case("Sleeping Giant Inn")
}

/// Structured comparison between two Skyrim SE v12 `.ess` saves.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct EssDiff {
    pub interchangeable: bool,
    pub plugin_compat_hash_equal: bool,
    pub plugin_list_equal: bool,
    pub esl_list_equal: bool,
    pub plugins_only_in_a: Vec<String>,
    pub plugins_only_in_b: Vec<String>,
    pub esls_only_in_a: Vec<String>,
    pub esls_only_in_b: Vec<String>,
    pub save_number_a: u32,
    pub save_number_b: u32,
    pub player_name_a: String,
    pub player_name_b: String,
    pub player_level_a: u32,
    pub player_level_b: u32,
    pub location_a: String,
    pub location_b: String,
    pub playtime_a: String,
    pub playtime_b: String,
    pub race_a: String,
    pub race_b: String,
    pub file_size_a: usize,
    pub file_size_b: usize,
    pub file_size_delta: i64,
    pub decompressed_size_a: usize,
    pub decompressed_size_b: usize,
    pub decompressed_size_delta: i64,
    pub change_form_count_a: u32,
    pub change_form_count_b: u32,
    pub change_form_count_delta: i64,
    pub form_id_array_count_a: u32,
    pub form_id_array_count_b: u32,
    pub player_pos_a: Option<[f32; 3]>,
    pub player_pos_b: Option<[f32; 3]>,
    pub player_pos_distance: Option<f32>,
    pub game_hour_a: Option<f32>,
    pub game_hour_b: Option<f32>,
    pub game_hour_delta: Option<f32>,
    pub player_ref_size_a: Option<usize>,
    pub player_ref_size_b: Option<usize>,
    pub player_ref_size_delta: Option<i64>,
    pub player_ref_payload_equal: Option<bool>,
    pub player_ref_flags_a: Option<u32>,
    pub player_ref_flags_b: Option<u32>,
    pub player_base_size_a: Option<usize>,
    pub player_base_size_b: Option<usize>,
    pub player_base_size_delta: Option<i64>,
    pub player_base_payload_equal: Option<bool>,
}

/// Compare two parsed `.ess` saves (for example, Odin ARM64 vs Linux x86-64 interchange).
pub fn diff_ess(a: &ParsedEss, b: &ParsedEss) -> EssDiff {
    let set_a: BTreeSet<String> = a
        .plugin_info
        .plugins
        .iter()
        .map(|s| s.to_ascii_lowercase())
        .collect();
    let set_b: BTreeSet<String> = b
        .plugin_info
        .plugins
        .iter()
        .map(|s| s.to_ascii_lowercase())
        .collect();
    let esl_a: BTreeSet<String> = a
        .plugin_info
        .light_plugins
        .iter()
        .map(|s| s.to_ascii_lowercase())
        .collect();
    let esl_b: BTreeSet<String> = b
        .plugin_info
        .light_plugins
        .iter()
        .map(|s| s.to_ascii_lowercase())
        .collect();

    let plugin_list_equal = a.plugin_info.plugins.len() == b.plugin_info.plugins.len()
        && a.plugin_info
            .plugins
            .iter()
            .zip(&b.plugin_info.plugins)
            .all(|(x, y)| x.eq_ignore_ascii_case(y));
    let esl_list_equal = a.plugin_info.light_plugins.len() == b.plugin_info.light_plugins.len()
        && a.plugin_info
            .light_plugins
            .iter()
            .zip(&b.plugin_info.light_plugins)
            .all(|(x, y)| x.eq_ignore_ascii_case(y));
    let plugin_compat_hash_equal = a.plugin_compat_hash == b.plugin_compat_hash;

    let player_pos_a = a.player_location.as_ref().map(|p| p.pos);
    let player_pos_b = b.player_location.as_ref().map(|p| p.pos);
    let player_pos_distance = match (player_pos_a, player_pos_b) {
        (Some(pa), Some(pb)) => {
            let dx = pb[0] - pa[0];
            let dy = pb[1] - pa[1];
            let dz = pb[2] - pa[2];
            Some((dx * dx + dy * dy + dz * dz).sqrt())
        }
        _ => None,
    };

    let game_hour_delta = match (a.game_hour, b.game_hour) {
        (Some(ha), Some(hb)) => Some(hb - ha),
        _ => None,
    };

    let (player_ref_size_a, player_ref_flags_a) = match &a.player_ref_changeform {
        Some(c) => (Some(c.data.len()), Some(c.change_flags)),
        None => (None, None),
    };
    let (player_ref_size_b, player_ref_flags_b) = match &b.player_ref_changeform {
        Some(c) => (Some(c.data.len()), Some(c.change_flags)),
        None => (None, None),
    };
    let player_ref_size_delta = match (player_ref_size_a, player_ref_size_b) {
        (Some(sa), Some(sb)) => Some(sb as i64 - sa as i64),
        _ => None,
    };
    let player_ref_payload_equal = match (&a.player_ref_changeform, &b.player_ref_changeform) {
        (Some(ca), Some(cb)) => Some(ca.data_sha256 == cb.data_sha256),
        _ => None,
    };

    let player_base_size_a = a.player_base_changeform.as_ref().map(|c| c.data.len());
    let player_base_size_b = b.player_base_changeform.as_ref().map(|c| c.data.len());
    let player_base_size_delta = match (player_base_size_a, player_base_size_b) {
        (Some(sa), Some(sb)) => Some(sb as i64 - sa as i64),
        _ => None,
    };
    let player_base_payload_equal = match (&a.player_base_changeform, &b.player_base_changeform) {
        (Some(ca), Some(cb)) => Some(ca.data_sha256 == cb.data_sha256),
        _ => None,
    };

    let interchangeable = plugin_compat_hash_equal
        && a.header.version == b.header.version
        && a.plugin_info.form_version == b.plugin_info.form_version
        && a.player_ref_changeform.is_some()
        && b.player_ref_changeform.is_some();

    EssDiff {
        interchangeable,
        plugin_compat_hash_equal,
        plugin_list_equal,
        esl_list_equal,
        plugins_only_in_a: set_a.difference(&set_b).cloned().collect(),
        plugins_only_in_b: set_b.difference(&set_a).cloned().collect(),
        esls_only_in_a: esl_a.difference(&esl_b).cloned().collect(),
        esls_only_in_b: esl_b.difference(&esl_a).cloned().collect(),
        save_number_a: a.header.save_number,
        save_number_b: b.header.save_number,
        player_name_a: a.header.player_name.clone(),
        player_name_b: b.header.player_name.clone(),
        player_level_a: a.header.player_level,
        player_level_b: b.header.player_level,
        location_a: a.header.player_location.clone(),
        location_b: b.header.player_location.clone(),
        playtime_a: a.header.game_date.clone(),
        playtime_b: b.header.game_date.clone(),
        race_a: a.header.player_race_editor_id.clone(),
        race_b: b.header.player_race_editor_id.clone(),
        file_size_a: a.file_size,
        file_size_b: b.file_size,
        file_size_delta: b.file_size as i64 - a.file_size as i64,
        decompressed_size_a: a.decompressed_body_size,
        decompressed_size_b: b.decompressed_body_size,
        decompressed_size_delta: b.decompressed_body_size as i64 - a.decompressed_body_size as i64,
        change_form_count_a: a.change_form_count,
        change_form_count_b: b.change_form_count,
        change_form_count_delta: b.change_form_count as i64 - a.change_form_count as i64,
        form_id_array_count_a: a.form_id_array_count,
        form_id_array_count_b: b.form_id_array_count,
        player_pos_a,
        player_pos_b,
        player_pos_distance,
        game_hour_a: a.game_hour,
        game_hour_b: b.game_hour,
        game_hour_delta,
        player_ref_size_a,
        player_ref_size_b,
        player_ref_size_delta,
        player_ref_payload_equal,
        player_ref_flags_a,
        player_ref_flags_b,
        player_base_size_a,
        player_base_size_b,
        player_base_size_delta,
        player_base_payload_equal,
    }
}
