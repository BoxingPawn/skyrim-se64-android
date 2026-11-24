//! Pure-Rust, panic-free Skyrim SE v12 `.ess` parser and structural validator.

use crate::compat::plugin_order_compat_hash;
use crate::error::EssError;
use crate::lz4;
use crate::reader::Cursor;
use crate::types::*;
use sha2::{Digest, Sha256};

/// Hard cap on table entry iteration counts to prevent pathological loops on malformed saves.
const MAX_GLOBAL_TABLE_ENTRIES: usize = 65_536;
const MAX_CHANGE_FORMS: u32 = 4_000_000;
const MAX_FORM_ID_ARRAY: u32 = 4_000_000;

/// Parse a Skyrim SE v12 `.ess` save from raw bytes with the default 128 MiB hard limit.
///
/// Guaranteed panic-free on arbitrary untrusted input.
pub fn parse_ess(raw: &[u8]) -> Result<ParsedEss, EssError> {
    parse_ess_with_limits(raw, MAX_SAVE_BYTES)
}

/// Parse only the `TESV_SAVEGAME` v12 header and validate screenshot bounds (without
/// decompressing the save body).
pub fn parse_header_only(raw: &[u8]) -> Result<EssHeader, EssError> {
    let mut cur = Cursor::new(raw);
    parse_header(&mut cur, raw.len())
}

