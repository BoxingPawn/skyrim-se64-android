/* SE64-SKSE64 Native ARM64 Ultimate Combat SE 3.5 (InsertAttackData + UCPapyrus)
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Parses <runDir>/Mods|Data/Meshes/AttackData/<race>.json, injects matching BGSAttackData entries into
 * live TESRace::attackDataMap structures in guest memory, and tracks UCPapyrus block flags.
 */
#ifndef SE64_SKSE_UC64_H
#define SE64_SKSE_UC64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include "se64_skse_scaleform64.h"
#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_UC_MAX_ATTACKS = 512u
};

typedef struct Se64UcAttackEntry64 {
    char     graph[160];
    char     event_name[96];
    float    damage_mult;
    float    attack_chance;
    float    attack_angle;
    float    strike_angle;
    float    stagger;
    float    knockdown;
    float    recovery_time;
    float    stamina_mult;
    uint32_t flags;
} Se64UcAttackEntry64;

typedef struct Se64UcStore64 {
    pthread_mutex_t      mu;
    uint8_t              initialized;
    uint8_t              attack_data_loaded;
    uint8_t              block_npc_killmove;
    uint8_t              block_attack_start;
    uint8_t              block_attack_release;
    uint8_t              block_reload_start;
    char                 run_dir[SE64_SKSE_STOR_MAX_PATH];
    Se64UcAttackEntry64 *entries;
    uint32_t             entry_count;
    uint32_t             entry_cap;
    uint32_t             loaded_json_files;
    uint32_t             injected_attacks;
    uint32_t             patched_races;
} Se64UcStore64;

static inline void se64_uc_norm_graph64(const char *src, char *dst, size_t dst_sz) {
    if (!dst || !dst_sz) return;
    dst[0] = '\0';
    if (!src) return;
    size_t j = 0u;
    for (size_t i = 0u; src[i] && j + 1u < dst_sz; ++i) {
        char ch = src[i];
        if (ch == '\\') ch = '/';
        dst[j++] = (char)tolower((unsigned char)ch);
    }
    dst[j] = '\0';
}

static inline const char *se64_uc_skip_ws64(const char *p) {
    while (p && *p && ((unsigned char)*p <= 0x20u)) ++p;
    return p;
}

static inline const char *se64_uc_parse_json_str64(const char *p, char *out, size_t out_sz) {
    if (!p || *p != '"') return NULL;
    ++p;
    size_t j = 0u;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            ++p;
            char ch = *p++;
            if (ch == 'n') ch = '\n';
            else if (ch == 'r') ch = '\r';
            else if (ch == 't') ch = '\t';
            if (j + 1u < out_sz) out[j++] = ch;
        } else {
            if (j + 1u < out_sz) out[j++] = *p;
            ++p;
        }
    }
    if (*p != '"') return NULL;
    if (out_sz > 0u) out[j] = '\0';
    return p + 1;
}

