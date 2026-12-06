#ifndef SE64_COOP_PUPPET_VISUALS64_H
#define SE64_COOP_PUPPET_VISUALS64_H
/* SE64 Co-op Puppet Visuals v2: Live Animations, Equipment Sync & Dark-Face-Free Appearance.
 * Target binary: Skyrim Special Edition GOG 1.6.1179.0 (AMD64 PE32+, ImageBase 0x140000000).
 *
 * ZERO private PE bytes, raw disassembly dumps, or GPL code are embedded here.
 * All 40 SHA-256 code-range pins, RVAs, struct field offsets, and Win64 ABI signatures were
 * independently derived from the local read-only GOG SkyrimSE.exe (SHA-256 9b0fc788...).
 *
 * Pure C11, zero external libraries, zero dynamic heap allocation, never modifies runtime.h.
 */

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#endif
#include "../coop_engine_hooks64.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#include "../coop_esp_formids64.h"
#include "coop_interp64.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ==============================================================================================
 * 1. Verified GOG 1.6.1179.0 Globals, RVAs, VTable Offsets & Struct Offsets
 * ============================================================================================== */

/* Globals (VA = SE64_WH_IMAGE_BASE + RVA) */
#define SE64_PVIS_RVA_USE_FACEGEN_PREPROC       UINT32_C(0x0200e378) /* uint8_t bUseFaceGenPreprocessedHeads:General */
#define SE64_PVIS_RVA_FACEDATA_SENTINEL         UINT32_C(0x01ffa690) /* static empty TESNPC::FaceData sentinel */
#define SE64_PVIS_VA_USE_FACEGEN_PREPROC        SE64_COOP_VA(SE64_PVIS_RVA_USE_FACEGEN_PREPROC)
#define SE64_PVIS_VA_FACEDATA_SENTINEL          SE64_COOP_VA(SE64_PVIS_RVA_FACEDATA_SENTINEL)

/* FormType byte values (TESForm +0x1a) */
enum Se64CoopPvisFormType64 {
    SE64_PVIS_FT_TXST = 0x07u, /* BGSTextureSet (faceDetails) */
    SE64_PVIS_FT_HDPT = 0x0cu, /* BGSHeadPart */
    SE64_PVIS_FT_RACE = 0x0eu, /* TESRace */
    SE64_PVIS_FT_SPEL = 0x16u, /* SpellItem */
    SE64_PVIS_FT_ARMO = 0x1au, /* TESObjectARMO */
    SE64_PVIS_FT_LIGH = 0x1fu, /* TESObjectLIGH (torch) */
    SE64_PVIS_FT_WEAP = 0x29u, /* TESObjectWEAP */
    SE64_PVIS_FT_AMMO = 0x2au, /* TESAmmo */
    SE64_PVIS_FT_NPC  = 0x2bu, /* TESNPC */
    SE64_PVIS_FT_SHOU = 0x77u, /* TESShout */
    SE64_PVIS_FT_EQUP = 0x78u, /* BGSEquipSlot */
    SE64_PVIS_FT_OTFT = 0x7du, /* BGSOutfit */
    SE64_PVIS_FT_CLFM = 0x85u  /* BGSColorForm */
};

/* Vanilla Skyrim.esm BGSEquipSlot FormIDs */
#define SE64_PVIS_EQUP_RIGHT_HAND               UINT32_C(0x00013f42)
#define SE64_PVIS_EQUP_LEFT_HAND                UINT32_C(0x00013f43)
#define SE64_PVIS_EQUP_EITHER_HAND              UINT32_C(0x00013f44)
#define SE64_PVIS_EQUP_BOTH_HANDS               UINT32_C(0x00013f45)
#define SE64_PVIS_EQUP_SHIELD                   UINT32_C(0x000141e8)
#define SE64_PVIS_EQUP_VOICE                    UINT32_C(0x00025bee)

/* VTable Offsets */
#define SE64_PVIS_VT_ANIM_GET_FLOAT             0x080u /* IAnimGraphMgrHolder(+0x38)::GetGraphVariableFloat */
#define SE64_PVIS_VT_ANIM_GET_INT               0x088u /* IAnimGraphMgrHolder(+0x38)::GetGraphVariableInt */
#define SE64_PVIS_VT_ANIM_GET_BOOL              0x090u /* IAnimGraphMgrHolder(+0x38)::GetGraphVariableBool */
#define SE64_PVIS_VT_ACTOR_GET_FACENODE         0x308u /* Character::GetFaceNode */
#define SE64_PVIS_VT_REFR_GET_CURRENT_3D        0x380u /* TESObjectREFR::GetCurrent3D */
#define SE64_PVIS_VT_ACTOR_GET_BIPED_1P         0x3f0u /* Actor::GetBiped(bool firstPerson) */
#define SE64_PVIS_VT_ACTOR_GET_BIPED            0x3f8u /* Actor::GetBiped(void) */
#define SE64_PVIS_VT_ACTOR_DRAW_WEAPON          0x530u /* Actor::DrawWeaponMagicHands(bool draw) */

/* Actor / PlayerCharacter / AIProcess / BipedAnim / NiAVObject Offsets */
#define SE64_PVIS_OFF_REFR_LOADED_DATA          0x068u /* LOADED_REF_DATA* */
#define SE64_PVIS_OFF_LOADED_DATA_3D            0x068u /* NiAVObject* data3D */
#define SE64_PVIS_OFF_ACTOR_SELECTED_SPELLS     0x1c8u /* SpellItem* selectedSpells[4] (0=L,1=R,2=Other,3=Inst) */
#define SE64_PVIS_OFF_ACTOR_SELECTED_POWER      0x1e8u /* TESForm* selectedPower (SHOU or SPEL) */
#define SE64_PVIS_OFF_ACTOR_RACE                0x1f8u /* TESRace* race */
#define SE64_PVIS_OFF_PLAYER_TINT_DATA          0xb18u /* TintMask** data */
#define SE64_PVIS_OFF_PLAYER_TINT_SIZE          0xb28u /* uint32_t size */
#define SE64_PVIS_OFF_TINTMASK_COLOR            0x008u /* uint32_t RGBA */
#define SE64_PVIS_OFF_TINTMASK_ALPHA            0x00cu /* float alpha */
#define SE64_PVIS_OFF_TINTMASK_TYPE             0x010u /* uint32_t tintType (6 = SkinTone) */

#define SE64_PVIS_OFF_AIPROC_EQUIP_LEFT         0x0f0u /* TESForm* equippedLeftHand */
#define SE64_PVIS_OFF_AIPROC_EQUIP_RIGHT        0x0f8u /* TESForm* equippedRightHand */
#define SE64_PVIS_OFF_MHPROC_FACENODE           0x170u /* BSFaceGenNiNode* */
#define SE64_PVIS_OFF_MHPROC_LEFT_ENTRY         0x220u /* InventoryEntryData* */
#define SE64_PVIS_OFF_MHPROC_RIGHT_ENTRY        0x260u /* InventoryEntryData* */
#define SE64_PVIS_OFF_MHPROC_BOTH_ENTRY         0x268u /* InventoryEntryData* */

#define SE64_PVIS_OFF_BIPED_OBJECTS             0x010u /* BipedObjectData objects[42] */
#define SE64_PVIS_BIPED_OBJ_STRIDE              0x078u /* 120 bytes per slot */
#define SE64_PVIS_BIPED_SLOT_COUNT              42u
#define SE64_PVIS_OFF_BIPED_OBJ_ITEM            0x000u /* TESForm* item */
#define SE64_PVIS_OFF_BIPED_OBJ_PART            0x010u /* NiAVObject* partClone */
#define SE64_PVIS_OFF_BIPED_ACTOR_HANDLE        0x2770u

#define SE64_PVIS_OFF_INVCHANGES_ENTRIES        0x000u /* BSSimpleList<InventoryEntryData*>* */
#define SE64_PVIS_OFF_INVENTRY_OBJECT           0x000u /* TESBoundObject* */
#define SE64_PVIS_OFF_INVENTRY_EXTRAS           0x008u /* BSSimpleList<ExtraDataList*>* */
#define SE64_PVIS_OFF_INVENTRY_COUNT            0x010u /* int32_t countDelta */

/* NiAVObject / NiNode Offsets (SSE 1.6.1179.0) */
#define SE64_PVIS_OFF_NIAV_NAME                 0x010u /* BSFixedString name */
#define SE64_PVIS_OFF_NIAV_LOCAL_ROT            0x048u /* float[9] local.rotate */
#define SE64_PVIS_OFF_NIAV_LOCAL_POS            0x06cu /* float[3] local.translate */
#define SE64_PVIS_OFF_NIAV_LOCAL_SCALE          0x078u /* float    local.scale */
#define SE64_PVIS_OFF_NIAV_WORLD_ROT            0x07cu /* float[9] world.rotate */
#define SE64_PVIS_OFF_NIAV_WORLD_POS            0x0a0u /* float[3] world.translate */
#define SE64_PVIS_OFF_NIAV_WORLD_SCALE          0x0acu /* float    world.scale */
#define SE64_PVIS_OFF_NINODE_CHILDREN_DATA      0x118u /* NiPointer<NiAVObject>* data */
#define SE64_PVIS_OFF_NINODE_CHILDREN_SIZE      0x122u /* uint16_t size */

/* TESNPC Offsets (GOG 1.6.1179.0, FormType 0x2b) */
#define SE64_PVIS_OFF_NPC_BASE_FLAGS            0x038u /* uint32_t actorBaseFlags */
#define SE64_PVIS_NPC_FLAG_FEMALE               UINT32_C(0x00000001)
#define SE64_PVIS_NPC_FLAG_ESSENTIAL            UINT32_C(0x00000002)
#define SE64_PVIS_NPC_FLAG_CHARGEN_PRESET       UINT32_C(0x00000004) /* forces dynamic FaceGen/TINI load */
#define SE64_PVIS_NPC_FLAG_PROTECTED            UINT32_C(0x00000800)
#define SE64_PVIS_OFF_NPC_FULLNAME_SUBOBJ       0x0d8u /* TESFullName subobject */
#define SE64_PVIS_OFF_NPC_FULLNAME_STR          0x0e0u /* BSFixedString fullName (passed to SetFullName 0x140207730) */
#define SE64_PVIS_OFF_NPC_RACE                  0x158u /* TESRace* race */
#define SE64_PVIS_OFF_NPC_HEAD_RELATED          0x1c8u /* HeadRelatedData* { BGSColorForm*, BGSTextureSet* } */
#define SE64_PVIS_OFF_NPC_FACE_NPC              0x1f0u /* TESNPC* faceNPC */
#define SE64_PVIS_OFF_NPC_HEIGHT                0x1f8u /* float height (NAM6) */
#define SE64_PVIS_OFF_NPC_WEIGHT                0x1fcu /* float weight (NAM7) */
#define SE64_PVIS_OFF_NPC_DEFAULT_OUTFIT        0x218u /* BGSOutfit* defaultOutfit */
#define SE64_PVIS_OFF_NPC_SLEEP_OUTFIT          0x220u /* BGSOutfit* sleepOutfit */
#define SE64_PVIS_OFF_NPC_HEADPARTS             0x238u /* BGSHeadPart** headParts */
#define SE64_PVIS_OFF_NPC_NUM_HEADPARTS         0x240u /* uint8_t numHeadParts */
#define SE64_PVIS_OFF_NPC_BODY_TINT_R           0x246u /* uint8_t bodyTintColor.r */
#define SE64_PVIS_OFF_NPC_BODY_TINT_G           0x247u /* uint8_t bodyTintColor.g */
#define SE64_PVIS_OFF_NPC_BODY_TINT_B           0x248u /* uint8_t bodyTintColor.b */
#define SE64_PVIS_OFF_NPC_FACEDATA              0x258u /* FaceData* (size 0x5c: morphs[19] + parts[4]) */
#define SE64_PVIS_OFF_NPC_TINT_LAYERS           0x260u /* BSTArray<Layer*>* tintLayers */
#define SE64_PVIS_OFF_CLFM_COLOR                0x030u /* uint32_t BGSColorForm::color RGBA */
#define SE64_PVIS_OFF_HDPT_TYPE                 0x06cu /* uint32_t BGSHeadPart::type */

/* Verified Callable Engine Entry Points (GOG 1.6.1179.0 RVAs) */
#define SE64_PVIS_RVA_FN_BSFIXED_CSTR_CTOR      UINT32_C(0x00cedff0) /* BSFixedString* (BSFixedString*, const char*) */
#define SE64_PVIS_RVA_FN_GET_GRAPH_VAR_BOOL     UINT32_C(0x006a5840)
#define SE64_PVIS_RVA_FN_GET_GRAPH_VAR_INT      UINT32_C(0x006a58a0)
#define SE64_PVIS_RVA_FN_GET_GRAPH_VAR_FLOAT    UINT32_C(0x006a5900)
#define SE64_PVIS_RVA_FN_ACTOR_DRAW_WEAPON      UINT32_C(0x00665140)
#define SE64_PVIS_RVA_FN_PLAYER_DRAW_WEAPON     UINT32_C(0x00765c30)
#define SE64_PVIS_RVA_FN_REFR_GET_CURRENT_3D    UINT32_C(0x002e55a0)
#define SE64_PVIS_RVA_FN_AIPROC_EQUIP_LEFT      UINT32_C(0x006dab20)
#define SE64_PVIS_RVA_FN_AIPROC_EQUIP_RIGHT     UINT32_C(0x006dab30)
#define SE64_PVIS_RVA_FN_ACTOR_GET_WEAPON       UINT32_C(0x006b98f0)
#define SE64_PVIS_RVA_FN_ACTOR_GET_SHIELD       UINT32_C(0x006b99e0)
#define SE64_PVIS_RVA_FN_ACTOR_GET_SHOUT        UINT32_C(0x006c67e0)
#define SE64_PVIS_RVA_FN_REFR_GET_INV_CHANGES   UINT32_C(0x00225800)
#define SE64_PVIS_RVA_FN_EQUIP_SPELL            UINT32_C(0x006cbca0)
#define SE64_PVIS_RVA_FN_UNEQUIP_SPELL          UINT32_C(0x006cc4e0)
#define SE64_PVIS_RVA_FN_EQUIP_SHOUT            UINT32_C(0x006cbd10)
#define SE64_PVIS_RVA_FN_UNEQUIP_SHOUT          UINT32_C(0x006cc550)
#define SE64_PVIS_RVA_FN_UNEQUIP_ALL            UINT32_C(0x006cbfe0)
#define SE64_PVIS_RVA_FN_GET_SLOT_LEFT          UINT32_C(0x00388ab0)
#define SE64_PVIS_RVA_FN_GET_SLOT_RIGHT         UINT32_C(0x00388ac0)
#define SE64_PVIS_RVA_FN_GET_SLOT_VOICE         UINT32_C(0x00388ae0)
#define SE64_PVIS_RVA_FN_QUEUE_NINODE_UPDATE    UINT32_C(0x00729140)
#define SE64_PVIS_RVA_FN_NPC_COPY_APPEARANCE    UINT32_C(0x003b7040)
#define SE64_PVIS_RVA_FN_NPC_CLEAR_HEADPARTS    UINT32_C(0x003be8d0)
#define SE64_PVIS_RVA_FN_NPC_CHANGE_HEADPART    UINT32_C(0x003b8870)
#define SE64_PVIS_RVA_FN_NPC_SET_HAIR_COLOR     UINT32_C(0x003b8750)
#define SE64_PVIS_RVA_FN_NPC_SET_DEFAULT_OUTFIT UINT32_C(0x003b8580)
#define SE64_PVIS_RVA_FN_NPC_SET_SKIN_FROM_TINT UINT32_C(0x003b8ec0)
#define SE64_PVIS_RVA_FN_SET_FULL_NAME          UINT32_C(0x00207730)
#define SE64_PVIS_RVA_FN_ACTOR_UPDATE_SKIN      UINT32_C(0x00436140)
#define SE64_PVIS_RVA_FN_ACTOR_UPDATE_HAIR      UINT32_C(0x00436170)
#define SE64_PVIS_RVA_FN_ACTOR_SET_RACE_IMPL    UINT32_C(0x0069d020)

/* ==============================================================================================
 * 2. Fail-Closed 40-Pin SHA-256 Code Verification Table (Zero PE Bytes Embedded)
 * ============================================================================================== */

