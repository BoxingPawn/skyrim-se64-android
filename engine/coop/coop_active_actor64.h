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

#define SE64_COOP_ACTIVE_MAX_ESL_SLOTS       4096u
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
#define SE64_COOP_ACTIVE_APP_WAIT_NS         UINT64_C(800000000)  /* 800 ms grace wait for CharacterAppearance before spawn */

typedef struct Se64CoopPendingAnimEvt64 {
    uint16_t event_id;
    uint16_t seq;
    uint32_t form_id;
} Se64CoopPendingAnimEvt64;

typedef struct Se64CoopPendingSpellCast64 {
    uint32_t spell_fid;
    uint32_t hand;
    uint32_t phase;
    uint32_t target_id;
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
    uint8_t  pre_spawn_app_applied;
    uint8_t  tints_applied;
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
    uint64_t app_wait_start_ns;
    uint64_t move_calls;
    uint64_t rot_calls;
    Se64CoopPuppetAnimState64    anim;
    Se64CoopEquipmentSnapshot64  applied_eq;
} Se64CoopActivePuppet64;

typedef struct Se64CoopActiveMirroredNpc64 {
    uint8_t  occupied;
    uint8_t  ai_disabled;
    uint8_t  dead_applied;
    uint8_t  dmg_initialized;
    uint32_t net_id;
    uint64_t actor_va;
    float    last_applied_pos[3];
    float    last_applied_rot[3];
    float    last_synced_dmg;
    uint64_t last_update_ns;
    uint64_t last_anim_ns;
    uint64_t last_seen_ns;
    uint64_t move_calls;
    uint64_t rot_calls;
    Se64CoopPuppetAnimState64 anim;
} Se64CoopActiveMirroredNpc64;

typedef struct Se64CoopDetectedHit64 {
    uint32_t target_net_id;
    float    damage;
} Se64CoopDetectedHit64;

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
    uint64_t npc_anim_updates;
    uint64_t npc_hits_detected;
    uint64_t npc_hits_applied;
    uint64_t npc_health_updates_applied;
    uint64_t npc_deaths_applied;
    uint64_t world_time_applies;
    uint64_t weather_applies;
    uint64_t quest_stages_applied;
    uint64_t quest_stages_deduped;
    uint64_t ref_states_applied;
    uint64_t activates_applied;
    uint64_t pickups_applied;
    uint64_t containers_synced;
    uint64_t container_items_applied;
    uint64_t group_follows_applied;
    uint64_t spells_cast_applied;
    uint64_t arrows_fired_applied;
    uint64_t checkpoints_saved;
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
    uint8_t  slot_downed[SE64_COOP_MAX_REMOTE_PLAYERS];
    uint8_t  facegen_hold_active;
    uint8_t  facegen_hold_prev;
    uint64_t facegen_hold_until_ns;

    /* Per-slot visuals targets (set from S2C 0x91..0x94, applied on live puppet 3D). */
    Se64CoopEquipmentSnapshot64  slot_target_eq[SE64_COOP_MAX_REMOTE_PLAYERS];
    uint8_t                      slot_has_eq[SE64_COOP_MAX_REMOTE_PLAYERS];
    uint32_t                     slot_eq_rev[SE64_COOP_MAX_REMOTE_PLAYERS];
    Se64CoopAppearanceSnapshot64 slot_target_app[SE64_COOP_MAX_REMOTE_PLAYERS];
    uint8_t                      slot_has_app[SE64_COOP_MAX_REMOTE_PLAYERS];
    uint32_t                     slot_app_ver[SE64_COOP_MAX_REMOTE_PLAYERS];
    char                         slot_display_name[SE64_COOP_MAX_REMOTE_PLAYERS][SE64_COOP_APPEAR_NAME_CAP];
    uint8_t                      slot_name_dirty[SE64_COOP_MAX_REMOTE_PLAYERS];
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