static inline const char *se64_uc_skip_json_val64(const char *p) {
    p = se64_uc_skip_ws64(p);
    if (!p || !*p) return p;
    if (*p == '"') {
        char dummy[8];
        const char *q = se64_uc_parse_json_str64(p, dummy, sizeof(dummy));
        return q ? q : (p + 1);
    }
    if (*p == '{' || *p == '[') {
        char open_c = *p, close_c = (*p == '{') ? '}' : ']';
        int depth = 1;
        ++p;
        while (*p && depth > 0) {
            if (*p == '"') {
                char dummy[8];
                const char *q = se64_uc_parse_json_str64(p, dummy, sizeof(dummy));
                p = q ? q : (p + 1);
                continue;
            }
            if (*p == open_c) ++depth;
            else if (*p == close_c) --depth;
            ++p;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && ((unsigned char)*p > 0x20u)) ++p;
    return p;
}

static inline int se64_uc_add_entry_unlocked64(Se64UcStore64 *st, const Se64UcAttackEntry64 *e) {
    if (!st || !e) return -1;
    if (st->entry_count >= SE64_UC_MAX_ATTACKS) return -1;
    for (uint32_t i = 0u; i < st->entry_count; ++i) {
        if (se64_skse_strcasecmp64(st->entries[i].graph, e->graph) == 0 &&
            se64_skse_strcasecmp64(st->entries[i].event_name, e->event_name) == 0) {
            st->entries[i] = *e;
            return 0;
        }
    }
    if (st->entry_count == st->entry_cap) {
        uint32_t nc = st->entry_cap ? (st->entry_cap * 2u) : 64u;
        if (nc > SE64_UC_MAX_ATTACKS) nc = SE64_UC_MAX_ATTACKS;
        Se64UcAttackEntry64 *na = (Se64UcAttackEntry64 *)realloc(
            st->entries, (size_t)nc * sizeof(Se64UcAttackEntry64));
        if (!na) return -1;
        st->entries = na;
        st->entry_cap = nc;
    }
    st->entries[st->entry_count++] = *e;
    return 0;
}

static inline int se64_uc_parse_attackdata_json64(Se64UcStore64 *st, const char *raw) {
    if (!st || !raw) return -1;
    const char *p = se64_uc_skip_ws64(raw);
    if (*p != '{') return -1;
    ++p;
    int added = 0;
    while (*p) {
        p = se64_uc_skip_ws64(p);
        if (*p == '}') break;
        if (*p == ',') { ++p; continue; }
        if (*p != '"') break;
        char graph_raw[160];
        p = se64_uc_parse_json_str64(p, graph_raw, sizeof(graph_raw));
        if (!p) break;
        p = se64_uc_skip_ws64(p);
        if (*p != ':') break;
        ++p;
        p = se64_uc_skip_ws64(p);
        if (*p != '{') { p = se64_uc_skip_json_val64(p); continue; }
        ++p;
        char graph_norm[160];
        se64_uc_norm_graph64(graph_raw, graph_norm, sizeof(graph_norm));

        while (*p) {
            p = se64_uc_skip_ws64(p);
            if (*p == '}') { ++p; break; }
            if (*p == ',') { ++p; continue; }
            if (*p != '"') break;
            char ev_name[96];
            p = se64_uc_parse_json_str64(p, ev_name, sizeof(ev_name));
            if (!p) break;
            p = se64_uc_skip_ws64(p);
            if (*p != ':') break;
            ++p;
            p = se64_uc_skip_ws64(p);
            if (*p != '{') { p = se64_uc_skip_json_val64(p); continue; }
            ++p;

            Se64UcAttackEntry64 ent;
            memset(&ent, 0, sizeof(ent));
            snprintf(ent.graph, sizeof(ent.graph), "%s", graph_norm);
            snprintf(ent.event_name, sizeof(ent.event_name), "%s", ev_name);
            ent.damage_mult   = 1.0f;
            ent.attack_chance = 1.0f;
            ent.stamina_mult  = 1.0f;

            while (*p) {
                p = se64_uc_skip_ws64(p);
                if (*p == '}') { ++p; break; }
                if (*p == ',') { ++p; continue; }
                if (*p != '"') break;
                char fk[48];
                p = se64_uc_parse_json_str64(p, fk, sizeof(fk));
                if (!p) break;
                p = se64_uc_skip_ws64(p);
                if (*p != ':') break;
                ++p;
                p = se64_uc_skip_ws64(p);
                if (*p == 't' || *p == 'f' || *p == 'T' || *p == 'F') {
                    int bval = (*p == 't' || *p == 'T') ? 1 : 0;
                    p = se64_uc_skip_json_val64(p);
                    if (se64_skse_strcasecmp64(fk, "ignoreWeapon") == 0) { if (bval) ent.flags |= 1u; }
                    else if (se64_skse_strcasecmp64(fk, "bashAttack") == 0) { if (bval) ent.flags |= 2u; }
                    else if (se64_skse_strcasecmp64(fk, "powerAttack") == 0) { if (bval) ent.flags |= 4u; }
                    else if (se64_skse_strcasecmp64(fk, "leftAttack") == 0) { if (bval) ent.flags |= 8u; }
                    else if (se64_skse_strcasecmp64(fk, "rotatingAttack") == 0) { if (bval) ent.flags |= 16u; }
                    else if (se64_skse_strcasecmp64(fk, "overrideData") == 0) { if (bval) ent.flags |= 32u; }
                } else if (*p == '"' || *p == '{' || *p == '[') {
                    p = se64_uc_skip_json_val64(p);
                } else {
                    char *endp = NULL;
                    float fv = strtof(p, &endp);
                    if (endp && endp > p) {
                        p = endp;
                        if (se64_skse_strcasecmp64(fk, "damageMult") == 0) ent.damage_mult = fv;
                        else if (se64_skse_strcasecmp64(fk, "attackChance") == 0) ent.attack_chance = fv;
                        else if (se64_skse_strcasecmp64(fk, "attackAngle") == 0) ent.attack_angle = fv;
                        else if (se64_skse_strcasecmp64(fk, "strikeAngle") == 0) ent.strike_angle = fv;
                        else if (se64_skse_strcasecmp64(fk, "stagger") == 0) ent.stagger = fv;
                        else if (se64_skse_strcasecmp64(fk, "knockdown") == 0) ent.knockdown = fv;
                        else if (se64_skse_strcasecmp64(fk, "recoveryTime") == 0) ent.recovery_time = fv;
                        else if (se64_skse_strcasecmp64(fk, "staminaMult") == 0) ent.stamina_mult = fv;
                    } else {
                        p = se64_uc_skip_json_val64(p);
                    }
                }
            }
            if (ent.graph[0] && ent.event_name[0]) {
                if (se64_uc_add_entry_unlocked64(st, &ent) == 0) ++added;
            }
        }
    }
    return added;
}

static inline void se64_uc_scan_dir_unlocked64(Se64UcStore64 *st, const char *dir_path) {
    DIR *dp = opendir(dir_path);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (de->d_name[0] == '.') continue;
        size_t len = strlen(de->d_name);
        if (len < 6u || se64_skse_strcasecmp64(de->d_name + len - 5u, ".json") != 0) continue;
        char fpath[1024];
        int n = snprintf(fpath, sizeof(fpath), "%s/%s", dir_path, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(fpath)) continue;
        char *raw = se64_skse_read_entire_file64(fpath, 2u * 1024u * 1024u, NULL);
        if (!raw) continue;
        if (se64_uc_parse_attackdata_json64(st, raw) >= 0) {
            st->loaded_json_files++;
        }
        free(raw);
    }
    closedir(dp);
}

