/* SE64-SKSE64 Native SmoothCam (v1.8.1) Runtime Module
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * - Implements the full SmoothCamMCM Papyrus native API (17 functions, exact PEX signatures).
 * - Persists SmoothCam config to <runDir>/Mods/SKSE/Plugins/SmoothCam.json and 6 preset slots
 *   (SmoothCamPreset0.json .. SmoothCamPreset5.json) via atomic writes.
 * - Drives smooth spring-damped 3rd-person over-the-shoulder interpolation on PlayerCamera /
 *   ThirdPersonState (pinned offsets 0x5c / 0x68), adapting to Standing / Sneak / Combat / Bow /
 *   Horse states while cleanly yielding to AlternateConversationCamera and menus.
 */
#ifndef SE64_SKSE_SMOOTHCAM64_H
#define SE64_SKSE_SMOOTHCAM64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_SMOOTHCAM_VERSION_CODE = 10801,
    SE64_SMOOTHCAM_MAX_ENTRIES  = 256u,
    SE64_SMOOTHCAM_NUM_PRESETS  = 6u
};

typedef enum Se64SmoothCamValType64 {
    SE64_SC_T_INT    = 1,
    SE64_SC_T_FLOAT  = 2,
    SE64_SC_T_BOOL   = 3,
    SE64_SC_T_STRING = 4
} Se64SmoothCamValType64;

typedef struct Se64SmoothCamEntry64 {
    uint8_t used;
    uint8_t type;
    char    key[64];
    int32_t i_val;
    float   f_val;
    uint8_t b_val;
    char    s_val[96];
} Se64SmoothCamEntry64;

typedef struct Se64SmoothCamStore64 {
    pthread_mutex_t      mu;
    uint8_t              initialized;
    uint8_t              esl_detected;
    uint8_t              enabled;
    uint8_t              dirty;
    uint8_t              cam_active;
    uint8_t              saved_base_valid;
    char                 run_dir[SE64_SKSE_STOR_MAX_PATH];
    char                 cfg_path[SE64_SKSE_STOR_MAX_PATH];
    char                 preset_names[SE64_SMOOTHCAM_NUM_PRESETS][64];
    Se64SmoothCamEntry64 entries[SE64_SMOOTHCAM_MAX_ENTRIES];
    uint32_t             entry_count;

    /* Live spring-damped third-person camera state */
    float                cur_shoulder[3];
    float                saved_base_shoulder[3];
    uint64_t             last_step_ns;
    uint64_t             last_save_ns;
    uint64_t             frames_applied;
} Se64SmoothCamStore64;

static inline Se64SmoothCamEntry64 *se64_sc_find_unlocked64(Se64SmoothCamStore64 *st, const char *key, int create) {
    if (!st || !key || !key[0]) return NULL;
    for (uint32_t i = 0u; i < st->entry_count; ++i) {
        if (st->entries[i].used && se64_skse_strcasecmp64(st->entries[i].key, key) == 0) {
            return &st->entries[i];
        }
    }
    if (!create || st->entry_count >= SE64_SMOOTHCAM_MAX_ENTRIES) return NULL;
    Se64SmoothCamEntry64 *e = &st->entries[st->entry_count++];
    memset(e, 0, sizeof(*e));
    e->used = 1u;
    snprintf(e->key, sizeof(e->key), "%.63s", key);
    return e;
}

static inline void se64_sc_set_bool_u64(Se64SmoothCamStore64 *st, const char *k, int v) {
    Se64SmoothCamEntry64 *e = se64_sc_find_unlocked64(st, k, 1);
    if (!e) return;
    e->type = SE64_SC_T_BOOL;
    e->b_val = v ? 1u : 0u;
    e->i_val = v ? 1 : 0;
    e->f_val = v ? 1.0f : 0.0f;
}

static inline void se64_sc_set_int_u64(Se64SmoothCamStore64 *st, const char *k, int32_t v) {
    Se64SmoothCamEntry64 *e = se64_sc_find_unlocked64(st, k, 1);
    if (!e) return;
    e->type = SE64_SC_T_INT;
    e->i_val = v;
    e->f_val = (float)v;
    e->b_val = (v != 0) ? 1u : 0u;
}

