/* Co-op Phase H1.4 World-Host Engine Offsets, Fail-Closed SHA-256 Pins & Safe Guest Readers
 * Target binary: Skyrim Special Edition GOG 1.6.1179.0 (AMD64 PE32+, ImageBase 0x140000000).
 *
 * ZERO private PE bytes or disassembly dumps are embedded here.
 * All RVAs, struct field offsets, and SHA-256 verification pins were independently verified
 * against the local read-only GOG SkyrimSE.exe (SHA-256 9b0fc788...) and cross-checked against
 * .work/agents/se64-odin/qsnap.py and nt_engfixes64.h.
 *
 * All guest-memory readers operate strictly through se_load(SeCpu *, ...) without modifying
 * runtime.h or guest CPU error state on fail-closed probe rejections.
 */
#ifndef SE64_COOP_WORLDHOST_OFFSETS64_H
#define SE64_COOP_WORLDHOST_OFFSETS64_H

#include "runtime.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ==============================================================================================
 * 1. Pinned GOG 1.6.1179.0 PE Identity & Global Singleton Addresses (ImageBase 0x140000000)
 * ============================================================================================== */
#define SE64_WH_GOG_PE_SHA256 \
    "9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f"
#define SE64_WH_IMAGE_BASE                UINT64_C(0x140000000)

/* Global singletons & core tables (VA = SE64_WH_IMAGE_BASE + RVA) */
#define SE64_WH_RVA_THE_PLAYER            UINT32_C(0x03188918) /* NiPointer<PlayerCharacter> g_thePlayer (Game.GetPlayer) */
#define SE64_WH_RVA_PLAYER_RAW            UINT32_C(0x03138a98) /* PlayerCharacter* written by PlayerCharacter::ctor */
#define SE64_WH_RVA_TES_DATA_HANDLER      UINT32_C(0x020f7720) /* TESDataHandler* singleton */
#define SE64_WH_RVA_TES                   UINT32_C(0x031886f0) /* TES* singleton (also mirrored at RVA 0x020f9d30) */
#define SE64_WH_RVA_SKY                   UINT32_C(0x0313a4f0) /* Sky* singleton (Sky::GetSingleton 0x1401c2470) */
#define SE64_WH_RVA_CALENDAR              UINT32_C(0x020f9d60) /* Calendar* singleton (Calendar::ctor 0x1406353d0) */
#define SE64_WH_RVA_PROCESS_LISTS         UINT32_C(0x020f7db0) /* ProcessLists* singleton (ProcessLists::ctor 0x140769670) */
#define SE64_WH_RVA_SAVE_LOAD_MANAGER     UINT32_C(0x0317c010) /* BGSSaveLoadManager* singleton */
#define SE64_WH_RVA_FORM_MAP_PTR          UINT32_C(0x020fcf88) /* BSTHashMap<FormID, TESForm*>* (qsnap + engfixes) */
#define SE64_WH_RVA_FORM_MAP_LOCK         UINT32_C(0x020fd418) /* BSReadWriteLock for FormMap (engfixes) */
#define SE64_WH_RVA_FORM_CRC_TABLE        UINT32_C(0x019a3920) /* 256-entry IEEE 0xEDB88320 CRC-32 table (qsnap) */
#define SE64_WH_RVA_REF_HANDLE_TABLE      UINT32_C(0x020fda00) /* BSHandleRefObject entry table (16B/slot, 20-bit idx) */
#define SE64_WH_RVA_PAPYRUS_VM_HOLDER     UINT32_C(0x03189978) /* SkyrimVM holder; IVirtualMachine* at +0xe8 (qsnap) */
#define SE64_WH_RVA_FRAME_DELTA           UINT32_C(0x031cd6c8) /* float g_deltaTime (qsnap) */

#define SE64_WH_VA_THE_PLAYER             (SE64_WH_IMAGE_BASE + SE64_WH_RVA_THE_PLAYER)
#define SE64_WH_VA_PLAYER_RAW             (SE64_WH_IMAGE_BASE + SE64_WH_RVA_PLAYER_RAW)
#define SE64_WH_VA_TES_DATA_HANDLER       (SE64_WH_IMAGE_BASE + SE64_WH_RVA_TES_DATA_HANDLER)
#define SE64_WH_VA_TES                    (SE64_WH_IMAGE_BASE + SE64_WH_RVA_TES)
#define SE64_WH_VA_SKY                    (SE64_WH_IMAGE_BASE + SE64_WH_RVA_SKY)
#define SE64_WH_VA_CALENDAR               (SE64_WH_IMAGE_BASE + SE64_WH_RVA_CALENDAR)
#define SE64_WH_VA_PROCESS_LISTS          (SE64_WH_IMAGE_BASE + SE64_WH_RVA_PROCESS_LISTS)
#define SE64_WH_VA_SAVE_LOAD_MANAGER      (SE64_WH_IMAGE_BASE + SE64_WH_RVA_SAVE_LOAD_MANAGER)
#define SE64_WH_VA_FORM_MAP_PTR           (SE64_WH_IMAGE_BASE + SE64_WH_RVA_FORM_MAP_PTR)
#define SE64_WH_VA_FORM_MAP_LOCK          (SE64_WH_IMAGE_BASE + SE64_WH_RVA_FORM_MAP_LOCK)
#define SE64_WH_VA_FORM_CRC_TABLE         (SE64_WH_IMAGE_BASE + SE64_WH_RVA_FORM_CRC_TABLE)
#define SE64_WH_VA_REF_HANDLE_TABLE       (SE64_WH_IMAGE_BASE + SE64_WH_RVA_REF_HANDLE_TABLE)
#define SE64_WH_VA_PAPYRUS_VM_HOLDER      (SE64_WH_IMAGE_BASE + SE64_WH_RVA_PAPYRUS_VM_HOLDER)
#define SE64_WH_VA_FRAME_DELTA            (SE64_WH_IMAGE_BASE + SE64_WH_RVA_FRAME_DELTA)

/* ==============================================================================================
 * 2. Verified Struct Field Offsets (GOG 1.6.1179.0 Machine Code + RTTI)
 * ============================================================================================== */

/* FormType byte values (TESForm +0x1a) */
enum {
    SE64_WH_FORMTYPE_GLOB = 0x09u,
    SE64_WH_FORMTYPE_NPC  = 0x2bu,
    SE64_WH_FORMTYPE_CELL = 0x3cu,
    SE64_WH_FORMTYPE_REFR = 0x3du,
    SE64_WH_FORMTYPE_ACHR = 0x3eu,
    SE64_WH_FORMTYPE_QUST = 0x4du
};

/* TESForm */
#define SE64_WH_OFF_FORM_FLAGS            0x10u /* uint32_t formFlags */
#define SE64_WH_OFF_FORM_ID               0x14u /* uint32_t formID */
#define SE64_WH_OFF_FORM_TYPE             0x1au /* uint8_t  formType */

/* TESGlobal (: TESForm) */
#define SE64_WH_OFF_GLOBAL_VALUE          0x34u /* float value */

/* TESObjectREFR (: TESForm) */
#define SE64_WH_OFF_REFR_HANDLE_REF_OBJ   0x20u /* BSHandleRefObject subobject (refCount/handle at +0x28) */
#define SE64_WH_OFF_REFR_HANDLE_COUNT     0x28u /* uint32_t handleRefCount: (val >> 11) == handle index */
#define SE64_WH_OFF_REFR_ANIM_HOLDER      0x38u /* IAnimationGraphManagerHolder subobject */
#define SE64_WH_OFF_REFR_BASE_FORM        0x40u /* TESBoundObject* baseForm */
#define SE64_WH_OFF_REFR_ANGLE            0x48u /* float[3] angle (rx, ry, rz in radians) */
#define SE64_WH_OFF_REFR_POSITION         0x54u /* float[3] position (x, y, z) */
#define SE64_WH_OFF_REFR_PARENT_CELL      0x60u /* TESObjectCELL* parentCell */
#define SE64_WH_OFF_REFR_EXTRA_LIST       0x70u /* ExtraDataList embedded subobject */
#define SE64_WH_OFF_EXTRALIST_HEAD        0x08u /* BSExtraData* head (REFR + 0x78) */
#define SE64_WH_OFF_EXTRALIST_PRESENCE    0x10u /* PresenceBitfield* (REFR + 0x80) */
#define SE64_WH_OFF_EXTRALIST_LOCK        0x18u /* BSReadWriteLock   (REFR + 0x88) */
#define SE64_WH_EXTRA_TYPE_CONTAINER_CHG  0x15u /* ExtraContainerChanges::GetType() == 0x15 */
#define SE64_WH_OFF_BSEXTRADATA_NEXT      0x08u /* BSExtraData* next */
#define SE64_WH_OFF_EXTRACONTAINER_PTR    0x10u /* InventoryChanges* changes */