static inline void se64_uc_reload_attack_data64(Se64UcStore64 *st) {
    if (!st || !st->run_dir[0]) return;
    static const char *subdirs[] = {
        "Mods/Meshes/AttackData",
        "Mods/meshes/AttackData",
        "Mods/meshes/attackdata",
        "Data/Meshes/AttackData",
        "Data/meshes/AttackData",
        "Data/meshes/attackdata"
    };
    pthread_mutex_lock(&st->mu);
    st->entry_count = 0u;
    st->loaded_json_files = 0u;
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(subdirs) / sizeof(subdirs[0])); ++i) {
        char dpath[1024];
        int n = snprintf(dpath, sizeof(dpath), "%s/%s", st->run_dir, subdirs[i]);
        if (n > 0 && (size_t)n < sizeof(dpath)) {
            se64_uc_scan_dir_unlocked64(st, dpath);
        }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline int se64_uc_init64(Se64UcStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';
    st->initialized = 1u;
    se64_uc_reload_attack_data64(st);
    return 0;
}

static inline void se64_uc_destroy64(Se64UcStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    free(st->entries);
    st->entries = NULL;
    st->entry_count = 0u;
    st->entry_cap = 0u;
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline uint32_t se64_uc_store_f32_va64(SeCpu *c, uint64_t va, float f) {
    uint32_t bits = 0u;
    memcpy(&bits, &f, 4u);
    return se64_coop_try_store_u32(c, va, bits) ? 1u : 0u;
}

static inline void se64_uc_apply_attack_data64(
    Se64UcStore64 *st, Se64SkseScaleformCtx64 *arena, SeCpu *c
) {
    if (!st || !st->initialized || st->attack_data_loaded || !c || c->error != SE_OK) return;
    if (st->entry_count == 0u) {
        st->attack_data_loaded = 1u;
        return;
    }
    uint64_t dh_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_SKSE_VA_TES_DATA_HANDLER, &dh_va) || !dh_va) return;

    /* formArrays[14] (FormType 0x0e = TESRace) at TESDataHandler + 0x10 + 14 * 0x18 */
    uint64_t arr_meta = dh_va + SE64_SKSE_OFF_DATAHANDLER_FORM_ARRAYS + UINT64_C(14) * UINT64_C(0x18);
    uint64_t races_ptr = 0u;
    uint32_t race_cnt = 0u;
    if (!se64_wh_try_load_u64(c, arr_meta + 0x00u, &races_ptr) ||
        !se64_wh_try_load_u32(c, arr_meta + 0x10u, &race_cnt) ||
        !races_ptr || race_cnt == 0u) {
        return;
    }
    if (race_cnt > 1024u) race_cnt = 1024u;

    uint64_t scratch = se64_skse_guest_arena_alloc64(arena, c, 32u);
    if (!scratch || c->r[4] < 0x1000u + 256u) return;

    pthread_mutex_lock(&st->mu);
    for (uint32_t ri = 0u; ri < race_cnt; ++ri) {
        uint64_t race_va = 0u;
        if (!se64_wh_try_load_u64(c, races_ptr + (uint64_t)ri * 8u, &race_va) || !race_va) continue;

        /* Race male & female behaviorGraphs: TESModel[2] at +0x98, BSFixedString at +0x08 */
        char g_norm[2][160];
        for (uint32_t gi = 0u; gi < 2u; ++gi) {
            char raw_g[160] = {0};
            uint64_t m_va = race_va + SE64_SKSE_OFF_RACE_BEH_GRAPH_0 + (uint64_t)gi * SE64_SKSE_STRIDE_RACE_BEH_GRAPH;
            (void)se64_skse_read_bsfixed64(c, m_va + SE64_SKSE_OFF_TESMODEL_PATH, raw_g, sizeof(raw_g));
            se64_uc_norm_graph64(raw_g, g_norm[gi], sizeof(g_norm[gi]));
        }
        if (!g_norm[0][0] && !g_norm[1][0]) continue;

        int race_patched = 0;
        for (uint32_t ei = 0u; ei < st->entry_count; ++ei) {
            const Se64UcAttackEntry64 *ent = &st->entries[ei];
            if ((strcmp(g_norm[0], ent->graph) != 0) && (strcmp(g_norm[1], ent->graph) != 0)) continue;

            uint64_t adm_va = 0u;
            (void)se64_wh_try_load_u64(c, race_va + SE64_SKSE_OFF_RACE_ATTACKDATAMAP, &adm_va);
            if (!adm_va) {
                Se64CoopWin64Call64 cc;
                memset(&cc, 0, sizeof(cc));
                cc.va = SE64_SKSE_VA_MEMORY_ALLOCATE; cc.arg_count = 4u;
                cc.iargs[0] = SE64_SKSE_VA_MEMORY_MANAGER; cc.iargs[1] = SE64_SKSE_SIZE_ATTACKDATAMAP;
                uint64_t mem = 0u;
                if (se64_coop_guest_call64(c, &cc, &mem) != SE64_WH_OK || !mem) break;

                memset(&cc, 0, sizeof(cc));
                cc.va = SE64_SKSE_VA_BGSATTACKDATAMAP_CTOR; cc.arg_count = 1u; cc.iargs[0] = mem;
                if (se64_coop_guest_call64(c, &cc, NULL) != SE64_WH_OK) break;
                (void)se64_coop_try_store_u32(c, mem + 0x08u, 1u);
                (void)se64_coop_try_store_u64(c, race_va + SE64_SKSE_OFF_RACE_ATTACKDATAMAP, mem);
                adm_va = mem;
            }

            Se64CoopWin64Call64 cc;
            memset(&cc, 0, sizeof(cc));
            cc.va = SE64_SKSE_VA_MEMORY_ALLOCATE; cc.arg_count = 4u;
            cc.iargs[0] = SE64_SKSE_VA_MEMORY_MANAGER; cc.iargs[1] = SE64_SKSE_SIZE_ATTACKDATA;
            uint64_t ad_va = 0u;
            if (se64_coop_guest_call64(c, &cc, &ad_va) != SE64_WH_OK || !ad_va) break;

            memset(&cc, 0, sizeof(cc));
            cc.va = SE64_SKSE_VA_BGSATTACKDATA_CTOR; cc.arg_count = 1u; cc.iargs[0] = ad_va;
            if (se64_coop_guest_call64(c, &cc, NULL) != SE64_WH_OK) break;
            (void)se64_coop_try_store_u32(c, ad_va + SE64_SKSE_OFF_AD_REFCOUNT, 1u);

            uint64_t ev_str = se64_skse_guest_alloc_str64(arena, c, ent->event_name);
            if (!ev_str) break;
            memset(&cc, 0, sizeof(cc));
            cc.va = SE64_SKSE_VA_BSFIXEDSTRING_CTOR; cc.arg_count = 2u;
            cc.iargs[0] = ad_va + SE64_SKSE_OFF_AD_EVENT; cc.iargs[1] = ev_str;
            (void)se64_coop_guest_call64(c, &cc, NULL);

            (void)se64_uc_store_f32_va64(c, ad_va + SE64_SKSE_OFF_AD_DAMAGE_MULT, ent->damage_mult);
            (void)se64_uc_store_f32_va64(c, ad_va + SE64_SKSE_OFF_AD_ATTACK_CHANCE, ent->attack_chance);
            (void)se64_coop_try_store_u32(c, ad_va + SE64_SKSE_OFF_AD_FLAGS, ent->flags);
            (void)se64_uc_store_f32_va64(c, ad_va + SE64_SKSE_OFF_AD_ATTACK_ANGLE, ent->attack_angle);
            (void)se64_uc_store_f32_va64(c, ad_va + SE64_SKSE_OFF_AD_STRIKE_ANGLE, ent->strike_angle);
            (void)se64_uc_store_f32_va64(c, ad_va + SE64_SKSE_OFF_AD_STAGGER, ent->stagger);
            (void)se64_uc_store_f32_va64(c, ad_va + SE64_SKSE_OFF_AD_KNOCKDOWN, ent->knockdown);
            (void)se64_uc_store_f32_va64(c, ad_va + SE64_SKSE_OFF_AD_RECOVERY_TIME, ent->recovery_time);
            (void)se64_uc_store_f32_va64(c, ad_va + SE64_SKSE_OFF_AD_STAMINA_MULT, ent->stamina_mult);

            (void)se64_coop_try_store_u64(c, scratch + 0x00u, ad_va);
            (void)se64_coop_try_store_u64(c, scratch + 0x08u, 0u);
            (void)se64_coop_try_store_u64(c, scratch + 0x10u, 0u);

            memset(&cc, 0, sizeof(cc));
            cc.va = SE64_SKSE_VA_BGSATTACKDATAMAP_INS;
            cc.arg_count = 4u;
            cc.iargs[0] = adm_va + SE64_SKSE_OFF_ADM_MAP;
            cc.iargs[1] = ad_va + SE64_SKSE_OFF_AD_EVENT;
            cc.iargs[2] = scratch + 0x00u;
            cc.iargs[3] = scratch + 0x08u;
            if (se64_coop_guest_call64(c, &cc, NULL) == SE64_WH_OK) {
                st->injected_attacks++;
                race_patched = 1;
            }
        }
        if (race_patched) st->patched_races++;
    }
    st->attack_data_loaded = 1u;
    pthread_mutex_unlock(&st->mu);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_UC64_H */