static const Se64WhCodePin64 SE64_COOP_PVIS_PINS64[] = {
    /* Pillar 2: BSFixedString(const char*) ctor, Anim Graph Getters, DrawWeapon & GetCurrent3D (7 pins) */
    { UINT64_C(0x140cedff0),  43u, "3554c50cdb83589622f99a768bef9aaf80df371df723ed740aeb8250683c670b", "BSFixedString_Ctor_CStr_prolog" },
    { UINT64_C(0x1406a5840),  82u, "410defe36822680b68cdbddff5f8817cf2331bf30d5c52b234659ce47af7bae4", "Actor_GetGraphVarBool" },
    { UINT64_C(0x1406a58a0),  82u, "6a2ee787480209691b87230c0099445bc15d41395583653c0a3c48f70072edad", "Actor_GetGraphVarInt" },
    { UINT64_C(0x1406a5900),  82u, "441423ff074520255409bc6cfa587b76ea96c107c2a8a55e80b4ab438537d5d9", "Actor_GetGraphVarFloat" },
    { UINT64_C(0x140665140), 128u, "9e1605ab0f1e3b7240c23ab9a497cca5dfaf3d439757340ae61e1e874c892fd2", "Actor_DrawWeaponMagicHands_prolog" },
    { UINT64_C(0x140765c30),  64u, "41121ccad7398397ae99d7700eacecf7a16fc47670f876bf18c2c72761e366a5", "Player_DrawWeaponMagicHands_prolog" },
    { UINT64_C(0x1402e55a0),  55u, "885c5eecfc96f09bf54f64dfb85f2a27f8f878b9da7f08a5e8824d3119142a2b", "REFR_GetCurrent3D_vt380" },

    /* Pillar 3: Equipment Read & Apply (18 pins) */
    { UINT64_C(0x1406dab20),   8u, "8ff9c36b4ffcb80f1c352e4ca155a27f36748c61facda469eb0f52e664610324", "AIProcess_GetEquippedLeftHand" },
    { UINT64_C(0x1406dab30),   8u, "eb333ff4c34a3abc2b81abbba278481234127ff8f3b5d5bf64195ba653a51a21", "AIProcess_GetEquippedRightHand" },
    { UINT64_C(0x14070fd50),  51u, "2a115c3052dbf2c15698c7c5e25d91dae4863e842cb1f2ab4e9535ed5a45d8d3", "AIProcess_GetEquippedWeaponEntry" },
    { UINT64_C(0x1406b98f0),  41u, "91dc1d8199e71b1e4314dff716b7106a6b3ae41391bcf30aff50360885fed4c0", "Actor_GetEquippedWeapon" },
    { UINT64_C(0x1406b99e0),  46u, "b66803cddff1cdeed130f885f34e05d05700fec3e886df4cc1243f21c3c835c8", "Actor_GetEquippedShield" },
    { UINT64_C(0x1406c67e0),  21u, "b1d3c867efac2d6cc9a23a595e755a75f1e7b2c2c7bbbf28751d703245a9c058", "Actor_GetEquippedShout" },
    { UINT64_C(0x1409ea100),  86u, "3f2284d82aa9e915ff49fa0bed6395f15b131beb5f56611e3bbb597879160484", "Papyrus_Actor_GetEquippedSpell" },
    { UINT64_C(0x140215ea0), 166u, "c769b8c6e47e4f5fcdc99620448243567d83c6a1d3a59aee3a9870ea49533e4a", "BipedAnim_GetShield" },
    { UINT64_C(0x140225800),  18u, "0c82d344c41c9b73f611269d459ac8e3f0627940ef1da161906edf67c8b3ecf5", "REFR_GetInventoryChanges" },
    { UINT64_C(0x14015eed0), 128u, "8e33a887a42dd7c152a583f897875332c044329ee5d62079f2d84da2cefb57cc", "ExtraDataList_HasWorn_prolog" },
    { UINT64_C(0x1406cbca0), 103u, "8bc062b0e115c7676c1c1cc47ce65153d6808f8460246fe7bc1b740cb1a17486", "ActorEquipManager_EquipSpell" },
    { UINT64_C(0x1406cc4e0), 103u, "8edf24b934d932465688b1f40622ffb9575f38d83ece258a53fb5e2d82650cfa", "ActorEquipManager_UnequipSpell" },
    { UINT64_C(0x1406cbd10),  43u, "94cf6a1b339e1dec66d09545e09ac612d3c720e6a63946300371e7e6c134740d", "ActorEquipManager_EquipShout" },
    { UINT64_C(0x1406cc550),  43u, "86691f13ae0adbcc79e314a9a579308ae19706588bdb4ccec2c8e4234e58a187", "ActorEquipManager_UnequipShout" },
    { UINT64_C(0x1406cbfe0),  64u, "19d1630e661db2d0f412b7c57ccfb256c3e4b430e45c69610921bde7f4701581", "ActorEquipManager_UnequipAll_prolog" },
    { UINT64_C(0x140388ab0),  10u, "3d91e6187e2eefc315d17092af96855351b606d4a13dd2422be4a82f5ccc08ee", "BGSEquipSlot_GetLeftHand" },
    { UINT64_C(0x140388ac0),  10u, "fe3012f9c7fab0c8472690fab6982336ab24c83bc7cc0139b4f2a92584e5194f", "BGSEquipSlot_GetRightHand" },
    { UINT64_C(0x140388ae0),  10u, "48d9163723bbde096626c4fc4175eec5e2010d9a8a4acf221fedc2c710f3569a", "BGSEquipSlot_GetVoice" },

    /* Pillar 4: Character Appearance, FaceGen & Dark-Face Elimination (16 pins) */
    { UINT64_C(0x140729140), 128u, "0bbdb5c1eb69b7ef921d431e3017c2bb367ec105a39aea648988e560db374e1d", "Actor_QueueNiNodeUpdate_prolog" },
    { UINT64_C(0x140373f50), 100u, "265a96cf01f1cbf987a8fcbcf02b3901ddffc7f3db320b185f8e7cbfb7cbfad5", "Cmd_SetNPCWeight_PreprocessedHeadsToggle" },
    { UINT64_C(0x1403b7040), 128u, "10a7a5675c1b21306768ea74d9ac4799426ffcf1b8a40d1e6e821b2bf0a058ba", "TESNPC_CopyAppearance_prolog" },
    { UINT64_C(0x1403b71a0), 128u, "67311293ca907538fa35f73d431819a2b3a0fb4f97a68471c7d2fabea319d3b4", "TESNPC_CopyAppearance_faceData" },
    { UINT64_C(0x1403be8d0), 135u, "964396df2652aa93ef5cb24cc25af5b423a56eea7026b4e3a7acc6f654d15bdc", "TESNPC_ClearHeadParts" },
    { UINT64_C(0x1403b8870), 128u, "960562eb2c3b038082cabe98f0f546e176dedc531bdae92a755fb5cbf414806c", "TESNPC_ChangeHeadPart_prolog" },
    { UINT64_C(0x1403b8750), 134u, "2f8b774bb74053e2ad31c1b5ba79239ad36c70fc255a33a7bf3af8d504476e26", "TESNPC_SetHairColor" },
    { UINT64_C(0x1403b8580),  19u, "c6bd688df4bf57157d2680c54142b424af1b956349a9c3eddabb178de9f5eeb6", "TESNPC_SetDefaultOutfit" },
    { UINT64_C(0x1403b8ec0), 128u, "97245902690eebcea7dbef5a49c06798174a4ea1f3fb6214457f2ec8fe429e73", "TESNPC_SetSkinFromTint_prolog" },
    { UINT64_C(0x140207730), 128u, "3e6bcbb80c4ddfecef461411e1989f98310dc7ac94ae2c2d85714b6b7b6e5c50", "TESFullName_SetFullName_prolog" },
    { UINT64_C(0x140436140),  36u, "9f0e18a54fbdd903692c722fafd7d4abe3ee361c95c280c8d86d47def81e942d", "Actor_UpdateSkinColor" },
    { UINT64_C(0x140436170),  36u, "81ca782cf268051f0cbd66ec381003fb02991a3e05e960e8ccbcb411e60909ce", "Actor_UpdateHairColor" },
    { UINT64_C(0x14069d020), 128u, "a69619399d6d79bb55a337482543ce806704e1c73686c6109ddd5a51da9c8670", "Actor_SetRace_Impl_prolog" },
    { UINT64_C(0x14074c490), 102u, "70bf0c5c305fb23a4c028d54d133d8e55c08f1f9e28845bb618ddb5a869d910e", "PlayerCharacter_GetTintMask" },
    { UINT64_C(0x1403b5b0f),  96u, "72e4a624f98619882fa49bd90037ff710d36f64d7c42529e76a4a50dfb27ac8b", "TESNPC_Load_TINI_PreprocessedCheck" },
    { UINT64_C(0x1403b5337),  93u, "35e9db622855836d32c6f538827969b88dcd4bffa1550fb32277cc602e0ffcdd", "TESNPC_Load_NAM6_NAM7" },
};

#define SE64_COOP_PVIS_PIN_COUNT \
    (sizeof(SE64_COOP_PVIS_PINS64) / sizeof(SE64_COOP_PVIS_PINS64[0]))

static inline int se64_coop_pvis_verify_pins(SeCpu *c, size_t *failed_index_out) {
    return se64_wh_verify_pin_table64(
        c, SE64_COOP_PVIS_PINS64, SE64_COOP_PVIS_PIN_COUNT, failed_index_out
    );
}

/* ==============================================================================================
 * 3. Guest Stack String & BSFixedString Helper Primitives (Zero Dynamic Allocation)
 * ============================================================================================== */

#define SE64_PVIS_STACK_SCRATCH_BYTES  256u
#define SE64_PVIS_MAX_STR_LEN          120u

static inline int se64_pvis_write_cstr_(SeCpu *c, uint64_t va, const char *s, size_t cap) {
    if (!c || !va || !s || cap == 0u) return 0;
    size_t n = 0u;
    while (n + 1u < cap && s[n] != '\0') {
        if (!se64_coop_try_store_u8(c, va + (uint64_t)n, (uint8_t)s[n])) return 0;
        ++n;
    }
    return se64_coop_try_store_u8(c, va + (uint64_t)n, 0u);
}

static inline size_t se64_pvis_read_cstr_(SeCpu *c, uint64_t va, char *out, size_t cap) {
    if (!out || cap == 0u) return 0u;
    out[0] = '\0';
    if (!c || !va) return 0u;
    size_t n = 0u;
    while (n + 1u < cap) {
        uint8_t ch = 0u;
        if (!se64_wh_try_load_u8(c, va + (uint64_t)n, &ch)) break;
        if (ch == 0u) break;
        out[n++] = (char)ch;
    }
    out[n] = '\0';
    return n;
}

static inline int se64_pvis_bsfixed_ctor_(SeCpu *c, uint64_t bsf_va, uint64_t cstr_va, uint64_t reserve) {
    if (!se64_coop_try_store_u64(c, bsf_va, 0u)) return SE64_WH_ERR_MEMORY;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_BSFIXED_CSTR_CTOR);
    call.arg_count = 2u;
    call.iargs[0]  = bsf_va;
    call.iargs[1]  = cstr_va;
    return se64_coop_guest_call_with_scratch64(c, &call, reserve, NULL);
}

static inline void se64_pvis_bsfixed_dtor_(SeCpu *c, uint64_t bsf_va, uint64_t reserve) {
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_COOP_RVA_FN_BSFIXEDSTRING_DTOR);
    call.arg_count = 1u;
    call.iargs[0]  = bsf_va;
    (void)se64_coop_guest_call_with_scratch64(c, &call, reserve, NULL);
}

/* ==============================================================================================
 * 4. Pillar 2 — Live Animation Graph Getters/Setters, Edge Events & Skeleton Bone Probes
 * ============================================================================================== */

/* U0 anim_vars[] canonical slot indices (SE64_COOP_MAX_ANIM_VARS == 8) */
enum Se64CoopAnimVarSlot64 {
    SE64_COOP_AVAR_SPEED       = 0u, /* u16: round(clamp(Speed, 0..6553.5) * 10) */
    SE64_COOP_AVAR_DIRECTION   = 1u, /* u16: (int16_t)clamp(Direction_deg * 100, -18000..18000) + 18000 */
    SE64_COOP_AVAR_RHAND_TYPE  = 2u, /* u16: iRightHandType (0..12) */
    SE64_COOP_AVAR_LHAND_TYPE  = 3u, /* u16: iLeftHandType  (0..12) */
    SE64_COOP_AVAR_BOOL_MASK   = 4u, /* u16: bitmask of Se64CoopAnimBoolBits64 */
    SE64_COOP_AVAR_EVENT_ID    = 5u, /* u16: enum Se64CoopAnimEventId64 */
    SE64_COOP_AVAR_EVENT_SEQ   = 6u, /* u16: monotonic sequence counter for discrete events */
    SE64_COOP_AVAR_MOVE_STATE  = 7u  /* u16: ActorState1 & 0x3fff */
};

enum Se64CoopAnimBoolBits64 {
    SE64_COOP_ABOOL_SNEAKING     = (1u << 0),
    SE64_COOP_ABOOL_SPRINTING    = (1u << 1),
    SE64_COOP_ABOOL_EQUIPPING    = (1u << 2),
    SE64_COOP_ABOOL_IN_JUMP      = (1u << 3),
    SE64_COOP_ABOOL_BLOCKING     = (1u << 4),
    SE64_COOP_ABOOL_ATTACKING    = (1u << 5),
    SE64_COOP_ABOOL_STAGGERING   = (1u << 6),
    SE64_COOP_ABOOL_CAST_LEFT    = (1u << 7),
    SE64_COOP_ABOOL_CAST_RIGHT   = (1u << 8),
    SE64_COOP_ABOOL_WEAPON_DRAWN = (1u << 9),
    SE64_COOP_ABOOL_SWIMMING     = (1u << 10),
    SE64_COOP_ABOOL_MOUNTED      = (1u << 11),
    SE64_COOP_ABOOL_BLEEDING_OUT = (1u << 12),
    SE64_COOP_ABOOL_DEAD         = (1u << 13),
    SE64_COOP_ABOOL_SHOUTING     = (1u << 14)
};

enum Se64CoopAnimEventId64 {
    SE64_COOP_AEVT_NONE              = 0u,
    SE64_COOP_AEVT_WEAPON_DRAW       = 1u,
    SE64_COOP_AEVT_WEAPON_SHEATHE    = 2u,
    SE64_COOP_AEVT_ATTACK_START      = 3u,
    SE64_COOP_AEVT_ATTACK_LEFT_START = 4u,
    SE64_COOP_AEVT_POWER_ATTACK      = 5u,
    SE64_COOP_AEVT_BLOCK_START       = 6u,
    SE64_COOP_AEVT_BLOCK_STOP        = 7u,
    SE64_COOP_AEVT_SNEAK_START       = 8u,
    SE64_COOP_AEVT_SNEAK_STOP        = 9u,
    SE64_COOP_AEVT_SPRINT_START      = 10u,
    SE64_COOP_AEVT_SPRINT_STOP       = 11u,
    SE64_COOP_AEVT_JUMP_START        = 12u,
    SE64_COOP_AEVT_CAST_LEFT_START   = 13u,
    SE64_COOP_AEVT_CAST_RIGHT_START  = 14u,
    SE64_COOP_AEVT_CAST_STOP         = 15u,
    SE64_COOP_AEVT_BLEEDOUT_START    = 16u,
    SE64_COOP_AEVT_BLEEDOUT_STOP     = 17u,
    SE64_COOP_AEVT_STAGGER_START     = 18u,
    SE64_COOP_AEVT_BOW_DRAW          = 19u,
    SE64_COOP_AEVT_BOW_RELEASE       = 20u,
    SE64_COOP_AEVT_MT_STATE          = 21u
};

static inline const char *se64_coop_anim_event_name64(uint16_t event_id) {
    switch (event_id) {
        case SE64_COOP_AEVT_WEAPON_DRAW:       return "weaponDraw";
        case SE64_COOP_AEVT_WEAPON_SHEATHE:    return "weaponSheathe";
        case SE64_COOP_AEVT_ATTACK_START:      return "attackStart";
        case SE64_COOP_AEVT_ATTACK_LEFT_START: return "attackStartLeftHand";
        case SE64_COOP_AEVT_POWER_ATTACK:      return "attackPowerStartForward";
        case SE64_COOP_AEVT_BLOCK_START:       return "blockStart";
        case SE64_COOP_AEVT_BLOCK_STOP:        return "blockStop";
        case SE64_COOP_AEVT_SNEAK_START:       return "SneakStart";
        case SE64_COOP_AEVT_SNEAK_STOP:        return "SneakStop";
        case SE64_COOP_AEVT_SPRINT_START:      return "SprintStart";
        case SE64_COOP_AEVT_SPRINT_STOP:       return "SprintStop";
        case SE64_COOP_AEVT_JUMP_START:        return "JumpDirectionalStart";
        case SE64_COOP_AEVT_CAST_LEFT_START:   return "MLh_SpellAimedStart";
        case SE64_COOP_AEVT_CAST_RIGHT_START:  return "MRh_SpellAimedStart";
        case SE64_COOP_AEVT_CAST_STOP:         return "CastStop";
        case SE64_COOP_AEVT_BLEEDOUT_START:    return "BleedoutStart";
        case SE64_COOP_AEVT_BLEEDOUT_STOP:     return "BleedoutStop";
        case SE64_COOP_AEVT_STAGGER_START:     return "staggerStart";
        case SE64_COOP_AEVT_BOW_DRAW:          return "bowDraw";
        case SE64_COOP_AEVT_BOW_RELEASE:       return "bowRelease";
        case SE64_COOP_AEVT_MT_STATE:          return "MTState";
        default:                               return NULL;
    }
}

/* --- Typed Animation Graph Win64 Guest Callers --- */

