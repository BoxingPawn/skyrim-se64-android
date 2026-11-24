#ifndef SE64_COOP_ACTIVE_ACTOR64_H
#define SE64_COOP_ACTIVE_ACTOR64_H
/* SE64 Co-op Phase H1b + C1: Active In-World Puppet, Mirrored-NPC & Anchor Controller.
 *
 * Pure C11, zero external libraries, zero dynamic heap allocation on hot paths.
 * Built directly on top of:
 *   - coop_engine_hooks64.h  (80-pin fail-closed PE verification + 18 typed Win64 guest callers)
 *   - coop_esp_formids64.h   (37-record clean-room SE64Coop.esp ESL FormID specification)
 *   - coop/coop_interp64.h   (4-player + 64-NPC ring interpolation & extrapolation)
 *
 * Opt-in contract:
 *   - Default OFF -> 0 syscalls, 0 guest calls, 0 overhead, exact strict cold-prefix SHA.
 *   - Fail-closed 80-pin PE verification before ANY active original-engine call.
 *   - Dynamic ESL slot discovery (0..255) for SE64Coop.esp; fails closed cleanly if absent.
 *   - Never touches 0x14 PlayerCharacter or our own spawned puppets in mirrored-NPC sync.
 *   - Clean pre-save despawn (Disable + SetDelete) so saves never accumulate puppet copies.
 */

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#endif
#include "coop_engine_hooks64.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

#include "coop_esp_formids64.h"
#include "coop_interp64.h"
#include "coop_puppet_visuals64.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ==============================================================================================
 * 1. Constants & Error Codes
 * ============================================================================================== */

#define SE64_COOP_ACTIVE_MAX_ESL_SLOTS       256u
#define SE64_COOP_ACTIVE_PUPPET_BASE_COUNT   20u
#define SE64_COOP_ACTIVE_QUEST_DEDUP_CAP     64u
#define SE64_COOP_ACTIVE_PENDING_EVT_CAP     8u
#define SE64_COOP_ACTIVE_PENDING_CAST_CAP    4u

#define SE64_COOP_ACTIVE_POS_EPS_U           0.25f
#define SE64_COOP_ACTIVE_ROT_EPS_RAD         0.01f
#define SE64_COOP_ACTIVE_EXT_GRID_RADIUS_U   10240.0f /* ~2.5 exterior cells (loaded uGrids) */
#define SE64_COOP_ACTIVE_DEFAULT_UPDATE_NS   UINT64_C(10000000)   /* 10 ms (100 Hz cap) */
#define SE64_COOP_ACTIVE_NPC_STALE_NS        UINT64_C(5000000000) /* 5 s before restoring AI */
#define SE64_COOP_ACTIVE_SPAWN_RETRY_NS      UINT64_C(1000000000) /* 1 s backoff on failed spawn */

typedef struct Se64CoopPendingAnimEvt64 {
    uint16_t event_id;
    uint16_t seq;
    uint32_t form_id;
} Se64CoopPendingAnimEvt64;

typedef struct Se64CoopPendingSpellCast64 {
    uint32_t spell_fid;
    uint32_t hand;
    uint32_t phase;
} Se64CoopPendingSpellCast64;

#define SE64_COOP_ACTIVE_ANCHOR_MAX_STEP_U   512.0f
#define SE64_COOP_ACTIVE_ANCHOR_HYST_U       64.0f
#define SE64_COOP_ACTIVE_ANCHOR_STEP_NS      UINT64_C(50000000)   /* 20 Hz anchor step cap */
#define SE64_COOP_ENV_WH_ANCHOR_ACTIVE       "SE64_WH_ANCHOR_ACTIVE"

#define SE64_COOP_ACTIVE_U0_IN_INTERIOR      UINT8_C(1u << 0)

enum Se64CoopActiveErr64 {
    SE64_COOP_ACT_OK               =  0,
    SE64_COOP_ACT_ERR_ARG          = -1,
    SE64_COOP_ACT_ERR_DISABLED     = -2,
    SE64_COOP_ACT_ERR_PIN_MISMATCH = -3,
    SE64_COOP_ACT_ERR_NO_DISPATCH  = -4,
    SE64_COOP_ACT_ERR_NO_ESP       = -5,
    SE64_COOP_ACT_ERR_BAD_STATE    = -6,
    SE64_COOP_ACT_ERR_ENGINE_CALL  = -7
};

/* ==============================================================================================
 * 2. State Structures (Fixed-Size, Zero Heap Allocations)
 * ============================================================================================== */

typedef struct Se64CoopEspDiscovery64 {
    uint8_t  checked;
    uint8_t  found;
    uint16_t esl_slot;
    uint32_t runtime_base;
    uint64_t kywd_downed_va;
    uint64_t qust_controller_va;
    uint64_t puppet_base_vas[SE64_COOP_ACTIVE_PUPPET_BASE_COUNT];
    uint8_t  puppet_bases_resolved;
    uint64_t slot_puppet_base_vas[SE64_COOP_ESP_PUPPET_SLOT_COUNT];
    uint8_t  slot_puppet_bases_resolved;
} Se64CoopEspDiscovery64;

typedef struct Se64CoopActivePuppet64 {
    uint8_t  active;
    uint8_t  ai_disabled;
    uint8_t  restrained_set;
    uint8_t  dont_move_set;
    uint8_t  safety_set;
    uint8_t  is_female;
    uint8_t  appearance_applied;
    uint8_t  has_applied_eq;
    uint16_t slot;
    uint32_t player_id;
    uint32_t race_form_id;
    uint32_t base_form_id;
    uint64_t base_npc_va;
    uint32_t ref_handle;
    uint32_t refr_form_id;
    uint64_t refr_va;
    uint32_t cell_form_id;
    uint32_t last_applied_eq_rev;
    uint32_t last_applied_app_ver;
    float    last_applied_pos[3];
    float    last_applied_rot[3];
    uint64_t last_update_ns;
    uint64_t last_anim_ns;
    uint64_t last_spawn_fail_ns;
    uint64_t move_calls;
    uint64_t rot_calls;
    Se64CoopPuppetAnimState64    anim;
    Se64CoopEquipmentSnapshot64  applied_eq;
} Se64CoopActivePuppet64;

typedef struct Se64CoopActiveMirroredNpc64 {
    uint8_t  occupied;
    uint8_t  ai_disabled;
    uint32_t net_id;
    uint64_t actor_va;
    float    last_applied_pos[3];
    float    last_applied_rot[3];
    uint64_t last_update_ns;
    uint64_t last_seen_ns;
    uint64_t move_calls;
    uint64_t rot_calls;
} Se64CoopActiveMirroredNpc64;

typedef struct Se64CoopQuestDedupEntry64 {
    uint8_t  used;
    uint32_t quest_form_id;
    uint16_t stage;
} Se64CoopQuestDedupEntry64;

typedef struct Se64CoopActiveAnchor64 {
    uint8_t  enabled;
    uint8_t  applied;
    uint8_t  pins_checked;
    uint8_t  pins_ok;
    uint8_t  pins_failed;
    uint8_t  skip_pins_for_synthetic_test;
    size_t   pin_failed_index;
    uint64_t player_va;
    float    max_step_units;
    float    hysteresis_units;
    uint64_t step_interval_ns;
    uint64_t last_step_ns;
    float    last_applied_pos[3];
    uint64_t steps_applied;
    uint64_t apply_count;
    uint64_t restore_count;
    uint64_t call_errors;
} Se64CoopActiveAnchor64;

typedef struct Se64CoopActiveStats64 {
    uint64_t puppets_spawned;
    uint64_t puppets_spawn_failed;
    uint64_t puppets_despawned;
    uint64_t puppets_lost;
    uint64_t puppet_pos_calls;
    uint64_t puppet_rot_calls;
    uint64_t npcs_ai_disabled;
    uint64_t npcs_ai_restored;
    uint64_t npc_pos_calls;
    uint64_t npc_rot_calls;
    uint64_t quest_stages_applied;
    uint64_t quest_stages_deduped;
    uint64_t call_errors;
} Se64CoopActiveStats64;