/* Actor / PlayerCharacter (: TESObjectREFR) */
#define SE64_WH_OFF_ACTOR_MAGIC_TARGET    0xa0u /* MagicTarget subobject */
#define SE64_WH_OFF_ACTOR_AV_OWNER        0xb8u /* ActorValueOwner subobject (vt+0x08 GetAV, vt+0x18 GetBaseAV) */
#define SE64_WH_OFF_ACTOR_STATE_SUBOBJ    0xc0u /* ActorState subobject */
#define SE64_WH_OFF_ACTOR_STATE1          0xc8u /* uint32_t actorState1 (ActorState + 0x08) */
#define SE64_WH_OFF_ACTOR_STATE2          0xccu /* uint32_t actorState2 (ActorState + 0x0c) */
#define SE64_WH_OFF_ACTOR_BOOL_BITS       0xe8u /* uint32_t boolBits (bit 1 = AI enabled, bit 3 = has scene) */
#define SE64_WH_OFF_ACTOR_CURRENT_PROC    0xf8u /* AIProcess* currentProcess */
#define SE64_WH_OFF_ACTOR_BOOL_FLAGS2     0x204u /* uint32_t boolFlags2 (bit 12 = sprinting, bit 18 = essential) */
#define SE64_WH_OFF_ACTOR_AVMOD_HEALTH    0x230u /* ActorValueModifier[3] {perm, temp, dmg} (AVOwner + 0x178) */
#define SE64_WH_OFF_ACTOR_AVMOD_MAGICKA   0x23cu /* ActorValueModifier[3] {perm, temp, dmg} (AVOwner + 0x184) */
#define SE64_WH_OFF_ACTOR_AVMOD_STAMINA   0x248u /* ActorValueModifier[3] {perm, temp, dmg} (AVOwner + 0x190) */

/* ActorValue indices (verified at 0x14043c59f..0x14043c605) */
enum {
    SE64_WH_AV_HEALTH  = 0x18u, /* 24 */
    SE64_WH_AV_MAGICKA = 0x19u, /* 25 */
    SE64_WH_AV_STAMINA = 0x1au  /* 26 */
};

/* ActorState1 / ActorState2 / boolBits / boolFlags2 bit masks */
#define SE64_WH_AS1_MOVE_MASK             UINT32_C(0x00003fff)
#define SE64_WH_AS1_SNEAKING              UINT32_C(0x00000100)
#define SE64_WH_AS1_RUNNING               UINT32_C(0x00000200)
#define SE64_WH_AS1_LIFESTATE_MASK        UINT32_C(0x01e00000)
#define SE64_WH_AS1_LIFESTATE_ESSENTIAL   UINT32_C(0x00e00000) /* kEssentialDown (7 << 21) */
#define SE64_WH_AS1_LIFESTATE_BLEEDOUT    UINT32_C(0x01000000) /* kBleedout      (8 << 21) */
#define SE64_WH_AS2_GHOST_BIT             UINT32_C(0x00000008) /* bit 3 */
#define SE64_WH_AS2_WEAPON_MASK           UINT32_C(0x000000e0) /* drawn when >= 0x60 */
#define SE64_WH_AS2_WEAPON_DRAWN_MIN      UINT32_C(0x00000060)
#define SE64_WH_BOOLBITS_AI_ENABLED       UINT32_C(0x00000002) /* bit 1 */
#define SE64_WH_BOOLFLAGS2_SPRINTING      UINT32_C(0x00001000) /* bit 12 */
#define SE64_WH_BOOLFLAGS2_ESSENTIAL      UINT32_C(0x00040000) /* bit 18 */

/* AIProcess & MiddleHighProcessData */
#define SE64_WH_OFF_AIPROC_MIDDLE_HIGH    0x08u  /* MiddleHighProcessData* */
#define SE64_WH_OFF_AIPROC_CUR_PACKAGE    0x20u  /* TESPackage* (qsnap) */
#define SE64_WH_OFF_AIPROC_CACHED_AVS     0x50u  /* CachedValues* */
#define SE64_WH_OFF_MHPROC_ANIM_MGR       0x1a8u /* BSAnimationGraphManager* */
#define SE64_WH_OFF_MHPROC_ANIM_GRAPH     0x1b0u /* BShkbAnimationGraph* */

/* TESObjectCELL (: TESForm) */
#define SE64_WH_OFF_CELL_FLAGS            0x40u  /* uint16_t cellFlags (bit 0 = kIsInteriorCell) */
#define SE64_WH_OFF_CELL_STATE            0x44u  /* uint8_t  cellState (7 = kAttached) */
#define SE64_WH_OFF_CELL_EXTRA_LIST       0x48u  /* ExtraDataList */
#define SE64_WH_OFF_CELL_DATA             0x68u  /* CellData* (EXTERIOR_DATA* if exterior) */
#define SE64_WH_OFF_CELL_EXTDATA_X        0x00u  /* int32_t cellX */
#define SE64_WH_OFF_CELL_EXTDATA_Y        0x04u  /* int32_t cellY */
#define SE64_WH_OFF_CELL_REFERENCES       0x90u  /* BSTSet<NiPointer<TESObjectREFR>> (16B entries) */
#define SE64_WH_OFF_CELL_REF_LOCK         0x120u /* BSSpinLock */
#define SE64_WH_OFF_CELL_WORLDSPACE       0x128u /* TESWorldSpace* (exterior cells only) */
#define SE64_WH_CELL_FLAG_INTERIOR        UINT16_C(0x0001)
#define SE64_WH_CELL_STATE_ATTACHED       UINT8_C(7)

/* TES (: BSTEventSink...) */
#define SE64_WH_OFF_TES_GRID_CELLS        0x78u  /* GridCellArray* */
#define SE64_WH_OFF_TES_CUR_GRID_X        0xb0u  /* int32_t currentGridX */
#define SE64_WH_OFF_TES_CUR_GRID_Y        0xb4u  /* int32_t currentGridY */
#define SE64_WH_OFF_TES_QUEUED_GRID_X     0xb8u  /* int32_t queuedGridX */
#define SE64_WH_OFF_TES_QUEUED_GRID_Y     0xbcu  /* int32_t queuedGridY */
#define SE64_WH_OFF_TES_INTERIOR_CELL     0xc0u  /* TESObjectCELL* interiorCell */
#define SE64_WH_OFF_TES_WORLDSPACE        0x148u /* TESWorldSpace* worldSpace */

/* Sky */
#define SE64_WH_OFF_SKY_CURRENT_WEATHER   0x48u  /* TESWeather* currentWeather */

/* Calendar */
#define SE64_WH_OFF_CAL_GAME_YEAR         0x08u  /* TESGlobal* (FormID 0x35) */
#define SE64_WH_OFF_CAL_GAME_MONTH        0x10u  /* TESGlobal* (FormID 0x36) */
#define SE64_WH_OFF_CAL_GAME_DAY          0x18u  /* TESGlobal* (FormID 0x37) */
#define SE64_WH_OFF_CAL_GAME_HOUR         0x20u  /* TESGlobal* (FormID 0x38) */
#define SE64_WH_OFF_CAL_DAYS_PASSED       0x28u  /* TESGlobal* (FormID 0x39) */
#define SE64_WH_OFF_CAL_TIME_SCALE        0x30u  /* TESGlobal* (FormID 0x3a) */
#define SE64_WH_OFF_CAL_MIDNIGHTS_PASSED  0x38u  /* uint32_t midnightsPassed */
#define SE64_WH_OFF_CAL_RAW_DAYS_PASSED   0x3cu  /* float rawDaysPassed */

/* ProcessLists */
#define SE64_WH_OFF_PL_HIGH_ACTORS        0x30u  /* BSTArray<ActorHandle> highActorHandles */
#define SE64_WH_OFF_PL_MID_HIGH_ACTORS    0x48u  /* BSTArray<ActorHandle> middleHighActorHandles */
#define SE64_WH_OFF_PL_MID_LOW_ACTORS     0x60u  /* BSTArray<ActorHandle> middleLowActorHandles */
#define SE64_WH_OFF_PL_LOW_ACTORS         0x78u  /* BSTArray<ActorHandle> lowActorHandles */
#define SE64_WH_OFF_BSTARRAY_DATA         0x00u  /* T* data */
#define SE64_WH_OFF_BSTARRAY_CAP          0x08u  /* uint32_t capacity */
#define SE64_WH_OFF_BSTARRAY_SIZE         0x10u  /* uint32_t size */

/* Handle table entry (16 bytes at g_RefHandleTable + (idx << 4)) */
#define SE64_WH_HANDLE_INDEX_MASK         UINT32_C(0x000fffff)
#define SE64_WH_HANDLE_GEN_MASK           UINT32_C(0x03f00000)
#define SE64_WH_HANDLE_VALID_BIT          UINT32_C(0x04000000) /* bit 26 */
#define SE64_WH_HANDLE_ENTRY_STRIDE       UINT64_C(16)

/* BGSSaveLoadManager */
#define SE64_WH_OFF_SLM_LIST_BUILT        0x118u /* uint8_t saveGameListBuilt */
#define SE64_WH_OFF_SLM_SAVES_ENABLED     0x130u /* uint8_t savesEnabled (init=1, checked by Save_Impl) */
#define SE64_WH_OFF_SLM_FOLDER_READY      0x254u /* uint8_t saveFolderReady */
#define SE64_WH_OFF_SLM_LOAD_COMPLETE     0x2b0u /* uint8_t loadComplete */
#define SE64_WH_OFF_SLM_LOAD_PENDING      0x2b1u /* uint8_t loadPending / saveLoadEventPending */
#define SE64_WH_OFF_SLM_EVENT_PROCESSING  0x2b2u /* uint8_t saveLoadEventProcessing */
#define SE64_WH_OFF_SLM_SAVE_PENDING      0x2f0u /* uint8_t savePending / hasPendingSaveLoad */
#define SE64_WH_OFF_SLM_QUEUED_TASKS      0x2f8u /* foreground SaveLoadTask queue */
#define SE64_WH_OFF_SLM_BG_THREAD         0x3b8u /* background SaveLoadTask thread/queue */

