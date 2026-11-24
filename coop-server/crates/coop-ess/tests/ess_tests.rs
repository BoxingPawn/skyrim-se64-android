//! Comprehensive unit and property tests for `coop-ess`.
//!
//! Uses only clean-room synthetic fixtures (zero copyrighted game data).

use coop_ess::fixture::{build_synthetic_ess, SyntheticEssSpec};
use coop_ess::*;
use coop_proto::pb::CharacterRecord;
use proptest::prelude::*;
use prost::Message;

#[test]
fn roundtrip_lz4_and_raw_synthetic_saves() {
    for compression in [CompressionType::Lz4, CompressionType::None] {
        let spec = SyntheticEssSpec {
            compression,
            player_name: "Dovahkiin".into(),
            player_level: 14,
            player_location: "Sleeping Giant Inn".into(),
            player_race: "BretonRace".into(),
            player_sex: 1,
            plugins: vec![
                "Skyrim.esm".into(),
                "Update.esm".into(),
                "Dawnguard.esm".into(),
                "HearthFires.esm".into(),
                "Dragonborn.esm".into(),
            ],
            light_plugins: vec![
                "ccQDRSSE001-SurvivalMode.esl".into(),
                "SE64Coop.esl".into(),
            ],
            player_ref_payload: Some((0u8..=255).cycle().take(1024).collect()),
            player_base_payload: Some(vec![0x5A; 180]),
            ..Default::default()
        };

        let raw = build_synthetic_ess(&spec);
        let parsed = parse_ess(&raw).expect("synthetic save must parse cleanly");

        assert_eq!(parsed.header.version, SE_SAVE_VERSION);
        assert_eq!(parsed.header.save_number, 1);
        assert_eq!(parsed.header.player_name, "Dovahkiin");
        assert_eq!(parsed.header.player_level, 14);
        assert_eq!(parsed.header.player_location, "Sleeping Giant Inn");
        assert_eq!(parsed.header.player_race_editor_id, "BretonRace");
        assert_eq!(parsed.header.player_sex, 1);
        assert_eq!(parsed.header.compression_type, compression);
        assert!(parsed.exact_decompressed_size);
        assert_eq!(parsed.plugin_info.form_version, SE_FORM_VERSION_ESL);
        assert_eq!(parsed.plugin_info.plugins.len(), 5);
        assert_eq!(parsed.plugin_info.light_plugins.len(), 2);
        assert_eq!(parsed.change_form_count, 3);
        assert_eq!(parsed.form_id_array_count, 2);

        let pl = parsed.player_location.as_ref().expect("PlayerLocation");
        assert_eq!(pl.world_space_2_form_id, Some(0x0000_003C));
        assert_eq!(pl.coor_x, 3);
        assert_eq!(pl.coor_y, -20);
        assert_eq!(pl.pos, [1234.5, -5678.25, 320.0]);
        assert_eq!(parsed.game_hour, Some(14.5));
        assert_eq!(parsed.game_days_passed, Some(2.0));
        assert_eq!(parsed.time_scale, Some(20.0));

        let ref_cf = parsed.player_ref_changeform.as_ref().expect("0x14");
        assert_eq!(ref_cf.resolved_form_id, Some(PLAYER_REF_FORM_ID));
        assert_eq!(ref_cf.form_type, CHANGE_FORM_TYPE_ACHR);
        assert_eq!(ref_cf.data.len(), 1024);

        let base_cf = parsed.player_base_changeform.as_ref().expect("0x07");
        assert_eq!(base_cf.resolved_form_id, Some(PLAYER_BASE_FORM_ID));
        assert_eq!(base_cf.form_type, CHANGE_FORM_TYPE_NPC);
        assert_eq!(base_cf.data.len(), 180);

        let report = build_report(&parsed, Some(&parsed.plugin_compat_hash));
        assert!(report.coop_ready, "errors: {:?}", report.errors);
        assert_eq!(report.world_compat_match, Some(true));
        assert!(report.errors.is_empty());

        // Extract CharacterRecord, validate with coop-proto, encode & decode roundtrip
        let rec = extract_character_record(&parsed).expect("extract CharacterRecord");
        coop_proto::validate::character_record(&rec).expect("coop-proto validate");
        assert_eq!(rec.name, "Dovahkiin");
        assert_eq!(rec.level, 14);
        assert_eq!(rec.location_name, "Sleeping Giant Inn");
        assert_eq!(rec.race_editor_id, "BretonRace");
        assert_eq!(
            rec.app.as_ref().and_then(|a| a.race.as_ref()).map(|r| r.form_id),
            Some(0x0001_3741)
        );
        assert_eq!(rec.app.as_ref().map(|a| a.female), Some(true));
        assert_eq!(rec.plugin_compat_hash, parsed.plugin_compat_hash.to_vec());
        assert_eq!(rec.solo_origin_sha, parsed.file_sha256.to_vec());
        assert_eq!(rec.player_ref_changeform.len(), 1024);
        assert_eq!(rec.player_base_changeform.len(), 180);

        let encoded = rec.encode_to_vec();
        let decoded = CharacterRecord::decode(&encoded[..]).expect("decode pb");
        assert_eq!(decoded, rec);
        coop_proto::validate::character_record(&decoded).expect("validate decoded pb");
    }
}

