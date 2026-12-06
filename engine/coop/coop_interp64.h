#ifndef SE64_COOP_INTERP64_H
#define SE64_COOP_INTERP64_H
/* SE64 Co-op Client Phase C1a: Entity Interpolation & Extrapolation Engine (COOP-PLAN §3.5).
 *
 * Pure C11, zero external libraries, zero dynamic heap allocation.
 * Fixed-size ring buffers:
 *   - Up to 4 remote player slots
 *   - Up to 64 mirrored NPC slots
 *   - 100 ms configurable render interpolation delay (interp_delay_us = 100_000)
 *   - Shortest-arc yaw interpolation (rot_z wrap around +-pi)
 *   - Smooth rot_x & pos[3] interpolation
 *   - Bounded velocity extrapolation up to 250 ms (max_extrap_us = 250_000)
 *   - Instant snap-teleport when cell changes or delta > snap_dist_units (default 500.0 units)
 *   - Finite-float sanitization (isfinite check: NaN/Inf rejected fail-closed)
 *   - Puppet LOD helper for Retroid Pocket 5 / low-end guests: drops graph-var sync > 20 m (1400 units)
 */

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- constants */

#define SE64_COOP_MAX_REMOTE_PLAYERS      4u
#define SE64_COOP_MAX_MIRRORED_NPCS       64u
#define SE64_COOP_INTERP_RING_CAP         16u
#define SE64_COOP_MAX_ANIM_VARS           8u

#define SE64_COOP_INTERP_DEFAULT_DELAY_US UINT64_C(35000)  /* 35 ms LAN floor (adaptive PlaybackClock) */
#define SE64_COOP_INTERP_DEFAULT_EXTRAP_US UINT64_C(200000) /* 200 ms WAN-tolerant extrapolation */
#define SE64_COOP_INTERP_CLK_MIN_DELAY_US UINT64_C(25000)  /* 25 ms min adaptive buffer (snappy LAN) */
#define SE64_COOP_INTERP_CLK_MAX_DELAY_US UINT64_C(180000) /* 180 ms max adaptive buffer (smooth WAN jitter) */
#define SE64_COOP_INTERP_CLK_WINDOW_US    UINT64_C(1500000)/* 1.5 s sliding transit/jitter window */
#define SE64_COOP_INTERP_CLK_SAFETY_US    UINT64_C(6000)   /* 6 ms safety margin */
#define SE64_COOP_INTERP_CLK_SNAP_ERR_US  120000.0         /* 120 ms clock error snap threshold */
#define SE64_COOP_INTERP_CLK_FULL_ERR_US  35000.0          /* 35 ms error -> full rate steering */
#define SE64_COOP_INTERP_CLK_MAX_RATE_ADJ 0.10             /* +-10% smooth playback rate adjustment */
#define SE64_COOP_INTERP_DEFAULT_SNAP_U   500.0f           /* ~5-7 m (Skyrim 1 m ~= 70 units) */
#define SE64_COOP_INTERP_DEFAULT_LOD_U    1400.0f          /* 20 m (COOP-PLAN §6.10) */
#define SE64_COOP_INTERP_MAX_COORD        1.0e6f           /* PROTOCOL.md §6 finite pos bound */
#define SE64_COOP_INTERP_CM_TO_UNITS      0.7f             /* ~70 Skyrim units per 100 cm */

#define SE64_COOP_PI_F                    3.14159265358979323846f
#define SE64_COOP_TWO_PI_F                6.28318530717958647692f

enum Se64CoopInterpErr64 {
    SE64_COOP_INTERP_OK            =  0,
    SE64_COOP_INTERP_ERR_ARG       = -1,
    SE64_COOP_INTERP_ERR_BAD_FLOAT = -2,
    SE64_COOP_INTERP_ERR_RANGE     = -3,
    SE64_COOP_INTERP_ERR_STALE     = -4,
    SE64_COOP_INTERP_ERR_NO_SLOT   = -5
};

/* ------------------------------------------------------------------------- structs */

typedef struct Se64CoopInterpConfig64 {
    uint64_t interp_delay_us;
    uint64_t max_extrap_us;
    float    snap_dist_units;
    float    lod_graph_var_dist;
    float    max_coord_abs;
} Se64CoopInterpConfig64;