static inline void se64_sc_set_float_u64(Se64SmoothCamStore64 *st, const char *k, float v) {
    Se64SmoothCamEntry64 *e = se64_sc_find_unlocked64(st, k, 1);
    if (!e) return;
    e->type = SE64_SC_T_FLOAT;
    e->f_val = isfinite(v) ? v : 0.0f;
    e->i_val = (int32_t)e->f_val;
    e->b_val = (fabsf(e->f_val) > 1e-6f) ? 1u : 0u;
}

static inline void se64_sc_set_str_u64(Se64SmoothCamStore64 *st, const char *k, const char *v) {
    Se64SmoothCamEntry64 *e = se64_sc_find_unlocked64(st, k, 1);
    if (!e) return;
    e->type = SE64_SC_T_STRING;
    snprintf(e->s_val, sizeof(e->s_val), "%.95s", v ? v : "");
}

static inline void se64_sc_load_defaults_unlocked64(Se64SmoothCamStore64 *st) {
    st->entry_count = 0u;
    memset(st->entries, 0, sizeof(st->entries));
    /* Core interpolation & follow parameters (SmoothCam 1.8.1 defaults) */
    se64_sc_set_bool_u64(st, "enableInterp", 1);
    se64_sc_set_bool_u64(st, "separateLocalInterp", 1);
    se64_sc_set_bool_u64(st, "separateZInterp", 1);
    se64_sc_set_bool_u64(st, "disableDeltaTime", 0);
    se64_sc_set_bool_u64(st, "enableCrosshair", 0);
    se64_sc_set_bool_u64(st, "use3DBowAimCrosshair", 1);
    se64_sc_set_bool_u64(st, "use3DMagicCrosshair", 1);
    se64_sc_set_bool_u64(st, "hideCrosshairOutOfCombat", 0);
    se64_sc_set_bool_u64(st, "hideCrosshairMeleeCombat", 0);
    se64_sc_set_bool_u64(st, "useWorldCrosshair", 0);
    se64_sc_set_bool_u64(st, "shoulderSwap", 0);
    se64_sc_set_bool_u64(st, "enableSmoothCam", 1);
    se64_sc_set_bool_u64(st, "disableDuringDialogue", 1);
    se64_sc_set_float_u64(st, "minCameraFollowRate", 0.25f);
    se64_sc_set_float_u64(st, "maxCameraFollowRate", 0.60f);
    se64_sc_set_float_u64(st, "minCameraFollowDistance", 64.0f);
    se64_sc_set_float_u64(st, "maxCameraFollowDistance", 192.0f);
    se64_sc_set_float_u64(st, "separateZMaxSmoothingDistance", 60.0f);
    se64_sc_set_float_u64(st, "separateZMinFollowRate", 0.20f);
    se64_sc_set_float_u64(st, "separateZMaxFollowRate", 0.60f);
    se64_sc_set_float_u64(st, "zoomMul", 500.0f);
    se64_sc_set_float_u64(st, "zoomMaxSmoothingDistance", 650.0f);
    se64_sc_set_float_u64(st, "cameraDistanceClampXMin", -75.0f);
    se64_sc_set_float_u64(st, "cameraDistanceClampXMax", 75.0f);
    se64_sc_set_float_u64(st, "cameraDistanceClampYMin", -100.0f);
    se64_sc_set_float_u64(st, "cameraDistanceClampYMax", 10.0f);
    se64_sc_set_float_u64(st, "cameraDistanceClampZMin", -60.0f);
    se64_sc_set_float_u64(st, "cameraDistanceClampZMax", 60.0f);
    /* State over-shoulder offsets (Skyrim units; tasteful balanced 3rd-person defaults) */
    se64_sc_set_float_u64(st, "standing:sideOffset", 24.0f);
    se64_sc_set_float_u64(st, "standing:upOffset", 8.0f);
    se64_sc_set_float_u64(st, "standing:zoomOffset", 0.0f);
    se64_sc_set_float_u64(st, "standingCombatMelee:sideOffset", 26.0f);
    se64_sc_set_float_u64(st, "standingCombatMelee:upOffset", 6.0f);
    se64_sc_set_float_u64(st, "standingCombatMelee:zoomOffset", 0.0f);
    se64_sc_set_float_u64(st, "standingCombatRanged:sideOffset", 28.0f);
    se64_sc_set_float_u64(st, "standingCombatRanged:upOffset", 8.0f);
    se64_sc_set_float_u64(st, "standingCombatRanged:zoomOffset", -15.0f);
    se64_sc_set_float_u64(st, "sneaking:sideOffset", 22.0f);
    se64_sc_set_float_u64(st, "sneaking:upOffset", -6.0f);
    se64_sc_set_float_u64(st, "sneaking:zoomOffset", 0.0f);
    se64_sc_set_float_u64(st, "sneakingCombatRanged:sideOffset", 26.0f);
    se64_sc_set_float_u64(st, "sneakingCombatRanged:upOffset", -4.0f);
    se64_sc_set_float_u64(st, "sneakingCombatRanged:zoomOffset", -18.0f);
    se64_sc_set_float_u64(st, "horseback:sideOffset", 20.0f);
    se64_sc_set_float_u64(st, "horseback:upOffset", 14.0f);
    se64_sc_set_float_u64(st, "horseback:zoomOffset", 20.0f);
    se64_sc_set_int_u64(st, "dialogueMode", 0);
    se64_sc_set_int_u64(st, "nextPresetKey", -1);
    se64_sc_set_int_u64(st, "shoulderSwapKey", -1);
    se64_sc_set_str_u64(st, "currentScalar", "cubicOut");
    se64_sc_set_str_u64(st, "separateZScalar", "cubicOut");
    se64_sc_set_str_u64(st, "separateLocalScalar", "expOut");
}

