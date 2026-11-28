/* SE64-SKSE64 Native ARM64 Modern Physique Framework (v1.2.0, MPF.dll) + Physiques Of Skyrim
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Parses SKSE/Plugins/MPF/settings.ini, factions.ini (1400+ faction aliases), and recursively loads
 * ModernPhysiqueFramework INIs sorted by descending Priority. Deterministically rolls NPC/Faction/Race
 * physiques, writes BodyMorph sliders into Se64SkeeStore64 (key "MPF"), tracks FaceMorphs, and
 * updates live TESNPC::weight (+0x1fc) safely via se64_skse_write_bytes64.
 */
#ifndef SE64_SKSE_MPF64_H
#define SE64_SKSE_MPF64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include "se64_skse_skee64.h"
#include <ctype.h>
#include <dirent.h>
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
    SE64_MPF_VERSION_CODE  = 10200,
    SE64_MPF_MAX_PHYSIQUES = 128u,
    SE64_MPF_MAX_RULES     = 4096u,
    SE64_MPF_MAX_FACTIONS  = 4096u,
    SE64_MPF_MAX_APPLIED   = 1024u
};

typedef struct Se64MpfFactionAlias64 {
    char     alias[96];
    char     plugin[64];
    uint32_t local_fid;
} Se64MpfFactionAlias64;

typedef struct Se64MpfPhysique64 {
    uint8_t used;
    int32_t priority;
    char    name[64];
    char    face_morph[64];
    char    body_morph[64];
} Se64MpfPhysique64;

typedef enum Se64MpfRuleScope64 {
    SE64_MPF_SCOPE_NPC = 0,
    SE64_MPF_SCOPE_FACTION,
    SE64_MPF_SCOPE_RACE
} Se64MpfRuleScope64;

typedef struct Se64MpfRule64 {
    uint8_t  scope;          /* Se64MpfRuleScope64 */
    int32_t  priority;
    uint8_t  weight_auto;    /* 1 = use NPC weight */
    uint8_t  weight_random;  /* 1 = roll 0..100 */
    uint8_t  phys_random;    /* 1 = roll random physique */
    float    weight;         /* 0..100 strength */
    float    percent;        /* 0..100 probability (for factions) */
    uint32_t form_id;        /* parsed 0xHEX local ID if present */
    char     plugin[64];
    char     target[96];     /* EditorID / NPC name / Faction alias */
    char     physique[64];
    char     source_file[64];
} Se64MpfRule64;

typedef struct Se64MpfStore64 {
    pthread_mutex_t       mu;
    uint8_t               initialized;
    uint8_t               enabled;
    uint8_t               apply_weight;
    uint8_t               apply_body_morphs;
    uint8_t               apply_face_morphs;
    uint8_t               force_vanilla_outfits;
    uint32_t              random_seed;
    uint32_t              ini_files_loaded;
    uint32_t              actors_applied_count;
    char                  run_dir[SE64_SKSE_STOR_MAX_PATH];

    Se64MpfFactionAlias64 *factions;
    uint32_t               faction_count;
    uint32_t               faction_cap;

    Se64MpfPhysique64     *physiques;
    uint32_t               physique_count;
    uint32_t               physique_cap;

    Se64MpfRule64         *rules;
    uint32_t               rule_count;
    uint32_t               rule_cap;

    uint32_t              *applied_fids;
    uint32_t               applied_count;
    uint32_t               applied_cap;
} Se64MpfStore64;

/* ---- Parsing Utilities ---- */

static inline uint32_t se64_mpf_fnv1a_ci64(const char *s, uint32_t seed) {
    uint32_t h = UINT32_C(2166136261) ^ seed;
    if (s) {
        for (size_t i = 0u; s[i]; ++i) {
            h ^= (uint8_t)tolower((unsigned char)s[i]);
            h *= UINT32_C(16777619);
        }
    }
    return h;
}

static inline uint32_t se64_mpf_splitmix32_64(uint32_t x) {
    x += UINT32_C(0x9e3779b9);
    x = (x ^ (x >> 16)) * UINT32_C(0x85ebca6b);
    x = (x ^ (x >> 13)) * UINT32_C(0xc2b2ae35);
    return x ^ (x >> 16);
}

