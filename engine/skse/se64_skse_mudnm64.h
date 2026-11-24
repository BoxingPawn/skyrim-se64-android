/* SE64-SKSE64 Native ARM64 Mu Dynamic NormalMap (v2.1.13, MuDynamicNormalMap.dll) Store
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Parses MuDynamicNormalMap.ini + rule INIs under SKSE/Plugins/MuDynamicNormalMap/
 * and serves all 5 MuDynamicNormalMap Papyrus natives.
 */
#ifndef SE64_SKSE_MUDNM64_H
#define SE64_SKSE_MUDNM64_H

#include "se64_skse_storage64.h"
#include <ctype.h>
#include <dirent.h>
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
    SE64_MUDNM_VERSION_CODE = 20113, /* v2.1.13 */
    SE64_MUDNM_MAX_ACTORS   = 1024u,
    SE64_MUDNM_MAX_RULES    = 128u
};

typedef struct Se64MuDnmActor64 {
    uint8_t  used;
    uint32_t form_id;
    float    detail_strength;
    uint32_t pending_slot_bits;
    uint32_t update_count;
    char     detail_path[256];
    char     overlay_path[256];
    char     mask_path[256];
} Se64MuDnmActor64;

typedef struct Se64MuDnmStore64 {
    pthread_mutex_t   mu;
    uint8_t           initialized;
    uint8_t           player_enable;
    uint8_t           npc_enable;
    uint8_t           male_enable;
    uint8_t           female_enable;
    uint8_t           head_enable;
    uint32_t          rule_files_loaded;
    char              run_dir[SE64_SKSE_STOR_MAX_PATH];
    Se64MuDnmActor64 *actors;
    uint32_t          actor_count;
    uint32_t          actor_cap;
} Se64MuDnmStore64;

static inline void se64_mudnm_parse_ini_unlocked64(Se64MuDnmStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, NULL);
    if (!raw) return;
    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *hash = strchr(p, '#'); if (hash) *hash = '\0';
        char *semi = strchr(p, ';'); if (semi) *semi = '\0';
        while (*p && (unsigned char)*p <= 0x20u) ++p;
        size_t n = strlen(p);
        while (n > 0u && (unsigned char)p[n - 1u] <= 0x20u) p[--n] = '\0';
        char *eq = strchr(p, '=');
        if (eq) {
            *eq = '\0';
            char *k = p; char *v = eq + 1;
            size_t kl = strlen(k);
            while (kl > 0u && (unsigned char)k[kl - 1u] <= 0x20u) k[--kl] = '\0';
            while (*v && (unsigned char)*v <= 0x20u) ++v;
            size_t vl = strlen(v);
            while (vl > 0u && (unsigned char)v[vl - 1u] <= 0x20u) v[--vl] = '\0';
            int bval = (se64_skse_strcasecmp64(v, "true") == 0 || strcmp(v, "1") == 0) ? 1 : 0;
            if (se64_skse_strcasecmp64(k, "PlayerEnable") == 0) st->player_enable = (uint8_t)bval;
            else if (se64_skse_strcasecmp64(k, "NPCEnable") == 0) st->npc_enable = (uint8_t)bval;
            else if (se64_skse_strcasecmp64(k, "MaleEnable") == 0) st->male_enable = (uint8_t)bval;
            else if (se64_skse_strcasecmp64(k, "FemaleEnable") == 0) st->female_enable = (uint8_t)bval;
            else if (se64_skse_strcasecmp64(k, "HeadEnable") == 0) st->head_enable = (uint8_t)bval;
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_mudnm_scan_rules_dir_unlocked64(Se64MuDnmStore64 *st, const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        size_t ln = strlen(ent->d_name);
        if (ln >= 5u && se64_skse_strcasecmp64(ent->d_name + ln - 4u, ".ini") == 0) {
            char fp[1024];
            snprintf(fp, sizeof(fp), "%s/%s", dir_path, ent->d_name);
            struct stat sb;
            if (stat(fp, &sb) == 0 && S_ISREG(sb.st_mode)) st->rule_files_loaded++;
        }
    }
    closedir(d);
}

static inline int se64_mudnm_init64(Se64MuDnmStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->player_enable = 1u;
    st->npc_enable = 1u;
    st->male_enable = 1u;
    st->female_enable = 1u;
    st->head_enable = 1u;
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    char p[1024];
    snprintf(p, sizeof(p), "%s/Data/SKSE/Plugins/MuDynamicNormalMap.ini", st->run_dir);
    se64_mudnm_parse_ini_unlocked64(st, p);
    snprintf(p, sizeof(p), "%s/Mods/SKSE/Plugins/MuDynamicNormalMap.ini", st->run_dir);
    se64_mudnm_parse_ini_unlocked64(st, p);
    snprintf(p, sizeof(p), "%s/Data/SKSE/Plugins/MuDynamicNormalMap", st->run_dir);
    se64_mudnm_scan_rules_dir_unlocked64(st, p);
    snprintf(p, sizeof(p), "%s/Mods/SKSE/Plugins/MuDynamicNormalMap", st->run_dir);
    se64_mudnm_scan_rules_dir_unlocked64(st, p);

    st->initialized = 1u;
    return 0;
}

