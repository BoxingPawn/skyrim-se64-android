/* SE64-SKSE64 Verified GOG 1.6.1179.0 Offsets, Fail-Closed SHA-256 Pins & Synthetic Thunk Band
 * Target binary: Skyrim Special Edition GOG 1.6.1179.0 (AMD64 PE32+, ImageBase 0x140000000).
 *
 * ZERO private PE bytes or GPL code embedded.
 * ZERO __attribute__((weak)) on undefined symbols (Gate G3 compliant).
 * ZERO _Thread_local / __thread (Gate G2 compliant).
 * Never modifies runtime.h.
 */
#ifndef SE64_SKSE_OFFSETS64_H
#define SE64_SKSE_OFFSETS64_H

#include "../coop_engine_hooks64.h"
#include "../coop/coop_dialogue_hooks64.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ==============================================================================================
 * 1. Synthetic SKSE64 Thunk Range (Dispatched by child_dispatch / dispatch_impl)
 * ============================================================================================== */
/* Note: [0x700a000000, 0x7011000000) is the D3D11 32K overflow thunk bank; use 0x7020000000+. */
#define SE64_SKSE_THUNK_BASE             UINT64_C(0x0000007020000000)
#define SE64_SKSE_THUNK_END              UINT64_C(0x0000007020100000)

#define SE64_SKSE_THUNK_PAPYRUS_DISPATCH UINT64_C(0x0000007020000010)
#define SE64_SKSE_THUNK_GFX_FN_CALL      UINT64_C(0x0000007020000020)
#define SE64_SKSE_THUNK_GFX_FN_DTOR      UINT64_C(0x0000007020000030)
#define SE64_SKSE_THUNK_COOP_MSGBOX_CB   UINT64_C(0x0000007020000060)

#define SE64_SKSE_THUNK_MENU_CREATE_BASE UINT64_C(0x0000007020001000)
#define SE64_SKSE_THUNK_MENU_CREATE_STEP UINT64_C(0x10)
#define SE64_SKSE_MAX_MENU_SLOTS         128u
#define SE64_SKSE_THUNK_MENU_CREATE_END  \
    (SE64_SKSE_THUNK_MENU_CREATE_BASE + (uint64_t)SE64_SKSE_MAX_MENU_SLOTS * SE64_SKSE_THUNK_MENU_CREATE_STEP)

#define SE64_SKSE_IS_THUNK(va) \
    ((va) >= SE64_SKSE_THUNK_BASE && (va) < SE64_SKSE_THUNK_END)

#define SE64_SKSE_SENTINEL_RIP           UINT64_C(0x00000070200F0001)

/* ==============================================================================================
 * 2. Verified GOG 1.6.1179.0 Global Singletons & Static Tables (ImageBase 0x140000000)
 * ============================================================================================== */
#define SE64_SKSE_VA_MEMORY_MANAGER          UINT64_C(0x1435f23c0) /* MemoryManager singleton object */
#define SE64_SKSE_VA_OBJECT_HANDLE_POLICY    UINT64_C(0x14332b120) /* IObjectHandlePolicy** */
#define SE64_SKSE_VA_EMPTY_FIXED_STRING_DATA UINT64_C(0x14332b378) /* Empty BSFixedString StringData* */
#define SE64_SKSE_VA_SKYRIM_VM               UINT64_C(0x1420fce70) /* SkyrimVM* singleton; IVirtualMachine* at +0x200 */
#define SE64_SKSE_VA_UI                      UINT64_C(0x1420f7e00) /* UI* singleton */
#define SE64_SKSE_VA_UI_MESSAGE_QUEUE        UINT64_C(0x1420f9d50) /* UIMessageQueue* singleton */
#define SE64_SKSE_VA_INTERFACE_STRINGS       UINT64_C(0x1420f9d58) /* InterfaceStrings* singleton */
#define SE64_SKSE_VA_SCALEFORM_MANAGER       UINT64_C(0x1435f23a8) /* BSScaleformManager* singleton */
#define SE64_SKSE_VA_CONSOLE_LOG             UINT64_C(0x1431392e0) /* ConsoleLog* singleton */
#define SE64_SKSE_VA_CONSOLE_SELECTED_REF    UINT64_C(0x1431ae194) /* uint32_t handle */
#define SE64_SKSE_VA_CONTROL_MAP             UINT64_C(0x1430fee10) /* ControlMap* singleton */
#define SE64_SKSE_VA_USER_EVENTS             UINT64_C(0x14315e040) /* UserEvents* singleton */
#define SE64_SKSE_VA_TES_DATA_HANDLER        UINT64_C(0x1420f7720) /* TESDataHandler* singleton */
#define SE64_SKSE_VA_PLAYER_CAMERA           UINT64_C(0x1430febf8) /* PlayerCamera* singleton (GOG 1.6.1179.0) */
#define SE64_SKSE_VA_MENU_TOPIC_MANAGER      UINT64_C(0x143138b78) /* MenuTopicManager* singleton (GOG 1.6.1179.0) */
#define SE64_SKSE_VA_PLAYERCAM_FORCE_1ST     UINT64_C(0x1408e5330) /* void(PlayerCamera*) */
#define SE64_SKSE_VA_PLAYERCAM_FORCE_3RD     UINT64_C(0x1408e5490) /* void(PlayerCamera*) */
#define SE64_SKSE_VTBL_PLAYER_CAMERA         UINT64_C(0x1418f0628)
#define SE64_SKSE_VTBL_MENU_TOPIC_MANAGER    UINT64_C(0x141885420)
#define SE64_SKSE_VTBL_TESOBJECTARMA         UINT64_C(0x14179d7c8)
#define SE64_SKSE_OFF_PCAM_CUR_STATE         UINT64_C(0x0028)      /* BSTSmartPointer<TESCameraState> */
#define SE64_SKSE_OFF_PCAM_STATES            UINT64_C(0x00b8)      /* TESCameraState* cameraStates[13] (0=1st, 9=3rd) */
#define SE64_SKSE_OFF_PCAM_WORLD_FOV         UINT64_C(0x013c)      /* float worldFOV */
#define SE64_SKSE_OFF_PCAM_1ST_FOV           UINT64_C(0x0140)      /* float firstPersonFOV */
#define SE64_SKSE_OFF_PCAM_POS               UINT64_C(0x0144)      /* float pos[3] */
#define SE64_SKSE_OFF_TPS_SHOULDER_EXP       UINT64_C(0x005c)      /* NiPoint3 posOffsetExpected */
#define SE64_SKSE_OFF_TPS_SHOULDER_ACT       UINT64_C(0x0068)      /* NiPoint3 posOffsetActual */
#define SE64_SKSE_OFF_TPS_FREE_ROT           UINT64_C(0x00d4)      /* NiPoint2 freeRotation */
#define SE64_SKSE_OFF_TPS_FREE_ROT_EN        UINT64_C(0x00e0)      /* uint8_t freeRotationEnabled */
#define SE64_SKSE_OFF_MTM_SPEAKER            UINT64_C(0x0068)      /* ObjectRefHandle speaker */
#define SE64_SKSE_OFF_MTM_LAST_SPEAKER       UINT64_C(0x006c)      /* ObjectRefHandle lastSpeaker */
#define SE64_SKSE_OFF_ACTOR_BOOLBITS         UINT64_C(0x00cc)      /* uint32_t bit3 (0x8) = headTracking */
#define SE64_SKSE_OFF_DH_FORMA_ARMA          UINT64_C(0x09a0)      /* TESDataHandler::formArrays[102] (kARMA) */
#define SE64_SKSE_OFF_ARMA_BIPED_MASK        UINT64_C(0x0038)      /* uint32_t BGSBipedObjectForm::bipedModelFlags */
#define SE64_SKSE_OFF_ARMA_MOD2              UINT64_C(0x0058)      /* BSFixedString 3rd-person Male */
#define SE64_SKSE_OFF_ARMA_MOD3              UINT64_C(0x0090)      /* BSFixedString 3rd-person Female */
#define SE64_SKSE_OFF_ARMA_MOD4              UINT64_C(0x00c8)      /* BSFixedString 1st-person Male */
#define SE64_SKSE_OFF_ARMA_MOD5              UINT64_C(0x0100)      /* BSFixedString 1st-person Female */