typedef struct Se64CoopActiveWorld64 {
    uint8_t  enabled;
    uint8_t  pins_checked;
    uint8_t  pins_ok;
    uint8_t  pins_failed;
    uint8_t  skip_pins_for_synthetic_test;
    size_t   pin_failed_index;
    uint8_t  was_authority;

    uint8_t  pvis_pins_checked;
    uint8_t  pvis_pins_ok;
    uint8_t  pvis_pins_failed;
    size_t   pvis_pin_failed_index;

    uint64_t min_update_interval_ns;
    uint64_t npc_stale_timeout_ns;
    uint64_t loading_settle_until_ns;
    uint64_t last_parent_cell_va;
    float    pos_eps_units;
    float    rot_eps_rad;

    uint32_t slot_race_form_id[SE64_COOP_MAX_REMOTE_PLAYERS];
    uint8_t  slot_is_female[SE64_COOP_MAX_REMOTE_PLAYERS];

    /* Per-slot visuals targets (set from S2C 0x91..0x94, applied on live puppet 3D). */
    Se64CoopEquipmentSnapshot64  slot_target_eq[SE64_COOP_MAX_REMOTE_PLAYERS];
    uint8_t                      slot_has_eq[SE64_COOP_MAX_REMOTE_PLAYERS];
    uint32_t                     slot_eq_rev[SE64_COOP_MAX_REMOTE_PLAYERS];
    Se64CoopAppearanceSnapshot64 slot_target_app[SE64_COOP_MAX_REMOTE_PLAYERS];
    uint8_t                      slot_has_app[SE64_COOP_MAX_REMOTE_PLAYERS];
    uint32_t                     slot_app_ver[SE64_COOP_MAX_REMOTE_PLAYERS];
    Se64CoopPendingAnimEvt64     slot_evt_q[SE64_COOP_MAX_REMOTE_PLAYERS][SE64_COOP_ACTIVE_PENDING_EVT_CAP];
    uint8_t                      slot_evt_count[SE64_COOP_MAX_REMOTE_PLAYERS];
    Se64CoopPendingSpellCast64   slot_cast_q[SE64_COOP_MAX_REMOTE_PLAYERS][SE64_COOP_ACTIVE_PENDING_CAST_CAP];
    uint8_t                      slot_cast_count[SE64_COOP_MAX_REMOTE_PLAYERS];
    Se64CoopPvisStats64          pvis_stats;

    Se64CoopEspDiscovery64     esp;
    Se64CoopActivePuppet64     puppets[SE64_COOP_MAX_REMOTE_PLAYERS];
    Se64CoopActiveMirroredNpc64 npcs[SE64_COOP_MAX_MIRRORED_NPCS];
    Se64CoopQuestDedupEntry64  quest_dedup[SE64_COOP_ACTIVE_QUEST_DEDUP_CAP];
    uint32_t                   quest_dedup_next;
    Se64CoopActiveAnchor64     anchor;
    Se64CoopActiveStats64      stats;
} Se64CoopActiveWorld64;

/* ==============================================================================================
 * 3. Internal Safety & Validation Helpers
 * ============================================================================================== */

static inline int se64_act_pos_finite_(const float p[3]) {
    if (!p) return 0;
    for (unsigned i = 0u; i < 3u; ++i) {
        if (!isfinite(p[i]) || fabsf(p[i]) > SE64_COOP_INTERP_MAX_COORD) return 0;
    }
    return 1;
}

static inline int se64_act_rot_finite_(const float r[3]) {
    if (!r) return 0;
    for (unsigned i = 0u; i < 3u; ++i) {
        if (!isfinite(r[i]) || fabsf(r[i]) > 100.0f) return 0;
    }
    return 1;
}

static inline float se64_act_angle_delta_(float a, float b) {
    return fabsf(se64_coop_wrap_pi64(a - b));
}

static inline int se64_act_is_own_puppet_(const Se64CoopActiveWorld64 *act,
                                          uint64_t actor_va, uint32_t form_id) {
    for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        if (!act->puppets[i].active) continue;
        if (actor_va != 0u && act->puppets[i].refr_va == actor_va) return 1;
        if (form_id != 0u && act->puppets[i].refr_form_id == form_id) return 1;
    }
    return 0;
}

static inline int se64_act_lookup_typed_form_(SeCpu *c, uint32_t form_id,
                                              uint8_t expected_type, uint64_t *va_out) {
    uint64_t va = 0u;
    int rc = se64_wh_lookup_form64(c, form_id, &va);
    if (rc != SE64_WH_OK || !va) return 0;
    uint8_t ftype = 0u;
    if (!se64_wh_try_load_u8(c, va + SE64_WH_OFF_FORM_TYPE, &ftype)) return 0;
    if (ftype != expected_type) return 0;
    if (va_out) *va_out = va;
    return 1;
}

/* Verify that an ACHR ref is still live, valid, non-deleted, and (optionally) matches handle. */
static inline int se64_act_verify_live_puppet_(SeCpu *c, const Se64CoopActivePuppet64 *p) {
    if (!c || !p || !p->active || !p->refr_va) return 0;
    if (p->ref_handle != 0u) {
        uint64_t resolved = 0u;
        if (se64_wh_resolve_handle64(c, p->ref_handle, &resolved) != SE64_WH_OK ||
            resolved != p->refr_va) {
            return 0;
        }
    }
    if (se64_coop_validate_actor64(c, p->refr_va) != SE64_WH_OK) return 0;
    uint32_t fflags = 0u;
    if (!se64_wh_try_load_u32(c, p->refr_va + SE64_WH_OFF_FORM_FLAGS, &fflags)) return 0;
    if ((fflags & SE64_COOP_FORMFLAG_DELETED) != 0u) return 0;
    return 1;
}

/* Check whether a remote player's cell/worldspace matches the local player's loaded neighborhood. */
static inline int se64_act_same_cell_or_worldspace_(SeCpu *c,
                                                    const Se64WhPlayerPose64 *local_pose,
                                                    const Se64CoopInterpPose64 *remote_pose) {
    if (!local_pose || !remote_pose || !remote_pose->valid) return 0;
    if (local_pose->cell_form_id == 0u || remote_pose->cell_form_id == 0u) return 0;
    if (remote_pose->cell_form_id == local_pose->cell_form_id) return 1;

    /* Different cell FormID: only allow if both are exterior cells in the SAME worldspace
     * and within loaded uGrids radius. */
    int remote_int = (remote_pose->flags & SE64_COOP_ACTIVE_U0_IN_INTERIOR) ? 1 : 0;
    if (local_pose->is_interior || remote_int) return 0;
    if (local_pose->worldspace_form_id == 0u) return 0;

    float dsq = se64_coop_dist3_sq64(local_pose->pos, remote_pose->pos);
    float max_r = SE64_COOP_ACTIVE_EXT_GRID_RADIUS_U;
    if (dsq > max_r * max_r) return 0;

    /* Verify remote cell resolves in FormMap as an exterior CELL in the exact same worldspace. */
    uint64_t rcell_va = 0u;
    if (!se64_act_lookup_typed_form_(c, remote_pose->cell_form_id, SE64_WH_FORMTYPE_CELL, &rcell_va)) {
        return 0;
    }
    uint16_t rcflags = 0u;
    uint64_t rws_va  = 0u;
    uint32_t rws_id  = 0u;
    if (!se64_wh_try_load_u16(c, rcell_va + SE64_WH_OFF_CELL_FLAGS, &rcflags)) return 0;
    if ((rcflags & SE64_WH_CELL_FLAG_INTERIOR) != 0u) return 0;
    if (!se64_wh_try_load_u64(c, rcell_va + SE64_WH_OFF_CELL_WORLDSPACE, &rws_va) || !rws_va) return 0;
    if (!se64_wh_try_load_u32(c, rws_va + SE64_WH_OFF_FORM_ID, &rws_id)) return 0;
    return (rws_id == local_pose->worldspace_form_id) ? 1 : 0;
}

static inline uint32_t se64_act_active_puppet_count_(const Se64CoopActiveWorld64 *act) {
    uint32_t n = 0u;
    if (!act) return 0u;
    for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        if (act->puppets[i].active) ++n;
    }
    return n;
}

static inline uint32_t se64_act_mirrored_npc_count_(const Se64CoopActiveWorld64 *act) {
    uint32_t n = 0u;
    if (!act) return 0u;
    for (uint32_t i = 0u; i < SE64_COOP_MAX_MIRRORED_NPCS; ++i) {
        if (act->npcs[i].occupied && act->npcs[i].ai_disabled) ++n;
    }
    return n;
}

/* ==============================================================================================
 * 4. Initialization & Fail-Closed 80-Pin Verification
 * ============================================================================================== */

static inline void se64_coop_active_anchor_init64(Se64CoopActiveAnchor64 *anc, int enabled) {
    if (!anc) return;
    memset(anc, 0, sizeof(*anc));
    anc->enabled          = enabled ? 1u : 0u;
    anc->max_step_units   = SE64_COOP_ACTIVE_ANCHOR_MAX_STEP_U;
    anc->hysteresis_units = SE64_COOP_ACTIVE_ANCHOR_HYST_U;
    anc->step_interval_ns = SE64_COOP_ACTIVE_ANCHOR_STEP_NS;
}