static inline int se64_coop_call_get_graph_var_float(
    SeCpu *c, uint64_t actor_va, const char *var_name, float *out_val, uint8_t *ok_out
) {
    if (!out_val || !var_name || c->r[4] < 0x1000u + SE64_PVIS_STACK_SCRATCH_BYTES)
        return SE64_WH_ERR_ARG;
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    *out_val = 0.0f;
    if (ok_out) *ok_out = 0u;

    uint64_t scratch = (c->r[4] - SE64_PVIS_STACK_SCRATCH_BYTES) & ~UINT64_C(15);
    uint64_t bsf_va  = scratch + 0u;
    uint64_t out_va  = scratch + 16u;
    uint64_t str_va  = scratch + 32u;
    if (!se64_pvis_write_cstr_(c, str_va, var_name, SE64_PVIS_MAX_STR_LEN) ||
        !se64_coop_try_store_u32(c, out_va, 0u)) {
        return SE64_WH_ERR_MEMORY;
    }
    int rc = se64_pvis_bsfixed_ctor_(c, bsf_va, str_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;

    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_GET_GRAPH_VAR_FLOAT);
    call.arg_count = 3u;
    call.iargs[0]  = actor_va + SE64_WH_OFF_REFR_ANIM_HOLDER;
    call.iargs[1]  = bsf_va;
    call.iargs[2]  = out_va;
    uint64_t rax = 0u;
    rc = se64_coop_guest_call_with_scratch64(c, &call, SE64_PVIS_STACK_SCRATCH_BYTES, &rax);
    se64_pvis_bsfixed_dtor_(c, bsf_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;
    uint8_t ok = (rax & 0xffu) ? 1u : 0u;
    if (ok_out) *ok_out = ok;
    if (ok) {
        float fv = 0.0f;
        if (!se64_wh_try_load_f32(c, out_va, &fv)) return SE64_WH_ERR_MEMORY;
        *out_val = isfinite(fv) ? fv : 0.0f;
    }
    return SE64_WH_OK;
}

static inline int se64_coop_call_get_graph_var_int(
    SeCpu *c, uint64_t actor_va, const char *var_name, int32_t *out_val, uint8_t *ok_out
) {
    if (!out_val || !var_name || c->r[4] < 0x1000u + SE64_PVIS_STACK_SCRATCH_BYTES)
        return SE64_WH_ERR_ARG;
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    *out_val = 0;
    if (ok_out) *ok_out = 0u;

    uint64_t scratch = (c->r[4] - SE64_PVIS_STACK_SCRATCH_BYTES) & ~UINT64_C(15);
    uint64_t bsf_va  = scratch + 0u;
    uint64_t out_va  = scratch + 16u;
    uint64_t str_va  = scratch + 32u;
    if (!se64_pvis_write_cstr_(c, str_va, var_name, SE64_PVIS_MAX_STR_LEN) ||
        !se64_coop_try_store_u32(c, out_va, 0u)) {
        return SE64_WH_ERR_MEMORY;
    }
    int rc = se64_pvis_bsfixed_ctor_(c, bsf_va, str_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;

    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_GET_GRAPH_VAR_INT);
    call.arg_count = 3u;
    call.iargs[0]  = actor_va + SE64_WH_OFF_REFR_ANIM_HOLDER;
    call.iargs[1]  = bsf_va;
    call.iargs[2]  = out_va;
    uint64_t rax = 0u;
    rc = se64_coop_guest_call_with_scratch64(c, &call, SE64_PVIS_STACK_SCRATCH_BYTES, &rax);
    se64_pvis_bsfixed_dtor_(c, bsf_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;
    uint8_t ok = (rax & 0xffu) ? 1u : 0u;
    if (ok_out) *ok_out = ok;
    if (ok) {
        uint32_t uv = 0u;
        if (!se64_wh_try_load_u32(c, out_va, &uv)) return SE64_WH_ERR_MEMORY;
        *out_val = (int32_t)uv;
    }
    return SE64_WH_OK;
}

static inline int se64_coop_call_get_graph_var_bool(
    SeCpu *c, uint64_t actor_va, const char *var_name, uint8_t *out_val, uint8_t *ok_out
) {
    if (!out_val || !var_name || c->r[4] < 0x1000u + SE64_PVIS_STACK_SCRATCH_BYTES)
        return SE64_WH_ERR_ARG;
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    *out_val = 0u;
    if (ok_out) *ok_out = 0u;

    uint64_t scratch = (c->r[4] - SE64_PVIS_STACK_SCRATCH_BYTES) & ~UINT64_C(15);
    uint64_t bsf_va  = scratch + 0u;
    uint64_t out_va  = scratch + 16u;
    uint64_t str_va  = scratch + 32u;
    if (!se64_pvis_write_cstr_(c, str_va, var_name, SE64_PVIS_MAX_STR_LEN) ||
        !se64_coop_try_store_u8(c, out_va, 0u)) {
        return SE64_WH_ERR_MEMORY;
    }
    int rc = se64_pvis_bsfixed_ctor_(c, bsf_va, str_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;

    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_GET_GRAPH_VAR_BOOL);
    call.arg_count = 3u;
    call.iargs[0]  = actor_va + SE64_WH_OFF_REFR_ANIM_HOLDER;
    call.iargs[1]  = bsf_va;
    call.iargs[2]  = out_va;
    uint64_t rax = 0u;
    rc = se64_coop_guest_call_with_scratch64(c, &call, SE64_PVIS_STACK_SCRATCH_BYTES, &rax);
    se64_pvis_bsfixed_dtor_(c, bsf_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;
    uint8_t ok = (rax & 0xffu) ? 1u : 0u;
    if (ok_out) *ok_out = ok;
    if (ok) {
        uint8_t bv = 0u;
        if (!se64_wh_try_load_u8(c, out_va, &bv)) return SE64_WH_ERR_MEMORY;
        *out_val = bv ? 1u : 0u;
    }
    return SE64_WH_OK;
}

static inline int se64_coop_call_set_graph_var_float(
    SeCpu *c, uint64_t actor_va, const char *var_name, float val, uint8_t *ok_out
) {
    if (!var_name || !isfinite(val) || c->r[4] < 0x1000u + SE64_PVIS_STACK_SCRATCH_BYTES)
        return SE64_WH_ERR_ARG;
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (ok_out) *ok_out = 0u;

    uint64_t scratch = (c->r[4] - SE64_PVIS_STACK_SCRATCH_BYTES) & ~UINT64_C(15);
    uint64_t bsf_va  = scratch + 0u;
    uint64_t str_va  = scratch + 32u;
    if (!se64_pvis_write_cstr_(c, str_va, var_name, SE64_PVIS_MAX_STR_LEN))
        return SE64_WH_ERR_MEMORY;
    int rc = se64_pvis_bsfixed_ctor_(c, bsf_va, str_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;

    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va             = SE64_COOP_VA(SE64_COOP_RVA_FN_SET_GRAPH_VAR_FLOAT);
    call.arg_count      = 3u;
    call.float_arg_mask = 0x4u; /* arg 2 in XMM2 */
    call.iargs[0]       = actor_va + SE64_WH_OFF_REFR_ANIM_HOLDER;
    call.iargs[1]       = bsf_va;
    call.fargs[2]       = val;
    uint64_t rax = 0u;
    rc = se64_coop_guest_call_with_scratch64(c, &call, SE64_PVIS_STACK_SCRATCH_BYTES, &rax);
    se64_pvis_bsfixed_dtor_(c, bsf_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;
    if (ok_out) *ok_out = (rax & 0xffu) ? 1u : 0u;
    return SE64_WH_OK;
}

static inline int se64_coop_call_set_graph_var_int(
    SeCpu *c, uint64_t actor_va, const char *var_name, int32_t val, uint8_t *ok_out
) {
    if (!var_name || c->r[4] < 0x1000u + SE64_PVIS_STACK_SCRATCH_BYTES)
        return SE64_WH_ERR_ARG;
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (ok_out) *ok_out = 0u;

    uint64_t scratch = (c->r[4] - SE64_PVIS_STACK_SCRATCH_BYTES) & ~UINT64_C(15);
    uint64_t bsf_va  = scratch + 0u;
    uint64_t str_va  = scratch + 32u;
    if (!se64_pvis_write_cstr_(c, str_va, var_name, SE64_PVIS_MAX_STR_LEN))
        return SE64_WH_ERR_MEMORY;
    int rc = se64_pvis_bsfixed_ctor_(c, bsf_va, str_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;

    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_COOP_RVA_FN_SET_GRAPH_VAR_INT);
    call.arg_count = 3u;
    call.iargs[0]  = actor_va + SE64_WH_OFF_REFR_ANIM_HOLDER;
    call.iargs[1]  = bsf_va;
    call.iargs[2]  = (uint64_t)(uint32_t)val;
    uint64_t rax = 0u;
    rc = se64_coop_guest_call_with_scratch64(c, &call, SE64_PVIS_STACK_SCRATCH_BYTES, &rax);
    se64_pvis_bsfixed_dtor_(c, bsf_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;
    if (ok_out) *ok_out = (rax & 0xffu) ? 1u : 0u;
    return SE64_WH_OK;
}

static inline int se64_coop_call_set_graph_var_bool(
    SeCpu *c, uint64_t actor_va, const char *var_name, int val, uint8_t *ok_out
) {
    if (!var_name || c->r[4] < 0x1000u + SE64_PVIS_STACK_SCRATCH_BYTES)
        return SE64_WH_ERR_ARG;
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (ok_out) *ok_out = 0u;

    uint64_t scratch = (c->r[4] - SE64_PVIS_STACK_SCRATCH_BYTES) & ~UINT64_C(15);
    uint64_t bsf_va  = scratch + 0u;
    uint64_t str_va  = scratch + 32u;
    if (!se64_pvis_write_cstr_(c, str_va, var_name, SE64_PVIS_MAX_STR_LEN))
        return SE64_WH_ERR_MEMORY;
    int rc = se64_pvis_bsfixed_ctor_(c, bsf_va, str_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;

    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_COOP_RVA_FN_SET_GRAPH_VAR_BOOL);
    call.arg_count = 3u;
    call.iargs[0]  = actor_va + SE64_WH_OFF_REFR_ANIM_HOLDER;
    call.iargs[1]  = bsf_va;
    call.iargs[2]  = val ? 1u : 0u;
    uint64_t rax = 0u;
    rc = se64_coop_guest_call_with_scratch64(c, &call, SE64_PVIS_STACK_SCRATCH_BYTES, &rax);
    se64_pvis_bsfixed_dtor_(c, bsf_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;
    if (ok_out) *ok_out = (rax & 0xffu) ? 1u : 0u;
    return SE64_WH_OK;
}

static inline int se64_coop_call_notify_anim_graph(
    SeCpu *c, uint64_t actor_va, const char *event_name, uint8_t *ok_out
) {
    if (!event_name || c->r[4] < 0x1000u + SE64_PVIS_STACK_SCRATCH_BYTES)
        return SE64_WH_ERR_ARG;
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (ok_out) *ok_out = 0u;

    uint64_t scratch = (c->r[4] - SE64_PVIS_STACK_SCRATCH_BYTES) & ~UINT64_C(15);
    uint64_t bsf_va  = scratch + 0u;
    uint64_t str_va  = scratch + 32u;
    if (!se64_pvis_write_cstr_(c, str_va, event_name, SE64_PVIS_MAX_STR_LEN))
        return SE64_WH_ERR_MEMORY;
    int rc = se64_pvis_bsfixed_ctor_(c, bsf_va, str_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;

    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_COOP_RVA_FN_NOTIFY_ANIM_GRAPH);
    call.arg_count = 2u;
    call.iargs[0]  = actor_va + SE64_WH_OFF_REFR_ANIM_HOLDER;
    call.iargs[1]  = bsf_va;
    uint64_t rax = 0u;
    rc = se64_coop_guest_call_with_scratch64(c, &call, SE64_PVIS_STACK_SCRATCH_BYTES, &rax);
    se64_pvis_bsfixed_dtor_(c, bsf_va, SE64_PVIS_STACK_SCRATCH_BYTES);
    if (rc != SE64_WH_OK) return rc;
    if (ok_out) *ok_out = (rax & 0xffu) ? 1u : 0u;
    return SE64_WH_OK;
}

static inline int se64_coop_call_draw_weapon(SeCpu *c, uint64_t actor_va, int draw) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    uint64_t vt_va = 0u, fn_va = 0u;
    if (!se64_wh_try_load_u64(c, actor_va, &vt_va) || !vt_va ||
        !se64_wh_try_load_u64(c, vt_va + SE64_PVIS_VT_ACTOR_DRAW_WEAPON, &fn_va) || !fn_va) {
        return SE64_WH_ERR_MEMORY;
    }
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = fn_va;
    call.arg_count = 2u;
    call.iargs[0]  = actor_va;
    call.iargs[1]  = draw ? 1u : 0u;
    return se64_coop_guest_call64(c, &call, NULL);
}

/* --- Local Player Animation Sampler & Edge Detector --- */

typedef struct Se64CoopLocalAnimSample64 {
    float    speed;
    float    direction_deg;
    int32_t  right_hand_type;
    int32_t  left_hand_type;
    uint16_t bool_mask;
    uint16_t move_state;
    uint16_t last_event_id;
    uint16_t event_seq;
    uint8_t  graph_ok;
} Se64CoopLocalAnimSample64;

typedef struct Se64CoopLocalAnimTracker64 {
    uint8_t  initialized;
    uint16_t prev_bool_mask;
    uint16_t last_event_id;
    uint16_t event_seq;
} Se64CoopLocalAnimTracker64;

static inline int se64_coop_pvis_sample_local_anim64(
    SeCpu *c,
    uint64_t actor_va,
    const Se64WhPlayerPose64 *pose,
    Se64CoopLocalAnimTracker64 *tracker,
    Se64CoopLocalAnimSample64 *out
) {
    if (!c || !actor_va || !pose || !out) return SE64_WH_ERR_ARG;
    memset(out, 0, sizeof(*out));

    uint16_t bmask = 0u;
    if ((pose->decoded_flags & SE64_WH_AFLAG_SNEAKING) != 0u)     bmask |= SE64_COOP_ABOOL_SNEAKING;
    if ((pose->decoded_flags & SE64_WH_AFLAG_SPRINTING) != 0u)    bmask |= SE64_COOP_ABOOL_SPRINTING;
    if ((pose->decoded_flags & SE64_WH_AFLAG_WEAPON_DRAWN) != 0u) bmask |= SE64_COOP_ABOOL_WEAPON_DRAWN;
    if ((pose->decoded_flags & SE64_WH_AFLAG_BLEEDING_OUT) != 0u) bmask |= SE64_COOP_ABOOL_BLEEDING_OUT;
    if ((pose->actor_state1 & UINT32_C(0x00000400)) != 0u)        bmask |= SE64_COOP_ABOOL_SWIMMING;
    uint8_t life = (uint8_t)((pose->actor_state1 & SE64_WH_AS1_LIFESTATE_MASK) >> 21);
    if (life == SE64_COOP_LIFE_DYING || life == SE64_COOP_LIFE_DEAD) {
        bmask |= SE64_COOP_ABOOL_DEAD;
    }

    float spd = 0.0f, dir = 0.0f;
    int32_t rh = 0, lh = 0;
    uint8_t ok_s = 0u, ok_d = 0u, ok_rh = 0u, ok_lh = 0u;
    uint8_t bv = 0u, ok_b = 0u;

    if (c->dispatch) {
        (void)se64_coop_call_get_graph_var_float(c, actor_va, "Speed", &spd, &ok_s);
        (void)se64_coop_call_get_graph_var_float(c, actor_va, "Direction", &dir, &ok_d);
        (void)se64_coop_call_get_graph_var_int(c, actor_va, "iRightHandType", &rh, &ok_rh);
        (void)se64_coop_call_get_graph_var_int(c, actor_va, "iLeftHandType", &lh, &ok_lh);

        if (se64_coop_call_get_graph_var_bool(c, actor_va, "IsSneaking", &bv, &ok_b) == SE64_WH_OK && ok_b && bv)
            bmask |= SE64_COOP_ABOOL_SNEAKING;
        if (se64_coop_call_get_graph_var_bool(c, actor_va, "bIsSprinting", &bv, &ok_b) == SE64_WH_OK && ok_b && bv)
            bmask |= SE64_COOP_ABOOL_SPRINTING;
        if (se64_coop_call_get_graph_var_bool(c, actor_va, "IsEquipping", &bv, &ok_b) == SE64_WH_OK && ok_b && bv)
            bmask |= SE64_COOP_ABOOL_EQUIPPING;
        if (se64_coop_call_get_graph_var_bool(c, actor_va, "bInJumpState", &bv, &ok_b) == SE64_WH_OK && ok_b && bv)
            bmask |= SE64_COOP_ABOOL_IN_JUMP;
        if (se64_coop_call_get_graph_var_bool(c, actor_va, "IsBlocking", &bv, &ok_b) == SE64_WH_OK && ok_b && bv)
            bmask |= SE64_COOP_ABOOL_BLOCKING;
        if (se64_coop_call_get_graph_var_bool(c, actor_va, "IsAttacking", &bv, &ok_b) == SE64_WH_OK && ok_b && bv)
            bmask |= SE64_COOP_ABOOL_ATTACKING;
        if (se64_coop_call_get_graph_var_bool(c, actor_va, "IsStaggering", &bv, &ok_b) == SE64_WH_OK && ok_b && bv)
            bmask |= SE64_COOP_ABOOL_STAGGERING;
        if (se64_coop_call_get_graph_var_bool(c, actor_va, "bWantCastLeft", &bv, &ok_b) == SE64_WH_OK && ok_b && bv)
            bmask |= SE64_COOP_ABOOL_CAST_LEFT;
        if (se64_coop_call_get_graph_var_bool(c, actor_va, "bWantCastRight", &bv, &ok_b) == SE64_WH_OK && ok_b && bv)
            bmask |= SE64_COOP_ABOOL_CAST_RIGHT;
        if (se64_coop_call_get_graph_var_bool(c, actor_va, "bWantCastVoice", &bv, &ok_b) == SE64_WH_OK && ok_b && bv)
            bmask |= SE64_COOP_ABOOL_SHOUTING;
    }

    if (spd < 0.0f || !isfinite(spd)) spd = 0.0f;
    if (spd > 6553.0f) spd = 6553.0f;
    if (!isfinite(dir)) dir = 0.0f;
    while (dir > 180.0f) dir -= 360.0f;
    while (dir < -180.0f) dir += 360.0f;
    if (rh < 0) rh = 0;
    if (rh > 12) rh = 12;
    if (lh < 0) lh = 0;
    if (lh > 12) lh = 12;

    out->speed           = spd;
    out->direction_deg   = dir;
    out->right_hand_type = rh;
    out->left_hand_type  = lh;
    out->bool_mask       = bmask;
    out->move_state      = (uint16_t)(pose->actor_state1 & SE64_WH_AS1_MOVE_MASK);
    out->graph_ok        = (ok_s || ok_d || ok_rh || ok_lh) ? 1u : 0u;

    if (tracker) {
        if (!tracker->initialized) {
            tracker->initialized    = 1u;
            tracker->prev_bool_mask = bmask;
        } else {
            uint16_t prev = tracker->prev_bool_mask;
            uint16_t rise = (uint16_t)(bmask & (uint16_t)~prev);
            uint16_t fall = (uint16_t)(prev & (uint16_t)~bmask);
            uint16_t evt  = SE64_COOP_AEVT_NONE;

            if (rise & SE64_COOP_ABOOL_ATTACKING)         evt = SE64_COOP_AEVT_ATTACK_START;
            else if (rise & SE64_COOP_ABOOL_IN_JUMP)      evt = SE64_COOP_AEVT_JUMP_START;
            else if (rise & SE64_COOP_ABOOL_WEAPON_DRAWN) evt = SE64_COOP_AEVT_WEAPON_DRAW;
            else if (fall & SE64_COOP_ABOOL_WEAPON_DRAWN) evt = SE64_COOP_AEVT_WEAPON_SHEATHE;
            else if (rise & SE64_COOP_ABOOL_BLOCKING)     evt = SE64_COOP_AEVT_BLOCK_START;
            else if (fall & SE64_COOP_ABOOL_BLOCKING)     evt = SE64_COOP_AEVT_BLOCK_STOP;
            else if (rise & SE64_COOP_ABOOL_CAST_RIGHT)   evt = SE64_COOP_AEVT_CAST_RIGHT_START;
            else if (rise & SE64_COOP_ABOOL_CAST_LEFT)    evt = SE64_COOP_AEVT_CAST_LEFT_START;
            else if (fall & (SE64_COOP_ABOOL_CAST_LEFT | SE64_COOP_ABOOL_CAST_RIGHT))
                                                          evt = SE64_COOP_AEVT_CAST_STOP;
            else if (rise & SE64_COOP_ABOOL_SNEAKING)     evt = SE64_COOP_AEVT_SNEAK_START;
            else if (fall & SE64_COOP_ABOOL_SNEAKING)     evt = SE64_COOP_AEVT_SNEAK_STOP;
            else if (rise & SE64_COOP_ABOOL_SPRINTING)    evt = SE64_COOP_AEVT_SPRINT_START;
            else if (fall & SE64_COOP_ABOOL_SPRINTING)    evt = SE64_COOP_AEVT_SPRINT_STOP;
            else if (rise & SE64_COOP_ABOOL_BLEEDING_OUT) evt = SE64_COOP_AEVT_BLEEDOUT_START;
            else if (fall & SE64_COOP_ABOOL_BLEEDING_OUT) evt = SE64_COOP_AEVT_BLEEDOUT_STOP;
            else if (rise & SE64_COOP_ABOOL_STAGGERING)   evt = SE64_COOP_AEVT_STAGGER_START;

            if (evt != SE64_COOP_AEVT_NONE) {
                tracker->last_event_id = evt;
                ++tracker->event_seq;
            }
            tracker->prev_bool_mask = bmask;
        }
        out->last_event_id = tracker->last_event_id;
        out->event_seq     = tracker->event_seq;
    }
    return SE64_WH_OK;
}

/* Pack Se64CoopLocalAnimSample64 into the 8 U0 anim_vars slots (index/value arrays). */
static inline uint8_t se64_coop_pvis_pack_anim_vars64(
    const Se64CoopLocalAnimSample64 *s,
    uint8_t out_idx[SE64_COOP_MAX_ANIM_VARS],
    uint16_t out_val[SE64_COOP_MAX_ANIM_VARS]
) {
    if (!s || !out_idx || !out_val) return 0u;
    float spd10 = s->speed * 10.0f;
    if (spd10 < 0.0f) spd10 = 0.0f;
    if (spd10 > 65535.0f) spd10 = 65535.0f;
    float d100 = s->direction_deg * 100.0f;
    if (d100 < -18000.0f) d100 = -18000.0f;
    if (d100 > 18000.0f)  d100 = 18000.0f;

    out_idx[0] = SE64_COOP_AVAR_SPEED;      out_val[0] = (uint16_t)(spd10 + 0.5f);
    out_idx[1] = SE64_COOP_AVAR_DIRECTION;  out_val[1] = (uint16_t)((int32_t)d100 + 18000);
    out_idx[2] = SE64_COOP_AVAR_RHAND_TYPE; out_val[2] = (uint16_t)(s->right_hand_type & 0xffff);
    out_idx[3] = SE64_COOP_AVAR_LHAND_TYPE; out_val[3] = (uint16_t)(s->left_hand_type & 0xffff);
    out_idx[4] = SE64_COOP_AVAR_BOOL_MASK;  out_val[4] = s->bool_mask;
    out_idx[5] = SE64_COOP_AVAR_EVENT_ID;   out_val[5] = s->last_event_id;
    out_idx[6] = SE64_COOP_AVAR_EVENT_SEQ;  out_val[6] = s->event_seq;
    out_idx[7] = SE64_COOP_AVAR_MOVE_STATE; out_val[7] = s->move_state;
    return 8u;
}

/* --- Remote Puppet Animation Applicator --- */

typedef struct Se64CoopPuppetAnimState64 {
    uint8_t  initialized;
    uint8_t  is_moving;
    uint8_t  last_weapon_drawn;
    uint8_t  last_sneaking;
    uint8_t  last_sprinting;
    uint8_t  last_blocking;
    uint8_t  last_jumping;
    uint8_t  last_bleeding_out;
    int32_t  last_rhand_type;
    int32_t  last_lhand_type;
    uint16_t last_event_seq;
    float    smooth_speed;
    float    smooth_dir_deg;
    float    prev_pos[3];
    uint64_t prev_ns;
    uint64_t var_updates;
    uint64_t events_fired;
} Se64CoopPuppetAnimState64;

static inline int se64_coop_pvis_apply_puppet_anim64(
    SeCpu *c,
    uint64_t puppet_va,
    Se64CoopPuppetAnimState64 *st,
    const Se64CoopInterpPose64 *rp,
    uint64_t now_ns
) {
    if (!c || !puppet_va || !st || !rp || !rp->valid) return SE64_WH_ERR_ARG;
    if (!c->dispatch) return SE64_WH_ERR_ARG;

    /* Unpack U0 anim_vars if present. */
    uint8_t  has_speed = 0u, has_dir = 0u, has_rh = 0u, has_lh = 0u, has_bmask = 0u;
    float    wire_speed = 0.0f, wire_dir_deg = 0.0f;
    int32_t  rh_type = 0, lh_type = 0;
    uint16_t bmask = 0u, evt_id = 0u, evt_seq = 0u;

    uint8_t nvars = rp->n_anim_vars <= SE64_COOP_MAX_ANIM_VARS ? rp->n_anim_vars : SE64_COOP_MAX_ANIM_VARS;
    for (uint8_t i = 0u; i < nvars; ++i) {
        uint8_t idx = rp->anim_var_idx[i];
        uint16_t val = rp->anim_var_val[i];
        switch (idx) {
            case SE64_COOP_AVAR_SPEED:      wire_speed   = (float)val * 0.1f; has_speed = 1u; break;
            case SE64_COOP_AVAR_DIRECTION:  wire_dir_deg = (float)((int32_t)val - 18000) * 0.01f; has_dir = 1u; break;
            case SE64_COOP_AVAR_RHAND_TYPE: rh_type = (int32_t)val; has_rh = 1u; break;
            case SE64_COOP_AVAR_LHAND_TYPE: lh_type = (int32_t)val; has_lh = 1u; break;
            case SE64_COOP_AVAR_BOOL_MASK:  bmask = val; has_bmask = 1u; break;
            case SE64_COOP_AVAR_EVENT_ID:   evt_id = val; break;
            case SE64_COOP_AVAR_EVENT_SEQ:  evt_seq = val; break;
            default: break;
        }
    }

    /* Fallback horizontal velocity from interpolated delta when wire_speed is absent/zero. */
    float calc_speed = 0.0f;
    float calc_dir_deg = 0.0f;
    if (st->initialized && now_ns > st->prev_ns) {
        float dt = (float)(now_ns - st->prev_ns) * 1.0e-9f;
        if (dt > 0.001f && dt < 1.0f) {
            float dx = rp->pos[0] - st->prev_pos[0];
            float dy = rp->pos[1] - st->prev_pos[1];
            float horiz = sqrtf(dx * dx + dy * dy);
            calc_speed = horiz / dt;
            if (horiz > 0.5f) {
                /* Skyrim yaw rot_z: 0 = +Y (North), +pi/2 = +X (East), clockwise from North. */
                float move_yaw = atan2f(dx, dy);
                float rel_rad  = se64_coop_wrap_pi64(move_yaw - rp->rot_z);
                calc_dir_deg   = rel_rad * (180.0f / SE64_COOP_PI_F);
            }
        }
    }
    if (!has_speed && rp->speed > 0u) {
        /* U0 speed byte: ~units/s scaled (cap 255 -> ~510 u/s) */
        calc_speed = (float)rp->speed * 2.0f;
    }

    float target_speed = (has_speed && wire_speed > 0.5f) ? wire_speed : calc_speed;
    if (target_speed > 1000.0f) target_speed = 1000.0f;
    if (target_speed < 1.0f)    target_speed = 0.0f;
    float target_dir = has_dir ? wire_dir_deg : calc_dir_deg;
    if (target_dir > 180.0f)  target_dir = 180.0f;
    if (target_dir < -180.0f) target_dir = -180.0f;

    /* Smooth speed/direction to avoid jitter between frames. */
    if (!st->initialized) {
        st->smooth_speed   = target_speed;
        st->smooth_dir_deg = target_dir;
        st->initialized    = 1u;
    } else {
        st->smooth_speed   = st->smooth_speed * 0.65f + target_speed * 0.35f;
        if (target_speed == 0.0f && st->smooth_speed < 2.0f) st->smooth_speed = 0.0f;
        st->smooth_dir_deg = st->smooth_dir_deg * 0.65f + target_dir * 0.35f;
    }
    memcpy(st->prev_pos, rp->pos, sizeof(st->prev_pos));
    st->prev_ns = now_ns;

    uint8_t want_sneak    = ((rp->flags & (1u << 1)) || (has_bmask && (bmask & SE64_COOP_ABOOL_SNEAKING))) ? 1u : 0u;
    uint8_t want_sprint   = ((rp->flags & (1u << 2)) || (has_bmask && (bmask & SE64_COOP_ABOOL_SPRINTING))) ? 1u : 0u;
    uint8_t want_drawn    = ((rp->flags & (1u << 3)) || (has_bmask && (bmask & SE64_COOP_ABOOL_WEAPON_DRAWN))) ? 1u : 0u;
    uint8_t want_block    = (has_bmask && (bmask & SE64_COOP_ABOOL_BLOCKING)) ? 1u : 0u;
    uint8_t want_jump     = (has_bmask && (bmask & SE64_COOP_ABOOL_IN_JUMP)) ? 1u : 0u;
    uint8_t want_bleedout = (has_bmask && (bmask & SE64_COOP_ABOOL_BLEEDING_OUT)) ? 1u : 0u;

    /* Drive continuous Havok graph variables (Speed + SpeedSampled + Direction + states). */
    uint8_t ok = 0u;
    (void)se64_coop_call_set_graph_var_float(c, puppet_va, "Speed", st->smooth_speed, &ok);
    (void)se64_coop_call_set_graph_var_float(c, puppet_va, "SpeedSampled", st->smooth_speed, &ok);
    (void)se64_coop_call_set_graph_var_float(c, puppet_va, "Direction", st->smooth_dir_deg, &ok);
    (void)se64_coop_call_set_graph_var_bool(c, puppet_va, "IsSneaking", want_sneak, &ok);
    (void)se64_coop_call_set_graph_var_bool(c, puppet_va, "bIsSprinting", want_sprint, &ok);
    if (has_bmask) {
        (void)se64_coop_call_set_graph_var_bool(c, puppet_va, "IsBlocking", want_block, &ok);
        (void)se64_coop_call_set_graph_var_bool(c, puppet_va, "bInJumpState", want_jump, &ok);
    }
    if (has_rh && rh_type != st->last_rhand_type) {
        (void)se64_coop_call_set_graph_var_int(c, puppet_va, "iRightHandType", rh_type, &ok);
        st->last_rhand_type = rh_type;
    }
    if (has_lh && lh_type != st->last_lhand_type) {
        (void)se64_coop_call_set_graph_var_int(c, puppet_va, "iLeftHandType", lh_type, &ok);
        st->last_lhand_type = lh_type;
    }
    ++st->var_updates;

    /* Locomotion MoveStart / MoveStop hysteresis (0_master.hkx MT_Idle <-> MT_Locomotion). */
    if (!st->is_moving && st->smooth_speed >= 15.0f) {
        (void)se64_coop_call_notify_anim_graph(c, puppet_va, "MoveStart", &ok);
        st->is_moving = 1u;
        ++st->events_fired;
    } else if (st->is_moving && st->smooth_speed < 8.0f) {
        (void)se64_coop_call_notify_anim_graph(c, puppet_va, "MoveStop", &ok);
        st->is_moving = 0u;
        ++st->events_fired;
    }

    /* Edge-triggered state transitions (weapon draw, sneak, sprint). */
    if (want_drawn != st->last_weapon_drawn) {
        (void)se64_coop_call_draw_weapon(c, puppet_va, want_drawn);
        (void)se64_coop_call_notify_anim_graph(c, puppet_va, want_drawn ? "weaponDraw" : "weaponSheathe", &ok);
        st->last_weapon_drawn = want_drawn;
        ++st->events_fired;
    }
    if (want_sneak != st->last_sneaking) {
        (void)se64_coop_call_notify_anim_graph(c, puppet_va, want_sneak ? "SneakStart" : "SneakStop", &ok);
        st->last_sneaking = want_sneak;
        ++st->events_fired;
    }
    if (want_sprint != st->last_sprinting) {
        (void)se64_coop_call_notify_anim_graph(c, puppet_va, want_sprint ? "SprintStart" : "SprintStop", &ok);
        st->last_sprinting = want_sprint;
        ++st->events_fired;
    }
    if (has_bmask) {
        if (want_block != st->last_blocking) {
            (void)se64_coop_call_notify_anim_graph(c, puppet_va, want_block ? "blockStart" : "blockStop", &ok);
            st->last_blocking = want_block;
            ++st->events_fired;
        }
        if (want_jump && !st->last_jumping) {
            (void)se64_coop_call_notify_anim_graph(c, puppet_va, "JumpStandingStart", &ok);
            ++st->events_fired;
        }
        st->last_jumping = want_jump;
        if (want_bleedout != st->last_bleeding_out) {
            (void)se64_coop_call_notify_anim_graph(c, puppet_va, want_bleedout ? "BleedoutStart" : "BleedoutStop", &ok);
            st->last_bleeding_out = want_bleedout;
            ++st->events_fired;
        }
    }

    /* Discrete AnimEvent firing on monotonic sequence advance. */
    if (evt_seq != 0u && evt_seq != st->last_event_seq && evt_id != SE64_COOP_AEVT_NONE) {
        const char *ev_name = se64_coop_anim_event_name64(evt_id);
        if (ev_name) {
            (void)se64_coop_call_notify_anim_graph(c, puppet_va, ev_name, &ok);
            ++st->events_fired;
        }
        st->last_event_seq = evt_seq;
    }
    return SE64_WH_OK;
}

/* --- Skeleton Bone Transform Probe (Quantitative Animation Verification) --- */

typedef struct Se64CoopBonePose64 {
    uint8_t  found;
    uint64_t node_va;
    float    local_pos[3];
    float    local_rot[9];
    float    world_pos[3];
} Se64CoopBonePose64;

static inline uint64_t se64_coop_pvis_get_current_3d64(SeCpu *c, uint64_t refr_va) {
    if (!c || !refr_va) return 0u;
    uint64_t loaded_va = 0u, data3d_va = 0u;
    if (!se64_wh_try_load_u64(c, refr_va + SE64_PVIS_OFF_REFR_LOADED_DATA, &loaded_va) || !loaded_va)
        return 0u;
    if (!se64_wh_try_load_u64(c, loaded_va + SE64_PVIS_OFF_LOADED_DATA_3D, &data3d_va))
        return 0u;
    return data3d_va;
}

/* Bounded iterative BFS over NiNode::children (+0x118/+0x122) to locate a named bone. */
static inline int se64_coop_pvis_find_bone64(
    SeCpu *c, uint64_t root_va, const char *bone_name, Se64CoopBonePose64 *out
) {
    if (!c || !root_va || !bone_name || !out) return SE64_WH_ERR_ARG;
    memset(out, 0, sizeof(*out));

    uint64_t queue[256];
    uint32_t qhead = 0u, qtail = 0u, visited = 0u;
    queue[qtail++] = root_va;

    while (qhead < qtail && visited < 512u) {
        uint64_t cur = queue[qhead++];
        ++visited;
        if (!cur) continue;

        uint64_t name_va = 0u;
        if (se64_wh_try_load_u64(c, cur + SE64_PVIS_OFF_NIAV_NAME, &name_va) && name_va) {
            char nb[64];
            if (se64_pvis_read_cstr_(c, name_va, nb, sizeof(nb)) > 0u && strcmp(nb, bone_name) == 0) {
                out->found   = 1u;
                out->node_va = cur;
                for (unsigned i = 0u; i < 3u; ++i) {
                    (void)se64_wh_try_load_f32(c, cur + SE64_PVIS_OFF_NIAV_LOCAL_POS + i * 4u, &out->local_pos[i]);
                    (void)se64_wh_try_load_f32(c, cur + SE64_PVIS_OFF_NIAV_WORLD_POS + i * 4u, &out->world_pos[i]);
                }
                for (unsigned i = 0u; i < 9u; ++i) {
                    (void)se64_wh_try_load_f32(c, cur + SE64_PVIS_OFF_NIAV_LOCAL_ROT + i * 4u, &out->local_rot[i]);
                }
                return SE64_WH_OK;
            }
        }

        /* Probe NiNode::children (guard via sane size <= 64 and readable array pointer). */
        uint16_t nchild = 0u;
        uint64_t cdata  = 0u;
        if (se64_wh_try_load_u16(c, cur + SE64_PVIS_OFF_NINODE_CHILDREN_SIZE, &nchild) &&
            nchild > 0u && nchild <= 64u &&
            se64_wh_try_load_u64(c, cur + SE64_PVIS_OFF_NINODE_CHILDREN_DATA, &cdata) &&
            cdata >= UINT64_C(0x10000)) {
            for (uint16_t i = 0u; i < nchild && qtail < 256u; ++i) {
                uint64_t ch = 0u;
                if (se64_wh_try_load_u64(c, cdata + (uint64_t)i * 8u, &ch) && ch >= UINT64_C(0x10000)) {
                    queue[qtail++] = ch;
                }
            }
        }
    }
    return SE64_WH_ERR_NOT_FOUND;
}

/* ==============================================================================================
 * 5. Pillar 3 — Live Equipment Reading (Hands, Spells, Shout, Ammo, Worn Armor) & Puppet Diff-Apply
 * ============================================================================================== */

#define SE64_COOP_MAX_EQUIP_ARMOR  32u

typedef struct Se64CoopEquipmentSnapshot64 {
    uint32_t right_form_id;
    uint32_t left_form_id;
    uint32_t ammo_form_id;
    uint32_t shout_form_id;
    uint8_t  right_form_type;
    uint8_t  left_form_type;
    uint8_t  weapon_drawn;
    uint32_t armor_count;
    uint32_t armor_form_ids[SE64_COOP_MAX_EQUIP_ARMOR];
    uint32_t revision;
} Se64CoopEquipmentSnapshot64;

typedef struct Se64CoopPvisStats64 {
    uint64_t equip_calls;
    uint64_t unequip_calls;
    uint64_t item_adds;
    uint64_t appearance_applies;
    uint64_t ninode_updates;
    uint64_t call_errors;
} Se64CoopPvisStats64;

static inline void se64_pvis_add_unique_armor_(Se64CoopEquipmentSnapshot64 *eq, uint32_t fid) {
    if (!eq || !fid || eq->armor_count >= SE64_COOP_MAX_EQUIP_ARMOR) return;
    for (uint32_t i = 0u; i < eq->armor_count; ++i) {
        if (eq->armor_form_ids[i] == fid) return;
    }
    eq->armor_form_ids[eq->armor_count++] = fid;
}

static inline int se64_coop_pvis_eq_equal64(
    const Se64CoopEquipmentSnapshot64 *a, const Se64CoopEquipmentSnapshot64 *b
) {
    if (!a || !b) return 0;
    if (a->right_form_id != b->right_form_id ||
        a->left_form_id  != b->left_form_id  ||
        a->ammo_form_id  != b->ammo_form_id  ||
        a->shout_form_id != b->shout_form_id ||
        a->armor_count   != b->armor_count) {
        return 0;
    }
    for (uint32_t i = 0u; i < a->armor_count; ++i) {
        int found = 0;
        for (uint32_t j = 0u; j < b->armor_count; ++j) {
            if (a->armor_form_ids[i] == b->armor_form_ids[j]) { found = 1; break; }
        }
        if (!found) return 0;
    }
    return 1;
}

/* Safely obtain an actor's 3rd-person full-body BipedAnim* via Actor::vt+0x3f0(actor, false).
 * Crucial for PlayerCharacter (0x14) in first-person view: vt+0x3f8 returns the 1st-person arms
 * biped (missing body/boots/helmet!), whereas vt+0x3f0(false) ALWAYS returns the full 3rd-person biped! */
static inline int se64_coop_call_get_biped(SeCpu *c, uint64_t actor_va, uint64_t *biped_out) {
    if (!biped_out) return SE64_WH_ERR_ARG;
    *biped_out = 0u;
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    uint64_t vt_va = 0u, fn_va = 0u;
    if (!se64_wh_try_load_u64(c, actor_va, &vt_va) || !vt_va) {
        return SE64_WH_ERR_MEMORY;
    }
    if (se64_wh_try_load_u64(c, vt_va + SE64_PVIS_VT_ACTOR_GET_BIPED_1P, &fn_va) && fn_va) {
        Se64CoopWin64Call64 call;
        memset(&call, 0, sizeof(call));
        call.va        = fn_va;
        call.arg_count = 2u;
        call.iargs[0]  = actor_va;
        call.iargs[1]  = 0u; /* firstPerson = false -> full 3rd-person BipedAnim */
        uint64_t rax = 0u;
        int rc = se64_coop_guest_call64(c, &call, &rax);
        if (rc == SE64_WH_OK && rax) {
            uint64_t bip = 0u;
            if (se64_wh_try_load_u64(c, rax, &bip) && bip) {
                *biped_out = bip;
                return SE64_WH_OK;
            }
        }
    }
    if (!se64_wh_try_load_u64(c, vt_va + SE64_PVIS_VT_ACTOR_GET_BIPED, &fn_va) || !fn_va) {
        return SE64_WH_ERR_MEMORY;
    }
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = fn_va;
    call.arg_count = 1u;
    call.iargs[0]  = actor_va;
    uint64_t rax = 0u;
    int rc = se64_coop_guest_call64(c, &call, &rax);
    if (rc != SE64_WH_OK || !rax) return rc;
    uint64_t bip = 0u;
    if (!se64_wh_try_load_u64(c, rax, &bip)) return SE64_WH_ERR_MEMORY;
    *biped_out = bip;
    return SE64_WH_OK;
}

/* Read InventoryChanges* from REFR::extraList (+0x70) without invoking any guest function. */
static inline uint64_t se64_coop_pvis_find_inv_changes64(SeCpu *c, uint64_t refr_va) {
    uint64_t node = 0u;
    if (!se64_wh_try_load_u64(c, refr_va + SE64_WH_OFF_REFR_EXTRA_LIST + SE64_WH_OFF_EXTRALIST_HEAD, &node))
        return 0u;
    for (uint32_t step = 0u; node != 0u && step < 128u; ++step) {
        /* Probe BSExtraData::GetType() via known vtable or ExtraContainerChanges layout:
         * safer when dispatch is present: call REFR::GetInventoryChanges (0x140225800)! */
        uint64_t next = 0u;
        if (!se64_wh_try_load_u64(c, node + SE64_WH_OFF_BSEXTRADATA_NEXT, &next)) break;
        node = next;
    }
    if (c->dispatch) {
        Se64CoopWin64Call64 call;
        memset(&call, 0, sizeof(call));
        call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_REFR_GET_INV_CHANGES);
        call.arg_count = 1u;
        call.iargs[0]  = refr_va;
        uint64_t rax = 0u;
        if (se64_coop_guest_call64(c, &call, &rax) == SE64_WH_OK) return rax;
    }
    return 0u;
}

/* Check if an InventoryEntryData has ExtraWorn (bit 23) or ExtraWornLeft (bit 22) in any ExtraDataList. */
static inline uint8_t se64_pvis_entry_worn_mask_(SeCpu *c, uint64_t entry_va) {
    uint64_t xnode = 0u;
    if (!se64_wh_try_load_u64(c, entry_va + SE64_PVIS_OFF_INVENTRY_EXTRAS, &xnode)) return 0u;
    uint8_t mask = 0u;
    for (uint32_t k = 0u; xnode != 0u && k < 32u; ++k) {
        uint64_t xlist = 0u, next = 0u;
        if (!se64_wh_try_load_u64(c, xnode + 0u, &xlist)) break;
        if (xlist) {
            uint64_t pres = 0u;
            if (se64_wh_try_load_u64(c, xlist + SE64_WH_OFF_EXTRALIST_PRESENCE, &pres) && pres) {
                uint8_t b2 = 0u;
                if (se64_wh_try_load_u8(c, pres + 2u, &b2)) {
                    if (b2 & 0x80u) mask |= 1u; /* ExtraWorn (0x17) */
                    if (b2 & 0x40u) mask |= 2u; /* ExtraWornLeft (0x16) */
                }
            }
        }
        if (!se64_wh_try_load_u64(c, xnode + 8u, &next)) break;
        xnode = next;
    }
    return mask;
}

/* Count an item's delta/presence in an actor's InventoryChanges::entryList (bounded scan). */
static inline int32_t se64_coop_pvis_inv_count_delta64(SeCpu *c, uint64_t actor_va, uint32_t item_fid) {
    if (!c || !actor_va || !item_fid) return 0;
    uint64_t inv = se64_coop_pvis_find_inv_changes64(c, actor_va);
    if (!inv) return 0;
    uint64_t node = 0u;
    if (!se64_wh_try_load_u64(c, inv + SE64_PVIS_OFF_INVCHANGES_ENTRIES, &node)) return 0;
    for (uint32_t step = 0u; node != 0u && step < 512u; ++step) {
        uint64_t entry = 0u, next = 0u;
        if (!se64_wh_try_load_u64(c, node + 0u, &entry)) break;
        if (entry) {
            uint64_t obj = 0u;
            uint32_t fid = 0u;
            if (se64_wh_try_load_u64(c, entry + SE64_PVIS_OFF_INVENTRY_OBJECT, &obj) && obj &&
                se64_wh_try_load_u32(c, obj + SE64_WH_OFF_FORM_ID, &fid) && fid == item_fid) {
                uint32_t cnt = 0u;
                (void)se64_wh_try_load_u32(c, entry + SE64_PVIS_OFF_INVENTRY_COUNT, &cnt);
                return (int32_t)cnt;
            }
        }
        if (!se64_wh_try_load_u64(c, node + 8u, &next)) break;
        node = next;
    }
    return 0;
}

/* Read full live equipped gear of any loaded Actor (hands, spells, shout, ammo, all worn armor). */
static inline int se64_coop_pvis_read_equipment64(
    SeCpu *c, uint64_t actor_va, Se64CoopEquipmentSnapshot64 *out
) {
    if (!out) return SE64_WH_ERR_ARG;
    memset(out, 0, sizeof(*out));
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;

    uint32_t as2 = 0u;
    if (se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_ACTOR_STATE2, &as2)) {
        out->weapon_drawn = ((as2 & SE64_WH_AS2_WEAPON_MASK) >= SE64_WH_AS2_WEAPON_DRAWN_MIN) ? 1u : 0u;
    }

    /* 1. AIProcess equipped left (+0xf0) and right (+0xf8) hands (weapons, shields, spells, torches). */
    uint64_t proc_va = 0u;
    if (se64_wh_try_load_u64(c, actor_va + SE64_WH_OFF_ACTOR_CURRENT_PROC, &proc_va) && proc_va) {
        uint64_t lform = 0u, rform = 0u;
        if (se64_wh_try_load_u64(c, proc_va + SE64_PVIS_OFF_AIPROC_EQUIP_LEFT, &lform) && lform) {
            (void)se64_wh_try_load_u32(c, lform + SE64_WH_OFF_FORM_ID, &out->left_form_id);
            (void)se64_wh_try_load_u8(c, lform + SE64_WH_OFF_FORM_TYPE, &out->left_form_type);
        }
        if (se64_wh_try_load_u64(c, proc_va + SE64_PVIS_OFF_AIPROC_EQUIP_RIGHT, &rform) && rform) {
            (void)se64_wh_try_load_u32(c, rform + SE64_WH_OFF_FORM_ID, &out->right_form_id);
            (void)se64_wh_try_load_u8(c, rform + SE64_WH_OFF_FORM_TYPE, &out->right_form_type);
        }
    }

    /* 2. Actor::selectedSpells[0..1] fallback for spells, and selectedPower (+0x1e8) for shout/power. */
    if (!out->left_form_id) {
        uint64_t lsp = 0u;
        if (se64_wh_try_load_u64(c, actor_va + SE64_PVIS_OFF_ACTOR_SELECTED_SPELLS + 0u, &lsp) && lsp) {
            (void)se64_wh_try_load_u32(c, lsp + SE64_WH_OFF_FORM_ID, &out->left_form_id);
            (void)se64_wh_try_load_u8(c, lsp + SE64_WH_OFF_FORM_TYPE, &out->left_form_type);
        }
    }
    if (!out->right_form_id) {
        uint64_t rsp = 0u;
        if (se64_wh_try_load_u64(c, actor_va + SE64_PVIS_OFF_ACTOR_SELECTED_SPELLS + 8u, &rsp) && rsp) {
            (void)se64_wh_try_load_u32(c, rsp + SE64_WH_OFF_FORM_ID, &out->right_form_id);
            (void)se64_wh_try_load_u8(c, rsp + SE64_WH_OFF_FORM_TYPE, &out->right_form_type);
        }
    }
    uint64_t pwr = 0u;
    if (se64_wh_try_load_u64(c, actor_va + SE64_PVIS_OFF_ACTOR_SELECTED_POWER, &pwr) && pwr) {
        (void)se64_wh_try_load_u32(c, pwr + SE64_WH_OFF_FORM_ID, &out->shout_form_id);
    }

    /* 3. BipedAnim::objects[0..41] for all active 3D armor pieces & ammo quiver. */
    if (c->dispatch) {
        uint64_t bip_va = 0u;
        if (se64_coop_call_get_biped(c, actor_va, &bip_va) == SE64_WH_OK && bip_va) {
            for (uint32_t s = 0u; s < SE64_PVIS_BIPED_SLOT_COUNT; ++s) {
                uint64_t item = 0u;
                uint64_t off  = SE64_PVIS_OFF_BIPED_OBJECTS + (uint64_t)s * SE64_PVIS_BIPED_OBJ_STRIDE;
                if (!se64_wh_try_load_u64(c, bip_va + off + SE64_PVIS_OFF_BIPED_OBJ_ITEM, &item) || !item)
                    continue;
                uint8_t ft = 0u;
                uint32_t fid = 0u;
                if (!se64_wh_try_load_u8(c, item + SE64_WH_OFF_FORM_TYPE, &ft) ||
                    !se64_wh_try_load_u32(c, item + SE64_WH_OFF_FORM_ID, &fid) || !fid) {
                    continue;
                }
                if (ft == SE64_PVIS_FT_ARMO) {
                    /* Avoid duplicating a shield that is already tracked in left_form_id. */
                    if (fid != out->left_form_id) {
                        se64_pvis_add_unique_armor_(out, fid);
                    }
                } else if (ft == SE64_PVIS_FT_AMMO && !out->ammo_form_id) {
                    out->ammo_form_id = fid;
                }
            }
        }
    }

    /* 4. InventoryChanges::entryList scan for ExtraWorn / ExtraWornLeft (catches rings/amulets/arrows/etc.). */
    uint64_t inv = se64_coop_pvis_find_inv_changes64(c, actor_va);
    if (inv) {
        uint64_t node = 0u;
        if (se64_wh_try_load_u64(c, inv + SE64_PVIS_OFF_INVCHANGES_ENTRIES, &node)) {
            for (uint32_t step = 0u; node != 0u && step < 512u; ++step) {
                uint64_t entry = 0u, next = 0u;
                if (!se64_wh_try_load_u64(c, node + 0u, &entry)) break;
                if (entry) {
                    uint8_t wm = se64_pvis_entry_worn_mask_(c, entry);
                    if (wm != 0u) {
                        uint64_t obj = 0u;
                        uint8_t ft = 0u;
                        uint32_t fid = 0u;
                        if (se64_wh_try_load_u64(c, entry + SE64_PVIS_OFF_INVENTRY_OBJECT, &obj) && obj &&
                            se64_wh_try_load_u8(c, obj + SE64_WH_OFF_FORM_TYPE, &ft) &&
                            se64_wh_try_load_u32(c, obj + SE64_WH_OFF_FORM_ID, &fid) && fid) {
                            if (ft == SE64_PVIS_FT_ARMO && fid != out->left_form_id) {
                                se64_pvis_add_unique_armor_(out, fid);
                            } else if (ft == SE64_PVIS_FT_AMMO && !out->ammo_form_id) {
                                out->ammo_form_id = fid;
                            } else if (ft == SE64_PVIS_FT_WEAP || ft == SE64_PVIS_FT_LIGH) {
                                if ((wm & 2u) && !out->left_form_id) {
                                    out->left_form_id = fid; out->left_form_type = ft;
                                } else if ((wm & 1u) && !out->right_form_id) {
                                    out->right_form_id = fid; out->right_form_type = ft;
                                }
                            }
                        }
                    }
                }
                if (!se64_wh_try_load_u64(c, node + 8u, &next)) break;
                node = next;
            }
        }
    }
    return SE64_WH_OK;
}

/* --- Typed Equipment Win64 Guest Callers --- */

static inline int se64_coop_call_equip_object_ex(
    SeCpu *c, uint64_t actor_va, uint64_t item_va, uint32_t count,
    uint64_t equip_slot_va, int queue_equip, int force_equip, int play_sounds, int apply_now
) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (!item_va || !count) return SE64_WH_ERR_ARG;
    uint64_t mgr_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_COOP_VA_ACTOR_EQUIP_MGR, &mgr_va))
        return SE64_WH_ERR_MEMORY;
    if (!mgr_va) return SE64_WH_ERR_NULL_SINGLETON;

    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_COOP_RVA_FN_EQUIP_OBJECT);
    call.arg_count = 10u;
    call.iargs[0]  = mgr_va;
    call.iargs[1]  = actor_va;
    call.iargs[2]  = item_va;
    call.iargs[3]  = 0u; /* ExtraDataList* */
    call.iargs[4]  = (uint64_t)count;
    call.iargs[5]  = equip_slot_va;
    call.iargs[6]  = queue_equip ? 1u : 0u;
    call.iargs[7]  = force_equip ? 1u : 0u;
    call.iargs[8]  = play_sounds ? 1u : 0u;
    call.iargs[9]  = apply_now ? 1u : 0u;
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_coop_call_unequip_object_ex(
    SeCpu *c, uint64_t actor_va, uint64_t item_va, uint32_t count,
    uint64_t equip_slot_va, int queue_equip, int force_unequip, int play_sounds, int apply_now
) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (!item_va || !count) return SE64_WH_ERR_ARG;
    uint64_t mgr_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_COOP_VA_ACTOR_EQUIP_MGR, &mgr_va))
        return SE64_WH_ERR_MEMORY;
    if (!mgr_va) return SE64_WH_ERR_NULL_SINGLETON;

    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_COOP_RVA_FN_UNEQUIP_OBJECT);
    call.arg_count = 11u;
    call.iargs[0]  = mgr_va;
    call.iargs[1]  = actor_va;
    call.iargs[2]  = item_va;
    call.iargs[3]  = 0u;
    call.iargs[4]  = (uint64_t)count;
    call.iargs[5]  = equip_slot_va;
    call.iargs[6]  = queue_equip ? 1u : 0u;
    call.iargs[7]  = force_unequip ? 1u : 0u;
    call.iargs[8]  = play_sounds ? 1u : 0u;
    call.iargs[9]  = apply_now ? 1u : 0u;
    call.iargs[10] = 0u;
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_coop_call_equip_spell(
    SeCpu *c, uint64_t actor_va, uint64_t spell_va, uint32_t hand /* 0=Left, 1=Right, 2=Voice */
) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (!spell_va || hand > 2u) return SE64_WH_ERR_ARG;
    uint64_t mgr_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_COOP_VA_ACTOR_EQUIP_MGR, &mgr_va))
        return SE64_WH_ERR_MEMORY;
    if (!mgr_va) return SE64_WH_ERR_NULL_SINGLETON;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_EQUIP_SPELL);
    call.arg_count = 4u;
    call.iargs[0]  = mgr_va;
    call.iargs[1]  = actor_va;
    call.iargs[2]  = spell_va;
    call.iargs[3]  = (uint64_t)hand;
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_coop_call_unequip_spell(
    SeCpu *c, uint64_t actor_va, uint64_t spell_va, uint32_t hand
) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (!spell_va || hand > 2u) return SE64_WH_ERR_ARG;
    uint64_t mgr_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_COOP_VA_ACTOR_EQUIP_MGR, &mgr_va))
        return SE64_WH_ERR_MEMORY;
    if (!mgr_va) return SE64_WH_ERR_NULL_SINGLETON;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_UNEQUIP_SPELL);
    call.arg_count = 4u;
    call.iargs[0]  = mgr_va;
    call.iargs[1]  = actor_va;
    call.iargs[2]  = spell_va;
    call.iargs[3]  = (uint64_t)hand;
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_coop_call_equip_shout(SeCpu *c, uint64_t actor_va, uint64_t shout_va) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (!shout_va) return SE64_WH_ERR_ARG;
    uint64_t mgr_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_COOP_VA_ACTOR_EQUIP_MGR, &mgr_va))
        return SE64_WH_ERR_MEMORY;
    if (!mgr_va) return SE64_WH_ERR_NULL_SINGLETON;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_EQUIP_SHOUT);
    call.arg_count = 3u;
    call.iargs[0]  = mgr_va;
    call.iargs[1]  = actor_va;
    call.iargs[2]  = shout_va;
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_coop_call_unequip_shout(SeCpu *c, uint64_t actor_va, uint64_t shout_va) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (!shout_va) return SE64_WH_ERR_ARG;
    uint64_t mgr_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_COOP_VA_ACTOR_EQUIP_MGR, &mgr_va))
        return SE64_WH_ERR_MEMORY;
    if (!mgr_va) return SE64_WH_ERR_NULL_SINGLETON;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_UNEQUIP_SHOUT);
    call.arg_count = 3u;
    call.iargs[0]  = mgr_va;
    call.iargs[1]  = actor_va;
    call.iargs[2]  = shout_va;
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_coop_call_unequip_all(SeCpu *c, uint64_t actor_va) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    uint64_t mgr_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_COOP_VA_ACTOR_EQUIP_MGR, &mgr_va))
        return SE64_WH_ERR_MEMORY;
    if (!mgr_va) return SE64_WH_ERR_NULL_SINGLETON;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_UNEQUIP_ALL);
    call.arg_count = 2u;
    call.iargs[0]  = mgr_va;
    call.iargs[1]  = actor_va;
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_pvis_equip_hand_item_(
    SeCpu *c, uint64_t puppet_va, uint32_t old_fid, uint32_t new_fid,
    uint32_t hand /* 0=Left, 1=Right */, Se64CoopPvisStats64 *stats
) {
    if (old_fid == new_fid) return SE64_WH_OK;
    uint64_t slot_va = 0u;
    (void)se64_wh_lookup_form64(c, hand ? SE64_PVIS_EQUP_RIGHT_HAND : SE64_PVIS_EQUP_LEFT_HAND, &slot_va);

    /* Unequip old item if present. */
    if (old_fid != 0u) {
        uint64_t old_va = 0u;
        if (se64_wh_lookup_form64(c, old_fid, &old_va) == SE64_WH_OK && old_va) {
            uint8_t oft = 0u;
            (void)se64_wh_try_load_u8(c, old_va + SE64_WH_OFF_FORM_TYPE, &oft);
            if (oft == SE64_PVIS_FT_SPEL) {
                (void)se64_coop_call_unequip_spell(c, puppet_va, old_va, hand);
            } else {
                (void)se64_coop_call_unequip_object_ex(c, puppet_va, old_va, 1u, slot_va, 0, 1, 0, 0);
            }
            if (stats) ++stats->unequip_calls;
        }
    }

    /* Equip new item if present. */
    if (new_fid != 0u) {
        uint64_t new_va = 0u;
        if (se64_wh_lookup_form64(c, new_fid, &new_va) == SE64_WH_OK && new_va) {
            uint8_t nft = 0u;
            (void)se64_wh_try_load_u8(c, new_va + SE64_WH_OFF_FORM_TYPE, &nft);
            if (nft == SE64_PVIS_FT_SPEL) {
                if (se64_coop_call_equip_spell(c, puppet_va, new_va, hand) == SE64_WH_OK) {
                    if (stats) ++stats->equip_calls;
                } else if (stats) {
                    ++stats->call_errors;
                }
            } else if (nft == SE64_PVIS_FT_WEAP || nft == SE64_PVIS_FT_ARMO || nft == SE64_PVIS_FT_LIGH) {
                if (se64_coop_pvis_inv_count_delta64(c, puppet_va, new_fid) <= 0) {
                    if (se64_coop_call_add_item(c, puppet_va, new_va, 1) == SE64_WH_OK) {
                        if (stats) ++stats->item_adds;
                    }
                }
                /* Shields/armor use NULL slot; match STR Equip(..., queue=false, force=true, sound=false, applyNow=false). */
                uint64_t use_slot = (nft == SE64_PVIS_FT_WEAP) ? slot_va : 0u;
                if (se64_coop_call_equip_object_ex(c, puppet_va, new_va, 1u, use_slot, 0, 1, 0, 0) == SE64_WH_OK) {
                    if (stats) ++stats->equip_calls;
                } else if (stats) {
                    ++stats->call_errors;
                }
            }
        }
    }
    return SE64_WH_OK;
}

