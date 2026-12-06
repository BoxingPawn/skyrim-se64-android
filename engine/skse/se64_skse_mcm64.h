/* SE64-SKSE64 Native ARM64 MCM Helper (v1.6.3) Implementation
 *
 * Pure C11 + POSIX (pthread / stdio / stdlib).
 * ZERO _Thread_local / __thread (Gate G2 compliant).
 * ZERO __attribute__((weak)) on undefined symbols (Gate G3 compliant).
 *
 * Implements native backing for MCM & MCM_ConfigBase:
 *   - Reads default settings from <runDir>/Mods/MCM/Config/<Mod>/settings.ini
 *     (fallbacks: Data/MCM/Config/<Mod>/settings.ini, Mods/Data/MCM/Config/...)
 *   - Overlays user overrides from <runDir>/MCM/Settings/<Mod>.ini
 *   - Persists SetModSettingBool/Int/Float/String atomically to <runDir>/MCM/Settings/<Mod>.ini
 *   - Supports both "iSetting:Section" and bare "iSetting" key syntax (case-insensitive).
 */
#ifndef SE64_SKSE_MCM64_H
#define SE64_SKSE_MCM64_H

#include "se64_skse_storage64.h"
#include <dirent.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_MCM_VERSION_CODE = 0x01060300,
    SE64_MCM_MAX_MODS     = 128u
};

typedef struct Se64McmSetting64 {
    char  section[64];
    char  key[96];
    char *val;
} Se64McmSetting64;

typedef struct Se64McmMod64 {
    uint8_t           used;
    uint8_t           loaded;
    char              mod_name[96];
    Se64McmSetting64 *entries;
    uint32_t          count;
    uint32_t          cap;
} Se64McmMod64;

typedef struct Se64McmStore64 {
    uint8_t         initialized;
    pthread_mutex_t mu;
    char            run_dir[SE64_SKSE_STOR_MAX_PATH];
    char            settings_dir[SE64_SKSE_STOR_MAX_PATH];
    Se64McmMod64   *mods; /* heap-allocated SE64_MCM_MAX_MODS */
} Se64McmStore64;

static inline char *se64_mcm_trim64(char *s) {
    while (*s && ((unsigned char)*s <= 0x20u)) ++s;
    size_t len = strlen(s);
    while (len > 0u && ((unsigned char)s[len - 1u] <= 0x20u)) s[--len] = '\0';
    return s;
}

static inline void se64_mcm_split_key64(const char *setting_id, char *key_out, size_t ksz,
                                        char *sec_out, size_t ssz) {
    key_out[0] = '\0';
    sec_out[0] = '\0';
    if (!setting_id) return;
    const char *colon = strchr(setting_id, ':');
    if (colon) {
        size_t klen = (size_t)(colon - setting_id);
        if (klen >= ksz) klen = ksz - 1u;
        memcpy(key_out, setting_id, klen);
        key_out[klen] = '\0';
        snprintf(sec_out, ssz, "%s", colon + 1);
    } else {
        snprintf(key_out, ksz, "%s", setting_id);
    }
}

static inline int se64_mcm_set_kv_unlocked64(
    Se64McmMod64 *m, const char *sec, const char *key, const char *val
) {
    if (!m || !key || !key[0]) return -1;
    const char *s = (sec && sec[0]) ? sec : "General";
    for (uint32_t i = 0u; i < m->count; ++i) {
        if (se64_skse_strcasecmp64(m->entries[i].key, key) == 0 &&
            (!sec || !sec[0] || se64_skse_strcasecmp64(m->entries[i].section, s) == 0)) {
            free(m->entries[i].val);
            m->entries[i].val = (char *)malloc(strlen(val ? val : "") + 1u);
            if (m->entries[i].val) strcpy(m->entries[i].val, val ? val : "");
            return 0;
        }
    }
    if (m->count >= m->cap) {
        uint32_t ncap = m->cap ? m->cap * 2u : 32u;
        if (ncap > 2048u) return -1;
        Se64McmSetting64 *np = (Se64McmSetting64 *)realloc(m->entries, (size_t)ncap * sizeof(*np));
        if (!np) return -1;
        memset(np + m->cap, 0, (size_t)(ncap - m->cap) * sizeof(*np));
        m->entries = np;
        m->cap = ncap;
    }
    Se64McmSetting64 *e = &m->entries[m->count++];
    snprintf(e->section, sizeof(e->section), "%s", s);
    snprintf(e->key, sizeof(e->key), "%s", key);
    e->val = (char *)malloc(strlen(val ? val : "") + 1u);
    if (e->val) strcpy(e->val, val ? val : "");
    return 0;
}