typedef struct Se64CoopEntitySample64 {
    uint64_t sample_time_us;
    uint32_t cell_form_id;
    uint8_t  flags;
    float    pos[3];
    float    rot_z; /* yaw (radians) */
    float    rot_x; /* pitch (radians) */
    float    vel[3]; /* velocity in Skyrim units/sec */
    uint8_t  move_dir;
    uint8_t  speed;
    uint16_t anim_state_id;
    uint8_t  n_anim_vars;
    uint8_t  anim_var_idx[SE64_COOP_MAX_ANIM_VARS];
    uint16_t anim_var_val[SE64_COOP_MAX_ANIM_VARS];
    uint16_t health_pct;
    uint16_t magicka_pct;
    uint16_t stamina_pct;
} Se64CoopEntitySample64;

typedef struct Se64CoopInterpPose64 {
    uint8_t  valid;
    uint8_t  extrapolated;
    uint8_t  snapped;
    uint8_t  graph_vars_active;
    uint32_t entity_id; /* player_id or npc net_id */
    uint16_t slot;
    uint32_t cell_form_id;
    uint8_t  flags;
    float    pos[3];
    float    rot_z;
    float    rot_x;
    uint8_t  move_dir;
    uint8_t  speed;
    uint16_t anim_state_id;
    uint8_t  n_anim_vars;
    uint8_t  anim_var_idx[SE64_COOP_MAX_ANIM_VARS];
    uint16_t anim_var_val[SE64_COOP_MAX_ANIM_VARS];
    uint16_t health_pct;
    uint16_t magicka_pct;
    uint16_t stamina_pct;
    uint64_t render_time_us;
    uint64_t extrap_us;
} Se64CoopInterpPose64;

typedef struct Se64CoopInterpTrack64 {
    uint8_t                occupied;
    uint32_t               entity_id;
    uint16_t               slot;
    uint32_t               head;  /* index of newest sample when count > 0 */
    uint32_t               count; /* 0..SE64_COOP_INTERP_RING_CAP */
    uint64_t               last_push_time_us;
    Se64CoopEntitySample64 ring[SE64_COOP_INTERP_RING_CAP];

    /* STR-style per-actor PlaybackClock: cancels sender/receiver wall-clock skew completely. */
    uint8_t                clock_running;
    uint32_t               clock_sample_count;
    uint32_t               clock_next_sample;
    int64_t                clock_transits_us[SE64_COOP_INTERP_RING_CAP];
    uint64_t               clock_arrivals_us[SE64_COOP_INTERP_RING_CAP];
    uint64_t               clock_captures_us[SE64_COOP_INTERP_RING_CAP];
    int64_t                clock_min_transit_us;
    uint64_t               clock_target_delay_us;
    double                 clock_render_tick_us;
    uint64_t               clock_last_adv_us;
    double                 clock_playback_rate;
    double                 clock_error_us;
} Se64CoopInterpTrack64;

typedef struct Se64CoopInterpStats64 {
    uint64_t samples_pushed;
    uint64_t samples_rejected;
    uint64_t samples_stale;
    uint64_t eval_interpolated;
    uint64_t eval_extrapolated;
    uint64_t eval_snapped;
    uint64_t lod_graph_vars_dropped;
    uint64_t npc_evictions;
} Se64CoopInterpStats64;

typedef struct Se64CoopInterpWorld64 {
    Se64CoopInterpConfig64 cfg;
    Se64CoopInterpStats64  stats;
    Se64CoopInterpTrack64  players[SE64_COOP_MAX_REMOTE_PLAYERS];
    Se64CoopInterpTrack64  npcs[SE64_COOP_MAX_MIRRORED_NPCS];
} Se64CoopInterpWorld64;

/* ------------------------------------------------------------------------- math helpers */

static inline float se64_coop_wrap_pi64(float a) {
    if (!isfinite(a)) return 0.0f;
    float r = fmodf(a, SE64_COOP_TWO_PI_F);
    if (r > SE64_COOP_PI_F)  r -= SE64_COOP_TWO_PI_F;
    if (r < -SE64_COOP_PI_F) r += SE64_COOP_TWO_PI_F;
    return r;
}

static inline float se64_coop_lerp_angle64(float a0, float a1, float t) {
    float w0 = se64_coop_wrap_pi64(a0);
    float w1 = se64_coop_wrap_pi64(a1);
    float diff = se64_coop_wrap_pi64(w1 - w0);
    return se64_coop_wrap_pi64(w0 + diff * t);
}

static inline float se64_coop_dist3_sq64(const float a[3], const float b[3]) {
    float dx = b[0] - a[0];
    float dy = b[1] - a[1];
    float dz = b[2] - a[2];
    return dx * dx + dy * dy + dz * dz;
}

