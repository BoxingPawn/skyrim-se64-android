/* SE64-SKSE64 Native ARM64 FSMP — Faster HDT-SMP (v4.1.1, hdtSMP64.dll) + DynamicHDT Store
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Parses SKSE/Plugins/hdtSkinnedMeshConfigs/configs.json (smp, solver, wind) + XML bone/constraint
 * definitions, steps damped bone-chain & wind physics via NiAVObject::local.translate, and serves
 * all 5 DynamicHDT Papyrus native globals (Reload/Swap/Query/Toggle/Reset).
 */
#ifndef SE64_SKSE_FSMP64_H
#define SE64_SKSE_FSMP64_H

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
    SE64_FSMP_VERSION_CODE = 40101,
    SE64_FSMP_MAX_SYSTEMS  = 64u,
    SE64_FSMP_MAX_BONES    = 32u,
    SE64_FSMP_MAX_BINDS    = 256u,
    SE64_FSMP_MAX_TOGGLES  = 256u,
    SE64_FSMP_MAX_ACTORS   = 16u
};

typedef struct Se64FsmpBoneCfg64 {
    char    name[64];
    float   mass;
    float   linear_damping;
    float   angular_damping;
    float   gravity_factor;
    uint8_t kinematic;
} Se64FsmpBoneCfg64;

typedef struct Se64FsmpSystem64 {
    uint8_t          used;
    char             rel_xml[256];
    uint32_t         constraint_count;
    uint32_t         shape_count;
    Se64FsmpBoneCfg64 bones[SE64_FSMP_MAX_BONES];
    uint32_t         bone_count;
} Se64FsmpSystem64;

typedef struct Se64FsmpBinding64 {
    uint8_t  used;
    uint8_t  persist;
    uint32_t actor_fid;
    uint32_t arma_fid;
    char     old_xml[256];
    char     xml_path[256];
} Se64FsmpBinding64;

typedef struct Se64FsmpBoneState64 {
    uint8_t  used;
    uint8_t  disabled;
    uint32_t actor_fid;
    char     bone_name[64];
    float    base_local[3];
    float    offset[3];
    float    vel[3];
    uint8_t  base_captured;
    /* sksefast2: per-bone NiNode cache (refreshed on root change or every 60 frames) */
    uint64_t cached_actor_va;
    uint64_t cached_root_va;
    uint64_t cached_arena_base;
    uint64_t cached_nva;
    uint32_t cache_age;
} Se64FsmpBoneState64;

typedef struct Se64FsmpStore64 {
    pthread_mutex_t    mu;
    uint8_t            initialized;
    uint8_t            enabled;
    uint8_t            clamp_rotations;
    uint8_t            wind_enabled;
    uint8_t            disable_1p;
    int32_t            max_skeletons;
    int32_t            solver_iters;
    int32_t            min_fps;
    float              erp;
    float              wind_strength;
    float              wind_no_dist;
    float              wind_max_dist;
    uint64_t           last_step_ns;
    uint64_t           bones_stepped;
    uint32_t           reset_count;
    char               run_dir[SE64_SKSE_STOR_MAX_PATH];
    Se64FsmpSystem64   systems[SE64_FSMP_MAX_SYSTEMS];
    uint32_t           system_count;
    Se64FsmpBinding64  bindings[SE64_FSMP_MAX_BINDS];
    uint32_t           binding_count;
    Se64FsmpBoneState64 bone_states[SE64_FSMP_MAX_TOGGLES];
    uint32_t           bone_state_count;
} Se64FsmpStore64;

/* ---- Path & JSON/XML Helpers ---- */

static inline int se64_fsmp_norm_xml_rel64(const char *raw, char *out, size_t out_sz) {
    if (!raw || !raw[0] || !out || out_sz < 16u) return -1;
    char tmp[256];
    size_t j = 0u;
    for (size_t i = 0u; raw[i] && j + 1u < sizeof(tmp); ++i) {
        tmp[j++] = (raw[i] == '\\') ? '/' : raw[i];
    }
    tmp[j] = '\0';
    const char *p = tmp;
    while (*p == '/') ++p;
    if (!p[0] || strstr(p, "..") != NULL || p[0] == '~') return -1;
    snprintf(out, out_sz, "%s", p);
    return 0;
}