static inline void se64_coop_active_init64(Se64CoopActiveWorld64 *act, int enabled) {
    if (!act) return;
    memset(act, 0, sizeof(*act));
    act->enabled                = enabled ? 1u : 0u;
    act->min_update_interval_ns = SE64_COOP_ACTIVE_DEFAULT_UPDATE_NS;
    act->npc_stale_timeout_ns   = SE64_COOP_ACTIVE_NPC_STALE_NS;
    act->pos_eps_units          = SE64_COOP_ACTIVE_POS_EPS_U;
    act->rot_eps_rad            = SE64_COOP_ACTIVE_ROT_EPS_RAD;
    for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        act->slot_race_form_id[i] = SE64_COOP_RACE_NORD;
        act->slot_is_female[i]    = 0u;
    }
    se64_coop_active_anchor_init64(&act->anchor, 0);
}

static inline void se64_coop_active_set_slot_appearance64(Se64CoopActiveWorld64 *act,
                                                          uint16_t slot,
                                                          uint32_t race_form_id,
                                                          int is_female) {
    if (!act || slot >= SE64_COOP_MAX_REMOTE_PLAYERS) return;
    act->slot_race_form_id[slot] = race_form_id ? race_form_id : SE64_COOP_RACE_NORD;
    act->slot_is_female[slot]    = is_female ? 1u : 0u;
}

static inline int se64_coop_active_verify_pvis_pins64(Se64CoopActiveWorld64 *act, SeCpu *c) {
    if (!act || !c) return SE64_COOP_ACT_ERR_ARG;
    if (act->pvis_pins_checked) {
        return act->pvis_pins_ok ? SE64_COOP_ACT_OK : SE64_COOP_ACT_ERR_PIN_MISMATCH;
    }
    act->pvis_pins_checked = 1u;
    if (act->skip_pins_for_synthetic_test) {
        act->pvis_pins_ok = 1u;
        return SE64_COOP_ACT_OK;
    }
    size_t fail_idx = 0u;
    if (se64_coop_pvis_verify_pins(c, &fail_idx) != SE64_WH_OK) {
        act->pvis_pins_ok          = 0u;
        act->pvis_pins_failed      = 1u;
        act->pvis_pin_failed_index = fail_idx;
        return SE64_COOP_ACT_ERR_PIN_MISMATCH;
    }
    act->pvis_pins_ok = 1u;
    return SE64_COOP_ACT_OK;
}

static inline void se64_coop_active_clear_slot_targets64(Se64CoopActiveWorld64 *act, uint16_t slot) {
    if (!act || slot >= SE64_COOP_MAX_REMOTE_PLAYERS) return;
    memset(&act->slot_target_eq[slot], 0, sizeof(act->slot_target_eq[slot]));
    act->slot_has_eq[slot] = 0u;
    act->slot_eq_rev[slot] = 0u;
    memset(&act->slot_target_app[slot], 0, sizeof(act->slot_target_app[slot]));
    act->slot_has_app[slot] = 0u;
    act->slot_app_ver[slot] = 0u;
    act->slot_evt_count[slot] = 0u;
    act->slot_cast_count[slot] = 0u;
}

static inline void se64_coop_active_set_slot_equipment64(
    Se64CoopActiveWorld64 *act,
    uint16_t slot,
    const Se64CoopEquipmentSnapshot64 *eq
) {
    if (!act || slot >= SE64_COOP_MAX_REMOTE_PLAYERS || !eq) return;
    act->slot_target_eq[slot] = *eq;
    act->slot_has_eq[slot]    = 1u;
    if (++act->slot_eq_rev[slot] == 0u) act->slot_eq_rev[slot] = 1u;
}

static inline void se64_coop_active_set_slot_appearance_full64(
    Se64CoopActiveWorld64 *act,
    uint16_t slot,
    const Se64CoopAppearanceSnapshot64 *app
) {
    if (!act || slot >= SE64_COOP_MAX_REMOTE_PLAYERS || !app) return;
    act->slot_target_app[slot] = *app;
    act->slot_has_app[slot]    = 1u;
    if (++act->slot_app_ver[slot] == 0u) act->slot_app_ver[slot] = 1u;
    se64_coop_active_set_slot_appearance64(act, slot, app->race_form_id, app->is_female ? 1 : 0);
}

static inline void se64_coop_active_trigger_anim_event64(
    Se64CoopActiveWorld64 *act,
    uint16_t slot,
    uint32_t event_id,
    uint32_t flags,
    uint32_t form_id
) {
    if (!act || slot >= SE64_COOP_MAX_REMOTE_PLAYERS || event_id == 0u ||
        event_id > 1024u) {
        return;
    }
    uint8_t n = act->slot_evt_count[slot];
    if (n < SE64_COOP_ACTIVE_PENDING_EVT_CAP) {
        act->slot_evt_q[slot][n].event_id = (uint16_t)event_id;
        act->slot_evt_q[slot][n].seq      = (uint16_t)(flags & 0xffffu);
        act->slot_evt_q[slot][n].form_id  = form_id;
        act->slot_evt_count[slot]         = (uint8_t)(n + 1u);
    }
}

static inline void se64_coop_active_trigger_spell_cast64(
    Se64CoopActiveWorld64 *act,
    uint16_t slot,
    uint32_t spell_fid,
    uint32_t hand,
    uint32_t phase
) {
    if (!act || slot >= SE64_COOP_MAX_REMOTE_PLAYERS || hand > 3u || phase > 2u) return;
    uint8_t n = act->slot_cast_count[slot];
    if (n < SE64_COOP_ACTIVE_PENDING_CAST_CAP) {
        act->slot_cast_q[slot][n].spell_fid = spell_fid;
        act->slot_cast_q[slot][n].hand      = hand;
        act->slot_cast_q[slot][n].phase     = phase;
        act->slot_cast_count[slot]          = (uint8_t)(n + 1u);
    }
}

static inline int se64_coop_active_verify_pins64(Se64CoopActiveWorld64 *act, SeCpu *c) {
    if (!act || !c) return SE64_COOP_ACT_ERR_ARG;
    if (act->pins_checked) {
        return act->pins_ok ? SE64_COOP_ACT_OK : SE64_COOP_ACT_ERR_PIN_MISMATCH;
    }
    act->pins_checked = 1u;
    if (act->skip_pins_for_synthetic_test) {
        act->pins_ok = 1u;
        return SE64_COOP_ACT_OK;
    }
    size_t fail_idx = 0u;
    if (se64_coop_hooks_verify_pins(c, &fail_idx) != SE64_WH_OK) {
        act->pins_ok          = 0u;
        act->pins_failed      = 1u;
        act->pin_failed_index = fail_idx;
        act->enabled          = 0u;
        return SE64_COOP_ACT_ERR_PIN_MISMATCH;
    }
    act->pins_ok = 1u;
    return SE64_COOP_ACT_OK;
}

static inline int se64_coop_active_anchor_verify_pins64(Se64CoopActiveAnchor64 *anc, SeCpu *c) {
    if (!anc || !c) return SE64_COOP_ACT_ERR_ARG;
    if (anc->pins_checked) {
        return anc->pins_ok ? SE64_COOP_ACT_OK : SE64_COOP_ACT_ERR_PIN_MISMATCH;
    }
    anc->pins_checked = 1u;
    if (anc->skip_pins_for_synthetic_test) {
        anc->pins_ok = 1u;
        return SE64_COOP_ACT_OK;
    }
    size_t fail_idx = 0u;
    if (se64_coop_hooks_verify_pins(c, &fail_idx) != SE64_WH_OK) {
        anc->pins_ok          = 0u;
        anc->pins_failed      = 1u;
        anc->pin_failed_index = fail_idx;
        anc->enabled          = 0u;
        return SE64_COOP_ACT_ERR_PIN_MISMATCH;
    }
    anc->pins_ok = 1u;
    return SE64_COOP_ACT_OK;
}

/* ==============================================================================================
 * 5. Dynamic ESL Slot Discovery for SE64Coop.esp (Slots 0..255)
 * ============================================================================================== */

/* Auto-resolves SE64Coop.esp's runtime ESL prefix (0xFE0xx) by probing FormMap (0x1420fcf88)
 * for SE64CoopDowned (KYWD 0x0800), SE64CoopController (QUST 0x0840), and
 * SE64CoopPuppet_Nord_M (NPC_ 0x0860) across ESL slots 0..255. Cached once FormMap is ready;
 * fails closed cleanly if SE64Coop.esp is not loaded. */