#[test]
fn compat_hash_is_deterministic_order_sensitive_and_case_insensitive() {
    let p1 = vec!["Skyrim.esm".into(), "Update.esm".into(), "Dawnguard.esm".into()];
    let p1_case = vec!["skyrim.esm".into(), "UPDATE.ESM".into(), "dawnguard.esm".into()];
    let p_swapped = vec!["Skyrim.esm".into(), "Dawnguard.esm".into(), "Update.esm".into()];
    let esl1 = vec!["SE64Coop.esl".into(), "_ResourcePack.esl".into()];
    let esl_swapped = vec!["_ResourcePack.esl".into(), "SE64Coop.esl".into()];

    let h1 = plugin_order_compat_hash(&p1, &esl1);
    let h1_case = plugin_order_compat_hash(&p1_case, &esl1);
    let h_swap_p = plugin_order_compat_hash(&p_swapped, &esl1);
    let h_swap_esl = plugin_order_compat_hash(&p1, &esl_swapped);
    let h_no_esl = plugin_order_compat_hash(&p1, &[]);

    assert_eq!(h1, h1_case, "ASCII case must normalize identically");
    assert_ne!(h1, h_swap_p, "plugin order must affect compat hash");
    assert_ne!(h1, h_swap_esl, "ESL order must affect compat hash");
    assert_ne!(h1, h_no_esl, "missing ESL must affect compat hash");

    // Moving an entry from plugins to light_plugins must not collide
    let split_a = plugin_order_compat_hash(&["a.esm".into(), "b.esm".into()], &[]);
    let split_b = plugin_order_compat_hash(&["a.esm".into()], &["b.esm".into()]);
    assert_ne!(split_a, split_b);

    // Mismatch reported cleanly by build_report
    let raw = build_synthetic_ess(&SyntheticEssSpec::default());
    let parsed = parse_ess(&raw).unwrap();
    let wrong_hash = [0xFFu8; 32];
    let report = build_report(&parsed, Some(&wrong_hash));
    assert!(!report.coop_ready);
    assert_eq!(report.world_compat_match, Some(false));
}

#[test]
fn diff_detects_movement_playtime_and_plugin_parity() {
    let spec_a = SyntheticEssSpec {
        save_number: 2,
        game_date: "001.35.38".into(),
        player_pos: [100.0, 200.0, 50.0],
        game_hour: 18.25,
        player_ref_payload: Some(vec![0x11; 300]),
        player_base_payload: Some(vec![0x22; 172]),
        ..Default::default()
    };
    let spec_b = SyntheticEssSpec {
        save_number: 3,
        game_date: "001.36.10".into(),
        player_pos: [103.0, 204.0, 50.0],
        game_hour: 18.50,
        player_ref_payload: Some(vec![0x33; 315]),
        player_base_payload: Some(vec![0x22; 172]),
        ..Default::default()
    };

    let a = parse_ess(&build_synthetic_ess(&spec_a)).unwrap();
    let b = parse_ess(&build_synthetic_ess(&spec_b)).unwrap();
    let d = diff_ess(&a, &b);

    assert!(d.interchangeable);
    assert!(d.plugin_compat_hash_equal);
    assert!(d.plugin_list_equal);
    assert!(d.esl_list_equal);
    assert_eq!(d.save_number_a, 2);
    assert_eq!(d.save_number_b, 3);
    assert!((d.player_pos_distance.unwrap() - 5.0).abs() < 1e-4);
    assert!((d.game_hour_delta.unwrap() - 0.25).abs() < 1e-6);
    assert_eq!(d.player_ref_size_delta, Some(15));
    assert_eq!(d.player_ref_payload_equal, Some(false));
    assert_eq!(d.player_base_size_delta, Some(0));
    assert_eq!(d.player_base_payload_equal, Some(true));
}