static inline void se64_mcm_parse_ini_unlocked64(Se64McmMod64 *m, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 512u * 1024u, NULL);
    if (!raw) return;
    char cur_sec[64] = "General";
    char *p = raw;
    while (*p) {
        char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char saved = *eol;
        *eol = '\0';
        char *line = se64_mcm_trim64(p);
        if (line[0] && line[0] != ';' && line[0] != '#') {
            if (line[0] == '[') {
                char *rb = strchr(line, ']');
                if (rb) {
                    *rb = '\0';
                    snprintf(cur_sec, sizeof(cur_sec), "%s", se64_mcm_trim64(line + 1));
                }
            } else {
                char *eq = strchr(line, '=');
                if (eq) {
                    *eq = '\0';
                    char *k = se64_mcm_trim64(line);
                    char *v = se64_mcm_trim64(eq + 1);
                    if (k[0]) (void)se64_mcm_set_kv_unlocked64(m, cur_sec, k, v);
                }
            }
        }
        p = saved ? (eol + 1) : eol;
    }
    free(raw);
}

static inline Se64McmMod64 *se64_mcm_get_or_load_unlocked64(
    Se64McmStore64 *st, const char *mod_name, int force_reload
);

static inline void se64_mcm_preload_dir_unlocked64(Se64McmStore64 *st, const char *base_dir) {
    DIR *d = opendir(base_dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char probe[1024];
        snprintf(probe, sizeof(probe), "%s/%s/settings.ini", base_dir, de->d_name);
        struct stat sb;
        if (stat(probe, &sb) == 0) {
            (void)se64_mcm_get_or_load_unlocked64(st, de->d_name, 0);
        }
    }
    closedir(d);
}

static inline int se64_mcm_init64(Se64McmStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';
    snprintf(st->settings_dir, sizeof(st->settings_dir), "%s/MCM/Settings", st->run_dir);
    (void)se64_skse_mkdirs64(st->settings_dir);
    st->mods = (Se64McmMod64 *)calloc(SE64_MCM_MAX_MODS, sizeof(Se64McmMod64));
    if (!st->mods) return -1;
    st->initialized = 1u;
    /* Preload all MCM Helper Config/<Mod>/settings.ini so MCM_ConfigBase.GetModSetting*
     * resolves settings (e.g. SkyUI_SE iSearchKey/gamepad controls) even when the script
     * ModName property differs from the Config folder name or lies beyond slot 24. */
    char cfg_dir[1024];
    pthread_mutex_lock(&st->mu);
    snprintf(cfg_dir, sizeof(cfg_dir), "%s/Mods/MCM/Config", st->run_dir);
    se64_mcm_preload_dir_unlocked64(st, cfg_dir);
    snprintf(cfg_dir, sizeof(cfg_dir), "%s/Data/MCM/Config", st->run_dir);
    se64_mcm_preload_dir_unlocked64(st, cfg_dir);
    pthread_mutex_unlock(&st->mu);
    return 0;
}