static inline int se64_coop_active_discover_esp64(Se64CoopActiveWorld64 *act, SeCpu *c) {
    if (!act || !c) return SE64_COOP_ACT_ERR_ARG;
    if (act->esp.checked) {
        return act->esp.found ? SE64_COOP_ACT_OK : SE64_COOP_ACT_ERR_NO_ESP;
    }

    /* Require FormMap to be live before caching a negative result. */
    uint64_t map_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_WH_VA_FORM_MAP_PTR, &map_va) || !map_va) {
        return SE64_COOP_ACT_ERR_NO_ESP;
    }
    uint32_t writer_tid = 0u, lock_bits = 0u;
    if (!se64_wh_try_load_u32(c, SE64_WH_VA_FORM_MAP_LOCK, &writer_tid) ||
        !se64_wh_try_load_u32(c, SE64_WH_VA_FORM_MAP_LOCK + 4u, &lock_bits) ||
        writer_tid != 0u || (lock_bits & UINT32_C(0xF0000000)) != 0u) {
        return SE64_COOP_ACT_ERR_NO_ESP;
    }

    act->esp.checked = 1u;
    act->esp.found   = 0u;

    for (uint16_t slot = 0u; slot < SE64_COOP_ACTIVE_MAX_ESL_SLOTS; ++slot) {
        uint32_t fid_kywd = se64_coop_esp_runtime_form_id(slot, SE64_COOP_ESP_KYWD_DOWNED);
        uint64_t va_kywd  = 0u;
        if (!se64_act_lookup_typed_form_(c, fid_kywd, SE64_COOP_FORMTYPE_KYWD, &va_kywd)) {
            continue;
        }
        uint32_t fid_qust = se64_coop_esp_runtime_form_id(slot, SE64_COOP_ESP_QUST_CONTROLLER);
        uint64_t va_qust  = 0u;
        if (!se64_act_lookup_typed_form_(c, fid_qust, SE64_COOP_FORMTYPE_QUST, &va_qust)) {
            continue;
        }
        uint32_t fid_nord = se64_coop_esp_runtime_form_id(slot, SE64_COOP_ESP_NPC_PUPPET_NORD_M);
        uint64_t va_nord  = 0u;
        if (!se64_act_lookup_typed_form_(c, fid_nord, SE64_COOP_FORMTYPE_NPC, &va_nord)) {
            continue;
        }

        /* Verified match across KYWD + QUST + NPC_ triple! Resolve all 20 race bases + 4 mutable slot bases. */
        act->esp.found              = 1u;
        act->esp.esl_slot           = slot;
        act->esp.runtime_base       = se64_coop_esp_runtime_form_id(slot, 0u);
        act->esp.kywd_downed_va     = va_kywd;
        act->esp.qust_controller_va = va_qust;
        act->esp.puppet_bases_resolved = 0u;
        for (uint16_t k = 0u; k < SE64_COOP_ACTIVE_PUPPET_BASE_COUNT; ++k) {
            uint16_t loc = (uint16_t)(SE64_COOP_ESP_NPC_PUPPET_NORD_M + k);
            uint32_t fid = se64_coop_esp_runtime_form_id(slot, loc);
            uint64_t bva = 0u;
            if (se64_act_lookup_typed_form_(c, fid, SE64_COOP_FORMTYPE_NPC, &bva)) {
                act->esp.puppet_base_vas[k] = bva;
                ++act->esp.puppet_bases_resolved;
            } else {
                act->esp.puppet_base_vas[k] = 0u;
            }
        }
        act->esp.slot_puppet_bases_resolved = 0u;
        for (uint16_t k = 0u; k < SE64_COOP_ESP_PUPPET_SLOT_COUNT; ++k) {
            uint16_t loc = se64_coop_esp_slot_puppet_local_id(k);
            uint32_t fid = se64_coop_esp_runtime_form_id(slot, loc);
            uint64_t bva = 0u;
            if (se64_act_lookup_typed_form_(c, fid, SE64_COOP_FORMTYPE_NPC, &bva)) {
                act->esp.slot_puppet_base_vas[k] = bva;
                ++act->esp.slot_puppet_bases_resolved;
            } else {
                act->esp.slot_puppet_base_vas[k] = 0u;
            }
        }
        return SE64_COOP_ACT_OK;
    }

    return SE64_COOP_ACT_ERR_NO_ESP;
}

static inline uint64_t se64_coop_active_resolve_puppet_base64(const Se64CoopActiveWorld64 *act,
                                                              uint32_t race_form_id,
                                                              int is_female,
                                                              uint32_t *base_form_id_out) {
    if (!act || !act->esp.found) return 0u;
    uint16_t loc = se64_coop_esp_puppet_local_id(race_form_id, is_female);
    uint16_t idx = (loc >= SE64_COOP_ESP_NPC_PUPPET_NORD_M &&
                    loc < SE64_COOP_ESP_NPC_PUPPET_NORD_M + SE64_COOP_ACTIVE_PUPPET_BASE_COUNT)
                       ? (uint16_t)(loc - SE64_COOP_ESP_NPC_PUPPET_NORD_M)
                       : 0u;
    uint64_t bva = act->esp.puppet_base_vas[idx];
    if (!bva) {
        idx = 0u;
        loc = SE64_COOP_ESP_NPC_PUPPET_NORD_M;
        bva = act->esp.puppet_base_vas[0];
    }
    if (base_form_id_out) {
        *base_form_id_out = bva ? se64_coop_esp_runtime_form_id(act->esp.esl_slot, loc) : 0u;
    }
    return bva;
}

static inline uint64_t se64_coop_active_resolve_puppet_base_for_slot64(
    const Se64CoopActiveWorld64 *act,
    uint16_t slot,
    uint32_t race_form_id,
    int is_female,
    uint32_t *base_form_id_out
) {
    if (!act || !act->esp.found) return 0u;
    if (slot < SE64_COOP_ESP_PUPPET_SLOT_COUNT && act->esp.slot_puppet_base_vas[slot] != 0u) {
        uint16_t loc = se64_coop_esp_slot_puppet_local_id(slot);
        if (base_form_id_out) {
            *base_form_id_out = se64_coop_esp_runtime_form_id(act->esp.esl_slot, loc);
        }
        return act->esp.slot_puppet_base_vas[slot];
    }
    return se64_coop_active_resolve_puppet_base64(act, race_form_id, is_female, base_form_id_out);
}

/* ==============================================================================================
 * 6. Remote Player Puppet Manager (Up to 4 Slots, COOP-PLAN §6.4)
 * ============================================================================================== */

/* Cleanly despawn a single puppet via TESObjectREFR::Disable + TESObjectREFR::SetDelete. */
static inline int se64_coop_active_despawn_puppet64(Se64CoopActiveWorld64 *act,
                                                    SeCpu *c,
                                                    uint16_t slot) {
    if (!act || slot >= SE64_COOP_MAX_REMOTE_PLAYERS) return SE64_COOP_ACT_ERR_ARG;
    Se64CoopActivePuppet64 *p = &act->puppets[slot];
    if (!p->active) return SE64_COOP_ACT_OK;

    int rc = SE64_COOP_ACT_OK;
    if (c && c->dispatch && act->pins_ok && se64_act_verify_live_puppet_(c, p)) {
        int rc_dis = se64_coop_call_disable(c, p->refr_va);
        int rc_del = se64_coop_call_set_delete(c, p->refr_va, 1);
        if (rc_dis != SE64_WH_OK || rc_del != SE64_WH_OK) {
            ++act->stats.call_errors;
            rc = SE64_COOP_ACT_ERR_ENGINE_CALL;
        }
    }
    ++act->stats.puppets_despawned;
    memset(p, 0, sizeof(*p));
    return rc;
}

/* Pre-save hook: despawn EVERY active puppet so saves NEVER accumulate puppet copies! */
static inline int se64_coop_active_despawn_all_for_save64(Se64CoopActiveWorld64 *act, SeCpu *c) {
    if (!act) return SE64_COOP_ACT_ERR_ARG;
    int last_err = SE64_COOP_ACT_OK;
    for (uint16_t s = 0u; s < SE64_COOP_MAX_REMOTE_PLAYERS; ++s) {
        if (act->puppets[s].active) {
            int rc = se64_coop_active_despawn_puppet64(act, c, s);
            if (rc != SE64_COOP_ACT_OK) last_err = rc;
        }
    }
    return last_err;
}