/// Parse a Skyrim SE v12 `.ess` save with a configurable hard cap (`max_bytes`) applied to both
/// the raw input size and the decompressed body size.
pub fn parse_ess_with_limits(raw: &[u8], max_bytes: usize) -> Result<ParsedEss, EssError> {
    if raw.len() > max_bytes {
        return Err(EssError::FileSizeLimit {
            size: raw.len(),
            limit: max_bytes,
        });
    }

    let file_sha256: [u8; 32] = Sha256::digest(raw).into();
    let mut cur = Cursor::new(raw);
    let header = parse_header(&mut cur, raw.len())?;

    // Skip RGBA screenshot safely (bounds already verified in parse_header).
    let body_start = header
        .screenshot_offset
        .checked_add(header.screenshot_bytes)
        .ok_or(EssError::ScreenshotOverflow {
            width: header.shot_width,
            height: header.shot_height,
        })?;
    cur.seek(body_start, "screenshot data")?;

    // Decompress (or slice raw) body.
    let (body_owned, compressed_body_size, exact_decompressed_size): (Vec<u8>, Option<usize>, bool) =
        match header.compression_type {
            CompressionType::None => {
                let rem = cur.remaining();
                if rem > max_bytes {
                    return Err(EssError::DecompressedSizeLimit {
                        declared: rem,
                        limit: max_bytes,
                    });
                }
                let slice = cur.bytes(rem, "uncompressed body")?;
                (slice.to_vec(), None, true)
            }
            CompressionType::Lz4 => {
                let uncompressed_len = cur.u32("lz4 uncompressed length")? as usize;
                let compressed_len = cur.u32("lz4 compressed length")? as usize;
                if uncompressed_len > max_bytes {
                    return Err(EssError::DecompressedSizeLimit {
                        declared: uncompressed_len,
                        limit: max_bytes,
                    });
                }
                let comp_slice = cur.bytes(compressed_len, "lz4 compressed payload")?;
                let decompressed = lz4::decompress_block(comp_slice, uncompressed_len, max_bytes)?;
                let exact = decompressed.len() == uncompressed_len;
                (decompressed, Some(compressed_len), exact)
            }
            CompressionType::Zlib => return Err(EssError::UnsupportedCompression(1)),
            CompressionType::Unknown(v) => return Err(EssError::UnsupportedCompression(v)),
        };

    let decompressed_body_size = body_owned.len();
    let mut bcur = Cursor::new(&body_owned);

    // 1. formVersion + pluginInfo
    let form_version = bcur.u8("form_version")?;
    let plugin_info_size = bcur.u32("plugin_info_size")? as usize;
    let pinfo_start = bcur.pos();
    let pinfo_end = pinfo_start
        .checked_add(plugin_info_size)
        .ok_or(EssError::InvalidPluginInfo("plugin_info_size overflow"))?;
    if pinfo_end > bcur.len() {
        return Err(EssError::Truncated {
            context: "plugin_info",
            needed: plugin_info_size,
            remaining: bcur.remaining(),
        });
    }

    let plugin_count = bcur.u8("plugin_count")? as usize;
    let mut plugins = Vec::with_capacity(plugin_count);
    for _ in 0..plugin_count {
        if bcur.pos() >= pinfo_end {
            return Err(EssError::InvalidPluginInfo(
                "plugin list exceeds plugin_info_size",
            ));
        }
        plugins.push(bcur.wstring("plugin name")?);
    }

    let mut light_plugins = Vec::new();
    if form_version >= SE_FORM_VERSION_ESL && bcur.pos() < pinfo_end {
        let light_count = bcur.u16("light_plugin_count")? as usize;
        light_plugins.reserve(light_count.min(4096));
        for _ in 0..light_count {
            if bcur.pos() >= pinfo_end {
                return Err(EssError::InvalidPluginInfo(
                    "light plugin list exceeds plugin_info_size",
                ));
            }
            light_plugins.push(bcur.wstring("light plugin name")?);
        }
    }

    if bcur.pos() != pinfo_end {
        return Err(EssError::InvalidPluginInfo(
            "plugin_info_size does not match parsed plugin entries",
        ));
    }

    let plugin_compat_hash = plugin_order_compat_hash(&plugins, &light_plugins);
    let plugin_info = PluginInfo {
        form_version,
        plugins,
        light_plugins,
    };

    // 2. FileLocationTable (10 u32 fields + 15 unused u32s = 100 bytes)
    let flt = FileLocationTable {
        offset_base: body_start,
        form_id_array_count_offset: bcur.u32("flt.form_id_array_count_offset")?,
        unknown_table3_offset: bcur.u32("flt.unknown_table3_offset")?,
        global_data_table1_offset: bcur.u32("flt.global_data_table1_offset")?,
        global_data_table2_offset: bcur.u32("flt.global_data_table2_offset")?,
        change_forms_offset: bcur.u32("flt.change_forms_offset")?,
        global_data_table3_offset: bcur.u32("flt.global_data_table3_offset")?,
        global_data_table1_count: bcur.u32("flt.global_data_table1_count")?,
        global_data_table2_count: bcur.u32("flt.global_data_table2_count")?,
        global_data_table3_count: bcur.u32("flt.global_data_table3_count")?,
        change_form_count: bcur.u32("flt.change_form_count")?,
    };
    bcur.skip(15 * 4, "flt.unused")?;

    let to_body_off = |file_off: u32, label: &'static str| -> Result<usize, EssError> {
        let rel = (file_off as usize)
            .checked_sub(body_start)
            .ok_or(EssError::InvalidFileLocationTable(label))?;
        if rel > body_owned.len() {
            return Err(EssError::InvalidFileLocationTable(label));
        }
        Ok(rel)
    };

    let gdt1_off = to_body_off(flt.global_data_table1_offset, "global_data_table1_offset")?;
    let gdt2_off = to_body_off(flt.global_data_table2_offset, "global_data_table2_offset")?;
    let cf_off = to_body_off(flt.change_forms_offset, "change_forms_offset")?;
    let gdt3_off = to_body_off(flt.global_data_table3_offset, "global_data_table3_offset")?;
    let fid_off = to_body_off(flt.form_id_array_count_offset, "form_id_array_count_offset")?;

    if !(bcur.pos() <= gdt1_off
        && gdt1_off <= gdt2_off
        && gdt2_off <= cf_off
        && cf_off <= gdt3_off
        && gdt3_off <= fid_off)
    {
        return Err(EssError::InvalidFileLocationTable(
            "section offsets are not monotonically ordered",
        ));
    }

    if flt.global_data_table1_count as usize > MAX_GLOBAL_TABLE_ENTRIES
        || flt.global_data_table2_count as usize > MAX_GLOBAL_TABLE_ENTRIES
        || flt.global_data_table3_count as usize > MAX_GLOBAL_TABLE_ENTRIES
    {
        return Err(EssError::InvalidFileLocationTable(
            "global data table count exceeds safety cap",
        ));
    }
    if flt.change_form_count > MAX_CHANGE_FORMS {
        return Err(EssError::InvalidFileLocationTable(
            "change_form_count exceeds safety cap",
        ));
    }

    // Read formIDArray first so RefIDs in PlayerLocation, GlobalVariables, and ChangeForms can be
    // resolved accurately!
    let form_id_array = {
        let mut fcur = Cursor::new(&body_owned);
        fcur.seek(fid_off, "form_id_array_count")?;
        let count = fcur.u32("form_id_array_count")?;
        if count > MAX_FORM_ID_ARRAY {
            return Err(EssError::InvalidFileLocationTable(
                "form_id_array_count exceeds safety cap",
            ));
        }
        let needed = (count as usize)
            .checked_mul(4)
            .ok_or(EssError::InvalidFileLocationTable(
                "form_id_array byte size overflow",
            ))?;
        let raw_fids = fcur.bytes(needed, "form_id_array")?;
        let mut arr = Vec::with_capacity(count as usize);
        for chunk in raw_fids.chunks_exact(4) {
            arr.push(u32::from_le_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]));
        }
        arr
    };

    // 3. GlobalDataTable1 (types 0..8)
    bcur.seek(gdt1_off, "global_data_table1")?;
    let mut global_data_table1 = Vec::with_capacity(flt.global_data_table1_count as usize);
    let mut player_location = None;
    let mut global_vars_count = 0usize;
    let mut game_hour = None;
    let mut game_days_passed = None;
    let mut time_scale = None;

    for _ in 0..flt.global_data_table1_count {
        let data_type = bcur.u32("gdt1.type")?;
        let length = bcur.u32("gdt1.length")?;
        let payload = bcur.bytes(length as usize, "gdt1.data")?;
        global_data_table1.push(GlobalDataEntry { data_type, length });

        match data_type {
            1 => {
                player_location = parse_player_location(payload, &form_id_array);
            }
            3 => {
                if let Some((cnt, gh, gd, ts)) = parse_global_variables(payload, &form_id_array) {
                    global_vars_count = cnt;
                    game_hour = gh;
                    game_days_passed = gd;
                    time_scale = ts;
                }
            }
            _ => {}
        }
    }
    if bcur.pos() != gdt2_off {
        return Err(EssError::InvalidGlobalDataTable(
            "global_data_table1 end does not match global_data_table2_offset",
        ));
    }

    // 4. GlobalDataTable2 (types 100..114)
    let mut global_data_table2 = Vec::with_capacity(flt.global_data_table2_count as usize);
    for _ in 0..flt.global_data_table2_count {
        let data_type = bcur.u32("gdt2.type")?;
        let length = bcur.u32("gdt2.length")?;
        bcur.skip(length as usize, "gdt2.data")?;
        global_data_table2.push(GlobalDataEntry { data_type, length });
    }
    if bcur.pos() != cf_off {
        return Err(EssError::InvalidGlobalDataTable(
            "global_data_table2 end does not match change_forms_offset",
        ));
    }

    // 5. Scan ChangeForms safely, extracting PlayerCharacter (0x00000014) and Player base (0x00000007).
    let mut player_ref_changeform = None;
    let mut player_base_changeform = None;

    for idx in 0..(flt.change_form_count as usize) {
        let ref_id = bcur.ref_id("change_form.ref_id")?;
        let change_flags = bcur.u32("change_form.change_flags")?;
        let type_byte = bcur.u8("change_form.type_byte")?;
        let form_type = type_byte & 0x3F;
        let size_code = type_byte >> 6;
        let version = bcur.u8("change_form.version")?;
        let (stored_len, uncompressed_len) = match size_code {
            0 => (
                bcur.u8("change_form.len1_u8")? as u32,
                bcur.u8("change_form.len2_u8")? as u32,
            ),
            1 => (
                bcur.u16("change_form.len1_u16")? as u32,
                bcur.u16("change_form.len2_u16")? as u32,
            ),
            2 => (
                bcur.u32("change_form.len1_u32")?,
                bcur.u32("change_form.len2_u32")?,
            ),
            _ => {
                return Err(EssError::InvalidChangeForm {
                    index: idx,
                    reason: "invalid length size_code (3)",
                });
            }
        };

        let payload = bcur.bytes(stored_len as usize, "change_form.data")?;
        let resolved = ref_id.resolve(&form_id_array);

        if resolved == Some(PLAYER_REF_FORM_ID)
            && (form_type == CHANGE_FORM_TYPE_ACHR || player_ref_changeform.is_none())
        {
            player_ref_changeform = Some(ChangeFormRecord {
                index: idx,
                ref_id,
                resolved_form_id: resolved,
                change_flags,
                form_type,
                version,
                stored_len,
                uncompressed_len,
                is_compressed: uncompressed_len != 0,
                data_sha256: Sha256::digest(payload).into(),
                data: payload.to_vec(),
            });
        } else if resolved == Some(PLAYER_BASE_FORM_ID)
            && (form_type == CHANGE_FORM_TYPE_NPC || player_base_changeform.is_none())
        {
            player_base_changeform = Some(ChangeFormRecord {
                index: idx,
                ref_id,
                resolved_form_id: resolved,
                change_flags,
                form_type,
                version,
                stored_len,
                uncompressed_len,
                is_compressed: uncompressed_len != 0,
                data_sha256: Sha256::digest(payload).into(),
                data: payload.to_vec(),
            });
        }
    }

    if bcur.pos() != gdt3_off {
        return Err(EssError::InvalidFileLocationTable(
            "change_forms end does not match global_data_table3_offset",
        ));
    }

    // 6. GlobalDataTable3 (note Skyrim SE's known quirk: flt.global_data_table3_count omits type 1001
    //    Papyrus, so iterate cleanly from gdt3_off until fid_off with a hard cap).
    let mut global_data_table3 = Vec::new();
    while bcur.pos() < fid_off {
        if global_data_table3.len() >= MAX_GLOBAL_TABLE_ENTRIES {
            return Err(EssError::InvalidGlobalDataTable(
                "global_data_table3 exceeds entry safety cap",
            ));
        }
        let data_type = bcur.u32("gdt3.type")?;
        let length = bcur.u32("gdt3.length")?;
        bcur.skip(length as usize, "gdt3.data")?;
        global_data_table3.push(GlobalDataEntry { data_type, length });
    }
    if bcur.pos() != fid_off {
        return Err(EssError::InvalidGlobalDataTable(
            "global_data_table3 end overshot form_id_array_count_offset",
        ));
    }

    Ok(ParsedEss {
        file_size: raw.len(),
        file_sha256,
        header,
        compressed_body_size,
        decompressed_body_size,
        exact_decompressed_size,
        plugin_info,
        plugin_compat_hash,
        change_form_count: flt.change_form_count,
        form_id_array_count: form_id_array.len() as u32,
        form_id_array,
        file_location_table: flt,
        global_data_table1,
        global_data_table2,
        global_data_table3,
        player_location,
        global_vars_count,
        game_hour,
        game_days_passed,
        time_scale,
        player_ref_changeform,
        player_base_changeform,
    })
}