#[test]
fn rejects_malformed_truncated_oom_bomb_and_corrupt_lz4() {
    // 1. Bad magic
    assert_eq!(parse_ess(b"NOT_A_SKYRIM_SAVE"), Err(EssError::InvalidMagic));

    // 2. Truncated valid save at every byte boundary up to 200 bytes
    let valid = build_synthetic_ess(&SyntheticEssSpec::default());
    for cut in 0..valid.len().min(200) {
        assert!(parse_ess(&valid[..cut]).is_err(), "cut={cut} must fail cleanly");
    }

    // 3. Screenshot RGBA overflow (0xFFFF_FFFF x 0xFFFF_FFFF)
    let mut shot_bomb = build_synthetic_ess(&SyntheticEssSpec::default());
    let hdr = parse_header_only(&shot_bomb).unwrap();
    // shot_width & shot_height are 10 bytes before header end (4+4+2)
    let sw_off = hdr.screenshot_offset - 10;
    shot_bomb[sw_off..sw_off + 4].copy_from_slice(&u32::MAX.to_le_bytes());
    shot_bomb[sw_off + 4..sw_off + 8].copy_from_slice(&u32::MAX.to_le_bytes());
    assert!(matches!(
        parse_ess(&shot_bomb),
        Err(EssError::ScreenshotOverflow { .. })
    ));

    // 4. LZ4 OOM bomb (declares 256 MiB decompressed body > 128 MiB cap)
    let mut oom_bomb = build_synthetic_ess(&SyntheticEssSpec::default());
    let body_start = hdr.screenshot_offset + hdr.screenshot_bytes;
    let bomb_len: u32 = 256 * 1024 * 1024;
    oom_bomb[body_start..body_start + 4].copy_from_slice(&bomb_len.to_le_bytes());
    assert!(matches!(
        parse_ess(&oom_bomb),
        Err(EssError::DecompressedSizeLimit { .. })
    ));

    // 5. Corrupt LZ4 payload
    let mut corrupt_lz4 = build_synthetic_ess(&SyntheticEssSpec::default());
    // Replace compressed bytes with zero-offset back-reference
    corrupt_lz4[body_start + 4..body_start + 8].copy_from_slice(&4u32.to_le_bytes());
    corrupt_lz4.truncate(body_start + 8);
    corrupt_lz4.extend_from_slice(&[0x10, b'x', 0x00, 0x00]);
    assert!(matches!(parse_ess(&corrupt_lz4), Err(EssError::Lz4(_))));

    // 6. Oversized 0x14 changeform rejected by extract_character_record
    let big_spec = SyntheticEssSpec {
        compression: CompressionType::None,
        player_ref_payload: Some(vec![0x77; coop_proto::validate::MAX_PLAYER_REF_CHANGEFORM + 1]),
        ..Default::default()
    };
    let big_parsed = parse_ess(&build_synthetic_ess(&big_spec)).unwrap();
    assert!(!build_report(&big_parsed, None).coop_ready);
    assert!(matches!(
        extract_character_record(&big_parsed),
        Err(EssError::CharacterRecordInvalid(_))
    ));

    // 7. Missing 0x14 player changeform rejected
    let no_player = SyntheticEssSpec {
        player_ref_payload: None,
        ..Default::default()
    };
    let np_parsed = parse_ess(&build_synthetic_ess(&no_player)).unwrap();
    assert!(!build_report(&np_parsed, None).coop_ready);
    assert!(matches!(
        extract_character_record(&np_parsed),
        Err(EssError::MissingPlayerCharacter(_))
    ));
}

#[test]
fn coop_proto_character_record_bounds_and_world_compat_composition() {
    let exe_sha = [0x11u8; 32];
    let p_hash = plugin_order_compat_hash(&["Skyrim.esm".into()], &["SE64Coop.esl".into()]);
    let w1 = world_compat_hash_with_exe(&exe_sha, &p_hash);
    let w2 = world_compat_hash_with_exe(&exe_sha, &p_hash);
    let w_diff = world_compat_hash_with_exe(&[0x22u8; 32], &p_hash);
    assert_eq!(w1, w2);
    assert_ne!(w1, w_diff);

    // Bad plugin_compat_hash length rejected by coop-proto validate
    let bad_hash = CharacterRecord {
        schema: 1,
        name: "Odin".into(),
        plugin_compat_hash: vec![1, 2, 3],
        ..Default::default()
    };
    assert!(coop_proto::validate::character_record(&bad_hash).is_err());

    // Oversized player_base_changeform rejected by coop-proto validate
    let bad_base = CharacterRecord {
        schema: 1,
        name: "Odin".into(),
        player_base_changeform: vec![0u8; coop_proto::validate::MAX_PLAYER_BASE_CHANGEFORM + 1],
        ..Default::default()
    };
    assert!(coop_proto::validate::character_record(&bad_base).is_err());
}