/* TESQuest (: BGSStoryManagerTreeForm : TESForm) */
#define SE64_WH_OFF_QUEST_FLAGS           0xdcu  /* uint16_t flags (bit 0 running/enabled, bit 1 completed, bit 7 stopping) */
#define SE64_WH_OFF_QUEST_STAGES          0xe8u  /* BSSimpleList<TESQuestStage*> executedStages (qsnap) */
#define SE64_WH_OFF_QUEST_OBJECTIVES      0xf8u  /* BSSimpleList<BGSQuestObjective*> objectives */
#define SE64_WH_OFF_QUEST_CURRENT_STAGE   0x228u /* uint16_t currentStage (qsnap) */
#define SE64_WH_OFF_QUESTOBJ_INDEX        0x1cu  /* uint16_t BGSQuestObjective::index */
#define SE64_WH_OFF_QUESTOBJ_STATE        0x1fu  /* uint8_t  BGSQuestObjective::state (1..6 excl. 7 = displayed) */
#define SE64_WH_QUEST_FLAG_ENABLED        UINT16_C(0x0001)
#define SE64_WH_QUEST_FLAG_COMPLETED      UINT16_C(0x0002)
#define SE64_WH_QUEST_FLAG_STOP_WAIT      UINT16_C(0x0080)

/* BSTHashMap<FormID, TESForm*> (FormMap at *g_FormMapPtr) */
#define SE64_WH_OFF_FORMMAP_CAP           0x0cu  /* uint32_t capacity (power of 2) */
#define SE64_WH_OFF_FORMMAP_SENTINEL      0x18u  /* uint64_t sentinel pointer */
#define SE64_WH_OFF_FORMMAP_ENTRIES       0x28u  /* uint64_t entries array (24B/entry) */
#define SE64_WH_FORMMAP_ENTRY_STRIDE      UINT64_C(24)

/* ==============================================================================================
 * 3. Verified Key World-Host Callable Entry Points (GOG 1.6.1179.0 RVAs & VAs)
 * ============================================================================================== */
#define SE64_WH_RVA_FN_LOOKUP_BY_ID            UINT32_C(0x001dffd0) /* TESForm* LookupByID(uint32_t formID) */
#define SE64_WH_RVA_FN_LOOKUP_BY_HANDLE        UINT32_C(0x00179420) /* bool LookupByHandle(const uint32_t* h, NiPointer<REFR>* out) */
#define SE64_WH_RVA_FN_SLM_SAVE_IMPL           UINT32_C(0x00611fa0) /* bool BGSSaveLoadManager::Save_Impl(this, int dev, u32 stats, const char* name) */
#define SE64_WH_RVA_FN_SLM_LOAD                UINT32_C(0x006126e0) /* bool BGSSaveLoadManager::Load(this, const char* name, int dev, u32 stats, bool check) */
#define SE64_WH_RVA_FN_SLM_LOAD_IMPL           UINT32_C(0x00617560) /* bool BGSSaveLoadManager::Load_Impl(...) */
#define SE64_WH_RVA_FN_SLM_QUEUE_TASK          UINT32_C(0x00614fd0) /* void BGSSaveLoadManager::QueueSaveLoadTask(this, uint32_t flags) */
#define SE64_WH_RVA_FN_SLM_PROCESS_EVENTS      UINT32_C(0x00615310) /* void BGSSaveLoadManager::ProcessEvents(this) */
#define SE64_WH_RVA_FN_REFR_SET_POSITION       UINT32_C(0x002ea790) /* void TESObjectREFR::SetPosition(this, const NiPoint3* pos) */
#define SE64_WH_RVA_FN_REFR_SET_ANGLE          UINT32_C(0x002ea4d0) /* void TESObjectREFR::SetAngle(this, const NiPoint3* angle) */
#define SE64_WH_RVA_FN_REFR_MOVETO_IMPL        UINT32_C(0x00a462c0) /* void MoveTo_Impl(REFR*, const u32* targetH, CELL*, WorldSpace*, NiPoint3* pos, NiPoint3* rot) */
#define SE64_WH_RVA_FN_PLAYER_MOVETO           UINT32_C(0x007334e0) /* void PlayerCharacter::MoveTo(this, TeleportData*) */
#define SE64_WH_RVA_FN_ACTOR_MOVETO            UINT32_C(0x00666b80) /* void Actor::MoveTo(this, NiPoint3* pos, float rotZ, ...) */
#define SE64_WH_RVA_FN_QUEST_SET_STAGE         UINT32_C(0x003c9e40) /* bool TESQuest::SetStage(this, uint16_t stage) */
#define SE64_WH_RVA_FN_QUEST_UPDATE_GLOBAL     UINT32_C(0x003cc080) /* bool TESQuest::UpdateCurrentInstanceGlobal(this, TESGlobal* g) */
#define SE64_WH_RVA_FN_QUEST_GET_STAGE         UINT32_C(0x003ca2a0) /* uint16_t TESQuest::GetCurrentStageID(this) */
#define SE64_WH_RVA_FN_QUEST_GET_OBJECTIVE     UINT32_C(0x003c9010) /* BGSQuestObjective* TESQuest::GetObjective(this, uint16_t idx) */
#define SE64_WH_RVA_FN_REFR_ADD_TO_CONTAINER   UINT32_C(0x002e2200) /* TESObjectREFR::AddObjectToContainer (vtable +0x2d0) */
#define SE64_WH_RVA_FN_ACTOR_ADD_TO_CONTAINER  UINT32_C(0x0067b1c0) /* Actor/Player::AddObjectToContainer (vtable +0x2d0) */
#define SE64_WH_RVA_FN_REFR_REMOVE_ITEM        UINT32_C(0x002e1580) /* TESObjectREFR::RemoveItem (vtable +0x2b0) */
#define SE64_WH_RVA_FN_ACTOR_REMOVE_ITEM       UINT32_C(0x00694a30) /* Actor/Player::RemoveItem (vtable +0x2b0) */
#define SE64_WH_RVA_FN_ACTOR_ENABLE_AI         UINT32_C(0x00678710) /* void Actor::EnableAI(this, bool enable) */
#define SE64_WH_RVA_FN_ACTOR_SET_ALPHA_PAP     UINT32_C(0x009ebaa0) /* Papyrus Actor.SetAlpha */
#define SE64_WH_RVA_FN_ACTOR_SET_GHOST_PAP     UINT32_C(0x009ebe50) /* Papyrus Actor.SetGhost */
#define SE64_WH_RVA_FN_AVOWNER_GET_AV          UINT32_C(0x006b4460) /* float ActorValueOwner::GetActorValue(this+0xb8, uint32_t av) */
#define SE64_WH_RVA_FN_AVOWNER_GET_BASE_AV     UINT32_C(0x006b46a0) /* float ActorValueOwner::GetBaseActorValue(this+0xb8, uint32_t av) */

#define SE64_WH_VT_OFF_REMOVE_ITEM             0x2b0u
#define SE64_WH_VT_OFF_ADD_TO_CONTAINER        0x2d0u
#define SE64_WH_VT_OFF_AVOWNER_GET_AV          0x08u
#define SE64_WH_VT_OFF_AVOWNER_GET_BASE_AV     0x18u

/* ==============================================================================================
 * 4. Fail-Closed SHA-256 Code Range Pins (Zero Private PE Bytes in Git)
 * ============================================================================================== */
typedef struct Se64WhCodePin64 {
    uint64_t    va;
    uint32_t    length;
    const char *sha256_hex;
    const char *label;
} Se64WhCodePin64;

