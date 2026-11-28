/* SE64-SKSE64 Native ARM64 CBPC Physics with Collisions (v1.7.3, cbp.dll)
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Parses CBPCSystem.ini, CBPCMasterConfig*.txt, CBPConfig*.txt, CBPCollisionConfig*.txt
 * from <runDir>/Mods|Data/SKSE/Plugins/ and steps damped spring physics + sphere-sphere
 * hand/body collisions against live loaded actors' NiAVObject bones per frame.
 */
#ifndef SE64_SKSE_CBPC64_H
#define SE64_SKSE_CBPC64_H

#include "se64_skse_skee64.h"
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
    SE64_CBPC_MAX_ALIASES       = 32u,
    SE64_CBPC_MAX_MAP_NODES     = 64u,
    SE64_CBPC_MAX_COL_NODES     = 64u,
    SE64_CBPC_MAX_SPHERES       = 4u,
    SE64_CBPC_MAX_ACTORS        = 24u,
    SE64_CBPC_MAX_BONES         = 16u
};

typedef struct Se64CbpcAliasCfg64 {
    uint8_t used;
    char    name[32];
    float   stiffness;
    float   stiffness2;
    float   damping;
    float   max_off[3];
    float   min_off[3];
    float   linear[3];
    float   gravity_bias;
    float   gravity_corr;
    float   timetick;
    float   time_step;
    float   col_mult;
} Se64CbpcAliasCfg64;

typedef struct Se64CbpcMapNode64 {
    uint8_t used;
    char    node_name[64];
    char    alias[32];
    uint8_t require_female;
    uint8_t require_player;
} Se64CbpcMapNode64;

typedef struct Se64CbpcSphere64 {
    float off[3];
    float radius;
} Se64CbpcSphere64;

typedef struct Se64CbpcColNode64 {
    uint8_t          used;
    uint8_t          is_affected;
    uint8_t          is_collider;
    char             node_name[64];
    Se64CbpcSphere64 spheres[SE64_CBPC_MAX_SPHERES];
    uint32_t         sphere_count;
} Se64CbpcColNode64;

typedef struct Se64CbpcBoneSim64 {
    uint8_t active;
    float   base_local[3];
    float   offset[3];
    float   vel[3];
    float   last_world[3];
} Se64CbpcBoneSim64;

typedef struct Se64CbpcActorSim64 {
    uint8_t           used;
    uint32_t          form_id;
    /* sksefast: per-(actor, root_3d) NiNode cache (refreshed on root change or every 60 frames) */
    uint64_t          cached_actor_va;
    uint64_t          cached_root_va;
    uint64_t          cached_arena_base;
    uint32_t          cache_age;
    uint8_t           col_valid[SE64_CBPC_MAX_COL_NODES];
    uint64_t          col_nva[SE64_CBPC_MAX_COL_NODES];
    uint8_t           bone_valid[SE64_CBPC_MAX_BONES];
    uint64_t          bone_nva[SE64_CBPC_MAX_BONES];
    Se64CbpcBoneSim64 bones[SE64_CBPC_MAX_BONES];
} Se64CbpcActorSim64;

typedef struct Se64CbpcStore64 {
    pthread_mutex_t     mu;
    uint8_t             initialized;
    uint8_t             enabled;
    uint8_t             active_config;
    uint8_t             male_physics;
    uint32_t            skip_frames;
    float               actor_distance;
    float               actor_bounce_distance;
    char                run_dir[SE64_SKSE_STOR_MAX_PATH];

    Se64CbpcAliasCfg64  aliases[SE64_CBPC_MAX_ALIASES];
    uint32_t            alias_count;
    Se64CbpcMapNode64   map_nodes[SE64_CBPC_MAX_MAP_NODES];
    uint32_t            map_count;
    Se64CbpcColNode64   col_nodes[SE64_CBPC_MAX_COL_NODES];
    uint32_t            col_count;

    Se64CbpcActorSim64  actors[SE64_CBPC_MAX_ACTORS];
    uint64_t            last_step_ns;
    uint32_t            frame_counter;
    uint64_t            bones_stepped;
} Se64CbpcStore64;

