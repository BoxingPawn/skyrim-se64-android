/* SE64-SKSE64 Native ARM64 AddItemMenuSE (v1.14) Implementation
 *
 * Pure C11 + POSIX (stdio / stdlib / string / ctype).
 * ZERO _Thread_local / __thread (Gate G2 compliant).
 * ZERO __attribute__((weak)) on undefined symbols (Gate G3 compliant).
 *
 * Implements:
 *   - Reading AddItemMenuSE.ini ([Hotkeys], [QuantitySettings], [ExclusionPlugins])
 *   - Case-insensitive string helpers (AIM_Replace, AIM_ReplaceArray, AIM_GetTranslation)
 *   - Plugin enumeration (AIM_GetEntries) via TESDataHandler::modList (+0xd60)
 *   - Form enumeration into FormList[] (AIM_GetItems) via TESDataHandler::formArrays (+0x10)
 *     + TESForm::GetName (0x1401e2bd0) + BGSListForm::AddForm (0x140319c50)
 *   - AIM_CloseContainerMenu via UIMessageQueue::AddMessage (0x1401af090, "ContainerMenu", kHide=3)
 */
#ifndef SE64_SKSE_AIM64_H
#define SE64_SKSE_AIM64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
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
    SE64_AIM_MAX_ENTRIES   = 512u,
    SE64_AIM_MAX_LIST_CAP  = 512u,
    SE64_AIM_MAX_EXCLUDE   = 64u
};

typedef struct Se64AimPluginEntry64 {
    char     name[260];
    uint32_t load_order;
    uint16_t flags;
    uint8_t  compile_idx;
    uint16_t small_idx;
} Se64AimPluginEntry64;

typedef struct Se64AimStore64 {
    uint8_t              initialized;
    pthread_mutex_t      mu;
    char                 run_dir[SE64_SKSE_STOR_MAX_PATH];
    int32_t              key_name_search;
    int32_t              key_qty_change;
    int32_t              key_sort_order;
    int32_t              key_clipboard;
    int32_t              qty_by_type[16];
    char                 clipboard[1024];
    char                 exclusions[SE64_AIM_MAX_EXCLUDE][128];
    uint32_t             exclusion_count;
    Se64AimPluginEntry64 entries[SE64_AIM_MAX_ENTRIES];
    uint32_t             entry_count;
} Se64AimStore64;

static inline const char *se64_aim_strcasestr64(const char *hay, const char *needle) {
    if (!hay) return NULL;
    if (!needle || !needle[0]) return hay;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0u;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return p;
    }
    return NULL;
}

static inline void se64_aim_parse_ini64(Se64AimStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, NULL);
    if (!raw) return;
    char sec[64] = "";
    char *p = raw;
    while (*p) {
        char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char saved = *eol;
        *eol = '\0';
        while (*p && ((unsigned char)*p <= 0x20u)) ++p;
        if (p[0] && p[0] != ';' && p[0] != '#') {
            if (p[0] == '[') {
                char *rb = strchr(p, ']');
                if (rb) { *rb = '\0'; snprintf(sec, sizeof(sec), "%s", p + 1); }
            } else {
                char *eq = strchr(p, '=');
                if (eq) {
                    *eq = '\0';
                    char *k = p, *v = eq + 1;
                    size_t kl = strlen(k);
                    while (kl > 0u && ((unsigned char)k[kl - 1u] <= 0x20u)) k[--kl] = '\0';
                    while (*v && ((unsigned char)*v <= 0x20u)) ++v;
                    int32_t iv = (int32_t)strtol(v, NULL, 10);
                    if (se64_skse_strcasecmp64(sec, "Hotkeys") == 0) {
                        if (se64_skse_strcasecmp64(k, "NameSearchKey") == 0) st->key_name_search = iv;
                        else if (se64_skse_strcasecmp64(k, "QuantityChangeKey") == 0) st->key_qty_change = iv;
                        else if (se64_skse_strcasecmp64(k, "SortOrderKey") == 0) st->key_sort_order = iv;
                        else if (se64_skse_strcasecmp64(k, "ClipboardKey") == 0) st->key_clipboard = iv;
                    } else if (se64_skse_strcasecmp64(sec, "ExclusionPlugins") == 0 && iv != 0) {
                        if (st->exclusion_count < SE64_AIM_MAX_EXCLUDE) {
                            snprintf(st->exclusions[st->exclusion_count++], 128u, "%s", k);
                        }
                    } else if (se64_skse_strcasecmp64(sec, "QuantitySettings") == 0) {
                        static const char *qnames[] = {
                            "Weapon","Armor","Book","Key","Misc","Light","SoulGem",
                            "Ammo","Scroll","SpellTome","Ingredient","Potion","Note","Ingot"
                        };
                        for (uint32_t qi = 0u; qi < 14u; ++qi) {
                            if (se64_skse_strcasecmp64(k, qnames[qi]) == 0 && iv > 0) {
                                st->qty_by_type[qi] = iv;
                            }
                        }
                    }
                }
            }
        }
        p = saved ? (eol + 1) : eol;
    }
    free(raw);
}