/* ==============================================================================================
 * 3. Verified GOG 1.6.1179.0 Functions & VTables (ImageBase 0x140000000)
 * ============================================================================================== */
#define SE64_SKSE_VA_MEMORY_ALLOCATE         UINT64_C(0x140cc5b80) /* void*(MemoryManager*, size_t, u32, bool) */
#define SE64_SKSE_VA_MEMORY_FREE             UINT64_C(0x14153b7ec) /* void(void* ptr, size_t sz) */

#define SE64_SKSE_VA_BSFIXEDSTRING_CTOR      UINT64_C(0x140cedff0) /* BSFixedString*(BSFixedString*, const char*) */
#define SE64_SKSE_VA_BSFIXEDSTRING_COPYCTOR  UINT64_C(0x140cee0a0)
#define SE64_SKSE_VA_BSFIXEDSTRING_DTOR      UINT64_C(0x140cee160)
#define SE64_SKSE_VA_BSFIXEDSTRING_ASSIGN    UINT64_C(0x140cee240)
#define SE64_SKSE_VA_GET_EMPTY_FIXED_STRING  UINT64_C(0x140179710)

#define SE64_SKSE_VA_VM_GET_OBJ_TYPE         UINT64_C(0x141445ed0) /* bool(IVM*, u32 formType, ObjectTypeInfo**) */
#define SE64_SKSE_VA_VM_GET_OBJ_TYPE_BY_NAME UINT64_C(0x1414514d0) /* bool(IVM*, BSFixedString*, ObjectTypeInfo**) */
#define SE64_SKSE_VA_VM_CREATE_ARRAY         UINT64_C(0x141446f90) /* bool(IVM*, TypeInfo*, u32 len, ArrayData**) */
#define SE64_SKSE_VA_VM_CREATE_ARRAY_INNER   UINT64_C(0x141452700)
#define SE64_SKSE_VA_VM_REGISTER_FUNCTION    UINT64_C(0x141447080) /* bool(IVM*, IFunction*) */
#define SE64_SKSE_VA_VM_SEND_EVENT           UINT64_C(0x141448890) /* void(IVM*, u64 handle, BSFixedString* ev, IFunctionArgs*) */
#define SE64_SKSE_VA_VM_GET_HANDLE_POLICY    UINT64_C(0x141449c80)

#define SE64_SKSE_VA_NF_BASE_VTABLE          UINT64_C(0x141a9edc8)
#define SE64_SKSE_VA_NF_BASE_CTOR            UINT64_C(0x14143f180)
#define SE64_SKSE_VA_NF_BASE_CALL            UINT64_C(0x14143eca0)
#define SE64_SKSE_VA_NF_DERIVED_DTOR         UINT64_C(0x1409e75f0)
#define SE64_SKSE_VA_NF_DERIVED_HAS_STUB     UINT64_C(0x1409e7990)

#define SE64_SKSE_VA_STACK_GET_PAGE          UINT64_C(0x141433880)
#define SE64_SKSE_VA_STACK_GET_VAR           UINT64_C(0x1414338f0)
#define SE64_SKSE_VA_VAR_GET_STRING          UINT64_C(0x141425690)
#define SE64_SKSE_VA_VAR_GET_OBJECT          UINT64_C(0x141425810)
#define SE64_SKSE_VA_VAR_DESTROY             UINT64_C(0x141426a90)
#define SE64_SKSE_VA_VAR_ASSIGN              UINT64_C(0x141426b90)
#define SE64_SKSE_VA_BSSCRAPARRAY_RESIZE     UINT64_C(0x1409bf830)
#define SE64_SKSE_VA_ARRAYDATA_CTOR          UINT64_C(0x141431320)
#define SE64_SKSE_VA_SCRIPTOBJ_RESOLVE       UINT64_C(0x1414232e0)
#define SE64_SKSE_VA_SCRIPTOBJ_INCREF        UINT64_C(0x141423f40)
#define SE64_SKSE_VA_SCRIPTOBJ_VALID_HANDLE  UINT64_C(0x141423ff0)

#define SE64_SKSE_VA_DATAHANDLER_LOOKUP_MOD  UINT64_C(0x1401b7fb0)
#define SE64_SKSE_VA_DATAHANDLER_ADD_FORM    UINT64_C(0x1401b12f0)
#define SE64_SKSE_VA_TESFILE_COMBINE_ID      UINT64_C(0x1401c8ba0)
#define SE64_SKSE_VA_TESFORM_LOOKUP_BY_ID    UINT64_C(0x1401dffd0)
#define SE64_SKSE_VA_TESFORM_GET_GOLD_VALUE  UINT64_C(0x1401edcd0)
#define SE64_SKSE_VA_TESFORM_AS_KEYWORD      UINT64_C(0x1401d31c0)
#define SE64_SKSE_VA_TESFORM_GET_WEIGHT      UINT64_C(0x1401edf20)
#define SE64_SKSE_VA_TESFORM_GET_NAME        UINT64_C(0x1401e2bd0)
#define SE64_SKSE_VA_FORMLIST_ADD_FORM       UINT64_C(0x140319c50)
#define SE64_SKSE_VA_FORMLIST_REVERT         UINT64_C(0x140319b70)
#define SE64_SKSE_VA_FORMLIST_GET_AT         UINT64_C(0x1403199e0)
#define SE64_SKSE_VA_LOOKUP_REFR_BY_HANDLE   UINT64_C(0x140179420)

#define SE64_SKSE_VA_UIMSGQUEUE_ADDMESSAGE   UINT64_C(0x1401af090)
#define SE64_SKSE_VA_UI_IS_MENU_OPEN         UINT64_C(0x140fa52b0)
#define SE64_SKSE_VA_SCALEFORM_LOAD_MOVIE    UINT64_C(0x140fb1c10)

#define SE64_SKSE_VA_GFX_GET_MEMBER          UINT64_C(0x140fad400)
#define SE64_SKSE_VA_GFX_HAS_MEMBER          UINT64_C(0x140fad8b0)
#define SE64_SKSE_VA_GFX_INVOKE              UINT64_C(0x140fadb20)
#define SE64_SKSE_VA_GFX_OBJ_ADDREF          UINT64_C(0x140fae1f0)
#define SE64_SKSE_VA_GFX_OBJ_RELEASE         UINT64_C(0x140fae250)
#define SE64_SKSE_VA_GFX_SET_MEMBER          UINT64_C(0x140fafd10)

#define SE64_SKSE_VA_CONSOLE_EXEC_CMD        UINT64_C(0x1408f5fd0)
#define SE64_SKSE_VA_CONSOLELOG_PRINT        UINT64_C(0x1408fb420)

