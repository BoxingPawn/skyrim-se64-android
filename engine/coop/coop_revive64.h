#ifndef SE64_COOP_REVIVE64_H
#define SE64_COOP_REVIVE64_H
/* SE64 Co-op Phase C3: Client Downed / Bleedout / Revive Controller.
 *
 * Pure C11, zero external libraries, zero dynamic heap allocation.
 * Opt-in with active_actors=1 (default OFF -> 0 guest writes, 0 overhead):
 *   - While connected to a co-op session, sets PlayerCharacter's essential bit
 *     (Actor::boolFlags2 +0x204 bit 18) and records the original value so reaching
 *     0 HP enters Skyrim's native bleedout state instead of solo death/reload.
 *   - Restores the original essential bit cleanly on disconnect, leave, or shutdown.
 *   - Monitors live health via ActorValueModifier[3] at AVMOD_HEALTH (+0x230, AV 24)
 *     and ActorState1 bleeding-out flags; on entering downed (hp <= 1.0f or bleedout),
 *     transitions local_downed=1 with a 90 s bleedout timer and signals the caller to
 *     emit ReviveAction(DOWNED, bleedout_ms=90000).
 *   - Handles ReviveDone, PartyWipeNotice, and local give_up commands cleanly, restoring
 *     health & lifeState when revived and updating HUD state fields.
 */

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#endif
#include "coop_engine_hooks64.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SE64_COOP_REVIVE_DEFAULT_BLEEDOUT_MS  UINT32_C(90000)
#define SE64_COOP_REVIVE_DOWNED_HP_THRESH     1.0f
#define SE64_COOP_REVIVE_DEFAULT_RESTORE_PCT  0.50f

typedef struct Se64CoopReviveStats64 {
    uint64_t essential_arms;
    uint64_t essential_restores;
    uint64_t downed_events;
    uint64_t revive_done_events;
    uint64_t give_up_events;
    uint64_t party_wipe_events;
    uint64_t health_restores;
} Se64CoopReviveStats64;

typedef struct Se64CoopReviveCtrl64 {
    uint8_t  enabled;
    uint8_t  essential_armed;
    uint8_t  orig_essential_bit;
    uint8_t  local_downed;
    uint8_t  give_up_requested;
    uint8_t  party_wipe_banner;
    uint8_t  party_wipe_action;
    uint8_t  pending_health_restore;
    float    pending_health_pct;
    uint64_t party_wipe_checkpoint_rev;
    uint64_t armed_player_va;
    uint32_t bleedout_total_ms;
    uint32_t bleedout_remaining_s;
    uint64_t downed_since_ns;
    float    last_health_cur;
    float    last_health_max;
    Se64CoopReviveStats64 stats;
} Se64CoopReviveCtrl64;

static inline void se64_coop_revive_init64(Se64CoopReviveCtrl64 *r, int enabled) {
    if (!r) return;
    memset(r, 0, sizeof(*r));
    r->enabled           = enabled ? 1u : 0u;
    r->bleedout_total_ms = SE64_COOP_REVIVE_DEFAULT_BLEEDOUT_MS;
}

/* Safely compute live player current & max health from AVMOD_HEALTH (+0x230 {perm, temp, dmg}). */
static inline int se64_coop_revive_read_health64(SeCpu *c,
                                                 uint64_t player_va,
                                                 uint32_t decoded_flags,
                                                 float *cur_hp_out,
                                                 float *max_hp_out) {
    if (!c || !player_va || !cur_hp_out || !max_hp_out) return 0;
    float perm = 0.0f, temp = 0.0f, dmg = 0.0f;
    if (!se64_wh_try_load_f32(c, player_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 0u, &perm) ||
        !se64_wh_try_load_f32(c, player_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 4u, &temp) ||
        !se64_wh_try_load_f32(c, player_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 8u, &dmg)) {
        return 0;
    }
    if (!isfinite(perm) || !isfinite(temp) || !isfinite(dmg)) return 0;
    float max_hp = 100.0f + perm + temp;
    if (max_hp < 1.0f) max_hp = 100.0f;
    float cur_hp = (dmg < 0.0f) ? (max_hp + dmg) : max_hp;
    if ((decoded_flags & SE64_WH_AFLAG_BLEEDING_OUT) != 0u) {
        cur_hp = 0.0f;
    }
    if (cur_hp < 0.0f) cur_hp = 0.0f;
    *cur_hp_out = cur_hp;
    *max_hp_out = max_hp;
    return 1;
}