static const Se64WhCodePin64 SE64_WH_CODE_PINS64[] = {
    { UINT64_C(0x140a0e680),   8u, "827b20d7a13f1329472c0d09b0bec6c469d4a66ee751e4a5139eba1e1bb01454", "Game_GetPlayer" },
    { UINT64_C(0x140a0e2b0), 182u, "d185aa92abbaa1ccdba47802abbc0e141d2c98e8d981335668221861c71c51fd", "Game_GetFormFromFile" },
    { UINT64_C(0x1401dffd0), 158u, "b05dfbb6fd0c04b86e39c58ec7ded07d284b867af824c4ddad949e206377b7f3", "TESForm_LookupByID" },
    { UINT64_C(0x1401c2470),  32u, "6781b83a9f12dcf0a8ace5938c8720306f380b64605ecbdd4b89dd7695640f27", "Sky_GetSingleton" },
    { UINT64_C(0x140a4e080),  18u, "4891c01d88a96dbef6ef755bb1d4f763bcf4e339d24703a051c164630479ab1f", "Weather_GetCurrentWeather" },
    { UINT64_C(0x1406353d0), 159u, "a0925a1b2536551f0e6a75554bd218165cd7f04a020f150023e62080e22dac5a", "Calendar_ctor" },
    { UINT64_C(0x140769670), 224u, "7d0ef680a25652a375870bd6c283ef4cdbad0981b4e43195d483f0b062d945f3", "ProcessLists_ctor_prefix" },
    { UINT64_C(0x140179420), 256u, "3a11835ae006546d0ec4c3cdcdf62995d98759abd447d39994280d043dfe6e88", "TESObjectREFR_LookupByHandle" },
    { UINT64_C(0x140644f28),  32u, "68875dbaf9dd1f815f7996216746e1b1db3ed2303fdec7ddcb1a6115384c69d6", "TES_ctor_caller" },
    { UINT64_C(0x14019d255),  99u, "b8483a6e4adc9a840337c74e4e076a6f53f877c9772a5288b808cc50fb4161fb", "TES_ChangeWorldSpace_tail" },
    { UINT64_C(0x140a0ed80),  17u, "a02cf77467e3226d717e8f2ac0799a357d6cc3b8c9b4850d75484672f6401946", "Game_RequestSave" },
    { UINT64_C(0x140614fd0), 381u, "edcdf0fb7fd01bf2e3b8e302edd2d98c59d49b05295543ff35e6fcc6051f7a98", "BGSSaveLoadManager_QueueTask" },
    { UINT64_C(0x140611fa0), 128u, "8306f22c8163bc51a33de322fda191c0e43ec9fe95a44d847b47cc3e113152e6", "BGSSaveLoadManager_Save_Impl" },
    { UINT64_C(0x1406126e0), 128u, "0ed883096b8f4980c919c7033c5ad886728b9a88a6c77f60b0581f5d4f831c13", "BGSSaveLoadManager_Load" },
    { UINT64_C(0x140617560), 128u, "8ecacadec08f1a9a3792080751be1c5faffd67564e9d106b8617627ad0162843", "BGSSaveLoadManager_Load_Impl" },
    { UINT64_C(0x140615310), 128u, "7547ab05fbc484a3282a38681e14d8ead91f18974d20f9da45d840c0f6ac90c1", "BGSSaveLoadManager_ProcessEv" },
    { UINT64_C(0x140616580),  64u, "d63c220aa7e8190c9b34b06cb48a80edb8c2f2c42f78732db3d9096daa7f9710", "BGSSaveLoadManager_FlagsPoll" },
    { UINT64_C(0x140a222f0),   5u, "e1294b9fe2e7931bf78d606648482c25ea644d089a7750a26c5ff35a290b51a1", "Form_GetFormID" },
    { UINT64_C(0x140a2eb30),  33u, "fdf3d13956d2e92f85770faa7db06f82b22c5707d06765fd6240651becf15494", "REFR_GetBaseObject" },
    { UINT64_C(0x140a46630),   5u, "ec2ce0f48f04f3474a6e0ed7273b412797046a794bcfc340e4433481f5b5a3bf", "REFR_GetParentCell" },
    { UINT64_C(0x1402ed6a0),  52u, "f936079ac8b58781fbf96039bcc3005e561ae85ab85aa29ddeee01839dab1e73", "REFR_GetWorldSpace" },
    { UINT64_C(0x140a2eda0),  39u, "b7565b286316c76d1a0d6a04f1873a50e4af949e4bb43507630a36264d8a43f1", "REFR_GetPositionXYZ" },
    { UINT64_C(0x140a2e860),  79u, "4e274af2e0b556e259f06108d097c75297f8bec35911358a05a95b4e252ea4bf", "REFR_GetAngleXYZ" },
    { UINT64_C(0x14017bbe0),   6u, "e4f9f7041b372cb8bd7dda73eb33390a3fb3a11ea2164b2b6a465b11b2ea2188", "ExtraContainerChanges_GetType" },
    { UINT64_C(0x1406d0c70),  22u, "6f8f5d0fc4c4855e036b02e5d1927c0f79094e98d100cf977e32430ed10b71e1", "ActorState_TestFlag" },
    { UINT64_C(0x1409f7050),  17u, "49400adf07c336dfbffbf20ed63c6a205cc31f871c3eb43cee19c42f5d181608", "Actor_IsSneaking" },
    { UINT64_C(0x1409f70a0),  19u, "161ff22c3e1b4a74e3beaa7c673d784d66c513808a5a3a15048b1e022fc4b78e", "Actor_IsWeaponDrawn" },
    { UINT64_C(0x1409ea740),  38u, "b4e0d37c2cef903062ffb82855fc3c1973a365105465c9dc2259f6441b22b6cc", "Actor_IsBleedingOut" },
    { UINT64_C(0x1409f6f10),  13u, "1e55579ecd198eb9dd5e9131f76c3e00736bb06d02e12c815887ba6e6e28fa8d", "Actor_IsEssential" },
    { UINT64_C(0x1409f7070),  13u, "4c5910aefb0166d2e2366888e36e20d8083e2fb0c7c3fbf1a45e221dec618b13", "Actor_IsSprinting" },
    { UINT64_C(0x1409ebe50),  23u, "6fa51fa1a77ac215192c10b0fd857ad904489ad0b307c26da857c23d4f8cd782", "Actor_SetGhost" },
    { UINT64_C(0x140678710),  48u, "a685a506e6ed62cc1c5b63f625ffd81719ff58b55e9efd1a4d1049ce143e2fd1", "Actor_EnableAI" },
    { UINT64_C(0x1409ebaa0), 111u, "c324b52da69a0206f087d8e6c8931f0519022b9c46739a2967df645daed0829d", "Actor_SetAlpha" },
    { UINT64_C(0x1406b4460), 356u, "a93309fb1a56798a1a717a06c80a7fddfc5605f8c765adf576d636906b2ed8b4", "ActorValueOwner_GetAV" },
    { UINT64_C(0x1406a5730),  19u, "084056a89f1006bae1ba138dde5b158f6b0cd961274575038cdc6842cae0b5db", "Actor_GetGraphManagerImpl" },
    { UINT64_C(0x140710ed0), 102u, "158a4edd3fd839595ed732760b469101ff81894b985504f744b56758ddd9ce59", "AIProcess_GetAnimGraphMgr" },
    { UINT64_C(0x140a28fc0),   8u, "ef232b81a73d7e2e179b31fb0a9cf97ffb4dac3c6550003752eb5c591ba11b95", "Cell_IsInterior" },
    { UINT64_C(0x140a28fb0),   9u, "34fa4950c0f571cc5a1fcd0d444f023f63500e29918a0732883d06328b2fa0ac", "Cell_IsAttached" },
    { UINT64_C(0x1402b5c7c), 160u, "6e0b726589780cb91291cf3e98f06d40dd7df599d46514ea616e7fcf4c554c93", "Cell_FormatExterior" },
    { UINT64_C(0x1403ca2a0),   8u, "a3565e149adea1117e017ad97777d4365c319ea4471aae2005fa9049b03122fd", "Quest_GetCurrentStageID" },
    { UINT64_C(0x140a4b4c0),  13u, "af9633e9389b38e2a58e0c19b2ae19dd19d02e8318f6d9fd1daef32249a7f194", "Quest_IsCompleted" },
    { UINT64_C(0x1403c9010),  54u, "19bb42a85c3e5edda80b8efb45ae95a34e5d0185edb29211b0ed8e89ce105e4c", "Quest_GetObjective" },
    { UINT64_C(0x1403c9e40),  79u, "a97d18ceb2fd8d01bfd682d5b44b508278fcd3646c3bd938a99739fece6fd3ee", "Quest_SetStage" },
    { UINT64_C(0x1403cc080),  97u, "e5d7fcb8ae536465ce0a001a84df6b773c1d07f054a47caa2cb37c8bedb75d1d", "Quest_UpdateInstanceGlobal" },
    { UINT64_C(0x1402ea790), 192u, "2f6c96fc983eeb41010d0ad21e0487088552ac335d1e5f7e530266a042823495", "REFR_SetPosition" },
    { UINT64_C(0x140a462c0), 128u, "ba87eedd07d22078a2078ac39ce743a64eee37c8ff0106c58c638379c776e769", "REFR_MoveTo_Impl" },
    { UINT64_C(0x1407334e0),  64u, "f0b71e886273e5f0a68c7e091feac747e9b538185aa1c3ed1b09f7f929a8e73a", "PlayerCharacter_MoveTo" },
    { UINT64_C(0x140666b80),  64u, "4bb417550ef52845ce7aa04cdc8e00095e43133cc0d18614a9fc7cf6fc5753be", "Actor_MoveTo" },
    { UINT64_C(0x1402e2200),  64u, "ce2dfe54c736a12f56badf53313f4e4086f98214ddef6e61481784cfa12481fd", "REFR_AddObjectToContainer" },
    { UINT64_C(0x14067b1c0),  64u, "826d4aed79328c3de0c8b5be4385930e9adb6a4403b65a6133cde96ff90ea4b7", "Actor_AddObjectToContainer" },
    { UINT64_C(0x1402e1580),  64u, "3e8c13494c8864ff578b6ffd72e8ddffd21027674ed5c0d2f02558622d44acc8", "REFR_RemoveItem" },
    { UINT64_C(0x140694a30),  64u, "0c1073a93cf5181b1c2dd7b3d67215b62cce16e815f82bdd355c047aa92d7f93", "Actor_RemoveItem" },
};

#define SE64_WH_CODE_PIN_COUNT (sizeof(SE64_WH_CODE_PINS64) / sizeof(SE64_WH_CODE_PINS64[0]))

/* ==============================================================================================
 * 5. Result Codes, Hard Bounds & Output Snapshot Types
 * ============================================================================================== */
enum {
    SE64_WH_OK                =  0,
    SE64_WH_ERR_ARG           = -1,
    SE64_WH_ERR_MEMORY        = -2,
    SE64_WH_ERR_NULL_SINGLETON = -3,
    SE64_WH_ERR_BAD_TYPE      = -4,
    SE64_WH_ERR_LOCKED        = -5,
    SE64_WH_ERR_NOT_FOUND     = -6,
    SE64_WH_ERR_CORRUPT       = -7,
    SE64_WH_ERR_PIN_MISMATCH  = -8
};

enum {
    SE64_WH_MAX_ACTORS_SCAN   = 1024u,
    SE64_WH_MAX_FORMMAP_CHAIN = 128u,
    SE64_WH_MAX_FORMMAP_CAP   = (1u << 24),
    SE64_WH_MAX_QUEST_NODES   = 256u
};

