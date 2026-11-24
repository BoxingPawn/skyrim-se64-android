#!/usr/bin/env python3
"""Clean-room, byte-reproducible ESL-flagged TES4 plugin generator for SE64Coop.esp.

Produces a complete Phase C4a/C3 Skyrim SE (TES4 v1.70, form version 44,
flags=0x00000200 ESL/Light) plugin with vanilla master `Skyrim.esm` only
and ZERO copyrighted game bytes.

On-disk FormIDs use master index `0x01` (`0x01000800..0x01000873`, matching
`MAST = Skyrim.esm` at master index `0x00`) so Skyrim SE maps every record
into the plugin's ESL runtime FormID slot (`0xFE0xx800..0xFE0xx873`).

Record table (37 records across 8 top-level GRUPs, all ESL local IDs 0x800..0x873):
  KYWD (formType 0x04):
    - 0x800  SE64CoopDowned           (downed/bleedout state keyword)
    - 0x801  SE64CoopProxy            (remote player proxy marker keyword)
    - 0x802  SE64CoopAnchor           (headless world-host anchor keyword)
  GLOB (formType 0x09):
    - 0x810  SE64CoopJoinRequested    (COOP-PLAN §6.3 global-flag join fallback)
    - 0x811  SE64CoopActive           (1 while connected to a co-op world)
    - 0x812  SE64CoopLeadSlot         (current region lead slot index)
    - 0x813  SE64CoopLeaveRequested   (global-flag leave fallback)
    - 0x814  SE64CoopGiveUpRequested  (downed give-up flag)
    - 0x815  SE64CoopReviveTargetSlot (target player slot for revive)
    - 0x816  SE64CoopLeashFrozen      (1 when outside shared region)
    - 0x817  SE64CoopWorldEpoch       (current lease epoch diagnostic)
  MGEF (formType 0x12):
    - 0x818  SE64CoopReviveEffect     (Restoration concentration target-actor revive channel)
    - 0x819  SE64CoopDownedEffect     (constant-effect downed/bleedout marker)
  SPEL (formType 0x16):
    - 0x820  SE64CoopReviveAlly       ("Revive Companion", Restoration 3s concentration spell)
  SCRL (formType 0x17):
    - 0x821  SE64CoopReviveScroll     ("Scroll of Revive Companion", val=50, wt=0.5)
  ACTI (formType 0x18):
    - 0x830  SE64CoopGuestbook        ("Co-op Guestbook", Sleeping Giant Inn join activator)
  NPC_ (formType 0x2b):
    - 0x860..0x873  SE64CoopPuppet_<Race>_<M|F>  (all 10 playable races x Male/Female,
                    with DOFT FarmClothesOutfit01, per-race vanilla PNAM headparts,
                    HCLF hair color, QNAM skin tone, NAM9/NAMA face data, and
                    ACBS IsCharGenFacePreset flag to prevent the dark-face bug)
    - 0x890..0x893  SE64CoopPuppet_Slot0..Slot3  (4 per-slot mutable NPC_ bases so
                    each remote player gets independent TESNPC appearance/name)
  QUST (formType 0x4d):
    - 0x840  SE64CoopController       (Start Game Enabled + Run Once, priority 50)

Usage:
  python3 gen_se64coop_esp.py --out /path/to/SE64Coop.esp [--verify]
  python3 gen_se64coop_esp.py --out /path/to/SE64Coop.esp --manifest-json manifest.json
  python3 gen_se64coop_esp.py --c-header coop_esp_formids64.h
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from dataclasses import dataclass
from pathlib import Path

TES4_FLAG_ESL = 0x00000200
TES4_FORM_VERSION = 44  # Skyrim SE form version 44
TES4_HEADER_VERSION = 1.70
MASTER_NAME = 'Skyrim.esm'
LOCAL_MASTER_INDEX = 1  # MAST[0] = Skyrim.esm => plugin's own records use high byte 0x01

# Skyrim SE TESForm::formType (+0x1a) enum values
FORM_TYPE_BYTES: dict[str, int] = {
    'KYWD': 0x04,
    'GLOB': 0x09,
    'MGEF': 0x12,
    'SPEL': 0x16,
    'SCRL': 0x17,
    'ACTI': 0x18,
    'NPC_': 0x2B,
    'QUST': 0x4D,
}

# Clean-room ESL local FormIDs (0x00000800..0x00000FFF are legal in ESL plugins).
# Existing FormIDs 0x800..0x840 are strictly preserved.
FORM_KYWD_DOWNED = 0x00000800
FORM_KYWD_PROXY = 0x00000801
FORM_KYWD_ANCHOR = 0x00000802

FORM_GLOB_JOIN_REQ = 0x00000810
FORM_GLOB_ACTIVE = 0x00000811
FORM_GLOB_LEAD_SLOT = 0x00000812
FORM_GLOB_LEAVE_REQ = 0x00000813
FORM_GLOB_GIVE_UP_REQ = 0x00000814
FORM_GLOB_REVIVE_TARGET_SLOT = 0x00000815
FORM_GLOB_LEASH_FROZEN = 0x00000816
FORM_GLOB_WORLD_EPOCH = 0x00000817

FORM_MGEF_REVIVE = 0x00000818
FORM_MGEF_DOWNED = 0x00000819

FORM_SPEL_REVIVE_ALLY = 0x00000820
FORM_SCRL_REVIVE_SCROLL = 0x00000821

FORM_ACTI_GUESTBOOK = 0x00000830
FORM_QUST_CONTROLLER = 0x00000840

FORM_NPC_PUPPET_BASE = 0x00000860
FORM_NPC_PUPPET_SLOT_BASE = 0x00000890
NUM_PUPPET_SLOTS = 4
NEXT_OBJECT_ID = 0x000008A0

# Vanilla Skyrim.esm (master index 0x00) FormIDs referenced cleanly by ID only.
VANILLA_FACT_PLAYER = 0x00000DB1       # PlayerFaction
VANILLA_CLAS_WARRIOR1H = 0x00013176    # CombatWarrior1H
VANILLA_EQUP_EITHER_HAND = 0x00013F44  # EitherHand
VANILLA_OTFT_FARM_CLOTHES01 = 0x0001DC10  # FarmClothesOutfit01 (ClothesFarmClothes01 + ClothesFarmBoots01)

# Vanilla Skyrim.esm clutter mesh paths (verified present in Skyrim - Meshes0.bsa).
VANILLA_MESH_LEDGER = r'Clutter\Quest\TGRBusinessLedger.nif'
VANILLA_MESH_SCROLL = r'Clutter\Common\Scroll01.nif'

# All 10 playable vanilla Skyrim races (in canonical puppet order 0x860..0x873).
PLAYABLE_RACES: tuple[tuple[str, int], ...] = (
    ('Nord', 0x00013746),
    ('Imperial', 0x00013744),
    ('Breton', 0x00013741),
    ('Redguard', 0x00013748),
    ('DarkElf', 0x00013742),
    ('HighElf', 0x00013743),
    ('WoodElf', 0x00013749),
    ('Orc', 0x00013747),
    ('Khajiit', 0x00013745),
    ('Argonian', 0x00013740),
)

# Verified vanilla Skyrim.esm per-(race_name, sex) default appearance defaults:
#   (hair_color_clfm_fid, skin_rgb_qnam, (head_hdpt, mouth_hdpt, eyes_hdpt, hair_hdpt, brows_hdpt))
# All FormIDs independently verified in Skyrim.esm RACE default HEAD + Preset01 records.
# Hair/brows omitted (0) only where a beast race has none in vanilla.
VANILLA_RACE_APPEARANCE: dict[tuple[str, str], tuple[int, tuple[float, float, float], tuple[int, ...]]] = {
    ('Nord', 'M'):      (0x000A042C, (0.7765, 0.6902, 0.6588), (0x0005162F, 0x00051631, 0x00024244, 0x00051507, 0x00051508)),
    ('Nord', 'F'):      (0x000A042F, (0.8667, 0.8667, 0.8667), (0x00051623, 0x0005150F, 0x00040228, 0x00051172, 0x000E4DA4)),
    ('Imperial', 'M'):  (0x000A0435, (0.5098, 0.4275, 0.3569), (0x00051630, 0x00051631, 0x0002424F, 0x00051410, 0x000C710A)),
    ('Imperial', 'F'):  (0x000A0435, (0.7255, 0.7020, 0.6667), (0x0005161D, 0x0005150F, 0x00040225, 0x000EAA71, 0x000E4DA4)),
    ('Breton', 'M'):    (0x000A0434, (0.7765, 0.6902, 0.6588), (0x00051633, 0x00051631, 0x0002424F, 0x00051405, 0x000C716D)),
    ('Breton', 'F'):    (0x000A0432, (0.7255, 0.7020, 0.6667), (0x00051621, 0x0005150F, 0x00051548, 0x000EAA72, 0x000E4DA1)),
    ('Redguard', 'M'):  (0x000A0431, (0.3176, 0.2392, 0.2078), (0x0005162E, 0x00051631, 0x000E7AEC, 0x000513FC, 0x000C7123)),
    ('Redguard', 'F'):  (0x000A0435, (0.3176, 0.2392, 0.2078), (0x00051622, 0x0005150F, 0x00072917, 0x000510B2, 0x000E4DA4)),
    ('DarkElf', 'M'):   (0x000A0433, (0.5216, 0.6039, 0.6392), (0x0005162C, 0x00051631, 0x00053927, 0x000F1A99, 0x000C7122)),
    ('DarkElf', 'F'):   (0x000A0434, (0.3686, 0.4431, 0.4549), (0x0005161C, 0x0005150F, 0x0005392A, 0x000EF317, 0x000E4D7C)),
    ('HighElf', 'M'):   (0x000A042F, (0.6000, 0.5529, 0.3333), (0x0005162D, 0x00051631, 0x00051627, 0x0005107E, 0x0005107F)),
    ('HighElf', 'F'):   (0x000A042F, (0.7176, 0.7294, 0.4902), (0x0005161E, 0x0005150F, 0x0005153F, 0x0008CA6F, 0x000E4DA8)),
    ('WoodElf', 'M'):   (0x000A0432, (0.5843, 0.5059, 0.4353), (0x0005162B, 0x00051631, 0x00051626, 0x000EB7F5, 0x000C716F)),
    ('WoodElf', 'F'):   (0x000A0430, (0.6039, 0.6078, 0.5922), (0x0005161F, 0x0005150F, 0x00051510, 0x000EF31B, 0x000E4D7C)),
    ('Orc', 'M'):       (0x000F7565, (0.2471, 0.2824, 0.2235), (0x0005162A, 0x0007A600, 0x0009250A, 0x0005E815, 0x00051080)),
    ('Orc', 'F'):       (0x000F7565, (0.2902, 0.3922, 0.3333), (0x0005161B, 0x00095495, 0x00040222, 0x00085DE9, 0x000E4D7C)),
    ('Khajiit', 'M'):   (0x000A0435, (0.8314, 0.8314, 0.8314), (0x00051616, 0x0005150D, 0x0005150B, 0x000EE85C)),
    ('Khajiit', 'F'):   (0x000A0435, (0.8314, 0.8314, 0.8314), (0x00051612, 0x000511A8, 0x0002DDC1, 0x000EE85C)),
    ('Argonian', 'M'):  (0x000A0434, (0.4980, 0.4980, 0.2471), (0x00051614, 0x0005150C, 0x0005150A, 0x000D82F9, 0x000D82F8)),
    ('Argonian', 'F'):  (0x000A0434, (0.4980, 0.4627, 0.1922), (0x00051613, 0x0009250D, 0x0009250C, 0x000D82F7, 0x000D82F6)),
}

# ActorValue indices (TES4 Skyrim SE)
AV_NONE = -1
AV_RESTORATION = 22

# MGEF archetype / casting / delivery constants
MGEF_ARCHETYPE_SCRIPT = 36
MGEF_CAST_CONSTANT = 0
MGEF_CAST_CONCENTRATION = 2
MGEF_DELIVERY_SELF = 0
MGEF_DELIVERY_TARGET_ACTOR = 3

# MGEF DATA flags
MGEF_FLAG_NO_AREA = 0x00000200
MGEF_FLAG_NO_DURATION = 0x00000400
MGEF_FLAG_NO_MAGNITUDE = 0x00000800
MGEF_FLAG_PAINLESS = 0x04000000
MGEF_FLAG_NO_DEATH_DISPEL = 0x10000000

# NPC_ ACBS flags
NPC_ACBS_FEMALE = 0x00000001
NPC_ACBS_IS_CHARGEN_FACE_PRESET = 0x00000004  # ensures dynamic FaceGen tint loading (no dark-face bug)
NPC_ACBS_AUTOCALC = 0x00000010
NPC_ACBS_PROTECTED = 0x00000800


@dataclass(frozen=True)
class RecordMeta:
    local_form_id: int
    record_type: str
    edid: str
    full_name: str
    c_macro: str
    race_form_id: int | None = None
    sex: str | None = None

    @property
    def disk_form_id(self) -> int:
        return disk_fid(self.local_form_id)

    @property
    def form_type_byte(self) -> int:
        return FORM_TYPE_BYTES[self.record_type]


def disk_fid(local_id: int) -> int:
    """Encode an ESL local FormID (0x800..0xFFF) with plugin master index 0x01."""
    if not (0x800 <= local_id <= 0xFFF):
        raise ValueError(f'local FormID 0x{local_id:x} outside legal ESL range 0x800..0xFFF')
    return (LOCAL_MASTER_INDEX << 24) | local_id


def pack_subrecord(tag: bytes, payload: bytes) -> bytes:
    assert len(tag) == 4, f'bad subrecord tag {tag!r}'
    if len(payload) > 0xFFFF:
        raise ValueError(f'subrecord {tag!r} exceeds 65535 bytes')
    return tag + struct.pack('<H', len(payload)) + payload


def pack_zstr(text: str) -> bytes:
    return text.encode('ascii') + b'\x00'


def pack_record(tag: bytes, flags: int, form_id: int, subrecords: list[bytes]) -> bytes:
    assert len(tag) == 4, f'bad record tag {tag!r}'
    body = b''.join(subrecords)
    # Skyrim SE TES4 record header = 24 bytes:
    #   char[4] type, u32 dataSize, u32 flags, u32 formID,
    #   u32 timestamp_vc1, u16 formVersion, u16 vc2
    hdr = struct.pack('<4sIIIIHH', tag, len(body), flags, form_id, 0, TES4_FORM_VERSION, 0)
    return hdr + body


def pack_top_grup(label: bytes, records: list[bytes]) -> bytes:
    assert len(label) == 4
    body = b''.join(records)
    # Top-level GRUP header = 24 bytes (size includes the 24-byte header itself):
    #   "GRUP", u32 groupSize, char[4] label, i32 groupType=0, u16 stamp, u16 unk, u32 ver
    hdr = struct.pack('<4sI4siHHI', b'GRUP', 24 + len(body), label, 0, 0, 0, 0)
    return hdr + body


def build_kywd(local_id: int, edid: str, rgb: int = 0x0033CCFF) -> bytes:
    return pack_record(b'KYWD', 0, disk_fid(local_id), [
        pack_subrecord(b'EDID', pack_zstr(edid)),
        pack_subrecord(b'CNAM', struct.pack('<I', rgb)),
    ])


def build_glob(local_id: int, edid: str, value: float = 0.0, gtype: bytes = b'f') -> bytes:
    return pack_record(b'GLOB', 0, disk_fid(local_id), [
        pack_subrecord(b'EDID', pack_zstr(edid)),
        pack_subrecord(b'FNAM', gtype),
        pack_subrecord(b'FLTV', struct.pack('<f', value)),
    ])


def build_mgef(
    local_id: int,
    edid: str,
    full_name: str,
    description: str,
    *,
    flags: int,
    base_cost: float,
    school: int,
    cast_time: float,
    archetype: int,
    primary_av: int,
    cast_type: int,
    delivery: int,
    keyword_local_ids: tuple[int, ...] = (),
) -> bytes:
    # MGEF DATA (152 bytes = 38 x 4-byte fields, Skyrim SE v44):
    #   +0x00 u32 flags           +0x04 f32 baseCost        +0x08 u32 relatedID
    #   +0x0c i32 school          +0x10 i32 resistAV        +0x14 u16 counterCnt + u16 pad
    #   +0x18 u32 light           +0x1c f32 taperWeight     +0x20 u32 hitShader
    #   +0x24 u32 enchantShader   +0x28 u32 skillLevel      +0x2c u32 area
    #   +0x30 f32 castingTime     +0x34 f32 taperCurve      +0x38 f32 taperDuration
    #   +0x3c f32 secondAVWeight  +0x40 u32 archetype       +0x44 i32 primaryAV
    #   +0x48 u32 projectile      +0x4c u32 explosion       +0x50 u32 castType
    #   +0x54 u32 delivery        +0x58 i32 secondAV        +0x5c u32 castingArt
    #   +0x60 u32 hitEffectArt    +0x64 u32 impactDataSet   +0x68 f32 skillUsageMult
    #   +0x6c u32 dualCastID      +0x70 f32 dualCastScale   +0x74 u32 enchantArt
    #   +0x78 u32 unk1            +0x7c u32 unk2            +0x80 u32 equipAbility
    #   +0x84 u32 imageSpaceMod   +0x88 u32 perkID          +0x8c u32 soundVolume
    #   +0x90 f32 scriptAIScore   +0x94 f32 scriptAIDelay
    data = struct.pack(
        '<IfIiiHHIfIIIIffffIiIIIIiIIIfIfIIIIIIIff',
        flags,                  # +0x00 flags
        base_cost,              # +0x04 baseCost
        0,                      # +0x08 relatedID
        school,                 # +0x0c school
        AV_NONE,                # +0x10 resistAV
        0, 0,                   # +0x14 counterEffectCount, pad
        0,                      # +0x18 light
        0.0,                    # +0x1c taperWeight
        0,                      # +0x20 hitShader
        0,                      # +0x24 enchantShader
        0,                      # +0x28 skillLevel (Novice)
        0,                      # +0x2c area
        cast_time,              # +0x30 castingTime
        0.0,                    # +0x34 taperCurve
        0.0,                    # +0x38 taperDuration
        0.0,                    # +0x3c secondAVWeight
        archetype,              # +0x40 archetype
        primary_av,             # +0x44 primaryAV
        0,                      # +0x48 projectile
        0,                      # +0x4c explosion
        cast_type,              # +0x50 castType
        delivery,               # +0x54 delivery
        AV_NONE,                # +0x58 secondAV
        0,                      # +0x5c castingArt
        0,                      # +0x60 hitEffectArt
        0,                      # +0x64 impactDataSet
        0.0,                    # +0x68 skillUsageMult
        0,                      # +0x6c dualCastID
        1.0,                    # +0x70 dualCastScale
        0,                      # +0x74 enchantArt
        0,                      # +0x78 unk1
        0,                      # +0x7c unk2
        0,                      # +0x80 equipAbility
        0,                      # +0x84 imageSpaceMod
        0,                      # +0x88 perkID
        0,                      # +0x8c soundVolume (Loud=0/Normal)
        0.0,                    # +0x90 scriptAIDataScore
        0.0,                    # +0x94 scriptAIDataDelay
    )
    assert len(data) == 152, f'MGEF DATA expected 152B, got {len(data)}B'

    subs = [
        pack_subrecord(b'EDID', pack_zstr(edid)),
        pack_subrecord(b'FULL', pack_zstr(full_name)),
    ]
    if keyword_local_ids:
        subs.append(pack_subrecord(b'KSIZ', struct.pack('<I', len(keyword_local_ids))))
        subs.append(pack_subrecord(
            b'KWDA',
            b''.join(struct.pack('<I', disk_fid(k)) for k in keyword_local_ids),
        ))
    subs.append(pack_subrecord(b'DATA', data))
    subs.append(pack_subrecord(b'DNAM', pack_zstr(description)))
    return pack_record(b'MGEF', 0, disk_fid(local_id), subs)


def build_spel(
    local_id: int,
    edid: str,
    full_name: str,
    description: str,
    effect_local_id: int,
    duration_s: int = 3,
) -> bytes:
    obnd = struct.pack('<6h', 0, 0, 0, 0, 0, 0)
    # SPIT (36 bytes): cost=0, flags=0x01 (ManualCostCalc), type=0 (Spell),
    # chargeTime=0.5, castType=2 (Concentration), delivery=3 (TargetActor),
    # castDuration=3.0, range=150.0, halfCostPerk=0
    spit = struct.pack(
        '<IIIfIIffI',
        0,
        0x00000001,
        0,
        0.5,
        MGEF_CAST_CONCENTRATION,
        MGEF_DELIVERY_TARGET_ACTOR,
        float(duration_s),
        150.0,
        0,
    )
    # EFIT (12 bytes): float magnitude, u32 area, u32 duration
    efit = struct.pack('<fII', 0.0, 0, duration_s)
    return pack_record(b'SPEL', 0, disk_fid(local_id), [
        pack_subrecord(b'EDID', pack_zstr(edid)),
        pack_subrecord(b'OBND', obnd),
        pack_subrecord(b'FULL', pack_zstr(full_name)),
        pack_subrecord(b'ETYP', struct.pack('<I', VANILLA_EQUP_EITHER_HAND)),
        pack_subrecord(b'DESC', pack_zstr(description)),
        pack_subrecord(b'SPIT', spit),
        pack_subrecord(b'EFID', struct.pack('<I', disk_fid(effect_local_id))),
        pack_subrecord(b'EFIT', efit),
    ])


def build_scrl(
    local_id: int,
    edid: str,
    full_name: str,
    description: str,
    effect_local_id: int,
    value: int = 50,
    weight: float = 0.5,
    duration_s: int = 3,
) -> bytes:
    obnd = struct.pack('<6h', -8, -8, -2, 8, 8, 2)
    data = struct.pack('<If', value, weight)
    # SPIT (36 bytes) matches effect castType/delivery for scroll casting.
    spit = struct.pack(
        '<IIIfIIffI',
        0,
        0x00000001,
        0,
        0.5,
        MGEF_CAST_CONCENTRATION,
        MGEF_DELIVERY_TARGET_ACTOR,
        float(duration_s),
        150.0,
        0,
    )
    efit = struct.pack('<fII', 0.0, 0, duration_s)
    return pack_record(b'SCRL', 0, disk_fid(local_id), [
        pack_subrecord(b'EDID', pack_zstr(edid)),
        pack_subrecord(b'OBND', obnd),
        pack_subrecord(b'FULL', pack_zstr(full_name)),
        pack_subrecord(b'ETYP', struct.pack('<I', VANILLA_EQUP_EITHER_HAND)),
        pack_subrecord(b'DESC', pack_zstr(description)),
        pack_subrecord(b'MODL', pack_zstr(VANILLA_MESH_SCROLL)),
        pack_subrecord(b'DATA', data),
        pack_subrecord(b'SPIT', spit),
        pack_subrecord(b'EFID', struct.pack('<I', disk_fid(effect_local_id))),
        pack_subrecord(b'EFIT', efit),
    ])


def build_acti(
    local_id: int,
    edid: str,
    full_name: str,
    activate_verb: str,
    model_path: str = VANILLA_MESH_LEDGER,
) -> bytes:
    # OBND (12 bytes): int16 x1,y1,z1,x2,y2,z2
    obnd = struct.pack('<6h', -10, -8, 0, 10, 8, 4)
    return pack_record(b'ACTI', 0, disk_fid(local_id), [
        pack_subrecord(b'EDID', pack_zstr(edid)),
        pack_subrecord(b'OBND', obnd),
        pack_subrecord(b'FULL', pack_zstr(full_name)),
        pack_subrecord(b'MODL', pack_zstr(model_path)),
        pack_subrecord(b'RNAM', pack_zstr(activate_verb)),
    ])


def build_qust(local_id: int, edid: str, full_name: str) -> bytes:
    # DNAM (12 bytes): u16 flags (0x0001 = Start Game Enabled, 0x0100 = Run Once),
    # u8 priority=50, u8 pad=0, u32 unknown=0, u32 questType=0
    dnam = struct.pack('<HBBII', 0x0101, 50, 0, 0, 0)
    return pack_record(b'QUST', 0, disk_fid(local_id), [
        pack_subrecord(b'EDID', pack_zstr(edid)),
        pack_subrecord(b'FULL', pack_zstr(full_name)),
        pack_subrecord(b'DNAM', dnam),
        pack_subrecord(b'NEXT', b''),
        pack_subrecord(b'ANAM', struct.pack('<I', 0)),
    ])


def build_npc_puppet(
    local_id: int,
    edid: str,
    race_form_id: int,
    is_female: bool,
    full_name: str = 'Companion',
    race_name: str = 'Nord',
    default_outfit_fid: int = VANILLA_OTFT_FARM_CLOTHES01,
) -> bytes:
    # OBND (12 bytes): humanoid default bounds
    obnd = struct.pack('<6h', -22, -14, 0, 22, 14, 128)
    # ACBS (24 bytes, Skyrim SE v44):
    #   u32 flags, i16 magickaOffset, i16 staminaOffset, u16 level,
    #   u16 calcMinLevel, u16 calcMaxLevel, u16 speedMult, i16 dispositionBase,
    #   u16 templateFlags, i16 healthOffset, u16 bleedoutOverride
    # Set IsCharGenFacePreset (bit 2 = 0x04) so Skyrim loads dynamic FaceGen/TINI data
    # instead of dark-face falling back on absent prebaked FaceGeom NIFs.
    acbs_flags = (
        NPC_ACBS_PROTECTED
        | NPC_ACBS_AUTOCALC
        | NPC_ACBS_IS_CHARGEN_FACE_PRESET
        | (NPC_ACBS_FEMALE if is_female else 0)
    )
    acbs = struct.pack('<IhhHHHHhHhH', acbs_flags, 0, 0, 1, 1, 0, 100, 0, 0, 0, 0)
    assert len(acbs) == 24
    # SNAM (8 bytes): u32 factionFormID, i8 rank, 3 pad bytes
    snam = struct.pack('<Ib3x', VANILLA_FACT_PLAYER, 0)
    # AIDT (20 bytes): u8 aggression(0=Unaggressive), u8 confidence(4=Foolhardy),
    #   u8 energyLevel(50), u8 responsibility(3=NoCrime), u8 mood(0=Neutral),
    #   u8 assistance(2=HelpsFriendsAndAllies), u8 aggroRadiusBehavior(0), u8 pad(0),
    #   u32 warn(0), u32 warnAttack(0), u32 attack(0)
    aidt = struct.pack('<BBBBBBBBIII', 0, 4, 50, 3, 0, 2, 0, 0, 0, 0, 0)
    assert len(aidt) == 20
    # DNAM (52 bytes): 18 skill values (u8) + 18 skill offsets (u8) +
    #   u16 health(100) + u16 magicka(100) + u16 stamina(100) + u16 pad(0) +
    #   f32 farAwayModelDist(0.0) + u8 gearedUpWeapons(0) + 3 pad bytes
    dnam = struct.pack('<18B18BHHHHfB3x', *([15] * 18), *([0] * 18), 100, 100, 100, 0, 0.0, 0)
    assert len(dnam) == 52
    sex_key = 'F' if is_female else 'M'
    hclf_fid, skin_rgb, head_parts = VANILLA_RACE_APPEARANCE.get(
        (race_name, sex_key), VANILLA_RACE_APPEARANCE[('Nord', sex_key)]
    )
    subs = [
        pack_subrecord(b'EDID', pack_zstr(edid)),
        pack_subrecord(b'OBND', obnd),
        pack_subrecord(b'ACBS', acbs),
        pack_subrecord(b'SNAM', snam),
        pack_subrecord(b'RNAM', struct.pack('<I', race_form_id)),
        pack_subrecord(b'KSIZ', struct.pack('<I', 1)),
        pack_subrecord(b'KWDA', struct.pack('<I', disk_fid(FORM_KYWD_PROXY))),
        pack_subrecord(b'AIDT', aidt),
        pack_subrecord(b'CNAM', struct.pack('<I', VANILLA_CLAS_WARRIOR1H)),
        pack_subrecord(b'FULL', pack_zstr(full_name)),
        pack_subrecord(b'DATA', b''),
        pack_subrecord(b'DNAM', dnam),
    ]
    for hp_fid in head_parts:
        subs.append(pack_subrecord(b'PNAM', struct.pack('<I', hp_fid)))
    if hclf_fid:
        subs.append(pack_subrecord(b'HCLF', struct.pack('<I', hclf_fid)))
    if default_outfit_fid:
        subs.append(pack_subrecord(b'DOFT', struct.pack('<I', default_outfit_fid)))
    subs.extend([
        pack_subrecord(b'NAM5', struct.pack('<H', 0x00FF)),
        pack_subrecord(b'NAM6', struct.pack('<f', 1.0)),
        pack_subrecord(b'NAM7', struct.pack('<f', 50.0)),
        pack_subrecord(b'NAM8', struct.pack('<I', 1)),
        pack_subrecord(b'QNAM', struct.pack('<3f', skin_rgb[0], skin_rgb[1], skin_rgb[2])),
        pack_subrecord(b'NAM9', struct.pack('<19f', 0.001, *([0.0] * 18))),
        pack_subrecord(b'NAMA', struct.pack('<4i', 0, 0, 0, 0)),
    ])
    return pack_record(b'NPC_', 0, disk_fid(local_id), subs)


def record_catalog() -> list[RecordMeta]:
    """Return the ordered canonical catalog of all 41 records in SE64Coop.esp."""
    items: list[RecordMeta] = [
        RecordMeta(FORM_KYWD_DOWNED, 'KYWD', 'SE64CoopDowned', '', 'SE64_COOP_ESP_KYWD_DOWNED'),
        RecordMeta(FORM_KYWD_PROXY, 'KYWD', 'SE64CoopProxy', '', 'SE64_COOP_ESP_KYWD_PROXY'),
        RecordMeta(FORM_KYWD_ANCHOR, 'KYWD', 'SE64CoopAnchor', '', 'SE64_COOP_ESP_KYWD_ANCHOR'),

        RecordMeta(FORM_GLOB_JOIN_REQ, 'GLOB', 'SE64CoopJoinRequested', '', 'SE64_COOP_ESP_GLOB_JOIN_REQUESTED'),
        RecordMeta(FORM_GLOB_ACTIVE, 'GLOB', 'SE64CoopActive', '', 'SE64_COOP_ESP_GLOB_ACTIVE'),
        RecordMeta(FORM_GLOB_LEAD_SLOT, 'GLOB', 'SE64CoopLeadSlot', '', 'SE64_COOP_ESP_GLOB_LEAD_SLOT'),
        RecordMeta(FORM_GLOB_LEAVE_REQ, 'GLOB', 'SE64CoopLeaveRequested', '', 'SE64_COOP_ESP_GLOB_LEAVE_REQUESTED'),
        RecordMeta(FORM_GLOB_GIVE_UP_REQ, 'GLOB', 'SE64CoopGiveUpRequested', '', 'SE64_COOP_ESP_GLOB_GIVE_UP_REQUESTED'),
        RecordMeta(FORM_GLOB_REVIVE_TARGET_SLOT, 'GLOB', 'SE64CoopReviveTargetSlot', '', 'SE64_COOP_ESP_GLOB_REVIVE_TARGET_SLOT'),
        RecordMeta(FORM_GLOB_LEASH_FROZEN, 'GLOB', 'SE64CoopLeashFrozen', '', 'SE64_COOP_ESP_GLOB_LEASH_FROZEN'),
        RecordMeta(FORM_GLOB_WORLD_EPOCH, 'GLOB', 'SE64CoopWorldEpoch', '', 'SE64_COOP_ESP_GLOB_WORLD_EPOCH'),

        RecordMeta(FORM_MGEF_REVIVE, 'MGEF', 'SE64CoopReviveEffect', 'Revive Companion', 'SE64_COOP_ESP_MGEF_REVIVE_EFFECT'),
        RecordMeta(FORM_MGEF_DOWNED, 'MGEF', 'SE64CoopDownedEffect', 'Downed', 'SE64_COOP_ESP_MGEF_DOWNED_EFFECT'),

        RecordMeta(FORM_SPEL_REVIVE_ALLY, 'SPEL', 'SE64CoopReviveAlly', 'Revive Companion', 'SE64_COOP_ESP_SPEL_REVIVE_ALLY'),
        RecordMeta(FORM_SCRL_REVIVE_SCROLL, 'SCRL', 'SE64CoopReviveScroll', 'Scroll of Revive Companion', 'SE64_COOP_ESP_SCRL_REVIVE_SCROLL'),
        RecordMeta(FORM_ACTI_GUESTBOOK, 'ACTI', 'SE64CoopGuestbook', 'Co-op Guestbook', 'SE64_COOP_ESP_ACTI_GUESTBOOK'),
    ]
    fid = FORM_NPC_PUPPET_BASE
    for race_name, race_fid in PLAYABLE_RACES:
        for sex in ('M', 'F'):
            edid = f'SE64CoopPuppet_{race_name}_{sex}'
            macro = f'SE64_COOP_ESP_NPC_PUPPET_{race_name.upper()}_{sex}'
            items.append(RecordMeta(fid, 'NPC_', edid, 'Companion', macro, race_form_id=race_fid, sex=sex))
            fid += 1
    for slot in range(NUM_PUPPET_SLOTS):
        sfid = FORM_NPC_PUPPET_SLOT_BASE + slot
        items.append(
            RecordMeta(
                sfid,
                'NPC_',
                f'SE64CoopPuppet_Slot{slot}',
                f'Companion {slot + 1}',
                f'SE64_COOP_ESP_NPC_PUPPET_SLOT{slot}',
                race_form_id=PLAYABLE_RACES[0][1],
                sex='M',
            )
        )
    items.append(
        RecordMeta(FORM_QUST_CONTROLLER, 'QUST', 'SE64CoopController', 'SE64 Co-op Controller', 'SE64_COOP_ESP_QUST_CONTROLLER')
    )
    return items


def generate_se64coop_esp_bytes() -> bytes:
    """Return exact deterministic bytes for SE64Coop.esp (ESL-flagged, Skyrim.esm master)."""
    kywd_recs = [
        build_kywd(FORM_KYWD_DOWNED, 'SE64CoopDowned', 0x002020FF),
        build_kywd(FORM_KYWD_PROXY, 'SE64CoopProxy', 0x0020CC40),
        build_kywd(FORM_KYWD_ANCHOR, 'SE64CoopAnchor', 0x00FFAA20),
    ]
    glob_recs = [
        build_glob(FORM_GLOB_JOIN_REQ, 'SE64CoopJoinRequested', 0.0),
        build_glob(FORM_GLOB_ACTIVE, 'SE64CoopActive', 0.0),
        build_glob(FORM_GLOB_LEAD_SLOT, 'SE64CoopLeadSlot', 0.0),
        build_glob(FORM_GLOB_LEAVE_REQ, 'SE64CoopLeaveRequested', 0.0),
        build_glob(FORM_GLOB_GIVE_UP_REQ, 'SE64CoopGiveUpRequested', 0.0),
        build_glob(FORM_GLOB_REVIVE_TARGET_SLOT, 'SE64CoopReviveTargetSlot', 0.0),
        build_glob(FORM_GLOB_LEASH_FROZEN, 'SE64CoopLeashFrozen', 0.0),
        build_glob(FORM_GLOB_WORLD_EPOCH, 'SE64CoopWorldEpoch', 0.0),
    ]
    mgef_recs = [
        build_mgef(
            FORM_MGEF_REVIVE,
            'SE64CoopReviveEffect',
            'Revive Companion',
            'Channel for 3 seconds to revive a downed companion.',
            flags=MGEF_FLAG_NO_AREA | MGEF_FLAG_NO_MAGNITUDE | MGEF_FLAG_PAINLESS | MGEF_FLAG_NO_DEATH_DISPEL,
            base_cost=5.0,
            school=AV_RESTORATION,
            cast_time=0.5,
            archetype=MGEF_ARCHETYPE_SCRIPT,
            primary_av=AV_NONE,
            cast_type=MGEF_CAST_CONCENTRATION,
            delivery=MGEF_DELIVERY_TARGET_ACTOR,
            keyword_local_ids=(FORM_KYWD_DOWNED,),
        ),
        build_mgef(
            FORM_MGEF_DOWNED,
            'SE64CoopDownedEffect',
            'Downed',
            'Incapacitated and awaiting revival by a companion.',
            flags=MGEF_FLAG_NO_AREA | MGEF_FLAG_NO_DURATION | MGEF_FLAG_NO_MAGNITUDE | MGEF_FLAG_PAINLESS | MGEF_FLAG_NO_DEATH_DISPEL,
            base_cost=0.0,
            school=AV_NONE,
            cast_time=0.0,
            archetype=MGEF_ARCHETYPE_SCRIPT,
            primary_av=AV_NONE,
            cast_type=MGEF_CAST_CONSTANT,
            delivery=MGEF_DELIVERY_SELF,
            keyword_local_ids=(FORM_KYWD_DOWNED,),
        ),
    ]
    spel_recs = [
        build_spel(
            FORM_SPEL_REVIVE_ALLY,
            'SE64CoopReviveAlly',
            'Revive Companion',
            'Channel for 3 seconds to revive a downed companion.',
            effect_local_id=FORM_MGEF_REVIVE,
            duration_s=3,
        ),
    ]
    scrl_recs = [
        build_scrl(
            FORM_SCRL_REVIVE_SCROLL,
            'SE64CoopReviveScroll',
            'Scroll of Revive Companion',
            'A single-use scroll that revives a downed companion.',
            effect_local_id=FORM_MGEF_REVIVE,
            value=50,
            weight=0.5,
            duration_s=3,
        ),
    ]
    acti_recs = [
        build_acti(
            FORM_ACTI_GUESTBOOK,
            'SE64CoopGuestbook',
            'Co-op Guestbook',
            'Sign Co-op Guestbook',
            model_path=VANILLA_MESH_LEDGER,
        ),
    ]
    npc_recs: list[bytes] = []
    fid = FORM_NPC_PUPPET_BASE
    for race_name, race_fid in PLAYABLE_RACES:
        for sex, is_female in (('M', False), ('F', True)):
            npc_recs.append(
                build_npc_puppet(
                    fid,
                    f'SE64CoopPuppet_{race_name}_{sex}',
                    race_fid,
                    is_female,
                    race_name=race_name,
                )
            )
            fid += 1
    for slot in range(NUM_PUPPET_SLOTS):
        sfid = FORM_NPC_PUPPET_SLOT_BASE + slot
        npc_recs.append(
            build_npc_puppet(
                sfid,
                f'SE64CoopPuppet_Slot{slot}',
                PLAYABLE_RACES[0][1],
                False,
                full_name=f'Companion {slot + 1}',
                race_name='Nord',
            )
        )
    qust_recs = [
        build_qust(FORM_QUST_CONTROLLER, 'SE64CoopController', 'SE64 Co-op Controller'),
    ]

    all_groups = (
        (b'KYWD', kywd_recs),
        (b'GLOB', glob_recs),
        (b'MGEF', mgef_recs),
        (b'SPEL', spel_recs),
        (b'SCRL', scrl_recs),
        (b'ACTI', acti_recs),
        (b'NPC_', npc_recs),
        (b'QUST', qust_recs),
    )
    grups = [pack_top_grup(label, recs) for label, recs in all_groups]

    # TES4 HEDR.numRecords counts all records + GRUPs following TES4 header.
    num_records = len(grups) + sum(len(recs) for _, recs in all_groups)
    hedr = struct.pack('<fII', TES4_HEADER_VERSION, num_records, NEXT_OBJECT_ID)

    tes4_subs = [
        pack_subrecord(b'HEDR', hedr),
        pack_subrecord(b'CNAM', pack_zstr('SE64Coop')),
        pack_subrecord(b'SNAM', pack_zstr('SE64 Co-op World-Host & Client Plugin (Clean-Room ESL)')),
        pack_subrecord(b'MAST', pack_zstr(MASTER_NAME)),
        pack_subrecord(b'DATA', struct.pack('<Q', 0)),
    ]
    tes4 = pack_record(b'TES4', TES4_FLAG_ESL, 0, tes4_subs)
    return tes4 + b''.join(grups)


def verify_esp_structure(data: bytes) -> dict:
    """Independent structural verification of the generated TES4 plugin."""
    if len(data) < 24 or data[:4] != b'TES4':
        raise ValueError('missing TES4 magic')
    tes4_size, flags, fid, ts, fver, vc2 = struct.unpack_from('<IIIIHH', data, 4)
    if fid != 0 or ts != 0 or vc2 != 0:
        raise ValueError(f'non-deterministic TES4 header fields fid={fid} ts={ts} vc2={vc2}')
    if flags & 0x40000:
        raise ValueError('TES4 header must not be compressed')
    if not (flags & TES4_FLAG_ESL):
        raise ValueError('TES4 ESL flag 0x200 not set')
    if flags & 1:
        raise ValueError('TES4 ESM flag unexpectedly set')
    if flags & 0x80:
        raise ValueError('TES4 Localized flag 0x80 must not be set for inline strings')
    if fver != TES4_FORM_VERSION:
        raise ValueError(f'unexpected formVersion {fver}')
    if 24 + tes4_size > len(data):
        raise ValueError('truncated TES4 header')

    masters: list[str] = []
    pos = 24
    end_tes4 = 24 + tes4_size
    hedr_num_records = None
    hedr_next_id = None
    while pos + 6 <= end_tes4:
        stag = data[pos:pos + 4]
        slen = struct.unpack_from('<H', data, pos + 4)[0]
        if pos + 6 + slen > end_tes4:
            raise ValueError(f'truncated subrecord {stag!r}')
        spay = data[pos + 6:pos + 6 + slen]
        if stag == b'MAST':
            if not spay or spay[-1] != 0:
                raise ValueError('unterminated MAST')
            masters.append(spay[:-1].decode('ascii'))
        elif stag == b'HEDR':
            if len(spay) != 12:
                raise ValueError(f'bad HEDR length {len(spay)}')
            ver, hedr_num_records, hedr_next_id = struct.unpack('<fII', spay)
            if abs(ver - TES4_HEADER_VERSION) > 1e-5:
                raise ValueError(f'bad HEDR version {ver}')
        pos += 6 + slen
    if pos != end_tes4:
        raise ValueError('trailing bytes in TES4 header')
    if masters != [MASTER_NAME]:
        raise ValueError(f'unexpected masters: {masters}')

    grups_found: list[str] = []
    records_found: list[tuple[str, int, str]] = []
    seen_fids: set[int] = set()
    seen_edids: set[str] = set()
    records_by_disk_fid: dict[int, str] = {}
    internal_refs: list[tuple[str, int, str, int]] = []
    master_refs: list[tuple[str, int, str, int]] = []

    while pos < len(data):
        if pos + 24 > len(data) or data[pos:pos + 4] != b'GRUP':
            raise ValueError(f'expected GRUP at offset {pos}')
        gsize, glabel, gtype, gstamp, gunk, gver = struct.unpack_from('<I4siHHI', data, pos + 4)
        if gsize < 24 or pos + gsize > len(data) or gtype != 0:
            raise ValueError(f'invalid GRUP at offset {pos}')
        if gstamp != 0 or gunk != 0 or gver != 0:
            raise ValueError(f'non-deterministic GRUP timestamp fields at offset {pos}')
        glabel_str = glabel.decode('ascii')
        grups_found.append(glabel_str)
        rpos = pos + 24
        gend = pos + gsize
        while rpos < gend:
            if rpos + 24 > gend:
                raise ValueError(f'truncated record header at {rpos}')
            rtag = data[rpos:rpos + 4]
            rtag_str = rtag.decode('ascii')
            if rtag_str != glabel_str:
                raise ValueError(f'record {rtag_str} inside GRUP {glabel_str}')
            rsize, rflags, rfid, rts, rfver, rvc2 = struct.unpack_from('<IIIIHH', data, rpos + 4)
            if rpos + 24 + rsize > gend:
                raise ValueError(f'truncated record body at {rpos}')
            if rts != 0 or rvc2 != 0 or rfver != TES4_FORM_VERSION:
                raise ValueError(f'invalid record header metadata for {rtag_str} 0x{rfid:08x}')
            if rflags & 0x40000:
                raise ValueError(f'unexpected compressed record {rtag_str} 0x{rfid:08x}')
            hi = (rfid >> 24) & 0xFF
            lo = rfid & 0x00FFFFFF
            if hi != len(masters):
                raise ValueError(f'FormID 0x{rfid:08x} master index {hi} != {len(masters)}')
            if not (0x800 <= lo <= 0xFFF):
                raise ValueError(f'FormID 0x{rfid:08x} local part 0x{lo:x} outside ESL range 0x800..0xFFF')
            if rfid in seen_fids:
                raise ValueError(f'duplicate FormID 0x{rfid:08x}')
            seen_fids.add(rfid)
            records_by_disk_fid[rfid] = rtag_str

            spos = rpos + 24
            send = spos + rsize
            edid = ''
            while spos + 6 <= send:
                stag = data[spos:spos + 4]
                slen = struct.unpack_from('<H', data, spos + 4)[0]
                if spos + 6 + slen > send:
                    raise ValueError(f'truncated record subrecord at {spos}')
                spay = data[spos + 6:spos + 6 + slen]
                if stag == b'EDID':
                    if not spay or spay[-1] != 0:
                        raise ValueError(f'unterminated EDID in 0x{rfid:08x}')
                    edid = spay[:-1].decode('ascii')
                elif stag in (b'EFID', b'ETYP', b'RNAM', b'CNAM', b'DOFT', b'PNAM', b'HCLF'):
                    if stag == b'CNAM' and rtag == b'KYWD':
                        pass  # KYWD CNAM is RGB color, not a FormID
                    elif stag == b'RNAM' and rtag == b'ACTI':
                        pass  # ACTI RNAM is activate prompt string
                    elif stag in (b'DOFT', b'PNAM', b'HCLF') and rtag != b'NPC_':
                        pass
                    elif slen == 4:
                        ref = struct.unpack('<I', spay)[0]
                        if (ref >> 24) == len(masters):
                            internal_refs.append((rtag_str, rfid, stag.decode(), ref))
                        elif (ref >> 24) == 0:
                            master_refs.append((rtag_str, rfid, stag.decode(), ref))
                        else:
                            raise ValueError(f'out-of-range ref 0x{ref:08x} in {rtag_str} 0x{rfid:08x} {stag!r}')
                elif stag == b'KWDA':
                    if slen % 4 != 0:
                        raise ValueError(f'bad KWDA length {slen} in 0x{rfid:08x}')
                    for i in range(0, slen, 4):
                        ref = struct.unpack_from('<I', spay, i)[0]
                        if (ref >> 24) == len(masters):
                            internal_refs.append((rtag_str, rfid, 'KWDA', ref))
                        elif (ref >> 24) == 0:
                            master_refs.append((rtag_str, rfid, 'KWDA', ref))
                        else:
                            raise ValueError(f'out-of-range KWDA ref 0x{ref:08x} in 0x{rfid:08x}')
                elif stag == b'SNAM' and rtag == b'NPC_':
                    if slen != 8:
                        raise ValueError(f'bad NPC_ SNAM length {slen}')
                    ref = struct.unpack_from('<I', spay, 0)[0]
                    if (ref >> 24) == 0:
                        master_refs.append((rtag_str, rfid, 'SNAM', ref))
                    else:
                        raise ValueError(f'unexpected NPC_ SNAM master index 0x{ref:08x}')
                spos += 6 + slen
            if spos != send:
                raise ValueError(f'trailing bytes in record {rtag_str} 0x{rfid:08x}')
            if not edid:
                raise ValueError(f'missing EDID in {rtag_str} 0x{rfid:08x}')
            if edid in seen_edids:
                raise ValueError(f'duplicate EDID {edid!r}')
            seen_edids.add(edid)
            records_found.append((rtag_str, rfid, edid))
            rpos = send
        pos = gend

    # Verify all internal cross-references resolve to existing plugin records of matching types
    expected_ref_types = {'EFID': 'MGEF', 'KWDA': 'KYWD'}
    for src_tag, src_fid, sub_tag, target_fid in internal_refs:
        if target_fid not in records_by_disk_fid:
            raise ValueError(f'dangling internal ref 0x{target_fid:08x} from {src_tag} 0x{src_fid:08x} {sub_tag}')
        want = expected_ref_types.get(sub_tag)
        if want and records_by_disk_fid[target_fid] != want:
            raise ValueError(
                f'ref type mismatch: {src_tag} 0x{src_fid:08x} {sub_tag} -> 0x{target_fid:08x} '
                f'is {records_by_disk_fid[target_fid]}, expected {want}'
            )

    total_entries = len(grups_found) + len(records_found)
    if hedr_num_records != total_entries:
        raise ValueError(f'HEDR numRecords={hedr_num_records} != actual={total_entries}')

    return {
        'size': len(data),
        'sha256': hashlib.sha256(data).hexdigest(),
        'flags': hex(flags),
        'esl': int(bool(flags & TES4_FLAG_ESL)),
        'esm': int(bool(flags & 1)),
        'form_version': fver,
        'next_object_id': hex(hedr_next_id),
        'masters': masters,
        'grups': grups_found,
        'record_count': len(records_found),
        'internal_ref_count': len(internal_refs),
        'master_ref_count': len(master_refs),
        'records': [(t, hex(f), e) for t, f, e in records_found],
        'bad_parse': 0,
    }


def build_manifest(blob: bytes) -> dict:
    """Build deterministic JSON manifest for world_compat_hash & test/header tooling."""
    info = verify_esp_structure(blob)
    catalog = record_catalog()
    assert len(catalog) == info['record_count']
    records_out = []
    for item in catalog:
        entry: dict = {
            'local_form_id': f'0x{item.local_form_id:04x}',
            'disk_form_id': f'0x{item.disk_form_id:08x}',
            'type': item.record_type,
            'form_type_byte': f'0x{item.form_type_byte:02x}',
            'edid': item.edid,
            'c_macro': item.c_macro,
        }
        if item.full_name:
            entry['full_name'] = item.full_name
        if item.race_form_id is not None:
            entry['race_form_id'] = f'0x{item.race_form_id:08x}'
        if item.sex is not None:
            entry['sex'] = item.sex
        records_out.append(entry)
    return {
        'schema': 1,
        'plugin': 'SE64Coop.esp',
        'tes4_version': TES4_HEADER_VERSION,
        'form_version': TES4_FORM_VERSION,
        'flags': f'0x{TES4_FLAG_ESL:08x}',
        'esl': True,
        'masters': [MASTER_NAME],
        'next_object_id': f'0x{NEXT_OBJECT_ID:08x}',
        'size_bytes': len(blob),
        'sha256': info['sha256'],
        'grup_count': len(info['grups']),
        'grups': info['grups'],
        'record_count': len(records_out),
        'records': records_out,
    }


def build_c_header(blob: bytes) -> str:
    """Generate clean-room C11 header with deterministic SE64Coop.esp FormIDs & SHA-256."""
    info = verify_esp_structure(blob)
    catalog = record_catalog()
    lines = [
        '/* Auto-generated by gen_se64coop_esp.py --c-header (clean-room, zero game bytes).',
        ' * Local ESL FormIDs (0x0800..0x0893) and TESForm::formType (+0x1a) expectations',
        ' * for SE64Coop.esp (ESL-flagged, sole master Skyrim.esm).',
        ' */',
        '#ifndef SE64_COOP_ESP_FORMIDS64_H',
        '#define SE64_COOP_ESP_FORMIDS64_H',
        '',
        '#include <stddef.h>',
        '#include <stdint.h>',
        '',
        '#ifdef __cplusplus',
        'extern "C" {',
        '#endif',
        '',
        '#define SE64_COOP_ESP_FILENAME          "SE64Coop.esp"',
        f'#define SE64_COOP_ESP_SIZE_BYTES        UINT32_C({len(blob)})',
        f'#define SE64_COOP_ESP_RECORD_COUNT      UINT32_C({len(catalog)})',
        f'#define SE64_COOP_ESP_GRUP_COUNT        UINT32_C({len(info["grups"])})',
        f'#define SE64_COOP_ESP_SHA256            "{info["sha256"]}"',
        f'#define SE64_COOP_ESP_TES4_FLAGS        UINT32_C(0x{TES4_FLAG_ESL:08x})',
        f'#define SE64_COOP_ESP_LOCAL_MASTER_IDX  UINT32_C({LOCAL_MASTER_INDEX})',
        f'#define SE64_COOP_ESP_PUPPET_SLOT_COUNT UINT32_C({NUM_PUPPET_SLOTS})',
        f'#define SE64_COOP_DEFAULT_OUTFIT_FID    UINT32_C(0x{VANILLA_OTFT_FARM_CLOTHES01:08x})',
        '',
        '/* Expected TESForm::formType (+0x1a) byte values */',
    ]
    for rtype, fbyte in FORM_TYPE_BYTES.items():
        clean = rtype.rstrip('_')
        lines.append(f'#define SE64_COOP_FORMTYPE_{clean:<4s}         UINT8_C(0x{fbyte:02x})')
    lines.append('')
    lines.append('/* Local 12-bit ESL FormIDs (runtime FormID = 0xFE000000 | (esl_slot << 12) | local_id) */')
    for item in catalog:
        lines.append(f'#define {item.c_macro:<40s} UINT16_C(0x{item.local_form_id:04x})')
    lines.extend([
        '',
        '/* Vanilla Skyrim.esm playable race FormIDs */',
    ])
    for race_name, race_fid in PLAYABLE_RACES:
        lines.append(f'#define SE64_COOP_RACE_{race_name.upper():<10s}               UINT32_C(0x{race_fid:08x})')
    lines.extend([
        '',
        'typedef struct Se64CoopEspRecordSpec64 {',
        '    uint16_t    local_form_id;',
        '    uint8_t     form_type;',
        '    const char *edid;',
        '} Se64CoopEspRecordSpec64;',
        '',
        'static const Se64CoopEspRecordSpec64 SE64_COOP_ESP_RECORDS64[] = {',
    ])
    for item in catalog:
        clean = item.record_type.rstrip('_')
        lines.append(
            f'    {{ UINT16_C(0x{item.local_form_id:04x}), SE64_COOP_FORMTYPE_{clean:<4s}, "{item.edid}" }},'
        )
    lines.extend([
        '};',
        '',
        'static inline uint32_t se64_coop_esp_runtime_form_id(uint16_t esl_slot, uint16_t local_id) {',
        '    return UINT32_C(0xFE000000) | ((uint32_t)(esl_slot & 0x0FFFu) << 12) | (uint32_t)(local_id & 0x0FFFu);',
        '}',
        '',
        'static inline uint16_t se64_coop_esp_puppet_local_id(uint32_t race_form_id, int is_female) {',
        '    uint16_t sex_off = is_female ? UINT16_C(1) : UINT16_C(0);',
        '    switch (race_form_id) {',
    ])
    fid = FORM_NPC_PUPPET_BASE
    for race_name, _ in PLAYABLE_RACES:
        lines.append(
            f'        case SE64_COOP_RACE_{race_name.upper()}: return (uint16_t)(UINT16_C(0x{fid:04x}) + sex_off);'
        )
        fid += 2
    lines.extend([
        '        default: return (uint16_t)(SE64_COOP_ESP_NPC_PUPPET_NORD_M + sex_off);',
        '    }',
        '}',
        '',
        'static inline uint16_t se64_coop_esp_slot_puppet_local_id(uint16_t slot) {',
        f'    uint16_t clamped = (slot < {NUM_PUPPET_SLOTS}u) ? slot : UINT16_C(0);',
        '    return (uint16_t)(SE64_COOP_ESP_NPC_PUPPET_SLOT0 + clamped);',
        '}',
        '',
        '#ifdef __cplusplus',
        '}',
        '#endif',
        '',
        '#endif /* SE64_COOP_ESP_FORMIDS64_H */',
        '',
    ])
    return '\n'.join(lines)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description='Generate clean-room ESL-flagged SE64Coop.esp')
    ap.add_argument('--out', type=Path, help='Output path for SE64Coop.esp')
    ap.add_argument('--manifest-json', type=str, help='Write deterministic JSON manifest (path or "-" for stdout)')
    ap.add_argument('--c-header', type=Path, help='Write clean-room C FormID header (e.g. coop_esp_formids64.h)')
    ap.add_argument('--verify', action='store_true', help='Verify generated TES4 structure')
    args = ap.parse_args(argv)

    if not args.out and not args.manifest_json and not args.c_header and not args.verify:
        ap.error('specify at least one of --out, --manifest-json, --c-header, or --verify')

    blob = generate_se64coop_esp_bytes()

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_bytes(blob)

    if args.manifest_json:
        manifest_text = json.dumps(build_manifest(blob), indent=2) + '\n'
        if args.manifest_json == '-':
            sys.stdout.write(manifest_text)
        else:
            mp = Path(args.manifest_json)
            mp.parent.mkdir(parents=True, exist_ok=True)
            mp.write_text(manifest_text, encoding='utf-8')

    if args.c_header:
        hdr_text = build_c_header(blob)
        args.c_header.parent.mkdir(parents=True, exist_ok=True)
        args.c_header.write_text(hdr_text, encoding='utf-8')

    if args.verify:
        info = verify_esp_structure(blob)
        print(
            f'SE64Coop.esp VERIFIED: size={info["size"]}B sha256={info["sha256"]} '
            f'esl={info["esl"]} esm={info["esm"]} masters={info["masters"]} '
            f'grups={len(info["grups"])} records={info["record_count"]} '
            f'internal_refs={info["internal_ref_count"]} master_refs={info["master_ref_count"]} '
            f'bad_parse={info["bad_parse"]}'
        )
    elif args.out and args.manifest_json != '-':
        print(f'Wrote {args.out} ({len(blob)} bytes, sha256={hashlib.sha256(blob).hexdigest()})')
    return 0


if __name__ == '__main__':
    sys.exit(main())