#[test]
fn sleeping_giant_inn_detection_by_cell_form_id_and_location_string() {
    // 1. Detected via interior cell FormID 0x000133C6 even with generic/localized header string.
    let by_cell = SyntheticEssSpec {
        player_location: "Schlafender Riese".into(),
        world_space_form_id: SLEEPING_GIANT_INN_CELL_FORM_ID,
        ..Default::default()
    };
    let parsed_cell = parse_ess(&build_synthetic_ess(&by_cell)).unwrap();
    let rep_cell = build_report(&parsed_cell, None);
    assert!(rep_cell.in_sleeping_giant_inn);
    assert!(is_sleeping_giant_inn_location(&rep_cell));
    let j = serde_json::to_value(&rep_cell).unwrap();
    assert_eq!(j["in_sleeping_giant_inn"], true);

    // 2. Detected via case-insensitive "Sleeping Giant Inn" header string.
    let by_name = SyntheticEssSpec {
        player_location: "sleeping giant inn".into(),
        world_space_form_id: 0x0000_003C,
        ..Default::default()
    };
    let parsed_name = parse_ess(&build_synthetic_ess(&by_name)).unwrap();
    let rep_name = build_report(&parsed_name, None);
    assert!(rep_name.in_sleeping_giant_inn);
    assert!(is_sleeping_giant_inn_location(&rep_name));

    // 3. Outside in Riverwood (Tamriel 0x3C) -> false.
    let outside = SyntheticEssSpec {
        player_location: "Riverwood".into(),
        world_space_form_id: 0x0000_003C,
        ..Default::default()
    };
    let parsed_out = parse_ess(&build_synthetic_ess(&outside)).unwrap();
    let rep_out = build_report(&parsed_out, None);
    assert!(!rep_out.in_sleeping_giant_inn);
    assert!(!is_sleeping_giant_inn_location(&rep_out));
    let j_out = serde_json::to_value(&rep_out).unwrap();
    assert_eq!(j_out["in_sleeping_giant_inn"], false);
}