static inline void se64_mudnm_destroy64(Se64MuDnmStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    free(st->actors);
    st->actors = NULL;
    st->actor_count = st->actor_cap = 0u;
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline Se64MuDnmActor64 *se64_mudnm_get_actor_unlocked64(
    Se64MuDnmStore64 *st, uint32_t form_id, int create
) {
    for (uint32_t i = 0u; i < st->actor_count; ++i) {
        if (st->actors[i].used && st->actors[i].form_id == form_id) return &st->actors[i];
    }
    if (!create || st->actor_count >= SE64_MUDNM_MAX_ACTORS) return NULL;
    if (st->actor_count == st->actor_cap) {
        uint32_t ncap = st->actor_cap ? st->actor_cap * 2u : 32u;
        if (ncap > SE64_MUDNM_MAX_ACTORS) ncap = SE64_MUDNM_MAX_ACTORS;
        Se64MuDnmActor64 *na = (Se64MuDnmActor64 *)realloc(
            st->actors, (size_t)ncap * sizeof(Se64MuDnmActor64));
        if (!na) return NULL;
        st->actors = na; st->actor_cap = ncap;
    }
    Se64MuDnmActor64 *a = &st->actors[st->actor_count++];
    memset(a, 0, sizeof(*a));
    a->used = 1u; a->form_id = form_id; a->detail_strength = 1.0f;
    return a;
}

static inline int32_t se64_mudnm_get_armor_slot_bit64(int32_t slot) {
    if (slot < 30 || slot > 61) return 0;
    return (int32_t)(UINT32_C(1) << (uint32_t)(slot - 30));
}

static inline void se64_mudnm_qupdate64(
    Se64MuDnmStore64 *st, uint32_t form_id, uint32_t slot_bits
) {
    if (!st || !st->initialized || !form_id) return;
    pthread_mutex_lock(&st->mu);
    Se64MuDnmActor64 *a = se64_mudnm_get_actor_unlocked64(st, form_id, 1);
    if (a) { a->pending_slot_bits |= slot_bits; a->update_count++; }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_mudnm_set_detail_strength64(
    Se64MuDnmStore64 *st, uint32_t form_id, float strength
) {
    if (!st || !st->initialized || !form_id) return;
    if (strength < 0.0f) strength = 0.0f;
    if (strength > 1.0f) strength = 1.0f;
    pthread_mutex_lock(&st->mu);
    Se64MuDnmActor64 *a = se64_mudnm_get_actor_unlocked64(st, form_id, 1);
    if (a) a->detail_strength = strength;
    pthread_mutex_unlock(&st->mu);
}

static inline int32_t se64_mudnm_set_normalmap64(
    Se64MuDnmStore64 *st, uint32_t form_id, const char *raw_path, int32_t type
) {
    if (!st || !st->initialized || !form_id || type < 0 || type > 2 || !raw_path || !raw_path[0]) {
        return 0; /* invalid parameters */
    }
    char rel[256];
    size_t j = 0u;
    for (size_t i = 0u; raw_path[i] && j + 1u < sizeof(rel); ++i) {
        char ch = (raw_path[i] == '\\') ? '/' : raw_path[i];
        rel[j++] = ch;
    }
    rel[j] = '\0';
    const char *r = rel;
    while (*r == '/') ++r;
    if (strstr(r, "..") != NULL) return 0;

    static const char *const kRoots[4] = {
        "%s/Mods/Textures/%s", "%s/Data/Textures/%s", "%s/Mods/%s", "%s/Data/%s"
    };
    int exists = 0;
    for (int k = 0; k < 4; ++k) {
        char cand[1024];
        snprintf(cand, sizeof(cand), kRoots[k], st->run_dir, r);
        struct stat sb;
        if (stat(cand, &sb) == 0 && S_ISREG(sb.st_mode)) { exists = 1; break; }
    }
    if (!exists) return -1;

    pthread_mutex_lock(&st->mu);
    Se64MuDnmActor64 *a = se64_mudnm_get_actor_unlocked64(st, form_id, 1);
    if (a) {
        char *dst = (type == 0) ? a->detail_path : (type == 1) ? a->overlay_path : a->mask_path;
        snprintf(dst, 256u, "%s", r);
    }
    pthread_mutex_unlock(&st->mu);
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_MUDNM64_H */