/* Diff-apply target Equipment onto a live puppet without leaking items or crashing on spells.
 * When `applied` is empty (initial equip after spawn or 3D rebuild), invokes UnequipAll first so
 * no stale ExtraWorn flags or default outfit pieces block ActorEquipManager::EquipObject! */
static inline int se64_coop_pvis_apply_equipment64(
    SeCpu *c,
    uint64_t puppet_va,
    Se64CoopEquipmentSnapshot64 *applied,
    const Se64CoopEquipmentSnapshot64 *target,
    Se64CoopPvisStats64 *stats
) {
    if (!c || !puppet_va || !applied || !target) return SE64_WH_ERR_ARG;
    int vrc = se64_coop_validate_actor64(c, puppet_va);
    if (vrc != SE64_WH_OK) return vrc;

    int is_initial = (applied->revision == 0u && applied->armor_count == 0u &&
                      applied->right_form_id == 0u && applied->left_form_id == 0u &&
                      applied->ammo_form_id == 0u && applied->shout_form_id == 0u);
    if (is_initial) {
        (void)se64_coop_call_unequip_all(c, puppet_va);
    }

    /* 1. Unequip armor pieces removed since last applied snapshot. */
    for (uint32_t i = 0u; i < applied->armor_count && i < SE64_COOP_MAX_EQUIP_ARMOR; ++i) {
        uint32_t old_a = applied->armor_form_ids[i];
        if (!old_a) continue;
        int still = 0;
        for (uint32_t j = 0u; j < target->armor_count && j < SE64_COOP_MAX_EQUIP_ARMOR; ++j) {
            if (target->armor_form_ids[j] == old_a) { still = 1; break; }
        }
        if (!still) {
            uint64_t ava = 0u;
            if (se64_wh_lookup_form64(c, old_a, &ava) == SE64_WH_OK && ava) {
                (void)se64_coop_call_unequip_object_ex(c, puppet_va, ava, 1u, 0u, 0, 1, 0, 0);
                if (stats) ++stats->unequip_calls;
            }
        }
    }

    /* 2. Equip newly added armor pieces (match STR flags: queue=0, force=1, sound=0, applyNow=0). */
    for (uint32_t j = 0u; j < target->armor_count && j < SE64_COOP_MAX_EQUIP_ARMOR; ++j) {
        uint32_t new_a = target->armor_form_ids[j];
        if (!new_a) continue;
        int already = 0;
        for (uint32_t i = 0u; i < applied->armor_count && i < SE64_COOP_MAX_EQUIP_ARMOR; ++i) {
            if (applied->armor_form_ids[i] == new_a) { already = 1; break; }
        }
        if (!already) {
            uint64_t ava = 0u;
            uint8_t ft = 0u;
            if (se64_wh_lookup_form64(c, new_a, &ava) == SE64_WH_OK && ava &&
                se64_wh_try_load_u8(c, ava + SE64_WH_OFF_FORM_TYPE, &ft) && ft == SE64_PVIS_FT_ARMO) {
                if (se64_coop_pvis_inv_count_delta64(c, puppet_va, new_a) <= 0) {
                    if (se64_coop_call_add_item(c, puppet_va, ava, 1) == SE64_WH_OK && stats) {
                        ++stats->item_adds;
                    }
                }
                if (se64_coop_call_equip_object_ex(c, puppet_va, ava, 1u, 0u, 0, 1, 0, 0) == SE64_WH_OK) {
                    if (stats) ++stats->equip_calls;
                } else if (stats) {
                    ++stats->call_errors;
                }
            }
        }
    }

    /* 3. Right & left hand weapons/shields/spells/torches. */
    (void)se64_pvis_equip_hand_item_(c, puppet_va, applied->right_form_id, target->right_form_id, 1u, stats);
    (void)se64_pvis_equip_hand_item_(c, puppet_va, applied->left_form_id, target->left_form_id, 0u, stats);

    /* 4. Ammo. */
    if (applied->ammo_form_id != target->ammo_form_id) {
        if (applied->ammo_form_id) {
            uint64_t ova = 0u;
            if (se64_wh_lookup_form64(c, applied->ammo_form_id, &ova) == SE64_WH_OK && ova) {
                (void)se64_coop_call_unequip_object_ex(c, puppet_va, ova, 1u, 0u, 0, 1, 0, 0);
                if (stats) ++stats->unequip_calls;
            }
        }
        if (target->ammo_form_id) {
            uint64_t nva = 0u;
            uint8_t ft = 0u;
            if (se64_wh_lookup_form64(c, target->ammo_form_id, &nva) == SE64_WH_OK && nva &&
                se64_wh_try_load_u8(c, nva + SE64_WH_OFF_FORM_TYPE, &ft) && ft == SE64_PVIS_FT_AMMO) {
                if (se64_coop_pvis_inv_count_delta64(c, puppet_va, target->ammo_form_id) <= 0) {
                    if (se64_coop_call_add_item(c, puppet_va, nva, 10) == SE64_WH_OK && stats) {
                        ++stats->item_adds;
                    }
                }
                if (se64_coop_call_equip_object_ex(c, puppet_va, nva, 1u, 0u, 0, 1, 0, 0) == SE64_WH_OK && stats) {
                    ++stats->equip_calls;
                }
            }
        }
    }

    /* 5. Shout / Power. */
    if (applied->shout_form_id != target->shout_form_id) {
        if (applied->shout_form_id) {
            uint64_t ova = 0u;
            uint8_t oft = 0u;
            if (se64_wh_lookup_form64(c, applied->shout_form_id, &ova) == SE64_WH_OK && ova &&
                se64_wh_try_load_u8(c, ova + SE64_WH_OFF_FORM_TYPE, &oft)) {
                if (oft == SE64_PVIS_FT_SHOU) (void)se64_coop_call_unequip_shout(c, puppet_va, ova);
                else if (oft == SE64_PVIS_FT_SPEL) (void)se64_coop_call_unequip_spell(c, puppet_va, ova, 2u);
                if (stats) ++stats->unequip_calls;
            }
        }
        if (target->shout_form_id) {
            uint64_t nva = 0u;
            uint8_t nft = 0u;
            if (se64_wh_lookup_form64(c, target->shout_form_id, &nva) == SE64_WH_OK && nva &&
                se64_wh_try_load_u8(c, nva + SE64_WH_OFF_FORM_TYPE, &nft)) {
                if (nft == SE64_PVIS_FT_SHOU) (void)se64_coop_call_equip_shout(c, puppet_va, nva);
                else if (nft == SE64_PVIS_FT_SPEL) (void)se64_coop_call_equip_spell(c, puppet_va, nva, 2u);
                if (stats) ++stats->equip_calls;
            }
        }
    }

    *applied = *target;
    return SE64_WH_OK;
}