static inline int se64_coop_active_spawn_puppet_(Se64CoopActiveWorld64 *act,
                                                 SeCpu *c,
                                                 uint16_t slot,
                                                 const Se64WhPlayerPose64 *local_pose,
                                                 const Se64CoopInterpPose64 *rpose,
                                                 uint64_t now_ns) {
    Se64CoopActivePuppet64 *p = &act->puppets[slot];
    if (!act->esp.found) return SE64_COOP_ACT_ERR_NO_ESP;
    if (!se64_act_pos_finite_(rpose->pos) || !isfinite(rpose->rot_x) || !isfinite(rpose->rot_z)) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    if (p->last_spawn_fail_ns != 0u && now_ns >= p->last_spawn_fail_ns &&
        (now_ns - p->last_spawn_fail_ns) < SE64_COOP_ACTIVE_SPAWN_RETRY_NS) {
        return SE64_COOP_ACT_ERR_ENGINE_CALL;
    }

    uint32_t race_id = act->slot_race_form_id[slot];
    int is_female    = act->slot_is_female[slot] ? 1 : 0;
    uint32_t base_fid = 0u;
    uint64_t base_va = se64_coop_active_resolve_puppet_base_for_slot64(
        act, slot, race_id, is_female, &base_fid
    );
    if (!base_va) {
        ++act->stats.puppets_spawn_failed;
        p->last_spawn_fail_ns = now_ns;
        return SE64_COOP_ACT_ERR_NO_ESP;
    }

    uint64_t cell_va = local_pose->parent_cell_va;
    if (!cell_va) return SE64_COOP_ACT_ERR_BAD_STATE;
    uint64_t ws_va = 0u;
    if (!local_pose->is_interior) {
        (void)se64_wh_try_load_u64(c, cell_va + SE64_WH_OFF_CELL_WORLDSPACE, &ws_va);
    }

    float rot[3] = { rpose->rot_x, 0.0f, se64_coop_wrap_pi64(rpose->rot_z) };
    uint32_t out_handle = 0u;
    int rc = se64_coop_call_place_at_location(
        c, base_va, rpose->pos, rot, cell_va, ws_va, 0, &out_handle
    );
    if (rc != SE64_WH_OK || out_handle == 0u) {
        ++act->stats.puppets_spawn_failed;
        ++act->stats.call_errors;
        p->last_spawn_fail_ns = now_ns;
        return SE64_COOP_ACT_ERR_ENGINE_CALL;
    }

    uint64_t refr_va = 0u;
    if (se64_wh_resolve_handle64(c, out_handle, &refr_va) != SE64_WH_OK || !refr_va ||
        se64_coop_validate_actor64(c, refr_va) != SE64_WH_OK) {
        ++act->stats.puppets_spawn_failed;
        ++act->stats.call_errors;
        p->last_spawn_fail_ns = now_ns;
        return SE64_COOP_ACT_ERR_ENGINE_CALL;
    }

    uint32_t refr_fid = 0u;
    (void)se64_wh_try_load_u32(c, refr_va + SE64_WH_OFF_FORM_ID, &refr_fid);

    /* Keep Havok animation running while locking autonomous AI/wander/stealth-meter:
     * Live SkyrimSE.exe proved EnableAI(1) + SetRestrained(1) + SetDontMove(1) yields
     * 0.0000u drift with full bone animation (whereas EnableAI(0) freezes all bones). */
    (void)se64_coop_call_enable_ai(c, refr_va, 1);
    uint8_t restr_ok = (se64_coop_call_set_restrained(c, refr_va, 1) == SE64_WH_OK) ? 1u : 0u;
    uint8_t dmove_ok = (se64_coop_call_set_dont_move(c, refr_va, 1) == SE64_WH_OK) ? 1u : 0u;
    (void)se64_coop_call_set_not_show_stealth(c, refr_va, 1);
    uint8_t safety_ok = (se64_coop_actor_set_essential_bit(c, refr_va, 1) == SE64_WH_OK) ? 1u : 0u;

    memset(p, 0, sizeof(*p));
    p->active         = 1u;
    p->ai_disabled    = 0u;
    p->restrained_set = restr_ok;
    p->dont_move_set  = dmove_ok;
    p->safety_set     = safety_ok;
    p->is_female      = (uint8_t)is_female;
    p->slot           = slot;
    p->player_id      = rpose->entity_id;
    p->race_form_id   = race_id;
    p->base_form_id   = base_fid;
    p->base_npc_va    = base_va;
    p->ref_handle     = out_handle;
    p->refr_form_id   = refr_fid;
    p->refr_va        = refr_va;
    p->cell_form_id   = rpose->cell_form_id;
    memcpy(p->last_applied_pos, rpose->pos, sizeof(p->last_applied_pos));
    memcpy(p->last_applied_rot, rot, sizeof(p->last_applied_rot));
    p->last_update_ns = now_ns;
    ++act->stats.puppets_spawned;
    return SE64_COOP_ACT_OK;
}

static inline int se64_coop_active_sync_puppets64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    const Se64CoopInterpPose64 remote_poses[SE64_COOP_MAX_REMOTE_PLAYERS],
    uint64_t now_ns
) {
    if (!act || !c || !local_pose || !remote_poses) return SE64_COOP_ACT_ERR_ARG;
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;

    if (!act->esp.checked) {
        (void)se64_coop_active_discover_esp64(act, c);
    }

    const float pos_eps_sq = act->pos_eps_units * act->pos_eps_units;
    const float rot_eps    = act->rot_eps_rad;
    int pvis_ok = act->pvis_pins_ok
                      ? 1
                      : (!act->pvis_pins_checked &&
                         se64_coop_active_verify_pvis_pins64(act, c) == SE64_COOP_ACT_OK);

    for (uint16_t s = 0u; s < SE64_COOP_MAX_REMOTE_PLAYERS; ++s) {
        const Se64CoopInterpPose64 *rp = &remote_poses[s];
        Se64CoopActivePuppet64 *p = &act->puppets[s];

        int want_active = (rp->valid && rp->entity_id != 0u &&
                           se64_act_same_cell_or_worldspace_(c, local_pose, rp));

        /* Despawn on disconnect, player_id change, or cell mismatch. */
        if (p->active && (!want_active || p->player_id != rp->entity_id)) {
            (void)se64_coop_active_despawn_puppet64(act, c, s);
        }
        if (!want_active) continue;

        /* Spawn if not yet active (requires SE64Coop.esp). */
        if (!p->active) {
            if (!act->esp.found) continue;
            (void)se64_coop_active_spawn_puppet_(act, c, s, local_pose, rp, now_ns);
            continue;
        }

        /* Fail-closed liveness check before driving transforms. */
        if (!se64_act_verify_live_puppet_(c, p)) {
            ++act->stats.puppets_lost;
            memset(p, 0, sizeof(*p));
            continue;
        }

        /* Ensure restrained + dont-move remain armed for animation-ready puppet lock. */
        if (!p->restrained_set || !p->dont_move_set) {
            (void)se64_coop_call_enable_ai(c, p->refr_va, 1);
            if (!p->restrained_set && se64_coop_call_set_restrained(c, p->refr_va, 1) == SE64_WH_OK) {
                p->restrained_set = 1u;
            }
            if (!p->dont_move_set && se64_coop_call_set_dont_move(c, p->refr_va, 1) == SE64_WH_OK) {
                p->dont_move_set = 1u;
            }
            (void)se64_coop_call_set_not_show_stealth(c, p->refr_va, 1);
        }

        /* Rate-bound transform + animation updates. */
        int interval_due = !(act->min_update_interval_ns > 0u && p->last_update_ns != 0u &&
                             now_ns >= p->last_update_ns &&
                             (now_ns - p->last_update_ns) < act->min_update_interval_ns);

        if (interval_due && se64_act_pos_finite_(rp->pos)) {
            float target_rot[3] = { rp->rot_x, 0.0f, se64_coop_wrap_pi64(rp->rot_z) };
            if (se64_act_rot_finite_(target_rot)) {
                int updated = 0;
                float pos_dsq = se64_coop_dist3_sq64(p->last_applied_pos, rp->pos);
                if (pos_dsq > pos_eps_sq) {
                    if (se64_coop_call_set_position(c, p->refr_va, rp->pos) == SE64_WH_OK) {
                        memcpy(p->last_applied_pos, rp->pos, sizeof(p->last_applied_pos));
                        ++p->move_calls;
                        ++act->stats.puppet_pos_calls;
                        updated = 1;
                    } else {
                        ++act->stats.call_errors;
                    }
                }

                float drx = se64_act_angle_delta_(target_rot[0], p->last_applied_rot[0]);
                float drz = se64_act_angle_delta_(target_rot[2], p->last_applied_rot[2]);
                if (drx > rot_eps || drz > rot_eps) {
                    if (se64_coop_call_set_angle(c, p->refr_va, target_rot) == SE64_WH_OK) {
                        memcpy(p->last_applied_rot, target_rot, sizeof(p->last_applied_rot));
                        ++p->rot_calls;
                        ++act->stats.puppet_rot_calls;
                        updated = 1;
                    } else {
                        ++act->stats.call_errors;
                    }
                }

                if (updated) {
                    p->last_update_ns = now_ns;
                    p->cell_form_id   = rp->cell_form_id;
                }
            }
        }

        /* Apply real Appearance, Equipment, Animation Graph & Spell Casts once 3D NiNode is loaded. */
        if (pvis_ok && se64_coop_pvis_get_current_3d64(c, p->refr_va) != 0u) {
            if (act->slot_has_app[s] &&
                (!p->appearance_applied || p->last_applied_app_ver != act->slot_app_ver[s])) {
                int arc = se64_coop_pvis_apply_appearance64(
                    c, p->refr_va, p->base_npc_va, &act->slot_target_app[s], &act->pvis_stats
                );
                if (arc == SE64_WH_OK) {
                    p->appearance_applied   = 1u;
                    p->last_applied_app_ver = act->slot_app_ver[s];
                    p->race_form_id         = act->slot_target_app[s].race_form_id;
                    p->is_female            = act->slot_target_app[s].is_female;
                    p->has_applied_eq       = 0u; /* Re-attach gear cleanly on rebuilt 3D NiNode */
                    memset(&p->applied_eq, 0, sizeof(p->applied_eq));
                }
            }

            if (act->slot_has_eq[s] &&
                (!p->has_applied_eq || p->last_applied_eq_rev != act->slot_eq_rev[s])) {
                if (se64_coop_pvis_apply_equipment64(
                        c, p->refr_va, &p->applied_eq, &act->slot_target_eq[s], &act->pvis_stats
                    ) == SE64_WH_OK) {
                    p->has_applied_eq      = 1u;
                    p->last_applied_eq_rev = act->slot_eq_rev[s];
                }
            }

            if (act->min_update_interval_ns == 0u || p->last_anim_ns == 0u ||
                now_ns < p->last_anim_ns ||
                (now_ns - p->last_anim_ns) >= act->min_update_interval_ns) {
                (void)se64_coop_pvis_apply_puppet_anim64(c, p->refr_va, &p->anim, rp, now_ns);
                p->last_anim_ns = now_ns;
            }

            for (uint8_t ei = 0u; ei < act->slot_evt_count[s]; ++ei) {
                const Se64CoopPendingAnimEvt64 *ev = &act->slot_evt_q[s][ei];
                if (ev->seq != 0u && ev->seq == p->anim.last_event_seq) continue;
                const char *ev_name = se64_coop_anim_event_name64(ev->event_id);
                if (ev_name) {
                    uint8_t ok = 0u;
                    if (ev->event_id == SE64_COOP_AEVT_WEAPON_DRAW) {
                        (void)se64_coop_call_draw_weapon(c, p->refr_va, 1);
                        p->anim.last_weapon_drawn = 1u;
                    } else if (ev->event_id == SE64_COOP_AEVT_WEAPON_SHEATHE) {
                        (void)se64_coop_call_draw_weapon(c, p->refr_va, 0);
                        p->anim.last_weapon_drawn = 0u;
                    }
                    (void)se64_coop_call_notify_anim_graph(c, p->refr_va, ev_name, &ok);
                    ++p->anim.events_fired;
                    if (ev->seq != 0u) p->anim.last_event_seq = ev->seq;
                }
            }
            act->slot_evt_count[s] = 0u;

            for (uint8_t ci = 0u; ci < act->slot_cast_count[s]; ++ci) {
                const Se64CoopPendingSpellCast64 *sc = &act->slot_cast_q[s][ci];
                (void)se64_coop_pvis_apply_spell_cast64(c, p->refr_va, sc->spell_fid, sc->hand, sc->phase);
                ++p->anim.events_fired;
            }
            act->slot_cast_count[s] = 0u;
        }
    }

    return SE64_COOP_ACT_OK;
}