/* Store roster display name for a remote player slot so Skyrim's crosshair shows their real name immediately. */
static inline int se64_coop_active_set_slot_name64(
    Se64CoopActiveWorld64 *act, uint16_t slot, const char *display_name
) {
    if (!act || slot >= SE64_COOP_MAX_REMOTE_PLAYERS || !display_name || !display_name[0])
        return SE64_COOP_ACT_ERR_ARG;
    char buf[SE64_COOP_APPEAR_NAME_CAP];
    size_t n = strlen(display_name);
    if (n >= sizeof(buf)) n = sizeof(buf) - 1u;
    memcpy(buf, display_name, n);
    buf[n] = '\0';
    if (strcmp(act->slot_display_name[slot], buf) != 0) {
        memcpy(act->slot_display_name[slot], buf, n + 1u);
        act->slot_name_dirty[slot] = 1u;
    }
    return SE64_COOP_ACT_OK;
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
    act->slot_display_name[slot][0] = '\0';
    act->slot_name_dirty[slot] = 0u;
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
    uint32_t phase,
    uint32_t target_id
) {
    if (!act || slot >= SE64_COOP_MAX_REMOTE_PLAYERS || hand > 3u || phase > 2u) return;
    uint8_t n = act->slot_cast_count[slot];
    if (n < SE64_COOP_ACTIVE_PENDING_CAST_CAP) {
        act->slot_cast_q[slot][n].spell_fid = spell_fid;
        act->slot_cast_q[slot][n].hand      = hand;
        act->slot_cast_q[slot][n].phase     = phase;
        act->slot_cast_q[slot][n].target_id = target_id;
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

    /* STR/SkyMP pattern: configure the dedicated per-slot TESNPC (sex, race, weight, height,
     * skin/hair color, clean Face+HeadParts, FaceData morphs, name, defaultOutfit=NULL) BEFORE
     * CreateRefAtLocation, and spawn with bUseFaceGenPreprocessedHeads=0 so Load3D constructs
     * the exact dynamic FaceGen head & skeleton on frame 0 without destructive post-spawn SetRace! */
    int pre_configured = 0;
    if (act->pvis_pins_ok && act->slot_has_app[slot]) {
        if (se64_coop_pvis_configure_slot_npc64(c, base_va, &act->slot_target_app[slot]) == SE64_WH_OK) {
            pre_configured = 1;
            race_id        = act->slot_target_app[slot].race_form_id
                                 ? act->slot_target_app[slot].race_form_id : race_id;
            is_female      = act->slot_target_app[slot].is_female ? 1 : 0;
            ++act->pvis_stats.appearance_applies;
        }
    }
    /* Wave 25: Always apply roster display name on slot TESNPC so Skyrim crosshair shows real partner name. */
    if (act->pvis_pins_ok && slot < SE64_COOP_MAX_REMOTE_PLAYERS && act->slot_display_name[slot][0] != '\0') {
        (void)se64_coop_call_set_full_name(c, base_va, act->slot_display_name[slot]);
        act->slot_name_dirty[slot] = 0u;
    }

    uint64_t cell_va = local_pose->parent_cell_va;
    if (!cell_va) return SE64_COOP_ACT_ERR_BAD_STATE;
    uint64_t ws_va = 0u;
    if (!local_pose->is_interior) {
        (void)se64_wh_try_load_u64(c, cell_va + SE64_WH_OFF_CELL_WORLDSPACE, &ws_va);
    }

    /* Hold bUseFaceGenPreprocessedHeads=0 across spawn & async Load3D until 3D attaches (2s cap). */
    if (act->pvis_pins_ok) {
        if (!act->facegen_hold_active) {
            uint8_t prev_preproc = 1u;
            if (se64_wh_try_load_u8(c, SE64_PVIS_VA_USE_FACEGEN_PREPROC, &prev_preproc)) {
                act->facegen_hold_prev   = prev_preproc;
                act->facegen_hold_active = 1u;
            }
        }
        if (act->facegen_hold_active) {
            (void)se64_coop_try_store_u8(c, SE64_PVIS_VA_USE_FACEGEN_PREPROC, 0u);
            act->facegen_hold_until_ns = now_ns + UINT64_C(2000000000);
        }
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
    (void)se64_coop_actor_set_ignore_friendly_hits(c, refr_va, 1);
    /* Wave 25: Mark puppet as a genuine Skyrim player teammate (friendly crosshair, NPC/guard ally). */
    (void)se64_coop_call_set_player_teammate(c, refr_va, 1, 0);

    memset(p, 0, sizeof(*p));
    p->active                = 1u;
    p->ai_disabled           = 0u;
    p->restrained_set        = restr_ok;
    p->dont_move_set         = dmove_ok;
    p->safety_set            = safety_ok;
    p->is_female             = (uint8_t)is_female;
    p->appearance_applied    = pre_configured ? 1u : 0u;
    p->pre_spawn_app_applied = pre_configured ? 1u : 0u;
    p->tints_applied         = 0u;
    p->last_applied_app_ver  = pre_configured ? act->slot_app_ver[slot] : 0u;
    p->slot                  = slot;
    p->player_id             = rpose->entity_id;
    p->race_form_id          = race_id;
    p->base_form_id          = base_fid;
    p->base_npc_va           = base_va;
    p->ref_handle            = out_handle;
    p->refr_form_id          = refr_fid;
    p->refr_va               = refr_va;
    p->cell_form_id          = rpose->cell_form_id;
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

        /* Spawn if not yet active (requires SE64Coop.esp). Wait briefly (<=800 ms) for
         * CharacterAppearance so the puppet spawns with the real face/sex/race from frame 0! */
        if (!p->active) {
            if (!act->esp.found) continue;
            if (pvis_ok && !act->slot_has_app[s] && now_ns > 0u) {
                if (p->app_wait_start_ns == 0u) {
                    p->app_wait_start_ns = now_ns;
                    continue;
                }
                if (now_ns >= p->app_wait_start_ns &&
                    (now_ns - p->app_wait_start_ns) < SE64_COOP_ACTIVE_APP_WAIT_NS) {
                    continue;
                }
            }
            (void)se64_coop_active_spawn_puppet_(act, c, s, local_pose, rp, now_ns);
            continue;
        }

        /* If real appearance arrived AFTER fallback spawn OR race/sex changed, cleanly respawn
         * the puppet from its updated slot TESNPC (avoids destructive mid-life Actor::SetRace!). */
        if (pvis_ok && act->slot_has_app[s] &&
            (!p->pre_spawn_app_applied ||
             (act->slot_target_app[s].race_form_id != 0u &&
              act->slot_target_app[s].race_form_id != p->race_form_id) ||
             act->slot_target_app[s].is_female != p->is_female)) {
            (void)se64_coop_active_despawn_puppet64(act, c, s);
            (void)se64_coop_active_spawn_puppet_(act, c, s, local_pose, rp, now_ns);
            continue;
        }

        /* Fail-closed liveness check before driving transforms. */
        if (!se64_act_verify_live_puppet_(c, p)) {
            ++act->stats.puppets_lost;
            memset(p, 0, sizeof(*p));
            continue;
        }

        /* Wave 25: Keep native Skyrim crosshair name synced whenever roster display name updates. */
        if (act->pvis_pins_ok && s < SE64_COOP_MAX_REMOTE_PLAYERS &&
            act->slot_name_dirty[s] && act->slot_display_name[s][0] != '\0' && p->base_npc_va != 0u) {
            if (se64_coop_call_set_full_name(c, p->base_npc_va, act->slot_display_name[s]) == SE64_WH_OK) {
                act->slot_name_dirty[s] = 0u;
            }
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
                    if (se64_coop_call_actor_force_position(c, p->refr_va, rp->pos) == SE64_WH_OK) {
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

        /* Apply live Appearance tweaks, Skin/Hair tints, Equipment, AnimGraph & Spell Casts once 3D is loaded. */
        if (pvis_ok && se64_coop_pvis_get_current_3d64(c, p->refr_va) != 0u) {
            if (act->slot_has_app[s] &&
                (!p->appearance_applied || p->last_applied_app_ver != act->slot_app_ver[s])) {
                int arc = se64_coop_pvis_apply_appearance64(
                    c, p->refr_va, p->base_npc_va, &act->slot_target_app[s], &act->pvis_stats
                );
                if (arc == SE64_WH_OK) {
                    p->appearance_applied   = 1u;
                    p->tints_applied        = 1u;
                    p->last_applied_app_ver = act->slot_app_ver[s];
                    p->race_form_id         = act->slot_target_app[s].race_form_id;
                    p->is_female            = act->slot_target_app[s].is_female;
                    p->has_applied_eq       = 0u; /* Re-attach gear cleanly on rebuilt 3D NiNode */
                    memset(&p->applied_eq, 0, sizeof(p->applied_eq));
                }
            } else if (act->slot_has_app[s] && p->pre_spawn_app_applied && !p->tints_applied) {
                /* Synchronous main-thread FaceGen rebuild with bUseFaceGenPreprocessedHeads=0
                 * guarantees zero dark-face even if initial Load3D ran after CreateRefAtLocation. */
                if (se64_coop_call_queue_ninode_update_nodarkface(c, p->refr_va, 1) == SE64_WH_OK) {
                    ++act->pvis_stats.ninode_updates;
                }
                se64_coop_pvis_apply_tint_colors64(c, p->refr_va, &act->slot_target_app[s]);
                p->tints_applied  = 1u;
                p->has_applied_eq = 0u; /* Attach all armor/weapons cleanly right after rebuild */
                memset(&p->applied_eq, 0, sizeof(p->applied_eq));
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
            /* Authoritative downed bleedout pose from roster state (even if U0 bool_mask lagged). */
            {
                uint8_t want_down = act->slot_downed[s] ? 1u : 0u;
                if (want_down != p->anim.last_bleeding_out) {
                    uint8_t ok_bl = 0u;
                    (void)se64_coop_call_notify_anim_graph(
                        c, p->refr_va, want_down ? "BleedoutStart" : "BleedoutStop", &ok_bl
                    );
                    p->anim.last_bleeding_out = want_down;
                    ++p->anim.events_fired;
                }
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
                int sc_rc = se64_coop_pvis_apply_spell_cast64(
                    c, p->refr_va, sc->spell_fid, sc->hand, sc->phase,
                    sc->target_id, p->applied_eq.right_form_id
                );
                if (sc_rc == SE64_WH_OK && sc->phase == 1u) {
                    if (sc->hand == 2u) ++act->stats.arrows_fired_applied;
                    else ++act->stats.spells_cast_applied;
                }
                ++p->anim.events_fired;
            }
            act->slot_cast_count[s] = 0u;
        }
    }

    /* Release bUseFaceGenPreprocessedHeads hold once all active puppets have 3D attached or 2s elapsed. */
    if (act->facegen_hold_active && act->pvis_pins_ok) {
        int any_waiting_3d = 0;
        for (uint16_t s = 0u; s < SE64_COOP_MAX_REMOTE_PLAYERS; ++s) {
            if (act->puppets[s].active && act->puppets[s].refr_va &&
                se64_coop_pvis_get_current_3d64(c, act->puppets[s].refr_va) == 0u) {
                any_waiting_3d = 1;
                break;
            }
        }
        if (!any_waiting_3d || (now_ns > 0u && now_ns >= act->facegen_hold_until_ns)) {
            (void)se64_coop_try_store_u8(c, SE64_PVIS_VA_USE_FACEGEN_PREPROC, act->facegen_hold_prev);
            act->facegen_hold_active = 0u;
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
            int r1 = se64_coop_call_set_restrained(c, e->actor_va, 0);
            int r2 = se64_coop_call_set_dont_move(c, e->actor_va, 0);
            int r3 = se64_coop_call_enable_ai(c, e->actor_va, 1);
            if (r1 == SE64_WH_OK && r2 == SE64_WH_OK && r3 == SE64_WH_OK) {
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

        /* Read current lifeState so dead/dying NPCs ragdoll cleanly instead of sliding upright. */
        uint32_t cur_as1 = 0u;
        uint8_t cur_life = SE64_COOP_LIFE_ALIVE;
        if (se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_ACTOR_STATE1, &cur_as1)) {
            cur_life = (uint8_t)((cur_as1 & SE64_WH_AS1_LIFESTATE_MASK) >> 21);
        }
        int remote_dead = ((np->flags & (1u << 6)) != 0u); /* SE64_COOP_U0_FLAG_DEAD */
        int local_dead  = (cur_life == SE64_COOP_LIFE_DYING || cur_life == SE64_COOP_LIFE_DEAD);
        if (remote_dead) {
            if (!local_dead && !e->dead_applied) {
                if (e->ai_disabled) {
                    (void)se64_coop_call_set_restrained(c, actor_va, 0);
                    (void)se64_coop_call_set_dont_move(c, actor_va, 0);
                    (void)se64_coop_call_enable_ai(c, actor_va, 1);
                    e->ai_disabled = 0u;
                    ++act->stats.npcs_ai_restored;
                }
                if (se64_coop_call_kill_impl(c, actor_va, 0u, 0.0f, 0, 0) == SE64_WH_OK) {
                    e->dead_applied = 1u;
                    ++act->stats.npc_deaths_applied;
                } else {
                    ++act->stats.call_errors;
                }
            } else if (local_dead) {
                e->dead_applied = 1u;
            }
            continue;
        }
        if (local_dead) {
            /* Authority still reports alive; do not yank dead corpse around until reconciled. */
            continue;
        }

        /* Keep AI enabled so Havok skeleton bones animate smoothly, while SetRestrained(1)+
         * SetDontMove(1) locks autonomous pathing/combat packages (proven 0.0000u drift). */
        if (!e->ai_disabled) {
            int r1 = se64_coop_call_enable_ai(c, actor_va, 1);
            int r2 = se64_coop_call_set_restrained(c, actor_va, 1);
            int r3 = se64_coop_call_set_dont_move(c, actor_va, 1);
            if (r1 == SE64_WH_OK && r2 == SE64_WH_OK && r3 == SE64_WH_OK) {
                e->ai_disabled = 1u;
                ++act->stats.npcs_ai_disabled;
            } else {
                ++act->stats.call_errors;
                continue;
            }
        }

        /* Seed local health damage baseline once so guest hit detection only reports new hits. */
        if (!e->dmg_initialized) {
            float cur_dmg = 0.0f;
            if (se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 8u, &cur_dmg) &&
                isfinite(cur_dmg)) {
                e->last_synced_dmg = cur_dmg;
                e->dmg_initialized = 1u;
            }
        }

        /* Rate-bound smooth ForcePosition + SetAngle. */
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
            if (se64_coop_call_actor_force_position(c, actor_va, np->pos) == SE64_WH_OK) {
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

        /* Drive Havok locomotion & stance graph vars on living mirrored NPCs (30 Hz cap). */
        if (e->last_anim_ns == 0u || now_ns < e->last_anim_ns ||
            (now_ns - e->last_anim_ns) >= UINT64_C(33333333)) {
            if (se64_coop_pvis_apply_puppet_anim64(c, actor_va, &e->anim, np, now_ns) == SE64_WH_OK) {
                ++act->stats.npc_anim_updates;
            }
            e->last_anim_ns = now_ns;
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
 * 7b. Shared Combat: Guest Hit Detection + Authority Hit Application + Health/Death Reconciliation
 * ============================================================================================== */

/* Guest: scan tracked mirrored NPCs for local damage drops (AVMOD_HEALTH.dmg becoming more negative)
 * so guest attacks are reported via C2S HitRequest without echoing authority updates. */
static inline uint32_t se64_coop_active_poll_guest_npc_hits64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    Se64CoopDetectedHit64 *out_hits,
    uint32_t max_hits
) {
    if (!act || !act->enabled || !c || !out_hits || max_hits == 0u) return 0u;
    uint32_t found = 0u;
    for (uint32_t k = 0u; k < SE64_COOP_MAX_MIRRORED_NPCS && found < max_hits; ++k) {
        Se64CoopActiveMirroredNpc64 *e = &act->npcs[k];
        if (!e->occupied || e->dead_applied || !e->actor_va || e->net_id == 0u) continue;
        if (se64_coop_validate_actor64(c, e->actor_va) != SE64_WH_OK) continue;
        float cur_dmg = 0.0f;
        if (!se64_wh_try_load_f32(c, e->actor_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 8u, &cur_dmg) ||
            !isfinite(cur_dmg)) {
            continue;
        }
        if (!e->dmg_initialized) {
            e->last_synced_dmg = cur_dmg;
            e->dmg_initialized = 1u;
            continue;
        }
        if (cur_dmg < e->last_synced_dmg - 0.5f) {
            float delta = e->last_synced_dmg - cur_dmg;
            if (delta > 50000.0f) delta = 50000.0f;
            out_hits[found].target_net_id = e->net_id;
            out_hits[found].damage        = delta;
            ++found;
            ++act->stats.npc_hits_detected;
            e->last_synced_dmg = cur_dmg;
        } else if (cur_dmg > e->last_synced_dmg + 0.5f) {
            /* Track natural regeneration so future hits still register cleanly. */
            e->last_synced_dmg = cur_dmg;
        }
    }
    return found;
}

/* Helper: read live actor health (cur, max) & dead bit from AVMOD_HEALTH + ActorState1. */
static inline int se64_coop_active_read_npc_health64(
    SeCpu *c, uint64_t actor_va, float *cur_hp_out, float *max_hp_out, uint8_t *dead_out
) {
    if (!c || !actor_va || !cur_hp_out || !max_hp_out) return SE64_WH_ERR_ARG;
    float perm = 0.0f, temp = 0.0f, dmg = 0.0f;
    uint32_t as1 = 0u;
    if (!se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 0u, &perm) ||
        !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 4u, &temp) ||
        !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 8u, &dmg) ||
        !se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_ACTOR_STATE1, &as1)) {
        return SE64_WH_ERR_MEMORY;
    }
    if (!isfinite(perm)) perm = 0.0f;
    if (!isfinite(temp)) temp = 0.0f;
    if (!isfinite(dmg))  dmg  = 0.0f;
    float max_hp = 100.0f + perm + temp;
    if (max_hp < 1.0f) max_hp = 100.0f;
    float cur_hp = (dmg < 0.0f) ? (max_hp + dmg) : max_hp;
    if (cur_hp < 0.0f) cur_hp = 0.0f;
    uint8_t ls = (uint8_t)((as1 & SE64_WH_AS1_LIFESTATE_MASK) >> 21);
    uint8_t dead = (ls == SE64_COOP_LIFE_DYING || ls == SE64_COOP_LIFE_DEAD) ? 1u : 0u;
    if (dead) cur_hp = 0.0f;
    *cur_hp_out = cur_hp;
    *max_hp_out = max_hp;
    if (dead_out) *dead_out = dead;
    return SE64_WH_OK;
}

/* Authority: apply a guest HitRequest against a live non-player NPC via RestoreActorValue. */
static inline int se64_coop_active_apply_hit_request64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    uint32_t target_net_id,
    float damage,
    float *cur_hp_out,
    float *max_hp_out,
    uint8_t *killed_out
) {
    if (killed_out) *killed_out = 0u;
    if (!act || !c || !target_net_id || !isfinite(damage) || damage <= 0.0f) return SE64_COOP_ACT_ERR_ARG;
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;
    if (target_net_id == UINT32_C(0x00000014)) return SE64_COOP_ACT_ERR_ARG;

    uint64_t actor_va = 0u;
    if (se64_wh_lookup_form64(c, target_net_id, &actor_va) != SE64_WH_OK || !actor_va) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    if (local_pose && actor_va == local_pose->player_va) return SE64_COOP_ACT_ERR_ARG;
    if (se64_act_is_own_puppet_(act, actor_va, target_net_id)) return SE64_COOP_ACT_ERR_ARG;
    if (se64_coop_validate_actor64(c, actor_va) != SE64_WH_OK) return SE64_COOP_ACT_ERR_BAD_STATE;

    float cur_hp = 100.0f, max_hp = 100.0f;
    uint8_t was_dead = 0u;
    if (se64_coop_active_read_npc_health64(c, actor_va, &cur_hp, &max_hp, &was_dead) != SE64_WH_OK) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    if (was_dead) {
        if (cur_hp_out) *cur_hp_out = 0.0f;
        if (max_hp_out) *max_hp_out = max_hp;
        return SE64_COOP_ACT_OK;
    }

    float clamped_dmg = damage > 50000.0f ? 50000.0f : damage;
    if (se64_coop_call_restore_actor_value(c, actor_va, 2u, SE64_WH_AV_HEALTH, -clamped_dmg) != SE64_WH_OK) {
        ++act->stats.call_errors;
        return SE64_COOP_ACT_ERR_ENGINE_CALL;
    }
    ++act->stats.npc_hits_applied;

    uint8_t now_dead = 0u;
    (void)se64_coop_active_read_npc_health64(c, actor_va, &cur_hp, &max_hp, &now_dead);
    if (!now_dead && cur_hp <= 0.01f) {
        uint64_t killer_va = local_pose ? local_pose->player_va : 0u;
        if (se64_coop_call_kill_impl(c, actor_va, killer_va, clamped_dmg, 1, 0) == SE64_WH_OK) {
            now_dead = 1u;
            cur_hp   = 0.0f;
        }
    }
    if (cur_hp_out) *cur_hp_out = cur_hp;
    if (max_hp_out) *max_hp_out = max_hp;
    if (killed_out) *killed_out = now_dead;
    return SE64_COOP_ACT_OK;
}

/* Guest: apply authoritative HealthUpdate to a mirrored NPC without triggering a hit-report echo. */
static inline int se64_coop_active_apply_health_update64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    uint32_t target_net_id,
    float health,
    float health_max
) {
    if (!act || !c || !target_net_id || !isfinite(health) || !isfinite(health_max) || health_max <= 0.0f) {
        return SE64_COOP_ACT_ERR_ARG;
    }
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;
    if (target_net_id == UINT32_C(0x00000014)) return SE64_COOP_ACT_ERR_ARG;

    uint64_t actor_va = 0u;
    if (se64_wh_lookup_form64(c, target_net_id, &actor_va) != SE64_WH_OK || !actor_va) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    if (local_pose && actor_va == local_pose->player_va) return SE64_COOP_ACT_ERR_ARG;
    if (se64_act_is_own_puppet_(act, actor_va, target_net_id)) return SE64_COOP_ACT_ERR_ARG;
    if (se64_coop_validate_actor64(c, actor_va) != SE64_WH_OK) return SE64_COOP_ACT_ERR_BAD_STATE;

    float perm = 0.0f, temp = 0.0f, cur_dmg = 0.0f;
    if (!se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 0u, &perm) ||
        !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 4u, &temp) ||
        !se64_wh_try_load_f32(c, actor_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 8u, &cur_dmg)) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    float local_max = 100.0f + (isfinite(perm) ? perm : 0.0f) + (isfinite(temp) ? temp : 0.0f);
    if (local_max < 1.0f) local_max = health_max;
    float ratio = health / health_max;
    if (ratio < 0.0f) ratio = 0.0f;
    if (ratio > 1.0f) ratio = 1.0f;
    float desired_dmg = -local_max * (1.0f - ratio);
    if (desired_dmg > -0.001f) desired_dmg = 0.0f;

    /* Update tracked baseline BEFORE mutating AVMOD_HEALTH so guest hit detection never echoes! */
    for (uint32_t k = 0u; k < SE64_COOP_MAX_MIRRORED_NPCS; ++k) {
        if (act->npcs[k].occupied && act->npcs[k].net_id == target_net_id) {
            act->npcs[k].last_synced_dmg = desired_dmg;
            act->npcs[k].dmg_initialized = 1u;
            break;
        }
    }

    float delta = desired_dmg - (isfinite(cur_dmg) ? cur_dmg : 0.0f);
    if (fabsf(delta) > 0.5f) {
        if (se64_coop_call_restore_actor_value(c, actor_va, 2u, SE64_WH_AV_HEALTH, delta) != SE64_WH_OK) {
            (void)se64_coop_try_store_f32(c, actor_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 8u, desired_dmg);
        }
        ++act->stats.npc_health_updates_applied;
    }
    return SE64_COOP_ACT_OK;
}