#define SE64_SKSE_VA_FACEGEN_SET_EXPR_OVR    UINT64_C(0x14041d680)
#define SE64_SKSE_VA_FACEGEN_APPLY_OVR       UINT64_C(0x14041d470)
#define SE64_SKSE_VA_FACEGEN_RESET_KF        UINT64_C(0x14041c490)
#define SE64_SKSE_VA_PAP_ACTOR_SET_EXPR_OVR  UINT64_C(0x1409ebba0)
#define SE64_SKSE_VA_KEYFRAME_SET_VALUE      UINT64_C(0x140429620)
#define SE64_SKSE_VA_CONTROLMAP_CTOR         UINT64_C(0x140cd6140)
#define SE64_SKSE_VA_GAMESETTING_SINGLETON   UINT64_C(0x140144280)
#define SE64_SKSE_VA_GAMESETTING_GET         UINT64_C(0x140367120)
#define SE64_SKSE_VA_SETTING_GET_TYPE        UINT64_C(0x140dfec10)
#define SE64_SKSE_VA_BGSATTACKDATA_CTOR      UINT64_C(0x140442a20)
#define SE64_SKSE_VA_BGSATTACKDATAMAP_CTOR   UINT64_C(0x140442d00)
#define SE64_SKSE_VA_BGSATTACKDATAMAP_INS    UINT64_C(0x140443a80)
#define SE64_SKSE_VA_ACTOR_GET_INVCHANGES    UINT64_C(0x140225800)
#define SE64_SKSE_VA_INVCHANGES_GET_ARMOR    UINT64_C(0x140233e30)
#define SE64_SKSE_VA_MT_HAS_MAGIC_EFFECT     UINT64_C(0x1405c5000)
#define SE64_SKSE_VA_AE_GET_BASE_OBJECT      UINT64_C(0x1405ae9e0)
#define SE64_SKSE_VA_ACTORVALUE_GET_NAME     UINT64_C(0x14043bda0)
/* Phase 5: SKEE64 / RaceMenu, CBPC (NiObjectNET / NiAVObject / NiExtraData / TESNPC) */
#define SE64_SKSE_VA_TESNPC_GET_SEX          UINT64_C(0x1403a8f30)
#define SE64_SKSE_VA_NIAVOBJ_UPDATE_WORLD    UINT64_C(0x140d28f60)
#define SE64_SKSE_VA_NIAVOBJ_UPDATE_DOWNWARD UINT64_C(0x140d1db90)
#define SE64_SKSE_VA_NIAVOBJ_GETBYNAME       UINT64_C(0x140d1daa0)
#define SE64_SKSE_VA_VT_NIFLOAT_EXTRADATA    UINT64_C(0x1419b32f0)
#define SE64_SKSE_VA_VT_NIINT_EXTRADATA      UINT64_C(0x1419b38b8)
#define SE64_SKSE_VA_VT_NIBOOL_EXTRADATA     UINT64_C(0x1419b2ce8)
#define SE64_SKSE_VA_VT_NISTR_EXTRADATA      UINT64_C(0x1419af7b8)
#define SE64_SKSE_VA_VT_NISTRS_EXTRADATA     UINT64_C(0x1419ae250)

/* ==============================================================================================
 * 4. Verified Struct Layouts & Offsets (GOG 1.6.1179.0)
 * ============================================================================================== */
#define SE64_SKSE_OFF_SKYRIMVM_IVM           0x0200u /* IVirtualMachine* inside SkyrimVM (verified GOG 1.6.1179.0) */
#define SE64_SKSE_OFF_IVM_OBJ_TYPE_MAP       0x0158u /* BSTHashMap objectTypeMap inside IVirtualMachine */
#define SE64_SKSE_OFF_VM_OBJ_LOCK            0x00c0u
#define SE64_SKSE_OFF_IVM_VT_REG_FUNCTION    0x00c0u /* IVirtualMachine::RegisterFunction slot */

/* NativeFunction (0x58 bytes; NativeFunctionBase_ctor 0x14143f180 + DerivedNF 0x1409e5eed) */
#define SE64_SKSE_SIZE_NATIVE_FUNCTION       0x58u
#define SE64_SKSE_OFF_NF_VTABLE              0x00u
#define SE64_SKSE_OFF_NF_REFCOUNT            0x08u
#define SE64_SKSE_OFF_NF_NAME                0x10u /* BSFixedString */
#define SE64_SKSE_OFF_NF_CLASS_NAME          0x18u /* BSFixedString */
#define SE64_SKSE_OFF_NF_STATE_NAME          0x20u /* BSFixedString */
#define SE64_SKSE_OFF_NF_RET_TYPE            0x28u /* uint64_t TypeInfo */
#define SE64_SKSE_OFF_NF_PARAMS_DATA         0x30u /* ParameterInfo::Entry* (stride 16B: name@+0, type@+8) */
#define SE64_SKSE_OFF_NF_PARAMS_COUNT        0x38u /* uint16_t paramCount */
#define SE64_SKSE_OFF_NF_PARAMS_CAP          0x3au /* uint16_t */
#define SE64_SKSE_OFF_NF_IS_STATIC           0x40u /* uint8_t */
#define SE64_SKSE_OFF_NF_IS_LATENT           0x41u /* uint8_t */
#define SE64_SKSE_OFF_NF_IS_ASYNC            0x42u /* uint8_t */
#define SE64_SKSE_OFF_NF_CALLBACK            0x50u /* uint64_t fn ptr or synthetic id (!= 0 for HasStub) */

/* Papyrus Variable (16 bytes) & ArrayData */
#define SE64_SKSE_SIZE_VARIABLE              0x10u
#define SE64_SKSE_OFF_VAR_TYPE               0x00u /* uint64_t TypeInfo */
#define SE64_SKSE_OFF_VAR_DATA               0x08u /* uint64_t union: i32 / f32 / BSFixedString / ScriptObject* / ArrayData* */
#define SE64_SKSE_OFF_ARR_REFCOUNT           0x00u /* int32_t */
#define SE64_SKSE_OFF_ARR_ELEM_TYPE          0x08u /* uint64_t TypeInfo */
#define SE64_SKSE_OFF_ARR_LEN                0x10u /* uint32_t */
#define SE64_SKSE_OFF_ARR_DATA               0x20u /* Variable data[len] */

/* BSScript::Object (+0x20 vmHandle, +0x28 lock/ref) & StackFrame (+0x10 fn, +0x18 self, +0x20 ip) */
#define SE64_SKSE_OFF_SCRIPTOBJ_HANDLE       0x20u /* uint64_t */
#define SE64_SKSE_OFF_STACK_PARENT           0x00u /* Stack* on first arg *frame */
#define SE64_SKSE_OFF_STACK_TOP_FRAME        0x60u
#define SE64_SKSE_OFF_FRAME_PARAMS           0x38u /* Optional inline vars depending on page resolution via 0x1414338f0 */

/* IObjectHandlePolicy vtable offsets */
#define SE64_SKSE_VT_OHP_HANDLE_IS_TYPE      0x08u
#define SE64_SKSE_VT_OHP_IS_AVAILABLE        0x10u
#define SE64_SKSE_VT_OHP_GET_HANDLE_FOR_OBJ  0x20u
#define SE64_SKSE_VT_OHP_RESOLVE             0x40u

