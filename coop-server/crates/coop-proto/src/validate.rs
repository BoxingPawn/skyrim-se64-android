//! Input hardening: string lengths, finite/bounded floats, blob sizes, enum ranges.

use crate::datagram::{Body, Datagram, PlayerState};
use crate::msg::Msg;
use crate::pb;

pub const MAX_NAME: usize = 24;
pub const MAX_CHAT: usize = 256;
pub const MAX_COORD: f32 = 1.0e6;
pub const MAX_FACEGEN: usize = 2048;
pub const MAX_REPEATED: usize = 256;
pub const MAX_SNAPSHOT_QUESTS: usize = 4096;
pub const MAX_WORLD_NAME: usize = 32;
pub const MAX_SHORT_TEXT: usize = 64;
/// Max items in a CharacterRecord inventory / perk / spell list.
pub const MAX_RECORD_LIST: usize = 8192;
pub const MAX_ITEM_EXTRA: usize = 1024;
/// Max raw uncompressed `PlayerCharacter` (`0x00000014`, ACHR) changeform payload in a `CharacterRecord`.
pub const MAX_PLAYER_REF_CHANGEFORM: usize = 512 * 1024;
/// Max raw uncompressed base `Player` (`0x00000007`, NPC_) changeform payload in a `CharacterRecord`.
pub const MAX_PLAYER_BASE_CHANGEFORM: usize = 64 * 1024;
/// BG3 shared co-op dialogue bounds.
pub const MAX_DIALOGUE_NPC_NAME: usize = 64;
pub const MAX_DIALOGUE_LISTENERS: usize = 8;
pub const MAX_DIALOGUE_SUBTITLE: usize = 512;
pub const MAX_DIALOGUE_PROMPT: usize = 160;
pub const MAX_DIALOGUE_CHOICES: usize = 16;
/// Equipment, appearance & animation event sync bounds.
pub const MAX_ARMOR_SLOTS: usize = 32;
pub const MAX_HEAD_PARTS: usize = 16;
pub const MAX_TINT_COLORS: usize = 64;
pub const MAX_APPEARANCE_NAME: usize = 64;
pub const MAX_ANIM_EVENT_ID: u32 = 1024;