static inline void se64_mpf_parse_form_token64(
    const char *tok, uint32_t *fid_out, char *plug_out, size_t plug_sz
) {
    *fid_out = 0u;
    if (plug_out && plug_sz) plug_out[0] = '\0';
    if (!tok) return;
    if (tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) {
        const char *sep = strchr(tok, '~');
        if (!sep) sep = strchr(tok, '|');
        *fid_out = (uint32_t)strtoul(tok, NULL, 16);
        if (sep && plug_out && plug_sz) {
            char pbuf[64];
            snprintf(pbuf, sizeof(pbuf), "%s", sep + 1);
            snprintf(plug_out, plug_sz, "%s", se64_skee_trim64(pbuf));
        }
    }
}

static inline int se64_mpf_lookup_faction_alias64(
    const Se64MpfStore64 *st, const char *alias, uint32_t *fid_out, char *plug_out, size_t plug_sz
) {
    for (uint32_t i = 0u; i < st->faction_count; ++i) {
        if (se64_skse_strcasecmp64(st->factions[i].alias, alias) == 0) {
            *fid_out = st->factions[i].local_fid;
            if (plug_out && plug_sz) snprintf(plug_out, plug_sz, "%s", st->factions[i].plugin);
            return 1;
        }
    }
    return 0;
}

static inline void se64_mpf_add_faction_alias64(
    Se64MpfStore64 *st, const char *alias, const char *rhs
) {
    if (!alias[0] || !rhs[0] || st->faction_count >= SE64_MPF_MAX_FACTIONS) return;
    uint32_t fid = 0u; char plug[64] = {0};
    se64_mpf_parse_form_token64(rhs, &fid, plug, sizeof(plug));
    if (!fid) return;
    if (st->faction_count == st->faction_cap) {
        uint32_t ncap = st->faction_cap ? st->faction_cap * 2u : 64u;
        if (ncap > SE64_MPF_MAX_FACTIONS) ncap = SE64_MPF_MAX_FACTIONS;
        Se64MpfFactionAlias64 *na = (Se64MpfFactionAlias64 *)realloc(
            st->factions, (size_t)ncap * sizeof(Se64MpfFactionAlias64));
        if (!na) return;
        st->factions = na;
        st->faction_cap = ncap;
    }
    Se64MpfFactionAlias64 *fa = &st->factions[st->faction_count++];
    memset(fa, 0, sizeof(*fa));
    snprintf(fa->alias, sizeof(fa->alias), "%s", alias);
    snprintf(fa->plugin, sizeof(fa->plugin), "%s", plug);
    fa->local_fid = fid;
}

static inline Se64MpfPhysique64 *se64_mpf_get_physique_unlocked64(
    Se64MpfStore64 *st, const char *name, int32_t prio, int create
) {
    for (uint32_t i = 0u; i < st->physique_count; ++i) {
        if (st->physiques[i].used && se64_skse_strcasecmp64(st->physiques[i].name, name) == 0) {
            if (create && prio >= st->physiques[i].priority) return &st->physiques[i];
            if (!create) return &st->physiques[i];
        }
    }
    if (!create || st->physique_count >= SE64_MPF_MAX_PHYSIQUES) return NULL;
    if (st->physique_count == st->physique_cap) {
        uint32_t ncap = st->physique_cap ? st->physique_cap * 2u : 16u;
        if (ncap > SE64_MPF_MAX_PHYSIQUES) ncap = SE64_MPF_MAX_PHYSIQUES;
        Se64MpfPhysique64 *na = (Se64MpfPhysique64 *)realloc(
            st->physiques, (size_t)ncap * sizeof(Se64MpfPhysique64));
        if (!na) return NULL;
        st->physiques = na;
        st->physique_cap = ncap;
    }
    Se64MpfPhysique64 *ph = &st->physiques[st->physique_count++];
    memset(ph, 0, sizeof(*ph));
    ph->used = 1u;
    ph->priority = prio;
    snprintf(ph->name, sizeof(ph->name), "%.63s", name);
    return ph;
}