/* UI::menuMap & IMenu & GFxMovieView & GFxValue (24 bytes) */
#define SE64_SKSE_OFF_UI_MENUSTACK           0x110u
#define SE64_SKSE_OFF_UI_MENUMAP             0x128u
#define SE64_SKSE_OFF_HASHMAP_CAP            0x0cu /* uint32_t capacity */
#define SE64_SKSE_OFF_HASHMAP_SENTINEL       0x18u /* uint64_t sentinel */
#define SE64_SKSE_OFF_HASHMAP_ENTRIES        0x28u /* entry* (stride 0x20: key@0, instance@8, createFn@16, next@24) */
#define SE64_SKSE_STRIDE_MENUMAP_ENTRY       0x20u
#define SE64_SKSE_OFF_IMENU_MOVIE            0x10u /* GFxMovieView* */
#define SE64_SKSE_OFF_IMENU_FLAGS            0x1cu /* uint32_t flags (bit 0x40 = open/visible?) */
#define SE64_SKSE_IMENU_OPEN_FLAG            UINT32_C(0x00000040)

/* GFxMovieView vtable slots */
#define SE64_SKSE_VT_GFX_IS_AVAILABLE        0x50u
#define SE64_SKSE_VT_GFX_CREATE_OBJECT       0x68u
#define SE64_SKSE_VT_GFX_CREATE_ARRAY        0x70u
#define SE64_SKSE_VT_GFX_CREATE_FUNCTION     0x78u
#define SE64_SKSE_VT_GFX_SET_VARIABLE        0x80u
#define SE64_SKSE_VT_GFX_GET_VARIABLE        0x88u
#define SE64_SKSE_VT_GFX_INVOKE              0xb8u

/* GFxValue (24 bytes) */
#define SE64_SKSE_SIZE_GFXVALUE              0x18u
#define SE64_SKSE_OFF_GFXV_OBJ_IFACE         0x00u /* ObjectInterface* */
#define SE64_SKSE_OFF_GFXV_TYPE              0x08u /* uint32_t type */
#define SE64_SKSE_OFF_GFXV_VALUE             0x10u /* union: double / bool / const char* / void* */
#define SE64_SKSE_GFXV_VT_UNDEFINED          0u
#define SE64_SKSE_GFXV_VT_NULL               1u
#define SE64_SKSE_GFXV_VT_BOOLEAN            2u
#define SE64_SKSE_GFXV_VT_NUMBER             3u
#define SE64_SKSE_GFXV_VT_STRING             4u
#define SE64_SKSE_GFXV_VT_OBJECT             6u
#define SE64_SKSE_GFXV_VT_ARRAY              7u
#define SE64_SKSE_GFXV_VT_DISPLAYOBJECT      8u
#define SE64_SKSE_GFXV_VT_MANAGED_BIT        0x40u

/* GFxFunctionHandler::Params (on Call(handler, Params* p)) */
#define SE64_SKSE_OFF_GFXP_RETVAL            0x00u /* GFxValue* pRetVal */
#define SE64_SKSE_OFF_GFXP_MOVIE             0x08u /* GFxMovie* pMovie */
#define SE64_SKSE_OFF_GFXP_THIS              0x10u /* GFxValue* pThis */
#define SE64_SKSE_OFF_GFXP_ARGS_THIS_UNK     0x18u /* GFxValue* pArgsWithThisRef */
#define SE64_SKSE_OFF_GFXP_ARGS              0x20u /* GFxValue* pArgs */
#define SE64_SKSE_OFF_GFXP_ARG_COUNT         0x28u /* uint32_t argCount */
#define SE64_SKSE_OFF_GFXP_USER_DATA         0x30u /* void* pUserData */

/* TESDataHandler formArrays & modList, BGSListForm, BGSKeywordForm */
#define SE64_SKSE_OFF_DATAHANDLER_FORM_ARRAYS 0x0010u /* BSTArray<TESForm*>[138], stride 0x18 */
#define SE64_SKSE_DATAHANDLER_NUM_FORM_ARRAYS 138u
#define SE64_SKSE_OFF_DATAHANDLER_MODLIST    0x0d60u /* { TESFile* item; Node* next; } */
#define SE64_SKSE_OFF_TESFILE_NAME           0x0058u /* char name[260] */
#define SE64_SKSE_OFF_TESFILE_FLAGS          0x0438u /* bit 9 (0x200) = light/ESL */
#define SE64_SKSE_OFF_TESFILE_COMPILE_IDX    0x0478u /* uint8_t */
#define SE64_SKSE_OFF_TESFILE_SMALL_IDX      0x047au /* uint16_t */

#define SE64_SKSE_OFF_FORMLIST_FORMS         0x0020u /* BSTArray<TESForm*>: +0x00 data, +0x10 size */
#define SE64_SKSE_OFF_FORMLIST_SCRIPT_ADDED  0x0038u /* BSTArray<uint32_t>* */
#define SE64_SKSE_OFF_KWFORM_KEYWORDS        0x0008u /* BGSKeyword** */
#define SE64_SKSE_OFF_KWFORM_NUM_KEYWORDS    0x0010u /* uint32_t */
#define SE64_SKSE_OFF_BGSKEYWORD_EDITORID    0x0028u /* BSFixedString */

/* ControlMap & UserEventMapping */
#define SE64_SKSE_OFF_CONTROLMAP_CONTEXTS    0x0060u /* BSTArray<UserEventMapping>[18] or InputContext* */
#define SE64_SKSE_CONTROLMAP_NUM_CONTEXTS    18u

/* Actor / BSFaceGenAnimationData */
#define SE64_SKSE_VT_ACTOR_GET_FACEGEN       0x0318u /* Actor::GetFaceGenAnimationData */
#define SE64_SKSE_OFF_FACEGEN_EXPR1          0x0020u /* KeyframeMultiple (values@+0x10, count@+0x18) */
#define SE64_SKSE_OFF_FACEGEN_DIAL_MOD       0x0040u
#define SE64_SKSE_OFF_FACEGEN_DIAL_PHON      0x0060u
#define SE64_SKSE_OFF_FACEGEN_PHONEME1       0x00a0u
#define SE64_SKSE_OFF_FACEGEN_PHONEME2       0x00c0u
#define SE64_SKSE_OFF_FACEGEN_MODIFIER1      0x0100u
#define SE64_SKSE_OFF_FACEGEN_MODIFIER2      0x0120u
#define SE64_SKSE_OFF_FACEGEN_CUSTOM_MOD1    0x0160u
#define SE64_SKSE_OFF_FACEGEN_DIRTY0         0x0215u /* uint8_t */
#define SE64_SKSE_OFF_FACEGEN_DIRTY1         0x0217u /* uint8_t */
#define SE64_SKSE_OFF_FACEGEN_EXPR_OVR_FLAG  0x021eu /* uint8_t override lock */
#define SE64_SKSE_OFF_KF_VALUES              0x0010u /* float* */
#define SE64_SKSE_OFF_KF_COUNT               0x0018u /* uint32_t */
#define SE64_SKSE_OFF_KF_DIRTY               0x001cu /* uint8_t */