/* Decoded actor flags bitmask */
enum {
    SE64_WH_AFLAG_SNEAKING     = (1u << 0),
    SE64_WH_AFLAG_WEAPON_DRAWN = (1u << 1),
    SE64_WH_AFLAG_BLEEDING_OUT = (1u << 2),
    SE64_WH_AFLAG_ESSENTIAL    = (1u << 3),
    SE64_WH_AFLAG_SPRINTING    = (1u << 4),
    SE64_WH_AFLAG_GHOST        = (1u << 5),
    SE64_WH_AFLAG_AI_ENABLED   = (1u << 6)
};

typedef struct Se64WhPlayerPose64 {
    uint64_t player_va;
    uint32_t form_id;
    uint32_t form_flags;
    uint64_t base_form_va;
    float    pos[3];
    float    angle[3];
    uint64_t parent_cell_va;
    uint32_t cell_form_id;
    uint16_t cell_flags;
    uint8_t  cell_state;
    uint8_t  is_interior;
    uint32_t worldspace_form_id;
    int32_t  grid_x;
    int32_t  grid_y;
    uint8_t  has_grid;
    uint32_t actor_state1;
    uint32_t actor_state2;
    uint32_t bool_bits;
    uint32_t bool_flags2;
    uint32_t decoded_flags;
    uint64_t current_process_va;
} Se64WhPlayerPose64;

typedef struct Se64WhCalendar64 {
    uint64_t calendar_va;
    float    game_year;
    float    game_month;
    float    game_day;
    float    game_hour;
    float    days_passed;
    float    time_scale;
    uint32_t midnights_passed;
    float    raw_days_passed;
} Se64WhCalendar64;

typedef struct Se64WhActorSnap64 {
    uint64_t actor_va;
    uint32_t handle;
    uint32_t form_id;
    float    pos[3];
    float    angle[3];
    uint32_t cell_form_id;
    uint32_t actor_state1;
    uint32_t actor_state2;
    uint32_t decoded_flags;
    uint8_t  process_tier; /* 0 = high, 1 = middle-high */
} Se64WhActorSnap64;

typedef struct Se64WhQuestState64 {
    uint64_t quest_va;
    uint32_t form_id;
    uint16_t current_stage;
    uint16_t flags;
    uint8_t  is_running;
    uint8_t  is_completed;
    uint16_t total_stages;
    uint16_t done_stages;
    uint16_t total_objectives;
    uint16_t displayed_objectives;
} Se64WhQuestState64;

/* ==============================================================================================
 * 6. Safe Bounds-Checked Guest-Memory Primitives (se_load only; never poisons SeCpu.error)
 * ============================================================================================== */
static inline int se64_wh_try_load_raw64(SeCpu *c, uint64_t va, unsigned n, uint64_t *out) {
    if (!c || !out || c->error != SE_OK || !va || !n || n > 8u) return 0;
    if (va > UINT64_MAX - (uint64_t)n) return 0;
    uint64_t v = se_load(c, va, n);
    if (c->error != SE_OK) {
        c->error = SE_OK;
        return 0;
    }
    *out = v;
    return 1;
}

static inline int se64_wh_try_load_u8(SeCpu *c, uint64_t va, uint8_t *out) {
    uint64_t v = 0;
    if (!se64_wh_try_load_raw64(c, va, 1u, &v)) return 0;
    *out = (uint8_t)v;
    return 1;
}

static inline int se64_wh_try_load_u16(SeCpu *c, uint64_t va, uint16_t *out) {
    uint64_t v = 0;
    if (!se64_wh_try_load_raw64(c, va, 2u, &v)) return 0;
    *out = (uint16_t)v;
    return 1;
}

static inline int se64_wh_try_load_u32(SeCpu *c, uint64_t va, uint32_t *out) {
    uint64_t v = 0;
    if (!se64_wh_try_load_raw64(c, va, 4u, &v)) return 0;
    *out = (uint32_t)v;
    return 1;
}

static inline int se64_wh_try_load_u64(SeCpu *c, uint64_t va, uint64_t *out) {
    return se64_wh_try_load_raw64(c, va, 8u, out);
}

static inline int se64_wh_try_load_f32(SeCpu *c, uint64_t va, float *out) {
    uint32_t bits = 0;
    if (!se64_wh_try_load_u32(c, va, &bits)) return 0;
    memcpy(out, &bits, 4u);
    return 1;
}

static inline uint32_t se64_wh_decode_actor_flags64(
    uint32_t s1, uint32_t s2, uint32_t bool_bits, uint32_t bool_flags2
) {
    uint32_t f = 0;
    if (((s1 & SE64_WH_AS1_MOVE_MASK) & SE64_WH_AS1_SNEAKING) == SE64_WH_AS1_SNEAKING)
        f |= SE64_WH_AFLAG_SNEAKING;
    if ((s2 & SE64_WH_AS2_WEAPON_MASK) >= SE64_WH_AS2_WEAPON_DRAWN_MIN)
        f |= SE64_WH_AFLAG_WEAPON_DRAWN;
    uint32_t life = s1 & SE64_WH_AS1_LIFESTATE_MASK;
    if (life == SE64_WH_AS1_LIFESTATE_BLEEDOUT || life == SE64_WH_AS1_LIFESTATE_ESSENTIAL)
        f |= SE64_WH_AFLAG_BLEEDING_OUT;
    if ((bool_flags2 & SE64_WH_BOOLFLAGS2_ESSENTIAL) != 0u)
        f |= SE64_WH_AFLAG_ESSENTIAL;
    if ((bool_flags2 & SE64_WH_BOOLFLAGS2_SPRINTING) != 0u)
        f |= SE64_WH_AFLAG_SPRINTING;
    if ((s2 & SE64_WH_AS2_GHOST_BIT) != 0u)
        f |= SE64_WH_AFLAG_GHOST;
    if ((bool_bits & SE64_WH_BOOLBITS_AI_ENABLED) != 0u)
        f |= SE64_WH_AFLAG_AI_ENABLED;
    return f;
}

static inline uint32_t se64_wh_crc32_u32(uint32_t v) {
    /* Standard IEEE 802.3 CRC-32 polynomial 0xEDB88320, seed 0, no final XOR (matches 0x1419a3920). */
    uint32_t c = 0;
    for (unsigned i = 0; i < 4u; ++i) {
        c ^= (v >> (i * 8u)) & 0xffu;
        for (unsigned b = 0; b < 8u; ++b)
            c = (c >> 1) ^ ((c & 1u) ? UINT32_C(0xEDB88320) : 0u);
    }
    return c;
}

/* ==============================================================================================
 * 7. Self-Contained C11 SHA-256 Pin Verifier (Fail-Closed Against Guest Image Memory)
 * ============================================================================================== */
static inline uint32_t se64_wh_rotr32(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32u - n));
}

