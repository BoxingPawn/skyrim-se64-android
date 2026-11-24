/* SE64-SKSE64 Native ARM64 powerofthree's Papyrus Extender (6.5.2) & FEC (6.1.3) Store
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Manages per-actor permanent/temporary FEC death effects, random flags/RNG, Form/Alias/AME
 * PO3_Events listeners, and atomic JSON state persistence under StorageUtilData/FEC_State.json.
 */
#ifndef SE64_SKSE_PO3PE_FEC64_H
#define SE64_SKSE_PO3PE_FEC64_H

#include "se64_skse_storage64.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_FEC_MAX_ACTORS       = 4096u,
    SE64_FEC_MAX_RESETS       = 256u,
    SE64_PO3_MAX_EV_LISTENERS = 512u
};

/* MagicType constants matching fec_deatheffectsnpcperm.psc / fec_deatheffectsnpctemp.psc */
enum {
    SE64_FEC_MT_NONE        = -1,
    /* Permanent (type == 0) */
    SE64_FEC_MT_SUN         = 0,
    SE64_FEC_MT_ACID        = 1,
    SE64_FEC_MT_FIRE        = 2,
    SE64_FEC_MT_FROST       = 3,
    SE64_FEC_MT_SHOCK       = 4,
    SE64_FEC_MT_DRAIN       = 5,
    SE64_FEC_MT_FIRE_FROST  = 6,
    SE64_FEC_MT_FIRE_SHOCK  = 7,
    SE64_FEC_MT_DRAIN_FROST = 8,
    SE64_FEC_MT_DRAIN_SHOCK = 9,
    SE64_FEC_MT_FROST_SHOCK = 10,
    SE64_FEC_MT_SHOCK_FROST = 11,
    /* Temporary (type == 1) */
    SE64_FEC_MT_POISON      = 0,
    SE64_FEC_MT_FEAR        = 1,
    SE64_FEC_MT_POISONFEAR  = 3
};

typedef enum Se64Po3EvKind64 {
    SE64_PO3_EV_REANIMATE_START = 1,
    SE64_PO3_EV_REANIMATE_STOP  = 2,
    SE64_PO3_EV_RESURRECTED     = 3,
    SE64_PO3_EV_MAGIC_APPLY_EX  = 4,
    SE64_PO3_EV_SOUL_TRAPPED    = 5
} Se64Po3EvKind64;

typedef struct Se64FecActorRec64 {
    uint8_t  used;
    uint32_t form_id;
    uint32_t perm_mask;
    uint32_t temp_mask;
    int32_t  frozen_type;
    uint8_t  frozen;
    float    skin_alpha;
    uint32_t hair_color;
    uint8_t  has_hair_color;
    float    headpart_alpha;
    uint8_t  has_display_name;
    char     display_name[128];
} Se64FecActorRec64;

typedef struct Se64FecResetListener64 {
    uint8_t  used;
    uint8_t  is_form_target;
    uint64_t vm_handle;
    uint32_t form_id;
    int32_t  effect_type;
} Se64FecResetListener64;

typedef struct Se64Po3EvListener64 {
    uint8_t  used;
    uint8_t  target_kind; /* 0=Form, 1=Alias, 2=ActiveMagicEffect */
    uint16_t event_kind;
    uint64_t vm_handle;
    uint32_t form_id;
    uint32_t filter_form_id;
    uint8_t  match;
} Se64Po3EvListener64;

typedef struct Se64FecStore64 {
    pthread_mutex_t        mu;
    uint8_t                initialized;
    char                   run_dir[SE64_SKSE_STOR_MAX_PATH];
    char                   state_path[1024];
    uint64_t               rng_state;
    Se64FecActorRec64     *actors;
    uint32_t               actor_count;
    uint32_t               actor_cap;
    Se64FecResetListener64 resets[SE64_FEC_MAX_RESETS];
    Se64Po3EvListener64    po3_listeners[SE64_PO3_MAX_EV_LISTENERS];
} Se64FecStore64;