/* Phase 4: GameSetting, TESRace, BGSAttackDataMap, Weapon, Armor, MagicEffect, Actor, NiAVObject */
#define SE64_SKSE_OFF_SETTING_DATA           0x0008u /* union: f32 / i32 / u8 / char* */
#define SE64_SKSE_OFF_SETTING_NAME           0x0010u /* const char* */
#define SE64_SKSE_OFF_RACE_ATTACKDATAMAP     0x0090u /* BGSAttackDataMap* */
#define SE64_SKSE_OFF_RACE_BEH_GRAPH_0       0x0098u /* TESModel[2] (male@+0x98, female@+0xc0) */
#define SE64_SKSE_STRIDE_RACE_BEH_GRAPH      0x0028u
#define SE64_SKSE_OFF_TESMODEL_PATH          0x0008u /* BSFixedString */
#define SE64_SKSE_SIZE_ATTACKDATAMAP         0x0048u
#define SE64_SKSE_OFF_ADM_MAP                0x0018u /* BSTHashMap<BSFixedString, NiPointer<BGSAttackData>> */
#define SE64_SKSE_SIZE_ATTACKDATA            0x0050u
#define SE64_SKSE_OFF_AD_REFCOUNT            0x0008u
#define SE64_SKSE_OFF_AD_EVENT               0x0010u /* BSFixedString */
#define SE64_SKSE_OFF_AD_DAMAGE_MULT         0x0018u /* float */
#define SE64_SKSE_OFF_AD_ATTACK_CHANCE       0x001cu /* float */
#define SE64_SKSE_OFF_AD_ATTACK_SPELL        0x0020u /* SpellItem* */
#define SE64_SKSE_OFF_AD_FLAGS               0x0028u /* u32 bitflags */
#define SE64_SKSE_OFF_AD_ATTACK_ANGLE        0x002cu /* float */
#define SE64_SKSE_OFF_AD_STRIKE_ANGLE        0x0030u /* float */
#define SE64_SKSE_OFF_AD_STAGGER             0x0034u /* float */
#define SE64_SKSE_OFF_AD_ATTACK_TYPE         0x0038u /* BGSKeyword* */
#define SE64_SKSE_OFF_AD_KNOCKDOWN           0x0040u /* float */
#define SE64_SKSE_OFF_AD_RECOVERY_TIME       0x0044u /* float */
#define SE64_SKSE_OFF_AD_STAMINA_MULT        0x0048u /* float */
#define SE64_SKSE_OFF_WEAP_DAMAGE            0x0100u /* uint16_t */
#define SE64_SKSE_OFF_WEAP_SPEED             0x0184u /* float */
#define SE64_SKSE_OFF_WEAP_REACH             0x0188u /* float */
#define SE64_SKSE_OFF_WEAP_ANIMTYPE          0x019du /* uint8_t */
#define SE64_SKSE_OFF_ARMO_SLOTS             0x01e0u /* uint32_t */
#define SE64_SKSE_OFF_ARMO_TYPE              0x01e4u /* uint32_t (0=Light,1=Heavy,2=Clothing) */
#define SE64_SKSE_OFF_ARMO_RATING            0x0200u /* uint32_t (rating * 100) */
#define SE64_SKSE_OFF_MGEF_FLAGS             0x0068u /* uint32_t */
#define SE64_SKSE_OFF_MGEF_SKILL             0x0078u /* int32_t */
#define SE64_SKSE_OFF_MGEF_RESIST            0x007cu /* int32_t */
#define SE64_SKSE_OFF_MGEF_MINSKILL          0x00a8u /* int32_t */
#define SE64_SKSE_OFF_MGEF_AREA              0x00acu /* int32_t */
#define SE64_SKSE_OFF_MGEF_ARCHETYPE         0x00c0u /* uint32_t */
#define SE64_SKSE_OFF_MGEF_PROJECTILE        0x00c8u /* BGSProjectile* */
#define SE64_SKSE_OFF_MGEF_CASTING           0x00d8u /* uint32_t */
#define SE64_SKSE_OFF_MGEF_DELIVERY          0x00dcu /* uint32_t */
#define SE64_SKSE_OFF_PROJ_TYPES             0x0080u /* uint16_t */
#define SE64_SKSE_OFF_COLORFORM_RGB          0x0030u /* uint32_t */
#define SE64_SKSE_OFF_ACTOR_MAGICTARGET      0x00a0u /* MagicTarget subobject */
#define SE64_SKSE_VT_MT_GET_ACTIVE_LIST      0x0038u /* BSSimpleList<ActiveEffect*>*(MagicTarget*) */
#define SE64_SKSE_OFF_ACTOR_PROCESS          0x00f8u /* AIProcess* */
#define SE64_SKSE_OFF_AIPROC_EQUIP_L         0x00f0u /* TESForm* */
#define SE64_SKSE_OFF_AIPROC_EQUIP_R         0x00f8u /* TESForm* */
#define SE64_SKSE_OFF_AE_EFFECT              0x0048u /* Effect* (EffectSetting* at +0x10) */
#define SE64_SKSE_OFF_AE_MAGNITUDE           0x0078u /* float */
#define SE64_SKSE_OFF_AE_FLAGS               0x007cu /* uint32_t (0x200 = inactive) */
#define SE64_SKSE_VT_REFR_GET3D              0x0380u /* NiAVObject*(TESObjectREFR*) */
#define SE64_SKSE_VT_NIAVOBJ_GETBYNAME       0x0150u /* NiAVObject*(NiAVObject*, BSFixedString*) */
#define SE64_SKSE_VT_NIAVOBJ_UPDATE_DOWNWARD 0x0160u /* void(NiAVObject*, NiUpdateData*) */
#define SE64_SKSE_VT_NIAVOBJ_UPDATE_WORLD    0x0180u /* void(NiAVObject*, NiUpdateData*) */
#define SE64_SKSE_OFF_NIOBJNET_NAME          0x0010u /* BSFixedString */
#define SE64_SKSE_OFF_NIOBJNET_EXTRA_DATA    0x0020u /* NiExtraData** */
#define SE64_SKSE_OFF_NIOBJNET_EXTRA_SIZE    0x0028u /* uint16_t */
#define SE64_SKSE_OFF_NIAVOBJ_PARENT         0x0030u /* NiNode* */
#define SE64_SKSE_OFF_NIAVOBJ_LOCAL_ROT      0x0048u /* float[9] (row-major 3x3) */
#define SE64_SKSE_OFF_NIAVOBJ_LOCAL_TRANS    0x006cu /* float[3] */
#define SE64_SKSE_OFF_NIAVOBJ_SCALE          0x0078u /* float (local.scale @ +0x48+0x30) */
#define SE64_SKSE_OFF_NIAVOBJ_WORLD_ROT      0x007cu /* float[9] */
#define SE64_SKSE_OFF_NIAVOBJ_WORLD_TRANS    0x00a0u /* float[3] */
#define SE64_SKSE_OFF_NIAVOBJ_WORLD_SCALE    0x00acu /* float */
#define SE64_SKSE_OFF_NIAVOBJ_FLAGS          0x00f4u /* uint32_t (bit 0 = hidden) */
#define SE64_SKSE_OFF_NIEXTRA_NAME           0x0010u /* BSFixedString */
#define SE64_SKSE_OFF_NIEXTRA_VAL            0x0018u /* f32 | i32 | u8 | char* | u32 count */
#define SE64_SKSE_OFF_NIEXTRA_STRS_DATA      0x0020u /* char** */
#define SE64_SKSE_OFF_REFR_BASE_OBJ          0x0040u /* TESForm* */
#define SE64_SKSE_OFF_TESNPC_FLAGS           0x0038u /* uint32_t (bit 0 = female) */