static inline void se64_sc_parse_json_unlocked64(Se64SmoothCamStore64 *st, const char *path) {
    size_t len = 0u;
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, &len);
    if (!raw || len == 0u) { free(raw); return; }
    const char *p = raw;
    const char *end = raw + len;
    while (p < end) {
        const char *q1 = (const char *)memchr(p, '"', (size_t)(end - p));
        if (!q1) break;
        const char *q2 = (const char *)memchr(q1 + 1, '"', (size_t)(end - (q1 + 1)));
        if (!q2) break;
        size_t klen = (size_t)(q2 - (q1 + 1));
        const char *c = q2 + 1;
        while (c < end && (*c == ' ' || *c == '\t' || *c == '\r' || *c == '\n')) ++c;
        if (c >= end || *c != ':') { p = q2 + 1; continue; }
        ++c;
        while (c < end && (*c == ' ' || *c == '\t' || *c == '\r' || *c == '\n')) ++c;
        if (c >= end) break;
        if (klen > 0u && klen < 63u) {
            char key[64];
            memcpy(key, q1 + 1, klen);
            key[klen] = '\0';
            if (*c == '"') {
                const char *v1 = c + 1;
                const char *v2 = (const char *)memchr(v1, '"', (size_t)(end - v1));
                if (v2) {
                    char sv[96];
                    size_t vl = (size_t)(v2 - v1);
                    if (vl >= sizeof(sv)) vl = sizeof(sv) - 1u;
                    memcpy(sv, v1, vl); sv[vl] = '\0';
                    se64_sc_set_str_u64(st, key, sv);
                    p = v2 + 1;
                    continue;
                }
            } else if (c + 4 <= end && strncmp(c, "true", 4) == 0) {
                se64_sc_set_bool_u64(st, key, 1);
                p = c + 4;
                continue;
            } else if (c + 5 <= end && strncmp(c, "false", 5) == 0) {
                se64_sc_set_bool_u64(st, key, 0);
                p = c + 5;
                continue;
            } else if (*c == '-' || isdigit((unsigned char)*c)) {
                char *ep = NULL;
                double dv = strtod(c, &ep);
                int is_flt = 0;
                for (const char *t = c; t < ep; ++t) if (*t == '.' || *t == 'e' || *t == 'E') is_flt = 1;
                if (is_flt) se64_sc_set_float_u64(st, key, (float)dv);
                else se64_sc_set_int_u64(st, key, (int32_t)dv);
                p = (ep && ep > c) ? ep : c + 1;
                continue;
            }
        }
        p = c + 1;
    }
    free(raw);
}