static inline Se64CbpcAliasCfg64 *se64_cbpc_get_alias_unlocked64(
    Se64CbpcStore64 *st, const char *name, int create
) {
    for (uint32_t i = 0u; i < st->alias_count; ++i) {
        if (st->aliases[i].used && se64_skse_strcasecmp64(st->aliases[i].name, name) == 0) {
            return &st->aliases[i];
        }
    }
    if (!create || st->alias_count >= SE64_CBPC_MAX_ALIASES) return NULL;
    Se64CbpcAliasCfg64 *a = &st->aliases[st->alias_count++];
    memset(a, 0, sizeof(*a));
    a->used = 1u;
    snprintf(a->name, sizeof(a->name), "%s", name);
    a->stiffness = 0.04f; a->stiffness2 = 0.01f; a->damping = 0.15f;
    a->max_off[0] = a->max_off[1] = a->max_off[2] = 3.0f;
    a->min_off[0] = a->min_off[1] = a->min_off[2] = -3.0f;
    a->linear[0] = a->linear[1] = a->linear[2] = 1.0f;
    a->timetick = 13.33f; a->time_step = 0.8f; a->col_mult = 1.0f;
    return a;
}

static inline Se64CbpcColNode64 *se64_cbpc_get_col_unlocked64(
    Se64CbpcStore64 *st, const char *node_name, int create
) {
    for (uint32_t i = 0u; i < st->col_count; ++i) {
        if (st->col_nodes[i].used &&
            se64_skse_strcasecmp64(st->col_nodes[i].node_name, node_name) == 0) {
            return &st->col_nodes[i];
        }
    }
    if (!create || st->col_count >= SE64_CBPC_MAX_COL_NODES) return NULL;
    Se64CbpcColNode64 *cn = &st->col_nodes[st->col_count++];
    memset(cn, 0, sizeof(*cn));
    cn->used = 1u;
    snprintf(cn->node_name, sizeof(cn->node_name), "%s", node_name);
    return cn;
}

static inline void se64_cbpc_strip_comment64(char *s) {
    char *h = strchr(s, '#');
    if (h) *h = '\0';
}

