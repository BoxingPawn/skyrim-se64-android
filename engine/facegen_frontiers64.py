#!/usr/bin/env python3
"""Bounded FaceGen / character creation / intro scene candidate audit.

Original RTTI authenticates entry identity, not menu invocation. Native menu
callbacks below were independently decoded by the keyboard readiness audit.
This metadata-only scan cannot select quest, actor, preset, or tint inputs.
Keep its output private and use the actual bundle ELF for availability checks.
"""
import argparse
import json
from pathlib import Path
import sys
from newgame_closure64 import MAIN_SHA
from postcart_frontiers64 import main


ROLE_TYPES = {
    'race_menu': (
        r'RaceSexMenu', r'RaceSexCamera', r'ConfirmCloseRaceSexMenuCallback@[^@]+',
        r'\?\$BSTEventSink@UNameChangedEvent@RaceSexMenuEvent@@', r'MessageBoxMenu',
    ),
    'facegen_head_morph': (
        r'BSFaceGen(?:Model|ModelExtraData|AnimationData|BaseMorphExtraData|NiNode|'
        r'MorphData(?:Head|Hair)?|Keyframe(?:Exclusive|Multiple)?)',
        r'BGSHeadPart', r'TESRace', r'TESNPC',
    ),
    'facegen_tint_material': (
        r'BSLightingShaderMaterial(?:FacegenTint|HairTint)',
        r'BSBodyMorphOffsetsExtraData', r'NiMorphData',
    ),
    'facegen_resources': (
        r'BSResourceFaceGenBinaryFile', r'Entry@BSFaceGenModelMap',
        r'QueuedHandles@TRI@BSFaceGenDB',
        r'\?\$EntryDB@UDBTraits@(?:FG|TRI)@BSFaceGenDB@@@BSResource',
        r'\?\$BSAutoQueuedResourceCollection@VQueuedHandles@TRI@BSFaceGenDB@@',
        r'\?\$BSQueuedResourceCollection@V\?\$EntryDB@UDBTraits@TRI@BSFaceGenDB@@@BSResource@@\$01',
    ),
    'intro_scene_ai': (
        r'BGSScene(?:Action(?:Dialogue|Package|Timer)?|Info)?',
        r'Scene(?:Action|Phase)?ResultsCallBack@[^@]+',
        r'BGSProcedure(?:Sit|SitSleep|Travel|Wait|Say|Dialogue|DialogueActivate)'
        r'(?:ExecState)?',
        r'TES(?:Package|FollowPackageData|EscortPackageData)',
        r'BGSProcedureTree(?:Sequence|Simultaneous|Stacked)(?:ExecState)?',
    ),
    'name_keyboard_path': (r'BSWin32KeyboardDevice', r'BSKeyboardDevice', r'CharEvent'),
    'intro_scene_events': (
        r'\?\$BSTEventSink@UTESScene(?:Action|Phase)?Event@@',
        r'\?\$ConcreteEventCallbackFactory@VScene(?:Action|Phase)?ResultsCallBack@[^@]+@@@REFREventCallbacks',
        r'\?\$NativeFunction[01]@VBGSScene@@(?:PEAVTESQuest@@|X|_N|_NI)@BSScript',
        r'\?\$NativeFunction0@VTESObjectREFR@@PEAVBGSScene@@@BSScript',
    ),
    'window_messages': (),
}

AUDITED_ENTRIES = {'race_menu': [
    ('0x140952740', 'prior pinned RaceSexMenu constructor'),
    ('0x1409535b0', 'prior original native callback registration audit'),
    ('0x140953cc0', 'prior ChangeName callback audit'),
    ('0x140954c90', 'prior SetAllowTextInput callback audit'),
    ('0x140954cb0', 'prior ConfirmDone callback audit'),
], 'name_keyboard_path': [
    ('0x140cdfb18', 'prior keyboard conversion audit; independently checked original unwind fragment containing MapVirtualKeyA/ToUnicode'),
    ('0x140cdc480', 'prior original character-event enqueue audit'),
    ('0x140cdfee0', 'prior original keyboard state processing audit'),
], 'window_messages': [
    ('0x14064eab0', 'prior original WndProc audit; WM_CHAR is not an identified text-entry path'),
]}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument('--callbacks', type=Path)
    args, remaining = parser.parse_known_args()
    if args.callbacks:
        evidence = json.loads(args.callbacks.read_text())
        if evidence.get('image_sha256') != MAIN_SHA or not evidence.get('static_only'):
            raise ValueError('callback evidence image/scope mismatch')
        for row in evidence['rows']:
            role = 'callback_'+row['name']
            if role in ROLE_TYPES:
                raise ValueError('duplicate callback name')
            ROLE_TYPES[role] = ()
            AUDITED_ENTRIES[role] = [(row['target'],
                'original native registration candidate at '+row['registration_site'])]
    sys.argv = [sys.argv[0], *remaining]
    main(ROLE_TYPES, AUDITED_ENTRIES)