static inline uint64_t se64_fec_next_u64_unlocked64(Se64FecStore64 *st) {
    uint64_t x = st ? st->rng_state : UINT64_C(0x9e3779b97f4a7c15);
    if (x == 0u) x = UINT64_C(0x9e3779b97f4a7c15);
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    if (st) st->rng_state = x;
    return x * UINT64_C(0x2545F4914F6CDD1D);
}

static inline int32_t se64_po3_rand_int64(Se64FecStore64 *st, int32_t lo, int32_t hi) {
    if (hi < lo) { int32_t t = lo; lo = hi; hi = t; }
    uint64_t span = (uint64_t)((int64_t)hi - (int64_t)lo) + 1u;
    if (span <= 1u) return lo;
    uint64_t r = 0u;
    if (st && st->initialized) {
        pthread_mutex_lock(&st->mu);
        r = se64_fec_next_u64_unlocked64(st);
        pthread_mutex_unlock(&st->mu);
    } else {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        r = (uint64_t)ts.tv_nsec ^ ((uint64_t)ts.tv_sec << 32);
    }
    return (int32_t)((int64_t)lo + (int64_t)(r % span));
}

static inline float se64_po3_rand_flt64(Se64FecStore64 *st, float lo, float hi) {
    if (hi < lo) { float t = lo; lo = hi; hi = t; }
    uint64_t r = 0u;
    if (st && st->initialized) {
        pthread_mutex_lock(&st->mu);
        r = se64_fec_next_u64_unlocked64(st);
        pthread_mutex_unlock(&st->mu);
    } else {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        r = (uint64_t)ts.tv_nsec ^ ((uint64_t)ts.tv_sec << 32);
    }
    double u = (double)(r >> 11) * (1.0 / 9007199254740992.0);
    return lo + (float)((double)(hi - lo) * u);
}

static inline int32_t se64_fec_get_random_flag64(Se64FecStore64 *st, int32_t mask, int32_t count) {
    if (count <= 0 || mask == 0) return 0;
    if (count > 30) count = 30;
    int32_t bits[32];
    int32_t n = 0;
    for (int32_t i = 0; i < count; ++i) {
        if ((((uint32_t)mask) >> (uint32_t)i) & 1u) {
            bits[n++] = i;
        }
    }
    if (n == 0) return 0;
    int32_t pick = se64_po3_rand_int64(st, 0, n - 1);
    return (int32_t)(UINT32_C(1) << (uint32_t)bits[pick]);
}

static inline Se64FecActorRec64 *se64_fec_find_or_add_actor_unlocked64(
    Se64FecStore64 *st, uint32_t form_id, int create
) {
    if (!st || !form_id) return NULL;
    for (uint32_t i = 0u; i < st->actor_count; ++i) {
        if (st->actors[i].used && st->actors[i].form_id == form_id) {
            return &st->actors[i];
        }
    }
    if (!create || st->actor_count >= SE64_FEC_MAX_ACTORS) return NULL;
    if (st->actor_count == st->actor_cap) {
        uint32_t nc = st->actor_cap ? (st->actor_cap * 2u) : 64u;
        if (nc > SE64_FEC_MAX_ACTORS) nc = SE64_FEC_MAX_ACTORS;
        Se64FecActorRec64 *na = (Se64FecActorRec64 *)realloc(
            st->actors, (size_t)nc * sizeof(Se64FecActorRec64));
        if (!na) return NULL;
        st->actors = na;
        st->actor_cap = nc;
    }
    Se64FecActorRec64 *rec = &st->actors[st->actor_count++];
    memset(rec, 0, sizeof(*rec));
    rec->used = 1u;
    rec->form_id = form_id;
    rec->skin_alpha = 1.0f;
    rec->headpart_alpha = 1.0f;
    return rec;
}