static inline int se64_fsmp_resolve_xml_disk64(
    const Se64FsmpStore64 *st, const char *rel, char *abs_out, size_t abs_sz
) {
    static const char *const kPref[4] = {
        "%s/Mods/%s",
        "%s/Data/%s",
        "%s/Mods/SKSE/Plugins/hdtSkinnedMeshConfigs/%s",
        "%s/Data/SKSE/Plugins/hdtSkinnedMeshConfigs/%s"
    };
    for (int i = 0; i < 4; ++i) {
        int wn = snprintf(abs_out, abs_sz, kPref[i], st->run_dir, rel);
        if (wn <= 0 || (size_t)wn >= abs_sz) continue;
        struct stat sb;
        if (stat(abs_out, &sb) == 0 && S_ISREG(sb.st_mode)) return 1;
    }
    return 0;
}

static inline float se64_fsmp_find_json_num64(const char *raw, const char *key, float def_v) {
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(raw, pat);
    if (!p) return def_v;
    const char *c = strchr(p + strlen(pat), ':');
    if (!c) return def_v;
    ++c;
    while (*c && ((unsigned char)*c <= 0x20u)) ++c;
    return strtof(c, NULL);
}

static inline int se64_fsmp_find_json_bool64(const char *raw, const char *key, int def_v) {
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(raw, pat);
    if (!p) return def_v;
    const char *c = strchr(p + strlen(pat), ':');
    if (!c) return def_v;
    ++c;
    while (*c && ((unsigned char)*c <= 0x20u)) ++c;
    if (strncmp(c, "true", 4) == 0 || *c == '1') return 1;
    if (strncmp(c, "false", 5) == 0 || *c == '0') return 0;
    return def_v;
}

static inline void se64_fsmp_parse_configs_json_unlocked64(Se64FsmpStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, NULL);
    if (!raw) return;
    st->clamp_rotations = (uint8_t)se64_fsmp_find_json_bool64(raw, "clampRotations", 1);
    st->disable_1p      = (uint8_t)se64_fsmp_find_json_bool64(raw, "disable1stPersonViewPhysics", 1);
    st->max_skeletons   = (int32_t)se64_fsmp_find_json_num64(raw, "maximumActiveSkeletons", 5.0f);
    st->solver_iters    = (int32_t)se64_fsmp_find_json_num64(raw, "numIterations", 16.0f);
    st->min_fps         = (int32_t)se64_fsmp_find_json_num64(raw, "min-fps", 60.0f);
    st->erp             = se64_fsmp_find_json_num64(raw, "erp", 0.2f);
    st->wind_enabled    = (uint8_t)se64_fsmp_find_json_bool64(raw, "enabled", 1);
    st->wind_strength   = se64_fsmp_find_json_num64(raw, "windStrength", 2.0f);
    st->wind_no_dist    = se64_fsmp_find_json_num64(raw, "distanceForNoWind", 50.0f);
    st->wind_max_dist   = se64_fsmp_find_json_num64(raw, "distanceForMaxWind", 2000.0f);
    free(raw);
}

static inline void se64_fsmp_extract_xml_attr64(
    const char *tag, const char *tag_end, const char *attr, char *out, size_t out_sz
) {
    if (!out || !out_sz) return;
    out[0] = '\0';
    size_t alen = strlen(attr);
    for (const char *p = tag; p + alen + 2 < tag_end; ++p) {
        if ((p == tag || ((unsigned char)p[-1] <= 0x20u || p[-1] == '<')) &&
            tolower((unsigned char)p[0]) == tolower((unsigned char)attr[0])) {
            int eq = 1;
            for (size_t k = 0u; k < alen; ++k) {
                if (tolower((unsigned char)p[k]) != tolower((unsigned char)attr[k])) { eq = 0; break; }
            }
            if (!eq) continue;
            const char *q = p + alen;
            while (q < tag_end && (unsigned char)*q <= 0x20u) ++q;
            if (q >= tag_end || *q != '=') continue;
            ++q;
            while (q < tag_end && (unsigned char)*q <= 0x20u) ++q;
            if (q >= tag_end || (*q != '"' && *q != '\'')) continue;
            char qt = *q++;
            size_t j = 0u;
            while (q < tag_end && *q != qt) {
                if (j + 1u < out_sz) out[j++] = *q;
                ++q;
            }
            out[j] = '\0';
            return;
        }
    }
}

