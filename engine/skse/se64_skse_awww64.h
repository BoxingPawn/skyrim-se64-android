/* SE64-SKSE64 Native ARM64 Awww! 2.0 (Awww.dll) Runtime Module
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Parses SKSE/Plugins/Awww.ini (Key=34 'G', PhotoKey=35 'H', Face/FaceStrength, NoteCooldownS)
 * and decodes UTF-16LE BOM / UTF-8 translation files under Interface/Translations/Awww_<LANG>.txt.
 * Serves native Papyrus Awww.Begin(ObjectReference akTarget) + cooldown + FaceGen expression timer.
 */
#ifndef SE64_SKSE_AWWW64_H
#define SE64_SKSE_AWWW64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include "se64_skse_skee64.h"
#include <ctype.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_AWWW_VERSION_CODE = 20000,
    SE64_AWWW_MAX_TRANS    = 128u
};

typedef struct Se64AwwwTrans64 {
    char key[64];
    char value[192];
} Se64AwwwTrans64;

typedef struct Se64AwwwStore64 {
    pthread_mutex_t mu;
    uint8_t         initialized;
    uint8_t         enabled;
    uint8_t         face_enabled;
    uint8_t         hide_hud;
    uint32_t        key_dx;
    uint32_t        photo_key_dx;
    float           face_strength;   /* 0.0 .. 1.0 */
    float           note_cooldown_s;
    float           duration_s;
    float           max_start_dist;
    char            language[32];
    char            run_dir[SE64_SKSE_STOR_MAX_PATH];

    uint8_t         scene_active;
    uint8_t         photo_mode;
    uint8_t         pending_clear_expr;
    uint64_t        active_target_va;
    uint32_t        active_target_fid;
    uint64_t        scene_start_ns;
    uint64_t        last_begin_ns;
    uint32_t        begin_count;

    Se64AwwwTrans64 trans[SE64_AWWW_MAX_TRANS];
    uint32_t        trans_count;
} Se64AwwwStore64;

/* ---- INI & UTF-16LE Translation Loaders ---- */