static inline void se64_wh_sha256_block(uint32_t st[8], const uint8_t blk[64]) {
    static const uint32_t K[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffa,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    uint32_t w[64];
    for (unsigned i = 0; i < 16u; ++i) {
        w[i] = ((uint32_t)blk[i * 4u] << 24) | ((uint32_t)blk[i * 4u + 1u] << 16) |
               ((uint32_t)blk[i * 4u + 2u] << 8) | (uint32_t)blk[i * 4u + 3u];
    }
    for (unsigned i = 16u; i < 64u; ++i) {
        uint32_t s0 = se64_wh_rotr32(w[i - 15u], 7u) ^ se64_wh_rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        uint32_t s1 = se64_wh_rotr32(w[i - 2u], 17u) ^ se64_wh_rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    uint32_t a = st[0], b = st[1], cc = st[2], d = st[3], e = st[4], f = st[5], g = st[6], h = st[7];
    for (unsigned i = 0; i < 64u; ++i) {
        uint32_t S1 = se64_wh_rotr32(e, 6u) ^ se64_wh_rotr32(e, 11u) ^ se64_wh_rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = se64_wh_rotr32(a, 2u) ^ se64_wh_rotr32(a, 13u) ^ se64_wh_rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    st[0] += a; st[1] += b; st[2] += cc; st[3] += d;
    st[4] += e; st[5] += f; st[6] += g; st[7] += h;
}

static inline int se64_wh_sha256_guest64(SeCpu *c, uint64_t va, uint32_t len, char hex_out[65]) {
    if (!c || c->error != SE_OK || !va || !hex_out) return SE64_WH_ERR_ARG;
    if (va > UINT64_MAX - (uint64_t)len) return SE64_WH_ERR_MEMORY;
    uint32_t st[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };
    uint8_t buf[64];
    unsigned pos = 0;
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t byte = 0;
        if (!se64_wh_try_load_u8(c, va + i, &byte)) return SE64_WH_ERR_MEMORY;
        buf[pos++] = byte;
        if (pos == 64u) {
            se64_wh_sha256_block(st, buf);
            pos = 0;
        }
    }
    buf[pos++] = 0x80u;
    if (pos > 56u) {
        while (pos < 64u) buf[pos++] = 0u;
        se64_wh_sha256_block(st, buf);
        pos = 0;
    }
    while (pos < 56u) buf[pos++] = 0u;
    uint64_t bitlen = (uint64_t)len * 8u;
    for (unsigned i = 0; i < 8u; ++i) buf[56u + i] = (uint8_t)(bitlen >> (56u - i * 8u));
    se64_wh_sha256_block(st, buf);
    static const char hx[] = "0123456789abcdef";
    for (unsigned i = 0; i < 8u; ++i) {
        for (unsigned j = 0; j < 8u; ++j)
            hex_out[i * 8u + j] = hx[(st[i] >> (28u - j * 4u)) & 0xfu];
    }
    hex_out[64] = '\0';
    return SE64_WH_OK;
}

static inline int se64_wh_verify_pin_table64(
    SeCpu *c, const Se64WhCodePin64 *pins, size_t count, size_t *failed_index_out
) {
    if (!c || c->error != SE_OK || (!pins && count > 0u)) return SE64_WH_ERR_ARG;
    for (size_t i = 0; i < count; ++i) {
        if (!pins[i].va || !pins[i].length || !pins[i].sha256_hex || strlen(pins[i].sha256_hex) != 64u) {
            if (failed_index_out) *failed_index_out = i;
            return SE64_WH_ERR_ARG;
        }
        char got[65];
        int rc = se64_wh_sha256_guest64(c, pins[i].va, pins[i].length, got);
        if (rc != SE64_WH_OK) {
            if (failed_index_out) *failed_index_out = i;
            return rc;
        }
        if (memcmp(got, pins[i].sha256_hex, 64u) != 0) {
            if (failed_index_out) *failed_index_out = i;
            return SE64_WH_ERR_PIN_MISMATCH;
        }
    }
    return SE64_WH_OK;
}

static inline int se64_wh_verify_pins64(SeCpu *c, size_t *failed_index_out) {
    return se64_wh_verify_pin_table64(c, SE64_WH_CODE_PINS64, SE64_WH_CODE_PIN_COUNT, failed_index_out);
}

/* ==============================================================================================
 * 8. Safe Guest-Memory World-Host State Readers
 * ============================================================================================== */

/* Read-only FormMap lookup (fails closed if writer holds BSReadWriteLock or table is corrupt). */
static inline int se64_wh_lookup_form64(SeCpu *c, uint32_t form_id, uint64_t *form_va_out) {
    if (!c || c->error != SE_OK || !form_va_out || !form_id) return SE64_WH_ERR_ARG;
    *form_va_out = 0;
    uint32_t writer_tid = 0, lock_bits = 0;
    if (!se64_wh_try_load_u32(c, SE64_WH_VA_FORM_MAP_LOCK, &writer_tid) ||
        !se64_wh_try_load_u32(c, SE64_WH_VA_FORM_MAP_LOCK + 4u, &lock_bits)) {
        return SE64_WH_ERR_MEMORY;
    }
    if (writer_tid != 0u || (lock_bits & UINT32_C(0xF0000000)) != 0u) {
        return SE64_WH_ERR_LOCKED;
    }
    uint64_t map_va = 0;
    if (!se64_wh_try_load_u64(c, SE64_WH_VA_FORM_MAP_PTR, &map_va)) return SE64_WH_ERR_MEMORY;
    if (!map_va) return SE64_WH_ERR_NULL_SINGLETON;

    uint32_t cap = 0;
    uint64_t sentinel = 0, entries = 0;
    if (!se64_wh_try_load_u32(c, map_va + SE64_WH_OFF_FORMMAP_CAP, &cap) ||
        !se64_wh_try_load_u64(c, map_va + SE64_WH_OFF_FORMMAP_SENTINEL, &sentinel) ||
        !se64_wh_try_load_u64(c, map_va + SE64_WH_OFF_FORMMAP_ENTRIES, &entries)) {
        return SE64_WH_ERR_MEMORY;
    }
    if (!cap || cap > SE64_WH_MAX_FORMMAP_CAP || (cap & (cap - 1u)) != 0u || !entries) {
        return SE64_WH_ERR_CORRUPT;
    }

    uint32_t h = se64_wh_crc32_u32(form_id);
    uint64_t idx = (uint64_t)(h & (cap - 1u));
    if (idx > (UINT64_MAX - entries) / SE64_WH_FORMMAP_ENTRY_STRIDE) return SE64_WH_ERR_CORRUPT;
    uint64_t cur = entries + idx * SE64_WH_FORMMAP_ENTRY_STRIDE;

    for (uint32_t step = 0; step < SE64_WH_MAX_FORMMAP_CHAIN; ++step) {
        uint32_t key = 0;
        uint64_t val = 0, nxt = 0;
        if (!se64_wh_try_load_u32(c, cur, &key) ||
            !se64_wh_try_load_u64(c, cur + 8u, &val) ||
            !se64_wh_try_load_u64(c, cur + 16u, &nxt)) {
            return SE64_WH_ERR_MEMORY;
        }
        if (!nxt) return SE64_WH_ERR_NOT_FOUND;
        if (key == form_id) {
            if (!val) return SE64_WH_ERR_NOT_FOUND;
            uint32_t check_id = 0;
            if (!se64_wh_try_load_u32(c, val + SE64_WH_OFF_FORM_ID, &check_id))
                return SE64_WH_ERR_MEMORY;
            if (check_id != form_id) return SE64_WH_ERR_CORRUPT;
            *form_va_out = val;
            return SE64_WH_OK;
        }
        if (nxt == sentinel) return SE64_WH_ERR_NOT_FOUND;
        cur = nxt;
    }
    return SE64_WH_ERR_CORRUPT;
}

/* Read-only TESObjectREFR::LookupByHandle equivalent via g_RefHandleTable (0x1420fda00). */
static inline int se64_wh_resolve_handle64(SeCpu *c, uint32_t handle, uint64_t *refr_va_out) {
    if (!c || c->error != SE_OK || !refr_va_out) return SE64_WH_ERR_ARG;
    *refr_va_out = 0;
    if (!handle) return SE64_WH_ERR_NOT_FOUND;

    uint32_t idx = handle & SE64_WH_HANDLE_INDEX_MASK;
    uint32_t gen = handle & SE64_WH_HANDLE_GEN_MASK;
    uint64_t slot = SE64_WH_VA_REF_HANDLE_TABLE + ((uint64_t)idx * SE64_WH_HANDLE_ENTRY_STRIDE);

    uint32_t flags = 0;
    uint64_t ref_obj = 0;
    if (!se64_wh_try_load_u32(c, slot, &flags) ||
        !se64_wh_try_load_u64(c, slot + 8u, &ref_obj)) {
        return SE64_WH_ERR_MEMORY;
    }
    if ((flags & SE64_WH_HANDLE_VALID_BIT) == 0u ||
        (flags & SE64_WH_HANDLE_GEN_MASK) != gen ||
        ref_obj < SE64_WH_OFF_REFR_HANDLE_REF_OBJ) {
        return SE64_WH_ERR_NOT_FOUND;
    }
    uint64_t refr = ref_obj - SE64_WH_OFF_REFR_HANDLE_REF_OBJ;
    uint32_t ref_bits = 0;
    if (!se64_wh_try_load_u32(c, refr + SE64_WH_OFF_REFR_HANDLE_COUNT, &ref_bits)) {
        return SE64_WH_ERR_MEMORY;
    }
    if ((ref_bits >> 11) != idx) return SE64_WH_ERR_NOT_FOUND;
    *refr_va_out = refr;
    return SE64_WH_OK;
}

/* Reader 1: Local / Anchor PlayerCharacter pose, cell, worldspace, exterior grid & actor state. */
static inline int se64_wh_read_player_pose64(SeCpu *c, Se64WhPlayerPose64 *out) {
    if (!out) return SE64_WH_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (!c || c->error != SE_OK) return SE64_WH_ERR_ARG;

    uint64_t player = 0;
    if (!se64_wh_try_load_u64(c, SE64_WH_VA_THE_PLAYER, &player)) return SE64_WH_ERR_MEMORY;
    if (!player) return SE64_WH_ERR_NULL_SINGLETON;

    uint8_t ftype = 0;
    if (!se64_wh_try_load_u8(c, player + SE64_WH_OFF_FORM_TYPE, &ftype)) return SE64_WH_ERR_MEMORY;
    if (ftype != SE64_WH_FORMTYPE_ACHR) return SE64_WH_ERR_BAD_TYPE;

    Se64WhPlayerPose64 tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.player_va = player;
    if (!se64_wh_try_load_u32(c, player + SE64_WH_OFF_FORM_ID, &tmp.form_id) ||
        !se64_wh_try_load_u32(c, player + SE64_WH_OFF_FORM_FLAGS, &tmp.form_flags) ||
        !se64_wh_try_load_u64(c, player + SE64_WH_OFF_REFR_BASE_FORM, &tmp.base_form_va) ||
        !se64_wh_try_load_f32(c, player + SE64_WH_OFF_REFR_ANGLE + 0u, &tmp.angle[0]) ||
        !se64_wh_try_load_f32(c, player + SE64_WH_OFF_REFR_ANGLE + 4u, &tmp.angle[1]) ||
        !se64_wh_try_load_f32(c, player + SE64_WH_OFF_REFR_ANGLE + 8u, &tmp.angle[2]) ||
        !se64_wh_try_load_f32(c, player + SE64_WH_OFF_REFR_POSITION + 0u, &tmp.pos[0]) ||
        !se64_wh_try_load_f32(c, player + SE64_WH_OFF_REFR_POSITION + 4u, &tmp.pos[1]) ||
        !se64_wh_try_load_f32(c, player + SE64_WH_OFF_REFR_POSITION + 8u, &tmp.pos[2]) ||
        !se64_wh_try_load_u64(c, player + SE64_WH_OFF_REFR_PARENT_CELL, &tmp.parent_cell_va) ||
        !se64_wh_try_load_u32(c, player + SE64_WH_OFF_ACTOR_STATE1, &tmp.actor_state1) ||
        !se64_wh_try_load_u32(c, player + SE64_WH_OFF_ACTOR_STATE2, &tmp.actor_state2) ||
        !se64_wh_try_load_u32(c, player + SE64_WH_OFF_ACTOR_BOOL_BITS, &tmp.bool_bits) ||
        !se64_wh_try_load_u64(c, player + SE64_WH_OFF_ACTOR_CURRENT_PROC, &tmp.current_process_va) ||
        !se64_wh_try_load_u32(c, player + SE64_WH_OFF_ACTOR_BOOL_FLAGS2, &tmp.bool_flags2)) {
        return SE64_WH_ERR_MEMORY;
    }
    tmp.decoded_flags = se64_wh_decode_actor_flags64(
        tmp.actor_state1, tmp.actor_state2, tmp.bool_bits, tmp.bool_flags2
    );

    if (tmp.parent_cell_va) {
        uint8_t ctype = 0;
        if (!se64_wh_try_load_u8(c, tmp.parent_cell_va + SE64_WH_OFF_FORM_TYPE, &ctype))
            return SE64_WH_ERR_MEMORY;
        if (ctype != SE64_WH_FORMTYPE_CELL) return SE64_WH_ERR_BAD_TYPE;
        if (!se64_wh_try_load_u32(c, tmp.parent_cell_va + SE64_WH_OFF_FORM_ID, &tmp.cell_form_id) ||
            !se64_wh_try_load_u16(c, tmp.parent_cell_va + SE64_WH_OFF_CELL_FLAGS, &tmp.cell_flags) ||
            !se64_wh_try_load_u8(c, tmp.parent_cell_va + SE64_WH_OFF_CELL_STATE, &tmp.cell_state)) {
            return SE64_WH_ERR_MEMORY;
        }
        tmp.is_interior = (tmp.cell_flags & SE64_WH_CELL_FLAG_INTERIOR) ? 1u : 0u;
        if (!tmp.is_interior) {
            uint64_t ws_va = 0, ext_va = 0;
            if (!se64_wh_try_load_u64(c, tmp.parent_cell_va + SE64_WH_OFF_CELL_WORLDSPACE, &ws_va) ||
                !se64_wh_try_load_u64(c, tmp.parent_cell_va + SE64_WH_OFF_CELL_DATA, &ext_va)) {
                return SE64_WH_ERR_MEMORY;
            }
            if (ws_va) {
                if (!se64_wh_try_load_u32(c, ws_va + SE64_WH_OFF_FORM_ID, &tmp.worldspace_form_id))
                    return SE64_WH_ERR_MEMORY;
            }
            if (ext_va) {
                uint32_t gx = 0, gy = 0;
                if (!se64_wh_try_load_u32(c, ext_va + SE64_WH_OFF_CELL_EXTDATA_X, &gx) ||
                    !se64_wh_try_load_u32(c, ext_va + SE64_WH_OFF_CELL_EXTDATA_Y, &gy)) {
                    return SE64_WH_ERR_MEMORY;
                }
                tmp.grid_x = (int32_t)gx;
                tmp.grid_y = (int32_t)gy;
                tmp.has_grid = 1u;
            }
        }
    }

    *out = tmp;
    return SE64_WH_OK;
}

/* Helper: read float value from a TESGlobal* pointer (verifying FormType == 0x09). */
static inline int se64_wh_read_global_f32(SeCpu *c, uint64_t glob_ptr_va, float *val_out) {
    uint64_t glob = 0;
    if (!se64_wh_try_load_u64(c, glob_ptr_va, &glob)) return SE64_WH_ERR_MEMORY;
    if (!glob) return SE64_WH_ERR_NULL_SINGLETON;
    uint8_t ftype = 0;
    if (!se64_wh_try_load_u8(c, glob + SE64_WH_OFF_FORM_TYPE, &ftype)) return SE64_WH_ERR_MEMORY;
    if (ftype != SE64_WH_FORMTYPE_GLOB) return SE64_WH_ERR_BAD_TYPE;
    if (!se64_wh_try_load_f32(c, glob + SE64_WH_OFF_GLOBAL_VALUE, val_out)) return SE64_WH_ERR_MEMORY;
    return SE64_WH_OK;
}

/* Reader 2: Calendar game time (Year, Month, Day, Hour, DaysPassed, TimeScale). */
static inline int se64_wh_read_calendar64(SeCpu *c, Se64WhCalendar64 *out) {
    if (!out) return SE64_WH_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (!c || c->error != SE_OK) return SE64_WH_ERR_ARG;

    uint64_t cal = 0;
    if (!se64_wh_try_load_u64(c, SE64_WH_VA_CALENDAR, &cal)) return SE64_WH_ERR_MEMORY;
    if (!cal) return SE64_WH_ERR_NULL_SINGLETON;

    Se64WhCalendar64 tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.calendar_va = cal;
    int rc;
    if ((rc = se64_wh_read_global_f32(c, cal + SE64_WH_OFF_CAL_GAME_YEAR, &tmp.game_year)) != SE64_WH_OK ||
        (rc = se64_wh_read_global_f32(c, cal + SE64_WH_OFF_CAL_GAME_MONTH, &tmp.game_month)) != SE64_WH_OK ||
        (rc = se64_wh_read_global_f32(c, cal + SE64_WH_OFF_CAL_GAME_DAY, &tmp.game_day)) != SE64_WH_OK ||
        (rc = se64_wh_read_global_f32(c, cal + SE64_WH_OFF_CAL_GAME_HOUR, &tmp.game_hour)) != SE64_WH_OK ||
        (rc = se64_wh_read_global_f32(c, cal + SE64_WH_OFF_CAL_DAYS_PASSED, &tmp.days_passed)) != SE64_WH_OK ||
        (rc = se64_wh_read_global_f32(c, cal + SE64_WH_OFF_CAL_TIME_SCALE, &tmp.time_scale)) != SE64_WH_OK) {
        return rc;
    }
    if (!se64_wh_try_load_u32(c, cal + SE64_WH_OFF_CAL_MIDNIGHTS_PASSED, &tmp.midnights_passed) ||
        !se64_wh_try_load_f32(c, cal + SE64_WH_OFF_CAL_RAW_DAYS_PASSED, &tmp.raw_days_passed)) {
        return SE64_WH_ERR_MEMORY;
    }
    *out = tmp;
    return SE64_WH_OK;
}

/* Reader 3: Active NPCs from ProcessLists high (and optionally middle-high) ActorHandle arrays. */
static inline int se64_wh_read_active_actors64(
    SeCpu *c, Se64WhActorSnap64 *out, uint32_t cap, uint32_t *count_out, int include_middle_high
) {
    if (!count_out) return SE64_WH_ERR_ARG;
    *count_out = 0;
    if (!c || c->error != SE_OK || (cap > 0u && !out)) return SE64_WH_ERR_ARG;

    uint64_t pl = 0;
    if (!se64_wh_try_load_u64(c, SE64_WH_VA_PROCESS_LISTS, &pl)) return SE64_WH_ERR_MEMORY;
    if (!pl) return SE64_WH_ERR_NULL_SINGLETON;

    const uint32_t tier_offs[2] = { SE64_WH_OFF_PL_HIGH_ACTORS, SE64_WH_OFF_PL_MID_HIGH_ACTORS };
    const unsigned ntiers = include_middle_high ? 2u : 1u;
    uint32_t written = 0;

    for (unsigned t = 0; t < ntiers && written < cap; ++t) {
        uint64_t arr_va = pl + tier_offs[t];
        uint64_t data_va = 0;
        uint32_t sz = 0;
        if (!se64_wh_try_load_u64(c, arr_va + SE64_WH_OFF_BSTARRAY_DATA, &data_va) ||
            !se64_wh_try_load_u32(c, arr_va + SE64_WH_OFF_BSTARRAY_SIZE, &sz)) {
            return SE64_WH_ERR_MEMORY;
        }
        if (sz == 0u) continue;
        if (!data_va) return SE64_WH_ERR_CORRUPT;
        uint32_t limit = sz < SE64_WH_MAX_ACTORS_SCAN ? sz : (uint32_t)SE64_WH_MAX_ACTORS_SCAN;
        if ((uint64_t)limit > (UINT64_MAX - data_va) / 4u) return SE64_WH_ERR_CORRUPT;

        for (uint32_t i = 0; i < limit && written < cap; ++i) {
            uint32_t handle = 0;
            if (!se64_wh_try_load_u32(c, data_va + (uint64_t)i * 4u, &handle))
                return SE64_WH_ERR_MEMORY;
            uint64_t actor_va = 0;
            int hrc = se64_wh_resolve_handle64(c, handle, &actor_va);
            if (hrc == SE64_WH_ERR_MEMORY) return SE64_WH_ERR_MEMORY;
            if (hrc != SE64_WH_OK || !actor_va) continue;

            uint8_t ftype = 0;
            if (!se64_wh_try_load_u8(c, actor_va + SE64_WH_OFF_FORM_TYPE, &ftype))
                return SE64_WH_ERR_MEMORY;
            if (ftype != SE64_WH_FORMTYPE_ACHR) continue;

            Se64WhActorSnap64 snap;
            memset(&snap, 0, sizeof(snap));
            snap.actor_va = actor_va;
            snap.handle = handle;
            snap.process_tier = (uint8_t)t;
            uint64_t cell_va = 0;
            uint32_t bb = 0, bf2 = 0;
            if (!se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_FORM_ID, &snap.form_id) ||
                !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_ANGLE + 0u, &snap.angle[0]) ||
                !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_ANGLE + 4u, &snap.angle[1]) ||
                !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_ANGLE + 8u, &snap.angle[2]) ||
                !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_POSITION + 0u, &snap.pos[0]) ||
                !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_POSITION + 4u, &snap.pos[1]) ||
                !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_POSITION + 8u, &snap.pos[2]) ||
                !se64_wh_try_load_u64(c, actor_va + SE64_WH_OFF_REFR_PARENT_CELL, &cell_va) ||
                !se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_ACTOR_STATE1, &snap.actor_state1) ||
                !se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_ACTOR_STATE2, &snap.actor_state2) ||
                !se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_ACTOR_BOOL_BITS, &bb) ||
                !se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_ACTOR_BOOL_FLAGS2, &bf2)) {
                return SE64_WH_ERR_MEMORY;
            }
            snap.decoded_flags = se64_wh_decode_actor_flags64(snap.actor_state1, snap.actor_state2, bb, bf2);
            if (cell_va) {
                uint8_t ctype = 0;
                if (se64_wh_try_load_u8(c, cell_va + SE64_WH_OFF_FORM_TYPE, &ctype) &&
                    ctype == SE64_WH_FORMTYPE_CELL) {
                    (void)se64_wh_try_load_u32(c, cell_va + SE64_WH_OFF_FORM_ID, &snap.cell_form_id);
                }
            }
            out[written++] = snap;
        }
    }
    *count_out = written;
    return SE64_WH_OK;
}