static inline void se64_mpf_add_rule_unlocked64(
    Se64MpfStore64 *st, Se64MpfRuleScope64 scope, int32_t prio,
    const char *key, const char *val, const char *src_name
) {
    if (st->rule_count >= SE64_MPF_MAX_RULES || !key[0] || !val[0]) return;
    if (st->rule_count == st->rule_cap) {
        uint32_t ncap = st->rule_cap ? st->rule_cap * 2u : 64u;
        if (ncap > SE64_MPF_MAX_RULES) ncap = SE64_MPF_MAX_RULES;
        Se64MpfRule64 *na = (Se64MpfRule64 *)realloc(
            st->rules, (size_t)ncap * sizeof(Se64MpfRule64));
        if (!na) return;
        st->rules = na;
        st->rule_cap = ncap;
    }
    Se64MpfRule64 r;
    memset(&r, 0, sizeof(r));
    r.scope = (uint8_t)scope;
    r.priority = prio;
    r.percent = 100.0f;
    snprintf(r.target, sizeof(r.target), "%.95s", key);
    snprintf(r.source_file, sizeof(r.source_file), "%.63s", src_name ? src_name : "");

    se64_mpf_parse_form_token64(key, &r.form_id, r.plugin, sizeof(r.plugin));
    if (!r.form_id && scope == SE64_MPF_SCOPE_FACTION) {
        (void)se64_mpf_lookup_faction_alias64(st, key, &r.form_id, r.plugin, sizeof(r.plugin));
    }

    char vbuf[192];
    snprintf(vbuf, sizeof(vbuf), "%s", val);
    char *c1 = strchr(vbuf, ',');
    if (c1) {
        *c1 = '\0';
        char *w = se64_skee_trim64(vbuf);
        if (se64_skse_strcasecmp64(w, "auto") == 0) r.weight_auto = 1u;
        else if (se64_skse_strcasecmp64(w, "random") == 0) r.weight_random = 1u;
        else r.weight = strtof(w, NULL);

        char *rest = se64_skee_trim64(c1 + 1);
        char *c2 = strchr(rest, ',');
        if (c2) {
            *c2 = '\0';
            char *pct = se64_skee_trim64(c2 + 1);
            r.percent = strtof(pct, NULL);
        }
        char *ph = se64_skee_trim64(rest);
        if (se64_skse_strcasecmp64(ph, "random") == 0) r.phys_random = 1u;
        snprintf(r.physique, sizeof(r.physique), "%s", ph);
    } else {
        r.weight_auto = 1u;
        snprintf(r.physique, sizeof(r.physique), "%s", se64_skee_trim64(vbuf));
    }
    st->rules[st->rule_count++] = r;
}