static inline int se64_coop_interp_sample_valid64(const Se64CoopEntitySample64 *s,
                                                  float max_coord_abs) {
    if (!s) return SE64_COOP_INTERP_ERR_ARG;
    for (unsigned i = 0u; i < 3u; ++i) {
        if (!isfinite(s->pos[i]) || !isfinite(s->vel[i])) return SE64_COOP_INTERP_ERR_BAD_FLOAT;
        if (fabsf(s->pos[i]) > max_coord_abs) return SE64_COOP_INTERP_ERR_RANGE;
        if (fabsf(s->vel[i]) > max_coord_abs) return SE64_COOP_INTERP_ERR_RANGE;
    }
    if (!isfinite(s->rot_z) || !isfinite(s->rot_x)) return SE64_COOP_INTERP_ERR_BAD_FLOAT;
    if (s->n_anim_vars > SE64_COOP_MAX_ANIM_VARS) return SE64_COOP_INTERP_ERR_RANGE;
    if (s->health_pct > 10000u || s->magicka_pct > 10000u || s->stamina_pct > 10000u) {
        return SE64_COOP_INTERP_ERR_RANGE;
    }
    return SE64_COOP_INTERP_OK;
}

/* ------------------------------------------------------------------------- init & track ops */

static inline void se64_coop_interp_init64(Se64CoopInterpWorld64 *w,
                                           const Se64CoopInterpConfig64 *cfg) {
    if (!w) return;
    memset(w, 0, sizeof(*w));
    w->cfg.interp_delay_us    = SE64_COOP_INTERP_DEFAULT_DELAY_US;
    w->cfg.max_extrap_us      = SE64_COOP_INTERP_DEFAULT_EXTRAP_US;
    w->cfg.snap_dist_units    = SE64_COOP_INTERP_DEFAULT_SNAP_U;
    w->cfg.lod_graph_var_dist = SE64_COOP_INTERP_DEFAULT_LOD_U;
    w->cfg.max_coord_abs      = SE64_COOP_INTERP_MAX_COORD;
    if (cfg) {
        if (cfg->interp_delay_us > 0u) w->cfg.interp_delay_us = cfg->interp_delay_us;
        if (cfg->max_extrap_us > 0u)   w->cfg.max_extrap_us   = cfg->max_extrap_us;
        if (isfinite(cfg->snap_dist_units) && cfg->snap_dist_units > 0.0f) {
            w->cfg.snap_dist_units = cfg->snap_dist_units;
        }
        if (isfinite(cfg->lod_graph_var_dist) && cfg->lod_graph_var_dist > 0.0f) {
            w->cfg.lod_graph_var_dist = cfg->lod_graph_var_dist;
        }
        if (isfinite(cfg->max_coord_abs) && cfg->max_coord_abs > 0.0f) {
            w->cfg.max_coord_abs = cfg->max_coord_abs;
        }
    }
}

static inline const Se64CoopEntitySample64 *se64_coop_track_at_(const Se64CoopInterpTrack64 *tr,
                                                               uint32_t age_from_oldest) {
    /* age_from_oldest: 0 = oldest sample, count-1 = newest sample. */
    uint32_t oldest = (tr->head + SE64_COOP_INTERP_RING_CAP + 1u - tr->count) %
                      SE64_COOP_INTERP_RING_CAP;
    uint32_t idx = (oldest + age_from_oldest) % SE64_COOP_INTERP_RING_CAP;
    return &tr->ring[idx];
}