proptest! {
    #![proptest_config(ProptestConfig::with_cases(1000))]

    #[test]
    fn arbitrary_bytes_never_panic(data in prop::collection::vec(any::<u8>(), 0..4096)) {
        let _ = parse_ess_with_limits(&data, 4 * 1024 * 1024);
    }

    #[test]
    fn mutated_valid_ess_never_panics(
        mutations in prop::collection::vec((0usize..2048, any::<u8>()), 1..16),
        truncate_to in proptest::option::of(0usize..2048),
    ) {
        let mut bytes = build_synthetic_ess(&SyntheticEssSpec::default());
        for (idx, val) in mutations {
            if !bytes.is_empty() {
                let pos = idx % bytes.len();
                bytes[pos] = val;
            }
        }
        if let Some(len) = truncate_to {
            bytes.truncate(len);
        }
        if let Ok(parsed) = parse_ess_with_limits(&bytes, 4 * 1024 * 1024) {
            let _ = build_report(&parsed, None);
            if let Ok(rec) = extract_character_record(&parsed) {
                prop_assert!(coop_proto::validate::character_record(&rec).is_ok());
            }
        }
    }

    #[test]
    fn lz4_arbitrary_input_never_panics(
        src in prop::collection::vec(any::<u8>(), 0..1024),
        expected in 0usize..8192,
    ) {
        let _ = lz4::decompress_block(&src, expected, 16384);
    }

    #[test]
    fn lz4_roundtrip_any_bytes(src in prop::collection::vec(any::<u8>(), 0..2048)) {
        let comp = lz4::compress_block(&src);
        let decomp = lz4::decompress_block(&comp, src.len(), 65536).unwrap();
        prop_assert_eq!(decomp, src);
    }

    #[test]
    fn transplant_roundtrip_arbitrary_names_levels_and_payload_sizes(
        char_name in "[A-Za-z][A-Za-z0-9 _-]{0,20}",
        char_level in 1u32..100u32,
        female in any::<bool>(),
        base_len in 16usize..512usize,
        ref_len in 32usize..4096usize,
        use_lz4 in any::<bool>(),
    ) {
        let world_spec = SyntheticEssSpec {
            compression: if use_lz4 { CompressionType::Lz4 } else { CompressionType::None },
            player_name: "WorldHost".into(),
            player_level: 1,
            player_location: "Sleeping Giant Inn".into(),
            player_race: "NordRace".into(),
            player_sex: 0,
            game_hour: 19.25,
            game_days_passed: 4.5,
            time_scale: 20.0,
            player_base_payload: Some(vec![0x11; 64]),
            player_ref_payload: Some(vec![0x22; 200]),
            ..Default::default()
        };
        let char_spec = SyntheticEssSpec {
            compression: CompressionType::Lz4,
            player_name: char_name.clone(),
            player_level: char_level,
            player_location: "Whiterun".into(),
            player_race: "BretonRace".into(),
            player_sex: u16::from(female),
            cur_exp: 123.5,
            player_base_payload: Some((0u8..=255).cycle().take(base_len).collect()),
            player_base_flags: 0x0000_0000,
            // Start with Default RefID 0x40003c so initial_cell_ref needs no remapping
            player_ref_payload: Some({
                let mut v = vec![0x40, 0x00, 0x3C];
                v.extend((1u8..=255).cycle().take(ref_len - 3));
                v
            }),
            player_ref_flags: 0xB000_0422,
            ..Default::default()
        };
        let world_raw = build_synthetic_ess(&world_spec);
        let char_raw = build_synthetic_ess(&char_spec);
        let world_parsed = parse_ess(&world_raw).unwrap();
        let char_rec = extract_character_record(&parse_ess(&char_raw).unwrap()).unwrap();

        let out = transplant_character_into_world_ess(
            &world_raw,
            &char_rec,
            &TransplantOptions::default(),
        )
        .unwrap();
        let extracted = extract_character_record(&out.parsed).unwrap();

        prop_assert_eq!(extracted.name, char_rec.name);
        prop_assert_eq!(extracted.level, char_rec.level);
        prop_assert_eq!(extracted.race_editor_id, char_rec.race_editor_id);
        prop_assert_eq!(
            extracted.app.as_ref().map(|a| a.female),
            char_rec.app.as_ref().map(|a| a.female)
        );
        prop_assert_eq!(extracted.player_base_changeform, char_rec.player_base_changeform);
        prop_assert_eq!(extracted.player_ref_changeform, char_rec.player_ref_changeform);
        prop_assert_eq!(extracted.player_base_change_flags, char_rec.player_base_change_flags);
        prop_assert_eq!(extracted.player_ref_change_flags, char_rec.player_ref_change_flags);

        // World state preserved identically
        prop_assert_eq!(out.parsed.header.player_location, world_parsed.header.player_location);
        prop_assert_eq!(out.parsed.player_location, world_parsed.player_location);
        prop_assert_eq!(out.parsed.game_hour, world_parsed.game_hour);
        prop_assert_eq!(out.parsed.game_days_passed, world_parsed.game_days_passed);
        prop_assert_eq!(out.parsed.time_scale, world_parsed.time_scale);
        prop_assert_eq!(out.parsed.global_data_table1, world_parsed.global_data_table1);
        prop_assert_eq!(out.parsed.global_data_table2, world_parsed.global_data_table2);
        prop_assert_eq!(out.parsed.global_data_table3, world_parsed.global_data_table3);
        prop_assert_eq!(out.parsed.change_form_count, world_parsed.change_form_count);
    }
}

/// Build a structurally valid Skyrim SE v12 `NPC_` (`0x00000007`) payload with flags `0x00000860`
/// (FACTIONS | FULLNAME | FACE) matching real Skyrim SE saves byte-for-byte in layout.
fn build_structured_npc_0x07(name: &str, faction_refs: &[([u8; 3], u8)], hair_color_ref: [u8; 3]) -> Vec<u8> {
    let mut out = Vec::new();
    // 0x40 FACTIONS: vsval count + (RefID, rank)
    out.push((faction_refs.len() as u8) << 2);
    for &(rid, rank) in faction_refs {
        out.extend_from_slice(&rid);
        out.push(rank);
    }
    // 0x20 FULLNAME: wstring
    out.extend_from_slice(&(name.len() as u16).to_le_bytes());
    out.extend_from_slice(name.as_bytes());
    // 0x800 FACE: present=1, hair_color RefID, skin u32, head_texture RefID, 1 headpart, has_morphs=0
    out.push(1);
    out.extend_from_slice(&hair_color_ref);
    out.extend_from_slice(&0x00A8_B0C6u32.to_le_bytes());
    out.extend_from_slice(&RefId::default_form(0x0003_B521));
    out.push(1u8 << 2); // 1 headpart
    out.extend_from_slice(&RefId::default_form(0x0005_162F));
    out.push(0); // has_morphs = 0
    out
}