static inline void se64_cbpc_parse_system_ini_unlocked64(Se64CbpcStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, NULL);
    if (!raw) return;
    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        se64_cbpc_strip_comment64(p);
        char *line = se64_skee_trim64(p);
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = '\0';
            char *k = se64_skee_trim64(line);
            char *v = se64_skee_trim64(eq + 1);
            if (se64_skse_strcasecmp64(k, "SkipFrames") == 0) {
                int sf = (int)strtol(v, NULL, 10);
                if (sf >= 0 && sf <= 16) st->skip_frames = (uint32_t)sf;
            } else if (se64_skse_strcasecmp64(k, "ActorDistance") == 0) {
                float d = strtof(v, NULL); if (d > 64.0f) st->actor_distance = d;
            } else if (se64_skse_strcasecmp64(k, "ActorBounceDistance") == 0) {
                float d = strtof(v, NULL); if (d > 64.0f) st->actor_bounce_distance = d;
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_cbpc_parse_master_unlocked64(Se64CbpcStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 512u * 1024u, NULL);
    if (!raw) return;
    st->active_config = 1u;
    int in_settings = 0, in_map = 0;
    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        se64_cbpc_strip_comment64(p);
        char *line = se64_skee_trim64(p);
        if (line[0] == '[') {
            in_settings = (se64_skse_strcasecmp64(line, "[Settings]") == 0);
            in_map      = (se64_skse_strcasecmp64(line, "[ConfigMap]") == 0);
        } else if (line[0]) {
            if (in_settings) {
                char *eq = strchr(line, '=');
                if (eq) {
                    *eq = '\0';
                    char *k = se64_skee_trim64(line);
                    char *v = se64_skee_trim64(eq + 1);
                    if (se64_skse_strcasecmp64(k, "MalePhysics") == 0) {
                        st->male_physics = (strtol(v, NULL, 10) != 0) ? 1u : 0u;
                    }
                }
            } else if (in_map) {
                char *eq1 = strchr(line, '=');
                if (eq1 && st->map_count < SE64_CBPC_MAX_MAP_NODES) {
                    *eq1 = '\0';
                    char *nname = se64_skee_trim64(line);
                    char *rest = se64_skee_trim64(eq1 + 1);
                    char *eq2 = strchr(rest, '=');
                    char *cond = (char *)"";
                    if (eq2) { *eq2 = '\0'; cond = se64_skee_trim64(eq2 + 1); }
                    char *alias = se64_skee_trim64(rest);
                    if (nname[0] && alias[0]) {
                        Se64CbpcMapNode64 *mn = NULL;
                        for (uint32_t i = 0u; i < st->map_count; ++i) {
                            if (se64_skse_strcasecmp64(st->map_nodes[i].node_name, nname) == 0) {
                                mn = &st->map_nodes[i]; break;
                            }
                        }
                        if (!mn) mn = &st->map_nodes[st->map_count++];
                        memset(mn, 0, sizeof(*mn));
                        mn->used = 1u;
                        snprintf(mn->node_name, sizeof(mn->node_name), "%s", nname);
                        snprintf(mn->alias, sizeof(mn->alias), "%s", alias);
                        if (strstr(cond, "IsFemale") != NULL) mn->require_female = 1u;
                        if (strstr(cond, "IsPlayer") != NULL && strstr(cond, "Teammate") == NULL) {
                            mn->require_player = 1u;
                        }
                        (void)se64_cbpc_get_alias_unlocked64(st, alias, 1);
                    }
                }
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_cbpc_parse_bounce_unlocked64(Se64CbpcStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 512u * 1024u, NULL);
    if (!raw) return;
    /* Skip conditioned secondary files in this loader unless base default absent */
    if (strstr(raw, "Conditions") != NULL && st->alias_count > 0u) {
        /* Still read params if no base aliases parsed yet */
        char *p0 = raw; int has_cond = 0;
        while (*p0 && !has_cond) {
            if (strncmp(p0, "Conditions", 10) == 0) has_cond = 1;
            while (*p0 && *p0 != '\n') ++p0;
            if (*p0 == '\n') ++p0;
        }
        if (has_cond && st->map_count > 0u) { free(raw); return; }
    }
    st->active_config = 1u;
    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        se64_cbpc_strip_comment64(p);
        char *line = se64_skee_trim64(p);
        char *dot = strchr(line, '.');
        if (dot) {
            *dot = '\0';
            char *aname = se64_skee_trim64(line);
            char *rest = se64_skee_trim64(dot + 1);
            char *sp = rest;
            while (*sp && (unsigned char)*sp > 0x20u && *sp != '=') ++sp;
            if (*sp) {
                *sp = '\0';
                char *prop = rest;
                char *valp = sp + 1;
                while (*valp && ((unsigned char)*valp <= 0x20u || *valp == '=')) ++valp;
                float fv = strtof(valp, NULL);
                Se64CbpcAliasCfg64 *a = se64_cbpc_get_alias_unlocked64(st, aname, 1);
                if (a) {
                    if (se64_skse_strcasecmp64(prop, "stiffness") == 0) a->stiffness = fv;
                    else if (se64_skse_strcasecmp64(prop, "stiffness2") == 0) a->stiffness2 = fv;
                    else if (se64_skse_strcasecmp64(prop, "damping") == 0) a->damping = fv;
                    else if (se64_skse_strcasecmp64(prop, "Xmaxoffset") == 0) a->max_off[0] = fv;
                    else if (se64_skse_strcasecmp64(prop, "Ymaxoffset") == 0) a->max_off[1] = fv;
                    else if (se64_skse_strcasecmp64(prop, "Zmaxoffset") == 0) a->max_off[2] = fv;
                    else if (se64_skse_strcasecmp64(prop, "Xminoffset") == 0) a->min_off[0] = fv;
                    else if (se64_skse_strcasecmp64(prop, "Yminoffset") == 0) a->min_off[1] = fv;
                    else if (se64_skse_strcasecmp64(prop, "Zminoffset") == 0) a->min_off[2] = fv;
                    else if (se64_skse_strcasecmp64(prop, "linearX") == 0) a->linear[0] = fv;
                    else if (se64_skse_strcasecmp64(prop, "linearY") == 0) a->linear[1] = fv;
                    else if (se64_skse_strcasecmp64(prop, "linearZ") == 0) a->linear[2] = fv;
                    else if (se64_skse_strcasecmp64(prop, "gravitybias") == 0) a->gravity_bias = fv;
                    else if (se64_skse_strcasecmp64(prop, "gravitycorrection") == 0) a->gravity_corr = fv;
                    else if (se64_skse_strcasecmp64(prop, "timetick") == 0) a->timetick = fv;
                    else if (se64_skse_strcasecmp64(prop, "timeStep") == 0) a->time_step = fv;
                    else if (se64_skse_strcasecmp64(prop, "collisionMultipler") == 0) a->col_mult = fv;
                }
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_cbpc_parse_collision_unlocked64(Se64CbpcStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 512u * 1024u, NULL);
    if (!raw) return;
    char section[96] = {0};
    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        se64_cbpc_strip_comment64(p);
        char *line = se64_skee_trim64(p);
        if (line[0] == '[') {
            size_t ln = strlen(line);
            if (ln >= 2u && line[ln - 1u] == ']') { line[ln - 1u] = '\0'; ++line; }
            snprintf(section, sizeof(section), "%s", se64_skee_trim64(line));
        } else if (line[0]) {
            if (se64_skse_strcasecmp64(section, "AffectedNodes") == 0 ||
                se64_skse_strcasecmp64(section, "ColliderNodes") == 0) {
                char *par = strchr(line, '(');
                if (par) *par = '\0';
                char *nm = se64_skee_trim64(line);
                if (nm[0]) {
                    Se64CbpcColNode64 *cn = se64_cbpc_get_col_unlocked64(st, nm, 1);
                    if (cn) {
                        if (se64_skse_strcasecmp64(section, "AffectedNodes") == 0) cn->is_affected = 1u;
                        else cn->is_collider = 1u;
                    }
                }
            } else if (section[0] &&
                       se64_skse_strcasecmp64(section, "ExtraOptions") != 0 &&
                       se64_skse_strcasecmp64(section, "PlayerNodes") != 0) {
                /* Weight-0 sphere list up to '|' or '&' */
                Se64CbpcColNode64 *cn = se64_cbpc_get_col_unlocked64(st, section, 0);
                if (cn) {
                    char *bar = strchr(line, '|');
                    if (bar) *bar = '\0';
                    char *tok = line;
                    while (tok && *tok && cn->sphere_count < SE64_CBPC_MAX_SPHERES) {
                        char *amp = strchr(tok, '&');
                        if (amp) *amp = '\0';
                        char *ep = NULL;
                        float x = strtof(tok, &ep);
                        if (ep && *ep == ',') {
                            float y = strtof(ep + 1, &ep);
                            if (ep && *ep == ',') {
                                float z = strtof(ep + 1, &ep);
                                if (ep && *ep == ',') {
                                    float r = strtof(ep + 1, &ep);
                                    if (r > 0.0f) {
                                        Se64CbpcSphere64 *sp = &cn->spheres[cn->sphere_count++];
                                        sp->off[0] = x; sp->off[1] = y; sp->off[2] = z; sp->radius = r;
                                    }
                                }
                            }
                        }
                        tok = amp ? (amp + 1) : NULL;
                    }
                }
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline int se64_cbpc_starts_ci64(const char *s, const char *pfx) {
    if (!s || !pfx) return 0;
    while (*pfx) {
        if (!*s || tolower((unsigned char)*s) != tolower((unsigned char)*pfx)) return 0;
        ++s; ++pfx;
    }
    return 1;
}

static inline void se64_cbpc_scan_plugins_dir_unlocked64(Se64CbpcStore64 *st, const char *dir_path) {
    char ini_p[1024];
    snprintf(ini_p, sizeof(ini_p), "%s/CBPCSystem.ini", dir_path);
    se64_cbpc_parse_system_ini_unlocked64(st, ini_p);

    DIR *d = opendir(dir_path);
    if (!d) return;
    /* Pass 1: MasterConfig -> Pass 2: CBPConfig -> Pass 3: CBPCollisionConfig */
    char files[128][256];
    uint32_t fcnt = 0u;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && fcnt < 128u) {
        if (ent->d_name[0] == '.') continue;
        snprintf(files[fcnt++], sizeof(files[0]), "%s", ent->d_name);
    }
    closedir(d);

    for (uint32_t pass = 0u; pass < 3u; ++pass) {
        for (uint32_t i = 0u; i < fcnt; ++i) {
            char full[1024];
            size_t fl = strlen(files[i]);
            if (fl < 5u || se64_skse_strcasecmp64(files[i] + fl - 4u, ".txt") != 0) continue;
            snprintf(full, sizeof(full), "%s/%s", dir_path, files[i]);
            if (pass == 0u && se64_cbpc_starts_ci64(files[i], "CBPCMasterConfig")) {
                se64_cbpc_parse_master_unlocked64(st, full);
            } else if (pass == 1u && se64_cbpc_starts_ci64(files[i], "CBPConfig")) {
                se64_cbpc_parse_bounce_unlocked64(st, full);
            } else if (pass == 2u && se64_cbpc_starts_ci64(files[i], "CBPCollisionConfig")) {
                se64_cbpc_parse_collision_unlocked64(st, full);
            }
        }
    }
}

static inline int se64_cbpc_init64(Se64CbpcStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    const char *e = getenv("SE64_CBPC");
    st->enabled = (e && strcmp(e, "0") == 0) ? 0u : 1u;
    st->actor_distance = 1024.0f;
    st->actor_bounce_distance = 2048.0f;

    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    char p1[1024], p2[1024];
    snprintf(p1, sizeof(p1), "%s/Data/SKSE/Plugins", st->run_dir);
    se64_cbpc_scan_plugins_dir_unlocked64(st, p1);
    snprintf(p2, sizeof(p2), "%s/Mods/SKSE/Plugins", st->run_dir);
    se64_cbpc_scan_plugins_dir_unlocked64(st, p2);
    st->initialized = 1u;
    return 0;
}

static inline void se64_cbpc_destroy64(Se64CbpcStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    st->initialized = 0u;
    st->active_config = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline void se64_cbpc_step_frame_shared64(
    Se64CbpcStore64 *st, Se64SkseScaleformCtx64 *arena, SeCpu *c, uint64_t now_ns,
    uint64_t player_va, const Se64WhLightActor64 *snaps, uint32_t scount
) {
    if (!st || !st->initialized || !st->enabled || !st->active_config) return;
    if (!arena || !c || c->error != SE_OK || c->r[4] < 0x1000u + 256u) return;
    if (st->map_count == 0u || st->alias_count == 0u) return;

    if (st->skip_frames > 0u) {
        uint32_t fc = st->frame_counter++;
        if ((fc % (st->skip_frames + 1u)) != 0u) return;
    }

    float dt = 0.016f;
    if (now_ns != 0u && st->last_step_ns != 0u && now_ns > st->last_step_ns) {
        dt = (float)((double)(now_ns - st->last_step_ns) * 1e-9);
    }
    st->last_step_ns = now_ns;
    if (dt < 0.004f) dt = 0.004f;
    if (dt > 0.033f) dt = 0.033f;

    float ppos[3] = { 0.0f, 0.0f, 0.0f };
    if (player_va) {
        (void)se64_wh_try_load_f32(c, player_va + SE64_WH_OFF_REFR_POSITION + 0u, &ppos[0]);
        (void)se64_wh_try_load_f32(c, player_va + SE64_WH_OFF_REFR_POSITION + 4u, &ppos[1]);
        (void)se64_wh_try_load_f32(c, player_va + SE64_WH_OFF_REFR_POSITION + 8u, &ppos[2]);
    }
    if (scount == 0u && !player_va) return;

    uint64_t cand_vas[SE64_CBPC_MAX_ACTORS];
    uint32_t cand_fids[SE64_CBPC_MAX_ACTORS];
    uint32_t cand_cnt = 0u;
    if (player_va) {
        uint32_t pfid = 0u;
        (void)se64_wh_try_load_u32(c, player_va + SE64_WH_OFF_FORM_ID, &pfid);
        cand_vas[cand_cnt] = player_va;
        cand_fids[cand_cnt] = pfid ? pfid : 0x14u;
        cand_cnt++;
    }
    float max_d2 = st->actor_bounce_distance * st->actor_bounce_distance;
    for (uint32_t i = 0u; i < scount && cand_cnt < SE64_CBPC_MAX_ACTORS; ++i) {
        if (snaps[i].actor_va == 0u || snaps[i].actor_va == player_va) continue;
        float dx = snaps[i].pos[0] - ppos[0];
        float dy = snaps[i].pos[1] - ppos[1];
        float dz = snaps[i].pos[2] - ppos[2];
        if (player_va && (dx * dx + dy * dy + dz * dz) > max_d2) continue;
        cand_vas[cand_cnt] = snaps[i].actor_va;
        cand_fids[cand_cnt] = snaps[i].form_id;
        cand_cnt++;
    }
    if (cand_cnt == 0u) return;

    pthread_mutex_lock(&st->mu);
    for (uint32_t ai = 0u; ai < cand_cnt; ++ai) {
        uint64_t ava = cand_vas[ai];
        uint32_t afid = cand_fids[ai];
        int is_fem = 0;
        uint64_t base_obj = 0u;
        if (se64_wh_try_load_u64(c, ava + SE64_SKSE_OFF_REFR_BASE_OBJ, &base_obj) && base_obj) {
            uint8_t bft = 0u; uint32_t bflags = 0u;
            (void)se64_wh_try_load_u8(c, base_obj + SE64_WH_OFF_FORM_TYPE, &bft);
            (void)se64_wh_try_load_u32(c, base_obj + SE64_SKSE_OFF_TESNPC_FLAGS, &bflags);
            if (bft == SE64_WH_FORMTYPE_NPC && (bflags & 1u) != 0u) is_fem = 1;
        }

        /* sksefast: skip actors that have zero eligible mapped bones BEFORE doing any Get3D/collider work
         * (eliminates 64 guest calls/frame for every male NPC when male_physics == 0). */
        uint32_t nbones = (st->map_count < SE64_CBPC_MAX_BONES) ? st->map_count : SE64_CBPC_MAX_BONES;
        int any_eligible = 0;
        for (uint32_t bi = 0u; bi < nbones; ++bi) {
            const Se64CbpcMapNode64 *mn = &st->map_nodes[bi];
            if (!mn->used) continue;
            if (mn->require_female && !is_fem && !st->male_physics) continue;
            if (mn->require_player && ava != player_va) continue;
            any_eligible = 1;
            break;
        }
        if (!any_eligible) continue;

        /* Call GetCurrent3D ONCE per eligible actor instead of once per collider+bone (up to 32x). */
        uint64_t root_va = se64_skee_get_root_3d_ctx64(c, ava);
        if (!root_va) continue;

        Se64CbpcActorSim64 *asim = NULL;
        for (uint32_t k = 0u; k < SE64_CBPC_MAX_ACTORS; ++k) {
            if (st->actors[k].used && st->actors[k].form_id == afid) { asim = &st->actors[k]; break; }
            if (!st->actors[k].used && !asim) asim = &st->actors[k];
        }
        if (!asim) continue;
        if (!asim->used) { memset(asim, 0, sizeof(*asim)); asim->used = 1u; asim->form_id = afid; }

        if (asim->cached_actor_va != ava || asim->cached_root_va != root_va ||
            asim->cached_arena_base != arena->guest_arena_base || ++asim->cache_age >= 60u) {
            memset(asim->col_valid, 0, sizeof(asim->col_valid));
            memset(asim->bone_valid, 0, sizeof(asim->bone_valid));
            asim->cached_actor_va = ava;
            asim->cached_root_va = root_va;
            asim->cached_arena_base = arena->guest_arena_base;
            asim->cache_age = 0u;
        }

        /* Resolve active colliders on this actor (up to 16 world spheres) using cached NiNodes */
        float col_pos[16][3];
        float col_rad[16];
        uint32_t ncol = 0u;
        for (uint32_t ci = 0u; ci < st->col_count && ncol < 16u; ++ci) {
            const Se64CbpcColNode64 *cn = &st->col_nodes[ci];
            if (!cn->used || !cn->is_collider || cn->sphere_count == 0u) continue;
            uint64_t nva = asim->col_valid[ci] ? asim->col_nva[ci] : 0u;
            if (!asim->col_valid[ci]) {
                nva = se64_skee_find_ni_node_from_root64(arena, c, root_va, cn->node_name);
                asim->col_nva[ci] = nva;
                asim->col_valid[ci] = 1u;
            }
            if (!nva) continue;
            float wt[3] = { 0.0f, 0.0f, 0.0f };
            (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_WORLD_TRANS + 0u, &wt[0]);
            (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_WORLD_TRANS + 4u, &wt[1]);
            (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_WORLD_TRANS + 8u, &wt[2]);
            col_pos[ncol][0] = wt[0] + cn->spheres[0].off[0];
            col_pos[ncol][1] = wt[1] + cn->spheres[0].off[1];
            col_pos[ncol][2] = wt[2] + cn->spheres[0].off[2];
            col_rad[ncol] = cn->spheres[0].radius;
            ncol++;
        }

        for (uint32_t bi = 0u; bi < nbones; ++bi) {
            const Se64CbpcMapNode64 *mn = &st->map_nodes[bi];
            if (!mn->used) continue;
            if (mn->require_female && !is_fem && !st->male_physics) continue;
            if (mn->require_player && ava != player_va) continue;
            const Se64CbpcAliasCfg64 *acfg = se64_cbpc_get_alias_unlocked64(st, mn->alias, 0);
            if (!acfg) continue;

            uint64_t nva = asim->bone_valid[bi] ? asim->bone_nva[bi] : 0u;
            if (!asim->bone_valid[bi]) {
                nva = se64_skee_find_ni_node_from_root64(arena, c, root_va, mn->node_name);
                asim->bone_nva[bi] = nva;
                asim->bone_valid[bi] = 1u;
            }
            if (!nva) continue;

            float lt[3] = {0}, wt[3] = {0};
            (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_LOCAL_TRANS + 0u, &lt[0]);
            (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_LOCAL_TRANS + 4u, &lt[1]);
            (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_LOCAL_TRANS + 8u, &lt[2]);
            (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_WORLD_TRANS + 0u, &wt[0]);
            (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_WORLD_TRANS + 4u, &wt[1]);
            (void)se64_wh_try_load_f32(c, nva + SE64_SKSE_OFF_NIAVOBJ_WORLD_TRANS + 8u, &wt[2]);

            Se64CbpcBoneSim64 *bs = &asim->bones[bi];
            if (!bs->active) {
                bs->active = 1u;
                memcpy(bs->base_local, lt, sizeof(lt));
                memcpy(bs->last_world, wt, sizeof(wt));
                memset(bs->offset, 0, sizeof(bs->offset));
                memset(bs->vel, 0, sizeof(bs->vel));
                continue;
            }

            /* Entity impulse from world translation delta + gravity */
            float dworld[3] = {
                wt[0] - bs->last_world[0], wt[1] - bs->last_world[1], wt[2] - bs->last_world[2]
            };
            memcpy(bs->last_world, wt, sizeof(wt));

            float col_push[3] = { 0.0f, 0.0f, 0.0f };
            const Se64CbpcColNode64 *ac = se64_cbpc_get_col_unlocked64(st, mn->node_name, 0);
            if (ac && ac->is_affected && ac->sphere_count > 0u) {
                float ap[3] = {
                    wt[0] + ac->spheres[0].off[0], wt[1] + ac->spheres[0].off[1], wt[2] + ac->spheres[0].off[2]
                };
                float ar = ac->spheres[0].radius;
                for (uint32_t ci = 0u; ci < ncol; ++ci) {
                    float vx = ap[0] - col_pos[ci][0];
                    float vy = ap[1] - col_pos[ci][1];
                    float vz = ap[2] - col_pos[ci][2];
                    float d2 = vx * vx + vy * vy + vz * vz;
                    float sumr = ar + col_rad[ci];
                    if (d2 > 1e-6f && d2 < sumr * sumr) {
                        float dist = sqrtf(d2);
                        float pen = (sumr - dist) * (acfg->col_mult > 0.0f ? acfg->col_mult : 1.0f);
                        float invd = pen / dist;
                        col_push[0] += vx * invd;
                        col_push[1] += vy * invd;
                        col_push[2] += vz * invd;
                    }
                }
            }

            float step = dt * (acfg->timetick > 0.0f ? (1000.0f / acfg->timetick) * 0.02f : 1.0f);
            if (step > 0.5f) step = 0.5f;
            float time_scale = acfg->time_step > 0.0f ? acfg->time_step : 0.8f;
            float s = step * time_scale;

            int bone_moved = 0;
            for (int ax = 0; ax < 3; ++ax) {
                float prev_x = bs->offset[ax];
                float x = prev_x;
                float v = bs->vel[ax];
                float spring = -acfg->stiffness * x - acfg->stiffness2 * x * fabsf(x) - acfg->damping * v;
                if (ax == 2) spring += acfg->gravity_bias * acfg->gravity_corr;
                float drive = -dworld[ax] * 0.25f + col_push[ax];
                v += spring * s + drive * 0.5f;
                x += v * s;
                if (x > acfg->max_off[ax]) { x = acfg->max_off[ax]; v *= -0.25f; }
                if (x < acfg->min_off[ax]) { x = acfg->min_off[ax]; v *= -0.25f; }
                if (!isfinite(x) || !isfinite(v)) { x = 0.0f; v = 0.0f; }
                bs->vel[ax] = v;
                bs->offset[ax] = x;

                if (fabsf(x) > 1e-6f || fabsf(prev_x) > 1e-6f) {
                    bone_moved = 1;
                    float new_t = bs->base_local[ax] + x * acfg->linear[ax];
                    uint32_t bits = 0u;
                    memcpy(&bits, &new_t, 4u);
                    (void)se64_coop_try_store_u32(
                        c, nva + SE64_SKSE_OFF_NIAVOBJ_LOCAL_TRANS + (uint64_t)ax * 4u, bits);
                }
            }
            if (bone_moved) se64_skee_call_update_world64(arena, c, nva);
            st->bones_stepped++;
        }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_cbpc_step_frame64(
    Se64CbpcStore64 *st, Se64SkseScaleformCtx64 *arena, SeCpu *c, uint64_t now_ns
) {
    if (!st || !st->initialized || !st->enabled || !st->active_config) return;
    if (!arena || !c || c->error != SE_OK || c->r[4] < 0x1000u + 256u) return;
    if (st->map_count == 0u || st->alias_count == 0u) return;
    uint64_t player_va = 0u;
    (void)se64_wh_try_load_u64(c, SE64_WH_VA_THE_PLAYER, &player_va);
    Se64WhLightActor64 snaps[SE64_CBPC_MAX_ACTORS];
    uint32_t scount = 0u;
    (void)se64_wh_read_active_actors_light64(c, snaps, SE64_CBPC_MAX_ACTORS, &scount);
    se64_cbpc_step_frame_shared64(st, arena, c, now_ns, player_va, snaps, scount);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_CBPC64_H */