static inline void se64_coop_track_clock_add_(Se64CoopInterpTrack64 *tr,
                                              uint64_t arrival_us,
                                              uint64_t capture_us,
                                              uint64_t default_delay_us) {
    if (!tr || arrival_us == 0u) return;
    /* Deduplicate identical capture timestamps. */
    for (uint32_t i = 0u; i < tr->clock_sample_count; ++i) {
        if (tr->clock_captures_us[i] == capture_us) return;
    }
    int is_first = !tr->clock_running;
    uint32_t idx = tr->clock_next_sample;
    tr->clock_arrivals_us[idx] = arrival_us;
    tr->clock_captures_us[idx] = capture_us;
    tr->clock_transits_us[idx] = (int64_t)arrival_us - (int64_t)capture_us;
    tr->clock_next_sample = (idx + 1u) % SE64_COOP_INTERP_RING_CAP;
    if (tr->clock_sample_count < SE64_COOP_INTERP_RING_CAP) {
        ++tr->clock_sample_count;
    }

    int64_t transits[SE64_COOP_INTERP_RING_CAP];
    uint32_t n = 0u;
    uint64_t oldest_cap = UINT64_MAX;
    uint64_t newest_cap = 0u;
    int64_t min_tr = INT64_MAX;
    for (uint32_t i = 0u; i < tr->clock_sample_count; ++i) {
        if (arrival_us >= tr->clock_arrivals_us[i] &&
            (arrival_us - tr->clock_arrivals_us[i]) > SE64_COOP_INTERP_CLK_WINDOW_US) {
            continue;
        }
        int64_t tv = tr->clock_transits_us[i];
        transits[n++] = tv;
        if (tv < min_tr) min_tr = tv;
        if (tr->clock_captures_us[i] < oldest_cap) oldest_cap = tr->clock_captures_us[i];
        if (tr->clock_captures_us[i] > newest_cap) newest_cap = tr->clock_captures_us[i];
    }
    if (n == 0u) {
        min_tr = (int64_t)arrival_us - (int64_t)capture_us;
        transits[0] = min_tr;
        n = 1u;
    }
    /* Simple insertion sort on <=16 entries to compute 85th-percentile jitter. */
    for (uint32_t i = 1u; i < n; ++i) {
        int64_t key = transits[i];
        uint32_t j = i;
        while (j > 0u && transits[j - 1u] > key) {
            transits[j] = transits[j - 1u];
            --j;
        }
        transits[j] = key;
    }
    uint32_t p85 = (uint32_t)(((uint64_t)(n - 1u) * 85u + 99u) / 100u);
    if (p85 >= n) p85 = n - 1u;
    int64_t jitter_i = transits[p85] - min_tr;
    uint64_t jitter_us = (jitter_i > 0) ? (uint64_t)jitter_i : 0u;

    /* Use median of the 4 most-recent capture deltas so idle(10Hz)->move(30Hz) drops delay immediately! */
    uint64_t snap_iv_us = default_delay_us;
    if (tr->clock_sample_count >= 2u) {
        uint64_t recent_d[4];
        uint32_t rc = 0u;
        uint32_t max_pairs = tr->clock_sample_count - 1u;
        if (max_pairs > 4u) max_pairs = 4u;
        for (uint32_t k = 0u; k < max_pairs; ++k) {
            uint32_t i_hi = (idx + SE64_COOP_INTERP_RING_CAP - k) % SE64_COOP_INTERP_RING_CAP;
            uint32_t i_lo = (idx + SE64_COOP_INTERP_RING_CAP - k - 1u) % SE64_COOP_INTERP_RING_CAP;
            if (tr->clock_captures_us[i_hi] > tr->clock_captures_us[i_lo]) {
                uint64_t dt = tr->clock_captures_us[i_hi] - tr->clock_captures_us[i_lo];
                if (dt <= UINT64_C(500000)) recent_d[rc++] = dt;
            }
        }
        if (rc > 0u) {
            for (uint32_t a = 1u; a < rc; ++a) {
                uint64_t kv = recent_d[a];
                uint32_t b = a;
                while (b > 0u && recent_d[b - 1u] > kv) { recent_d[b] = recent_d[b - 1u]; --b; }
                recent_d[b] = kv;
            }
            snap_iv_us = recent_d[rc / 2u];
        } else if (n >= 2u && newest_cap > oldest_cap) {
            snap_iv_us = (newest_cap - oldest_cap) / (uint64_t)(n - 1u);
        }
    }
    uint64_t target_us = snap_iv_us + jitter_us + SE64_COOP_INTERP_CLK_SAFETY_US;
    uint64_t min_d = SE64_COOP_INTERP_CLK_MIN_DELAY_US;
    if (default_delay_us > 0u && default_delay_us < min_d) min_d = default_delay_us;
    if (target_us < min_d) target_us = min_d;
    if (target_us > SE64_COOP_INTERP_CLK_MAX_DELAY_US) target_us = SE64_COOP_INTERP_CLK_MAX_DELAY_US;

    tr->clock_min_transit_us  = min_tr;
    tr->clock_target_delay_us = target_us;

    if (is_first) {
        tr->clock_running       = 1u;
        tr->clock_last_adv_us   = arrival_us;
        tr->clock_playback_rate = 1.0;
        tr->clock_error_us      = 0.0;
        double desired = (double)((int64_t)arrival_us - min_tr) - (double)target_us;
        tr->clock_render_tick_us = desired > 0.0 ? desired : 0.0;
    }
}