/* Wave 6: TESNPC Factions/Race/Weight, TESObjectARMA, Actor::IsInFaction, AnimationFileManager, ActorValueOwner */
#define SE64_SKSE_FORMTYPE_ARMA              0x0066u /* TESObjectARMA */
#define SE64_SKSE_OFF_TESNPC_FACTIONS_DATA   0x0070u /* FACTION_RANK* (TESActorBaseData+0x40; stride 0x10 {TESFaction* @0, int8 rank @8}) */
#define SE64_SKSE_OFF_TESNPC_FACTIONS_SIZE   0x0080u /* uint32_t */
#define SE64_SKSE_OFF_TESNPC_RACE            0x0158u /* TESRace* (verified Papyrus_ActorBase_GetRace 0x140a270a0) */
#define SE64_SKSE_OFF_TESNPC_WEIGHT          0x01fcu /* float (verified Cmd_SetNPCWeight 0x140373f9a) */
#define SE64_SKSE_VT_ACTOR_IS_IN_FACTION     0x07c8u /* uint8_t(Actor*, TESFaction*) -> 0x14068d610 */

#define SE64_SKSE_VA_ACTOR_GET_AV            UINT64_C(0x1406b4460)
#define SE64_SKSE_VA_ACTOR_GET_BASE_AV       UINT64_C(0x1406b46a0)
#define SE64_SKSE_VA_ACTOR_IS_IN_FACTION     UINT64_C(0x14068d610)
#define SE64_SKSE_VA_TESBDATA_IS_IN_FACTION  UINT64_C(0x1401d8670)
#define SE64_SKSE_VA_PAPYRUS_ACTORBASE_RACE  UINT64_C(0x140a270a0)
#define SE64_SKSE_VA_ANIMFILEMGR_LOAD        UINT64_C(0x140bcd650)
#define SE64_SKSE_VA_ANIMFILEMGR_QUEUE       UINT64_C(0x140bcd7f0)
#define SE64_SKSE_VA_CMD_SET_NPC_WEIGHT      UINT64_C(0x140373eb0)
#define SE64_SKSE_VA_ACTOR_DO_RESET_3D       UINT64_C(0x140729140)

/* ==============================================================================================
 * 5. Fail-Closed 83 SHA-256 Code Range Pins against GOG 1.6.1179.0 SkyrimSE.exe
 * ============================================================================================== */