static inline int se64_fsmp_load_xml_unlocked64(
    Se64FsmpStore64 *st, const char *rel_xml, const char *abs_path
) {
    char *raw = se64_skse_read_entire_file64(abs_path, 2u * 1024u * 1024u, NULL);
    if (!raw) return 0;

    Se64FsmpSystem64 *sys = NULL;
    for (uint32_t i = 0u; i < st->system_count; ++i) {
        if (st->systems[i].used && se64_skse_strcasecmp64(st->systems[i].rel_xml, rel_xml) == 0) {
            sys = &st->systems[i];
            break;
        }
    }
    if (!sys) {
        if (st->system_count >= SE64_FSMP_MAX_SYSTEMS) { free(raw); return 0; }
        sys = &st->systems[st->system_count++];
    }
    memset(sys, 0, sizeof(*sys));
    sys->used = 1u;
    snprintf(sys->rel_xml, sizeof(sys->rel_xml), "%s", rel_xml);

    const char *p = raw;
    float cur_mass = 0.0f, cur_ldamp = 0.25f, cur_adamp = 0.25f, cur_grav = 1.0f;
    char cur_bone[64] = {0};
    int in_bone = 0;

    while ((p = strchr(p, '<')) != NULL) {
        const char *gt = strchr(p, '>');
        if (!gt) break;
        if (p[1] == '!' || p[1] == '?') { p = gt + 1; continue; }
        int len = (int)(gt - (p + 1));
        if (len >= 4 && strncmp(p + 1, "bone", 4) == 0 && (p[5] == ' ' || p[5] == '\t' || p[5] == '>')) {
            char nm[64] = {0}, mb[32] = {0};
            se64_fsmp_extract_xml_attr64(p, gt, "name", nm, sizeof(nm));
            if (nm[0] && sys->bone_count < SE64_FSMP_MAX_BONES) {
                snprintf(cur_bone, sizeof(cur_bone), "%s", nm);
                cur_mass = 0.0f; cur_ldamp = 0.25f; cur_adamp = 0.25f; cur_grav = 1.0f;
                se64_fsmp_extract_xml_attr64(p, gt, "mass", mb, sizeof(mb));
                if (mb[0]) cur_mass = strtof(mb, NULL);
                in_bone = (gt[-1] != '/') ? 1 : 0;
                if (!in_bone) {
                    Se64FsmpBoneCfg64 *bc = &sys->bones[sys->bone_count++];
                    snprintf(bc->name, sizeof(bc->name), "%s", cur_bone);
                    bc->mass = cur_mass;
                    bc->linear_damping = cur_ldamp;
                    bc->angular_damping = cur_adamp;
                    bc->gravity_factor = cur_grav;
                    bc->kinematic = (cur_mass <= 0.0001f) ? 1u : 0u;
                }
            }
        } else if (in_bone && len >= 5 && strncmp(p + 1, "/bone", 5) == 0) {
            if (cur_bone[0] && sys->bone_count < SE64_FSMP_MAX_BONES) {
                Se64FsmpBoneCfg64 *bc = &sys->bones[sys->bone_count++];
                snprintf(bc->name, sizeof(bc->name), "%s", cur_bone);
                bc->mass = cur_mass;
                bc->linear_damping = cur_ldamp;
                bc->angular_damping = cur_adamp;
                bc->gravity_factor = cur_grav;
                bc->kinematic = (cur_mass <= 0.0001f) ? 1u : 0u;
            }
            in_bone = 0;
            cur_bone[0] = '\0';
        } else if (in_bone) {
            if (strncmp(p + 1, "mass", 4) == 0 && p[5] == '>') cur_mass = strtof(gt + 1, NULL);
            else if (strncmp(p + 1, "linearDamping", 13) == 0) cur_ldamp = strtof(gt + 1, NULL);
            else if (strncmp(p + 1, "angularDamping", 14) == 0) cur_adamp = strtof(gt + 1, NULL);
            else if (strncmp(p + 1, "gravityFactor", 13) == 0) cur_grav = strtof(gt + 1, NULL);
        } else if (strncmp(p + 1, "generic-constraint", 18) == 0) {
            sys->constraint_count++;
        } else if (strncmp(p + 1, "per-vertex-shape", 16) == 0 ||
                   strncmp(p + 1, "per-triangle-shape", 18) == 0) {
            sys->shape_count++;
        }
        p = gt + 1;
    }
    free(raw);
    return 1;
}