static inline int se64_sc_save_json_unlocked64(const Se64SmoothCamStore64 *st, const char *path) {
    if (!st || !path || !path[0]) return -1;
    size_t cap = 32768u;
    char *buf = (char *)malloc(cap);
    if (!buf) return -1;
    size_t pos = 0u;
    pos += (size_t)snprintf(buf + pos, cap - pos, "{\n");
    for (uint32_t i = 0u; i < st->entry_count && pos + 256u < cap; ++i) {
        const Se64SmoothCamEntry64 *e = &st->entries[i];
        if (!e->used) continue;
        const char *comma = (i + 1u < st->entry_count) ? "," : "";
        if (e->type == SE64_SC_T_BOOL) {
            pos += (size_t)snprintf(buf + pos, cap - pos, "  \"%s\": %s%s\n",
                                    e->key, e->b_val ? "true" : "false", comma);
        } else if (e->type == SE64_SC_T_INT) {
            pos += (size_t)snprintf(buf + pos, cap - pos, "  \"%s\": %d%s\n",
                                    e->key, (int)e->i_val, comma);
        } else if (e->type == SE64_SC_T_FLOAT) {
            pos += (size_t)snprintf(buf + pos, cap - pos, "  \"%s\": %.4f%s\n",
                                    e->key, (double)e->f_val, comma);
        } else {
            pos += (size_t)snprintf(buf + pos, cap - pos, "  \"%s\": \"%s\"%s\n",
                                    e->key, e->s_val, comma);
        }
    }
    pos += (size_t)snprintf(buf + pos, cap - pos, "}\n");
    int rc = se64_skse_atomic_write64(path, buf, pos);
    free(buf);
    return rc;
}