/* ==============================================================================================
 * 7. Mirrored NPC Driver (Client Guest Mode, Up to 64 NPCs, COOP-PLAN §6.5)
 * ============================================================================================== */

static inline int se64_coop_active_restore_npc_slot_(Se64CoopActiveWorld64 *act,
                                                     SeCpu *c,
                                                     uint32_t idx) {
    Se64CoopActiveMirroredNpc64 *e = &act->npcs[idx];
    if (!e->occupied) return SE64_COOP_ACT_OK;
    int rc = SE64_COOP_ACT_OK;
    if (e->ai_disabled && c && c->dispatch && act->pins_ok && e->actor_va != 0u) {
        if (se64_coop_validate_actor64(c, e->actor_va) == SE64_WH_OK) {
            if (se64_coop_call_enable_ai(c, e->actor_va, 1) == SE64_WH_OK) {
                ++act->stats.npcs_ai_restored;
            } else {
                ++act->stats.call_errors;
                rc = SE64_COOP_ACT_ERR_ENGINE_CALL;
            }
        }
    }
    memset(e, 0, sizeof(*e));
    return rc;
}

/* Restore EnableAI(true) for every tracked mirrored NPC (on leaving co-op or becoming authority). */
static inline int se64_coop_active_restore_all_npcs64(Se64CoopActiveWorld64 *act, SeCpu *c) {
    if (!act) return SE64_COOP_ACT_ERR_ARG;
    int last_err = SE64_COOP_ACT_OK;
    for (uint32_t i = 0u; i < SE64_COOP_MAX_MIRRORED_NPCS; ++i) {
        if (act->npcs[i].occupied) {
            int rc = se64_coop_active_restore_npc_slot_(act, c, i);
            if (rc != SE64_COOP_ACT_OK) last_err = rc;
        }
    }
    return last_err;
}

static inline int se64_coop_active_sync_npcs64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    int is_authority,
    const Se64CoopInterpPose64 npc_poses[SE64_COOP_MAX_MIRRORED_NPCS],
    uint64_t now_ns
) {
    if (!act || !c || !local_pose || !npc_poses) return SE64_COOP_ACT_ERR_ARG;
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;

    /* Becoming authority -> restore local AI on every tracked NPC immediately! */
    if (is_authority) {
        act->was_authority = 1u;
        return se64_coop_active_restore_all_npcs64(act, c);
    }
    act->was_authority = 0u;

    const float pos_eps_sq = act->pos_eps_units * act->pos_eps_units;
    const float rot_eps    = act->rot_eps_rad;

    for (uint32_t i = 0u; i < SE64_COOP_MAX_MIRRORED_NPCS; ++i) {
        const Se64CoopInterpPose64 *np = &npc_poses[i];
        if (!np->valid || np->entity_id == 0u) continue;
        /* NEVER touch 0x14 PlayerCharacter! */
        if (np->entity_id == UINT32_C(0x00000014)) continue;
        if (!se64_act_pos_finite_(np->pos) || !isfinite(np->rot_x) || !isfinite(np->rot_z)) continue;

        /* Resolve net_id -> TESForm* and verify it is a loaded ACHR (not player, not puppet). */
        uint64_t actor_va = 0u;
        if (se64_wh_lookup_form64(c, np->entity_id, &actor_va) != SE64_WH_OK || !actor_va) continue;
        if (actor_va == local_pose->player_va) continue;
        if (se64_act_is_own_puppet_(act, actor_va, np->entity_id)) continue;
        if (se64_coop_validate_actor64(c, actor_va) != SE64_WH_OK) continue;

        /* Verify loaded & alive/non-deleted (parentCell != 0 and AIProcess != 0). */
        uint32_t fflags = 0u;
        uint64_t pcell  = 0u;
        uint64_t proc   = 0u;
        if (!se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_FORM_FLAGS, &fflags) ||
            !se64_wh_try_load_u64(c, actor_va + SE64_WH_OFF_REFR_PARENT_CELL, &pcell) ||
            !se64_wh_try_load_u64(c, actor_va + SE64_WH_OFF_ACTOR_CURRENT_PROC, &proc)) {
            continue;
        }
        if ((fflags & (SE64_COOP_FORMFLAG_DELETED | SE64_COOP_FORMFLAG_DISABLED)) != 0u) continue;
        if (!pcell || !proc) continue;

        /* Find or allocate tracking slot (fixed 64-entry table). */
        int slot_idx = -1;
        int free_idx = -1;
        for (uint32_t k = 0u; k < SE64_COOP_MAX_MIRRORED_NPCS; ++k) {
            if (act->npcs[k].occupied && act->npcs[k].net_id == np->entity_id) {
                slot_idx = (int)k;
                break;
            }
            if (!act->npcs[k].occupied && free_idx < 0) free_idx = (int)k;
        }
        if (slot_idx < 0) {
            if (free_idx < 0) continue; /* table full, fail-closed without evicting active AI lock */
            slot_idx = free_idx;
            memset(&act->npcs[slot_idx], 0, sizeof(act->npcs[slot_idx]));
            act->npcs[slot_idx].occupied = 1u;
            act->npcs[slot_idx].net_id   = np->entity_id;
            act->npcs[slot_idx].actor_va = actor_va;
            /* Initialize last_applied_pos/rot from current live actor transform so first target moves. */
            (void)se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_POSITION + 0u,
                                       &act->npcs[slot_idx].last_applied_pos[0]);
            (void)se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_POSITION + 4u,
                                       &act->npcs[slot_idx].last_applied_pos[1]);
            (void)se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_POSITION + 8u,
                                       &act->npcs[slot_idx].last_applied_pos[2]);
            (void)se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_ANGLE + 0u,
                                       &act->npcs[slot_idx].last_applied_rot[0]);
            (void)se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_ANGLE + 4u,
                                       &act->npcs[slot_idx].last_applied_rot[1]);
            (void)se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_REFR_ANGLE + 8u,
                                       &act->npcs[slot_idx].last_applied_rot[2]);
        }

        if (slot_idx < 0 || (uint32_t)slot_idx >= SE64_COOP_MAX_MIRRORED_NPCS) continue;
        Se64CoopActiveMirroredNpc64 *e = &act->npcs[(uint32_t)slot_idx];
        e->actor_va     = actor_va;
        e->last_seen_ns = now_ns;

        /* Disable local AI ONCE on transition! */
        if (!e->ai_disabled) {
            if (se64_coop_call_enable_ai(c, actor_va, 0) == SE64_WH_OK) {
                e->ai_disabled = 1u;
                ++act->stats.npcs_ai_disabled;
            } else {
                ++act->stats.call_errors;
                continue;
            }
        }

        /* Rate-bound smooth SetPosition + SetAngle. */
        if (act->min_update_interval_ns > 0u && e->last_update_ns != 0u &&
            now_ns >= e->last_update_ns &&
            (now_ns - e->last_update_ns) < act->min_update_interval_ns) {
            continue;
        }

        float target_rot[3] = { np->rot_x, 0.0f, se64_coop_wrap_pi64(np->rot_z) };
        if (!se64_act_rot_finite_(target_rot)) continue;

        int updated = 0;
        float mdx = e->last_applied_pos[0] - np->pos[0];
        float mdy = e->last_applied_pos[1] - np->pos[1];
        float mdz = e->last_applied_pos[2] - np->pos[2];
        if ((mdx * mdx + mdy * mdy + mdz * mdz) > pos_eps_sq) {
            if (se64_coop_call_set_position(c, actor_va, np->pos) == SE64_WH_OK) {
                memcpy(e->last_applied_pos, np->pos, sizeof(e->last_applied_pos));
                ++e->move_calls;
                ++act->stats.npc_pos_calls;
                updated = 1;
            } else {
                ++act->stats.call_errors;
            }
        }
        float drx = se64_act_angle_delta_(target_rot[0], e->last_applied_rot[0]);
        float drz = se64_act_angle_delta_(target_rot[2], e->last_applied_rot[2]);
        if (drx > rot_eps || drz > rot_eps) {
            if (se64_coop_call_set_angle(c, actor_va, target_rot) == SE64_WH_OK) {
                memcpy(e->last_applied_rot, target_rot, sizeof(e->last_applied_rot));
                ++e->rot_calls;
                ++act->stats.npc_rot_calls;
                updated = 1;
            } else {
                ++act->stats.call_errors;
            }
        }
        if (updated) {
            e->last_update_ns = now_ns;
        }
    }

    /* Reclaim stale NPC entries (no updates for npc_stale_timeout_ns -> restore AI cleanly). */
    if (act->npc_stale_timeout_ns > 0u) {
        for (uint32_t k = 0u; k < SE64_COOP_MAX_MIRRORED_NPCS; ++k) {
            if (!act->npcs[k].occupied) continue;
            if (now_ns > act->npcs[k].last_seen_ns &&
                (now_ns - act->npcs[k].last_seen_ns) >= act->npc_stale_timeout_ns) {
                (void)se64_coop_active_restore_npc_slot_(act, c, k);
            }
        }
    }

    return SE64_COOP_ACT_OK;
}