static inline uint64_t se64_coop_track_clock_advance_(Se64CoopInterpTrack64 *tr,
                                                      uint64_t local_now_us) {
    if (!tr || !tr->clock_running) return local_now_us;
    double delta = (local_now_us > tr->clock_last_adv_us)
                       ? (double)(local_now_us - tr->clock_last_adv_us)
                       : 0.0;
    if (delta > 500000.0) delta = 500000.0; /* cap single-frame hitch at 500 ms */
    tr->clock_last_adv_us = local_now_us;

    double corr = delta * (tr->clock_playback_rate - 1.0);
    double lo = tr->clock_error_us < 0.0 ? tr->clock_error_us : 0.0;
    double hi = tr->clock_error_us > 0.0 ? tr->clock_error_us : 0.0;
    if (corr < lo) corr = lo;
    if (corr > hi) corr = hi;
    tr->clock_render_tick_us += delta + corr;

    double desired = (double)((int64_t)local_now_us - tr->clock_min_transit_us)
                   - (double)tr->clock_target_delay_us;
    if (desired < 0.0) desired = 0.0;
    tr->clock_error_us = desired - tr->clock_render_tick_us;

    if (fabs(tr->clock_error_us) > SE64_COOP_INTERP_CLK_SNAP_ERR_US) {
        tr->clock_render_tick_us = desired;
        tr->clock_playback_rate  = 1.0;
        tr->clock_error_us       = 0.0;
    } else {
        double adj = (tr->clock_error_us / SE64_COOP_INTERP_CLK_FULL_ERR_US) *
                     SE64_COOP_INTERP_CLK_MAX_RATE_ADJ;
        if (adj > SE64_COOP_INTERP_CLK_MAX_RATE_ADJ)  adj = SE64_COOP_INTERP_CLK_MAX_RATE_ADJ;
        if (adj < -SE64_COOP_INTERP_CLK_MAX_RATE_ADJ) adj = -SE64_COOP_INTERP_CLK_MAX_RATE_ADJ;
        tr->clock_playback_rate = 1.0 + adj;
    }
    return (tr->clock_render_tick_us > 0.0) ? (uint64_t)tr->clock_render_tick_us : 0u;
}

static inline int se64_coop_track_push_at_(Se64CoopInterpWorld64 *w,
                                           Se64CoopInterpTrack64 *tr,
                                           uint32_t entity_id,
                                           uint16_t slot,
                                           const Se64CoopEntitySample64 *sample,
                                           uint64_t arrival_now_us) {
    int vrc = se64_coop_interp_sample_valid64(sample, w->cfg.max_coord_abs);
    if (vrc != SE64_COOP_INTERP_OK) {
        ++w->stats.samples_rejected;
        return vrc;
    }

    if (!tr->occupied || tr->entity_id != entity_id) {
        memset(tr, 0, sizeof(*tr));
        tr->occupied  = 1u;
        tr->entity_id = entity_id;
        tr->slot      = slot;
    } else if (tr->count > 0u) {
        const Se64CoopEntitySample64 *newest = &tr->ring[tr->head];
        if (sample->sample_time_us <= newest->sample_time_us) {
            ++w->stats.samples_stale;
            return SE64_COOP_INTERP_ERR_STALE;
        }
    }

    Se64CoopEntitySample64 clean = *sample;
    clean.rot_z = se64_coop_wrap_pi64(clean.rot_z);

    if (tr->count == 0u) {
        tr->head = 0u;
        tr->count = 1u;
    } else {
        tr->head = (tr->head + 1u) % SE64_COOP_INTERP_RING_CAP;
        if (tr->count < SE64_COOP_INTERP_RING_CAP) {
            ++tr->count;
        }
    }
    tr->ring[tr->head] = clean;
    tr->last_push_time_us = clean.sample_time_us;
    if (arrival_now_us != 0u) {
        se64_coop_track_clock_add_(tr, arrival_now_us, clean.sample_time_us, w->cfg.interp_delay_us);
    }
    ++w->stats.samples_pushed;
    return SE64_COOP_INTERP_OK;
}

static inline int se64_coop_track_push_(Se64CoopInterpWorld64 *w,
                                        Se64CoopInterpTrack64 *tr,
                                        uint32_t entity_id,
                                        uint16_t slot,
                                        const Se64CoopEntitySample64 *sample) {
    return se64_coop_track_push_at_(w, tr, entity_id, slot, sample, 0u);
}