#[test]
fn transplant_roundtrip_and_diff_prove_world_preserved_and_character_exact() {
    for compression in [CompressionType::Lz4, CompressionType::None] {
        let world_spec = SyntheticEssSpec {
            compression,
            save_number: 42,
            player_name: "WorldAnchor".into(),
            player_level: 1,
            player_location: "Sleeping Giant Inn".into(),
            game_date: "005.12.34".into(),
            player_race: "NordRace".into(),
            player_sex: 0,
            world_space_form_id: SLEEPING_GIANT_INN_CELL_FORM_ID,
            player_pos: [450.0, -320.0, 12.0],
            game_hour: 21.75,
            game_days_passed: 7.0,
            time_scale: 20.0,
            player_base_payload: Some(build_structured_npc_0x07(
                "WorldAnchor",
                &[(RefId::default_form(0x0009_E0C9), 0)],
                RefId::default_form(0x000A_042C),
            )),
            player_base_flags: 0x0000_0860,
            player_ref_payload: Some({
                let mut v = Vec::new();
                v.extend_from_slice(&RefId::default_form(SLEEPING_GIANT_INN_CELL_FORM_ID));
                for f in [450.0f32, -320.0, 12.0, 0.0, 0.0, 1.5] {
                    v.extend_from_slice(&f.to_le_bytes());
                }
                v.extend_from_slice(&[0x33; 100]);
                v
            }),
            player_ref_flags: 0xB000_0422,
            ..Default::default()
        };

        let char_spec = SyntheticEssSpec {
            compression: CompressionType::Lz4,
            save_number: 99,
            player_name: "LydiaTheBrave".into(),
            player_level: 27,
            player_location: "Whiterun".into(),
            game_date: "042.00.01".into(),
            player_race: "DarkElfRace".into(),
            player_sex: 1,
            cur_exp: 888.25,
            player_base_payload: Some(build_structured_npc_0x07(
                "LydiaTheBrave",
                &[(RefId::default_form(0x0009_E0C9), 0)],
                RefId::default_form(0x000A_042C),
            )),
            player_base_flags: 0x0000_0860,
            player_ref_payload: Some({
                let mut v = Vec::new();
                v.extend_from_slice(&RefId::default_form(0x0000_003C));
                for f in [1234.0f32, 5678.0, 90.0, 0.1, 0.0, 3.14] {
                    v.extend_from_slice(&f.to_le_bytes());
                }
                v.extend((0u8..=255).cycle().take(600));
                v
            }),
            player_ref_flags: 0xB000_0422,
            ..Default::default()
        };

        let world_raw = build_synthetic_ess(&world_spec);
        let char_raw = build_synthetic_ess(&char_spec);
        let world_parsed = parse_ess(&world_raw).unwrap();
        let char_rec = extract_character_record(&parse_ess(&char_raw).unwrap()).unwrap();

        let out = transplant_character_into_world_ess(
            &world_raw,
            &char_rec,
            &TransplantOptions::default(),
        )
        .expect("transplant must succeed");

        // Round-trip: extract_character(transplanted) matches original CharacterRecord
        let roundtrip = extract_character_record(&out.parsed).unwrap();
        assert_eq!(roundtrip.name, char_rec.name);
        assert_eq!(roundtrip.level, char_rec.level);
        assert_eq!(roundtrip.race_editor_id, char_rec.race_editor_id);
        assert_eq!(roundtrip.app.as_ref().map(|a| a.female), Some(true));
        assert_eq!(roundtrip.player_base_changeform, char_rec.player_base_changeform);
        assert_eq!(roundtrip.player_ref_changeform, char_rec.player_ref_changeform);
        assert_eq!(roundtrip.player_base_change_flags, char_rec.player_base_change_flags);
        assert_eq!(roundtrip.player_ref_change_flags, char_rec.player_ref_change_flags);

        // Diff vs world proves ONLY player header fields + 0x07 + 0x14 changed!
        let diff = diff_ess(&world_parsed, &out.parsed);
        assert!(diff.interchangeable);
        assert!(diff.plugin_compat_hash_equal);
        assert!(diff.plugin_list_equal);
        assert!(diff.esl_list_equal);
        assert_eq!(diff.save_number_a, diff.save_number_b);
        assert_eq!(diff.location_a, diff.location_b);
        assert_eq!(diff.playtime_a, diff.playtime_b);
        assert_eq!(diff.player_pos_distance, Some(0.0));
        assert_eq!(diff.game_hour_delta, Some(0.0));
        assert_eq!(diff.change_form_count_delta, 0);
        assert_eq!(diff.player_name_b, "LydiaTheBrave");
        assert_eq!(diff.player_level_b, 27);
        assert_eq!(diff.race_b, "DarkElfRace");
        assert_eq!(diff.player_ref_payload_equal, Some(false));
        assert_eq!(diff.player_base_payload_equal, Some(false));
        assert_eq!(out.parsed.global_data_table1, world_parsed.global_data_table1);
        assert_eq!(out.parsed.global_data_table2, world_parsed.global_data_table2);
        assert_eq!(out.parsed.global_data_table3, world_parsed.global_data_table3);
        assert!(build_report(&out.parsed, Some(&world_parsed.plugin_compat_hash)).coop_ready);
    }
}