/* Arm PlayerCharacter essential bit (boolFlags2 +0x204 bit 18), preserving original value. */
static inline int se64_coop_revive_arm_essential64(Se64CoopReviveCtrl64 *r,
                                                   SeCpu *c,
                                                   uint64_t player_va) {
    if (!r || !r->enabled || !c || !player_va) return SE64_WH_ERR_ARG;
    if (se64_coop_validate_actor64(c, player_va) != SE64_WH_OK) return SE64_WH_ERR_BAD_TYPE;

    uint32_t flags2 = 0u;
    if (!se64_wh_try_load_u32(c, player_va + SE64_WH_OFF_ACTOR_BOOL_FLAGS2, &flags2)) {
        return SE64_WH_ERR_MEMORY;
    }

    if (!r->essential_armed || r->armed_player_va != player_va) {
        r->orig_essential_bit = (flags2 & SE64_WH_BOOLFLAGS2_ESSENTIAL) ? 1u : 0u;
        r->armed_player_va    = player_va;
        r->essential_armed    = 1u;
        ++r->stats.essential_arms;
    }

    if ((flags2 & SE64_WH_BOOLFLAGS2_ESSENTIAL) == 0u) {
        int rc = se64_coop_actor_set_essential_bit(c, player_va, 1);
        if (rc != SE64_WH_OK) return rc;
    }
    return SE64_WH_OK;
}

/* Restore PlayerCharacter's original essential bit cleanly on leave / disconnect / shutdown. */
static inline int se64_coop_revive_restore_essential64(Se64CoopReviveCtrl64 *r, SeCpu *c) {
    if (!r) return SE64_WH_ERR_ARG;
    if (!r->essential_armed) return SE64_WH_OK;
    int rc = SE64_WH_OK;
    if (c && r->armed_player_va != 0u) {
        rc = se64_coop_actor_set_essential_bit(c, r->armed_player_va,
                                               r->orig_essential_bit ? 1 : 0);
    }
    r->essential_armed = 0u;
    r->armed_player_va = 0u;
    ++r->stats.essential_restores;
    return rc;
}

/* Restore PlayerCharacter health to target_health_pct (0..1] and clear bleedout lifeState. */
static inline int se64_coop_revive_restore_health64(Se64CoopReviveCtrl64 *r,
                                                    SeCpu *c,
                                                    uint64_t player_va,
                                                    float target_health_pct) {
    if (!r || !c || !player_va) return SE64_WH_ERR_ARG;
    if (se64_coop_validate_actor64(c, player_va) != SE64_WH_OK) return SE64_WH_ERR_BAD_TYPE;

    float pct = target_health_pct;
    if (!isfinite(pct) || pct <= 0.0f) pct = SE64_COOP_REVIVE_DEFAULT_RESTORE_PCT;
    if (pct > 1.0f) pct = 1.0f;

    float perm = 0.0f, temp = 0.0f;
    if (!se64_wh_try_load_f32(c, player_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 0u, &perm) ||
        !se64_wh_try_load_f32(c, player_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 4u, &temp)) {
        return SE64_WH_ERR_MEMORY;
    }
    if (!isfinite(perm)) perm = 0.0f;
    if (!isfinite(temp)) temp = 0.0f;
    float max_hp = 100.0f + perm + temp;
    if (max_hp < 1.0f) max_hp = 100.0f;

    float new_dmg = -max_hp * (1.0f - pct);
    if (new_dmg > 0.0f || fabsf(new_dmg) < 1e-4f) new_dmg = 0.0f;
    if (!se64_coop_try_store_f32(c, player_va + SE64_WH_OFF_ACTOR_AVMOD_HEALTH + 8u, new_dmg)) {
        return SE64_WH_ERR_MEMORY;
    }

    /* Clear kEssentialDown / kBleedout lifeState so player stands up immediately. */
    uint32_t s1 = 0u;
    if (se64_wh_try_load_u32(c, player_va + SE64_WH_OFF_ACTOR_STATE1, &s1)) {
        uint32_t ls = (s1 & SE64_WH_AS1_LIFESTATE_MASK) >> 21;
        if (ls == SE64_COOP_LIFE_ESSENTIAL_DOWN || ls == SE64_COOP_LIFE_BLEEDOUT) {
            if (c->dispatch != NULL) {
                Se64CoopWin64Call64 call;
                memset(&call, 0, sizeof(call));
                call.va        = SE64_COOP_VA(SE64_COOP_RVA_FN_ACTOR_SET_LIFE_STATE);
                call.arg_count = 2u;
                call.iargs[0]  = player_va;
                call.iargs[1]  = (uint64_t)SE64_COOP_LIFE_ALIVE;
                (void)se64_coop_guest_call64(c, &call, NULL);
            } else {
                uint32_t cleared = s1 & ~SE64_WH_AS1_LIFESTATE_MASK;
                (void)se64_coop_try_store_u32(c, player_va + SE64_WH_OFF_ACTOR_STATE1, cleared);
            }
        }
    }

    r->last_health_cur = max_hp * pct;
    r->last_health_max = max_hp;
    ++r->stats.health_restores;
    return SE64_WH_OK;
}