/* Guest: apply authoritative Death to a mirrored NPC (release restrain + KillImpl). */
static inline int se64_coop_active_apply_death64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    uint32_t target_net_id
) {
    if (!act || !c || !target_net_id) return SE64_COOP_ACT_ERR_ARG;
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;
    if (target_net_id == UINT32_C(0x00000014)) return SE64_COOP_ACT_ERR_ARG;

    uint64_t actor_va = 0u;
    if (se64_wh_lookup_form64(c, target_net_id, &actor_va) != SE64_WH_OK || !actor_va) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    if (local_pose && actor_va == local_pose->player_va) return SE64_COOP_ACT_ERR_ARG;
    if (se64_act_is_own_puppet_(act, actor_va, target_net_id)) return SE64_COOP_ACT_ERR_ARG;
    if (se64_coop_validate_actor64(c, actor_va) != SE64_WH_OK) return SE64_COOP_ACT_ERR_BAD_STATE;

    Se64CoopActiveMirroredNpc64 *tracked = NULL;
    for (uint32_t k = 0u; k < SE64_COOP_MAX_MIRRORED_NPCS; ++k) {
        if (act->npcs[k].occupied && act->npcs[k].net_id == target_net_id) {
            tracked = &act->npcs[k];
            break;
        }
    }

    uint32_t as1 = 0u;
    uint8_t ls = SE64_COOP_LIFE_ALIVE;
    if (se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_ACTOR_STATE1, &as1)) {
        ls = (uint8_t)((as1 & SE64_WH_AS1_LIFESTATE_MASK) >> 21);
    }
    if (ls == SE64_COOP_LIFE_DYING || ls == SE64_COOP_LIFE_DEAD) {
        if (tracked) tracked->dead_applied = 1u;
        return SE64_COOP_ACT_OK;
    }

    if (tracked && tracked->ai_disabled) {
        (void)se64_coop_call_set_restrained(c, actor_va, 0);
        (void)se64_coop_call_set_dont_move(c, actor_va, 0);
        (void)se64_coop_call_enable_ai(c, actor_va, 1);
        tracked->ai_disabled = 0u;
        ++act->stats.npcs_ai_restored;
    }
    if (se64_coop_call_kill_impl(c, actor_va, 0u, 0.0f, 0, 0) != SE64_WH_OK) {
        ++act->stats.call_errors;
        return SE64_COOP_ACT_ERR_ENGINE_CALL;
    }
    if (tracked) tracked->dead_applied = 1u;
    ++act->stats.npc_deaths_applied;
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
 * 9b. Shared World-Object Sync: Doors, Locks, Activators & World Pickups
 * ============================================================================================== */