/* ==============================================================================================
 * 8. Active Inert World-Host Anchor (COOP-PLAN §2.2, Opt-in SE64_WH_ANCHOR_ACTIVE=1)
 * ============================================================================================== */

static inline int se64_coop_active_anchor_restore64(Se64CoopActiveAnchor64 *anc, SeCpu *c) {
    if (!anc) return SE64_COOP_ACT_ERR_ARG;
    if (!anc->applied) return SE64_COOP_ACT_OK;
    int rc = SE64_COOP_ACT_OK;
    if (c && c->dispatch && anc->pins_ok && anc->player_va != 0u &&
        se64_coop_validate_actor64(c, anc->player_va) == SE64_WH_OK) {
        int r1 = se64_coop_call_set_ghost(c, anc->player_va, 0);
        int r2 = se64_coop_call_set_not_show_stealth(c, anc->player_va, 0);
        int r3 = se64_coop_call_set_alpha(c, anc->player_va, 1.0f, 0);
        int r4 = se64_coop_call_set_god_mode(c, 0);
        int r5 = se64_coop_actor_set_essential_bit(c, anc->player_va, 0);
        if (r1 != SE64_WH_OK || r2 != SE64_WH_OK || r3 != SE64_WH_OK ||
            r4 != SE64_WH_OK || r5 != SE64_WH_OK) {
            ++anc->call_errors;
            rc = SE64_COOP_ACT_ERR_ENGINE_CALL;
        }
    }
    anc->applied = 0u;
    ++anc->restore_count;
    return rc;
}

static inline int se64_coop_active_anchor_tick64(Se64CoopActiveAnchor64 *anc,
                                                 SeCpu *c,
                                                 const Se64WhPlayerPose64 *local_pose,
                                                 int has_target,
                                                 const float target_pos[3],
                                                 uint32_t target_cell_form_id,
                                                 uint8_t target_is_interior,
                                                 uint64_t now_ns) {
    if (!anc || !c || !local_pose) return SE64_COOP_ACT_ERR_ARG;
    if (!anc->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_anchor_verify_pins64(anc, c);
    if (prc != SE64_COOP_ACT_OK) return prc;

    /* Require real loaded in-world PlayerCharacter (0x14 + cell + AIProcess). */
    if (local_pose->form_id != UINT32_C(0x14) || !local_pose->player_va ||
        !local_pose->parent_cell_va || !local_pose->current_process_va) {
        return SE64_COOP_ACT_OK;
    }

    /* Apply inert anchor controls once on entering world (or if player_va changed after reload). */
    if (!anc->applied || anc->player_va != local_pose->player_va) {
        uint64_t pva = local_pose->player_va;
        int r1 = se64_coop_call_set_ghost(c, pva, 1);
        int r2 = se64_coop_call_set_not_show_stealth(c, pva, 1);
        int r3 = se64_coop_call_set_alpha(c, pva, 0.0f, 0);
        int r4 = se64_coop_call_set_god_mode(c, 1);
        int r5 = se64_coop_actor_set_essential_bit(c, pva, 1);
        if (r1 != SE64_WH_OK || r2 != SE64_WH_OK || r3 != SE64_WH_OK ||
            r4 != SE64_WH_OK || r5 != SE64_WH_OK) {
            ++anc->call_errors;
            return SE64_COOP_ACT_ERR_ENGINE_CALL;
        }
        anc->player_va = pva;
        anc->applied   = 1u;
        memcpy(anc->last_applied_pos, local_pose->pos, sizeof(anc->last_applied_pos));
        ++anc->apply_count;
    }

    if (!has_target || !target_pos || !se64_act_pos_finite_(target_pos)) {
        return SE64_COOP_ACT_OK;
    }
    if (!se64_act_pos_finite_(local_pose->pos)) return SE64_COOP_ACT_OK;

    /* Safe same-space step guard: never SetPosition across interior/exterior boundaries. */
    if (target_is_interior != local_pose->is_interior) return SE64_COOP_ACT_OK;
    if (local_pose->is_interior && target_cell_form_id != 0u &&
        target_cell_form_id != local_pose->cell_form_id) {
        return SE64_COOP_ACT_OK;
    }

    if (anc->step_interval_ns > 0u && anc->last_step_ns != 0u &&
        now_ns >= anc->last_step_ns && (now_ns - anc->last_step_ns) < anc->step_interval_ns) {
        return SE64_COOP_ACT_OK;
    }

    float dx = target_pos[0] - local_pose->pos[0];
    float dy = target_pos[1] - local_pose->pos[1];
    float dz = target_pos[2] - local_pose->pos[2];
    float dist = sqrtf(dx * dx + dy * dy + dz * dz);
    if (!isfinite(dist) || dist <= anc->hysteresis_units) {
        return SE64_COOP_ACT_OK;
    }

    float max_step = (anc->max_step_units > 0.0f) ? anc->max_step_units : SE64_COOP_ACTIVE_ANCHOR_MAX_STEP_U;
    float scale = (dist > max_step) ? (max_step / dist) : 1.0f;
    float next_pos[3] = {
        local_pose->pos[0] + dx * scale,
        local_pose->pos[1] + dy * scale,
        local_pose->pos[2] + dz * scale
    };
    if (!se64_act_pos_finite_(next_pos)) return SE64_COOP_ACT_ERR_BAD_STATE;

    if (se64_coop_call_set_position(c, anc->player_va, next_pos) != SE64_WH_OK) {
        ++anc->call_errors;
        return SE64_COOP_ACT_ERR_ENGINE_CALL;
    }
    memcpy(anc->last_applied_pos, next_pos, sizeof(anc->last_applied_pos));
    anc->last_step_ns = now_ns;
    ++anc->steps_applied;
    return SE64_COOP_ACT_OK;
}

/* ==============================================================================================
 * 9. Mirrored Quest Stage Applicator (COOP-PLAN §6.5, With Dedup Guard)
 * ============================================================================================== */

static inline int se64_act_quest_dedup_seen_(const Se64CoopActiveWorld64 *act,
                                             uint32_t quest_form_id, uint16_t stage) {
    for (uint32_t i = 0u; i < SE64_COOP_ACTIVE_QUEST_DEDUP_CAP; ++i) {
        if (act->quest_dedup[i].used &&
            act->quest_dedup[i].quest_form_id == quest_form_id &&
            act->quest_dedup[i].stage == stage) {
            return 1;
        }
    }
    return 0;
}

static inline void se64_act_quest_dedup_record_(Se64CoopActiveWorld64 *act,
                                                uint32_t quest_form_id, uint16_t stage) {
    for (uint32_t i = 0u; i < SE64_COOP_ACTIVE_QUEST_DEDUP_CAP; ++i) {
        if (act->quest_dedup[i].used && act->quest_dedup[i].quest_form_id == quest_form_id) {
            act->quest_dedup[i].stage = stage;
            return;
        }
    }
    uint32_t idx = act->quest_dedup_next % SE64_COOP_ACTIVE_QUEST_DEDUP_CAP;
    act->quest_dedup[idx].used          = 1u;
    act->quest_dedup[idx].quest_form_id = quest_form_id;
    act->quest_dedup[idx].stage         = stage;
    act->quest_dedup_next = (idx + 1u) % SE64_COOP_ACTIVE_QUEST_DEDUP_CAP;
}

static inline int se64_coop_active_apply_quest_stage64(Se64CoopActiveWorld64 *act,
                                                       SeCpu *c,
                                                       uint32_t quest_form_id,
                                                       uint16_t target_stage) {
    if (!act || !c || quest_form_id == 0u) return SE64_COOP_ACT_ERR_ARG;
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;

    if (se64_act_quest_dedup_seen_(act, quest_form_id, target_stage)) {
        ++act->stats.quest_stages_deduped;
        return SE64_COOP_ACT_OK;
    }

    Se64WhQuestState64 qs;
    if (se64_wh_read_quest_stage64(c, quest_form_id, &qs) != SE64_WH_OK || !qs.quest_va) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    if (qs.current_stage == target_stage) {
        se64_act_quest_dedup_record_(act, quest_form_id, target_stage);
        ++act->stats.quest_stages_deduped;
        return SE64_COOP_ACT_OK;
    }

    uint8_t ok = 0u;
    int rc = se64_coop_call_set_stage(c, qs.quest_va, target_stage, &ok);
    if (rc != SE64_WH_OK) {
        ++act->stats.call_errors;
        return SE64_COOP_ACT_ERR_ENGINE_CALL;
    }
    se64_act_quest_dedup_record_(act, quest_form_id, target_stage);
    ++act->stats.quest_stages_applied;
    return SE64_COOP_ACT_OK;
}

/* ==============================================================================================
 * 10. Loading / Menu-Transition Safety Guard, Unified Tick & Clean Shutdown
 * ============================================================================================== */

static inline int se64_act_ascii_ieq_(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
        if (ca != cb) return 0;
    }
    return *a == '\0' && *b == '\0';
}

