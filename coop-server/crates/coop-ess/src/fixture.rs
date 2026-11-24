//! Clean-room synthetic Skyrim SE v12 `.ess` fixture builder for unit, property, and fuzz tests.
//!
//! Contains zero copyrighted game data.

use crate::lz4;
use crate::types::*;

/// Configuration for building a clean-room synthetic Skyrim SE v12 `.ess` file.
#[derive(Debug, Clone)]
pub struct SyntheticEssSpec {
    pub save_number: u32,
    pub player_name: String,
    pub player_level: u32,
    pub player_location: String,
    pub game_date: String,
    pub player_race: String,
    pub player_sex: u16,
    pub cur_exp: f32,
    pub lvl_up_exp: f32,
    pub filetime: u64,
    pub shot_width: u32,
    pub shot_height: u32,
    pub compression: CompressionType,
    pub form_version: u8,
    pub plugins: Vec<String>,
    pub light_plugins: Vec<String>,
    pub player_pos: [f32; 3],
    pub world_space_form_id: u32,
    pub coor_x: i32,
    pub coor_y: i32,
    pub game_hour: f32,
    pub game_days_passed: f32,
    pub time_scale: f32,
    pub player_ref_payload: Option<Vec<u8>>,
    pub player_ref_flags: u32,
    pub player_base_payload: Option<Vec<u8>>,
    pub player_base_flags: u32,
    pub form_ids: Vec<u32>,
}

impl Default for SyntheticEssSpec {
    fn default() -> Self {
        Self {
            save_number: 1,
            player_name: "TestHero".into(),
            player_level: 5,
            player_location: "Riverwood".into(),
            game_date: "001.10.22".into(),
            player_race: "NordRace".into(),
            player_sex: 0,
            cur_exp: 42.5,
            lvl_up_exp: 200.0,
            filetime: 134_000_000_000_000_000,
            shot_width: 4,
            shot_height: 4,
            compression: CompressionType::Lz4,
            form_version: SE_FORM_VERSION_ESL,
            plugins: vec![
                "Skyrim.esm".into(),
                "Update.esm".into(),
                "Dawnguard.esm".into(),
                "HearthFires.esm".into(),
                "Dragonborn.esm".into(),
            ],
            light_plugins: vec!["SE64Coop.esl".into()],
            player_pos: [1234.5, -5678.25, 320.0],
            world_space_form_id: 0x0000_003C,
            coor_x: 3,
            coor_y: -20,
            game_hour: 14.5,
            game_days_passed: 2.0,
            time_scale: 20.0,
            player_ref_payload: Some(vec![0xAA; 256]),
            player_ref_flags: 0xB000_0422,
            player_base_payload: Some(vec![0xBB; 64]),
            player_base_flags: 0x0000_0860,
            form_ids: vec![0x0100_0800, 0xFE00_0001],
        }
    }
}

fn push_wstring(out: &mut Vec<u8>, s: &str) {
    let bytes = s.as_bytes();
    out.extend_from_slice(&(bytes.len() as u16).to_le_bytes());
    out.extend_from_slice(bytes);
}

fn push_vsval(out: &mut Vec<u8>, v: u32) {
    if v < 0x40 {
        out.push((v << 2) as u8);
    } else if v < 0x4000 {
        out.extend_from_slice(&(((v << 2) | 1) as u16).to_le_bytes());
    } else {
        out.extend_from_slice(&((v << 2) | 2).to_le_bytes());
    }
}

fn push_changeform(
    out: &mut Vec<u8>,
    ref_id: [u8; 3],
    change_flags: u32,
    form_type: u8,
    version: u8,
    data: &[u8],
) {
    out.extend_from_slice(&ref_id);
    out.extend_from_slice(&change_flags.to_le_bytes());
    let (sz_code, len_bytes): (u8, usize) = if data.len() <= u8::MAX as usize {
        (0, 1)
    } else if data.len() <= u16::MAX as usize {
        (1, 2)
    } else {
        (2, 4)
    };
    out.push((sz_code << 6) | (form_type & 0x3F));
    out.push(version);
    match len_bytes {
        1 => {
            out.push(data.len() as u8);
            out.push(0u8);
        }
        2 => {
            out.extend_from_slice(&(data.len() as u16).to_le_bytes());
            out.extend_from_slice(&0u16.to_le_bytes());
        }
        _ => {
            out.extend_from_slice(&(data.len() as u32).to_le_bytes());
            out.extend_from_slice(&0u32.to_le_bytes());
        }
    }
    out.extend_from_slice(data);
}