/* Skyrim SE base-form FormTypes eligible for world-ref sync (never ACHR/NPCs/statics). */
static inline int se64_act_is_pickupable_base_type_(uint8_t bt) {
    switch (bt) {
    case 0x1au: /* ARMO */
    case 0x1bu: /* BOOK */
    case 0x1eu: /* INGR */
    case 0x20u: /* MISC */
    case 0x29u: /* WEAP */
    case 0x2au: /* AMMO */
    case 0x2du: /* KEYM */
    case 0x2eu: /* ALCH */
    case 0x34u: /* SLGM */
        return 1;
    default:
        return 0;
    }
}

static inline int se64_act_is_syncable_ref_base_type_(uint8_t bt) {
    if (bt == 0x1du /* DOOR */ || bt == 0x18u /* ACTI */ || bt == 0x1cu /* CONT */) return 1;
    return se64_act_is_pickupable_base_type_(bt);
}

/* Safely validate a non-actor TESObjectREFR (FormType == 0x3d) and read its base FormType. */
static inline int se64_act_validate_world_refr_(
    SeCpu *c, uint64_t refr_va, uint8_t *base_type_out
) {
    if (!c || c->error != SE_OK || !refr_va) return SE64_WH_ERR_ARG;
    uint8_t ftype = 0u;
    if (!se64_wh_try_load_u8(c, refr_va + SE64_WH_OFF_FORM_TYPE, &ftype)) {
        return SE64_WH_ERR_MEMORY;
    }
    if (ftype != SE64_WH_FORMTYPE_REFR) return SE64_WH_ERR_BAD_TYPE;
    uint64_t base_va = 0u;
    uint8_t  btype   = 0u;
    if (!se64_wh_try_load_u64(c, refr_va + SE64_WH_OFF_REFR_BASE_FORM, &base_va) || !base_va ||
        !se64_wh_try_load_u8(c, base_va + SE64_WH_OFF_FORM_TYPE, &btype)) {
        return SE64_WH_ERR_MEMORY;
    }
    if (base_type_out) *base_type_out = btype;
    return SE64_WH_OK;
}