static inline void se64_fec_save_state_unlocked64(Se64FecStore64 *st) {
    if (!st || !st->state_path[0]) return;
    size_t cap = 128u + (size_t)st->actor_count * 64u;
    char *buf = (char *)malloc(cap);
    if (!buf) return;
    size_t pos = 0u;
    pos += (size_t)snprintf(buf + pos, cap - pos, "{\"actors\":[");
    int first = 1;
    for (uint32_t i = 0u; i < st->actor_count; ++i) {
        const Se64FecActorRec64 *a = &st->actors[i];
        if (!a->used || (a->perm_mask == 0u && a->temp_mask == 0u)) continue;
        if (pos + 64u >= cap) break;
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s[%u,%u,%u]",
                                first ? "" : ",", a->form_id, a->perm_mask, a->temp_mask);
        first = 0;
    }
    snprintf(buf + pos, cap - pos, "]}\n");
    (void)se64_skse_atomic_write64(st->state_path, buf, strlen(buf));
    free(buf);
}

static inline void se64_fec_load_state_unlocked64(Se64FecStore64 *st) {
    if (!st || !st->state_path[0]) return;
    char *raw = se64_skse_read_entire_file64(st->state_path, 1024u * 1024u, NULL);
    if (!raw) return;
    const char *p = strchr(raw, '[');
    while (p && *p) {
        p = strchr(p, '[');
        if (!p) break;
        ++p;
        if (*p >= '0' && *p <= '9') {
            uint32_t fid = 0u, pm = 0u, tm = 0u;
            if (sscanf(p, "%u,%u,%u", &fid, &pm, &tm) == 3 && fid != 0u) {
                Se64FecActorRec64 *rec = se64_fec_find_or_add_actor_unlocked64(st, fid, 1);
                if (rec) {
                    rec->perm_mask = pm;
                    rec->temp_mask = tm;
                }
            }
        }
        ++p;
    }
    free(raw);
}

static inline int se64_fec_init64(Se64FecStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    char stor_dir[1024];
    snprintf(stor_dir, sizeof(stor_dir), "%s/SKSE/Plugins/StorageUtilData", st->run_dir);
    (void)se64_skse_mkdirs64(stor_dir);
    snprintf(st->state_path, sizeof(st->state_path),
             "%s/SKSE/Plugins/StorageUtilData/FEC_State.json", st->run_dir);

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    st->rng_state = ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec ^ UINT64_C(0x517cc1b727220a95);
    if (st->rng_state == 0u) st->rng_state = UINT64_C(0x9e3779b97f4a7c15);

    se64_fec_load_state_unlocked64(st);
    st->initialized = 1u;
    return 0;
}