fn parse_header(cur: &mut Cursor<'_>, total_len: usize) -> Result<EssHeader, EssError> {
    let magic = cur.bytes(ESS_MAGIC.len(), "magic")?;
    if magic != ESS_MAGIC {
        return Err(EssError::InvalidMagic);
    }
    let header_size = cur.u32("header_size")?;
    let header_start = cur.pos();
    let header_end = header_start
        .checked_add(header_size as usize)
        .ok_or(EssError::InvalidHeaderSize {
            declared: header_size as usize,
            parsed: 0,
        })?;
    if header_end > total_len {
        return Err(EssError::Truncated {
            context: "header",
            needed: header_size as usize,
            remaining: cur.remaining(),
        });
    }

    let version = cur.u32("header.version")?;
    if version != SE_SAVE_VERSION {
        return Err(EssError::UnsupportedVersion(version));
    }
    let save_number = cur.u32("header.save_number")?;
    let player_name = cur.wstring("header.player_name")?;
    let player_level = cur.u32("header.player_level")?;
    let player_location = cur.wstring("header.player_location")?;
    let game_date = cur.wstring("header.game_date")?;
    let player_race_editor_id = cur.wstring("header.player_race_editor_id")?;
    let player_sex = cur.u16("header.player_sex")?;
    let cur_exp = cur.f32("header.cur_exp")?;
    let lvl_up_exp = cur.f32("header.lvl_up_exp")?;
    let filetime = cur.u64("header.filetime")?;
    let shot_width = cur.u32("header.shot_width")?;
    let shot_height = cur.u32("header.shot_height")?;
    let compression_raw = cur.u16("header.compression_type")?;
    let compression_type = CompressionType::from_u16(compression_raw);

    let parsed_header_bytes = cur.pos() - header_start;
    if parsed_header_bytes != header_size as usize {
        return Err(EssError::InvalidHeaderSize {
            declared: header_size as usize,
            parsed: parsed_header_bytes,
        });
    }

    // SE v12 screenshots are RGBA (4 bytes/pixel). Check overflow strictly!
    let pixels = (shot_width as usize)
        .checked_mul(shot_height as usize)
        .ok_or(EssError::ScreenshotOverflow {
            width: shot_width,
            height: shot_height,
        })?;
    let screenshot_bytes = pixels.checked_mul(4).ok_or(EssError::ScreenshotOverflow {
        width: shot_width,
        height: shot_height,
    })?;
    let screenshot_offset = header_end;
    let screenshot_end =
        screenshot_offset
            .checked_add(screenshot_bytes)
            .ok_or(EssError::ScreenshotOverflow {
                width: shot_width,
                height: shot_height,
            })?;
    if screenshot_end > total_len {
        return Err(EssError::Truncated {
            context: "screenshot",
            needed: screenshot_bytes,
            remaining: total_len.saturating_sub(screenshot_offset),
        });
    }

    Ok(EssHeader {
        header_size,
        version,
        save_number,
        player_name,
        player_level,
        player_location,
        game_date,
        player_race_editor_id,
        player_sex,
        cur_exp,
        lvl_up_exp,
        filetime,
        shot_width,
        shot_height,
        compression_type,
        screenshot_offset,
        screenshot_bytes,
    })
}