static inline void se64_awww_parse_ini_unlocked64(Se64AwwwStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, NULL);
    if (!raw) return;
    char section[64] = {0};
    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *semi = strchr(p, ';'); if (semi) *semi = '\0';
        char *line = se64_skee_trim64(p);
        if (line[0] == '[') {
            size_t ln = strlen(line);
            if (ln >= 2u && line[ln - 1u] == ']') { line[ln - 1u] = '\0'; ++line; }
            snprintf(section, sizeof(section), "%s", se64_skee_trim64(line));
        } else if (line[0]) {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_skee_trim64(line);
                char *v = se64_skee_trim64(eq + 1);
                if (se64_skse_strcasecmp64(section, "General") == 0) {
                    if (se64_skse_strcasecmp64(k, "Enabled") == 0) st->enabled = (strtol(v, NULL, 10) != 0) ? 1u : 0u;
                    else if (se64_skse_strcasecmp64(k, "Key") == 0) st->key_dx = (uint32_t)strtoul(v, NULL, 0);
                    else if (se64_skse_strcasecmp64(k, "PhotoKey") == 0) st->photo_key_dx = (uint32_t)strtoul(v, NULL, 0);
                    else if (se64_skse_strcasecmp64(k, "Face") == 0) st->face_enabled = (strtol(v, NULL, 10) != 0) ? 1u : 0u;
                    else if (se64_skse_strcasecmp64(k, "HideHud") == 0) st->hide_hud = (strtol(v, NULL, 10) != 0) ? 1u : 0u;
                    else if (se64_skse_strcasecmp64(k, "FaceStrength") == 0) st->face_strength = strtof(v, NULL);
                    else if (se64_skse_strcasecmp64(k, "Language") == 0 && v[0]) {
                        snprintf(st->language, sizeof(st->language), "%s", v);
                    }
                } else if (se64_skse_strcasecmp64(section, "Scene") == 0) {
                    if (se64_skse_strcasecmp64(k, "NoteCooldownS") == 0) st->note_cooldown_s = strtof(v, NULL);
                } else if (se64_skse_strcasecmp64(section, "Pick") == 0) {
                    if (se64_skse_strcasecmp64(k, "MaxStartDist") == 0) st->max_start_dist = strtof(v, NULL);
                }
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline char *se64_awww_decode_utf16le_to_utf8_64(const uint8_t *raw, size_t len) {
    if (!raw || len < 2u) return NULL;
    size_t off = (raw[0] == 0xffu && raw[1] == 0xfeu) ? 2u : 0u;
    size_t nchars = (len - off) / 2u;
    char *out = (char *)malloc(nchars * 3u + 1u);
    if (!out) return NULL;
    size_t j = 0u;
    for (size_t i = 0u; i < nchars; ++i) {
        uint16_t cp = (uint16_t)(raw[off + i * 2u] | ((uint16_t)raw[off + i * 2u + 1u] << 8));
        if (cp < 0x80u) {
            out[j++] = (char)cp;
        } else if (cp < 0x800u) {
            out[j++] = (char)(0xc0u | (cp >> 6));
            out[j++] = (char)(0x80u | (cp & 0x3fu));
        } else {
            out[j++] = (char)(0xe0u | (cp >> 12));
            out[j++] = (char)(0x80u | ((cp >> 6) & 0x3fu));
            out[j++] = (char)(0x80u | (cp & 0x3fu));
        }
    }
    out[j] = '\0';
    return out;
}

static inline void se64_awww_load_trans_unlocked64(Se64AwwwStore64 *st, const char *path) {
    size_t len = 0u;
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, &len);
    if (!raw) return;
    char *txt = raw;
    char *decoded = NULL;
    if (len >= 2u && ((uint8_t)raw[0] == 0xffu && (uint8_t)raw[1] == 0xfeu)) {
        decoded = se64_awww_decode_utf16le_to_utf8_64((const uint8_t *)raw, len);
        if (!decoded) { free(raw); return; }
        txt = decoded;
    }
    char *p = txt;
    while (*p && st->trans_count < SE64_AWWW_MAX_TRANS) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *line = se64_skee_trim64(p);
        if (line[0] == '$') {
            char *sep = strchr(line, '\t');
            if (!sep) sep = strchr(line, ' ');
            if (sep) {
                *sep = '\0';
                char *v = se64_skee_trim64(sep + 1);
                Se64AwwwTrans64 *tr = NULL;
                for (uint32_t i = 0u; i < st->trans_count; ++i) {
                    if (se64_skse_strcasecmp64(st->trans[i].key, line) == 0) { tr = &st->trans[i]; break; }
                }
                if (!tr) tr = &st->trans[st->trans_count++];
                snprintf(tr->key, sizeof(tr->key), "%s", line);
                snprintf(tr->value, sizeof(tr->value), "%s", v);
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(decoded);
    free(raw);
}

static inline const char *se64_awww_lookup_trans64(const Se64AwwwStore64 *st, const char *key) {
    if (!st || !key || !key[0]) return "";
    for (uint32_t i = 0u; i < st->trans_count; ++i) {
        if (se64_skse_strcasecmp64(st->trans[i].key, key) == 0) return st->trans[i].value;
    }
    return "";
}

static inline int se64_awww_init64(Se64AwwwStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->enabled = 1u;
    st->face_enabled = 1u;
    st->hide_hud = 1u;
    st->key_dx = 34u;
    st->photo_key_dx = 35u;
    st->face_strength = 1.0f;
    st->note_cooldown_s = 3.0f;
    st->duration_s = 5.0f;
    st->max_start_dist = 250.0f;
    snprintf(st->language, sizeof(st->language), "ENGLISH");

    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    static const char *const kRoots[2] = { "Data", "Mods" };
    for (int i = 0; i < 2; ++i) {
        char p[1024];
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/Awww.ini", st->run_dir, kRoots[i]);
        se64_awww_parse_ini_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/Interface/Translations/Awww_ENGLISH.txt", st->run_dir, kRoots[i]);
        se64_awww_load_trans_unlocked64(st, p);
        if (se64_skse_strcasecmp64(st->language, "ENGLISH") != 0) {
            snprintf(p, sizeof(p), "%s/%s/Interface/Translations/Awww_%s.txt",
                     st->run_dir, kRoots[i], st->language);
            se64_awww_load_trans_unlocked64(st, p);
        }
    }
    st->initialized = 1u;
    return 0;
}

static inline void se64_awww_destroy64(Se64AwwwStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline int se64_awww_begin_unlocked_check64(
    Se64AwwwStore64 *st, SeCpu *c, uint64_t target_va, uint64_t now_ns, int32_t *expr_strength_out
) {
    if (!st || !st->initialized || !st->enabled || !target_va) return 0;
    uint32_t fid = 0u;
    if (c) (void)se64_wh_try_load_u32(c, target_va + SE64_WH_OFF_FORM_ID, &fid);
    if (!fid) return 0;

    pthread_mutex_lock(&st->mu);
    if (st->last_begin_ns != 0u && now_ns >= st->last_begin_ns) {
        double dt_s = (double)(now_ns - st->last_begin_ns) * 1e-9;
        if (dt_s < (double)st->note_cooldown_s) {
            pthread_mutex_unlock(&st->mu);
            return 0;
        }
    }
    st->scene_active = 1u;
    st->active_target_va = target_va;
    st->active_target_fid = fid;
    st->scene_start_ns = now_ns;
    st->last_begin_ns = now_ns;
    st->begin_count++;
    if (expr_strength_out) {
        int s = (int)lroundf(st->face_strength * 75.0f);
        if (s < 0) s = 0;
        if (s > 100) s = 100;
        *expr_strength_out = (int32_t)s;
    }
    uint8_t do_face = st->face_enabled;
    pthread_mutex_unlock(&st->mu);
    return do_face ? 2 : 1; /* 2 = apply happy FaceGen expression, 1 = active without expr */
}

static inline uint64_t se64_awww_poll_expire64(
    Se64AwwwStore64 *st, uint64_t now_ns
) {
    if (!st || !st->initialized || !st->scene_active) return 0u;
    uint64_t clear_va = 0u;
    pthread_mutex_lock(&st->mu);
    if (st->scene_active && now_ns > st->scene_start_ns) {
        double dt_s = (double)(now_ns - st->scene_start_ns) * 1e-9;
        if (dt_s >= (double)st->duration_s) {
            clear_va = st->face_enabled ? st->active_target_va : 0u;
            st->scene_active = 0u;
            st->active_target_va = 0u;
        }
    }
    pthread_mutex_unlock(&st->mu);
    return clear_va;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_AWWW64_H */