/* Per-Present tick: arm/restore essential bit, detect downed transition, tick bleedout countdown. */
static inline void se64_coop_revive_tick64(Se64CoopReviveCtrl64 *r,
                                           SeCpu *c,
                                           const Se64WhPlayerPose64 *pose,
                                           int connected,
                                           uint64_t now_ns,
                                           int *emit_downed_out,
                                           int *emit_give_up_out) {
    if (emit_downed_out)  *emit_downed_out  = 0;
    if (emit_give_up_out) *emit_give_up_out = 0;
    if (!r || !r->enabled) return;

    if (!connected) {
        if (r->essential_armed) {
            (void)se64_coop_revive_restore_essential64(r, c);
        }
        return;
    }
    if (!c || !pose || !pose->player_va) return;

    (void)se64_coop_revive_arm_essential64(r, c, pose->player_va);

    if (r->pending_health_restore) {
        r->pending_health_restore = 0u;
        (void)se64_coop_revive_restore_health64(r, c, pose->player_va, r->pending_health_pct);
    }

    float cur_hp = 100.0f, max_hp = 100.0f;
    if (!se64_coop_revive_read_health64(c, pose->player_va, pose->decoded_flags, &cur_hp, &max_hp)) {
        return;
    }
    r->last_health_cur = cur_hp;
    r->last_health_max = max_hp;

    int is_bleeding = (pose->decoded_flags & SE64_WH_AFLAG_BLEEDING_OUT) ? 1 : 0;
    if (!r->local_downed && (cur_hp <= SE64_COOP_REVIVE_DOWNED_HP_THRESH || is_bleeding)) {
        r->local_downed         = 1u;
        r->give_up_requested    = 0u;
        r->downed_since_ns      = now_ns;
        r->bleedout_total_ms    = SE64_COOP_REVIVE_DEFAULT_BLEEDOUT_MS;
        r->bleedout_remaining_s = SE64_COOP_REVIVE_DEFAULT_BLEEDOUT_MS / 1000u;
        ++r->stats.downed_events;
        if (emit_downed_out) *emit_downed_out = 1;
        return;
    }

    if (r->local_downed) {
        uint64_t elapsed_ms = (now_ns >= r->downed_since_ns)
                                  ? ((now_ns - r->downed_since_ns) / UINT64_C(1000000))
                                  : 0u;
        if (elapsed_ms < (uint64_t)r->bleedout_total_ms) {
            uint64_t rem_ms = (uint64_t)r->bleedout_total_ms - elapsed_ms;
            r->bleedout_remaining_s = (uint32_t)((rem_ms + 999u) / 1000u);
        } else {
            r->bleedout_remaining_s = 0u;
            if (!r->give_up_requested) {
                r->give_up_requested = 1u;
                ++r->stats.give_up_events;
                if (emit_give_up_out) *emit_give_up_out = 1;
            }
        }
    }
}

/* Handle ReviveDone confirmation: clear downed state & restore health cleanly. */
static inline int se64_coop_revive_on_revive_done64(Se64CoopReviveCtrl64 *r,
                                                    SeCpu *c,
                                                    uint64_t player_va,
                                                    float health_pct) {
    if (!r) return SE64_WH_ERR_ARG;
    r->local_downed         = 0u;
    r->give_up_requested    = 0u;
    r->bleedout_remaining_s = 0u;
    r->party_wipe_banner    = 0u;
    ++r->stats.revive_done_events;
    if (c && player_va != 0u) {
        r->pending_health_restore = 0u;
        return se64_coop_revive_restore_health64(r, c, player_va, health_pct);
    }
    r->pending_health_restore = 1u;
    r->pending_health_pct     = health_pct;
    return SE64_WH_OK;
}

/* Handle PartyWipeNotice: activate party_wipe_banner and restore health on RespawnAll. */
static inline void se64_coop_revive_on_party_wipe64(Se64CoopReviveCtrl64 *r,
                                                    SeCpu *c,
                                                    uint64_t player_va,
                                                    uint64_t checkpoint_rev,
                                                    uint8_t action) {
    if (!r) return;
    r->party_wipe_banner         = 1u;
    r->party_wipe_action         = action;
    r->party_wipe_checkpoint_rev = checkpoint_rev;
    ++r->stats.party_wipe_events;
    if (action == 0u /* SE64_COOP_WIPE_RESPAWN_ALL */ && r->local_downed) {
        r->local_downed         = 0u;
        r->give_up_requested    = 0u;
        r->bleedout_remaining_s = 0u;
        if (c && player_va != 0u) {
            r->pending_health_restore = 0u;
            (void)se64_coop_revive_restore_health64(r, c, player_va, 1.0f);
        } else {
            r->pending_health_restore = 1u;
            r->pending_health_pct     = 1.0f;
        }
    }
}

/* UI command: downed player chooses "Give Up" -> returns 1 if caller should emit GIVE_UP. */
static inline int se64_coop_revive_request_give_up64(Se64CoopReviveCtrl64 *r) {
    if (!r || !r->local_downed || r->give_up_requested) return 0;
    r->give_up_requested    = 1u;
    r->bleedout_remaining_s = 0u;
    ++r->stats.give_up_events;
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_COOP_REVIVE64_H */