static inline void se64_fec_destroy64(Se64FecStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    se64_fec_save_state_unlocked64(st);
    free(st->actors);
    st->actors = NULL;
    st->actor_count = 0u;
    st->actor_cap = 0u;
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline int se64_fec_get_perm_effect64(Se64FecStore64 *st, uint32_t form_id, int32_t eff_type) {
    if (!st || !st->initialized || !form_id) return (eff_type == -1) ? 1 : 0;
    int res = 0;
    pthread_mutex_lock(&st->mu);
    Se64FecActorRec64 *rec = se64_fec_find_or_add_actor_unlocked64(st, form_id, 0);
    uint32_t mask = rec ? rec->perm_mask : 0u;
    if (eff_type == -1) res = (mask == 0u) ? 1 : 0;
    else if (eff_type >= 0 && eff_type < 30) res = ((mask >> (uint32_t)eff_type) & 1u) ? 1 : 0;
    pthread_mutex_unlock(&st->mu);
    return res;
}

static inline int se64_fec_get_temp_effect64(Se64FecStore64 *st, uint32_t form_id, int32_t eff_type) {
    if (!st || !st->initialized || !form_id) return (eff_type == -1) ? 1 : 0;
    int res = 0;
    pthread_mutex_lock(&st->mu);
    Se64FecActorRec64 *rec = se64_fec_find_or_add_actor_unlocked64(st, form_id, 0);
    uint32_t mask = rec ? rec->temp_mask : 0u;
    if (eff_type == -1) res = (mask == 0u) ? 1 : 0;
    else if (eff_type >= 0 && eff_type < 30) res = ((mask >> (uint32_t)eff_type) & 1u) ? 1 : 0;
    pthread_mutex_unlock(&st->mu);
    return res;
}

static inline void se64_fec_assign_perm_effect64(Se64FecStore64 *st, uint32_t form_id, int32_t eff_type) {
    if (!st || !st->initialized || !form_id) return;
    pthread_mutex_lock(&st->mu);
    Se64FecActorRec64 *rec = se64_fec_find_or_add_actor_unlocked64(st, form_id, 1);
    if (rec) {
        if (eff_type < 0) rec->perm_mask = 0u;
        else if (eff_type < 30) rec->perm_mask |= (UINT32_C(1) << (uint32_t)eff_type);
        se64_fec_save_state_unlocked64(st);
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_fec_assign_temp_effect64(Se64FecStore64 *st, uint32_t form_id, int32_t eff_type) {
    if (!st || !st->initialized || !form_id) return;
    pthread_mutex_lock(&st->mu);
    Se64FecActorRec64 *rec = se64_fec_find_or_add_actor_unlocked64(st, form_id, 1);
    if (rec) {
        if (eff_type < 0) rec->temp_mask = 0u;
        else if (eff_type < 30) rec->temp_mask |= (UINT32_C(1) << (uint32_t)eff_type);
        se64_fec_save_state_unlocked64(st);
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_fec_remove_temp_effect64(Se64FecStore64 *st, uint32_t form_id, int32_t eff_type) {
    if (!st || !st->initialized || !form_id) return;
    pthread_mutex_lock(&st->mu);
    Se64FecActorRec64 *rec = se64_fec_find_or_add_actor_unlocked64(st, form_id, 0);
    if (rec) {
        if (eff_type < 0) rec->temp_mask = 0u;
        else if (eff_type < 30) rec->temp_mask &= ~(UINT32_C(1) << (uint32_t)eff_type);
        se64_fec_save_state_unlocked64(st);
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_fec_remove_effects_not_of_type64(
    Se64FecStore64 *st, uint32_t form_id, int32_t keep_type
) {
    if (!st || !st->initialized || !form_id) return;
    pthread_mutex_lock(&st->mu);
    Se64FecActorRec64 *rec = se64_fec_find_or_add_actor_unlocked64(st, form_id, 0);
    if (rec) {
        uint32_t keep_bit = (keep_type >= 0 && keep_type < 30) ? (UINT32_C(1) << (uint32_t)keep_type) : 0u;
        rec->perm_mask &= keep_bit;
        rec->temp_mask &= keep_bit;
        se64_fec_save_state_unlocked64(st);
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_fec_reg_reset64(
    Se64FecStore64 *st, uint64_t vm_handle, uint32_t form_id, int is_form, int32_t eff_type
) {
    if (!st || !st->initialized || !vm_handle) return;
    pthread_mutex_lock(&st->mu);
    int free_i = -1;
    for (int i = 0; i < (int)SE64_FEC_MAX_RESETS; ++i) {
        if (st->resets[i].used) {
            if (st->resets[i].vm_handle == vm_handle &&
                st->resets[i].is_form_target == (is_form ? 1u : 0u) &&
                st->resets[i].effect_type == eff_type) {
                pthread_mutex_unlock(&st->mu);
                return;
            }
        } else if (free_i < 0) {
            free_i = i;
        }
    }
    if (free_i >= 0) {
        st->resets[free_i].used = 1u;
        st->resets[free_i].is_form_target = is_form ? 1u : 0u;
        st->resets[free_i].vm_handle = vm_handle;
        st->resets[free_i].form_id = form_id;
        st->resets[free_i].effect_type = eff_type;
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_fec_unreg_reset64(
    Se64FecStore64 *st, uint64_t vm_handle, int is_form, int32_t eff_type, int all
) {
    if (!st || !st->initialized || !vm_handle) return;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 0u; i < SE64_FEC_MAX_RESETS; ++i) {
        if (!st->resets[i].used) continue;
        if (st->resets[i].vm_handle == vm_handle &&
            st->resets[i].is_form_target == (is_form ? 1u : 0u) &&
            (all || st->resets[i].effect_type == eff_type)) {
            st->resets[i].used = 0u;
        }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_po3_ev_reg64(
    Se64FecStore64 *st, uint8_t target_kind, uint16_t ev_kind,
    uint64_t vm_handle, uint32_t form_id, uint32_t filter_fid, int match
) {
    if (!st || !st->initialized || !vm_handle) return;
    pthread_mutex_lock(&st->mu);
    int free_i = -1;
    for (int i = 0; i < (int)SE64_PO3_MAX_EV_LISTENERS; ++i) {
        if (st->po3_listeners[i].used) {
            if (st->po3_listeners[i].target_kind == target_kind &&
                st->po3_listeners[i].event_kind == ev_kind &&
                st->po3_listeners[i].vm_handle == vm_handle &&
                st->po3_listeners[i].filter_form_id == filter_fid) {
                st->po3_listeners[i].match = match ? 1u : 0u;
                pthread_mutex_unlock(&st->mu);
                return;
            }
        } else if (free_i < 0) {
            free_i = i;
        }
    }
    if (free_i >= 0) {
        st->po3_listeners[free_i].used = 1u;
        st->po3_listeners[free_i].target_kind = target_kind;
        st->po3_listeners[free_i].event_kind = ev_kind;
        st->po3_listeners[free_i].vm_handle = vm_handle;
        st->po3_listeners[free_i].form_id = form_id;
        st->po3_listeners[free_i].filter_form_id = filter_fid;
        st->po3_listeners[free_i].match = match ? 1u : 0u;
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_po3_ev_unreg64(
    Se64FecStore64 *st, uint8_t target_kind, uint16_t ev_kind, uint64_t vm_handle, int all_matching_ev
) {
    if (!st || !st->initialized || !vm_handle) return;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 0u; i < SE64_PO3_MAX_EV_LISTENERS; ++i) {
        if (!st->po3_listeners[i].used) continue;
        if (st->po3_listeners[i].target_kind == target_kind &&
            st->po3_listeners[i].vm_handle == vm_handle &&
            (all_matching_ev || st->po3_listeners[i].event_kind == ev_kind)) {
            st->po3_listeners[i].used = 0u;
        }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline const char *se64_po3_archetype_name64(uint32_t archetype) {
    static const char *const kNames[] = {
        "ValueMod", "Script", "Dispel", "CureDisease", "Absorb", "DualValueMod",
        "Calm", "Demoralize", "Frenzy", "Disarm", "CommandSummoned", "Invisibility",
        "Light", "Darkness", "NightEye", "Lock", "Open", "BoundWeapon",
        "SummonCreature", "DetectLife", "Telekinesis", "Paralysis", "Reanimate",
        "SoulTrap", "TurnUndead", "Guide", "WerewolfFeed", "CureParalysis",
        "CureAddiction", "CurePoison", "Concussion", "ValueAndParts",
        "AccumulateMagnitude", "Stagger", "PeakValueMod", "Cloak", "Werewolf",
        "SlowTime", "Rally", "EnhanceWeapon", "SpawnHazard", "Etherealize",
        "Banish", "SpawnScriptedRef", "Disguise", "GrabActor", "VampireLord"
    };
    if (archetype < (uint32_t)(sizeof(kNames) / sizeof(kNames[0]))) {
        return kNames[archetype];
    }
    return "";
}

static inline int32_t se64_po3_projectile_type64(uint16_t flags) {
    /* Skyrim BGSProjectileData::Type flags (bits 16..22 of chunk -> uint16 flags):
     * Missile=1, Lobber=2, Beam=4, Flame=8, Cone=16, Barrier=32, Arrow=64 -> PO3 returns 1..7 */
    if (flags & 0x0001u) return 1; /* Missile */
    if (flags & 0x0002u) return 2; /* Lobber */
    if (flags & 0x0004u) return 3; /* Beam */
    if (flags & 0x0008u) return 4; /* Flame */
    if (flags & 0x0010u) return 5; /* Cone */
    if (flags & 0x0020u) return 6; /* Barrier */
    if (flags & 0x0040u) return 7; /* Arrow */
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_PO3PE_FEC64_H */
