/* SE64-SKSE64 Native ARM64 Prisma UI (v1.5.1) + Physique Wheel (v1.0) Runtime Module
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * - Scans PrismaUI HTML views under Mods|Data/PrismaUI/views/<name>/index.html.
 * - Parses SKSE/Plugins/PhysiqueWheel.ini + MPF/morphs/morphs.toml + FRTRI003 .tri headers.
 * - Applies live 9-channel Physique Wheel morphs (Thin/Muscular/Fat/FaceSliders) into
 *   Se64SkeeStore64 ("PhysiqueWheel") and optional TESNPC::weight (+0x1fc), triggering MuDnm sync.
 */
#ifndef SE64_SKSE_PRISMA_PW64_H
#define SE64_SKSE_PRISMA_PW64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include "se64_skse_skee64.h"
#include "se64_skse_mudnm64.h"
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
    SE64_PRISMA_VERSION_CODE = 10501,
    SE64_PW_VERSION_CODE     = 10000,
    SE64_PW_MAX_VIEWS        = 16u,
    SE64_PW_MAX_TRI_SETS     = 64u,
    SE64_PW_MORPH_COUNT      = 9u
};

typedef struct Se64PwTriSet64 {
    uint8_t  valid;
    uint8_t  is_female;
    uint32_t vertex_count;
    uint32_t diff_morph_count;
    char     file[96];
    char     part[32];
} Se64PwTriSet64;

typedef struct Se64PrismaPwStore64 {
    pthread_mutex_t mu;
    uint8_t         initialized;
    uint8_t         prisma_found;
    uint8_t         pw_found;
    uint8_t         face_backend;     /* 0=shared, 1=racemenu */
    uint8_t         preview_sliders;
    uint8_t         weight_morph_link;
    uint8_t         normal_backend;   /* 0=none, 1=auto/mu */
    uint8_t         realtime_preview;
    char            run_dir[SE64_SKSE_STOR_MAX_PATH];

    uint32_t        view_count;
    char            views[SE64_PW_MAX_VIEWS][96];
    char            primary_view_rel[128];

    Se64PwTriSet64  tri_sets[SE64_PW_MAX_TRI_SETS];
    uint32_t        tri_set_count;

    float           morphs[SE64_PW_MORPH_COUNT];
    uint32_t        revision;
    uint32_t        preview_count;
    uint32_t        commit_count;
    uint32_t        mudnm_refresh_count;
} Se64PrismaPwStore64;

static inline uint32_t se64_pw_u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline float se64_pw_clamp01(float v) {
    if (!(v >= 0.0f)) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static inline void se64_pw_scan_views_unlocked64(Se64PrismaPwStore64 *st, const char *root_sub) {
    char vdir[1024];
    snprintf(vdir, sizeof(vdir), "%s/%s/PrismaUI/views", st->run_dir, root_sub);
    DIR *d = opendir(vdir);
    if (!d) return;
    st->prisma_found = 1u;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && st->view_count < SE64_PW_MAX_VIEWS) {
        if (ent->d_name[0] == '.') continue;
        char idx[1024];
        snprintf(idx, sizeof(idx), "%.800s/%.128s/index.html", vdir, ent->d_name);
        struct stat sb;
        if (stat(idx, &sb) == 0 && S_ISREG(sb.st_mode)) {
            char rel[96];
            snprintf(rel, sizeof(rel), "PrismaUI/views/%.63s/index.html", ent->d_name);
            int dup = 0;
            for (uint32_t i = 0u; i < st->view_count; ++i) {
                if (se64_skse_strcasecmp64(st->views[i], rel) == 0) { dup = 1; break; }
            }
            if (!dup) {
                snprintf(st->views[st->view_count++], 96u, "%s", rel);
                if (!st->primary_view_rel[0] || se64_skse_strcasecmp64(ent->d_name, "RleyBodyMorphs") == 0) {
                    snprintf(st->primary_view_rel, sizeof(st->primary_view_rel), "%.127s", rel);
                }
            }
        }
    }
    closedir(d);
}

