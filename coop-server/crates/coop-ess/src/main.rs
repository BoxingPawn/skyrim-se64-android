//! `coop-ess` CLI — inspect, diff, and extract `CharacterRecord` protobufs from Skyrim SE v12 `.ess` saves.

use anyhow::{bail, Context, Result};
use clap::{Parser, Subcommand};
use coop_ess::{
    build_report, diff_ess, extract_character_record, parse_ess,
    transplant_character_into_world_ess, transplant_ess_into_world_ess, TransplantOptions,
};
use coop_proto::pb::CharacterRecord;
use prost::Message;
use std::fs;
use std::path::PathBuf;

#[derive(Parser)]
#[command(
    name = "coop-ess",
    version,
    about = "Skyrim SE v12 .ess save inspector, comparator, and CharacterRecord extractor"
)]
struct Cli {
    #[command(subcommand)]
    cmd: Command,
}

#[derive(Subcommand)]
enum Command {
    /// Inspect a Skyrim SE v12 .ess save and report health, plugins, location, and player changeforms.
    Inspect {
        /// Path to the .ess save file.
        save: PathBuf,
        /// Emit machine-readable JSON output.
        #[arg(long)]
        json: bool,
        /// Optional expected 64-hex plugin_compat_hash to verify compatibility.
        #[arg(long)]
        expect_compat: Option<String>,
    },
    /// Compare two Skyrim SE v12 .ess saves (e.g. Odin ARM64 vs Linux x86-64 interchange).
    Diff {
        /// First save file (A).
        save_a: PathBuf,
        /// Second save file (B).
        save_b: PathBuf,
        /// Emit machine-readable JSON output.
        #[arg(long)]
        json: bool,
    },
    /// Extract a validated coop_proto::CharacterRecord protobuf from a Skyrim SE v12 .ess save.
    ExtractCharacter {
        /// Path to the .ess save file.
        save: PathBuf,
        /// Output path for the encoded protobuf (.pb).
        #[arg(long)]
        out: PathBuf,
        /// Emit machine-readable JSON summary to stdout.
        #[arg(long)]
        json: bool,
    },
    /// Transplant a CharacterRecord (.pb) or character .ess into a world .ess snapshot.
    Transplant {
        /// Path to the target world .ess snapshot.
        world: PathBuf,
        /// Path to the CharacterRecord protobuf (.pb) (omit when using --from-char-ess).
        character_pb: Option<PathBuf>,
        /// Convenience shortcut: extract CharacterRecord directly from this .ess save.
        #[arg(long, value_name = "CHAR_ESS")]
        from_char_ess: Option<PathBuf>,
        /// Output path for the transplanted .ess save.
        #[arg(long)]
        out: PathBuf,
        /// Preserve the world save's 27-byte ACHR spawn cell/position/rotation in 0x00000014.
        #[arg(long)]
        preserve_world_location: bool,
        /// Keep the world save's header player metadata unchanged instead of updating from character.
        #[arg(long)]
        keep_world_header: bool,
        /// Allow transplanting even when plugin_compat_hash differs (testing only).
        #[arg(long)]
        allow_compat_mismatch: bool,
        /// Emit machine-readable JSON summary to stdout.
        #[arg(long)]
        json: bool,
    },
}

fn parse_hex32(s: &str) -> Result<[u8; 32]> {
    let raw = hex::decode(s.trim()).context("decode 64-hex compat hash")?;
    let arr: [u8; 32] = raw
        .try_into()
        .map_err(|_| anyhow::anyhow!("expected 64 hex chars (32 bytes)"))?;
    Ok(arr)
}