static inline void se64_fsmp_scan_dir_unlocked64(
    Se64FsmpStore64 *st, const char *base_dir, const char *rel_dir
) {
    DIR *d = opendir(base_dir);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        size_t ln = strlen(ent->d_name);
        if (ln >= 5u && se64_skse_strcasecmp64(ent->d_name + ln - 4u, ".xml") == 0) {
            char abs[1024], rel[256];
            snprintf(abs, sizeof(abs), "%.750s/%.250s", base_dir, ent->d_name);
            snprintf(rel, sizeof(rel), "%.120s/%.120s", rel_dir, ent->d_name);
            (void)se64_fsmp_load_xml_unlocked64(st, rel, abs);
        }
    }
    closedir(d);
}

static inline int se64_fsmp_init64(Se64FsmpStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    const char *e = getenv("SE64_FSMP");
    st->enabled = (e && strcmp(e, "0") == 0) ? 0u : 1u;
    st->wind_enabled = 1u;
    st->wind_strength = 2.0f;
    st->max_skeletons = 5;
    st->solver_iters = 16;
    st->min_fps = 60;
    st->erp = 0.2f;

    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    static const char *const kRoots[2] = { "Data", "Mods" };
    for (int i = 0; i < 2; ++i) {
        char jp[1024], xml_dir[1024];
        snprintf(jp, sizeof(jp), "%s/%s/SKSE/Plugins/hdtSkinnedMeshConfigs/configs.json", st->run_dir, kRoots[i]);
        se64_fsmp_parse_configs_json_unlocked64(st, jp);
        snprintf(jp, sizeof(jp), "%s/%s/SKSE/Plugins/hdtSMP64/configs.json", st->run_dir, kRoots[i]);
        se64_fsmp_parse_configs_json_unlocked64(st, jp);
        snprintf(xml_dir, sizeof(xml_dir), "%s/%s/SKSE/Plugins/hdtSkinnedMeshConfigs", st->run_dir, kRoots[i]);
        se64_fsmp_scan_dir_unlocked64(st, xml_dir, "SKSE/Plugins/hdtSkinnedMeshConfigs");
    }
    st->initialized = 1u;
    return 0;
}