/* Read live enabled/deleted/lock_level/open_state/pos of a validated world TESObjectREFR. */
static inline int se64_coop_active_read_ref_state64(
    SeCpu *c,
    uint64_t refr_va,
    uint8_t base_type,
    uint8_t *enabled_out,
    uint8_t *deleted_out,
    uint8_t *lock_level_out,
    uint16_t *open_state_out,
    float pos_out[3]
) {
    if (!c || !refr_va) return SE64_WH_ERR_ARG;
    uint32_t fflags = 0u;
    float p[3] = { 0.0f, 0.0f, 0.0f };
    if (!se64_wh_try_load_u32(c, refr_va + SE64_WH_OFF_FORM_FLAGS, &fflags) ||
        !se64_wh_try_load_f32(c, refr_va + SE64_WH_OFF_REFR_POSITION + 0u, &p[0]) ||
        !se64_wh_try_load_f32(c, refr_va + SE64_WH_OFF_REFR_POSITION + 4u, &p[1]) ||
        !se64_wh_try_load_f32(c, refr_va + SE64_WH_OFF_REFR_POSITION + 8u, &p[2])) {
        return SE64_WH_ERR_MEMORY;
    }
    uint8_t deleted = (fflags & SE64_COOP_FORMFLAG_DELETED) ? 1u : 0u;
    uint8_t enabled = ((fflags & SE64_COOP_FORMFLAG_DISABLED) == 0u && !deleted) ? 1u : 0u;
    uint8_t lock_lvl = 0u;
    uint16_t os16 = 0u;

    if (c->dispatch && enabled && !deleted) {
        if (base_type == 0x1du /* DOOR */ || base_type == 0x1cu /* CONT */) {
            uint8_t is_lck = 0u, lvl = 0u;
            if (se64_coop_call_get_lock(c, refr_va, &is_lck, &lvl) == SE64_WH_OK) {
                lock_lvl = is_lck ? (lvl ? lvl : 1u) : 0u;
            }
        }
        if (base_type == 0x1du /* DOOR */ || base_type == 0x18u /* ACTI */) {
            uint32_t os = 0u;
            if (se64_coop_call_get_open_state(c, refr_va, &os) == SE64_WH_OK && os <= 4u) {
                os16 = (uint16_t)os;
            }
        }
    }

    if (enabled_out)    *enabled_out    = enabled;
    if (deleted_out)    *deleted_out    = deleted;
    if (lock_level_out) *lock_level_out = lock_lvl;
    if (open_state_out) *open_state_out = os16;
    if (pos_out) {
        pos_out[0] = isfinite(p[0]) ? p[0] : 0.0f;
        pos_out[1] = isfinite(p[1]) ? p[1] : 0.0f;
        pos_out[2] = isfinite(p[2]) ? p[2] : 0.0f;
    }
    return SE64_WH_OK;
}