static const Se64WhCodePin64 SE64_SKSE_CODE_PINS64[] = {
    { UINT64_C(0x140cc5b80), 32u, "25fd3f12bf54653bee0888f2a886d1276d6c984daef5089c4708e8be0e7e1a66", "MemoryManager_Allocate" },
    { UINT64_C(0x140cedff0), 32u, "5ea51d2af098d436822ad467ae6b0698b7d55d45babaef8eada0d0e31fdda1b1", "BSFixedString_ctor" },
    { UINT64_C(0x140cee0a0), 32u, "1abe59d77924e5d27ac8559e1b347069017cc8dff8b7e06f7c2aeef0a212be1f", "BSFixedString_copyctor" },
    { UINT64_C(0x140cee160), 32u, "5188c61c3ddc16a736ad2e93c42d731622a053f59b725300bb65ecc61ac477b6", "BSFixedString_dtor" },
    { UINT64_C(0x140cee240), 32u, "3a627e5cc11855868042cc52b68d3dc344420450a4abec415c544a5284651e0a", "BSFixedString_assign" },
    { UINT64_C(0x140179710), 16u, "b2379fb82a169c252374d6aa58f5257c659b3f34e7e312fa80d3dbe9276fd669", "GetEmptyBSFixedString" },
    { UINT64_C(0x141445ed0), 32u, "a84fc62fe199bb8b482f491155ec6d15955bdb9cdc1d0e8d0d0778c8e0ce3cc1", "PapyrusVM_GetScriptObjectType" },
    { UINT64_C(0x1414514d0), 32u, "e13e3038d7b2b08229f48997f7a5d89f6fcca6ab37d60bb06b265d87d862ae44", "PapyrusVM_GetScriptObjTypeByName" },
    { UINT64_C(0x141446f90), 32u, "48e8ff42a381c43b70edede938c15d8adc146a533686d420257a609ca1793272", "PapyrusVM_CreateArray" },
    { UINT64_C(0x141452700), 32u, "1083ab5d4a8c1c8603ff059f69ac6aba6c4d22811412acecdddc1134877a6e25", "PapyrusVM_CreateArray_inner" },
    { UINT64_C(0x141447080), 32u, "7345f2fb340166a0131d794fc05c6b960239993ccac80126a3a2c4da0a10abf8", "PapyrusVM_RegisterFunction" },
    { UINT64_C(0x141448890), 32u, "44e919fa8c246591cc165b53ee1a6c4ecd94fccd1d7b3f3a688a185ded8b0b30", "PapyrusVM_SendEvent" },
    { UINT64_C(0x141449c80), 32u, "0729767521d28215b3ba038a896ea9c8e3aca80fb31b14d0a27d6653ead012fe", "PapyrusVM_GetObjectHandlePolicy" },
    { UINT64_C(0x14143f180), 32u, "8467c2bb192c9ab0e703f0039b304b8320bc4748f59dd2a91a10a4e4100d326c", "NativeFunctionBase_ctor" },
    { UINT64_C(0x14143eca0), 32u, "bca85b1c555beeaa11f25ed30105d51e494c031936463fae1d3d43d79e901f2a", "NativeFunctionBase_Call" },
    { UINT64_C(0x141433880), 32u, "b6001a97cdf1c21ff5ffe073a8b84e0c7de3381708e9653a57db3aa2cb09adbb", "Stack_GetPageForFrame" },
    { UINT64_C(0x1414338f0), 32u, "f0545becd47951f51309eb63f18c2ee76159b01a80dc84e74f6346c88063ef13", "Stack_GetStackFrameVariable" },
    { UINT64_C(0x141425690), 32u, "af7ed9a2b3359f5797a3e345a30ce3e4d6f39938b1e195e7f033c8aa4c6f1afb", "Variable_GetString" },
    { UINT64_C(0x141425810), 32u, "965ae18938f99a2ce2e2493e28c9b2a6311455b32051d09f355efdd63b34a22b", "Variable_GetObject" },
    { UINT64_C(0x141426b90), 32u, "4fdf72fa95541769655b2ca563ce3da9f17203dd55fbd3982514c3516c404782", "Variable_Assign" },
    { UINT64_C(0x141426a90), 32u, "cc190214ec619df64657fb6ef3fafa51d34a914c6eefd08c220b0cf4bb3514b2", "Variable_Destroy" },
    { UINT64_C(0x1414232e0), 32u, "ab5c7bd91e58a565172237ada82a6fcbc89fbd8d0abfbc5e48d5be9ae0fb8eb0", "ScriptObject_Resolve" },
    { UINT64_C(0x141423f40), 32u, "20cb49c74ffe1f54ca68750ca932c10eb4f86fb98b3515878a4424119f459393", "ScriptObject_IncRef" },
    { UINT64_C(0x141423ff0), 32u, "fe3d44e61517229884138610ee7348e24a9501206237d9eb7446892c4ced2791", "ScriptObject_HasValidHandle" },
    { UINT64_C(0x141431320), 32u, "a59ec98527f57968ba029171b08d9c2dedc6d33eebf0f6d382cbf164b9d9165d", "ArrayData_ctor" },
    { UINT64_C(0x1409bf830), 32u, "af608c953de8ec63bcfec2bb99d0f1dcaf168a89dfb882b66c05af1127edb2f8", "BSScrapArray_Variable_resize" },
    { UINT64_C(0x1401b7fb0), 32u, "35f3024bf3ee8bb732e99150f1d9e6ee16d5913bdbe5acc32a450922ff55d513", "TESDataHandler_LookupModByName" },
    { UINT64_C(0x1401c8ba0), 32u, "6249d65f93f02c61c8dca8bbffa62070ba6277ec6153eb23dbc3afe021f48b76", "TESFile_CombineID" },
    { UINT64_C(0x1401dffd0), 32u, "684e28a6d7a9d869e77d69d1f1b4cbb0ee013455fe28a268f89870df3cfacda3", "TESForm_LookupByID" },
    { UINT64_C(0x140179420), 32u, "2b8db7dc38f30891053869903a882d70b00692401ad89f3ec6af14546d559e86", "LookupREFRByHandle" },
    { UINT64_C(0x1401af090), 32u, "476eaa274bfe078f6a323671b7ba31a47bc2399ae345e8fc0ef5c6b948a6d90a", "UIMessageQueue_AddMessage" },
    { UINT64_C(0x140fb1c10), 32u, "2e019f0c35c2bc3080f69315a69eeca83830e7eef1592917eb82e7467127b8cc", "BSScaleformManager_LoadMovie" },
    { UINT64_C(0x140fad400), 32u, "7bc213aecf30bbf557976d24651a5a1550eddf5d7fefc808fc37eb76f00d49e2", "GFxValue_ObjIface_GetMember" },
    { UINT64_C(0x140fafd10), 32u, "01bb137f3affae17502d5dd4fa4af4e35c890b779c10a7e1284ccfa1b96c4d69", "GFxValue_ObjIface_SetMember" },
    { UINT64_C(0x140fadb20), 32u, "4cd8f73c543ce95bcef3156b046e6bfbbf54a18f509a0e031a9dd79c33a6d620", "GFxValue_ObjIface_Invoke" },
    { UINT64_C(0x140fad8b0), 32u, "bf6542467056b47a008130f9718218371cfaf9f51d8c67ca2424a39934f4298a", "GFxValue_ObjIface_HasMember" },
    { UINT64_C(0x140fae1f0), 32u, "7db3148225f62c5d45aceff8d911a1fec9a97985551e5b385e288973bcb57a5c", "GFxValue_ObjIface_ObjectAddRef" },
    { UINT64_C(0x140fae250), 32u, "4e0e50d8e6b153e6761d30da94f249f6c5bbf0707a09463297feebe107ba5fd8", "GFxValue_ObjIface_ObjectRelease" },
    { UINT64_C(0x1408f5fd0), 32u, "c4eb17b3f230602b0fa7e42b66f955e87030e19d2d933bef26f2c55524be3865", "Console_ExecuteCommand" },
    { UINT64_C(0x1408fb420), 32u, "8e87d9902e4d8d602a0cb2f8bb2487ab7cd7be657cb447162640d0d438153a1b", "ConsoleLog_Print" },
    { UINT64_C(0x14041d680), 32u, "20e074a998deb44384158e4d6e6ac3cebc54e8f793eb87f0c21229ee840318ec", "BSFaceGenAnimData_SetExprOverride" },
    { UINT64_C(0x14041d470), 32u, "70499cebc134bafb2c42bf3ffef596c303f0d730e5bbc90ac31f2eca252f6477", "BSFaceGen_ApplyOverride" },
    { UINT64_C(0x14041c490), 32u, "08d2ada1b21a78219ed766e4a0e0cf9f0ced969ab94f33f03d2c6d603b3c17ba", "BSFaceGen_ResetKF" },
    { UINT64_C(0x140429620), 32u, "076811abd24439666abfbd94f427d364a887e140ecd7e3aa1da2d326e575ee8a", "Keyframe_SetValue" },
    { UINT64_C(0x1409ebba0), 32u, "58a53835d597d3668e718ab122c5ca8674ae117475accfb4388417c590f00b5f", "Papyrus_Actor_SetExprOverride" },
    { UINT64_C(0x140cd6140), 32u, "0fb6306d7169b86a89e312539445199ab447bffd98521ebc69c05322e74c9a15", "ControlMap_ctor" },
    { UINT64_C(0x140fa52b0), 32u, "b42cd15cfeddb0167b354ebefc23d7690f2410c6a6d39101dbacbbc9b4f64f3a", "UI_IsMenuOpen" },
    /* Phase 3b: FormList, Keyword, Name/Weight/Gold & DataHandler (8 new unique pins = 55 total) */
    { UINT64_C(0x140319c50), 64u, "ae7af679bd9d5d4de1a1c99602c2bec02190219f63f56b2d7ebedc693ba8fbcb", "BGSListForm_AddForm" },
    { UINT64_C(0x140319b70), 64u, "26b13f25ba875be2ad972e10cac1ebd3d06e5e02f2ac7f548d085684bc8f3daa", "BGSListForm_Revert" },
    { UINT64_C(0x1403199e0), 48u, "949e5b7945bb1a232ff52a2de92bf7e60c4cdb89576f800b4b93f0543dcdd831", "BGSListForm_GetAt" },
    { UINT64_C(0x1401edcd0), 48u, "185cd3bee2cbe8252b2e5d1f3c0b405d8f478579da99a9dbecf9b47ce27804be", "TESForm_GetGoldValue" },
    { UINT64_C(0x1401d31c0), 48u, "6bfc4449b7765a937a2f9323c5e5affbd0f018c7175da8f4f1f5d4ec45bc514a", "TESForm_AsKeywordForm" },
    { UINT64_C(0x1401b12f0), 64u, "c025fda1b309cc4c0f0b55931be18e4e28a11475e63aa705af62c1bf42f10343", "TESDataHandler_AddForm" },
    { UINT64_C(0x1401edf20), 64u, "245e7087ae6fdbbce7efa93d36dc0436680f59fc3bea1e187a600a9897b08655", "TESForm_GetWeight" },
    { UINT64_C(0x1401e2bd0), 64u, "9a1afb591135ac51c99de29d4f27b9ec3af7e07272a26a6a0cfe60988706bf12", "TESForm_GetName" },
    /* Phase 4: GameSetting, BGSAttackDataMap/BGSAttackData, Inventory/ArmorSlot, MagicTarget, ActorValue (11 new pins = 66 total) */
    { UINT64_C(0x140144280), 48u, "addea72ad178c6e4d9ea5f370ff3ac3a314c62a045794acf5f0d07b5493d9130", "GameSettingCollection_GetSingleton" },
    { UINT64_C(0x140367120), 48u, "6e85f5059681644aeb9fcd0d3c81097ea43ff23168873dbc4b617a762e8a70ee", "GameSettingCollection_GetSetting" },
    { UINT64_C(0x140dfec10), 48u, "276da140fe799e37360a2d18f4f5de1d1c477d2d611ad8e7a44ddac5d851650a", "Setting_GetType" },
    { UINT64_C(0x140442a20), 48u, "37ef026bb197c9f91d90ee715ab487f1618b45239eacfd0b86db8653d567215f", "BGSAttackData_ctor" },
    { UINT64_C(0x140442d00), 48u, "d80b39107c41d060a28108ee228b9dcc4eef868d43b50e74153d4acca6f8d475", "BGSAttackDataMap_ctor" },
    { UINT64_C(0x140443a80), 48u, "46206a0d2c990e40815f0187721149f22b1cad604ceeb533d7bda8e2791c4a2d", "BGSAttackDataMap_insert" },
    { UINT64_C(0x140225800), 48u, "c9244fcd4b4df697c1e3bf2410e79a4e212ab7e008878ab35f86f9b65af20054", "Actor_GetInventoryChanges" },
    { UINT64_C(0x140233e30), 48u, "881204be82601820802fa702a87e52fc959739e05fe64811d50f025a1a6f5c7e", "InventoryChanges_GetArmorInSlot" },
    { UINT64_C(0x1405c5000), 48u, "4b484b9a07d12eb9c2824a8d12ed83cdf844ea0ae74b97c4e2ad4c25c1e61871", "MagicTarget_HasMagicEffect" },
    { UINT64_C(0x1405ae9e0), 16u, "b40dc9124a04c088969e5dbb5cab277d2e8869863082652aadbcc63fa11f1198", "ActiveEffect_GetBaseObject" },
    { UINT64_C(0x14043bda0), 32u, "b2908bd1893ef62f59b73f8ea033391dd73a4d3685b1be96806cd89281122831", "ActorValue_GetName" },
    /* Phase 5: TESNPC_GetSex + NiAVObject / NiExtraData (9 new pins = 75 total) */
    { UINT64_C(0x1403a8f30), 16u, "9d79004e9b9e0f8799436c2213a0a3d7272a19fa2791626d2ee2eaa8b4a352b9", "TESNPC_GetSex" },
    { UINT64_C(0x140d28f60), 48u, "13e96a3441d6713df946ca5a61e8a8b3b7419342badaf646490c71e7d51cfd7f", "NiAVObject_UpdateWorldData" },
    { UINT64_C(0x140d1db90), 48u, "742d7b09c532509ccacba95e2c534599ee6799302306ad4fe735bcc1c5946c34", "NiAVObject_UpdateDownwardPass" },
    { UINT64_C(0x140d1daa0), 16u, "9a2efb5ea29f2937bb202da163012b005839a259f2692fc1d23a388a33d1012e", "NiAVObject_GetObjectByName" },
    { UINT64_C(0x140d4de10), 16u, "789d994bb1327c7723cab7d0e2688c18b53f044dea492165f70b8a95eb9e32c6", "NiFloatExtraData_IsEqual" },
    { UINT64_C(0x140d4f060), 16u, "e6dacc7aa8862eba4f874aee5a4eaa896f97059765acc4bacfde055966d740d6", "NiIntegerExtraData_IsEqual" },
    { UINT64_C(0x140d4cde0), 16u, "e93c849ac8ff8c7819e9665d0c32701c4419bd61c825dced32cce15543f51c6d", "NiBooleanExtraData_IsEqual" },
    { UINT64_C(0x140d341b0), 16u, "eb6b3150dceee6ba536094cdc87ac40216f1c2378d6994adee77ba232ff8bab4", "NiStringExtraData_IsEqual" },
    { UINT64_C(0x140d2b930), 32u, "2585ff82009a02f465da786d66294794d4f0453e4ab8727cf2ad16cf9d0e4916", "NiStringsExtraData_IsEqual" },
    /* Wave 6: OAR / AnimQueue / MPF / ActorValue / Race / Faction / Weight (8 new pins = 83 total) */
    { UINT64_C(0x1406b4460), 48u, "d7b90d7002bd594c53114afce47d0683c68c57653970ef5d7e2b5fc5b96f9a07", "Actor_GetActorValue" },
    { UINT64_C(0x1406b46a0), 48u, "8c0b30f94e66d6de25abb15a446e8d65be9665578b5cf82eee9262ce60804afb", "Actor_GetBaseActorValue" },
    { UINT64_C(0x14068d610), 48u, "6a5ecc8d32fddad56f13fee34393c22dc5add0d4de7170aa7ea7ae3918a467a8", "Actor_IsInFaction" },
    { UINT64_C(0x1401d8670), 48u, "9b1b08d50fac2e1727dc73463340cf3a6db441a5c5c822b09e7fa9eaef344fbe", "TESActorBaseData_IsInFaction" },
    { UINT64_C(0x140a270a0), 16u, "f0268909258b28be68a42e3f2594e0cab94419719b8b56d7c8698c069a745a4d", "Papyrus_ActorBase_GetRace" },
    { UINT64_C(0x140bcd650), 48u, "90d2666475d53e4905544db8b0e624f8f3d69f198aad692074799752869c6992", "AnimationFileManager_Load" },
    { UINT64_C(0x140bcd7f0), 48u, "3b960659baa499ce0edd659f157f999e701bd5085b9f560c7d861683e42e7f36", "AnimationFileManager_Queue" },
    { UINT64_C(0x140373eb0), 48u, "861aad927d6981441f2f691c03db5e962215719ed5a7025ae605881b83c874e8", "Cmd_SetNPCWeight" },
};