#[test]
fn transplant_remaps_and_appends_form_id_array_indices() {
    // Source character references two non-Skyrim.esm FormIDs via FormIdArrayIndex:
    //   idx 1 -> 0x0401_7EBD (present in world at idx 3 -> must remap 1 -> 3)
    //   idx 2 -> 0x0403_1846 (absent in world -> must append at idx 4 -> remap 2 -> 4)
    let char_spec = SyntheticEssSpec {
        player_name: "SolstheimHero".into(),
        player_level: 15,
        form_ids: vec![0x0401_7EBD, 0x0403_1846, 0x0200_1234],
        player_base_payload: Some(build_structured_npc_0x07(
            "SolstheimHero",
            &[
                (RefId::default_form(0x0009_E0C9), 0),
                (RefId::form_id_array_index(1).unwrap(), 0),
                (RefId::form_id_array_index(2).unwrap(), 1),
            ],
            RefId::form_id_array_index(3).unwrap(),
        )),
        player_base_flags: 0x0000_0860,
        player_ref_payload: Some({
            let mut v = Vec::new();
            // initial_cell_ref points to source form_ids[0] = 0x0401_7EBD (index 1)
            v.extend_from_slice(&RefId::form_id_array_index(1).unwrap());
            v.extend_from_slice(&[0u8; 64]);
            v
        }),
        player_ref_flags: 0xB000_0422,
        ..Default::default()
    };

    // World save has a DIFFERENT formIDArray ordering and lacks 0x0403_1846 and 0x0200_1234!
    let world_spec = SyntheticEssSpec {
        player_name: "WorldHost".into(),
        form_ids: vec![0x0100_0800, 0xFE00_0001, 0x0401_7EBD],
        ..Default::default()
    };

    let char_raw = build_synthetic_ess(&char_spec);
    let world_raw = build_synthetic_ess(&world_spec);

    let char_rec = extract_character_record(&parse_ess(&char_raw).unwrap()).unwrap();
    assert_eq!(char_rec.source_form_id_map.len(), 3);

    let out = transplant_character_into_world_ess(
        &world_raw,
        &char_rec,
        &TransplantOptions::default(),
    )
    .unwrap();

    // 0x0401_7EBD reused at index 3; 0x0403_1846 & 0x0200_1234 appended at indices 4 and 5!
    assert_eq!(out.stats.form_id_array_count_before, 3);
    assert_eq!(out.stats.form_id_array_count_after, 5);
    assert_eq!(out.stats.appended_form_ids, vec![0x0403_1846, 0x0200_1234]);
    assert_eq!(out.stats.remapped_ref_ids, 4); // 3 in 0x07 + 1 in 0x14 initial_cell_ref
    assert_eq!(
        out.parsed.form_id_array,
        vec![0x0100_0800, 0xFE00_0001, 0x0401_7EBD, 0x0403_1846, 0x0200_1234]
    );

    // Every single RefID in transplanted 0x07 & 0x14 resolves to the EXACT same 32-bit FormID!
    let out_base = out.parsed.player_base_changeform.as_ref().unwrap();
    let offsets = locate_npc_ref_id_offsets(&out_base.data, out_base.change_flags).unwrap();
    let resolved_fids: Vec<u32> = offsets
        .iter()
        .map(|&off| {
            RefId::from_raw([out_base.data[off], out_base.data[off + 1], out_base.data[off + 2]])
                .resolve(&out.parsed.form_id_array)
                .unwrap()
        })
        .collect();
    assert!(resolved_fids.contains(&0x0009_E0C9));
    assert!(resolved_fids.contains(&0x0401_7EBD));
    assert!(resolved_fids.contains(&0x0403_1846));
    assert!(resolved_fids.contains(&0x0200_1234));

    let out_ref = out.parsed.player_ref_changeform.as_ref().unwrap();
    let init_cell_fid = RefId::from_raw([out_ref.data[0], out_ref.data[1], out_ref.data[2]])
        .resolve(&out.parsed.form_id_array)
        .unwrap();
    assert_eq!(init_cell_fid, 0x0401_7EBD);
}