static inline void se64_fsmp_destroy64(Se64FsmpStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

/* ---- DynamicHDT 5 Native Backends ---- */

static inline int se64_fsmp_reload_physics_file64(
    Se64FsmpStore64 *st, uint32_t actor_fid, uint32_t arma_fid,
    const char *raw_xml, int persist, int verbose
) {
    (void)verbose;
    if (!st || !st->initialized || !actor_fid) return 0;
    char rel[256], abs[1024];
    if (se64_fsmp_norm_xml_rel64(raw_xml, rel, sizeof(rel)) != 0) return 0;
    if (!se64_fsmp_resolve_xml_disk64(st, rel, abs, sizeof(abs))) return 0;

    pthread_mutex_lock(&st->mu);
    int loaded = se64_fsmp_load_xml_unlocked64(st, rel, abs);
    if (loaded) {
        Se64FsmpBinding64 *b = NULL;
        for (uint32_t i = 0u; i < st->binding_count; ++i) {
            if (st->bindings[i].used && st->bindings[i].actor_fid == actor_fid &&
                st->bindings[i].arma_fid == arma_fid) {
                b = &st->bindings[i]; break;
            }
        }
        if (!b && st->binding_count < SE64_FSMP_MAX_BINDS) {
            b = &st->bindings[st->binding_count++];
        }
        if (b) {
            memset(b, 0, sizeof(*b));
            b->used = 1u;
            b->persist = persist ? 1u : 0u;
            b->actor_fid = actor_fid;
            b->arma_fid = arma_fid;
            snprintf(b->xml_path, sizeof(b->xml_path), "%s", rel);
        }
    }
    pthread_mutex_unlock(&st->mu);
    return loaded;
}

static inline int se64_fsmp_swap_physics_file64(
    Se64FsmpStore64 *st, uint32_t actor_fid, const char *raw_old,
    const char *raw_new, int persist, int verbose
) {
    (void)verbose;
    if (!st || !st->initialized || !actor_fid) return 0;
    char old_rel[256], new_rel[256], abs[1024];
    if (se64_fsmp_norm_xml_rel64(raw_old, old_rel, sizeof(old_rel)) != 0 ||
        se64_fsmp_norm_xml_rel64(raw_new, new_rel, sizeof(new_rel)) != 0) {
        return 0;
    }
    if (!se64_fsmp_resolve_xml_disk64(st, new_rel, abs, sizeof(abs))) return 0;

    pthread_mutex_lock(&st->mu);
    int loaded = se64_fsmp_load_xml_unlocked64(st, new_rel, abs);
    int swapped = 0;
    if (loaded) {
        for (uint32_t i = 0u; i < st->binding_count; ++i) {
            Se64FsmpBinding64 *b = &st->bindings[i];
            if (!b->used || b->actor_fid != actor_fid) continue;
            if (se64_skse_strcasecmp64(b->xml_path, old_rel) == 0 ||
                se64_skse_strcasecmp64(b->old_xml, old_rel) == 0) {
                if (!b->old_xml[0]) snprintf(b->old_xml, sizeof(b->old_xml), "%s", b->xml_path);
                snprintf(b->xml_path, sizeof(b->xml_path), "%s", new_rel);
                b->persist = persist ? 1u : 0u;
                swapped = 1;
            }
        }
        if (!swapped && st->binding_count < SE64_FSMP_MAX_BINDS) {
            Se64FsmpBinding64 *b = &st->bindings[st->binding_count++];
            memset(b, 0, sizeof(*b));
            b->used = 1u;
            b->persist = persist ? 1u : 0u;
            b->actor_fid = actor_fid;
            snprintf(b->old_xml, sizeof(b->old_xml), "%s", old_rel);
            snprintf(b->xml_path, sizeof(b->xml_path), "%s", new_rel);
            swapped = 1;
        }
    }
    pthread_mutex_unlock(&st->mu);
    return swapped;
}

static inline int se64_fsmp_query_current_physics_file64(
    Se64FsmpStore64 *st, uint32_t actor_fid, uint32_t arma_fid,
    int full_path, char *out, size_t out_sz
) {
    if (!out || !out_sz) return 0;
    out[0] = '\0';
    if (!st || !st->initialized || !actor_fid) return 0;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 0u; i < st->binding_count; ++i) {
        const Se64FsmpBinding64 *b = &st->bindings[i];
        if (!b->used || b->actor_fid != actor_fid) continue;
        if (arma_fid != 0u && b->arma_fid != arma_fid) continue;
        if (full_path) {
            snprintf(out, out_sz, "%s/Mods/%s", st->run_dir, b->xml_path);
        } else {
            snprintf(out, out_sz, "%s", b->xml_path);
        }
        pthread_mutex_unlock(&st->mu);
        return 1;
    }
    pthread_mutex_unlock(&st->mu);
    return 0;
}