#define SE64_SKSE_CODE_PIN_COUNT (sizeof(SE64_SKSE_CODE_PINS64) / sizeof(SE64_SKSE_CODE_PINS64[0]))

static inline int se64_skse_verify_pins64(SeCpu *c, size_t *failed_index_out) {
    return se64_wh_verify_pin_table64(
        c, SE64_SKSE_CODE_PINS64, SE64_SKSE_CODE_PIN_COUNT, failed_index_out
    );
}

/* ==============================================================================================
 * 6. Safe Guest String & Buffer Readers / Writers (Fail-Closed on SeCpu Error)
 * ============================================================================================== */
static inline int se64_skse_read_cstr64(SeCpu *c, uint64_t va, char *out, size_t out_sz) {
    if (!out || out_sz == 0u) return -1;
    out[0] = '\0';
    if (!c || c->error != SE_OK || !va) return -1;
    size_t i = 0u;
    while (i + 1u < out_sz) {
        uint8_t ch = 0u;
        if (!se64_wh_try_load_u8(c, va + (uint64_t)i, &ch)) {
            out[0] = '\0';
            return -1;
        }
        out[i] = (char)ch;
        if (ch == 0u) return (int)i;
        ++i;
    }
    out[out_sz - 1u] = '\0';
    return (int)(out_sz - 1u);
}

static inline int se64_skse_write_bytes64(SeCpu *c, uint64_t va, const void *src, size_t len) {
    if (!c || c->error != SE_OK || !va) return 0;
    if (len == 0u) return 1;
    if (!src) return 0;
    const uint8_t *p = (const uint8_t *)src;
    size_t i = 0u;
    while (i + 4u <= len) {
        uint32_t w = 0u;
        memcpy(&w, p + i, 4u);
        if (!se64_coop_try_store_u32(c, va + (uint64_t)i, w)) return 0;
        i += 4u;
    }
    while (i < len) {
        if (!se64_coop_try_store_u8(c, va + (uint64_t)i, p[i])) return 0;
        ++i;
    }
    return 1;
}

static inline int se64_skse_read_bsfixed64(SeCpu *c, uint64_t bsfixed_ptr_va, char *out, size_t out_sz) {
    if (!out || !out_sz) return -1;
    out[0] = '\0';
    if (!bsfixed_ptr_va) return -1;
    uint64_t cstr_va = 0u;
    if (!se64_wh_try_load_u64(c, bsfixed_ptr_va, &cstr_va) || !cstr_va) return -1;
    return se64_skse_read_cstr64(c, cstr_va, out, out_sz);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_OFFSETS64_H */