/* Guest/Peer: apply authoritative RefState (enabled/disabled, lock, door/activator open state). */
static inline int se64_coop_active_apply_ref_state64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    uint32_t ref_form_id,
    uint8_t enabled,
    uint8_t deleted,
    uint8_t lock_level,
    uint16_t open_state
) {
    (void)local_pose;
    if (!act || !c || ref_form_id == 0u || ref_form_id == UINT32_C(0x00000014)) {
        return SE64_COOP_ACT_ERR_ARG;
    }
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;

    uint64_t refr_va = 0u;
    if (se64_wh_lookup_form64(c, ref_form_id, &refr_va) != SE64_WH_OK || !refr_va) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    uint8_t base_type = 0u;
    if (se64_act_validate_world_refr_(c, refr_va, &base_type) != SE64_WH_OK ||
        !se64_act_is_syncable_ref_base_type_(base_type)) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }

    uint32_t fflags = 0u;
    if (!se64_wh_try_load_u32(c, refr_va + SE64_WH_OFF_FORM_FLAGS, &fflags)) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    uint8_t cur_deleted  = (fflags & SE64_COOP_FORMFLAG_DELETED) ? 1u : 0u;
    uint8_t cur_disabled = (fflags & SE64_COOP_FORMFLAG_DISABLED) ? 1u : 0u;
    int mutated = 0;

    if ((deleted || !enabled) && !cur_disabled && !cur_deleted) {
        if (se64_coop_call_disable(c, refr_va) == SE64_WH_OK) {
            mutated = 1;
        } else {
            ++act->stats.call_errors;
        }
    } else if (enabled && !deleted && cur_disabled && !cur_deleted) {
        if (se64_coop_call_enable(c, refr_va) == SE64_WH_OK) {
            mutated = 1;
        } else {
            ++act->stats.call_errors;
        }
    }

    if (enabled && !deleted && !cur_deleted) {
        if (base_type == 0x1du /* DOOR */ || base_type == 0x1cu /* CONT */) {
            uint8_t cur_locked = 0u;
            if (se64_coop_call_get_lock(c, refr_va, &cur_locked, NULL) == SE64_WH_OK) {
                uint8_t want_locked = (lock_level > 0u) ? 1u : 0u;
                if (cur_locked != want_locked) {
                    if (se64_coop_call_set_lock(c, refr_va, want_locked ? 1 : 0) == SE64_WH_OK) {
                        mutated = 1;
                    } else {
                        ++act->stats.call_errors;
                    }
                }
            }
        }
        if ((base_type == 0x1du /* DOOR */ || base_type == 0x18u /* ACTI */) &&
            open_state >= 1u && open_state <= 4u) {
            uint32_t cur_os = 0u;
            if (se64_coop_call_get_open_state(c, refr_va, &cur_os) == SE64_WH_OK &&
                cur_os >= 1u && cur_os <= 4u) {
                int cur_open  = (cur_os == 1u || cur_os == 2u) ? 1 : 0;
                int want_open = (open_state == 1u || open_state == 2u) ? 1 : 0;
                if (cur_open != want_open) {
                    if (se64_coop_call_set_open(c, refr_va, want_open) == SE64_WH_OK) {
                        mutated = 1;
                    } else {
                        ++act->stats.call_errors;
                    }
                }
            }
        }
    }

    if (mutated) ++act->stats.ref_states_applied;
    return SE64_COOP_ACT_OK;
}