static inline void se64_mcm_destroy64(Se64McmStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    if (st->mods) {
        for (uint32_t i = 0u; i < SE64_MCM_MAX_MODS; ++i) {
            if (st->mods[i].used) {
                for (uint32_t j = 0u; j < st->mods[i].count; ++j) free(st->mods[i].entries[j].val);
                free(st->mods[i].entries);
            }
        }
        free(st->mods);
        st->mods = NULL;
    }
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline Se64McmMod64 *se64_mcm_get_or_load_unlocked64(
    Se64McmStore64 *st, const char *mod_name, int force_reload
) {
    if (!st || !st->initialized || !st->mods || !mod_name || !mod_name[0]) return NULL;
    char safe_mod[96];
    if (se64_skse_sanitize_rel_path64(mod_name, safe_mod, sizeof(safe_mod), 0) != 0) return NULL;
    Se64McmMod64 *m = NULL;
    for (uint32_t i = 0u; i < SE64_MCM_MAX_MODS; ++i) {
        if (st->mods[i].used && se64_skse_strcasecmp64(st->mods[i].mod_name, safe_mod) == 0) {
            m = &st->mods[i];
            break;
        }
    }
    if (!m) {
        for (uint32_t i = 0u; i < SE64_MCM_MAX_MODS; ++i) {
            if (!st->mods[i].used) {
                m = &st->mods[i];
                memset(m, 0, sizeof(*m));
                m->used = 1u;
                snprintf(m->mod_name, sizeof(m->mod_name), "%s", safe_mod);
                break;
            }
        }
    }
    if (!m) return NULL;
    if (m->loaded && !force_reload) return m;

    if (force_reload) {
        for (uint32_t j = 0u; j < m->count; ++j) free(m->entries[j].val);
        m->count = 0u;
    }
    char path[1024];
    snprintf(path, sizeof(path), "%s/Mods/MCM/Config/%s/settings.ini", st->run_dir, m->mod_name);
    se64_mcm_parse_ini_unlocked64(m, path);
    snprintf(path, sizeof(path), "%s/Data/MCM/Config/%s/settings.ini", st->run_dir, m->mod_name);
    se64_mcm_parse_ini_unlocked64(m, path);
    snprintf(path, sizeof(path), "%s/Mods/MCM/Settings/%s.ini", st->run_dir, m->mod_name);
    se64_mcm_parse_ini_unlocked64(m, path);
    snprintf(path, sizeof(path), "%s/%s.ini", st->settings_dir, m->mod_name);
    se64_mcm_parse_ini_unlocked64(m, path);
    m->loaded = 1u;
    return m;
}

static inline void se64_mcm_save_unlocked64(const Se64McmStore64 *st, const Se64McmMod64 *m) {
    if (!st || !m) return;
    (void)se64_skse_mkdirs64(st->settings_dir);
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s.ini", st->settings_dir, m->mod_name);

    size_t cap = 4096u, len = 0u;
    char *buf = (char *)malloc(cap);
    if (!buf) return;
    buf[0] = '\0';

    /* Emit grouped sections cleanly */
    uint8_t emitted[2048];
    memset(emitted, 0, sizeof(emitted));
    uint32_t n = m->count < 2048u ? m->count : 2048u;
    for (uint32_t i = 0u; i < n; ++i) {
        if (emitted[i]) continue;
        char hdr[96];
        snprintf(hdr, sizeof(hdr), "[%s]\n", m->entries[i].section);
        size_t hl = strlen(hdr);
        if (len + hl + 1u > cap) {
            char *nb = (char *)realloc(buf, cap * 2u);
            if (!nb) break;
            buf = nb; cap *= 2u;
        }
        memcpy(buf + len, hdr, hl); len += hl;
        for (uint32_t j = i; j < n; ++j) {
            if (!emitted[j] && se64_skse_strcasecmp64(m->entries[j].section, m->entries[i].section) == 0) {
                emitted[j] = 1u;
                const char *v = m->entries[j].val ? m->entries[j].val : "";
                size_t need = strlen(m->entries[j].key) + strlen(v) + 4u;
                while (len + need + 1u > cap) {
                    char *nb = (char *)realloc(buf, cap * 2u);
                    if (!nb) { free(buf); return; }
                    buf = nb; cap *= 2u;
                }
                len += (size_t)snprintf(buf + len, cap - len, "%s=%s\n", m->entries[j].key, v);
            }
        }
    }
    (void)se64_skse_atomic_write64(path, buf, len);
    free(buf);
}

static inline int se64_mcm_get_raw64(
    Se64McmStore64 *st, const char *mod_name, const char *setting_id, char *out, size_t out_sz
) {
    if (!out || !out_sz) return -1;
    out[0] = '\0';
    if (!st || !st->initialized) return -1;
    char key[96], sec[64];
    se64_mcm_split_key64(setting_id, key, sizeof(key), sec, sizeof(sec));
    if (!key[0]) return -1;
    pthread_mutex_lock(&st->mu);
    Se64McmMod64 *m = se64_mcm_get_or_load_unlocked64(st, mod_name, 0);
    int found = -1;
    if (m) {
        for (uint32_t i = 0u; i < m->count; ++i) {
            if (se64_skse_strcasecmp64(m->entries[i].key, key) == 0 &&
                (!sec[0] || se64_skse_strcasecmp64(m->entries[i].section, sec) == 0)) {
                snprintf(out, out_sz, "%s", m->entries[i].val ? m->entries[i].val : "");
                found = 0;
                break;
            }
        }
    }
    pthread_mutex_unlock(&st->mu);
    return found;
}

static inline void se64_mcm_set_raw64(
    Se64McmStore64 *st, const char *mod_name, const char *setting_id, const char *val
) {
    if (!st || !st->initialized) return;
    char key[96], sec[64];
    se64_mcm_split_key64(setting_id, key, sizeof(key), sec, sizeof(sec));
    if (!key[0]) return;
    pthread_mutex_lock(&st->mu);
    Se64McmMod64 *m = se64_mcm_get_or_load_unlocked64(st, mod_name, 0);
    if (m && se64_mcm_set_kv_unlocked64(m, sec, key, val) == 0) {
        se64_mcm_save_unlocked64(st, m);
    }
    pthread_mutex_unlock(&st->mu);
}

static inline int se64_mcm_parse_bool64(const char *raw) {
    if (!raw || !raw[0]) return 0;
    if (se64_skse_strcasecmp64(raw, "true") == 0) return 1;
    return strtol(raw, NULL, 0) != 0;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_MCM64_H */