/* ==============================================================================================
 * 6. Pillar 4 — Character Appearance Sync & Dark-Face Bug Elimination
 * ============================================================================================== */

#define SE64_COOP_MAX_HEAD_PARTS    16u
#define SE64_COOP_MAX_TINT_LAYERS   32u
#define SE64_COOP_APPEAR_NAME_CAP   64u

typedef struct Se64CoopTintEntry64 {
    uint32_t rgba;
    float    alpha;
    uint16_t index;
    uint16_t type;
} Se64CoopTintEntry64;

typedef struct Se64CoopAppearanceSnapshot64 {
    uint32_t            race_form_id;
    uint8_t             is_female;
    float               weight;
    float               height;
    uint32_t            hair_color_form_id;
    uint8_t             hair_rgb[3];
    uint32_t            face_details_form_id;
    uint8_t             skin_rgb[3];
    uint8_t             num_head_parts;
    uint32_t            head_part_fids[SE64_COOP_MAX_HEAD_PARTS];
    uint8_t             has_face_data;
    float               face_morphs[19];
    int32_t             face_parts[4];
    uint8_t             tint_count;
    Se64CoopTintEntry64 tints[SE64_COOP_MAX_TINT_LAYERS];
    char                full_name[SE64_COOP_APPEAR_NAME_CAP];
} Se64CoopAppearanceSnapshot64;

