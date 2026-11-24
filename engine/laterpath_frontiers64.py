#!/usr/bin/env python3
"""Predict Keep -> Riverwood -> Whiterun engine dependencies, never coverage.

Exact original RTTI types define search scopes, not behavior of a particular
NPC, quest, cell or virtual invocation. Secondary and inherited slots retain
their provenance. Quest/Papyrus/SWF data selection remains outside this scan.
Use the paired actual bundle ELF to audit availability of candidate entries.
"""
from postcart_frontiers64 import AUDITED_ENTRIES as PRIOR_ENTRIES
from postcart_frontiers64 import ROLE_TYPES as PRIOR_TYPES
from postcart_frontiers64 import main


ROLE_TYPES = {
    'keep_doors_cells': PRIOR_TYPES['keep_cell_transition'],
    'keep_combat_actors': PRIOR_TYPES['combat_damage_death'],
    'loot_inventory': (r'ContainerMenu', r'InventoryMenu', r'NewInventoryMenuItemLoadTask',
                       r'QuestItemFilter@InventoryUtils'),
    'skills_magic_favorites': (r'LevelUpMenu', r'StatsMenu', r'MagicMenu',
                             r'FavoritesMenu', r'MagicFavorites', r'FavoritesHandler',
                             r'ConfirmLevelUpAttributeCallback@[^@]+'),
    'lockpicking': (r'LockpickingMenu',),
    'follower_ai_packages': (
        r'TESPackage', r'TESFollowPackageData', r'TESEscortPackageData',
        r'ActorPackageData', r'EscortActorPackageData', r'BGSSceneActionPackage',
        r'BGSProcedure(?:Follow|FollowTo|Escort|Travel|Activate|Wait)(?:ExecState)?',
        r'BGSProcedureTree(?:Sequence|Simultaneous|Stacked)(?:ExecState)?',
        r'MovementAgentPathFollower(?:Standard|Virtual)',
    ),
    'tamriel_streaming_lod': (
        r'TESWorldSpace', r'TESObjectLAND', r'BGSTerrainManager',
        r'BGSQueuedTerrain(?:InitialLoad|Update|Upgrade|Downgrade)',
        r'BGSDistantObjectBlock', r'BGSDistantTreeBlock', r'BSTerrainEffect',
        r'BSLODTriShape', r'BSLODMultiIndexTriShape', r'BSMeshLODTriShape',
        r'BSLightingShaderMaterialLODLandscape',
    ),
    'weather_sky_water': (
        r'TESWeather', r'Sky', r'SkyObject', r'SkyEffectController',
        r'Atmosphere', r'Clouds', r'Moon', r'Sun', r'Precipitation',
        r'TESWater(?:Form|Object|Reflections|Normals|Displacement)',
        r'BSSkyShader', r'BSWaterShader',
    ),
    'riverwood_dialogue_barter': PRIOR_TYPES['dialogue_subtitles'] + (
        r'BarterMenu', r'DialoguePackage', r'TESDialoguePackageData',
        r'BGSProcedure(?:Sandbox|Say|ForceGreet|Wander)(?:ExecState)?',
    ),
    'map_fast_travel': (r'MapMenu', r'LocalMapMenu', r'InputHandler@LocalMapMenu',
                        r'FastTravelConfirmCallback@[^@]+', r'FadeThenFastTravelCallback@[^@]+'),
    'journal_quests': (r'JournalMenu', r'Journal_QuestsTab', r'TESQuest',
                       r'BGSStoryManagerQuest(?:Finder|Node)', r'QueuedPromoteQuestTask',
                       r'QuestCallbackMgr@SkyrimScript'),
    'papyrus_vm': (
        r'SkyrimVM', r'VirtualMachine@Internal@BSScript',
        r'CodeTasklet@Internal@BSScript', r'ScriptFunction@Internal@BSScript',
        r'CompiledScriptLoader@BSScript', r'NativeFunctionStub@Internal@BSScript',
        r'SimpleAllocMemoryPagePolicy@BSScript', r'ObjectBindPolicy@SkyrimScript',
        r'Store@SkyrimScript', r'HandlePolicy@SkyrimScript',
    ),
    'save_load_menus': PRIOR_TYPES['autosave'] + (
        r'Journal_SystemTab', r'LoadGameMenu', r'SaveGameMenu',
        r'LoadMenuOpenCloseListener@[^@]+',
        r'SaveFileHandleReaderWriter@SkyrimScript',
    ),
}

# Whiterun gates/Dragonsreach use the same separately seeded door/cell engine
# search scope. No address is labelled a specific destination or quest stage.
AUDITED_ENTRIES = {'save_load_menus': PRIOR_ENTRIES['autosave']}


if __name__ == '__main__':
    main(ROLE_TYPES, AUDITED_ENTRIES)