fn parse_player_location(data: &[u8], form_id_array: &[u32]) -> Option<PlayerLocation> {
    if data.len() < 30 {
        return None;
    }
    let mut cur = Cursor::new(data);
    let next_object_id = cur.u32("player_loc.next_object_id").ok()?;
    let world_space_1 = cur.ref_id("player_loc.world_space_1").ok()?;
    let coor_x = cur.i32("player_loc.coor_x").ok()?;
    let coor_y = cur.i32("player_loc.coor_y").ok()?;
    let world_space_2 = cur.ref_id("player_loc.world_space_2").ok()?;
    let x = cur.f32("player_loc.x").ok()?;
    let y = cur.f32("player_loc.y").ok()?;
    let z = cur.f32("player_loc.z").ok()?;
    let unknown_tail = if cur.remaining() >= 1 {
        cur.u8("player_loc.unknown").ok()
    } else {
        None
    };

    Some(PlayerLocation {
        next_object_id,
        world_space_1_form_id: world_space_1.resolve(form_id_array),
        world_space_1,
        coor_x,
        coor_y,
        world_space_2_form_id: world_space_2.resolve(form_id_array),
        world_space_2,
        pos: [x, y, z],
        unknown_tail,
    })
}

fn parse_global_variables(
    data: &[u8],
    form_id_array: &[u32],
) -> Option<(usize, Option<f32>, Option<f32>, Option<f32>)> {
    let mut cur = Cursor::new(data);
    let count = cur.vsval("global_vars.count").ok()? as usize;
    if count > 100_000 {
        return None;
    }
    let mut game_hour = None;
    let mut game_days_passed = None;
    let mut time_scale = None;
    for _ in 0..count {
        let rid = cur.ref_id("global_vars.ref_id").ok()?;
        let val = cur.f32("global_vars.value").ok()?;
        if let Some(fid) = rid.resolve(form_id_array) {
            match fid {
                GLOBAL_GAME_HOUR_FORM_ID => game_hour = Some(val),
                GLOBAL_GAME_DAYS_PASSED_FORM_ID => game_days_passed = Some(val),
                GLOBAL_TIME_SCALE_FORM_ID => time_scale = Some(val),
                _ => {}
            }
        }
    }
    Some((count, game_hour, game_days_passed, time_scale))
}