static inline int se64_coop_interp_push_player_at64(Se64CoopInterpWorld64 *w,
                                                    uint32_t player_id,
                                                    uint16_t slot,
                                                    const Se64CoopEntitySample64 *sample,
                                                    uint64_t local_now_us) {
    if (!w || !sample || slot >= SE64_COOP_MAX_REMOTE_PLAYERS) {
        if (w) ++w->stats.samples_rejected;
        return SE64_COOP_INTERP_ERR_ARG;
    }
    return se64_coop_track_push_at_(w, &w->players[slot], player_id, slot, sample, local_now_us);
}

static inline int se64_coop_interp_push_player64(Se64CoopInterpWorld64 *w,
                                                 uint32_t player_id,
                                                 uint16_t slot,
                                                 const Se64CoopEntitySample64 *sample) {
    return se64_coop_interp_push_player_at64(w, player_id, slot, sample, 0u);
}

static inline void se64_coop_interp_remove_player64(Se64CoopInterpWorld64 *w,
                                                    uint32_t player_id) {
    if (!w) return;
    for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        if (w->players[i].occupied && w->players[i].entity_id == player_id) {
            memset(&w->players[i], 0, sizeof(w->players[i]));
        }
    }
}

static inline int se64_coop_interp_push_npc_at64(Se64CoopInterpWorld64 *w,
                                                 uint32_t net_id,
                                                 const Se64CoopEntitySample64 *sample,
                                                 uint64_t local_now_us) {
    if (!w || !sample || net_id == 0u) {
        if (w) ++w->stats.samples_rejected;
        return SE64_COOP_INTERP_ERR_ARG;
    }
    /* Validate before allocating/evicting an NPC slot! */
    int vrc = se64_coop_interp_sample_valid64(sample, w->cfg.max_coord_abs);
    if (vrc != SE64_COOP_INTERP_OK) {
        ++w->stats.samples_rejected;
        return vrc;
    }

    int free_idx = -1;
    int lru_idx = 0;
    uint64_t lru_time = UINT64_MAX;
    for (uint32_t i = 0u; i < SE64_COOP_MAX_MIRRORED_NPCS; ++i) {
        if (w->npcs[i].occupied && w->npcs[i].entity_id == net_id) {
            return se64_coop_track_push_at_(w, &w->npcs[i], net_id, (uint16_t)i, sample, local_now_us);
        }
        if (!w->npcs[i].occupied && free_idx < 0) {
            free_idx = (int)i;
        }
        if (w->npcs[i].occupied && w->npcs[i].last_push_time_us < lru_time) {
            lru_time = w->npcs[i].last_push_time_us;
            lru_idx = (int)i;
        }
    }

    int target = free_idx;
    if (target < 0) {
        target = lru_idx;
        ++w->stats.npc_evictions;
    }
    return se64_coop_track_push_at_(w, &w->npcs[target], net_id, (uint16_t)target, sample, local_now_us);
}

static inline int se64_coop_interp_push_npc64(Se64CoopInterpWorld64 *w,
                                              uint32_t net_id,
                                              const Se64CoopEntitySample64 *sample) {
    return se64_coop_interp_push_npc_at64(w, net_id, sample, 0u);
}

/* ------------------------------------------------------------------------- evaluation & LOD */

static inline void se64_coop_pose_copy_meta_(Se64CoopInterpPose64 *out,
                                             const Se64CoopInterpTrack64 *tr,
                                             const Se64CoopEntitySample64 *src,
                                             uint64_t render_time_us) {
    out->valid             = 1u;
    out->graph_vars_active = 1u;
    out->entity_id         = tr->entity_id;
    out->slot              = tr->slot;
    out->cell_form_id      = src->cell_form_id;
    out->flags             = src->flags;
    out->move_dir          = src->move_dir;
    out->speed             = src->speed;
    out->anim_state_id     = src->anim_state_id;
    out->n_anim_vars       = src->n_anim_vars;
    for (uint8_t i = 0u; i < src->n_anim_vars && i < SE64_COOP_MAX_ANIM_VARS; ++i) {
        out->anim_var_idx[i] = src->anim_var_idx[i];
        out->anim_var_val[i] = src->anim_var_val[i];
    }
    out->health_pct     = src->health_pct;
    out->magicka_pct    = src->magicka_pct;
    out->stamina_pct    = src->stamina_pct;
    out->render_time_us = render_time_us;
}