#[test]
fn transplant_preserve_world_location_and_fail_closed_checks() {
    let world_init: Vec<u8> = {
        let mut v = Vec::new();
        v.extend_from_slice(&RefId::default_form(SLEEPING_GIANT_INN_CELL_FORM_ID));
        for f in [111.0f32, 222.0, 333.0, 0.0, 0.0, 2.0] {
            v.extend_from_slice(&f.to_le_bytes());
        }
        v
    };
    let mut world_ref = world_init.clone();
    world_ref.extend_from_slice(&[0x11; 64]);

    let mut char_ref = Vec::new();
    char_ref.extend_from_slice(&RefId::default_form(0x0000_003C));
    for f in [999.0f32, -888.0, 777.0, 0.5, 0.0, 1.0] {
        char_ref.extend_from_slice(&f.to_le_bytes());
    }
    char_ref.extend_from_slice(&[0xEE; 128]);

    let world_raw = build_synthetic_ess(&SyntheticEssSpec {
        player_ref_payload: Some(world_ref),
        ..Default::default()
    });
    let char_raw = build_synthetic_ess(&SyntheticEssSpec {
        player_name: "InnGuest".into(),
        player_ref_payload: Some(char_ref.clone()),
        ..Default::default()
    });

    // Preserve world location copies the 27-byte ACHR initial_data while keeping character's tail!
    let opts = TransplantOptions {
        preserve_world_location: true,
        ..Default::default()
    };
    let out = transplant_ess_into_world_ess(&world_raw, &char_raw, &opts).unwrap();
    assert!(out.stats.world_location_preserved);
    let out_ref_data = &out.parsed.player_ref_changeform.as_ref().unwrap().data;
    assert_eq!(&out_ref_data[..27], &world_init[..]);
    assert_eq!(&out_ref_data[27..], &char_ref[27..]);

    // Fail-closed on plugin_compat_hash mismatch unless explicitly overridden
    let mut mismatch_rec = extract_character_record(&parse_ess(&char_raw).unwrap()).unwrap();
    mismatch_rec.plugin_compat_hash = vec![0xFF; 32];
    assert!(matches!(
        transplant_character_into_world_ess(&world_raw, &mismatch_rec, &TransplantOptions::default()),
        Err(EssError::CompatHashMismatch { .. })
    ));
    let override_opts = TransplantOptions {
        allow_compat_mismatch: true,
        ..Default::default()
    };
    assert!(transplant_character_into_world_ess(&world_raw, &mismatch_rec, &override_opts).is_ok());

    // Fail-closed on empty changeforms
    let mut empty_rec = extract_character_record(&parse_ess(&char_raw).unwrap()).unwrap();
    empty_rec.player_ref_changeform.clear();
    assert!(matches!(
        transplant_character_into_world_ess(&world_raw, &empty_rec, &TransplantOptions::default()),
        Err(EssError::MissingPlayerCharacter(_))
    ));

    // rewrite_npc_fullname updates 0x07 name cleanly
    let base = build_structured_npc_0x07(
        "OldName",
        &[(RefId::default_form(0x0009_E0C9), 0)],
        RefId::default_form(0x000A_042C),
    );
    let renamed = rewrite_npc_fullname(&base, 0x0000_0860, "CoopHero").unwrap();
    assert!(locate_npc_ref_id_offsets(&renamed, 0x0000_0860).is_some());
    assert!(renamed.windows(8).any(|w| w == b"CoopHero"));
}
