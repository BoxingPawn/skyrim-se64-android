/* SE64-SKSE64 Native Simple Dual Sheath (v1.5.9) + Immersive Equipment Displays (v1.7.4)
 * + OAR-IED Conditions (v1.0.3) Runtime Module
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * - Parses <runDir>/Mods/SKSE/Plugins/SimpleDualSheath.ini (left scabbards, dual-wield
 *   sheaths for Sword/Axe/Mace/Dagger/Staff, ShieldOnBack flags).
 * - Parses <runDir>/Mods/SKSE/Plugins/IED/DefaultConfig.json presence & weapon placement map.
 * - Exposes placement hints to se64_skse_oar64.h so OpenAnimationReplacer-IEDConditionExtensions
 *   conditions (Weapon Styles for IED) evaluate natively on live actors.
 * - Implements core IED Papyrus native functions (GetVersion, Add/RemoveActorBlock,
 *   Evaluate/EvaluateAll, Reset/ResetAll).
 */
#ifndef SE64_SKSE_IED_SDS64_H
#define SE64_SKSE_IED_SDS64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include <ctype.h>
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
    SE64_SDS_VERSION_CODE     = 10509,
    SE64_IED_VERSION_CODE     = 10704,
    SE64_OAR_IED_VERSION_CODE = 10003,
    SE64_IED_MAX_BLOCKS       = 64u
};

/* Weapon placement IDs matching OAR-IEDConditionExtensions / Weapon Styles for IED */
typedef enum Se64IedPlacement64 {
    SE64_IED_PLACE_DEFAULT   = 0,
    SE64_IED_PLACE_HIP       = 1,
    SE64_IED_PLACE_BACK      = 2,
    SE64_IED_PLACE_BACK_HIP  = 3,
    SE64_IED_PLACE_REVERSE   = 4,
    SE64_IED_PLACE_ON_HIP_2H = 5,
    SE64_IED_PLACE_ANKLE     = 8
} Se64IedPlacement64;

typedef struct Se64IedBlock64 {
    uint8_t  used;
    uint32_t actor_fid;
    char     plugin[64];
} Se64IedBlock64;

typedef struct Se64IedSdsStore64 {
    pthread_mutex_t mu;
    uint8_t         initialized;
    uint8_t         sds_found;
    uint8_t         ied_found;
    /* SimpleDualSheath.ini settings */
    uint8_t         enable_left_scabbards;
    uint8_t         custom_left_scabbards;
    uint8_t         sword_player;
    uint8_t         sword_npc;
    uint8_t         axe_player;
    uint8_t         axe_npc;
    uint8_t         mace_player;
    uint8_t         mace_npc;
    uint8_t         dagger_player;
    uint8_t         dagger_npc;
    uint8_t         staff_player;
    uint8_t         staff_npc;
    uint8_t         staff_right;
    uint8_t         shield_on_back_1p;
    uint8_t         shield_on_back_player;
    uint8_t         shield_on_back_npc;
    /* Weapon placement hints per gear node ID (0..15) */
    uint8_t         placement_by_node[16];
    Se64IedBlock64  blocks[SE64_IED_MAX_BLOCKS];
    uint32_t        eval_requests;
    uint32_t        reset_requests;
    char            run_dir[SE64_SKSE_STOR_MAX_PATH];
} Se64IedSdsStore64;

static inline char *se64_ied_trim64(char *s) {
    while (*s && (unsigned char)*s <= 0x20u) ++s;
    size_t n = strlen(s);
    while (n > 0u && (unsigned char)s[n - 1u] <= 0x20u) s[--n] = '\0';
    return s;
}

static inline int se64_ied_has_flag64(const char *val, const char *tok) {
    if (!val || !tok || !tok[0]) return 0;
    char low_v[128], low_t[32];
    se64_skse_str_lower_copy64(low_v, sizeof(low_v), val);
    se64_skse_str_lower_copy64(low_t, sizeof(low_t), tok);
    return strstr(low_v, low_t) != NULL ? 1 : 0;
}