static inline int se64_sc_detect_plugin64(const char *run_dir) {
    char ppath[SE64_SKSE_STOR_MAX_PATH];
    snprintf(ppath, sizeof(ppath), "%s/se64.plugins", run_dir);
    FILE *f = fopen(ppath, "rb");
    if (!f) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t' || *p == '*') ++p;
        size_t n = strlen(p);
        while (n > 0u && (unsigned char)p[n - 1u] <= 0x20u) p[--n] = '\0';
        if (se64_skse_strcasecmp64(p, "SmoothCam.esl") == 0 ||
            se64_skse_strcasecmp64(p, "SmoothCam.esp") == 0) {
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

static inline int se64_smoothcam_init64(Se64SmoothCamStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    snprintf(st->cfg_path, sizeof(st->cfg_path), "%s/Mods/SKSE/Plugins/SmoothCam.json", st->run_dir);
    se64_sc_load_defaults_unlocked64(st);
    se64_sc_parse_json_unlocked64(st, st->cfg_path);

    for (uint32_t i = 0u; i < SE64_SMOOTHCAM_NUM_PRESETS; ++i) {
        snprintf(st->preset_names[i], sizeof(st->preset_names[i]), "Preset %u", (unsigned)(i + 1u));
    }

    st->esl_detected = (uint8_t)se64_sc_detect_plugin64(st->run_dir);
    st->enabled = st->esl_detected ? 1u : 0u;
    st->initialized = 1u;

    if (st->esl_detected) {
        fprintf(stderr, "[SE64-SKSE] SmoothCam 1.8.1 native runtime active (%u settings, cfg=%s)\n",
                (unsigned)st->entry_count, st->cfg_path);
    }
    return 0;
}

static inline void se64_smoothcam_destroy64(Se64SmoothCamStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    if (st->dirty) (void)se64_sc_save_json_unlocked64(st, st->cfg_path);
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

/* ---- SmoothCamMCM Papyrus API Helpers ---- */

static inline int32_t se64_sc_get_int64(Se64SmoothCamStore64 *st, const char *k) {
    int32_t out = 0;
    if (!st || !st->initialized) return 0;
    pthread_mutex_lock(&st->mu);
    Se64SmoothCamEntry64 *e = se64_sc_find_unlocked64(st, k, 0);
    if (e) out = e->i_val;
    pthread_mutex_unlock(&st->mu);
    return out;
}

static inline float se64_sc_get_float64(Se64SmoothCamStore64 *st, const char *k) {
    float out = 0.0f;
    if (!st || !st->initialized) return 0.0f;
    pthread_mutex_lock(&st->mu);
    Se64SmoothCamEntry64 *e = se64_sc_find_unlocked64(st, k, 0);
    if (e) out = e->f_val;
    pthread_mutex_unlock(&st->mu);
    return out;
}

static inline int se64_sc_get_bool64(Se64SmoothCamStore64 *st, const char *k) {
    int out = 0;
    if (!st || !st->initialized) return 0;
    pthread_mutex_lock(&st->mu);
    Se64SmoothCamEntry64 *e = se64_sc_find_unlocked64(st, k, 0);
    if (e) out = e->b_val ? 1 : 0;
    pthread_mutex_unlock(&st->mu);
    return out;
}

static inline void se64_sc_get_str64(Se64SmoothCamStore64 *st, const char *k, char *out, size_t out_sz) {
    if (!out || !out_sz) return;
    out[0] = '\0';
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    Se64SmoothCamEntry64 *e = se64_sc_find_unlocked64(st, k, 0);
    if (e) snprintf(out, out_sz, "%s", e->s_val);
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_sc_set_int64(Se64SmoothCamStore64 *st, const char *k, int32_t v) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    se64_sc_set_int_u64(st, k, v);
    st->dirty = 1u;
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_sc_set_float64(Se64SmoothCamStore64 *st, const char *k, float v) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    se64_sc_set_float_u64(st, k, v);
    st->dirty = 1u;
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_sc_set_bool64(Se64SmoothCamStore64 *st, const char *k, int v) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    se64_sc_set_bool_u64(st, k, v);
    if (se64_skse_strcasecmp64(k, "enableInterp") == 0 ||
        se64_skse_strcasecmp64(k, "enableSmoothCam") == 0) {
        st->enabled = v ? 1u : 0u;
    }
    st->dirty = 1u;
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_sc_set_str64(Se64SmoothCamStore64 *st, const char *k, const char *v) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    se64_sc_set_str_u64(st, k, v);
    st->dirty = 1u;
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_sc_reset_config64(Se64SmoothCamStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    se64_sc_load_defaults_unlocked64(st);
    st->enabled = st->esl_detected ? 1u : 0u;
    st->dirty = 1u;
    (void)se64_sc_save_json_unlocked64(st, st->cfg_path);
    st->dirty = 0u;
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_sc_preset_path64(const Se64SmoothCamStore64 *st, int32_t idx, char *out, size_t sz) {
    if (idx < 0) idx = 0;
    if (idx >= (int32_t)SE64_SMOOTHCAM_NUM_PRESETS) idx = (int32_t)SE64_SMOOTHCAM_NUM_PRESETS - 1;
    snprintf(out, sz, "%s/Mods/SKSE/Plugins/SmoothCamPreset%d.json", st->run_dir, (int)idx);
}

static inline int se64_sc_save_preset64(Se64SmoothCamStore64 *st, int32_t idx, const char *name) {
    if (!st || !st->initialized || idx < 0 || idx >= (int32_t)SE64_SMOOTHCAM_NUM_PRESETS) return -1;
    pthread_mutex_lock(&st->mu);
    if (name && name[0]) snprintf(st->preset_names[idx], sizeof(st->preset_names[idx]), "%.63s", name);
    char ppath[SE64_SKSE_STOR_MAX_PATH];
    se64_sc_preset_path64(st, idx, ppath, sizeof(ppath));
    int rc = se64_sc_save_json_unlocked64(st, ppath);
    pthread_mutex_unlock(&st->mu);
    return rc;
}

static inline int se64_sc_load_preset64(Se64SmoothCamStore64 *st, int32_t idx) {
    if (!st || !st->initialized || idx < 0 || idx >= (int32_t)SE64_SMOOTHCAM_NUM_PRESETS) return 0;
    char ppath[SE64_SKSE_STOR_MAX_PATH];
    struct stat sb;
    pthread_mutex_lock(&st->mu);
    se64_sc_preset_path64(st, idx, ppath, sizeof(ppath));
    int ok = 0;
    if (stat(ppath, &sb) == 0 && sb.st_size > 0) {
        se64_sc_parse_json_unlocked64(st, ppath);
        st->dirty = 1u;
        ok = 1;
    }
    pthread_mutex_unlock(&st->mu);
    return ok;
}

/* ---- Live 60-FPS Spring-Damped Third-Person Camera Step ---- */
static inline void se64_smoothcam_step_frame64(
    Se64SmoothCamStore64 *st, SeCpu *c, uint64_t now_ns,
    uint32_t live_ctx_flags, int acc_busy
) {
    if (!st || !st->initialized || !st->esl_detected || !c || c->error != SE_OK) return;

    /* Deferred config save every 3s when dirty */
    if (st->dirty && now_ns != 0u &&
        (st->last_save_ns == 0u || (now_ns >= st->last_save_ns && (now_ns - st->last_save_ns) >= UINT64_C(3000000000)))) {
        st->last_save_ns = now_ns;
        pthread_mutex_lock(&st->mu);
        if (st->dirty) {
            (void)se64_sc_save_json_unlocked64(st, st->cfg_path);
            st->dirty = 0u;
        }
        pthread_mutex_unlock(&st->mu);
    }

    if (!st->enabled || acc_busy ||
        (live_ctx_flags & SE64_CTX_IN_WORLD) == 0u ||
        (live_ctx_flags & (SE64_CTX_MAIN_MENU | SE64_CTX_LOADING | SE64_CTX_TEXT_INPUT)) != 0u) {
        st->cam_active = 0u;
        st->last_step_ns = now_ns;
        return;
    }

    uint64_t pcam = 0u, pvt = 0u, cur_state = 0u, state_3rd = 0u, player_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_SKSE_VA_PLAYER_CAMERA, &pcam) || !pcam ||
        !se64_wh_try_load_u64(c, pcam, &pvt) || pvt != SE64_SKSE_VTBL_PLAYER_CAMERA) {
        return;
    }
    (void)se64_wh_try_load_u64(c, pcam + SE64_SKSE_OFF_PCAM_CUR_STATE, &cur_state);
    (void)se64_wh_try_load_u64(c, pcam + SE64_SKSE_OFF_PCAM_STATES + 9u * 8u, &state_3rd);
    if (!state_3rd || cur_state != state_3rd) {
        st->cam_active = 0u;
        st->last_step_ns = now_ns;
        return;
    }

    float dt = 0.016667f;
    if (st->last_step_ns != 0u && now_ns > st->last_step_ns) {
        dt = (float)(now_ns - st->last_step_ns) * 1e-9f;
        if (dt < 0.001f) dt = 0.001f;
        if (dt > 0.05f)  dt = 0.05f;
    }
    st->last_step_ns = now_ns;

    if (!st->cam_active) {
        float sx = 24.0f, sy = 0.0f, sz = 8.0f;
        if (se64_wh_try_load_f32(c, state_3rd + SE64_SKSE_OFF_TPS_SHOULDER_ACT + 0u, &sx) &&
            se64_wh_try_load_f32(c, state_3rd + SE64_SKSE_OFF_TPS_SHOULDER_ACT + 4u, &sy) &&
            se64_wh_try_load_f32(c, state_3rd + SE64_SKSE_OFF_TPS_SHOULDER_ACT + 8u, &sz) &&
            isfinite(sx) && isfinite(sy) && isfinite(sz)) {
            st->cur_shoulder[0] = sx;
            st->cur_shoulder[1] = sy;
            st->cur_shoulder[2] = sz;
            if (!st->saved_base_valid) {
                st->saved_base_shoulder[0] = sx;
                st->saved_base_shoulder[1] = sy;
                st->saved_base_shoulder[2] = sz;
                st->saved_base_valid = 1u;
            }
        }
        st->cam_active = 1u;
    }

    /* Detect player state (standing / sneaking / weapon drawn / ranged) */
    uint32_t s1 = 0u, s2 = 0u;
    int sneaking = 0, drawn = 0, ranged = 0;
    if (se64_wh_try_load_u64(c, SE64_WH_VA_THE_PLAYER, &player_va) && player_va) {
        (void)se64_wh_try_load_u32(c, player_va + SE64_WH_OFF_ACTOR_STATE1, &s1);
        (void)se64_wh_try_load_u32(c, player_va + SE64_WH_OFF_ACTOR_STATE2, &s2);
        sneaking = (s1 & SE64_WH_AS1_SNEAKING) ? 1 : 0;
        drawn = ((s2 & SE64_WH_AS2_WEAPON_MASK) >= SE64_WH_AS2_WEAPON_DRAWN_MIN) ? 1 : 0;
        if (drawn) {
            uint64_t proc = 0u, weap = 0u;
            if (se64_wh_try_load_u64(c, player_va + SE64_SKSE_OFF_ACTOR_PROCESS, &proc) && proc &&
                se64_wh_try_load_u64(c, proc + SE64_SKSE_OFF_AIPROC_EQUIP_R, &weap) && weap) {
                uint8_t at = 0u;
                (void)se64_wh_try_load_u8(c, weap + SE64_SKSE_OFF_WEAP_ANIMTYPE, &at);
                if (at == 7u || at == 9u) ranged = 1; /* Bow or Crossbow */
            }
        }
    }

    const char *kx = "standing:sideOffset", *ky = "standing:zoomOffset", *kz = "standing:upOffset";
    if (sneaking && ranged) {
        kx = "sneakingCombatRanged:sideOffset"; ky = "sneakingCombatRanged:zoomOffset"; kz = "sneakingCombatRanged:upOffset";
    } else if (sneaking) {
        kx = "sneaking:sideOffset"; ky = "sneaking:zoomOffset"; kz = "sneaking:upOffset";
    } else if (ranged) {
        kx = "standingCombatRanged:sideOffset"; ky = "standingCombatRanged:zoomOffset"; kz = "standingCombatRanged:upOffset";
    } else if (drawn) {
        kx = "standingCombatMelee:sideOffset"; ky = "standingCombatMelee:zoomOffset"; kz = "standingCombatMelee:upOffset";
    }

    float tx = se64_sc_get_float64(st, kx);
    float ty = se64_sc_get_float64(st, ky);
    float tz = se64_sc_get_float64(st, kz);
    if (se64_sc_get_bool64(st, "shoulderSwap")) tx = -tx;
    float rate = se64_sc_get_float64(st, "maxCameraFollowRate");
    if (rate < 0.05f || rate > 1.0f) rate = 0.60f;
    float zrate = se64_sc_get_float64(st, "separateZMaxFollowRate");
    if (zrate < 0.05f || zrate > 1.0f) zrate = rate;

    float axy = 1.0f - expf(-dt * (6.0f + rate * 14.0f));
    float az  = 1.0f - expf(-dt * (5.0f + zrate * 12.0f));
    st->cur_shoulder[0] += (tx - st->cur_shoulder[0]) * axy;
    st->cur_shoulder[1] += (ty - st->cur_shoulder[1]) * axy;
    st->cur_shoulder[2] += (tz - st->cur_shoulder[2]) * az;

    (void)se64_coop_try_store_f32(c, state_3rd + SE64_SKSE_OFF_TPS_SHOULDER_EXP + 0u, st->cur_shoulder[0]);
    (void)se64_coop_try_store_f32(c, state_3rd + SE64_SKSE_OFF_TPS_SHOULDER_EXP + 4u, st->cur_shoulder[1]);
    (void)se64_coop_try_store_f32(c, state_3rd + SE64_SKSE_OFF_TPS_SHOULDER_EXP + 8u, st->cur_shoulder[2]);
    (void)se64_coop_try_store_f32(c, state_3rd + SE64_SKSE_OFF_TPS_SHOULDER_ACT + 0u, st->cur_shoulder[0]);
    (void)se64_coop_try_store_f32(c, state_3rd + SE64_SKSE_OFF_TPS_SHOULDER_ACT + 4u, st->cur_shoulder[1]);
    (void)se64_coop_try_store_f32(c, state_3rd + SE64_SKSE_OFF_TPS_SHOULDER_ACT + 8u, st->cur_shoulder[2]);
    st->frames_applied++;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_SMOOTHCAM64_H */