fn main() -> Result<()> {
    let cli = Cli::parse();
    match cli.cmd {
        Command::Inspect {
            save,
            json,
            expect_compat,
        } => {
            let bytes = fs::read(&save).with_context(|| format!("read {}", save.display()))?;
            let parsed = parse_ess(&bytes).with_context(|| format!("parse {}", save.display()))?;
            let expected = match &expect_compat {
                Some(h) => Some(parse_hex32(h)?),
                None => None,
            };
            let report = build_report(&parsed, expected.as_ref());

            if json {
                println!("{}", serde_json::to_string_pretty(&report)?);
            } else {
                println!("File: {}", save.display());
                println!(
                    "Status: {} (valid_header={}, exact_decompressed={})",
                    if report.coop_ready { "COOP-READY" } else { "NOT-READY" },
                    report.valid_header,
                    report.exact_decompressed_size
                );
                println!("SHA-256: {}", report.file_sha256);
                println!(
                    "Size: {} B raw -> {} B decompressed (compression={}, version={}, form_version={})",
                    report.file_size,
                    report.decompressed_body_size,
                    report.compression_type,
                    report.save_version,
                    report.form_version
                );
                println!(
                    "Character: {:?} | Level {} | Race {} ({}) | Save #{} | Playtime {} | Location {:?} (sleeping_giant_inn={})",
                    report.player_name,
                    report.player_level,
                    report.player_race,
                    report.player_sex,
                    report.save_number,
                    report.game_date,
                    report.player_location,
                    report.in_sleeping_giant_inn
                );
                if let Some(pl) = &report.player_location_detail {
                    println!(
                        "PlayerLocation: worldspace={:#010x} grid=({}, {}) pos=({:.3}, {:.3}, {:.3})",
                        pl.world_space_2_form_id.unwrap_or(0),
                        pl.coor_x,
                        pl.coor_y,
                        pl.pos[0],
                        pl.pos[1],
                        pl.pos[2]
                    );
                }
                if let (Some(h), Some(d), Some(ts)) =
                    (report.game_hour, report.game_days_passed, report.time_scale)
                {
                    println!(
                        "Calendar: game_hour={h:.4}, days_passed={d:.2}, timescale={ts:.1}"
                    );
                }
                println!(
                    "Plugins ({} regular, {} ESL): compat_hash={}",
                    report.plugin_count, report.esl_count, report.plugin_compat_hash
                );
                for (i, p) in report.plugins.iter().enumerate() {
                    println!("  [{i:02X}] {p}");
                }
                for (i, lp) in report.light_plugins.iter().enumerate() {
                    println!("  [FE:{i:03X}] {lp}");
                }
                println!(
                    "Tables: change_forms={}, form_id_array={}",
                    report.change_form_count, report.form_id_array_count
                );
                println!(
                    "PlayerCharacter 0x00000014 (ACHR): found={} size={} flags={} compressed={}",
                    report.player_ref_found,
                    report
                        .player_ref_size
                        .map(|n| format!("{n} B"))
                        .unwrap_or_else(|| "none".into()),
                    report
                        .player_ref_change_flags
                        .map(|f| format!("{f:#010x}"))
                        .unwrap_or_else(|| "none".into()),
                    report
                        .player_ref_compressed
                        .map(|c| c.to_string())
                        .unwrap_or_else(|| "none".into()),
                );
                println!(
                    "Player Base     0x00000007 (NPC_): found={} size={} flags={} compressed={}",
                    report.player_base_found,
                    report
                        .player_base_size
                        .map(|n| format!("{n} B"))
                        .unwrap_or_else(|| "none".into()),
                    report
                        .player_base_change_flags
                        .map(|f| format!("{f:#010x}"))
                        .unwrap_or_else(|| "none".into()),
                    report
                        .player_base_compressed
                        .map(|c| c.to_string())
                        .unwrap_or_else(|| "none".into()),
                );
                for w in &report.warnings {
                    println!("WARN: {w}");
                }
                for e in &report.errors {
                    println!("ERROR: {e}");
                }
            }

            if !report.coop_ready {
                bail!("save failed co-op readiness validation");
            }
        }
        Command::Diff {
            save_a,
            save_b,
            json,
        } => {
            let bytes_a = fs::read(&save_a).with_context(|| format!("read {}", save_a.display()))?;
            let bytes_b = fs::read(&save_b).with_context(|| format!("read {}", save_b.display()))?;
            let parsed_a = parse_ess(&bytes_a).with_context(|| format!("parse {}", save_a.display()))?;
            let parsed_b = parse_ess(&bytes_b).with_context(|| format!("parse {}", save_b.display()))?;
            let diff = diff_ess(&parsed_a, &parsed_b);

            if json {
                println!("{}", serde_json::to_string_pretty(&diff)?);
            } else {
                println!("Save A: {}", save_a.display());
                println!("Save B: {}", save_b.display());
                println!(
                    "Interchangeable: {} (compat_hash_equal={}, plugins_equal={}, esls_equal={})",
                    diff.interchangeable,
                    diff.plugin_compat_hash_equal,
                    diff.plugin_list_equal,
                    diff.esl_list_equal
                );
                println!(
                    "Save #: {} -> {} | Name: {:?} -> {:?} | Level: {} -> {} | Race: {} -> {}",
                    diff.save_number_a,
                    diff.save_number_b,
                    diff.player_name_a,
                    diff.player_name_b,
                    diff.player_level_a,
                    diff.player_level_b,
                    diff.race_a,
                    diff.race_b
                );
                println!(
                    "Playtime: {} -> {} | Location: {:?} -> {:?}",
                    diff.playtime_a, diff.playtime_b, diff.location_a, diff.location_b
                );
                println!(
                    "Raw size: {} -> {} B (delta {:+} B) | Decompressed: {} -> {} B (delta {:+} B)",
                    diff.file_size_a,
                    diff.file_size_b,
                    diff.file_size_delta,
                    diff.decompressed_size_a,
                    diff.decompressed_size_b,
                    diff.decompressed_size_delta
                );
                println!(
                    "ChangeForms: {} -> {} (delta {:+}) | FormIDArray: {} -> {}",
                    diff.change_form_count_a,
                    diff.change_form_count_b,
                    diff.change_form_count_delta,
                    diff.form_id_array_count_a,
                    diff.form_id_array_count_b
                );
                if let (Some(pa), Some(pb), Some(dist)) =
                    (diff.player_pos_a, diff.player_pos_b, diff.player_pos_distance)
                {
                    println!(
                        "Player pos: ({:.3}, {:.3}, {:.3}) -> ({:.3}, {:.3}, {:.3}) (distance {:.3} u)",
                        pa[0], pa[1], pa[2], pb[0], pb[1], pb[2], dist
                    );
                }
                if let (Some(ha), Some(hb), Some(dh)) =
                    (diff.game_hour_a, diff.game_hour_b, diff.game_hour_delta)
                {
                    println!("GameHour: {ha:.4} -> {hb:.4} (delta {dh:+.4} h)");
                }
                println!(
                    "0x14 (ACHR): {} -> {} (delta {}, equal={})",
                    diff.player_ref_size_a
                        .map(|n| format!("{n} B"))
                        .unwrap_or_else(|| "none".into()),
                    diff.player_ref_size_b
                        .map(|n| format!("{n} B"))
                        .unwrap_or_else(|| "none".into()),
                    diff.player_ref_size_delta
                        .map(|d| format!("{d:+} B"))
                        .unwrap_or_else(|| "n/a".into()),
                    diff.player_ref_payload_equal
                        .map(|e| e.to_string())
                        .unwrap_or_else(|| "n/a".into()),
                );
                println!(
                    "0x07 (NPC_): {} -> {} (delta {}, equal={})",
                    diff.player_base_size_a
                        .map(|n| format!("{n} B"))
                        .unwrap_or_else(|| "none".into()),
                    diff.player_base_size_b
                        .map(|n| format!("{n} B"))
                        .unwrap_or_else(|| "none".into()),
                    diff.player_base_size_delta
                        .map(|d| format!("{d:+} B"))
                        .unwrap_or_else(|| "n/a".into()),
                    diff.player_base_payload_equal
                        .map(|e| e.to_string())
                        .unwrap_or_else(|| "n/a".into()),
                );
            }
        }
        Command::ExtractCharacter { save, out, json } => {
            let bytes = fs::read(&save).with_context(|| format!("read {}", save.display()))?;
            let parsed = parse_ess(&bytes).with_context(|| format!("parse {}", save.display()))?;
            let rec = extract_character_record(&parsed)?;
            let encoded = rec.encode_to_vec();
            if let Some(parent) = out.parent() {
                if !parent.as_os_str().is_empty() {
                    fs::create_dir_all(parent)?;
                }
            }
            fs::write(&out, &encoded).with_context(|| format!("write {}", out.display()))?;

            if json {
                let summary = serde_json::json!({
                    "out": out.display().to_string(),
                    "encoded_bytes": encoded.len(),
                    "name": rec.name,
                    "level": rec.level,
                    "race_editor_id": rec.race_editor_id,
                    "female": rec.app.as_ref().map(|a| a.female).unwrap_or(false),
                    "location_name": rec.location_name,
                    "plugin_compat_hash": hex::encode(&rec.plugin_compat_hash),
                    "solo_origin_sha": hex::encode(&rec.solo_origin_sha),
                    "player_ref_bytes": rec.player_ref_changeform.len(),
                    "player_base_bytes": rec.player_base_changeform.len(),
                    "validated": true
                });
                println!("{}", serde_json::to_string_pretty(&summary)?);
            } else {
                println!(
                    "Extracted validated CharacterRecord ({} B protobuf) -> {}",
                    encoded.len(),
                    out.display()
                );
                println!(
                    "  name={:?} level={} race={} location={:?} 0x14={} B 0x07={} B compat={}",
                    rec.name,
                    rec.level,
                    rec.race_editor_id,
                    rec.location_name,
                    rec.player_ref_changeform.len(),
                    rec.player_base_changeform.len(),
                    hex::encode(&rec.plugin_compat_hash)
                );
            }
        }
        Command::Transplant {
            world,
            character_pb,
            from_char_ess,
            out,
            preserve_world_location,
            keep_world_header,
            allow_compat_mismatch,
            json,
        } => {
            if character_pb.is_some() == from_char_ess.is_some() {
                bail!("provide exactly one of <character_pb> or --from-char-ess <char.ess>");
            }
            let world_bytes =
                fs::read(&world).with_context(|| format!("read {}", world.display()))?;
            let opts = TransplantOptions {
                update_header_metadata: !keep_world_header,
                allow_compat_mismatch,
                preserve_world_location,
                output_compression: None,
            };
            let result = if let Some(char_ess_path) = from_char_ess {
                let char_bytes = fs::read(&char_ess_path)
                    .with_context(|| format!("read {}", char_ess_path.display()))?;
                transplant_ess_into_world_ess(&world_bytes, &char_bytes, &opts)
                    .context("transplant character from .ess")?
            } else {
                let pb_path = character_pb.expect("checked above");
                let pb_bytes =
                    fs::read(&pb_path).with_context(|| format!("read {}", pb_path.display()))?;
                let rec = CharacterRecord::decode(&pb_bytes[..])
                    .with_context(|| format!("decode CharacterRecord {}", pb_path.display()))?;
                transplant_character_into_world_ess(&world_bytes, &rec, &opts)
                    .context("transplant CharacterRecord into world .ess")?
            };

            if let Some(parent) = out.parent() {
                if !parent.as_os_str().is_empty() {
                    fs::create_dir_all(parent)?;
                }
            }
            fs::write(&out, &result.bytes).with_context(|| format!("write {}", out.display()))?;

            if json {
                let summary = serde_json::json!({
                    "out": out.display().to_string(),
                    "stats": result.stats,
                    "player_name": result.parsed.header.player_name,
                    "player_level": result.parsed.header.player_level,
                    "player_race": result.parsed.header.player_race_editor_id,
                    "player_sex": result.parsed.header.sex_label(),
                    "player_location": result.parsed.header.player_location,
                    "plugin_compat_hash": hex::encode(result.parsed.plugin_compat_hash),
                    "validated": true,
                });
                println!("{}", serde_json::to_string_pretty(&summary)?);
            } else {
                println!(
                    "Transplanted character -> {} ({} B raw, {} B decompressed, compression={})",
                    out.display(),
                    result.stats.output_size,
                    result.stats.decompressed_body_size,
                    result.stats.compression_type
                );
                println!(
                    "  Header: name={:?} level={} race={} ({}) location={:?}",
                    result.parsed.header.player_name,
                    result.parsed.header.player_level,
                    result.parsed.header.player_race_editor_id,
                    result.parsed.header.sex_label(),
                    result.parsed.header.player_location
                );
                println!(
                    "  0x07 (NPC_): {} -> {} B | 0x14 (ACHR): {} -> {} B | remapped_refs={} | form_id_array: {} -> {} (+{})",
                    result.stats.player_base_old_len,
                    result.stats.player_base_new_len,
                    result.stats.player_ref_old_len,
                    result.stats.player_ref_new_len,
                    result.stats.remapped_ref_ids,
                    result.stats.form_id_array_count_before,
                    result.stats.form_id_array_count_after,
                    result.stats.appended_form_ids.len()
                );
                for w in &result.stats.warnings {
                    println!("  WARN: {w}");
                }
            }
        }
    }
    Ok(())
}