/* Read complete appearance from a TESNPC (e.g. PlayerBase 0x07) + optional Actor (e.g. Player 0x14). */
static inline int se64_coop_pvis_read_appearance64(
    SeCpu *c, uint64_t actor_va_or_0, uint64_t npc_va, Se64CoopAppearanceSnapshot64 *out
) {
    if (!c || !npc_va || !out) return SE64_WH_ERR_ARG;
    memset(out, 0, sizeof(*out));

    uint8_t ftype = 0u;
    if (!se64_wh_try_load_u8(c, npc_va + SE64_WH_OFF_FORM_TYPE, &ftype))
        return SE64_WH_ERR_MEMORY;
    if (ftype != SE64_PVIS_FT_NPC) return SE64_WH_ERR_BAD_TYPE;

    uint32_t bflags = 0u;
    if (se64_wh_try_load_u32(c, npc_va + SE64_PVIS_OFF_NPC_BASE_FLAGS, &bflags)) {
        out->is_female = (bflags & SE64_PVIS_NPC_FLAG_FEMALE) ? 1u : 0u;
    }

    uint64_t race_va = 0u;
    if (se64_wh_try_load_u64(c, npc_va + SE64_PVIS_OFF_NPC_RACE, &race_va) && race_va) {
        (void)se64_wh_try_load_u32(c, race_va + SE64_WH_OFF_FORM_ID, &out->race_form_id);
    }
    if (!out->race_form_id && actor_va_or_0) {
        if (se64_wh_try_load_u64(c, actor_va_or_0 + SE64_PVIS_OFF_ACTOR_RACE, &race_va) && race_va) {
            (void)se64_wh_try_load_u32(c, race_va + SE64_WH_OFF_FORM_ID, &out->race_form_id);
        }
    }

    float wt = 50.0f, ht = 1.0f;
    if (se64_wh_try_load_f32(c, npc_va + SE64_PVIS_OFF_NPC_WEIGHT, &wt) && isfinite(wt)) {
        if (wt < 0.0f) wt = 0.0f;
        if (wt > 100.0f) wt = 100.0f;
        out->weight = wt;
    } else {
        out->weight = 50.0f;
    }
    if (se64_wh_try_load_f32(c, npc_va + SE64_PVIS_OFF_NPC_HEIGHT, &ht) && isfinite(ht) && ht > 0.1f) {
        out->height = ht;
    } else {
        out->height = 1.0f;
    }

    /* FullName */
    uint64_t name_va = 0u;
    if (se64_wh_try_load_u64(c, npc_va + SE64_PVIS_OFF_NPC_FULLNAME_STR, &name_va) && name_va) {
        (void)se64_pvis_read_cstr_(c, name_va, out->full_name, sizeof(out->full_name));
    }

    /* Body skin RGB (+0x246..+0x248) */
    (void)se64_wh_try_load_u8(c, npc_va + SE64_PVIS_OFF_NPC_BODY_TINT_R, &out->skin_rgb[0]);
    (void)se64_wh_try_load_u8(c, npc_va + SE64_PVIS_OFF_NPC_BODY_TINT_G, &out->skin_rgb[1]);
    (void)se64_wh_try_load_u8(c, npc_va + SE64_PVIS_OFF_NPC_BODY_TINT_B, &out->skin_rgb[2]);

    /* HeadRelatedData (+0x1c8): hairColor (CLFM*) + faceDetails (TXST*) */
    uint64_t hr_va = 0u;
    if (se64_wh_try_load_u64(c, npc_va + SE64_PVIS_OFF_NPC_HEAD_RELATED, &hr_va) && hr_va) {
        uint64_t hc_va = 0u, fd_va = 0u;
        if (se64_wh_try_load_u64(c, hr_va + 0u, &hc_va) && hc_va) {
            (void)se64_wh_try_load_u32(c, hc_va + SE64_WH_OFF_FORM_ID, &out->hair_color_form_id);
            uint32_t col = 0u;
            if (se64_wh_try_load_u32(c, hc_va + SE64_PVIS_OFF_CLFM_COLOR, &col)) {
                out->hair_rgb[0] = (uint8_t)(col & 0xffu);
                out->hair_rgb[1] = (uint8_t)((col >> 8) & 0xffu);
                out->hair_rgb[2] = (uint8_t)((col >> 16) & 0xffu);
            }
        }
        if (se64_wh_try_load_u64(c, hr_va + 8u, &fd_va) && fd_va) {
            (void)se64_wh_try_load_u32(c, fd_va + SE64_WH_OFF_FORM_ID, &out->face_details_form_id);
        }
    }

    /* HeadParts (+0x238 array, +0x240 count) */
    uint8_t nhp = 0u;
    uint64_t hp_arr = 0u;
    if (se64_wh_try_load_u8(c, npc_va + SE64_PVIS_OFF_NPC_NUM_HEADPARTS, &nhp) &&
        nhp > 0u &&
        se64_wh_try_load_u64(c, npc_va + SE64_PVIS_OFF_NPC_HEADPARTS, &hp_arr) && hp_arr) {
        uint8_t cnt = nhp <= SE64_COOP_MAX_HEAD_PARTS ? nhp : (uint8_t)SE64_COOP_MAX_HEAD_PARTS;
        for (uint8_t i = 0u; i < cnt; ++i) {
            uint64_t hp_va = 0u;
            uint32_t hfid  = 0u;
            if (se64_wh_try_load_u64(c, hp_arr + (uint64_t)i * 8u, &hp_va) && hp_va &&
                se64_wh_try_load_u32(c, hp_va + SE64_WH_OFF_FORM_ID, &hfid) && hfid) {
                out->head_part_fids[out->num_head_parts++] = hfid;
            }
        }
    }

    /* FaceData (+0x258: 19 float morphs + 4 int32 parts; skip empty sentinel 0x141ffa690) */
    uint64_t fd_ptr = 0u;
    if (se64_wh_try_load_u64(c, npc_va + SE64_PVIS_OFF_NPC_FACEDATA, &fd_ptr) &&
        fd_ptr != 0u && fd_ptr != SE64_PVIS_VA_FACEDATA_SENTINEL) {
        out->has_face_data = 1u;
        for (unsigned i = 0u; i < 19u; ++i) {
            float mv = 0.0f;
            if (se64_wh_try_load_f32(c, fd_ptr + (uint64_t)i * 4u, &mv) && isfinite(mv)) {
                out->face_morphs[i] = mv;
            }
        }
        for (unsigned i = 0u; i < 4u; ++i) {
            uint32_t pv = 0u;
            if (se64_wh_try_load_u32(c, fd_ptr + 0x4cu + (uint64_t)i * 4u, &pv)) {
                out->face_parts[i] = (int32_t)pv;
            }
        }
    }

    /* Tint masks: prefer PlayerCharacter::tintMasks (+0xb18/+0xb28) if reading Player 0x14. */
    uint32_t actor_fid = 0u;
    if (actor_va_or_0 && se64_wh_try_load_u32(c, actor_va_or_0 + SE64_WH_OFF_FORM_ID, &actor_fid) &&
        actor_fid == UINT32_C(0x14)) {
        uint64_t tdata = 0u;
        uint32_t tsize = 0u;
        if (se64_wh_try_load_u64(c, actor_va_or_0 + SE64_PVIS_OFF_PLAYER_TINT_DATA, &tdata) &&
            se64_wh_try_load_u32(c, actor_va_or_0 + SE64_PVIS_OFF_PLAYER_TINT_SIZE, &tsize) &&
            tdata && tsize > 0u && tsize <= 64u) {
            for (uint32_t i = 0u; i < tsize && out->tint_count < SE64_COOP_MAX_TINT_LAYERS; ++i) {
                uint64_t tm = 0u;
                if (!se64_wh_try_load_u64(c, tdata + (uint64_t)i * 8u, &tm) || !tm) continue;
                uint32_t col = 0u, ttype = 0u;
                float alpha = 0.0f;
                (void)se64_wh_try_load_u32(c, tm + SE64_PVIS_OFF_TINTMASK_COLOR, &col);
                (void)se64_wh_try_load_f32(c, tm + SE64_PVIS_OFF_TINTMASK_ALPHA, &alpha);
                (void)se64_wh_try_load_u32(c, tm + SE64_PVIS_OFF_TINTMASK_TYPE, &ttype);
                Se64CoopTintEntry64 *te = &out->tints[out->tint_count++];
                te->rgba  = col;
                te->alpha = isfinite(alpha) ? alpha : 0.0f;
                te->index = (uint16_t)i;
                te->type  = (uint16_t)(ttype & 0xffffu);
            }
        }
    } else {
        uint64_t tarr = 0u;
        if (se64_wh_try_load_u64(c, npc_va + SE64_PVIS_OFF_NPC_TINT_LAYERS, &tarr) && tarr) {
            uint64_t tdata = 0u;
            uint32_t tsize = 0u;
            if (se64_wh_try_load_u64(c, tarr + 0u, &tdata) &&
                se64_wh_try_load_u32(c, tarr + 0x10u, &tsize) &&
                tdata && tsize > 0u && tsize <= 64u) {
                for (uint32_t i = 0u; i < tsize && out->tint_count < SE64_COOP_MAX_TINT_LAYERS; ++i) {
                    uint64_t lyr = 0u;
                    if (!se64_wh_try_load_u64(c, tdata + (uint64_t)i * 8u, &lyr) || !lyr) continue;
                    uint32_t col = 0u;
                    uint16_t idx = 0u, preset = 0u;
                    uint8_t interp = 0u;
                    (void)se64_wh_try_load_u32(c, lyr + 0u, &col);
                    (void)se64_wh_try_load_u16(c, lyr + 4u, &idx);
                    (void)se64_wh_try_load_u16(c, lyr + 6u, &preset);
                    (void)se64_wh_try_load_u8(c, lyr + 8u, &interp);
                    Se64CoopTintEntry64 *te = &out->tints[out->tint_count++];
                    te->rgba  = col;
                    te->alpha = (float)interp / 100.0f;
                    te->index = idx;
                    te->type  = preset;
                }
            }
        }
    }
    return SE64_WH_OK;
}