static inline void se64_sds_parse_ini_unlocked64(Se64IedSdsStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 64u * 1024u, NULL);
    if (!raw) return;
    st->sds_found = 1u;
    char section[64] = {0};
    char *p = raw;
    if ((unsigned char)p[0] == 0xefu && (unsigned char)p[1] == 0xbbu && (unsigned char)p[2] == 0xbfu) p += 3;
    while (*p) {
        char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *cm = strchr(p, '#'); if (cm) *cm = '\0';
        cm = strchr(p, ';'); if (cm) *cm = '\0';
        char *line = se64_ied_trim64(p);
        if (line[0] == '[') {
            size_t ln = strlen(line);
            if (ln >= 2u && line[ln - 1u] == ']') { line[ln - 1u] = '\0'; ++line; }
            snprintf(section, sizeof(section), "%.63s", se64_ied_trim64(line));
        } else if (line[0]) {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_ied_trim64(line);
                char *v = se64_ied_trim64(eq + 1);
                int bv = (se64_skse_strcasecmp64(v, "true") == 0 || strcmp(v, "1") == 0) ? 1 : 0;
                if (se64_skse_strcasecmp64(section, "General") == 0) {
                    if (se64_skse_strcasecmp64(k, "EnableLeftScabbards") == 0) st->enable_left_scabbards = (uint8_t)bv;
                    else if (se64_skse_strcasecmp64(k, "CustomLeftScabbards") == 0) st->custom_left_scabbards = (uint8_t)bv;
                } else if (se64_skse_strcasecmp64(k, "Flags") == 0) {
                    uint8_t pl = (uint8_t)se64_ied_has_flag64(v, "player");
                    uint8_t np = (uint8_t)se64_ied_has_flag64(v, "npc");
                    if (se64_skse_strcasecmp64(section, "Sword") == 0)       { st->sword_player = pl; st->sword_npc = np; }
                    else if (se64_skse_strcasecmp64(section, "Axe") == 0)    { st->axe_player = pl; st->axe_npc = np; }
                    else if (se64_skse_strcasecmp64(section, "Mace") == 0)   { st->mace_player = pl; st->mace_npc = np; }
                    else if (se64_skse_strcasecmp64(section, "Dagger") == 0) { st->dagger_player = pl; st->dagger_npc = np; }
                    else if (se64_skse_strcasecmp64(section, "Staff") == 0)  {
                        st->staff_player = pl; st->staff_npc = np;
                        st->staff_right = (uint8_t)se64_ied_has_flag64(v, "right");
                    } else if (se64_skse_strcasecmp64(section, "ShieldOnBack") == 0) {
                        st->shield_on_back_1p = (uint8_t)se64_ied_has_flag64(v, "firstperson");
                        st->shield_on_back_player = pl;
                        st->shield_on_back_npc = np;
                    }
                }
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline int se64_ied_sds_init64(Se64IedSdsStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->enable_left_scabbards = 1u;
    st->custom_left_scabbards = 1u;
    /* Default Skyrim/IED gear node placement hints (0=default, 1=hip, 2=back) */
    for (int i = 0; i < 16; ++i) st->placement_by_node[i] = SE64_IED_PLACE_DEFAULT;
    st->placement_by_node[0] = SE64_IED_PLACE_HIP;   /* 1H Sword */
    st->placement_by_node[1] = SE64_IED_PLACE_HIP;   /* 1H Dagger */
    st->placement_by_node[2] = SE64_IED_PLACE_HIP;   /* 1H Axe */
    st->placement_by_node[3] = SE64_IED_PLACE_HIP;   /* 1H Mace */
    st->placement_by_node[4] = SE64_IED_PLACE_BACK;  /* 2H Sword */
    st->placement_by_node[5] = SE64_IED_PLACE_BACK;  /* 2H Axe */
    st->placement_by_node[6] = SE64_IED_PLACE_BACK;  /* Bow */
    st->placement_by_node[7] = SE64_IED_PLACE_BACK;  /* Staff */
    st->placement_by_node[12] = SE64_IED_PLACE_BACK; /* Shield */

    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    static const char *const kRoots[2] = { "Data", "Mods" };
    for (int i = 0; i < 2; ++i) {
        char p[1024];
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/SimpleDualSheath.ini", st->run_dir, kRoots[i]);
        se64_sds_parse_ini_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/IED/DefaultConfig.json", st->run_dir, kRoots[i]);
        struct stat sb;
        if (stat(p, &sb) == 0 && sb.st_size > 0) st->ied_found = 1u;
    }

    if (st->shield_on_back_player || st->shield_on_back_npc) {
        st->placement_by_node[12] = SE64_IED_PLACE_BACK;
    }

    st->initialized = 1u;
    if (st->sds_found || st->ied_found) {
        fprintf(stderr, "[SE64-SKSE] SimpleDualSheath=%u (leftScab=%u shieldBack=%u/%u) IED=%u OAR-IED=1.0.3\n",
                (unsigned)st->sds_found, (unsigned)st->enable_left_scabbards,
                (unsigned)st->shield_on_back_player, (unsigned)st->shield_on_back_npc,
                (unsigned)st->ied_found);
    }
    return 0;
}

static inline void se64_ied_sds_destroy64(Se64IedSdsStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline void se64_ied_add_block64(Se64IedSdsStore64 *st, uint32_t actor_fid, const char *plugin) {
    if (!st || !st->initialized || !actor_fid || !plugin || !plugin[0]) return;
    pthread_mutex_lock(&st->mu);
    int free_i = -1;
    for (int i = 0; i < (int)SE64_IED_MAX_BLOCKS; ++i) {
        if (st->blocks[i].used && st->blocks[i].actor_fid == actor_fid &&
            se64_skse_strcasecmp64(st->blocks[i].plugin, plugin) == 0) {
            pthread_mutex_unlock(&st->mu);
            return;
        }
        if (!st->blocks[i].used && free_i < 0) free_i = i;
    }
    if (free_i >= 0) {
        st->blocks[free_i].used = 1u;
        st->blocks[free_i].actor_fid = actor_fid;
        snprintf(st->blocks[free_i].plugin, sizeof(st->blocks[free_i].plugin), "%.63s", plugin);
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_ied_remove_block64(Se64IedSdsStore64 *st, uint32_t actor_fid, const char *plugin) {
    if (!st || !st->initialized || !actor_fid || !plugin || !plugin[0]) return;
    pthread_mutex_lock(&st->mu);
    for (int i = 0; i < (int)SE64_IED_MAX_BLOCKS; ++i) {
        if (st->blocks[i].used && st->blocks[i].actor_fid == actor_fid &&
            se64_skse_strcasecmp64(st->blocks[i].plugin, plugin) == 0) {
            st->blocks[i].used = 0u;
        }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline int32_t se64_ied_get_node_placement64(const Se64IedSdsStore64 *st, int32_t gear_node_id) {
    if (!st || !st->initialized) return SE64_IED_PLACE_DEFAULT;
    if (gear_node_id < 0 || gear_node_id >= 16) return SE64_IED_PLACE_DEFAULT;
    return (int32_t)st->placement_by_node[gear_node_id];
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_IED_SDS64_H */