/* Read-only check against Skyrim SE UI::menuStack + UI::menuMap (0x1420f7e00).
 * Returns 1 if Loading Menu / Main Menu / Fader Menu / LoadWaitSpinner / Mist Menu
 * is currently open so active PlaceAtMe/MoveTo/QueueNiNodeUpdate calls wait safely. */
static inline int se64_act_is_loading_or_transitioning_(SeCpu *c) {
    if (!c || c->error != SE_OK) return 0;
    uint64_t ui_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_WH_IMAGE_BASE + UINT64_C(0x020f7e00), &ui_va) || !ui_va) {
        return 0;
    }
    uint64_t stack_ptrs[64];
    uint32_t stack_cnt = 0u;
    uint64_t sdata = 0u;
    uint32_t ssz = 0u;
    if (se64_wh_try_load_u64(c, ui_va + 0x110u, &sdata) &&
        se64_wh_try_load_u32(c, ui_va + 0x120u, &ssz) &&
        sdata && ssz > 0u && ssz <= 64u) {
        for (uint32_t si = 0u; si < ssz; ++si) {
            uint64_t mp = 0u;
            if (se64_wh_try_load_u64(c, sdata + (uint64_t)si * 8u, &mp) && mp) {
                stack_ptrs[stack_cnt++] = mp;
            }
        }
    }
    uint32_t cap = 0u;
    uint64_t entries = 0u;
    if (!se64_wh_try_load_u32(c, ui_va + 0x134u, &cap) ||
        !se64_wh_try_load_u64(c, ui_va + 0x150u, &entries) ||
        !entries || !cap || cap > 4096u) {
        return 0;
    }
    for (uint32_t i = 0u; i < cap; ++i) {
        uint64_t ent = entries + (uint64_t)i * UINT64_C(0x20);
        uint64_t next = 0u, key_va = 0u, inst_va = 0u;
        if (!se64_wh_try_load_u64(c, ent + 0x18u, &next) || !next) continue;
        if (!se64_wh_try_load_u64(c, ent + 0x08u, &inst_va) || !inst_va) continue;
        if (stack_cnt > 0u) {
            int found = 0;
            for (uint32_t si = 0u; si < stack_cnt; ++si) {
                if (stack_ptrs[si] == inst_va) { found = 1; break; }
            }
            if (!found) continue;
        }
        if (!se64_wh_try_load_u64(c, ent + 0x00u, &key_va) || !key_va) continue;
        char name[32];
        size_t n = 0u;
        for (; n + 1u < sizeof(name); ++n) {
            uint8_t ch = 0u;
            if (!se64_wh_try_load_u8(c, key_va + (uint64_t)n, &ch) || ch == 0u) break;
            name[n] = (char)ch;
        }
        name[n] = '\0';
        if (se64_act_ascii_ieq_(name, "Loading Menu") ||
            se64_act_ascii_ieq_(name, "Main Menu") ||
            se64_act_ascii_ieq_(name, "Fader Menu") ||
            se64_act_ascii_ieq_(name, "LoadWaitSpinner") ||
            se64_act_ascii_ieq_(name, "Mist Menu")) {
            return 1;
        }
    }
    return 0;
}

static inline int se64_coop_active_tick64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    int is_authority,
    const Se64CoopInterpPose64 remote_poses[SE64_COOP_MAX_REMOTE_PLAYERS],
    const Se64CoopInterpPose64 npc_poses[SE64_COOP_MAX_MIRRORED_NPCS],
    uint64_t now_ns
) {
    if (!act || !c || !local_pose) return SE64_COOP_ACT_ERR_ARG;
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;

    /* Only run in-world once PlayerCharacter 0x14 has a loaded parent cell & AIProcess. */
    if (local_pose->form_id != UINT32_C(0x14) || !local_pose->parent_cell_va ||
        !local_pose->current_process_va) {
        return SE64_COOP_ACT_OK;
    }

    /* Never invoke active engine calls during Loading/Main/Fader menus or mid-cell-load
     * transitions (prevents sig=11 at 0x1406a67d5 when Player B loads while Player A broadcasts). */
    if (!act->skip_pins_for_synthetic_test) {
        if (se64_act_is_loading_or_transitioning_(c)) {
            act->loading_settle_until_ns = now_ns + UINT64_C(2000000000);
            return SE64_COOP_ACT_OK;
        }
        if (act->last_parent_cell_va != local_pose->parent_cell_va) {
            uint64_t prev_cell = act->last_parent_cell_va;
            act->last_parent_cell_va = local_pose->parent_cell_va;
            if (prev_cell != 0u && now_ns > 0u) {
                uint64_t settle = now_ns + UINT64_C(1500000000);
                if (settle > act->loading_settle_until_ns) act->loading_settle_until_ns = settle;
            }
        }
        if (now_ns > 0u && now_ns < act->loading_settle_until_ns) {
            return SE64_COOP_ACT_OK;
        }
    }

    if (remote_poses) {
        (void)se64_coop_active_sync_puppets64(act, c, local_pose, remote_poses, now_ns);
    }
    if (npc_poses) {
        (void)se64_coop_active_sync_npcs64(act, c, local_pose, is_authority, npc_poses, now_ns);
    }
    return SE64_COOP_ACT_OK;
}

static inline void se64_coop_active_shutdown64(Se64CoopActiveWorld64 *act, SeCpu *c) {
    if (!act) return;
    (void)se64_coop_active_despawn_all_for_save64(act, c);
    (void)se64_coop_active_restore_all_npcs64(act, c);
    (void)se64_coop_active_anchor_restore64(&act->anchor, c);
    act->enabled = 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_COOP_ACTIVE_ACTOR64_H */