/* --- Typed Appearance & Dark-Face-Free 3D Rebuild Win64 Guest Callers --- */

static inline int se64_coop_call_npc_copy_appearance(SeCpu *c, uint64_t dst_npc_va, uint64_t src_npc_va) {
    if (!c || !dst_npc_va || !src_npc_va) return SE64_WH_ERR_ARG;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_NPC_COPY_APPEARANCE);
    call.arg_count = 2u;
    call.iargs[0]  = dst_npc_va;
    call.iargs[1]  = src_npc_va;
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_coop_call_npc_clear_headparts(SeCpu *c, uint64_t npc_va) {
    if (!c || !npc_va) return SE64_WH_ERR_ARG;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_NPC_CLEAR_HEADPARTS);
    call.arg_count = 1u;
    call.iargs[0]  = npc_va;
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_coop_call_npc_set_default_outfit(
    SeCpu *c, uint64_t npc_va, uint64_t outfit_va
) {
    if (!c || !npc_va) return SE64_WH_ERR_ARG;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_NPC_SET_DEFAULT_OUTFIT);
    call.arg_count = 2u;
    call.iargs[0]  = npc_va;
    call.iargs[1]  = outfit_va;
    return se64_coop_guest_call64(c, &call, NULL);
}

/* Disassembly of 0x1403b8870 (TESNPC::ChangeHeadPart):
 *   arg2 (r8b) = removeSameType   (1 = remove existing part of same BGSHeadPart::type before adding!)
 *   arg3 (r9b) = skipIfRaceDefault (0 = ALWAYS add the part; 1 = omit if it matches race default!) */
static inline int se64_coop_call_npc_change_headpart(
    SeCpu *c, uint64_t npc_va, uint64_t headpart_va
) {
    if (!c || !npc_va || !headpart_va) return SE64_WH_ERR_ARG;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_NPC_CHANGE_HEADPART);
    call.arg_count = 4u;
    call.iargs[0]  = npc_va;
    call.iargs[1]  = headpart_va;
    call.iargs[2]  = 1u; /* removeSameType = true */
    call.iargs[3]  = 0u; /* skipIfRaceDefault = false */
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_coop_call_npc_set_hair_color(
    SeCpu *c, uint64_t npc_va, uint64_t color_form_va
) {
    if (!c || !npc_va) return SE64_WH_ERR_ARG;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_NPC_SET_HAIR_COLOR);
    call.arg_count = 2u;
    call.iargs[0]  = npc_va;
    call.iargs[1]  = color_form_va;
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_coop_call_set_full_name(SeCpu *c, uint64_t npc_va, const char *name) {
    if (!c || !npc_va || !name || !name[0] || c->r[4] < 0x1000u + SE64_PVIS_STACK_SCRATCH_BYTES)
        return SE64_WH_ERR_ARG;
    uint64_t scratch = (c->r[4] - SE64_PVIS_STACK_SCRATCH_BYTES) & ~UINT64_C(15);
    if (!se64_pvis_write_cstr_(c, scratch, name, SE64_COOP_APPEAR_NAME_CAP))
        return SE64_WH_ERR_MEMORY;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_SET_FULL_NAME);
    call.arg_count = 2u;
    call.iargs[0]  = npc_va + SE64_PVIS_OFF_NPC_FULLNAME_STR;
    call.iargs[1]  = scratch;
    return se64_coop_guest_call_with_scratch64(c, &call, SE64_PVIS_STACK_SCRATCH_BYTES, NULL);
}

static inline int se64_coop_call_actor_set_race(SeCpu *c, uint64_t actor_va, uint64_t race_va) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (!race_va) return SE64_WH_ERR_ARG;
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_ACTOR_SET_RACE_IMPL);
    call.arg_count = 3u;
    call.iargs[0]  = actor_va;
    call.iargs[1]  = race_va;
    call.iargs[2]  = 0u; /* isPlayer = false for puppets */
    return se64_coop_guest_call64(c, &call, NULL);
}

static inline int se64_coop_call_actor_update_skin_color(
    SeCpu *c, uint64_t actor_va, const float rgb[3]
) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (!rgb || c->r[4] < 0x1000u + SE64_COOP_SCRATCH_BYTES) return SE64_WH_ERR_ARG;
    uint64_t scratch = (c->r[4] - SE64_COOP_SCRATCH_BYTES) & ~UINT64_C(15);
    if (!se64_coop_try_store_f32(c, scratch + 0u, rgb[0]) ||
        !se64_coop_try_store_f32(c, scratch + 4u, rgb[1]) ||
        !se64_coop_try_store_f32(c, scratch + 8u, rgb[2]) ||
        !se64_coop_try_store_f32(c, scratch + 12u, 1.0f)) {
        return SE64_WH_ERR_MEMORY;
    }
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_ACTOR_UPDATE_SKIN);
    call.arg_count = 2u;
    call.iargs[0]  = actor_va;
    call.iargs[1]  = scratch;
    return se64_coop_guest_call_with_scratch64(c, &call, SE64_COOP_SCRATCH_BYTES, NULL);
}

static inline int se64_coop_call_actor_update_hair_color(
    SeCpu *c, uint64_t actor_va, const float rgb[3]
) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;
    if (!rgb || c->r[4] < 0x1000u + SE64_COOP_SCRATCH_BYTES) return SE64_WH_ERR_ARG;
    uint64_t scratch = (c->r[4] - SE64_COOP_SCRATCH_BYTES) & ~UINT64_C(15);
    if (!se64_coop_try_store_f32(c, scratch + 0u, rgb[0]) ||
        !se64_coop_try_store_f32(c, scratch + 4u, rgb[1]) ||
        !se64_coop_try_store_f32(c, scratch + 8u, rgb[2])) {
        return SE64_WH_ERR_MEMORY;
    }
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_ACTOR_UPDATE_HAIR);
    call.arg_count = 2u;
    call.iargs[0]  = actor_va;
    call.iargs[1]  = scratch;
    return se64_coop_guest_call_with_scratch64(c, &call, SE64_COOP_SCRATCH_BYTES, NULL);
}

/* Dark-Face-Free Actor::QueueNiNodeUpdate:
 * Mirrors vanilla Cmd_SetNPCWeight (0x140373f50..0x140373fad):
 *   1. Temporarily sets bUseFaceGenPreprocessedHeads:General (0x14200e378) = 0
 *      so Skyrim synthesizes a dynamic FaceGen head & tint texture matching TESNPC
 *      instead of falling back to an absent/mismatched prebaked FaceGeom NIF (dark-face bug!).
 *   2. Invokes Actor::QueueNiNodeUpdate(actor, update_weight) (0x140729140), which on the
 *      main thread synchronously rebuilds the 3D NiNode & BSFaceGenNiNode.
 *   3. Restores bUseFaceGenPreprocessedHeads:General unconditionally.
 */
static inline int se64_coop_call_queue_ninode_update_nodarkface(
    SeCpu *c, uint64_t actor_va, int update_weight
) {
    int vrc = se64_coop_validate_actor64(c, actor_va);
    if (vrc != SE64_WH_OK) return vrc;

    uint8_t prev_preproc = 1u;
    int have_preproc = se64_wh_try_load_u8(c, SE64_PVIS_VA_USE_FACEGEN_PREPROC, &prev_preproc);
    if (have_preproc) {
        (void)se64_coop_try_store_u8(c, SE64_PVIS_VA_USE_FACEGEN_PREPROC, 0u);
    }

    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = SE64_COOP_VA(SE64_PVIS_RVA_FN_QUEUE_NINODE_UPDATE);
    call.arg_count = 2u;
    call.iargs[0]  = actor_va;
    call.iargs[1]  = update_weight ? 1u : 0u;
    int rc = se64_coop_guest_call64(c, &call, NULL);

    if (have_preproc) {
        (void)se64_coop_try_store_u8(c, SE64_PVIS_VA_USE_FACEGEN_PREPROC, prev_preproc);
    }
    return rc;
}

/* Vanilla Skyrim.esm Type-1 (Face) BGSHeadPart FormIDs per race/sex.
 * Used as a safety guarantee if a player's TESNPC::headParts omits the default race Face headpart. */
static inline uint32_t se64_pvis_default_face_hdpt_(uint32_t race_fid, uint8_t is_female) {
    switch (race_fid) {
        case UINT32_C(0x00013746): return is_female ? UINT32_C(0x00051624) : UINT32_C(0x00051623); /* Nord */
        case UINT32_C(0x00013744): return is_female ? UINT32_C(0x00051622) : UINT32_C(0x00051621); /* Imperial */
        case UINT32_C(0x00013741): return is_female ? UINT32_C(0x00051618) : UINT32_C(0x00051617); /* Breton */
        case UINT32_C(0x00013748): return is_female ? UINT32_C(0x00051628) : UINT32_C(0x00051627); /* Redguard */
        case UINT32_C(0x00013742): return is_female ? UINT32_C(0x0005161c) : UINT32_C(0x0005161b); /* DarkElf */
        case UINT32_C(0x00013743): return is_female ? UINT32_C(0x00051620) : UINT32_C(0x0005161f); /* HighElf */
        case UINT32_C(0x00013749): return is_female ? UINT32_C(0x0005162a) : UINT32_C(0x00051629); /* WoodElf */
        case UINT32_C(0x00013747): return is_female ? UINT32_C(0x00051626) : UINT32_C(0x00051625); /* Orc */
        case UINT32_C(0x00013745): return is_female ? UINT32_C(0x00051636) : UINT32_C(0x00051635); /* Khajiit */
        case UINT32_C(0x00013740): return is_female ? UINT32_C(0x00051615) : UINT32_C(0x00051614); /* Argonian */
        default:                   return is_female ? UINT32_C(0x00051624) : UINT32_C(0x00051623); /* Nord */
    }
}

/* Pre-spawn / base-form TESNPC configuration (matching Skyrim Together Reborn & SkyMP):
 * Writes sex, race, height, weight, skin RGB, hair color, clean Face+HeadParts, FaceData morphs,
 * display name, and clears defaultOutfit (so FarmClothes01 never fights with synced player armor).
 * Safe to invoke BEFORE CreateRefAtLocation so the very first Load3D constructs the exact face & body! */