#[derive(Debug, thiserror::Error, PartialEq, Eq)]
#[error("invalid: {0}")]
pub struct Invalid(pub &'static str);

fn coord(v: f32) -> Result<(), Invalid> {
    if v.is_finite() && v.abs() <= MAX_COORD {
        Ok(())
    } else {
        Err(Invalid("coordinate out of range"))
    }
}
fn finite(v: f32) -> Result<(), Invalid> {
    if v.is_finite() { Ok(()) } else { Err(Invalid("non-finite float")) }
}
fn vec3(v: &Option<pb::Vec3>) -> Result<(), Invalid> {
    if let Some(v) = v {
        coord(v.x)?;
        coord(v.y)?;
        coord(v.z)?;
    }
    Ok(())
}
fn text(s: &str, max: usize) -> Result<(), Invalid> {
    if s.len() > max {
        return Err(Invalid("string too long"));
    }
    if s.chars().any(|c| c.is_control()) {
        return Err(Invalid("control character"));
    }
    Ok(())
}
fn rep<T>(v: &[T], max: usize) -> Result<(), Invalid> {
    if v.len() > max { Err(Invalid("too many items")) } else { Ok(()) }
}
fn sha(v: &[u8]) -> Result<(), Invalid> {
    if v.len() == 32 { Ok(()) } else { Err(Invalid("sha256 must be 32 bytes")) }
}
fn stage(s: u32) -> Result<(), Invalid> {
    if s > u16::MAX as u32 { Err(Invalid("stage out of range")) } else { Ok(()) }
}

pub fn display_name(s: &str) -> Result<(), Invalid> {
    if s.trim().is_empty() {
        return Err(Invalid("empty name"));
    }
    text(s, MAX_NAME)
}

/// World names: 1..=32 chars of [a-z0-9_-] (they become directory names).
pub fn world_name(s: &str) -> Result<(), Invalid> {
    if s.is_empty()
        || s.len() > MAX_WORLD_NAME
        || !s.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-' || b == b'_')
    {
        return Err(Invalid("bad world name"));
    }
    Ok(())
}

pub fn player_state(s: &PlayerState) -> Result<(), Invalid> {
    for v in s.pos {
        coord(v)?;
    }
    finite(s.rot_z)?;
    finite(s.rot_x)?;
    if s.health_pct > 10000 || s.magicka_pct > 10000 || s.stamina_pct > 10000 {
        return Err(Invalid("percent > 100"));
    }
    Ok(())
}

pub fn datagram(d: &Datagram) -> Result<(), Invalid> {
    match &d.body {
        Body::PlayerState(s) => player_state(s),
        Body::NpcState(v) => v.iter().try_for_each(|e| player_state(&e.state)),
        Body::VoiceFrame(v) => {
            if v.payload.is_empty() || v.payload.len() > crate::datagram::MAX_VOICE_PAYLOAD {
                return Err(Invalid("voice payload size out of range"));
            }
            Ok(())
        }
        _ => Ok(()),
    }
}

fn appearance(a: &pb::CharacterAppearance) -> Result<(), Invalid> {
    finite(a.weight)?;
    finite(a.height)?;
    if a.facegen_morphs.len() > MAX_FACEGEN {
        return Err(Invalid("facegen blob too large"));
    }
    rep(&a.tint_colors, MAX_TINT_COLORS)?;
    rep(&a.head_parts, MAX_HEAD_PARTS)?;
    text(&a.name, MAX_APPEARANCE_NAME)
}

pub fn character_record(r: &pb::CharacterRecord) -> Result<(), Invalid> {
    text(&r.name, MAX_NAME)?;
    if let Some(a) = &r.app {
        appearance(a)?;
    }
    if let Some(eq) = &r.equipped {
        rep(&eq.armor, MAX_ARMOR_SLOTS)?;
    }
    finite(r.xp)?;
    rep(&r.av, MAX_RECORD_LIST)?;
    for av in &r.av {
        finite(av.base)?;
        finite(av.permanent)?;
    }
    rep(&r.perks, MAX_RECORD_LIST)?;
    rep(&r.spells, MAX_RECORD_LIST)?;
    rep(&r.shouts, MAX_RECORD_LIST)?;
    rep(&r.words, MAX_RECORD_LIST)?;
    rep(&r.items, MAX_RECORD_LIST)?;
    rep(&r.known_recipes, MAX_RECORD_LIST)?;
    for it in &r.items {
        if it.extra.len() > MAX_ITEM_EXTRA {
            return Err(Invalid("item extra too large"));
        }
    }
    vec3(&r.last_pos)?;
    if !r.solo_origin_sha.is_empty() {
        sha(&r.solo_origin_sha)?;
    }
    text(&r.location_name, MAX_SHORT_TEXT)?;
    text(&r.race_editor_id, MAX_SHORT_TEXT)?;
    if !r.plugin_compat_hash.is_empty() {
        sha(&r.plugin_compat_hash)?;
    }
    if r.player_ref_changeform.len() > MAX_PLAYER_REF_CHANGEFORM {
        return Err(Invalid("player_ref_changeform too large"));
    }
    if r.player_base_changeform.len() > MAX_PLAYER_BASE_CHANGEFORM {
        return Err(Invalid("player_base_changeform too large"));
    }
    rep(&r.source_form_id_map, MAX_RECORD_LIST)?;
    for entry in &r.source_form_id_map {
        if entry.index == 0 || entry.index > 0x003F_FFFF {
            return Err(Invalid("source_form_id_map index out of range"));
        }
    }
    Ok(())
}

/// Validate any message received from a client.
pub fn message(m: &Msg) -> Result<(), Invalid> {
    match m {
        Msg::Hello(h) => {
            display_name(&h.display_name)?;
            text(&h.platform, MAX_SHORT_TEXT)?;
            text(&h.build_id, MAX_SHORT_TEXT)?;
            text(&h.device_model, MAX_SHORT_TEXT)?;
            if h.device_score > u16::MAX as u32 {
                return Err(Invalid("device_score out of range"));
            }
            if !h.world.is_empty() {
                world_name(&h.world)?;
            }
            sha(&h.world_compat_hash).map_err(|_| Invalid("world_compat_hash must be 32 bytes"))?;
            match &h.credential {
                Some(pb::hello::Credential::InviteToken(t)) if !t.is_empty() => text(t, 128),
                Some(pb::hello::Credential::PlayerToken(t)) if t.len() == 32 => Ok(()),
                Some(pb::hello::Credential::HostToken(t)) if !t.is_empty() => text(t, 256),
                _ => Err(Invalid("missing or malformed credential")),
            }
        }
        Msg::Chat(c) => {
            if c.text.is_empty() {
                return Err(Invalid("empty chat"));
            }
            text(&c.text, MAX_CHAT)
        }
        Msg::Ping(p) => vec3(&p.pos),
        Msg::CharacterAppearance(a) => appearance(a),
        Msg::Equipment(e) => rep(&e.armor, MAX_ARMOR_SLOTS),
        Msg::SpellCast(s) => {
            if s.hand > 3 || s.phase > 2 {
                return Err(Invalid("enum out of range"));
            }
            vec3(&s.target_pos)
        }
        Msg::AnimEvent(a) => {
            if a.event_id > MAX_ANIM_EVENT_ID {
                return Err(Invalid("event_id out of range"));
            }
            Ok(())
        }
        Msg::HitRequest(h) => {
            finite(h.damage_local_estimate)?;
            if !(0.0..=1.0e6).contains(&h.damage_local_estimate) {
                return Err(Invalid("damage out of range"));
            }
            Ok(())
        }
        Msg::PlayerHit(h) => {
            finite(h.damage)?;
            if !(0.0..=1.0e6).contains(&h.damage) {
                return Err(Invalid("damage out of range"));
            }
            Ok(())
        }
        Msg::HealthUpdate(h) => {
            finite(h.health)?;
            finite(h.health_max)
        }
        Msg::PlayerDowned(d) => vec3(&d.pos),
        Msg::ReviveDone(r) => {
            finite(r.health_pct)?;
            if !(0.0..=1.0).contains(&r.health_pct) {
                return Err(Invalid("health_pct out of range"));
            }
            Ok(())
        }
        Msg::CellChange(c) => {
            vec3(&c.pos)?;
            finite(c.rot_z)
        }
        Msg::ActivateRequest(a) => {
            if a.kind > 3 { Err(Invalid("enum out of range")) } else { Ok(()) }
        }
        Msg::ContainerDelta(c) => {
            rep(&c.items, MAX_REPEATED)?;
            if c.items.iter().any(|i| i.extra.len() > MAX_ITEM_EXTRA) {
                return Err(Invalid("item extra too large"));
            }
            Ok(())
        }
        Msg::ContainerLease(c) => rep(&c.contents, MAX_RECORD_LIST),
        Msg::DropItem(d) => vec3(&d.pos),
        Msg::QuestObjective(o) => {
            if o.state > 2 { Err(Invalid("enum out of range")) } else { Ok(()) }
        }
        Msg::QuestStage(q) => stage(q.stage),
        Msg::QuestStageRequest(q) => {
            stage(q.stage)?;
            text(&q.reason, MAX_SHORT_TEXT)
        }
        Msg::GlobalVar(g) => finite(g.value),
        Msg::RefState(r) => vec3(&r.pos),
        Msg::QuestSnapshot(s) => quest_snapshot(s),
        Msg::WorldTime(w) => world_time(w),
        Msg::LiveState(l) => {
            rep(&l.npcs, MAX_RECORD_LIST)?;
            rep(&l.refs, MAX_RECORD_LIST)?;
            rep(&l.scenes, MAX_REPEATED)?;
            for n in &l.npcs {
                vec3(&n.pos)?;
                finite(n.rot_z)?;
                finite(n.health_pct)?;
            }
            for r in &l.refs {
                vec3(&r.pos)?;
            }
            if let Some(t) = &l.time {
                world_time(t)?;
            }
            if let Some(q) = &l.quests {
                quest_snapshot(q)?;
            }
            Ok(())
        }
        Msg::SnapshotUploadBegin(b) => {
            sha(&b.sha)?;
            rep(&b.net_ids, 1 << 20)?;
            if let Some(t) = &b.game_time {
                finite(t.game_hour)?;
            }
            Ok(())
        }
        Msg::SnapshotRequest(r) => {
            if !r.have_sha.is_empty() {
                sha(&r.have_sha)?;
            }
            Ok(())
        }
        Msg::SnapshotBad(b) => text(&b.detail, MAX_CHAT),
        Msg::BulkHeader(h) => {
            if !h.sha256.is_empty() {
                sha(&h.sha256)?;
            }
            Ok(())
        }
        Msg::CharacterUpload(u) => match &u.rec {
            Some(r) => character_record(r),
            None => Err(Invalid("missing record")),
        },
        Msg::CharacterRecord(r) => character_record(r),
        Msg::RequestJoin(r) => {
            if r.world.is_empty() { Ok(()) } else { world_name(&r.world) }
        }
        Msg::ItemGrant(g) => {
            if g.target_player_id == 0 {
                return Err(Invalid("missing target_player_id"));
            }
            if g.count <= 0 || g.count > 1_000_000 {
                return Err(Invalid("grant count out of range"));
            }
            if g.extra.len() > MAX_ITEM_EXTRA {
                return Err(Invalid("item extra too large"));
            }
            if pb::GrantSource::try_from(g.source).is_err() {
                return Err(Invalid("enum out of range"));
            }
            Ok(())
        }
        Msg::ItemGrantAck(a) => {
            if a.grant_id == 0 {
                return Err(Invalid("grant_id must be > 0"));
            }
            Ok(())
        }
        Msg::LeashWarning(w) => vec3(&w.group_pos),
        Msg::LeashCleared(_) => Ok(()),
        Msg::JoinGroupOffer(o) => vec3(&o.target_pos),
        Msg::DialogueSessionStart(d) => {
            text(&d.npc_name, MAX_DIALOGUE_NPC_NAME)?;
            rep(&d.listener_player_ids, MAX_DIALOGUE_LISTENERS)
        }
        Msg::DialogueLine(d) => text(&d.subtitle_text, MAX_DIALOGUE_SUBTITLE),
        Msg::DialogueChoices(d) => {
            rep(&d.choices, MAX_DIALOGUE_CHOICES)?;
            for c in &d.choices {
                text(&c.prompt_text, MAX_DIALOGUE_PROMPT)?;
            }
            Ok(())
        }
        Msg::DialogueVote(_) => Ok(()),
        Msg::DialogueChoicePicked(d) => text(&d.prompt_text, MAX_DIALOGUE_PROMPT),
        Msg::DialogueListenToggle(_) => Ok(()),
        Msg::DialogueSessionEnd(_) => Ok(()),
        _ => Ok(()),
    }
}

fn world_time(w: &pb::WorldTime) -> Result<(), Invalid> {
    finite(w.game_hour)?;
    finite(w.timescale)?;
    if !(0.0..=24.0).contains(&w.game_hour) || !(0.0..=1.0e4).contains(&w.timescale) {
        return Err(Invalid("world time out of range"));
    }
    Ok(())
}

fn quest_snapshot(s: &pb::QuestSnapshot) -> Result<(), Invalid> {
    rep(&s.quests, MAX_SNAPSHOT_QUESTS)?;
    s.quests.iter().try_for_each(|q| {
        rep(&q.done_stages, MAX_REPEATED)?;
        rep(&q.objectives, MAX_REPEATED)
    })
}