static inline int se64_coop_interp_eval_track64(Se64CoopInterpWorld64 *w,
                                                Se64CoopInterpTrack64 *tr,
                                                uint64_t now_us,
                                                Se64CoopInterpPose64 *out) {
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (!w || !tr || !tr->occupied || tr->count == 0u) return 0;

    uint64_t render_us = tr->clock_running
                             ? se64_coop_track_clock_advance_(tr, now_us)
                             : ((now_us > w->cfg.interp_delay_us)
                                    ? (now_us - w->cfg.interp_delay_us)
                                    : 0u);

    const Se64CoopEntitySample64 *oldest = se64_coop_track_at_(tr, 0u);
    const Se64CoopEntitySample64 *newest = se64_coop_track_at_(tr, tr->count - 1u);

    /* Case 1: render time <= oldest sample -> hold oldest cleanly. */
    if (render_us <= oldest->sample_time_us || tr->count == 1u) {
        if (render_us <= newest->sample_time_us) {
            se64_coop_pose_copy_meta_(out, tr, oldest, render_us);
            memcpy(out->pos, oldest->pos, sizeof(out->pos));
            out->rot_z = oldest->rot_z;
            out->rot_x = oldest->rot_x;
            ++w->stats.eval_interpolated;
            return 1;
        }
    }

    /* Case 2: render time inside [oldest, newest] -> interpolate or snap-teleport. */
    if (render_us <= newest->sample_time_us) {
        const Se64CoopEntitySample64 *s0 = oldest;
        const Se64CoopEntitySample64 *s1 = newest;
        for (uint32_t i = 0u; i + 1u < tr->count; ++i) {
            const Se64CoopEntitySample64 *a = se64_coop_track_at_(tr, i);
            const Se64CoopEntitySample64 *b = se64_coop_track_at_(tr, i + 1u);
            if (render_us >= a->sample_time_us && render_us <= b->sample_time_us) {
                s0 = a;
                s1 = b;
                break;
            }
        }

        float snap_sq = w->cfg.snap_dist_units * w->cfg.snap_dist_units;
        float dist_sq = se64_coop_dist3_sq64(s0->pos, s1->pos);
        if (s0->cell_form_id != s1->cell_form_id || dist_sq > snap_sq) {
            /* Instant snap-teleport (COOP-PLAN §3.5: > 5 m jump or cell change). */
            se64_coop_pose_copy_meta_(out, tr, s1, render_us);
            memcpy(out->pos, s1->pos, sizeof(out->pos));
            out->rot_z   = s1->rot_z;
            out->rot_x   = s1->rot_x;
            out->snapped = 1u;
            ++w->stats.eval_snapped;
            return 1;
        }

        uint64_t span = s1->sample_time_us - s0->sample_time_us;
        float t = (span > 0u) ? ((float)(render_us - s0->sample_time_us) / (float)span) : 1.0f;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;

        se64_coop_pose_copy_meta_(out, tr, (t >= 0.5f) ? s1 : s0, render_us);
        for (unsigned i = 0u; i < 3u; ++i) {
            out->pos[i] = s0->pos[i] + (s1->pos[i] - s0->pos[i]) * t;
        }
        out->rot_z = se64_coop_lerp_angle64(s0->rot_z, s1->rot_z, t);
        out->rot_x = s0->rot_x + (s1->rot_x - s0->rot_x) * t;
        ++w->stats.eval_interpolated;
        return 1;
    }

    /* Case 3: render time > newest sample -> bounded velocity extrapolation (<= max_extrap_us). */
    uint64_t dt_us = render_us - newest->sample_time_us;
    if (dt_us > w->cfg.max_extrap_us) {
        dt_us = w->cfg.max_extrap_us;
    }
    float dt_s = (float)dt_us * 1.0e-6f;

    float vx = newest->vel[0];
    float vy = newest->vel[1];
    float vz = newest->vel[2];
    if (vx == 0.0f && vy == 0.0f && vz == 0.0f && tr->count >= 2u) {
        const Se64CoopEntitySample64 *prev = se64_coop_track_at_(tr, tr->count - 2u);
        float snap_sq = w->cfg.snap_dist_units * w->cfg.snap_dist_units;
        if (prev->cell_form_id == newest->cell_form_id &&
            newest->sample_time_us > prev->sample_time_us &&
            se64_coop_dist3_sq64(prev->pos, newest->pos) <= snap_sq) {
            float prev_dt = (float)(newest->sample_time_us - prev->sample_time_us) * 1.0e-6f;
            if (prev_dt > 1.0e-4f) {
                vx = (newest->pos[0] - prev->pos[0]) / prev_dt;
                vy = (newest->pos[1] - prev->pos[1]) / prev_dt;
                vz = (newest->pos[2] - prev->pos[2]) / prev_dt;
            }
        }
    }

    float dx = vx * dt_s;
    float dy = vy * dt_s;
    float dz = vz * dt_s;
    float dsq = dx * dx + dy * dy + dz * dz;
    float max_step = w->cfg.snap_dist_units;
    if (dsq > max_step * max_step) {
        float scale = max_step / sqrtf(dsq);
        dx *= scale;
        dy *= scale;
        dz *= scale;
    }

    se64_coop_pose_copy_meta_(out, tr, newest, render_us);
    out->pos[0] = newest->pos[0] + dx;
    out->pos[1] = newest->pos[1] + dy;
    out->pos[2] = newest->pos[2] + dz;
    for (unsigned i = 0u; i < 3u; ++i) {
        if (!isfinite(out->pos[i])) out->pos[i] = newest->pos[i];
        if (out->pos[i] > w->cfg.max_coord_abs)  out->pos[i] = w->cfg.max_coord_abs;
        if (out->pos[i] < -w->cfg.max_coord_abs) out->pos[i] = -w->cfg.max_coord_abs;
    }
    out->rot_z        = newest->rot_z;
    out->rot_x        = newest->rot_x;
    out->extrapolated = 1u;
    out->extrap_us    = dt_us;
    ++w->stats.eval_extrapolated;
    return 1;
}