static inline void se64_mpf_parse_settings_ini_unlocked64(Se64MpfStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, NULL);
    if (!raw) return;
    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *semi = strchr(p, ';'); if (semi) *semi = '\0';
        char *line = se64_skee_trim64(p);
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = '\0';
            char *k = se64_skee_trim64(line);
            char *v = se64_skee_trim64(eq + 1);
            int b = (se64_skse_strcasecmp64(v, "true") == 0 || strcmp(v, "1") == 0) ? 1 : 0;
            if (se64_skse_strcasecmp64(k, "RandomSeed") == 0 || se64_skse_strcasecmp64(k, "iSeed") == 0) {
                st->random_seed = (uint32_t)strtoul(v, NULL, 10);
            } else if (se64_skse_strcasecmp64(k, "ForceVanillaOutfits") == 0) {
                st->force_vanilla_outfits = (uint8_t)b;
            } else if (se64_skse_strcasecmp64(k, "bEnabled") == 0) {
                st->enabled = (uint8_t)b;
            } else if (se64_skse_strcasecmp64(k, "bApplyWeight") == 0) {
                st->apply_weight = (uint8_t)b;
            } else if (se64_skse_strcasecmp64(k, "bApplyBodyMorphs") == 0) {
                st->apply_body_morphs = (uint8_t)b;
            } else if (se64_skse_strcasecmp64(k, "bApplyFaceMorphs") == 0) {
                st->apply_face_morphs = (uint8_t)b;
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_mpf_parse_factions_ini_unlocked64(Se64MpfStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 2u * 1024u * 1024u, NULL);
    if (!raw) return;
    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *semi = strchr(p, ';'); if (semi) *semi = '\0';
        char *line = se64_skee_trim64(p);
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = '\0';
            se64_mpf_add_faction_alias64(st, se64_skee_trim64(line), se64_skee_trim64(eq + 1));
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_mpf_parse_content_ini_unlocked64(
    Se64MpfStore64 *st, const char *path, const char *leaf_name
) {
    char *raw = se64_skse_read_entire_file64(path, 2u * 1024u * 1024u, NULL);
    if (!raw) return;
    st->ini_files_loaded++;

    /* Pre-scan [Settings] Priority so section ordering does not skew priority */
    int32_t prio = 0;
    {
        char sec[64] = {0};
        char *scan = raw;
        while (*scan) {
            char *eol = scan; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
            char sv = *eol; *eol = '\0';
            char line_copy[256];
            snprintf(line_copy, sizeof(line_copy), "%s", scan);
            *eol = sv;
            char *semi = strchr(line_copy, ';'); if (semi) *semi = '\0';
            char *t = se64_skee_trim64(line_copy);
            if (t[0] == '[') {
                size_t ln = strlen(t);
                if (ln >= 2u && t[ln - 1u] == ']') { t[ln - 1u] = '\0'; ++t; }
                snprintf(sec, sizeof(sec), "%s", se64_skee_trim64(t));
            } else if (se64_skse_strcasecmp64(sec, "Settings") == 0) {
                char *eq = strchr(t, '=');
                if (eq) {
                    *eq = '\0';
                    if (se64_skse_strcasecmp64(se64_skee_trim64(t), "Priority") == 0) {
                        prio = (int32_t)strtol(se64_skee_trim64(eq + 1), NULL, 10);
                    }
                }
            }
            scan = sv ? (eol + 1) : eol;
        }
    }

    char section[96] = {0};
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
                if (strncmp(section, "Physique.", 9) == 0 || strncmp(section, "physique.", 9) == 0) {
                    Se64MpfPhysique64 *ph = se64_mpf_get_physique_unlocked64(st, section + 9, prio, 1);
                    if (ph) {
                        ph->priority = prio;
                        if (se64_skse_strcasecmp64(k, "FaceMorph") == 0) {
                            snprintf(ph->face_morph, sizeof(ph->face_morph), "%.63s", v);
                        } else if (se64_skse_strcasecmp64(k, "BodyMorph") == 0) {
                            snprintf(ph->body_morph, sizeof(ph->body_morph), "%.63s", v);
                        }
                    }
                } else if (se64_skse_strcasecmp64(section, "NPCs") == 0) {
                    se64_mpf_add_rule_unlocked64(st, SE64_MPF_SCOPE_NPC, prio, k, v, leaf_name);
                } else if (se64_skse_strcasecmp64(section, "Factions") == 0) {
                    se64_mpf_add_rule_unlocked64(st, SE64_MPF_SCOPE_FACTION, prio, k, v, leaf_name);
                } else if (se64_skse_strcasecmp64(section, "Races") == 0) {
                    se64_mpf_add_rule_unlocked64(st, SE64_MPF_SCOPE_RACE, prio, k, v, leaf_name);
                }
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_mpf_scan_ini_dir_unlocked64(
    Se64MpfStore64 *st, const char *dir_path, int depth
) {
    if (depth > 3) return;
    DIR *d = opendir(dir_path);
    if (!d) return;
    char names[128][256];
    uint32_t cnt = 0u;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && cnt < 128u) {
        if (ent->d_name[0] == '.') continue;
        snprintf(names[cnt++], sizeof(names[0]), "%s", ent->d_name);
    }
    closedir(d);
    for (uint32_t i = 0u; i + 1u < cnt; ++i) {
        for (uint32_t j = i + 1u; j < cnt; ++j) {
            if (se64_skse_strcasecmp64(names[i], names[j]) > 0) {
                char tmp[256];
                memcpy(tmp, names[i], sizeof(tmp));
                memcpy(names[i], names[j], sizeof(tmp));
                memcpy(names[j], tmp, sizeof(tmp));
            }
        }
    }
    for (uint32_t i = 0u; i < cnt; ++i) {
        char fp[1024];
        snprintf(fp, sizeof(fp), "%.750s/%.250s", dir_path, names[i]);
        struct stat sb;
        if (stat(fp, &sb) != 0) continue;
        if (S_ISDIR(sb.st_mode)) {
            se64_mpf_scan_ini_dir_unlocked64(st, fp, depth + 1);
        } else if (S_ISREG(sb.st_mode)) {
            size_t ln = strlen(names[i]);
            if (ln >= 5u && se64_skse_strcasecmp64(names[i] + ln - 4u, ".ini") == 0) {
                se64_mpf_parse_content_ini_unlocked64(st, fp, names[i]);
            }
        }
    }
}

static inline int se64_mpf_rule_cmp64(const void *pa, const void *pb) {
    const Se64MpfRule64 *a = (const Se64MpfRule64 *)pa;
    const Se64MpfRule64 *b = (const Se64MpfRule64 *)pb;
    if (a->scope != b->scope) return (a->scope < b->scope) ? -1 : 1;
    if (a->priority != b->priority) return (a->priority > b->priority) ? -1 : 1;
    return se64_skse_strcasecmp64(a->source_file, b->source_file);
}

static inline int se64_mpf_init64(Se64MpfStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->enabled = 1u;
    st->apply_weight = 1u;
    st->apply_body_morphs = 1u;
    st->apply_face_morphs = 1u;
    st->random_seed = 1297100337u;

    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    static const char *const kRoots[2] = { "Data", "Mods" };
    for (int i = 0; i < 2; ++i) {
        char p[1024];
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/MPF/factions.ini", st->run_dir, kRoots[i]);
        se64_mpf_parse_factions_ini_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/MPF/settings.ini", st->run_dir, kRoots[i]);
        se64_mpf_parse_settings_ini_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/ModernPhysiqueFramework", st->run_dir, kRoots[i]);
        se64_mpf_scan_ini_dir_unlocked64(st, p, 0);
    }
    if (st->rule_count > 1u) {
        qsort(st->rules, st->rule_count, sizeof(Se64MpfRule64), se64_mpf_rule_cmp64);
    }
    st->initialized = 1u;
    return 0;
}

static inline void se64_mpf_destroy64(Se64MpfStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    free(st->factions);     st->factions = NULL;     st->faction_count = st->faction_cap = 0u;
    free(st->physiques);    st->physiques = NULL;    st->physique_count = st->physique_cap = 0u;
    free(st->rules);        st->rules = NULL;        st->rule_count = st->rule_cap = 0u;
    free(st->applied_fids); st->applied_fids = NULL; st->applied_count = st->applied_cap = 0u;
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

/* ---- Deterministic Actor Application ---- */

static inline int se64_mpf_match_npc_faction64(SeCpu *c, uint64_t npc_va, uint32_t local_fid) {
    if (!c || !npc_va || !local_fid) return 0;
    uint64_t fdata = 0u; uint32_t fcnt = 0u;
    if (!se64_wh_try_load_u64(c, npc_va + SE64_SKSE_OFF_TESNPC_FACTIONS_DATA, &fdata) ||
        !se64_wh_try_load_u32(c, npc_va + SE64_SKSE_OFF_TESNPC_FACTIONS_SIZE, &fcnt) ||
        !fdata || fcnt == 0u) {
        return 0;
    }
    if (fcnt > 256u) fcnt = 256u;
    for (uint32_t i = 0u; i < fcnt; ++i) {
        uint64_t fva = 0u;
        if (!se64_wh_try_load_u64(c, fdata + (uint64_t)i * 16u, &fva) || !fva) continue;
        uint32_t fid = 0u;
        if (se64_wh_try_load_u32(c, fva + SE64_WH_OFF_FORM_ID, &fid)) {
            if (fid == local_fid || (fid & 0x00ffffffu) == (local_fid & 0x00ffffffu)) return 1;
        }
    }
    return 0;
}

static inline int se64_mpf_apply_actor64(
    Se64MpfStore64 *st, Se64SkeeStore64 *skee, SeCpu *c, uint64_t actor_va
) {
    if (!st || !st->initialized || !st->enabled || !c || !actor_va) return 0;
    if (st->rule_count == 0u || st->physique_count == 0u) return 0;

    uint32_t actor_fid = 0u;
    uint64_t npc_va = 0u;
    if (!se64_wh_try_load_u32(c, actor_va + SE64_WH_OFF_FORM_ID, &actor_fid) || !actor_fid) return 0;
    if (!se64_wh_try_load_u64(c, actor_va + SE64_SKSE_OFF_REFR_BASE_OBJ, &npc_va) || !npc_va) return 0;
    uint32_t npc_fid = 0u;
    (void)se64_wh_try_load_u32(c, npc_va + SE64_WH_OFF_FORM_ID, &npc_fid);

    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 0u; i < st->applied_count; ++i) {
        if (st->applied_fids[i] == actor_fid) {
            pthread_mutex_unlock(&st->mu);
            return 0;
        }
    }

    const Se64MpfRule64 *matched = NULL;
    for (uint32_t i = 0u; i < st->rule_count; ++i) {
        const Se64MpfRule64 *r = &st->rules[i];
        if (r->scope == SE64_MPF_SCOPE_NPC && r->form_id != 0u) {
            if ((npc_fid & 0x00ffffffu) == (r->form_id & 0x00ffffffu) ||
                (actor_fid & 0x00ffffffu) == (r->form_id & 0x00ffffffu)) {
                matched = r; break;
            }
        } else if (r->scope == SE64_MPF_SCOPE_FACTION && r->form_id != 0u) {
            if (se64_mpf_match_npc_faction64(c, npc_va, r->form_id)) {
                uint32_t h = se64_mpf_splitmix32_64((npc_fid ? npc_fid : actor_fid) ^ st->random_seed);
                float roll = (float)(h % 10000u) * 0.01f;
                if (roll <= r->percent) { matched = r; break; }
            }
        }
    }
    if (!matched) {
        pthread_mutex_unlock(&st->mu);
        return 0;
    }

    float eff_w = matched->weight;
    uint32_t seed_id = (npc_fid ? npc_fid : actor_fid) ^ st->random_seed;
    if (matched->weight_auto) {
        float cur_w = 50.0f;
        if (se64_wh_try_load_f32(c, npc_va + SE64_SKSE_OFF_TESNPC_WEIGHT, &cur_w) && isfinite(cur_w)) {
            eff_w = cur_w;
        }
    } else if (matched->weight_random) {
        eff_w = (float)(se64_mpf_splitmix32_64(seed_id + 1u) % 101u);
    }
    if (eff_w < 0.0f) eff_w = 0.0f;
    if (eff_w > 100.0f) eff_w = 100.0f;

    const Se64MpfPhysique64 *ph = NULL;
    if (matched->phys_random && st->physique_count > 0u) {
        ph = &st->physiques[se64_mpf_splitmix32_64(seed_id + 2u) % st->physique_count];
    } else {
        for (uint32_t i = 0u; i < st->physique_count; ++i) {
            if (st->physiques[i].used && se64_skse_strcasecmp64(st->physiques[i].name, matched->physique) == 0) {
                ph = &st->physiques[i]; break;
            }
        }
    }
    if (!ph) {
        pthread_mutex_unlock(&st->mu);
        return 0;
    }

    char bm_name[64] = {0};
    snprintf(bm_name, sizeof(bm_name), "%s", ph->body_morph);
    uint8_t do_bm = st->apply_body_morphs;
    uint8_t do_wt = (st->apply_weight && !matched->weight_auto) ? 1u : 0u;

    if (st->applied_count < SE64_MPF_MAX_APPLIED) {
        if (st->applied_count == st->applied_cap) {
            uint32_t ncap = st->applied_cap ? st->applied_cap * 2u : 32u;
            if (ncap > SE64_MPF_MAX_APPLIED) ncap = SE64_MPF_MAX_APPLIED;
            uint32_t *na = (uint32_t *)realloc(st->applied_fids, (size_t)ncap * sizeof(uint32_t));
            if (na) { st->applied_fids = na; st->applied_cap = ncap; }
        }
        if (st->applied_count < st->applied_cap) st->applied_fids[st->applied_count++] = actor_fid;
    }
    st->actors_applied_count++;
    pthread_mutex_unlock(&st->mu);

    if (do_bm && skee && bm_name[0]) {
        (void)se64_skee_set_body_morph64(skee, actor_fid, bm_name, "MPF", eff_w * 0.01f);
    }
    if (do_wt) {
        uint32_t wbits = 0u;
        memcpy(&wbits, &eff_w, 4u);
        (void)se64_skse_write_bytes64(c, npc_va + SE64_SKSE_OFF_TESNPC_WEIGHT, &wbits, 4u);
    }
    return 1;
}

static inline void se64_mpf_step_actors_shared64(
    Se64MpfStore64 *st, Se64SkeeStore64 *skee, SeCpu *c, uint64_t now_ns,
    const Se64WhLightActor64 *snaps, uint32_t scount
) {
    (void)now_ns;
    if (!st || !st->initialized || !st->enabled || st->rule_count == 0u || !c || !snaps) return;
    for (uint32_t i = 0u; i < scount; ++i) {
        if (snaps[i].actor_va) (void)se64_mpf_apply_actor64(st, skee, c, snaps[i].actor_va);
    }
}

static inline void se64_mpf_step_actors64(
    Se64MpfStore64 *st, Se64SkeeStore64 *skee, SeCpu *c, uint64_t now_ns
) {
    (void)now_ns;
    if (!st || !st->initialized || !st->enabled || st->rule_count == 0u || !c) return;
    Se64WhLightActor64 snaps[32];
    uint32_t scount = 0u;
    if (se64_wh_read_active_actors_light64(c, snaps, 32u, &scount) != SE64_WH_OK) return;
    se64_mpf_step_actors_shared64(st, skee, c, now_ns, snaps, scount);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_MPF64_H */