/* Authority: apply guest ActivateRequest (kind: 1=open, 2=close, 3=unlock, 4=activate)
 * and return resulting RefState fields for authoritative durable delta broadcast. */
static inline int se64_coop_active_apply_activate_request64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    uint32_t ref_form_id,
    uint32_t kind,
    uint8_t *out_enabled,
    uint8_t *out_deleted,
    uint8_t *out_lock_level,
    uint16_t *out_open_state,
    float out_pos[3]
) {
    if (!act || !c || ref_form_id == 0u || ref_form_id == UINT32_C(0x00000014)) {
        return SE64_COOP_ACT_ERR_ARG;
    }
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;

    uint64_t refr_va = 0u;
    if (se64_wh_lookup_form64(c, ref_form_id, &refr_va) != SE64_WH_OK || !refr_va) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    uint8_t base_type = 0u;
    if (se64_act_validate_world_refr_(c, refr_va, &base_type) != SE64_WH_OK ||
        !se64_act_is_syncable_ref_base_type_(base_type)) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }

    int rc = SE64_WH_OK;
    if (kind == 1u || kind == 2u) {
        rc = se64_coop_call_set_open(c, refr_va, (kind == 1u) ? 1 : 0);
    } else if (kind == 3u) {
        rc = se64_coop_call_set_lock(c, refr_va, 0);
    } else if (kind == 4u) {
        uint64_t act_va = (local_pose && local_pose->player_va) ? local_pose->player_va : 0u;
        if (act_va) rc = se64_coop_call_activate_ref(c, refr_va, act_va, 1);
    } else {
        return SE64_COOP_ACT_ERR_ARG;
    }
    if (rc != SE64_WH_OK) {
        ++act->stats.call_errors;
        return SE64_COOP_ACT_ERR_ENGINE_CALL;
    }
    ++act->stats.activates_applied;
    (void)se64_coop_active_read_ref_state64(
        c, refr_va, base_type, out_enabled, out_deleted, out_lock_level, out_open_state, out_pos
    );
    return SE64_COOP_ACT_OK;
}

/* Authority: apply guest PickupRequest -> disable world item reference so it vanishes for all peers. */
static inline int se64_coop_active_apply_pickup_request64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    uint32_t ref_form_id,
    float out_pos[3]
) {
    (void)local_pose;
    if (!act || !c || ref_form_id == 0u || ref_form_id == UINT32_C(0x00000014)) {
        return SE64_COOP_ACT_ERR_ARG;
    }
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;

    uint64_t refr_va = 0u;
    if (se64_wh_lookup_form64(c, ref_form_id, &refr_va) != SE64_WH_OK || !refr_va) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    uint8_t base_type = 0u;
    if (se64_act_validate_world_refr_(c, refr_va, &base_type) != SE64_WH_OK ||
        !se64_act_is_pickupable_base_type_(base_type)) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }

    if (out_pos) {
        out_pos[0] = out_pos[1] = out_pos[2] = 0.0f;
        (void)se64_wh_try_load_f32(c, refr_va + SE64_WH_OFF_REFR_POSITION + 0u, &out_pos[0]);
        (void)se64_wh_try_load_f32(c, refr_va + SE64_WH_OFF_REFR_POSITION + 4u, &out_pos[1]);
        (void)se64_wh_try_load_f32(c, refr_va + SE64_WH_OFF_REFR_POSITION + 8u, &out_pos[2]);
    }
    uint32_t fflags = 0u;
    if (!se64_wh_try_load_u32(c, refr_va + SE64_WH_OFF_FORM_FLAGS, &fflags)) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    if ((fflags & (SE64_COOP_FORMFLAG_DISABLED | SE64_COOP_FORMFLAG_DELETED)) == 0u) {
        if (se64_coop_call_disable(c, refr_va) != SE64_WH_OK) {
            ++act->stats.call_errors;
            return SE64_COOP_ACT_ERR_ENGINE_CALL;
        }
        ++act->stats.pickups_applied;
    }
    return SE64_COOP_ACT_OK;
}

/* ==============================================================================================
 * 9c. Shared Container / Corpse Loot Sync & Load-Door Group Follow (Wave 17)
 * ============================================================================================== */

/* Read ExtraContainerChanges::entryList (item_fid -> aggregated countDelta) on any REFR/corpse. */
static inline int se64_coop_active_read_container_inv64(
    SeCpu *c,
    uint64_t refr_va,
    uint32_t out_fids[64],
    int32_t out_cnts[64],
    uint32_t *out_n
) {
    if (!c || !refr_va || !out_fids || !out_cnts || !out_n) return SE64_WH_ERR_ARG;
    *out_n = 0u;
    uint64_t inv = se64_coop_pvis_find_inv_changes64(c, refr_va);
    if (!inv) return SE64_WH_OK; /* No ExtraContainerChanges yet = 0 deltas */
    uint64_t node = 0u;
    if (!se64_wh_try_load_u64(c, inv + SE64_PVIS_OFF_INVCHANGES_ENTRIES, &node)) {
        return SE64_WH_ERR_MEMORY;
    }

    uint32_t n = 0u;
    for (uint32_t step = 0u; node != 0u && step < 256u; ++step) {
        uint64_t entry = 0u, next = 0u;
        if (!se64_wh_try_load_u64(c, node + 0u, &entry)) break;
        if (entry) {
            uint64_t obj = 0u;
            uint32_t fid = 0u, raw_cnt = 0u;
            uint8_t  ft  = 0u;
            if (se64_wh_try_load_u64(c, entry + SE64_PVIS_OFF_INVENTRY_OBJECT, &obj) && obj &&
                se64_wh_try_load_u32(c, obj + SE64_WH_OFF_FORM_ID, &fid) && fid != 0u &&
                se64_wh_try_load_u8(c, obj + SE64_WH_OFF_FORM_TYPE, &ft) &&
                (se64_act_is_pickupable_base_type_(ft) || ft == 0x17u /* SCRL */ || ft == 0x1fu /* LIGH */) &&
                se64_wh_try_load_u32(c, entry + SE64_PVIS_OFF_INVENTRY_COUNT, &raw_cnt)) {
                int32_t cnt = (int32_t)raw_cnt;
                int found = -1;
                for (uint32_t k = 0u; k < n; ++k) {
                    if (out_fids[k] == fid) { found = (int)k; break; }
                }
                if (found >= 0) {
                    out_cnts[found] += cnt;
                } else if (n < 64u) {
                    out_fids[n] = fid;
                    out_cnts[n] = cnt;
                    ++n;
                }
            }
        }
        if (!se64_wh_try_load_u64(c, node + 8u, &next)) break;
        node = next;
    }
    *out_n = n;
    return SE64_WH_OK;
}