static inline void se64_pw_parse_ini_unlocked64(Se64PrismaPwStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 128u * 1024u, NULL);
    if (!raw) return;
    st->pw_found = 1u;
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
            snprintf(section, sizeof(section), "%.63s", se64_skee_trim64(line));
        } else if (line[0]) {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_skee_trim64(line);
                char *v = se64_skee_trim64(eq + 1);
                if (se64_skse_strcasecmp64(section, "FaceMorphs") == 0) {
                    if (se64_skse_strcasecmp64(k, "Backend") == 0) {
                        st->face_backend = (se64_skse_strcasecmp64(v, "racemenu") == 0) ? 1u : 0u;
                    } else if (se64_skse_strcasecmp64(k, "PreviewRaceMenuFaceSliders") == 0) {
                        st->preview_sliders = (strtol(v, NULL, 10) != 0) ? 1u : 0u;
                    } else if (se64_skse_strcasecmp64(k, "WeightMorphLink") == 0) {
                        st->weight_morph_link = (strtol(v, NULL, 10) != 0) ? 1u : 0u;
                    }
                } else if (se64_skse_strcasecmp64(section, "NormalMaps") == 0) {
                    if (se64_skse_strcasecmp64(k, "Backend") == 0) {
                        st->normal_backend = (se64_skse_strcasecmp64(v, "none") == 0) ? 0u : 1u;
                    } else if (se64_skse_strcasecmp64(k, "RealtimePreview") == 0) {
                        st->realtime_preview = (strtol(v, NULL, 10) != 0) ? 1u : 0u;
                    }
                }
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_pw_probe_tri_header_unlocked64(
    Se64PwTriSet64 *ts, const char *run_dir, const char *root_sub
) {
    char tp[1024];
    snprintf(tp, sizeof(tp), "%s/%s/SKSE/Plugins/MPF/morphs/%.95s", run_dir, root_sub, ts->file);
    FILE *f = fopen(tp, "rb");
    if (!f) return;
    uint8_t hdr[48];
    size_t nr = fread(hdr, 1u, sizeof(hdr), f);
    fclose(f);
    if (nr >= 48u && memcmp(hdr, "FRTRI003", 8u) == 0) {
        ts->vertex_count     = se64_pw_u32le(hdr + 8u);
        ts->diff_morph_count = se64_pw_u32le(hdr + 36u);
        ts->valid = (ts->vertex_count > 0u) ? 1u : 0u;
    }
}

static inline void se64_pw_parse_morphs_toml_unlocked64(Se64PrismaPwStore64 *st, const char *root_sub) {
    char mp[1024];
    snprintf(mp, sizeof(mp), "%s/%s/SKSE/Plugins/MPF/morphs/morphs.toml", st->run_dir, root_sub);
    char *raw = se64_skse_read_entire_file64(mp, 512u * 1024u, NULL);
    if (!raw) return;
    Se64PwTriSet64 cur;
    memset(&cur, 0, sizeof(cur));
    int in_set = 0;

    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *hash = strchr(p, '#'); if (hash) *hash = '\0';
        char *line = se64_skee_trim64(p);
        if (strcmp(line, "[[sets]]") == 0) {
            if (in_set && cur.file[0] && st->tri_set_count < SE64_PW_MAX_TRI_SETS) {
                se64_pw_probe_tri_header_unlocked64(&cur, st->run_dir, root_sub);
                st->tri_sets[st->tri_set_count++] = cur;
            }
            memset(&cur, 0, sizeof(cur));
            in_set = 1;
        } else if (in_set && line[0]) {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_skee_trim64(line);
                char *v = se64_skee_trim64(eq + 1);
                size_t vl = strlen(v);
                if (vl >= 2u && v[0] == '"' && v[vl - 1u] == '"') { v[vl - 1u] = '\0'; ++v; }
                if (strcmp(k, "file") == 0) snprintf(cur.file, sizeof(cur.file), "%.95s", v);
                else if (strcmp(k, "sex") == 0) cur.is_female = (se64_skse_strcasecmp64(v, "female") == 0) ? 1u : 0u;
                else if (strcmp(k, "part") == 0) snprintf(cur.part, sizeof(cur.part), "%.31s", v);
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    if (in_set && cur.file[0] && st->tri_set_count < SE64_PW_MAX_TRI_SETS) {
        se64_pw_probe_tri_header_unlocked64(&cur, st->run_dir, root_sub);
        st->tri_sets[st->tri_set_count++] = cur;
    }
    free(raw);
}

static inline int se64_prisma_pw_init64(Se64PrismaPwStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->preview_sliders = 1u;
    st->weight_morph_link = 0u;
    st->normal_backend = 1u;
    st->realtime_preview = 1u;

    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    static const char *const kRoots[2] = { "Data", "Mods" };
    for (int i = 0; i < 2; ++i) {
        char ini[1024];
        snprintf(ini, sizeof(ini), "%s/%s/SKSE/Plugins/PhysiqueWheel.ini", st->run_dir, kRoots[i]);
        se64_pw_parse_ini_unlocked64(st, ini);
        se64_pw_scan_views_unlocked64(st, kRoots[i]);
        se64_pw_parse_morphs_toml_unlocked64(st, kRoots[i]);
    }
    st->initialized = 1u;
    return 0;
}

static inline int se64_pw_apply_morphs64(
    Se64PrismaPwStore64 *pw,
    Se64SkeeStore64 *skee,
    Se64MuDnmStore64 *mudnm,
    SeCpu *c,
    uint64_t player_va,
    const float vals[SE64_PW_MORPH_COUNT],
    int is_commit
) {
    if (!pw || !pw->initialized || !vals) return -1;
    float clean[SE64_PW_MORPH_COUNT];
    for (int i = 0; i < (int)SE64_PW_MORPH_COUNT; ++i) clean[i] = se64_pw_clamp01(vals[i]);

    pthread_mutex_lock(&pw->mu);
    for (int i = 0; i < (int)SE64_PW_MORPH_COUNT; ++i) pw->morphs[i] = clean[i];
    pw->revision++;
    if (is_commit) pw->commit_count++;
    else pw->preview_count++;
    uint8_t link_w = pw->weight_morph_link;
    uint8_t do_mudnm = (pw->normal_backend != 0u && (is_commit || pw->realtime_preview)) ? 1u : 0u;
    if (do_mudnm && mudnm && mudnm->initialized) pw->mudnm_refresh_count++;
    pthread_mutex_unlock(&pw->mu);

    uint32_t fid = UINT32_C(0x00000014);
    if (c && player_va) {
        (void)se64_wh_try_load_u32(c, player_va + SE64_WH_OFF_FORM_ID, &fid);
        if (!fid) fid = UINT32_C(0x00000014);
    }

    if (skee && skee->initialized) {
        static const char *const kNames[SE64_PW_MORPH_COUNT] = {
            "RM_Thin", "RM_Muscular", "RM_Heavy",
            "RLY_NoFaceMorph", "RLY_DoubleChin", "RLY_HeavyFuller",
            "RLY_Standalone_Thin", "RLY_Standalone_Muscular", "RLY_Standalone_Heavy"
        };
        for (int i = 0; i < (int)SE64_PW_MORPH_COUNT; ++i) {
            se64_skee_set_body_morph64(skee, fid, kNames[i], "PhysiqueWheel", clean[i]);
        }
    }

    if (link_w && c && player_va) {
        uint64_t npc_va = 0u;
        if (se64_wh_try_load_u64(c, player_va + SE64_SKSE_OFF_REFR_BASE_OBJ, &npc_va) && npc_va) {
            float wt = 50.0f + (clean[2] - clean[0]) * 50.0f;
            if (wt < 0.0f) wt = 0.0f;
            if (wt > 100.0f) wt = 100.0f;
            uint32_t wb = 0u;
            memcpy(&wb, &wt, 4u);
            (void)se64_skse_write_bytes64(c, npc_va + SE64_SKSE_OFF_TESNPC_WEIGHT, &wb, 4u);
        }
    }
    return 0;
}

static inline void se64_prisma_pw_destroy64(Se64PrismaPwStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_PRISMA_PW64_H */
