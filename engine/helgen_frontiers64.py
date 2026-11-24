#!/usr/bin/env python3
"""Bounded Helgen execution/attack/Keep *candidate* dependency inventory.

RTTI authenticates class identities and individual primary/secondary slots.
These roles do not identify a selected quest, actor, spell, or dynamic receiver.
No HOST trace is supplied: execution status is unknown, never "not executed".
Reuse the byte-checked CFG walker and publish only private metadata.
"""
from postcart_frontiers64 import main


ROLE_TYPES = {
    'execution_killmove_camera': (
        r'(?:Decapitate|KillActor|KillMoveStart|KillMoveEnd|DeathStop|DeathEmote)Handler',
        r'(?:AnimatedCameraDeltaStart|AnimatedCameraStart|AnimatedCameraEnd|CameraShake)Handler',
        r'(?:PlayerCamera|PlayerCameraTransitionState|FirstPersonState|ThirdPersonState|BleedoutCameraState)',
        r'(?:FurnitureCameraState|TESFurniture|TESIdleForm|BGSIdleMarker|BGSIdleCollection|BSFurnitureMarkerNode)',
    ),
    'dragon_flight_ai': (
        r'DragonCameraState', r'Flight[A-Za-z0-9_]*Handler',
        r'(?:MovementAgentPathFollowerFlight|IMovementQueryFlight|DiveBombSpeedController)',
        r'BGSProcedure(?:FlightGrab|Hover|Orbit|Shout)(?:ExecState)?',
        r'CombatBehaviorTree(?:Flight|Shout)',
    ),
    'magic_shouts_projectiles': (
        r'(?:ActorMagicCaster|NonActorMagicCaster|MagicCaster|MagicTarget|NonActorMagicTarget)',
        r'(?:MagicItem|SpellItem|TESShout|EffectSetting|ActiveEffect)',
        r'(?:Projectile|MissileProjectile|ArrowProjectile|GrenadeProjectile|BeamProjectile|FlameProjectile|ConeProjectile|BarrierProjectile)',
        r'(?:Shout|VoiceSpellFire|LeftHandSpellFire|RightHandSpellFire)Handler',
        r'CombatMagicCaster[A-Za-z0-9_]*',
        r'(?:ValueModifierEffect|PeakValueModifierEffect|DualValueModifierEffect|AccumulatingValueModifierEffect|CloakEffect|StaggerEffect|ScriptEffect)',
    ),
    'effects_destruction': (
        r'(?:BGSDestructibleObjectForm|Explosion|Hazard|BGSExplosion|BGSHazard)',
        r'(?:BSTempEffect|BSTempEffectDebris|BSTempEffectParticle|BSTempEffectGeometryDecal|BSTempEffectSimpleDecal)',
        r'(?:BSParticleShader|BSEffectShader|BSEffectShaderMaterial|BSLightingShader|BSShaderProperty)',
        r'(?:NiParticleSystem|NiPSys[A-Za-z0-9_]*|BSPSys[A-Za-z0-9_]*)',
        r'hkbCameraShakeEventPayload',
        r'(?:BGSImpactData|BGSImpactDataSet|BGSImpactManager|BGSReferenceEffect|BSEffectShaderProperty)',
        r'ImageSpaceEffect[A-Za-z0-9_]*',
    ),
    'havok_ragdoll_collision': (
        r'(?:hkp|hka|bhk)[A-Za-z0-9_]+',
        r'(?:BGSRagdoll|BSIRagdollDriver|BSRagdollContactListenerModifier|BSRagdollContactListenerModifierInterface)',
        r'hkb(?:RagdollDriver|RagdollSceneModifier|ExtractRagdollPoseModifier|PoweredRagdollControlsModifier|RigidBodyRagdollControlsModifier)',
        r'(?:AddRagdoll|RemoveRagdoll|RagdollStart)Handler',
    ),
    'keep_combat_actor': (
        r'(?:Actor|PlayerCharacter|TESCombatStyle)',
        r'Combat[A-Za-z0-9_]+',
        r'(?:AttackBlock|HitFrame|AttackStop|AttackWinStart|AttackWinEnd|AnticipateAttack|WeaponSwing|WeaponLeftSwing)Handler',
        r'BGSProcedure(?:UseWeapon|UseMagic|Flee|Guard|Pursue)(?:ExecState)?',
    ),
    'keep_inventory_equip': (
        r'(?:InventoryMenu|ContainerMenu|MagicMenu|FavoritesMenu|Inventory3DManager|ActorEquipManager)',
        r'(?:TESObjectWEAP|TESObjectARMO|TESAmmo|TESContainer|InventoryEntryData|InventoryChanges)',
        r'(?:ReadyWeapon|Equip|Unequip|WeaponDraw|WeaponSheathe)Handler',
        r'NewInventoryMenuItemLoadTask',
    ),
    'keep_skill_tutorial_ui': (
        r'(?:LevelUpMenu|StatsMenu|TutorialMenu|HUDMenu|HUDObject|MessageBoxMenu|TrainingMenu)',
        r'(?:Health|Stamina|Magicka|ShoutMeter|EnemyHealth|Compass)',
    ),
    'scene_package_callbacks': (
        r'BGSScene(?:Action(?:Dialogue|Package|Timer)?|Info)?',
        r'Scene(?:Action|Phase)?ResultsCallBack@[^@]+',
        r'BGSProcedure(?:Sit|SitSleep|Travel|Wait|Say|Dialogue|DialogueActivate|UseIdleMarker|Activate)(?:ExecState)?',
        r'BGSProcedureTree(?:Sequence|Simultaneous|Stacked)(?:ExecState)?',
        r'(?:TESPackage|TESQuest)',
        r'\?\$BSTEventSink@UTESScene(?:Action|Phase)?Event@@',
    ),
    'keep_doors_cell_transition': (
        r'(?:CellLoaderTask|TESObjectCELL|TESObjectDOOR|LoadingMenu|LoadWaitSpinner|BSDoorHavokController)',
        r'(?:NormalDoorFadeCallback|AutoDoorFadeCallback)@[^@]+',
    ),
}


if __name__ == '__main__':
    main(ROLE_TYPES, {})