static inline int se64_coop_pvis_configure_slot_npc64(
    SeCpu *c,
    uint64_t slot_npc_va,
    const Se64CoopAppearanceSnapshot64 *app
) {
    if (!c || !slot_npc_va || !app) return SE64_WH_ERR_ARG;
    uint8_t ftype = 0u;
    if (!se64_wh_try_load_u8(c, slot_npc_va + SE64_WH_OFF_FORM_TYPE, &ftype) ||
        ftype != SE64_PVIS_FT_NPC) {
        return SE64_WH_ERR_BAD_TYPE;
    }

    /* 1. Female (bit 0) and IsCharGenFacePreset (bit 2 = forces dynamic FaceGen, no dark face). */
    Se64CoopWin64Call64 flag_call;
    memset(&flag_call, 0, sizeof(flag_call));
    flag_call.va        = SE64_COOP_VA(SE64_COOP_RVA_FN_ACTORBASE_SET_FLAG);
    flag_call.arg_count = 4u;
    flag_call.iargs[0]  = slot_npc_va + SE64_COOP_OFF_ACTORBASE_DATA;
    flag_call.iargs[1]  = SE64_PVIS_NPC_FLAG_FEMALE;
    flag_call.iargs[2]  = app->is_female ? 1u : 0u;
    flag_call.iargs[3]  = 1u;
    (void)se64_coop_guest_call64(c, &flag_call, NULL);

    flag_call.iargs[1]  = SE64_PVIS_NPC_FLAG_CHARGEN_PRESET;
    flag_call.iargs[2]  = 1u;
    (void)se64_coop_guest_call64(c, &flag_call, NULL);

    /* 2. Clear defaultOutfit, sleepOutfit & faceNPC so puppet uses its own FaceData + remote armor. */
    (void)se64_coop_call_npc_set_default_outfit(c, slot_npc_va, 0u);
    (void)se64_coop_try_store_u64(c, slot_npc_va + SE64_PVIS_OFF_NPC_SLEEP_OUTFIT, 0u);
    (void)se64_coop_try_store_u64(c, slot_npc_va + SE64_PVIS_OFF_NPC_FACE_NPC, 0u);

    /* 3. Race (TESNPC+0x158). */
    uint32_t eff_race_fid = app->race_form_id ? app->race_form_id : UINT32_C(0x00013746);
    uint64_t race_va = 0u;
    uint8_t rft = 0u;
    if (se64_wh_lookup_form64(c, eff_race_fid, &race_va) == SE64_WH_OK && race_va &&
        se64_wh_try_load_u8(c, race_va + SE64_WH_OFF_FORM_TYPE, &rft) && rft == SE64_PVIS_FT_RACE) {
        (void)se64_coop_try_store_u64(c, slot_npc_va + SE64_PVIS_OFF_NPC_RACE, race_va);
    }

    /* 4. Height (+0x1f8) & Weight (+0x1fc). */
    float wt = isfinite(app->weight) ? app->weight : 50.0f;
    if (wt < 0.0f) wt = 0.0f;
    if (wt > 100.0f) wt = 100.0f;
    float ht = (isfinite(app->height) && app->height > 0.25f && app->height < 3.0f) ? app->height : 1.0f;
    (void)se64_coop_try_store_f32(c, slot_npc_va + SE64_PVIS_OFF_NPC_HEIGHT, ht);
    (void)se64_coop_try_store_f32(c, slot_npc_va + SE64_PVIS_OFF_NPC_WEIGHT, wt);

    /* 5. Skin tone RGB (+0x246..+0x248). */
    if (app->skin_rgb[0] || app->skin_rgb[1] || app->skin_rgb[2]) {
        (void)se64_coop_try_store_u8(c, slot_npc_va + SE64_PVIS_OFF_NPC_BODY_TINT_R, app->skin_rgb[0]);
        (void)se64_coop_try_store_u8(c, slot_npc_va + SE64_PVIS_OFF_NPC_BODY_TINT_G, app->skin_rgb[1]);
        (void)se64_coop_try_store_u8(c, slot_npc_va + SE64_PVIS_OFF_NPC_BODY_TINT_B, app->skin_rgb[2]);
    }

    /* 6. Hair Color (BGSColorForm*) & Face Details complexion (BGSTextureSet* at HeadRelatedData+0x08). */
    if (app->hair_color_form_id != 0u) {
        uint64_t hc_va = 0u;
        uint8_t cft = 0u;
        if (se64_wh_lookup_form64(c, app->hair_color_form_id, &hc_va) == SE64_WH_OK && hc_va &&
            se64_wh_try_load_u8(c, hc_va + SE64_WH_OFF_FORM_TYPE, &cft) && cft == SE64_PVIS_FT_CLFM) {
            (void)se64_coop_call_npc_set_hair_color(c, slot_npc_va, hc_va);
        }
    }
    {
        uint64_t hr_va = 0u;
        if (se64_wh_try_load_u64(c, slot_npc_va + SE64_PVIS_OFF_NPC_HEAD_RELATED, &hr_va) && hr_va) {
            uint64_t tx_va = 0u;
            if (app->face_details_form_id != 0u) {
                uint8_t tft = 0u;
                uint64_t cand = 0u;
                if (se64_wh_lookup_form64(c, app->face_details_form_id, &cand) == SE64_WH_OK && cand &&
                    se64_wh_try_load_u8(c, cand + SE64_WH_OFF_FORM_TYPE, &tft) && tft == SE64_PVIS_FT_TXST) {
                    tx_va = cand;
                }
            }
            (void)se64_coop_try_store_u64(c, hr_va + 8u, tx_va);
        }
    }

    /* 7. HeadParts: clear stale slot parts, guarantee a valid Type-1 Face headpart for this race/sex,
     * then apply every valid remote HeadPart with (replaceSameType=1, skipIfRaceDefault=0)! */
    uint8_t nhp = app->num_head_parts <= SE64_COOP_MAX_HEAD_PARTS
                      ? app->num_head_parts : (uint8_t)SE64_COOP_MAX_HEAD_PARTS;
    uint64_t resolved_hps[SE64_COOP_MAX_HEAD_PARTS];
    uint8_t  resolved_cnt = 0u;
    int      has_face_part = 0;
    for (uint8_t i = 0u; i < nhp; ++i) {
        uint32_t hfid = app->head_part_fids[i];
        if (!hfid) continue;
        uint64_t hp_va = 0u;
        uint8_t hft = 0u;
        if (se64_wh_lookup_form64(c, hfid, &hp_va) == SE64_WH_OK && hp_va &&
            se64_wh_try_load_u8(c, hp_va + SE64_WH_OFF_FORM_TYPE, &hft) && hft == SE64_PVIS_FT_HDPT) {
            uint32_t htype = 0u;
            if (se64_wh_try_load_u32(c, hp_va + SE64_PVIS_OFF_HDPT_TYPE, &htype) && htype == 1u) {
                has_face_part = 1;
            }
            resolved_hps[resolved_cnt++] = hp_va;
        }
    }
    (void)se64_coop_call_npc_clear_headparts(c, slot_npc_va);
    if (!has_face_part) {
        uint32_t def_face_fid = se64_pvis_default_face_hdpt_(eff_race_fid, app->is_female);
        uint64_t def_face_va = 0u;
        uint8_t hft = 0u;
        if (se64_wh_lookup_form64(c, def_face_fid, &def_face_va) == SE64_WH_OK && def_face_va &&
            se64_wh_try_load_u8(c, def_face_va + SE64_WH_OFF_FORM_TYPE, &hft) && hft == SE64_PVIS_FT_HDPT) {
            (void)se64_coop_call_npc_change_headpart(c, slot_npc_va, def_face_va);
        }
    }
    for (uint8_t i = 0u; i < resolved_cnt; ++i) {
        (void)se64_coop_call_npc_change_headpart(c, slot_npc_va, resolved_hps[i]);
    }

    /* 8. FaceData morphs[19] & parts[4] (slot NPCs have pre-allocated non-sentinel FaceData from NAM9/NAMA). */
    if (app->has_face_data) {
        uint64_t fd_ptr = 0u;
        if (se64_wh_try_load_u64(c, slot_npc_va + SE64_PVIS_OFF_NPC_FACEDATA, &fd_ptr) &&
            fd_ptr != 0u && fd_ptr != SE64_PVIS_VA_FACEDATA_SENTINEL) {
            for (unsigned i = 0u; i < 19u; ++i) {
                float mv = isfinite(app->face_morphs[i]) ? app->face_morphs[i] : 0.0f;
                (void)se64_coop_try_store_f32(c, fd_ptr + (uint64_t)i * 4u, mv);
            }
            for (unsigned i = 0u; i < 4u; ++i) {
                (void)se64_coop_try_store_u32(c, fd_ptr + 0x4cu + (uint64_t)i * 4u, (uint32_t)app->face_parts[i]);
            }
        }
    }

    /* 9. Display Name via TESFullName::SetFullName (+0xe0). */
    if (app->full_name[0] != '\0') {
        (void)se64_coop_call_set_full_name(c, slot_npc_va, app->full_name);
    }
    return SE64_WH_OK;
}

static inline void se64_coop_pvis_apply_tint_colors64(
    SeCpu *c,
    uint64_t puppet_va,
    const Se64CoopAppearanceSnapshot64 *app
) {
    if (!c || !puppet_va || !app) return;
    if (app->skin_rgb[0] || app->skin_rgb[1] || app->skin_rgb[2]) {
        float srgb[3] = {
            (float)app->skin_rgb[0] / 255.0f,
            (float)app->skin_rgb[1] / 255.0f,
            (float)app->skin_rgb[2] / 255.0f
        };
        (void)se64_coop_call_actor_update_skin_color(c, puppet_va, srgb);
    }
    if (app->hair_rgb[0] || app->hair_rgb[1] || app->hair_rgb[2]) {
        float hrgb[3] = {
            (float)app->hair_rgb[0] / 255.0f,
            (float)app->hair_rgb[1] / 255.0f,
            (float)app->hair_rgb[2] / 255.0f
        };
        (void)se64_coop_call_actor_update_hair_color(c, puppet_va, hrgb);
    }
}

/* Apply a complete Se64CoopAppearanceSnapshot64 onto a dedicated per-slot TESNPC
 * (SE64CoopPuppet_Slot0..3) and rebuild the live puppet's 3D head/body with ZERO dark-face bug! */
static inline int se64_coop_pvis_apply_appearance64(
    SeCpu *c,
    uint64_t puppet_va,
    uint64_t slot_npc_va,
    const Se64CoopAppearanceSnapshot64 *app,
    Se64CoopPvisStats64 *stats
) {
    if (!c || !puppet_va || !slot_npc_va || !app) return SE64_WH_ERR_ARG;
    int vrc = se64_coop_validate_actor64(c, puppet_va);
    if (vrc != SE64_WH_OK) return vrc;

    int crc = se64_coop_pvis_configure_slot_npc64(c, slot_npc_va, app);
    if (crc != SE64_WH_OK) return crc;

    /* Rebuild 3D NiNode & dynamic FaceGen head with bUseFaceGenPreprocessedHeads=0! */
    int qrc = se64_coop_call_queue_ninode_update_nodarkface(c, puppet_va, 1);
    if (qrc == SE64_WH_OK) {
        if (stats) ++stats->ninode_updates;
    } else if (stats) {
        ++stats->call_errors;
    }

    se64_coop_pvis_apply_tint_colors64(c, puppet_va, app);

    if (stats) ++stats->appearance_applies;
    return qrc;
}

/* Pack/unpack 92-byte FaceData morphs (19 f32 + 4 i32, LE) for wire 0x10/0x92 CharacterAppearance. */
#define SE64_COOP_FACEDATA_WIRE_BYTES 92u

static inline uint16_t se64_coop_pvis_pack_face_morphs64(
    const Se64CoopAppearanceSnapshot64 *app, uint8_t out[SE64_COOP_FACEDATA_WIRE_BYTES]
) {
    if (!app || !out || !app->has_face_data) return 0u;
    for (unsigned i = 0u; i < 19u; ++i) {
        uint32_t bits = 0u;
        float fv = isfinite(app->face_morphs[i]) ? app->face_morphs[i] : 0.0f;
        memcpy(&bits, &fv, 4u);
        out[i * 4u + 0u] = (uint8_t)(bits & 0xffu);
        out[i * 4u + 1u] = (uint8_t)((bits >> 8) & 0xffu);
        out[i * 4u + 2u] = (uint8_t)((bits >> 16) & 0xffu);
        out[i * 4u + 3u] = (uint8_t)((bits >> 24) & 0xffu);
    }
    for (unsigned i = 0u; i < 4u; ++i) {
        uint32_t uv = (uint32_t)app->face_parts[i];
        size_t o = 76u + (size_t)i * 4u;
        out[o + 0u] = (uint8_t)(uv & 0xffu);
        out[o + 1u] = (uint8_t)((uv >> 8) & 0xffu);
        out[o + 2u] = (uint8_t)((uv >> 16) & 0xffu);
        out[o + 3u] = (uint8_t)((uv >> 24) & 0xffu);
    }
    return SE64_COOP_FACEDATA_WIRE_BYTES;
}

static inline void se64_coop_pvis_unpack_face_morphs64(
    const uint8_t *raw, uint16_t len, Se64CoopAppearanceSnapshot64 *app
) {
    if (!raw || !app || len < SE64_COOP_FACEDATA_WIRE_BYTES) return;
    app->has_face_data = 1u;
    for (unsigned i = 0u; i < 19u; ++i) {
        uint32_t bits = (uint32_t)raw[i * 4u + 0u]
                      | ((uint32_t)raw[i * 4u + 1u] << 8)
                      | ((uint32_t)raw[i * 4u + 2u] << 16)
                      | ((uint32_t)raw[i * 4u + 3u] << 24);
        float fv = 0.0f;
        memcpy(&fv, &bits, 4u);
        app->face_morphs[i] = isfinite(fv) ? fv : 0.0f;
    }
    for (unsigned i = 0u; i < 4u; ++i) {
        size_t o = 76u + (size_t)i * 4u;
        uint32_t uv = (uint32_t)raw[o + 0u]
                    | ((uint32_t)raw[o + 1u] << 8)
                    | ((uint32_t)raw[o + 2u] << 16)
                    | ((uint32_t)raw[o + 3u] << 24);
        app->face_parts[i] = (int32_t)uv;
    }
}

/* Trigger remote SpellCast visual animation on puppet (hand: 0=L, 1=R, 2=Both, 3=Voice; phase: 0=Start, 1=Release, 2=Cancel). */
static inline int se64_coop_pvis_apply_spell_cast64(
    SeCpu *c, uint64_t puppet_va, uint32_t spell_fid, uint32_t hand, uint32_t phase,
    uint32_t target_id, uint32_t equipped_weap_fid
) {
    if (!c || !puppet_va || !c->dispatch) return SE64_WH_ERR_ARG;

    /* hand == 2: Ranged Bow / Crossbow projectile release via TESObjectWEAP::Fire! */
    if (hand == 2u) {
        uint8_t ok = 0u;
        if (phase == 0u) {
            return se64_coop_call_notify_anim_graph(c, puppet_va, "bowDraw", &ok);
        }
        (void)se64_coop_call_notify_anim_graph(c, puppet_va, "arrowRelease", &ok);
        uint64_t weap_va = 0u, ammo_va = 0u;
        if (equipped_weap_fid != 0u) {
            uint64_t w = 0u;
            uint8_t wft = 0u;
            if (se64_wh_lookup_form64(c, equipped_weap_fid, &w) == SE64_WH_OK && w &&
                se64_wh_try_load_u8(c, w + SE64_WH_OFF_FORM_TYPE, &wft) && wft == SE64_PVIS_FT_WEAP) {
                weap_va = w;
            }
        }
        if (spell_fid != 0u) {
            uint64_t a = 0u;
            uint8_t aft = 0u;
            if (se64_wh_lookup_form64(c, spell_fid, &a) == SE64_WH_OK && a &&
                se64_wh_try_load_u8(c, a + SE64_WH_OFF_FORM_TYPE, &aft)) {
                if (aft == SE64_PVIS_FT_AMMO) ammo_va = a;
                else if (aft == SE64_PVIS_FT_WEAP && !weap_va) weap_va = a;
            }
        }
        if (weap_va != 0u) {
            return se64_coop_call_weapon_fire(c, weap_va, puppet_va, ammo_va);
        }
        return SE64_WH_OK;
    }

    uint64_t sva = 0u;
    uint8_t ft = 0u;
    if (spell_fid != 0u &&
        se64_wh_lookup_form64(c, spell_fid, &sva) == SE64_WH_OK && sva &&
        se64_wh_try_load_u8(c, sva + SE64_WH_OFF_FORM_TYPE, &ft)) {
        if (phase == 0u) {
            if (ft == SE64_PVIS_FT_SPEL) {
                uint32_t h = (hand == 0u) ? 0u : ((hand == 3u) ? 2u : 1u);
                (void)se64_coop_call_equip_spell(c, puppet_va, sva, h);
            } else if (ft == SE64_PVIS_FT_SHOU) {
                (void)se64_coop_call_equip_shout(c, puppet_va, sva);
            }
        }
    }

    uint8_t ok = 0u;
    if (phase == 0u) {
        const char *ev = (hand == 0u) ? "MLh_SpellAimedStart"
                       : (hand == 3u) ? "ShoutStart"
                                      : "MRh_SpellAimedStart";
        return se64_coop_call_notify_anim_graph(c, puppet_va, ev, &ok);
    } else if (phase == 1u) {
        const char *ev = (hand == 0u) ? "MLh_SpellRelease_Event"
                       : (hand == 3u) ? "ShoutRelease"
                                      : "MRh_SpellRelease_Event";
        (void)se64_coop_call_notify_anim_graph(c, puppet_va, ev, &ok);
        /* Spawn the real 3D magic projectile / shout effect via MagicCaster::CastSpellImmediate! */
        uint64_t cast_spell_va = 0u;
        if (sva && ft == SE64_PVIS_FT_SPEL) {
            cast_spell_va = sva;
        } else if (sva && ft == SE64_PVIS_FT_SHOU) {
            uint64_t w0 = 0u;
            uint8_t w0ft = 0u;
            if (se64_wh_try_load_u64(c, sva + SE64_COOP_OFF_SHOUT_VAR0_SPELL, &w0) && w0 &&
                se64_wh_try_load_u8(c, w0 + SE64_WH_OFF_FORM_TYPE, &w0ft) && w0ft == SE64_PVIS_FT_SPEL) {
                cast_spell_va = w0;
            }
        }
        if (cast_spell_va != 0u) {
            uint64_t target_va = 0u;
            if (target_id != 0u && target_id != UINT32_C(0x00000014)) {
                (void)se64_wh_lookup_form64(c, target_id, &target_va);
            }
            return se64_coop_call_cast_spell_immediate(c, puppet_va, cast_spell_va, target_va);
        }
        return SE64_WH_OK;
    } else {
        return se64_coop_call_notify_anim_graph(c, puppet_va, "CastStop", &ok);
    }
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_COOP_PUPPET_VISUALS64_H */