/* Lightweight active-actor snapshot for high-frequency per-frame SKSE consumers (CBPC/FSMP/MPF):
 * reads only (actor_va, form_id, pos[3]) — 5 se_loads/actor instead of 19. */
typedef struct Se64WhLightActor64 {
    uint64_t actor_va;
    uint32_t form_id;
    float    pos[3];
} Se64WhLightActor64;

static inline int se64_wh_read_active_actors_light64(
    SeCpu *c, Se64WhLightActor64 *out, uint32_t cap, uint32_t *count_out
) {
    if (!count_out) return SE64_WH_ERR_ARG;
    *count_out = 0u;
    if (!c || c->error != SE_OK || (cap > 0u && !out)) return SE64_WH_ERR_ARG;

    uint64_t pl = 0u;
    if (!se64_wh_try_load_u64(c, SE64_WH_VA_PROCESS_LISTS, &pl)) return SE64_WH_ERR_MEMORY;
    if (!pl) return SE64_WH_ERR_NULL_SINGLETON;

    uint64_t arr_va = pl + SE64_WH_OFF_PL_HIGH_ACTORS;
    uint64_t data_va = 0u;
    uint32_t sz = 0u;
    if (!se64_wh_try_load_u64(c, arr_va + SE64_WH_OFF_BSTARRAY_DATA, &data_va) ||
        !se64_wh_try_load_u32(c, arr_va + SE64_WH_OFF_BSTARRAY_SIZE, &sz)) {
        return SE64_WH_ERR_MEMORY;
    }
    if (sz == 0u) return SE64_WH_OK;
    if (!data_va) return SE64_WH_ERR_CORRUPT;
    uint32_t limit = sz < SE64_WH_MAX_ACTORS_SCAN ? sz : (uint32_t)SE64_WH_MAX_ACTORS_SCAN;
    if ((uint64_t)limit > (UINT64_MAX - data_va) / 4u) return SE64_WH_ERR_CORRUPT;

    uint32_t written = 0u;
    for (uint32_t i = 0u; i < limit && written < cap; ++i) {
        uint32_t handle = 0u;
        if (!se64_wh_try_load_u32(c, data_va + (uint64_t)i * 4u, &handle))
            return SE64_WH_ERR_MEMORY;
        uint64_t actor_va = 0u;
        int hrc = se64_wh_resolve_handle64(c, handle, &actor_va);
        if (hrc == SE64_WH_ERR_MEMORY) return SE64_WH_ERR_MEMORY;
        if (hrc != SE64_WH_OK || !actor_va) continue;

        uint8_t ftype = 0u;
        if (!se64_wh_try_load_u8(c, actor_va + SE64_WH_OFF_FORM_TYPE, &ftype))
            return SE64_WH_ERR_MEMORY;
        if (ftype != SE64_WH_FORMTYPE_ACHR) continue;

        Se64WhLightActor64 snap;
        snap.actor_va = actor_va;
        snap.form_id = 0u;
        snap.pos[0] = snap.pos[1] = snap.pos[2] = 0.0f;
        if (!se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_FORM_ID, &snap.form_id) ||
            !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_POSITION + 0u, &snap.pos[0]) ||
            !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_POSITION + 4u, &snap.pos[1]) ||
            !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_POSITION + 8u, &snap.pos[2])) {
            return SE64_WH_ERR_MEMORY;
        }
        out[written++] = snap;
    }
    *count_out = written;
    return SE64_WH_OK;
}