static inline void se64_fsmp_toggle_physics64(
    Se64FsmpStore64 *st, uint32_t actor_fid, const char *const *bone_names,
    uint32_t count, int on, uint8_t *prev_out
) {
    if (!st || !st->initialized || !prev_out) return;
    pthread_mutex_lock(&st->mu);
    for (uint32_t bi = 0u; bi < count; ++bi) {
        const char *bn = (bone_names && bone_names[bi]) ? bone_names[bi] : "";
        prev_out[bi] = 0u;
        if (!bn[0] || !actor_fid) continue;
        Se64FsmpBoneState64 *bs = NULL;
        for (uint32_t i = 0u; i < st->bone_state_count; ++i) {
            if (st->bone_states[i].used && st->bone_states[i].actor_fid == actor_fid &&
                se64_skse_strcasecmp64(st->bone_states[i].bone_name, bn) == 0) {
                bs = &st->bone_states[i]; break;
            }
        }
        if (bs) {
            prev_out[bi] = bs->disabled ? 0u : 1u;
            bs->disabled = on ? 0u : 1u;
        } else {
            /* Dynamic if known in any parsed XML system, else false */
            int in_sys = 0;
            for (uint32_t si = 0u; si < st->system_count && !in_sys; ++si) {
                for (uint32_t k = 0u; k < st->systems[si].bone_count; ++k) {
                    if (se64_skse_strcasecmp64(st->systems[si].bones[k].name, bn) == 0) {
                        in_sys = st->systems[si].bones[k].kinematic ? 0 : 1;
                        break;
                    }
                }
            }
            prev_out[bi] = in_sys ? 1u : 0u;
            if (in_sys && st->bone_state_count < SE64_FSMP_MAX_TOGGLES) {
                bs = &st->bone_states[st->bone_state_count++];
                memset(bs, 0, sizeof(*bs));
                bs->used = 1u;
                bs->actor_fid = actor_fid;
                bs->disabled = on ? 0u : 1u;
                snprintf(bs->bone_name, sizeof(bs->bone_name), "%s", bn);
            }
        }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_fsmp_reset_physics64(Se64FsmpStore64 *st, uint32_t actor_fid, int full) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 0u; i < st->bone_state_count; ++i) {
        Se64FsmpBoneState64 *bs = &st->bone_states[i];
        if (!bs->used) continue;
        if (actor_fid && bs->actor_fid != actor_fid) continue;
        memset(bs->vel, 0, sizeof(bs->vel));
        if (full) {
            memset(bs->offset, 0, sizeof(bs->offset));
            bs->base_captured = 0u;
        }
    }
    st->reset_count++;
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_fsmp_step_frame_shared64(
    Se64FsmpStore64 *st, Se64SkseScaleformCtx64 *arena, SeCpu *c, uint64_t now_ns,
    uint64_t player_va, const Se64WhLightActor64 *snaps, uint32_t scount
) {
    if (!st || !st->initialized || !st->enabled || st->system_count == 0u || st->binding_count == 0u) return;
    if (!arena || !c || c->error != SE_OK || c->r[4] < 0x1000u + 256u) return;

    float dt = 0.016f;
    if (now_ns != 0u && st->last_step_ns != 0u && now_ns > st->last_step_ns) {
        dt = (float)((double)(now_ns - st->last_step_ns) * 1e-9);
    }
    st->last_step_ns = now_ns;
    if (dt < 0.004f) dt = 0.004f;
    if (dt > 0.033f) dt = 0.033f;

    uint32_t player_fid = 0u;
    if (player_va) (void)se64_wh_try_load_u32(c, player_va + SE64_WH_OFF_FORM_ID, &player_fid);

    pthread_mutex_lock(&st->mu);
    float wind_x = st->wind_enabled ? (st->wind_strength * 0.15f * sinf((float)((now_ns / 100000000ULL) & 0xffu) * 0.25f)) : 0.0f;
    for (uint32_t bi = 0u; bi < st->binding_count; ++bi) {
        const Se64FsmpBinding64 *bd = &st->bindings[bi];
        if (!bd->used) continue;
        uint64_t ava = 0u;
        if (player_va && (player_fid == bd->actor_fid || (bd->actor_fid == 0x14u && player_fid == 0x14u))) {
            ava = player_va;
        }
        for (uint32_t ai = 0u; !ava && ai < scount; ++ai) {
            if (snaps[ai].form_id == bd->actor_fid) ava = snaps[ai].actor_va;
        }
        if (!ava) continue;

        const Se64FsmpSystem64 *sys = NULL;
        for (uint32_t si = 0u; si < st->system_count; ++si) {
            if (st->systems[si].used && se64_skse_strcasecmp64(st->systems[si].rel_xml, bd->xml_path) == 0) {
                sys = &st->systems[si]; break;
            }
        }
        if (!sys) continue;

        /* Call GetCurrent3D ONCE per binding instead of once per bone */
        uint64_t root_va = se64_skee_get_root_3d_ctx64(c, ava);
        if (!root_va) continue;

        for (uint32_t k = 0u; k < sys->bone_count; ++k) {
            const Se64FsmpBoneCfg64 *bc = &sys->bones[k];
            if (bc->kinematic || bc->mass <= 0.0001f) continue;

            Se64FsmpBoneState64 *bs = NULL;
            for (uint32_t ti = 0u; ti < st->bone_state_count; ++ti) {
                if (st->bone_states[ti].used && st->bone_states[ti].actor_fid == bd->actor_fid &&
                    se64_skse_strcasecmp64(st->bone_states[ti].bone_name, bc->name) == 0) {
                    bs = &st->bone_states[ti]; break;
                }
            }
            if (!bs && st->bone_state_count < SE64_FSMP_MAX_TOGGLES) {
                bs = &st->bone_states[st->bone_state_count++];
                memset(bs, 0, sizeof(*bs));
                bs->used = 1u;
                bs->actor_fid = bd->actor_fid;
                memcpy(bs->bone_name, bc->name, sizeof(bs->bone_name));
                bs->bone_name[sizeof(bs->bone_name) - 1u] = '\0';
            }
            if (!bs || bs->disabled) continue;

            uint64_t nva = bs->cached_nva;
            if (!nva || bs->cached_actor_va != ava || bs->cached_root_va != root_va ||
                bs->cached_arena_base != arena->guest_arena_base || ++bs->cache_age >= 60u) {
                nva = se64_skee_find_ni_node_from_root64(arena, c, root_va, bc->name);
                bs->cached_actor_va = ava;
                bs->cached_root_va = root_va;
                bs->cached_arena_base = arena->guest_arena_base;
                bs->cached_nva = nva;
                bs->cache_age = 0u;
            }
            if (!nva) continue;
            if (!bs->base_captured) {
                (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_LOCAL_TRANS + 0u, &bs->base_local[0]);
                (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_LOCAL_TRANS + 4u, &bs->base_local[1]);
                (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_LOCAL_TRANS + 8u, &bs->base_local[2]);
                bs->base_captured = 1u;
            }
            float prev0 = bs->offset[0], prev1 = bs->offset[1], prev2 = bs->offset[2];
            float damp = 1.0f - bc->linear_damping * dt;
            if (damp < 0.5f) damp = 0.5f;
            bs->vel[0] = bs->vel[0] * damp + (wind_x - 8.0f * bs->offset[0]) * dt;
            bs->vel[2] = bs->vel[2] * damp + (-0.5f * bc->gravity_factor - 8.0f * bs->offset[2]) * dt;
            for (int ax = 0; ax < 3; ++ax) {
                bs->offset[ax] += bs->vel[ax] * dt;
                if (bs->offset[ax] > 2.5f) bs->offset[ax] = 2.5f;
                if (bs->offset[ax] < -2.5f) bs->offset[ax] = -2.5f;
            }
            if (fabsf(bs->offset[0] - prev0) < 1e-5f && fabsf(bs->offset[1] - prev1) < 1e-5f &&
                fabsf(bs->offset[2] - prev2) < 1e-5f && fabsf(bs->vel[0]) < 1e-4f && fabsf(bs->vel[2]) < 1e-4f) {
                continue;
            }
            for (int ax = 0; ax < 3; ++ax) {
                float nv = bs->base_local[ax] + bs->offset[ax];
                uint32_t bits = 0u;
                memcpy(&bits, &nv, 4u);
                (void)se64_coop_try_store_u32(c, nva + SE64_SKSE_OFF_NIAVOBJ_LOCAL_TRANS + (uint64_t)ax * 4u, bits);
            }
            se64_skee_call_update_world64(arena, c, nva);
            st->bones_stepped++;
        }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_fsmp_step_frame64(
    Se64FsmpStore64 *st, Se64SkseScaleformCtx64 *arena, SeCpu *c, uint64_t now_ns
) {
    if (!st || !st->initialized || !st->enabled || st->system_count == 0u || st->binding_count == 0u) return;
    if (!arena || !c || c->error != SE_OK || c->r[4] < 0x1000u + 256u) return;
    uint64_t player_va = 0u;
    (void)se64_wh_try_load_u64(c, SE64_WH_VA_THE_PLAYER, &player_va);
    Se64WhLightActor64 snaps[SE64_FSMP_MAX_ACTORS];
    uint32_t scount = 0u;
    (void)se64_wh_read_active_actors_light64(c, snaps, SE64_FSMP_MAX_ACTORS, &scount);
    se64_fsmp_step_frame_shared64(st, arena, c, now_ns, player_va, snaps, scount);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_FSMP64_H */