/* Apply a batch of signed item deltas (+add / -remove) to a shared container or corpse. */
static inline int se64_coop_active_apply_container_delta64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    uint32_t container_fid,
    const uint32_t *item_fids,
    const int32_t *item_deltas,
    uint32_t item_count,
    uint32_t *applied_out
) {
    if (applied_out) *applied_out = 0u;
    if (!act || !c || !container_fid || !item_fids || !item_deltas || item_count == 0u || item_count > 32u) {
        return SE64_COOP_ACT_ERR_ARG;
    }
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;
    if (container_fid == UINT32_C(0x00000014)) return SE64_COOP_ACT_ERR_ARG;

    uint64_t cont_va = 0u;
    if (se64_wh_lookup_form64(c, container_fid, &cont_va) != SE64_WH_OK || !cont_va) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    if (local_pose && cont_va == local_pose->player_va) return SE64_COOP_ACT_ERR_ARG;
    if (se64_act_is_own_puppet_(act, cont_va, container_fid)) return SE64_COOP_ACT_ERR_ARG;

    uint8_t ftype = 0u;
    if (!se64_wh_try_load_u8(c, cont_va + SE64_WH_OFF_FORM_TYPE, &ftype) ||
        (ftype != SE64_WH_FORMTYPE_REFR && ftype != SE64_WH_FORMTYPE_ACHR)) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }

    uint32_t applied = 0u;
    for (uint32_t i = 0u; i < item_count; ++i) {
        uint32_t ifid = item_fids[i];
        int32_t  d    = item_deltas[i];
        if (!ifid || d == 0) continue;
        uint64_t item_va = 0u;
        if (se64_wh_lookup_form64(c, ifid, &item_va) != SE64_WH_OK || !item_va) continue;
        if (d > 0) {
            int32_t cnt = (d > 100000) ? 100000 : d;
            if (se64_coop_call_add_item(c, cont_va, item_va, cnt) == SE64_WH_OK) {
                ++applied;
                ++act->stats.container_items_applied;
            } else {
                ++act->stats.call_errors;
            }
        } else {
            int32_t cnt = (d < -100000) ? 100000 : -d;
            if (se64_coop_call_remove_item(c, cont_va, item_va, cnt) == SE64_WH_OK) {
                ++applied;
                ++act->stats.container_items_applied;
            } else {
                ++act->stats.call_errors;
            }
        }
    }
    if (applied > 0u) ++act->stats.containers_synced;
    if (applied_out) *applied_out = applied;
    return SE64_COOP_ACT_OK;
}

/* Follow party leader to target cell + position via native TESObjectREFR::MoveTo_Impl. */
static inline int se64_coop_active_follow_group64(
    Se64CoopActiveWorld64 *act,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    uint32_t target_cell_fid,
    const float target_pos[3]
) {
    if (!act || !c || !local_pose || !local_pose->player_va || !target_cell_fid || !target_pos) {
        return SE64_COOP_ACT_ERR_ARG;
    }
    if (!se64_act_pos_finite_(target_pos)) return SE64_COOP_ACT_ERR_ARG;
    if (!act->enabled) return SE64_COOP_ACT_ERR_DISABLED;
    if (!c->dispatch) return SE64_COOP_ACT_ERR_NO_DISPATCH;
    int prc = se64_coop_active_verify_pins64(act, c);
    if (prc != SE64_COOP_ACT_OK) return prc;

    uint64_t cell_va = 0u;
    if (se64_wh_lookup_form64(c, target_cell_fid, &cell_va) != SE64_WH_OK || !cell_va) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    uint8_t ftype = 0u;
    uint16_t cflags = 0u;
    if (!se64_wh_try_load_u8(c, cell_va + SE64_WH_OFF_FORM_TYPE, &ftype) ||
        ftype != SE64_WH_FORMTYPE_CELL ||
        !se64_wh_try_load_u16(c, cell_va + SE64_WH_OFF_CELL_FLAGS, &cflags)) {
        return SE64_COOP_ACT_ERR_BAD_STATE;
    }
    uint64_t ws_va = 0u;
    if ((cflags & SE64_WH_CELL_FLAG_INTERIOR) == 0u) {
        (void)se64_wh_try_load_u64(c, cell_va + SE64_WH_OFF_CELL_WORLDSPACE, &ws_va);
    }
    float rot[3] = { 0.0f, 0.0f, local_pose->angle[2] };
    if (se64_coop_call_move_to_impl(c, local_pose->player_va, 0u, cell_va, ws_va, target_pos, rot) != SE64_WH_OK) {
        ++act->stats.call_errors;
        return SE64_COOP_ACT_ERR_ENGINE_CALL;
    }
    ++act->stats.group_follows_applied;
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

/* Read-only check against Skyrim SE UI::menuStack + UI::menuMap (0x1420f7e00) for a named menu. */
static inline int se64_act_is_menu_open_(SeCpu *c, const char *target_menu) {
    if (!c || c->error != SE_OK || !target_menu || !target_menu[0]) return 0;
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
    if (stack_cnt == 0u) return 0;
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
        int found = 0;
        for (uint32_t si = 0u; si < stack_cnt; ++si) {
            if (stack_ptrs[si] == inst_va) { found = 1; break; }
        }
        if (!found) continue;
        if (!se64_wh_try_load_u64(c, ent + 0x00u, &key_va) || !key_va) continue;
        char name[32];
        size_t n = 0u;
        for (; n + 1u < sizeof(name); ++n) {
            uint8_t ch = 0u;
            if (!se64_wh_try_load_u8(c, key_va + (uint64_t)n, &ch) || ch == 0u) break;
            name[n] = (char)ch;
        }
        name[n] = '\0';
        if (se64_act_ascii_ieq_(name, target_menu)) return 1;
    }
    return 0;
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
    if (act->facegen_hold_active && c && act->pvis_pins_ok) {
        (void)se64_coop_try_store_u8(c, SE64_PVIS_VA_USE_FACEGEN_PREPROC, act->facegen_hold_prev);
        act->facegen_hold_active = 0u;
    }
    (void)se64_coop_active_despawn_all_for_save64(act, c);
    (void)se64_coop_active_restore_all_npcs64(act, c);
    (void)se64_coop_active_anchor_restore64(&act->anchor, c);
    act->enabled = 0u;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_COOP_ACTIVE_ACTOR64_H */