/// Build a valid clean-room Skyrim SE v12 `.ess` byte vector from `spec`.
pub fn build_synthetic_ess(spec: &SyntheticEssSpec) -> Vec<u8> {
    // Build Header payload
    let mut hdr = Vec::new();
    hdr.extend_from_slice(&SE_SAVE_VERSION.to_le_bytes());
    hdr.extend_from_slice(&spec.save_number.to_le_bytes());
    push_wstring(&mut hdr, &spec.player_name);
    hdr.extend_from_slice(&spec.player_level.to_le_bytes());
    push_wstring(&mut hdr, &spec.player_location);
    push_wstring(&mut hdr, &spec.game_date);
    push_wstring(&mut hdr, &spec.player_race);
    hdr.extend_from_slice(&spec.player_sex.to_le_bytes());
    hdr.extend_from_slice(&spec.cur_exp.to_le_bytes());
    hdr.extend_from_slice(&spec.lvl_up_exp.to_le_bytes());
    hdr.extend_from_slice(&spec.filetime.to_le_bytes());
    hdr.extend_from_slice(&spec.shot_width.to_le_bytes());
    hdr.extend_from_slice(&spec.shot_height.to_le_bytes());
    hdr.extend_from_slice(&spec.compression.as_u16().to_le_bytes());

    let shot_bytes = (spec.shot_width as usize) * (spec.shot_height as usize) * 4;
    let body_base = ESS_MAGIC.len() + 4 + hdr.len() + shot_bytes;

    // Build PluginInfo
    let mut pinfo = Vec::new();
    pinfo.push(spec.plugins.len() as u8);
    for p in &spec.plugins {
        push_wstring(&mut pinfo, p);
    }
    if spec.form_version >= SE_FORM_VERSION_ESL {
        pinfo.extend_from_slice(&(spec.light_plugins.len() as u16).to_le_bytes());
        for lp in &spec.light_plugins {
            push_wstring(&mut pinfo, lp);
        }
    }

    // Build GDT1 (type 1 PlayerLocation + type 3 GlobalVariables)
    let mut gdt1 = Vec::new();
    let mut ploc = Vec::new();
    ploc.extend_from_slice(&0xFF00_0100u32.to_le_bytes());
    ploc.extend_from_slice(&RefId::default_form(spec.world_space_form_id));
    ploc.extend_from_slice(&spec.coor_x.to_le_bytes());
    ploc.extend_from_slice(&spec.coor_y.to_le_bytes());
    ploc.extend_from_slice(&RefId::default_form(spec.world_space_form_id));
    for c in spec.player_pos {
        ploc.extend_from_slice(&c.to_le_bytes());
    }
    ploc.push(0u8);
    gdt1.extend_from_slice(&1u32.to_le_bytes());
    gdt1.extend_from_slice(&(ploc.len() as u32).to_le_bytes());
    gdt1.extend_from_slice(&ploc);

    let mut gvars = Vec::new();
    push_vsval(&mut gvars, 3);
    for (fid, val) in [
        (GLOBAL_GAME_HOUR_FORM_ID, spec.game_hour),
        (GLOBAL_GAME_DAYS_PASSED_FORM_ID, spec.game_days_passed),
        (GLOBAL_TIME_SCALE_FORM_ID, spec.time_scale),
    ] {
        gvars.extend_from_slice(&RefId::default_form(fid));
        gvars.extend_from_slice(&val.to_le_bytes());
    }
    gdt1.extend_from_slice(&3u32.to_le_bytes());
    gdt1.extend_from_slice(&(gvars.len() as u32).to_le_bytes());
    gdt1.extend_from_slice(&gvars);
    let gdt1_count = 2u32;

    // Build GDT2 (1 dummy entry type 100)
    let mut gdt2 = Vec::new();
    gdt2.extend_from_slice(&100u32.to_le_bytes());
    gdt2.extend_from_slice(&4u32.to_le_bytes());
    gdt2.extend_from_slice(&0u32.to_le_bytes());
    let gdt2_count = 1u32;

    // Build ChangeForms
    let mut cfs = Vec::new();
    let mut cf_count = 0u32;
    if let Some(base) = &spec.player_base_payload {
        push_changeform(
            &mut cfs,
            RefId::default_form(PLAYER_BASE_FORM_ID),
            spec.player_base_flags,
            CHANGE_FORM_TYPE_NPC,
            spec.form_version,
            base,
        );
        cf_count += 1;
    }
    // Add an unrelated synthetic quest changeform
    push_changeform(
        &mut cfs,
        RefId::default_form(0x0003_372B),
        0x0000_0001,
        6,
        spec.form_version,
        &[1, 2, 3, 4],
    );
    cf_count += 1;
    if let Some(pref) = &spec.player_ref_payload {
        push_changeform(
            &mut cfs,
            RefId::default_form(PLAYER_REF_FORM_ID),
            spec.player_ref_flags,
            CHANGE_FORM_TYPE_ACHR,
            spec.form_version,
            pref,
        );
        cf_count += 1;
    }

    // Build GDT3 (type 1000 + type 1001 Papyrus stub, mimicking real Skyrim SE's off-by-one count)
    let mut gdt3 = Vec::new();
    gdt3.extend_from_slice(&1000u32.to_le_bytes());
    gdt3.extend_from_slice(&4u32.to_le_bytes());
    gdt3.extend_from_slice(&0u32.to_le_bytes());
    gdt3.extend_from_slice(&1001u32.to_le_bytes());
    gdt3.extend_from_slice(&8u32.to_le_bytes());
    gdt3.extend_from_slice(&[0u8; 8]);
    let gdt3_header_count = 1u32; // omits 1001 just like Skyrim SE

    // FormIDArray
    let form_ids = &spec.form_ids;

    // Assemble body with exact FileLocationTable offsets
    let flt_offset = 1 + 4 + pinfo.len();
    let gdt1_body_off = flt_offset + 100;
    let gdt2_body_off = gdt1_body_off + gdt1.len();
    let cf_body_off = gdt2_body_off + gdt2.len();
    let gdt3_body_off = cf_body_off + cfs.len();
    let fid_body_off = gdt3_body_off + gdt3.len();
    let unk3_body_off = fid_body_off + 4 + form_ids.len() * 4;

    let mut body = Vec::new();
    body.push(spec.form_version);
    body.extend_from_slice(&(pinfo.len() as u32).to_le_bytes());
    body.extend_from_slice(&pinfo);

    // FileLocationTable
    let flt_fields: [u32; 10] = [
        (body_base + fid_body_off) as u32,
        (body_base + unk3_body_off) as u32,
        (body_base + gdt1_body_off) as u32,
        (body_base + gdt2_body_off) as u32,
        (body_base + cf_body_off) as u32,
        (body_base + gdt3_body_off) as u32,
        gdt1_count,
        gdt2_count,
        gdt3_header_count,
        cf_count,
    ];
    for f in flt_fields {
        body.extend_from_slice(&f.to_le_bytes());
    }
    body.extend_from_slice(&[0u8; 15 * 4]);

    body.extend_from_slice(&gdt1);
    body.extend_from_slice(&gdt2);
    body.extend_from_slice(&cfs);
    body.extend_from_slice(&gdt3);
    body.extend_from_slice(&(form_ids.len() as u32).to_le_bytes());
    for &fid in form_ids {
        body.extend_from_slice(&fid.to_le_bytes());
    }
    body.extend_from_slice(&0u32.to_le_bytes()); // visitedWorldspaceArrayCount
    body.extend_from_slice(&0u32.to_le_bytes()); // unknownTable3Count

    // Assemble final .ess file
    let mut file = Vec::new();
    file.extend_from_slice(ESS_MAGIC);
    file.extend_from_slice(&(hdr.len() as u32).to_le_bytes());
    file.extend_from_slice(&hdr);
    file.resize(file.len() + shot_bytes, 0x20); // synthetic RGBA screenshot

    match spec.compression {
        CompressionType::None => file.extend_from_slice(&body),
        CompressionType::Lz4 => {
            let comp = lz4::compress_block(&body);
            file.extend_from_slice(&(body.len() as u32).to_le_bytes());
            file.extend_from_slice(&(comp.len() as u32).to_le_bytes());
            file.extend_from_slice(&comp);
        }
        _ => file.extend_from_slice(&body),
    }

    file
}
