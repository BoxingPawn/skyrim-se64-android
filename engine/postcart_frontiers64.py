#!/usr/bin/env python3
"""Predict post-cart frontiers from authenticated RTTI entry candidates.

Role names describe a search scope, not proven method semantics or execution.
Only exact class names and narrowly named callback/event types seed the scan.
Do not resolve receivers by globally matching vtable offsets. Output is private
metadata; original bytes and disassembly are never serialized.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re

from frontier_scan64 import checked_vtables, declared_tables, inspect
from newgame_closure64 import MAIN_SHA
from pe64 import Image
from vtarget_harvest64 import harvest_vtables


# Search classes are independently named by original MSVC RTTI. Secondary
# vtables remain separate; a complete-object class does not type a callsite.
ROLE_TYPES = {
    'character_creation': (
        r'RaceSexMenu', r'RaceSexCamera', r'ConfirmCloseRaceSexMenuCallback@[^@]+',
        r'\?\$BSTEventSink@UNameChangedEvent@RaceSexMenuEvent@@', r'MessageBoxMenu',
        r'BSFaceGen(?:Model|AnimationData|MorphData(?:Head|Hair)?|Keyframe(?:Exclusive|Multiple)?)',
    ),
    'dialogue_subtitles': (r'DialogueMenu', r'DialogueHandler', r'SubtitleManager',
                           r'BGSSceneActionDialogue', r'BGSProcedureDialogue(?:Activate)?ExecState'),
    'hud_compass': (r'HUDMenu', r'HUDObject', r'HUDCompass', r'Compass', r'EnemyHealth',
                    r'Health', r'Stamina', r'Magicka', r'CrosshairPickData'),
    'player_controls_camera': (
        r'PlayerControls', r'PlayerCamera', r'PlayerCameraTransitionState',
        r'FirstPersonState', r'ThirdPersonState', r'DragonCameraState',
        r'LookHandler', r'MovementHandler', r'SprintHandler', r'JumpHandler',
        r'SneakHandler', r'ActivateHandler', r'ReadyWeaponHandler',
        r'MovementHandlerAgentPlayerControls(?:ActionTrigger)?',
    ),
    'combat_damage_death': (
        r'Actor', r'PlayerCharacter', r'AttackBlockHandler', r'HitFrameHandler',
        r'DeathStopHandler', r'DeathEmoteHandler', r'HealthDamageFunctor',
        r'CombatBehaviorMelee', r'CombatBehaviorMeleeAttack', r'CombatController',
        r'CombatInventoryItemMelee', r'CombatHitCone',
    ),
    'physics_ragdoll_jobs': (
        r'JobThread@BSJobs', r'bhkTaskletThread', r'hkCpuJobThreadPool',
        r'hkJobThreadPool', r'hkpWorld', r'bhkWorld', r'hkpSimulation',
        r'hkpMultithreadedSimulation', r'bhkRigidBody', r'hkpRigidBody',
        r'bhkRagdollController', r'bhkRagdollPenetrationUtil',
        r'hkaRagdollInstance', r'bhkRagdollTemplate',
        r'AddRagdollHandler', r'RemoveRagdollHandler', r'RagdollStartHandler',
    ),
    'keep_cell_transition': (
        r'CellLoaderTask', r'TESObjectCELL', r'TESObjectDOOR', r'LoadingMenu',
        r'NormalDoorFadeCallback@[^@]+', r'AutoDoorFadeCallback@[^@]+',
        r'BSDoorHavokController', r'LoadWaitSpinner',
    ),
    'autosave': (r'BGSSaveLoadManager', r'Thread@BGSSaveLoadManager',
                 r'SaveOperationRequest@saveload@bgs', r'Request@saveload@bgs',
                 r'BGSSaveGameBuffer', r'BGSSaveFormBuffer', r'BSFile',
                 r'BSSaveDataSystemUtility'),
}

# Independently decoded entries retained by the earlier save/JobThread audits.
# Seeding these does not close the save serialization graph, select an
# autosave trigger, or create a NEW -> JobThread edge.
AUDITED_ENTRIES = {
    'character_creation': [('0x140952740', 'previous pinned RaceSexMenu constructor audit')],
    'physics_ragdoll_jobs': [
        ('0x140f21030', 'previous pinned BSJobs thread-start audit'),
        ('0x140cf7b70', 'previous pinned JobThread audit'),
        ('0x140d02843', 'previous pinned tasklet audit'),
    ],
    'autosave': [
        ('0x140611b40', 'audit_saveio64.ROOTS: save-manager reader candidate'),
        ('0x140611d60', 'audit_saveio64.ROOTS: save finalizer; indirect filename builder'),
        ('0x140615b00', 'audit_saveio64.ROOTS: second backup rotation'),
        ('0x140612bf0', 'audit_saveio64.ROOTS: save-header builder'),
        ('0x140619d10', 'audit_saveio64.ROOTS: save ordering'),
        ('0x140622bd0', 'audit_saveio64.ROOTS: save housekeeping'),
        ('0x14152f010', 'audit_saveio64.ROOTS: save-directory builder'),
        ('0x14152f150', 'audit_saveio64.ROOTS: ESS name builder'),
        ('0x141531180', 'audit_saveio64.ROOTS: save-target builder'),
    ],
}


def role_seeds(vtables, role_types=None):
    """Retain every slot's provenance, including shared/secondary methods."""
    role_types = ROLE_TYPES if role_types is None else role_types
    result = {role: [] for role in role_types}
    for row in vtables:
        for role, patterns in role_types.items():
            if not any(re.fullmatch(r'\.\?A[UV](?:'+p+r')@@', row['type'])
                       for p in patterns):
                continue
            for slot, target in enumerate(row['slots']):
                result[role].append({
                    'target': target, 'type': row['type'], 'vtable': row['address'],
                    'slot': slot, 'object_offset': row['offset'],
                    'col': row['col'], 'type_descriptor': row['type_descriptor'],
                    'selection': 'RTTI method entry candidate; dynamic invocation unproved',
                })
    return result


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2)+'\n')