/* Puppet LOD helper (COOP-PLAN §6.10): drop graph-var sync beyond 20 m (1400 units).
 * Returns 1 if graph vars are retained, 0 if dropped due to LOD distance. */
static inline int se64_coop_interp_apply_lod64(Se64CoopInterpWorld64 *w,
                                               const float viewer_pos[3],
                                               Se64CoopInterpPose64 *pose) {
    if (!w || !pose || !pose->valid) return 0;
    if (!viewer_pos || !isfinite(viewer_pos[0]) || !isfinite(viewer_pos[1]) ||
        !isfinite(viewer_pos[2])) {
        return 1;
    }
    float dist_sq = se64_coop_dist3_sq64(viewer_pos, pose->pos);
    float lod_sq = w->cfg.lod_graph_var_dist * w->cfg.lod_graph_var_dist;
    if (dist_sq > lod_sq) {
        if (pose->n_anim_vars > 0u) {
            ++w->stats.lod_graph_vars_dropped;
        }
        pose->n_anim_vars       = 0u;
        pose->graph_vars_active = 0u;
        return 0;
    }
    pose->graph_vars_active = 1u;
    return 1;
}

static inline int se64_coop_interp_eval_player64(Se64CoopInterpWorld64 *w,
                                                 uint16_t slot,
                                                 uint64_t now_us,
                                                 const float viewer_pos_or_null[3],
                                                 int apply_lod,
                                                 Se64CoopInterpPose64 *out) {
    if (!w || slot >= SE64_COOP_MAX_REMOTE_PLAYERS) return 0;
    if (!se64_coop_interp_eval_track64(w, &w->players[slot], now_us, out)) return 0;
    if (apply_lod && viewer_pos_or_null) {
        (void)se64_coop_interp_apply_lod64(w, viewer_pos_or_null, out);
    }
    return 1;
}

static inline int se64_coop_interp_eval_npc64(Se64CoopInterpWorld64 *w,
                                              uint32_t net_id,
                                              uint64_t now_us,
                                              const float viewer_pos_or_null[3],
                                              int apply_lod,
                                              Se64CoopInterpPose64 *out) {
    if (!w || !out || net_id == 0u) return 0;
    for (uint32_t i = 0u; i < SE64_COOP_MAX_MIRRORED_NPCS; ++i) {
        if (w->npcs[i].occupied && w->npcs[i].entity_id == net_id) {
            if (!se64_coop_interp_eval_track64(w, &w->npcs[i], now_us, out)) return 0;
            if (apply_lod && viewer_pos_or_null) {
                (void)se64_coop_interp_apply_lod64(w, viewer_pos_or_null, out);
            }
            return 1;
        }
    }
    memset(out, 0, sizeof(*out));
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_COOP_INTERP64_H */