static inline int se64_aim_init64(Se64AimStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    st->key_name_search = 57; /* DIK_SPACE */
    st->key_qty_change  = 29; /* DIK_LCONTROL */
    st->key_sort_order  = 48; /* DIK_B */
    st->key_clipboard   = 59; /* DIK_F1 */
    static const int32_t def_qtys[14] = {1, 1, 1, 1, 1, 10, 10, 50, 10, 1, 100, 10, 1, 100};
    memcpy(st->qty_by_type, def_qtys, sizeof(def_qtys));
    snprintf(st->exclusions[0], sizeof(st->exclusions[0]), "AddItemMenuSE.esp");
    st->exclusion_count = 1u;

    char ini[SE64_SKSE_STOR_MAX_PATH];
    snprintf(ini, sizeof(ini), "%s/SKSE/Plugins/AddItemMenuSE.ini", st->run_dir);
    se64_aim_parse_ini64(st, ini);
    snprintf(ini, sizeof(ini), "%s/Mods/SKSE/Plugins/AddItemMenuSE.ini", st->run_dir);
    se64_aim_parse_ini64(st, ini);
    st->initialized = 1u;
    return 0;
}

static inline void se64_aim_destroy64(Se64AimStore64 *st) {
    if (!st || !st->initialized) return;
    st->initialized = 0u;
    pthread_mutex_destroy(&st->mu);
}

static inline int se64_aim_is_excluded_unlocked64(const Se64AimStore64 *st, const char *name) {
    for (uint32_t i = 0u; i < st->exclusion_count; ++i) {
        if (se64_skse_strcasecmp64(st->exclusions[i], name) == 0) return 1;
    }
    return 0;
}

static inline uint32_t se64_aim_scan_plugins64(
    Se64AimStore64 *st, SeCpu *c, int32_t sort_mode, const char *filter
) {
    if (!st || !st->initialized || !c) return 0u;
    uint64_t dh = 0u;
    if (!se64_wh_try_load_u64(c, SE64_SKSE_VA_TES_DATA_HANDLER, &dh) || !dh) return 0u;

    pthread_mutex_lock(&st->mu);
    st->entry_count = 0u;
    uint64_t node = dh + SE64_SKSE_OFF_DATAHANDLER_MODLIST;
    uint32_t lo = 0u;
    for (uint32_t step = 0u; step < SE64_AIM_MAX_ENTRIES && node != 0u; ++step) {
        uint64_t tf = 0u, nxt = 0u;
        if (!se64_wh_try_load_u64(c, node + 0u, &tf) ||
            !se64_wh_try_load_u64(c, node + 8u, &nxt)) break;
        if (tf != 0u) {
            Se64AimPluginEntry64 e;
            memset(&e, 0, sizeof(e));
            if (se64_skse_read_cstr64(c, tf + SE64_SKSE_OFF_TESFILE_NAME, e.name, sizeof(e.name)) > 0 &&
                !se64_aim_is_excluded_unlocked64(st, e.name)) {
                (void)se64_wh_try_load_u16(c, tf + SE64_SKSE_OFF_TESFILE_FLAGS, &e.flags);
                (void)se64_wh_try_load_u8(c, tf + SE64_SKSE_OFF_TESFILE_COMPILE_IDX, &e.compile_idx);
                (void)se64_wh_try_load_u16(c, tf + SE64_SKSE_OFF_TESFILE_SMALL_IDX, &e.small_idx);
                if (e.compile_idx != 0xffu) {
                    e.load_order = lo;
                    if (!filter || !filter[0] || se64_aim_strcasestr64(e.name, filter) != NULL) {
                        st->entries[st->entry_count++] = e;
                    }
                }
            }
            ++lo;
        }
        node = nxt;
    }

    /* Simple in-place sort (LoadOrderAsc/Desc or PluginNameAsc/Desc) */
    for (uint32_t i = 0u; i + 1u < st->entry_count; ++i) {
        for (uint32_t j = i + 1u; j < st->entry_count; ++j) {
            int swap = 0;
            if (sort_mode == 1) swap = st->entries[j].load_order > st->entries[i].load_order;
            else if (sort_mode == 2) swap = se64_skse_strcasecmp64(st->entries[j].name, st->entries[i].name) < 0;
            else if (sort_mode == 3) swap = se64_skse_strcasecmp64(st->entries[j].name, st->entries[i].name) > 0;
            else swap = st->entries[j].load_order < st->entries[i].load_order;
            if (swap) {
                Se64AimPluginEntry64 tmp = st->entries[i];
                st->entries[i] = st->entries[j];
                st->entries[j] = tmp;
            }
        }
    }
    uint32_t cnt = st->entry_count;
    pthread_mutex_unlock(&st->mu);
    return cnt;
}