def main(role_types=None, audited_entries=None):
    role_types = ROLE_TYPES if role_types is None else role_types
    audited_entries = AUDITED_ENTRIES if audited_entries is None else audited_entries
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--image', type=Path, required=True)
    ap.add_argument('--tables', type=Path, required=True)
    ap.add_argument('--vtables', type=Path, help='optional inventory; every slot rechecked against original bytes')
    ap.add_argument('--output', type=Path, required=True)
    ap.add_argument('--depth', type=int, default=18)
    ap.add_argument('--max-functions', type=int, default=100000)
    ap.add_argument('--max-instructions', type=int, default=8192)
    a = ap.parse_args()
    # Prevent an accidental public/raw report beside the tool or in its repo.
    if Path(__file__).resolve().parent in a.output.resolve().parents:
        raise ValueError('analysis output must be outside the source tree')
    im = Image(a.image)
    if im.sha256 != MAIN_SHA:
        raise ValueError('original PE SHA mismatch')
    a.output.mkdir(parents=True, exist_ok=True)
    inventory = (json.loads(a.vtables.read_text()) if a.vtables else
                 {'image_sha256': im.sha256, 'vtables': harvest_vtables(im)})
    checked = checked_vtables(im, inventory)
    vtables = inventory['vtables']
    roles = role_seeds(vtables, role_types)
    for role, entries in audited_entries.items():
        for target, provenance in entries:
            address = int(target, 0)
            if not im.executable(address):
                raise ValueError('nonexecutable audited entry')
            im.decode(address)
            roles[role].append({'target': target, 'provenance': provenance,
                                'selection': 'separately seeded audited entry; invocation unproved'})
    roots = sorted({int(row['target'], 0) for rows in roles.values() for row in rows})
    if not roots or any(not rows for rows in roles.values()):
        raise ValueError('empty post-cart search role')
    tables = declared_tables(json.loads(a.tables.read_text()), im.sha256)
    write_json(a.output/'seeds.json', {'image_sha256': im.sha256,
                                     'static_prediction_only': True, 'roles': roles})
    write_json(a.output/'vtables.json', inventory)
    print(json.dumps({'candidate_roots': len(roots), 'role_slots': {
        role: len(rows) for role, rows in roles.items()}}), flush=True)
    graph = inspect(im, roots, tables, a.max_functions, a.depth,
                    a.max_instructions, True,
                    lambda f, q, i: print(f'functions={f} pending={q} sites={i}', flush=True),
                    checked)
    graph.update(image_sha256=im.sha256,
                 role_types=role_types, audited_entries=audited_entries,
                 tables_sha256=hashlib.sha256(a.tables.read_bytes()).hexdigest(),
                 seeds_sha256=hashlib.sha256((a.output/'seeds.json').read_bytes()).hexdigest(),
                 tool_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                 source_sha256={p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                                for p in sorted(Path(__file__).parent.glob('lift*.py'))})
    write_json(a.output/'graph.json', graph)
    print(json.dumps({k: graph[k] for k in ('scanned_functions', 'unique_instruction_sites',
                                          'pending_candidates', 'depth_limited_functions')}))


if __name__ == '__main__':
    main()