/* Reader 4: Quest stage, flags & bounded stage/objective counts by FormID. */
static inline int se64_wh_read_quest_stage64(SeCpu *c, uint32_t quest_form_id, Se64WhQuestState64 *out) {
    if (!out) return SE64_WH_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (!c || c->error != SE_OK || !quest_form_id) return SE64_WH_ERR_ARG;

    uint64_t qva = 0;
    int rc = se64_wh_lookup_form64(c, quest_form_id, &qva);
    if (rc != SE64_WH_OK) return rc;

    uint8_t ftype = 0;
    if (!se64_wh_try_load_u8(c, qva + SE64_WH_OFF_FORM_TYPE, &ftype)) return SE64_WH_ERR_MEMORY;
    if (ftype != SE64_WH_FORMTYPE_QUST) return SE64_WH_ERR_BAD_TYPE;

    Se64WhQuestState64 tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.quest_va = qva;
    tmp.form_id = quest_form_id;
    if (!se64_wh_try_load_u16(c, qva + SE64_WH_OFF_QUEST_CURRENT_STAGE, &tmp.current_stage) ||
        !se64_wh_try_load_u16(c, qva + SE64_WH_OFF_QUEST_FLAGS, &tmp.flags)) {
        return SE64_WH_ERR_MEMORY;
    }
    tmp.is_completed = (tmp.flags & SE64_WH_QUEST_FLAG_COMPLETED) ? 1u : 0u;
    tmp.is_running = ((tmp.flags & SE64_WH_QUEST_FLAG_ENABLED) && !(tmp.flags & SE64_WH_QUEST_FLAG_STOP_WAIT)) ? 1u : 0u;

    /* Walk bounded BSSimpleList<TESQuestStage*> at +0xe8 (matches qsnap.py + 0x1403c9e40) */
    uint64_t seen[SE64_WH_MAX_QUEST_NODES];
    uint32_t nseen = 0;
    uint64_t node = qva + SE64_WH_OFF_QUEST_STAGES;
    for (uint32_t step = 0; step < SE64_WH_MAX_QUEST_NODES && node; ++step) {
        for (uint32_t k = 0; k < nseen; ++k) {
            if (seen[k] == node) return SE64_WH_ERR_CORRUPT;
        }
        seen[nseen++] = node;
        uint64_t item = 0, nxt = 0;
        if (!se64_wh_try_load_u64(c, node, &item) ||
            !se64_wh_try_load_u64(c, node + 8u, &nxt)) {
            return SE64_WH_ERR_MEMORY;
        }
        if (!item && !nxt) break;
        if (item) {
            uint8_t sflags = 0;
            if (!se64_wh_try_load_u8(c, item + 2u, &sflags)) return SE64_WH_ERR_MEMORY;
            tmp.total_stages++;
            if (sflags & 1u) tmp.done_stages++;
        }
        node = nxt;
    }

    /* Walk bounded BSSimpleList<BGSQuestObjective*> at +0xf8 (matches 0x1403c9010 + 0x140a48582) */
    nseen = 0;
    node = qva + SE64_WH_OFF_QUEST_OBJECTIVES;
    for (uint32_t step = 0; step < SE64_WH_MAX_QUEST_NODES && node; ++step) {
        for (uint32_t k = 0; k < nseen; ++k) {
            if (seen[k] == node) return SE64_WH_ERR_CORRUPT;
        }
        seen[nseen++] = node;
        uint64_t obj = 0, nxt = 0;
        if (!se64_wh_try_load_u64(c, node, &obj) ||
            !se64_wh_try_load_u64(c, node + 8u, &nxt)) {
            return SE64_WH_ERR_MEMORY;
        }
        if (!obj && !nxt) break;
        if (obj) {
            uint8_t ostate = 0;
            if (!se64_wh_try_load_u8(c, obj + SE64_WH_OFF_QUESTOBJ_STATE, &ostate))
                return SE64_WH_ERR_MEMORY;
            tmp.total_objectives++;
            /* Exact predicate from Quest.IsObjectiveDisplayed (0x140a48582..0x140a48594):
             * ((ostate - 1) & 0xf9) == 0 && ostate != 7  -> states 1, 3, 5 */
            if ((((uint8_t)(ostate - 1u)) & 0xf9u) == 0u && ostate != 7u)
                tmp.displayed_objectives++;
        }
        node = nxt;
    }

    *out = tmp;
    return SE64_WH_OK;
}

#ifdef __cplusplus
}
#endif
#endif /* SE64_COOP_WORLDHOST_OFFSETS64_H */