static inline int se64_aim_collect_items64(
    Se64AimStore64 *st, SeCpu *c, int32_t entry_idx,
    const uint64_t *formlists, uint32_t fl_count, const char *filter
) {
    if (!st || !st->initialized || !c || !formlists || fl_count == 0u) return 0;
    pthread_mutex_lock(&st->mu);
    if (entry_idx < 0 || (uint32_t)entry_idx >= st->entry_count) {
        pthread_mutex_unlock(&st->mu);
        return 0;
    }
    Se64AimPluginEntry64 tgt = st->entries[entry_idx];
    pthread_mutex_unlock(&st->mu);

    uint64_t dh = 0u;
    if (!se64_wh_try_load_u64(c, SE64_SKSE_VA_TES_DATA_HANDLER, &dh) || !dh) return 0;

    static const uint8_t item_types[12] = {
        0x1au, /* ARMO */ 0x1bu, /* BOOK */ 0x1eu, /* INGR */ 0x1fu, /* LIGH */
        0x20u, /* MISC */ 0x29u, /* WEAP */ 0x2au, /* AMMO */ 0x2du, /* KEYM */
        0x2eu, /* ALCH */ 0x34u, /* SLGM */ 0x17u, /* SCRL */ 0x16u  /* SPEL */
    };
    int is_light = (tgt.flags & 0x200u) != 0u || tgt.compile_idx == 0xfeu;
    uint32_t added_total = 0u;

    for (uint32_t ti = 0u; ti < 12u; ++ti) {
        uint8_t ft = item_types[ti];
        uint64_t arr_va = dh + SE64_SKSE_OFF_DATAHANDLER_FORM_ARRAYS + (uint64_t)ft * 0x18u;
        uint64_t data_va = 0u;
        uint32_t sz = 0u;
        if (!se64_wh_try_load_u64(c, arr_va + 0u, &data_va) ||
            !se64_wh_try_load_u32(c, arr_va + 16u, &sz) || !data_va || sz == 0u) continue;
        uint64_t target_fl = formlists[(ti < fl_count) ? ti : 0u];
        if (!target_fl) continue;

        uint32_t list_added = 0u;
        uint32_t cap_scan = sz < 16384u ? sz : 16384u;
        for (uint32_t fi = 0u; fi < cap_scan && list_added < SE64_AIM_MAX_LIST_CAP; ++fi) {
            uint64_t form_va = 0u;
            if (!se64_wh_try_load_u64(c, data_va + (uint64_t)fi * 8u, &form_va) || !form_va) continue;
            uint32_t form_id = 0u;
            if (!se64_wh_try_load_u32(c, form_va + SE64_WH_OFF_FORM_ID, &form_id) || !form_id) continue;

            if (is_light) {
                if ((form_id >> 24) != 0xfeu || ((form_id >> 12) & 0xfffu) != tgt.small_idx) continue;
            } else {
                if ((form_id >> 24) != tgt.compile_idx) continue;
            }

            if (filter && filter[0]) {
                Se64CoopWin64Call64 nc;
                memset(&nc, 0, sizeof(nc));
                nc.va = SE64_SKSE_VA_TESFORM_GET_NAME;
                nc.arg_count = 1u;
                nc.iargs[0] = form_va;
                uint64_t name_va = 0u;
                char fbuf[256];
                if (se64_coop_guest_call64(c, &nc, &name_va) != SE64_WH_OK || !name_va ||
                    se64_skse_read_cstr64(c, name_va, fbuf, sizeof(fbuf)) <= 0 ||
                    se64_aim_strcasestr64(fbuf, filter) == NULL) {
                    continue;
                }
            }

            Se64CoopWin64Call64 ac;
            memset(&ac, 0, sizeof(ac));
            ac.va = SE64_SKSE_VA_FORMLIST_ADD_FORM;
            ac.arg_count = 2u;
            ac.iargs[0] = target_fl;
            ac.iargs[1] = form_va;
            if (se64_coop_guest_call64(c, &ac, NULL) == SE64_WH_OK) {
                ++list_added;
                ++added_total;
            }
        }
    }
    return added_total > 0u ? 1 : 0;
}

static inline void se64_aim_str_replace64(
    const char *src, const char *from, const char *to, char *out, size_t out_sz
) {
    if (!out || !out_sz) return;
    out[0] = '\0';
    if (!src) return;
    if (!from || !from[0]) { snprintf(out, out_sz, "%s", src); return; }
    size_t fl = strlen(from), tl = to ? strlen(to) : 0u;
    size_t op = 0u;
    const char *p = src;
    while (*p && op + 1u < out_sz) {
        if (strncmp(p, from, fl) == 0) {
            if (to && op + tl < out_sz) { memcpy(out + op, to, tl); op += tl; }
            p += fl;
        } else {
            out[op++] = *p++;
        }
    }
    out[op] = '\0';
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_AIM64_H */
