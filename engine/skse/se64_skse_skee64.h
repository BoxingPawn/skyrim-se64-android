/* SE64-SKSE64 Native ARM64 RaceMenu / SKEE64 (skee64.dll: NiOverride + CharGen) Store & Helpers
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Parses skee64.ini, manages keyed NiAVObject 3D transforms with baseline capture/composition,
 * BodyMorphs, Node/Skin/Weapon overrides, CharGen .jslot presets, live NiExtraData lookup,
 * and atomic persistence under StorageUtilData/SKEE_State.json.
 */
#ifndef SE64_SKSE_SKEE64_H
#define SE64_SKSE_SKEE64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include "se64_skse_scaleform64.h"
#include <ctype.h>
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
    SE64_SKEE_MAX_ENTRIES   = 4096u,
    SE64_SKEE_MAX_BASELINES = 1024u,
    SE64_SKEE_MAX_ACTORS    = 1024u,
    SE64_SKEE_TRF_POS       = 1u << 0,
    SE64_SKEE_TRF_ROT       = 1u << 1,
    SE64_SKEE_TRF_SCALE     = 1u << 2,
    SE64_SKEE_TRF_SMODE     = 1u << 3
};

typedef struct Se64SkeeNodeTransform64 {
    uint8_t  used;
    uint32_t form_id;
    uint8_t  first_person;
    uint8_t  is_female;
    uint8_t  flags;
    char     node[96];
    char     key[64];
    float    pos[3];
    float    rot_euler[3]; /* degrees X,Y,Z */
    float    scale;
    int32_t  scale_mode;
} Se64SkeeNodeTransform64;

typedef struct Se64SkeeBaseline64 {
    uint8_t  used;
    uint32_t form_id;
    uint8_t  first_person;
    char     node[96];
    float    rot[9];
    float    trans[3];
    float    scale;
} Se64SkeeBaseline64;

typedef struct Se64SkeeDest64 {
    uint8_t  used;
    uint32_t form_id;
    uint8_t  first_person;
    uint8_t  is_female;
    char     node[96];
    char     dest[96];
} Se64SkeeDest64;

typedef struct Se64SkeeBodyMorph64 {
    uint8_t  used;
    uint32_t form_id;
    char     morph[96];
    char     key[64];
    float    value;
} Se64SkeeBodyMorph64;

typedef struct Se64SkeeOverride64 {
    uint8_t  used;
    uint8_t  scope;  /* 0=Armor, 1=Node, 2=Skin, 3=Weapon */
    uint8_t  vtype;  /* 1=int, 2=flt, 3=str, 4=bool, 5=txst */
    uint8_t  is_female;
    uint32_t form_id;
    uint32_t aux_id;
    int32_t  key_id;
    int32_t  index;
    int32_t  i_val;
    float    f_val;
    uint8_t  b_val;
    uint32_t tex_form_id;
    char     node[96];
    char     str_val[256];
} Se64SkeeOverride64;

typedef struct Se64SkeeActorFlags64 {
    uint8_t  used;
    uint32_t form_id;
    uint8_t  has_overlays;
} Se64SkeeActorFlags64;

typedef struct Se64SkeeStore64 {
    pthread_mutex_t        mu;
    uint8_t                initialized;
    char                   run_dir[SE64_SKSE_STOR_MAX_PATH];
    char                   state_path[1024];
    char                   preset_dir[1024];

    int32_t                num_body_overlays;
    int32_t                num_face_overlays;
    int32_t                num_feet_overlays;
    int32_t                num_hand_overlays;
    int32_t                num_spell_body_overlays;
    int32_t                num_spell_face_overlays;
    int32_t                num_spell_feet_overlays;
    int32_t                num_spell_hand_overlays;
    uint8_t                enable_body_morph;
    uint8_t                enable_overlays;
    uint8_t                enable_auto_transforms;
    uint8_t                enable_tint_cache;

    Se64SkeeNodeTransform64 *transforms;
    uint32_t                trf_count;
    uint32_t                trf_cap;

    Se64SkeeBaseline64     *baselines;
    uint32_t                base_count;
    uint32_t                base_cap;

    Se64SkeeDest64         *dests;
    uint32_t                dest_count;
    uint32_t                dest_cap;

    Se64SkeeBodyMorph64    *morphs;
    uint32_t                morph_count;
    uint32_t                morph_cap;

    Se64SkeeOverride64     *overrides;
    uint32_t                ovr_count;
    uint32_t                ovr_cap;

    Se64SkeeActorFlags64   *actor_flags;
    uint32_t                af_count;
    uint32_t                af_cap;
} Se64SkeeStore64;

/* ---- Dynamic Growth + String Utilities ---- */

static inline void *se64_skee_ensure_slot64(
    void **arr, uint32_t *count, uint32_t *cap, size_t elem_sz, uint32_t max_cap
) {
    if (*count < *cap) {
        uint8_t *base = (uint8_t *)(*arr);
        void *slot = base + (size_t)(*count) * elem_sz;
        memset(slot, 0, elem_sz);
        (*count)++;
        return slot;
    }
    if (*cap >= max_cap) return NULL;
    uint32_t ncap = (*cap == 0u) ? 64u : (*cap * 2u);
    if (ncap > max_cap) ncap = max_cap;
    void *nptr = realloc(*arr, (size_t)ncap * elem_sz);
    if (!nptr) return NULL;
    *arr = nptr;
    *cap = ncap;
    uint8_t *base = (uint8_t *)nptr;
    void *slot = base + (size_t)(*count) * elem_sz;
    memset(slot, 0, elem_sz);
    (*count)++;
    return slot;
}

static inline char *se64_skee_trim64(char *s) {
    if (!s) return (char *)"";
    while (*s && (unsigned char)*s <= 0x20u) ++s;
    size_t n = strlen(s);
    while (n > 0u && (unsigned char)s[n - 1u] <= 0x20u) s[--n] = '\0';
    return s;
}

typedef struct Se64SkeeSB64 {
    char  *data;
    size_t len;
    size_t cap;
} Se64SkeeSB64;

static inline int se64_skee_sb_append64(Se64SkeeSB64 *sb, const char *s, size_t n) {
    if (!sb || (!s && n > 0u)) return -1;
    if (sb->len + n + 1u > sb->cap) {
        size_t ncap = sb->cap ? sb->cap * 2u : 4096u;
        while (ncap < sb->len + n + 1u) ncap *= 2u;
        char *np = (char *)realloc(sb->data, ncap);
        if (!np) return -1;
        sb->data = np;
        sb->cap = ncap;
    }
    if (n > 0u) memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return 0;
}

static inline void se64_skee_sb_cstr64(Se64SkeeSB64 *sb, const char *s) {
    if (s) (void)se64_skee_sb_append64(sb, s, strlen(s));
}

static inline void se64_skee_sb_jstr64(Se64SkeeSB64 *sb, const char *s) {
    se64_skee_sb_append64(sb, "\"", 1u);
    if (s) {
        for (const char *p = s; *p; ++p) {
            unsigned char ch = (unsigned char)*p;
            if (ch == '"' || ch == '\\') {
                char esc[2] = { '\\', (char)ch };
                se64_skee_sb_append64(sb, esc, 2u);
            } else if (ch >= 0x20u) {
                char c = (char)ch;
                se64_skee_sb_append64(sb, &c, 1u);
            }
        }
    }
    se64_skee_sb_append64(sb, "\"", 1u);
}

/* ---- 3x3 Rotation & Euler Composition (Degrees <-> Matrix <-> Quaternion) ---- */

static inline void se64_skee_mat3_identity64(float m[9]) {
    memset(m, 0, sizeof(float) * 9u);
    m[0] = 1.0f; m[4] = 1.0f; m[8] = 1.0f;
}

static inline void se64_skee_mat3_mul64(const float a[9], const float b[9], float out[9]) {
    float r[9];
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            r[row * 3 + col] =
                a[row * 3 + 0] * b[0 * 3 + col] +
                a[row * 3 + 1] * b[1 * 3 + col] +
                a[row * 3 + 2] * b[2 * 3 + col];
        }
    }
    memcpy(out, r, sizeof(r));
}

static inline void se64_skee_euler_deg_to_mat3_64(const float deg[3], float m[9]) {
    const double d2r = 3.14159265358979323846 / 180.0;
    double rx = (double)deg[0] * d2r;
    double ry = (double)deg[1] * d2r;
    double rz = (double)deg[2] * d2r;
    double cx = cos(rx), sx = sin(rx);
    double cy = cos(ry), sy = sin(ry);
    double cz = cos(rz), sz = sin(rz);
    /* NiMatrix3 EulerXYZ composition */
    m[0] = (float)(cy * cz);
    m[1] = (float)(-cy * sz);
    m[2] = (float)(sy);
    m[3] = (float)(cz * sx * sy + cx * sz);
    m[4] = (float)(cx * cz - sx * sy * sz);
    m[5] = (float)(-cy * sx);
    m[6] = (float)(-cx * cz * sy + sx * sz);
    m[7] = (float)(cz * sx + cx * sy * sz);
    m[8] = (float)(cx * cy);
}

static inline void se64_skee_mat3_to_quat64(const float m[9], float q[4]) {
    double tr = (double)m[0] + (double)m[4] + (double)m[8];
    double x, y, z, w;
    if (tr > 0.0) {
        double s = sqrt(tr + 1.0) * 2.0;
        w = 0.25 * s;
        x = ((double)m[7] - (double)m[5]) / s;
        y = ((double)m[2] - (double)m[6]) / s;
        z = ((double)m[3] - (double)m[1]) / s;
    } else if (m[0] > m[4] && m[0] > m[8]) {
        double s = sqrt(1.0 + (double)m[0] - (double)m[4] - (double)m[8]) * 2.0;
        w = ((double)m[7] - (double)m[5]) / s;
        x = 0.25 * s;
        y = ((double)m[1] + (double)m[3]) / s;
        z = ((double)m[2] + (double)m[6]) / s;
    } else if (m[4] > m[8]) {
        double s = sqrt(1.0 + (double)m[4] - (double)m[0] - (double)m[8]) * 2.0;
        w = ((double)m[2] - (double)m[6]) / s;
        x = ((double)m[1] + (double)m[3]) / s;
        y = 0.25 * s;
        z = ((double)m[5] + (double)m[7]) / s;
    } else {
        double s = sqrt(1.0 + (double)m[8] - (double)m[0] - (double)m[4]) * 2.0;
        w = ((double)m[3] - (double)m[1]) / s;
        x = ((double)m[2] + (double)m[6]) / s;
        y = ((double)m[5] + (double)m[7]) / s;
        z = 0.25 * s;
    }
    q[0] = (float)x; q[1] = (float)y; q[2] = (float)z; q[3] = (float)w;
}

/* ---- Shared Guest SceneGraph & NiExtraData Helpers (reused by ExtendedVanilla / PO3 / CBPC) ---- */

static inline uint64_t se64_skee_get_root_3d_ctx64(SeCpu *c, uint64_t refr_va) {
    if (!c || !refr_va || c->r[4] < 0x1000u + 256u) return 0u;
    uint64_t refr_vt = 0u, get3d_fn = 0u;
    if (!se64_wh_try_load_u64(c, refr_va, &refr_vt) || !refr_vt) return 0u;
    if (!se64_wh_try_load_u64(c, refr_vt + SE64_SKSE_VT_REFR_GET3D, &get3d_fn) || !get3d_fn) return 0u;

    Se64CoopWin64Call64 cc;
    memset(&cc, 0, sizeof(cc));
    cc.va = get3d_fn; cc.arg_count = 1u; cc.iargs[0] = refr_va;
    uint64_t root_va = 0u;
    if (se64_coop_guest_call64(c, &cc, &root_va) != SE64_WH_OK || !root_va) return 0u;
    return root_va;
}

/* sksefast: intern a BSFixedString once per arena lifetime (0 per-frame ctor/dtor/_stricmp, 0 arena leak). */
static inline uint64_t se64_skee_intern_bsfixed64(
    Se64SkseScaleformCtx64 *arena, SeCpu *c, const char *node_name, int *is_temp_out
) {
    if (is_temp_out) *is_temp_out = 0;
    if (!arena || !c || !node_name || !node_name[0]) return 0u;
    if (arena->guest_arena_base && arena->intern_arena_base != arena->guest_arena_base) {
        arena->intern_arena_base = arena->guest_arena_base;
        arena->intern_fs_count = 0u;
        arena->upd_ctx_va = 0u;
    }
    const size_t nlen = strlen(node_name);
    if (nlen < sizeof(arena->intern_fs[0].name)) {
        for (uint32_t i = 0u; i < arena->intern_fs_count; ++i) {
            if (strcmp(arena->intern_fs[i].name, node_name) == 0) return arena->intern_fs[i].bs_va;
        }
    }
    uint64_t bs_va = se64_skse_guest_arena_alloc64(arena, c, 16u);
    uint64_t s_va  = se64_skse_guest_alloc_str64(arena, c, node_name);
    if (!bs_va || !s_va) return 0u;
    if (arena->guest_arena_base && arena->intern_arena_base != arena->guest_arena_base) {
        arena->intern_arena_base = arena->guest_arena_base;
        arena->intern_fs_count = 0u;
        arena->upd_ctx_va = 0u;
    }
    Se64CoopWin64Call64 cc;
    memset(&cc, 0, sizeof(cc));
    cc.va = SE64_SKSE_VA_BSFIXEDSTRING_CTOR; cc.arg_count = 2u;
    cc.iargs[0] = bs_va; cc.iargs[1] = s_va;
    (void)se64_coop_guest_call64(c, &cc, NULL);
    if (nlen < sizeof(arena->intern_fs[0].name) && arena->intern_fs_count < SE64_SKSE_MAX_INTERN_FS) {
        Se64SkseInternFs64 *ent = &arena->intern_fs[arena->intern_fs_count++];
        memcpy(ent->name, node_name, nlen + 1u);
        ent->bs_va = bs_va;
    } else if (is_temp_out) {
        *is_temp_out = 1;
    }
    return bs_va;
}

static inline uint64_t se64_skee_find_ni_node_from_root64(
    Se64SkseScaleformCtx64 *arena, SeCpu *c, uint64_t root_va, const char *node_name
) {
    if (!arena || !c || !root_va || c->r[4] < 0x1000u + 256u) return 0u;
    if (!node_name || !node_name[0]) return root_va;

    uint64_t root_vt = 0u, byname_fn = 0u;
    if (!se64_wh_try_load_u64(c, root_va, &root_vt) || !root_vt) return 0u;
    if (!se64_wh_try_load_u64(c, root_vt + SE64_SKSE_VT_NIAVOBJ_GETBYNAME, &byname_fn) || !byname_fn) return 0u;

    int is_temp = 0;
    uint64_t bs_va = se64_skee_intern_bsfixed64(arena, c, node_name, &is_temp);
    if (!bs_va) return 0u;

    Se64CoopWin64Call64 cc;
    memset(&cc, 0, sizeof(cc));
    cc.va = byname_fn; cc.arg_count = 2u;
    cc.iargs[0] = root_va; cc.iargs[1] = bs_va;
    uint64_t node_va = 0u;
    (void)se64_coop_guest_call64(c, &cc, &node_va);

    if (is_temp) {
        memset(&cc, 0, sizeof(cc));
        cc.va = SE64_SKSE_VA_BSFIXEDSTRING_DTOR; cc.arg_count = 1u;
        cc.iargs[0] = bs_va;
        (void)se64_coop_guest_call64(c, &cc, NULL);
    }
    return node_va;
}

static inline uint64_t se64_skee_find_ni_node_ctx64(
    Se64SkseScaleformCtx64 *arena, SeCpu *c, uint64_t refr_va, const char *node_name
) {
    uint64_t root_va = se64_skee_get_root_3d_ctx64(c, refr_va);
    if (!root_va) return 0u;
    return se64_skee_find_ni_node_from_root64(arena, c, root_va, node_name);
}

static inline void se64_skee_call_update_world64(
    Se64SkseScaleformCtx64 *arena, SeCpu *c, uint64_t node_va
) {
    if (!arena || !c || !node_va || c->r[4] < 0x1000u + 256u) return;
    uint64_t vt = 0u, fn = 0u;
    if (!se64_wh_try_load_u64(c, node_va, &vt) || !vt) return;
    if (!se64_wh_try_load_u64(c, vt + SE64_SKSE_VT_NIAVOBJ_UPDATE_WORLD, &fn) || !fn) return;
    if (arena->guest_arena_base && arena->intern_arena_base != arena->guest_arena_base) {
        arena->intern_arena_base = arena->guest_arena_base;
        arena->intern_fs_count = 0u;
        arena->upd_ctx_va = 0u;
    }
    uint64_t upd_ctx = arena->upd_ctx_va;
    if (!upd_ctx) {
        upd_ctx = se64_skse_guest_arena_alloc64(arena, c, 16u);
        if (!upd_ctx) return;
        if (arena->guest_arena_base && arena->intern_arena_base != arena->guest_arena_base) {
            arena->intern_arena_base = arena->guest_arena_base;
            arena->intern_fs_count = 0u;
        }
        arena->upd_ctx_va = upd_ctx;
    }
    (void)se64_coop_try_store_u32(c, upd_ctx + 0u, 0u);
    (void)se64_coop_try_store_u32(c, upd_ctx + 4u, 1u); /* flags bit 0 = update world */
    (void)se64_coop_try_store_u64(c, upd_ctx + 8u, 0u);
    Se64CoopWin64Call64 cc;
    memset(&cc, 0, sizeof(cc));
    cc.va = fn; cc.arg_count = 2u; cc.iargs[0] = node_va; cc.iargs[1] = upd_ctx;
    (void)se64_coop_guest_call64(c, &cc, NULL);
}

static inline uint64_t se64_skee_find_ni_extradata64(
    SeCpu *c, uint64_t node_va, const char *data_name, uint64_t expected_vt_va
) {
    if (!c || !node_va || !data_name || !data_name[0]) return 0u;
    uint64_t arr = 0u; uint16_t cnt = 0u;
    if (!se64_wh_try_load_u64(c, node_va + SE64_SKSE_OFF_NIOBJNET_EXTRA_DATA, &arr) ||
        !se64_wh_try_load_u16(c, node_va + SE64_SKSE_OFF_NIOBJNET_EXTRA_SIZE, &cnt) ||
        !arr || cnt == 0u) {
        return 0u;
    }
    if (cnt > 64u) cnt = 64u;
    for (uint16_t i = 0u; i < cnt; ++i) {
        uint64_t ed_va = 0u;
        if (!se64_wh_try_load_u64(c, arr + (uint64_t)i * 8u, &ed_va) || !ed_va) continue;
        char nm[128];
        if (se64_skse_read_bsfixed64(c, ed_va + SE64_SKSE_OFF_NIEXTRA_NAME, nm, sizeof(nm)) > 0 &&
            se64_skse_strcasecmp64(nm, data_name) == 0) {
            if (expected_vt_va != 0u) {
                uint64_t vt = 0u;
                (void)se64_wh_try_load_u64(c, ed_va, &vt);
                /* Exact RTTI vtable check when running against loaded PE (host mocks may leave vt == 0) */
                if (vt != 0u && vt != expected_vt_va) continue;
            }
            return ed_va;
        }
    }
    return 0u;
}

/* ---- skee64.ini Parser ---- */

static inline void se64_skee_parse_ini_unlocked64(Se64SkeeStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, NULL);
    if (!raw) return;
    char section[64] = {0};
    char *p = raw;
    while (*p) {
        char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char saved = *eol; *eol = '\0';
        char *line = se64_skee_trim64(p);
        char *semi = strchr(line, ';');
        if (semi) { *semi = '\0'; line = se64_skee_trim64(line); }
        if (line[0] == '[') {
            char *rb = strchr(line, ']');
            if (rb) *rb = '\0';
            snprintf(section, sizeof(section), "%s", se64_skee_trim64(line + 1));
        } else if (line[0]) {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_skee_trim64(line);
                char *v = se64_skee_trim64(eq + 1);
                int32_t iv = (int32_t)strtol(v, NULL, 10);
                if (se64_skse_strcasecmp64(k, "iNumOverlays") == 0 && iv >= 0 && iv <= 64) {
                    if (se64_skse_strcasecmp64(section, "Overlays/Body") == 0) st->num_body_overlays = iv;
                    else if (se64_skse_strcasecmp64(section, "Overlays/Face") == 0) st->num_face_overlays = iv;
                    else if (se64_skse_strcasecmp64(section, "Overlays/Feet") == 0) st->num_feet_overlays = iv;
                    else if (se64_skse_strcasecmp64(section, "Overlays/Hands") == 0) st->num_hand_overlays = iv;
                    else if (se64_skse_strcasecmp64(section, "Overlays/SpellBody") == 0) st->num_spell_body_overlays = iv;
                    else if (se64_skse_strcasecmp64(section, "Overlays/SpellFace") == 0) st->num_spell_face_overlays = iv;
                    else if (se64_skse_strcasecmp64(section, "Overlays/SpellFeet") == 0) st->num_spell_feet_overlays = iv;
                    else if (se64_skse_strcasecmp64(section, "Overlays/SpellHands") == 0) st->num_spell_hand_overlays = iv;
                } else if (se64_skse_strcasecmp64(k, "bEnableBodyMorph") == 0) {
                    st->enable_body_morph = iv ? 1u : 0u;
                } else if (se64_skse_strcasecmp64(k, "bEnableOverlays") == 0) {
                    st->enable_overlays = iv ? 1u : 0u;
                } else if (se64_skse_strcasecmp64(k, "bEnableAutoTransforms") == 0) {
                    st->enable_auto_transforms = iv ? 1u : 0u;
                }
            }
        }
        p = saved ? (eol + 1) : eol;
    }
    free(raw);
}

/* ---- State Serialization & Simple Record Deserializer ---- */

static inline void se64_skee_save_state_unlocked64(Se64SkeeStore64 *st) {
    if (!st || !st->state_path[0]) return;
    Se64SkeeSB64 sb;
    memset(&sb, 0, sizeof(sb));
    se64_skee_sb_cstr64(&sb, "{\n  \"transforms\": [");
    int first = 1;
    char tmp[256];
    for (uint32_t i = 0u; i < st->trf_count; ++i) {
        const Se64SkeeNodeTransform64 *t = &st->transforms[i];
        if (!t->used || !t->flags) continue;
        se64_skee_sb_cstr64(&sb, first ? "\n    {" : ",\n    {"); first = 0;
        snprintf(tmp, sizeof(tmp), "\"fid\":%u,\"fp\":%u,\"fem\":%u,\"fl\":%u,",
                 t->form_id, (unsigned)t->first_person, (unsigned)t->is_female, (unsigned)t->flags);
        se64_skee_sb_cstr64(&sb, tmp);
        se64_skee_sb_cstr64(&sb, "\"n\":"); se64_skee_sb_jstr64(&sb, t->node);
        se64_skee_sb_cstr64(&sb, ",\"k\":"); se64_skee_sb_jstr64(&sb, t->key);
        snprintf(tmp, sizeof(tmp),
                 ",\"p\":[%.6g,%.6g,%.6g],\"r\":[%.6g,%.6g,%.6g],\"s\":%.6g,\"sm\":%d}",
                 (double)t->pos[0], (double)t->pos[1], (double)t->pos[2],
                 (double)t->rot_euler[0], (double)t->rot_euler[1], (double)t->rot_euler[2],
                 (double)t->scale, t->scale_mode);
        se64_skee_sb_cstr64(&sb, tmp);
    }
    se64_skee_sb_cstr64(&sb, "\n  ],\n  \"morphs\": [");
    first = 1;
    for (uint32_t i = 0u; i < st->morph_count; ++i) {
        const Se64SkeeBodyMorph64 *m = &st->morphs[i];
        if (!m->used) continue;
        se64_skee_sb_cstr64(&sb, first ? "\n    {" : ",\n    {"); first = 0;
        snprintf(tmp, sizeof(tmp), "\"fid\":%u,", m->form_id);
        se64_skee_sb_cstr64(&sb, tmp);
        se64_skee_sb_cstr64(&sb, "\"m\":"); se64_skee_sb_jstr64(&sb, m->morph);
        se64_skee_sb_cstr64(&sb, ",\"k\":"); se64_skee_sb_jstr64(&sb, m->key);
        snprintf(tmp, sizeof(tmp), ",\"v\":%.6g}", (double)m->value);
        se64_skee_sb_cstr64(&sb, tmp);
    }
    se64_skee_sb_cstr64(&sb, "\n  ],\n  \"dests\": [");
    first = 1;
    for (uint32_t i = 0u; i < st->dest_count; ++i) {
        const Se64SkeeDest64 *d = &st->dests[i];
        if (!d->used) continue;
        se64_skee_sb_cstr64(&sb, first ? "\n    {" : ",\n    {"); first = 0;
        snprintf(tmp, sizeof(tmp), "\"fid\":%u,\"fp\":%u,\"fem\":%u,",
                 d->form_id, (unsigned)d->first_person, (unsigned)d->is_female);
        se64_skee_sb_cstr64(&sb, tmp);
        se64_skee_sb_cstr64(&sb, "\"n\":"); se64_skee_sb_jstr64(&sb, d->node);
        se64_skee_sb_cstr64(&sb, ",\"d\":"); se64_skee_sb_jstr64(&sb, d->dest);
        se64_skee_sb_cstr64(&sb, "}");
    }
    se64_skee_sb_cstr64(&sb, "\n  ]\n}\n");
    if (sb.data && sb.len > 0u) {
        (void)se64_skse_atomic_write64(st->state_path, sb.data, sb.len);
    }
    free(sb.data);
}

static inline const char *se64_skee_extract_str_field64(
    const char *obj, const char *obj_end, const char *key, char *out, size_t out_sz
) {
    out[0] = '\0';
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *k = strstr(obj, pat);
    if (!k || k >= obj_end) return NULL;
    const char *colon = strchr(k + strlen(pat), ':');
    if (!colon || colon >= obj_end) return NULL;
    const char *q = strchr(colon + 1, '"');
    if (!q || q >= obj_end) return NULL;
    ++q;
    size_t j = 0u;
    while (q < obj_end && *q && *q != '"') {
        if (*q == '\\' && q + 1 < obj_end) ++q;
        if (j + 1u < out_sz) out[j++] = *q;
        ++q;
    }
    out[j] = '\0';
    return q;
}

static inline int se64_skee_extract_num_field64(
    const char *obj, const char *obj_end, const char *key, double *out
) {
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *k = strstr(obj, pat);
    if (!k || k >= obj_end) return -1;
    const char *colon = strchr(k + strlen(pat), ':');
    if (!colon || colon >= obj_end) return -1;
    *out = strtod(colon + 1, NULL);
    return 0;
}

static inline int se64_skee_extract_vec3_field64(
    const char *obj, const char *obj_end, const char *key, float out[3]
) {
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *k = strstr(obj, pat);
    if (!k || k >= obj_end) return -1;
    const char *lb = strchr(k, '[');
    if (!lb || lb >= obj_end) return -1;
    char *ep = NULL;
    out[0] = strtof(lb + 1, &ep);
    if (ep && *ep == ',') out[1] = strtof(ep + 1, &ep);
    if (ep && *ep == ',') out[2] = strtof(ep + 1, &ep);
    return 0;
}

static inline void se64_skee_parse_trf_morph_json_unlocked64(
    Se64SkeeStore64 *st, const char *raw, uint32_t override_fid
) {
    if (!st || !raw) return;
    const char *trf_sec = strstr(raw, "\"transforms\"");
    const char *mor_sec = strstr(raw, "\"morphs\"");
    const char *dst_sec = strstr(raw, "\"dests\"");

    if (trf_sec) {
        const char *lb = strchr(trf_sec, '[');
        const char *end = mor_sec ? mor_sec : (dst_sec ? dst_sec : raw + strlen(raw));
        const char *p = lb ? lb : trf_sec;
        while (p && p < end) {
            const char *ob = strchr(p, '{');
            if (!ob || ob >= end) break;
            const char *cb = strchr(ob, '}');
            if (!cb || cb >= end) break;
            double fid = 0.0, fp = 0.0, fem = 0.0, fl = 0.0, sc = 1.0, sm = 0.0;
            char node[96], key[64];
            (void)se64_skee_extract_num_field64(ob, cb, "fid", &fid);
            (void)se64_skee_extract_num_field64(ob, cb, "fp", &fp);
            (void)se64_skee_extract_num_field64(ob, cb, "fem", &fem);
            (void)se64_skee_extract_num_field64(ob, cb, "fl", &fl);
            (void)se64_skee_extract_num_field64(ob, cb, "s", &sc);
            (void)se64_skee_extract_num_field64(ob, cb, "sm", &sm);
            se64_skee_extract_str_field64(ob, cb, "n", node, sizeof(node));
            se64_skee_extract_str_field64(ob, cb, "k", key, sizeof(key));
            uint32_t eff_fid = override_fid ? override_fid : (uint32_t)fid;
            if (eff_fid && node[0] && (uint8_t)fl) {
                Se64SkeeNodeTransform64 *slot = (Se64SkeeNodeTransform64 *)se64_skee_ensure_slot64(
                    (void **)&st->transforms, &st->trf_count, &st->trf_cap,
                    sizeof(Se64SkeeNodeTransform64), SE64_SKEE_MAX_ENTRIES);
                if (slot) {
                    slot->used = 1u;
                    slot->form_id = eff_fid;
                    slot->first_person = fp ? 1u : 0u;
                    slot->is_female = fem ? 1u : 0u;
                    slot->flags = (uint8_t)fl;
                    slot->scale = (float)sc;
                    slot->scale_mode = (int32_t)sm;
                    snprintf(slot->node, sizeof(slot->node), "%s", node);
                    snprintf(slot->key, sizeof(slot->key), "%s", key);
                    (void)se64_skee_extract_vec3_field64(ob, cb, "p", slot->pos);
                    (void)se64_skee_extract_vec3_field64(ob, cb, "r", slot->rot_euler);
                }
            }
            p = cb + 1;
        }
    }
    if (mor_sec) {
        const char *lb = strchr(mor_sec, '[');
        const char *end = dst_sec ? dst_sec : raw + strlen(raw);
        const char *p = lb ? lb : mor_sec;
        while (p && p < end) {
            const char *ob = strchr(p, '{');
            if (!ob || ob >= end) break;
            const char *cb = strchr(ob, '}');
            if (!cb || cb >= end) break;
            double fid = 0.0, val = 0.0;
            char morph[96], key[64];
            (void)se64_skee_extract_num_field64(ob, cb, "fid", &fid);
            (void)se64_skee_extract_num_field64(ob, cb, "v", &val);
            se64_skee_extract_str_field64(ob, cb, "m", morph, sizeof(morph));
            se64_skee_extract_str_field64(ob, cb, "k", key, sizeof(key));
            uint32_t eff_fid = override_fid ? override_fid : (uint32_t)fid;
            if (eff_fid && morph[0]) {
                Se64SkeeBodyMorph64 *slot = (Se64SkeeBodyMorph64 *)se64_skee_ensure_slot64(
                    (void **)&st->morphs, &st->morph_count, &st->morph_cap,
                    sizeof(Se64SkeeBodyMorph64), SE64_SKEE_MAX_ENTRIES);
                if (slot) {
                    slot->used = 1u;
                    slot->form_id = eff_fid;
                    slot->value = (float)val;
                    snprintf(slot->morph, sizeof(slot->morph), "%s", morph);
                    snprintf(slot->key, sizeof(slot->key), "%s", key);
                }
            }
            p = cb + 1;
        }
    }
    if (dst_sec && !override_fid) {
        const char *lb = strchr(dst_sec, '[');
        const char *end = raw + strlen(raw);
        const char *p = lb ? lb : dst_sec;
        while (p && p < end) {
            const char *ob = strchr(p, '{');
            if (!ob || ob >= end) break;
            const char *cb = strchr(ob, '}');
            if (!cb || cb >= end) break;
            double fid = 0.0, fp = 0.0, fem = 0.0;
            char node[96], dest[96];
            (void)se64_skee_extract_num_field64(ob, cb, "fid", &fid);
            (void)se64_skee_extract_num_field64(ob, cb, "fp", &fp);
            (void)se64_skee_extract_num_field64(ob, cb, "fem", &fem);
            se64_skee_extract_str_field64(ob, cb, "n", node, sizeof(node));
            se64_skee_extract_str_field64(ob, cb, "d", dest, sizeof(dest));
            if (fid && node[0] && dest[0]) {
                Se64SkeeDest64 *slot = (Se64SkeeDest64 *)se64_skee_ensure_slot64(
                    (void **)&st->dests, &st->dest_count, &st->dest_cap,
                    sizeof(Se64SkeeDest64), SE64_SKEE_MAX_ENTRIES);
                if (slot) {
                    slot->used = 1u;
                    slot->form_id = (uint32_t)fid;
                    slot->first_person = fp ? 1u : 0u;
                    slot->is_female = fem ? 1u : 0u;
                    snprintf(slot->node, sizeof(slot->node), "%s", node);
                    snprintf(slot->dest, sizeof(slot->dest), "%s", dest);
                }
            }
            p = cb + 1;
        }
    }
}

/* ---- Lifecycle ---- */

static inline int se64_skee_init64(Se64SkeeStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    st->num_body_overlays = 6;
    st->num_face_overlays = 3;
    st->num_feet_overlays = 3;
    st->num_hand_overlays = 3;
    st->num_spell_body_overlays = 2;
    st->num_spell_face_overlays = 2;
    st->num_spell_feet_overlays = 2;
    st->num_spell_hand_overlays = 2;
    st->enable_body_morph = 1u;
    st->enable_overlays = 1u;
    st->enable_auto_transforms = 1u;
    st->enable_tint_cache = 1u;

    char p1[1024], p2[1024];
    snprintf(p1, sizeof(p1), "%s/Data/SKSE/Plugins/skee64.ini", st->run_dir);
    se64_skee_parse_ini_unlocked64(st, p1);
    snprintf(p2, sizeof(p2), "%s/Mods/SKSE/Plugins/skee64.ini", st->run_dir);
    se64_skee_parse_ini_unlocked64(st, p2);

    char stor_dir[1024];
    snprintf(stor_dir, sizeof(stor_dir), "%s/SKSE/Plugins/StorageUtilData", st->run_dir);
    (void)se64_skse_mkdirs64(stor_dir);
    snprintf(st->preset_dir, sizeof(st->preset_dir), "%s/SKSE/Plugins/CharGen/Presets", st->run_dir);
    (void)se64_skse_mkdirs64(st->preset_dir);
    snprintf(st->state_path, sizeof(st->state_path),
             "%s/SKSE/Plugins/StorageUtilData/SKEE_State.json", st->run_dir);

    char *raw = se64_skse_read_entire_file64(st->state_path, 4u * 1024u * 1024u, NULL);
    if (raw) {
        se64_skee_parse_trf_morph_json_unlocked64(st, raw, 0u);
        free(raw);
    }
    st->initialized = 1u;
    return 0;
}

static inline void se64_skee_destroy64(Se64SkeeStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    se64_skee_save_state_unlocked64(st);
    free(st->transforms); st->transforms = NULL; st->trf_count = st->trf_cap = 0u;
    free(st->baselines);  st->baselines  = NULL; st->base_count = st->base_cap = 0u;
    free(st->dests);      st->dests      = NULL; st->dest_count = st->dest_cap = 0u;
    free(st->morphs);     st->morphs     = NULL; st->morph_count = st->morph_cap = 0u;
    free(st->overrides);  st->overrides  = NULL; st->ovr_count = st->ovr_cap = 0u;
    free(st->actor_flags); st->actor_flags = NULL; st->af_count = st->af_cap = 0u;
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

/* ---- Lookup / Mutate Helpers ---- */

static inline Se64SkeeNodeTransform64 *se64_skee_find_trf_unlocked64(
    Se64SkeeStore64 *st, uint32_t form_id, uint8_t fp, uint8_t fem,
    const char *node, const char *key, int create
) {
    int free_i = -1;
    for (uint32_t i = 0u; i < st->trf_count; ++i) {
        Se64SkeeNodeTransform64 *t = &st->transforms[i];
        if (!t->used) { if (free_i < 0) free_i = (int)i; continue; }
        if (t->form_id == form_id && t->first_person == fp && t->is_female == fem &&
            se64_skse_strcasecmp64(t->node, node) == 0 &&
            se64_skse_strcasecmp64(t->key, key) == 0) {
            return t;
        }
    }
    if (!create) return NULL;
    Se64SkeeNodeTransform64 *slot = (free_i >= 0) ? &st->transforms[free_i]
        : (Se64SkeeNodeTransform64 *)se64_skee_ensure_slot64(
              (void **)&st->transforms, &st->trf_count, &st->trf_cap,
              sizeof(Se64SkeeNodeTransform64), SE64_SKEE_MAX_ENTRIES);
    if (!slot) return NULL;
    memset(slot, 0, sizeof(*slot));
    slot->used = 1u;
    slot->form_id = form_id;
    slot->first_person = fp ? 1u : 0u;
    slot->is_female = fem ? 1u : 0u;
    slot->scale = 1.0f;
    snprintf(slot->node, sizeof(slot->node), "%s", node);
    snprintf(slot->key, sizeof(slot->key), "%s", key);
    return slot;
}

static inline int se64_skee_set_body_morph64(
    Se64SkeeStore64 *st, uint32_t form_id, const char *morph, const char *key, float value
) {
    if (!st || !st->initialized || !form_id || !morph || !morph[0]) return 0;
    const char *eff_key = (key && key[0]) ? key : "";
    pthread_mutex_lock(&st->mu);
    Se64SkeeBodyMorph64 *found = NULL;
    int free_i = -1;
    for (uint32_t i = 0u; i < st->morph_count; ++i) {
        Se64SkeeBodyMorph64 *m = &st->morphs[i];
        if (!m->used) { if (free_i < 0) free_i = (int)i; continue; }
        if (m->form_id == form_id &&
            se64_skse_strcasecmp64(m->morph, morph) == 0 &&
            se64_skse_strcasecmp64(m->key, eff_key) == 0) {
            found = m;
            break;
        }
    }
    if (!found) {
        found = (free_i >= 0) ? &st->morphs[free_i]
            : (Se64SkeeBodyMorph64 *)se64_skee_ensure_slot64(
                  (void **)&st->morphs, &st->morph_count, &st->morph_cap,
                  sizeof(Se64SkeeBodyMorph64), SE64_SKEE_MAX_ENTRIES);
        if (found) {
            found->used = 1u;
            found->form_id = form_id;
            snprintf(found->morph, sizeof(found->morph), "%s", morph);
            snprintf(found->key, sizeof(found->key), "%s", eff_key);
        }
    }
    if (found) found->value = value;
    pthread_mutex_unlock(&st->mu);
    return found != NULL ? 1 : 0;
}

static inline int se64_skee_get_body_morph64(
    Se64SkeeStore64 *st, uint32_t form_id, const char *morph, const char *key, float *out_val
) {
    if (out_val) *out_val = 0.0f;
    if (!st || !st->initialized || !form_id || !morph || !morph[0]) return 0;
    const char *eff_key = (key && key[0]) ? key : "";
    int found = 0;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 0u; i < st->morph_count; ++i) {
        const Se64SkeeBodyMorph64 *m = &st->morphs[i];
        if (m->used && m->form_id == form_id &&
            se64_skse_strcasecmp64(m->morph, morph) == 0 &&
            se64_skse_strcasecmp64(m->key, eff_key) == 0) {
            if (out_val) *out_val = m->value;
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&st->mu);
    return found;
}

static inline int se64_skee_preset_path64(
    const Se64SkeeStore64 *st, const char *name, char *out, size_t out_sz
) {
    if (!st || !name || !name[0] || !out || out_sz < 64u) return -1;
    if (strstr(name, "..") || strchr(name, '/') || strchr(name, '\\')) return -1;
    size_t len = strlen(name);
    if (len > 200u) return -1;
    int has_ext = (len >= 6u && se64_skse_strcasecmp64(name + len - 6u, ".jslot") == 0);
    int wn = has_ext
        ? snprintf(out, out_sz, "%.700s/%.200s", st->preset_dir, name)
        : snprintf(out, out_sz, "%.700s/%.200s.jslot", st->preset_dir, name);
    return (wn > 0 && (size_t)wn < out_sz) ? 0 : -1;
}

static inline void se64_skee_save_preset_unlocked64(
    Se64SkeeStore64 *st, uint32_t form_id, const char *path
) {
    Se64SkeeSB64 sb;
    memset(&sb, 0, sizeof(sb));
    se64_skee_sb_cstr64(&sb, "{\n  \"transforms\": [");
    int first = 1;
    char tmp[256];
    for (uint32_t i = 0u; i < st->trf_count; ++i) {
        const Se64SkeeNodeTransform64 *t = &st->transforms[i];
        if (!t->used || !t->flags || (form_id && t->form_id != form_id)) continue;
        se64_skee_sb_cstr64(&sb, first ? "\n    {" : ",\n    {"); first = 0;
        snprintf(tmp, sizeof(tmp), "\"fid\":%u,\"fp\":%u,\"fem\":%u,\"fl\":%u,",
                 t->form_id, (unsigned)t->first_person, (unsigned)t->is_female, (unsigned)t->flags);
        se64_skee_sb_cstr64(&sb, tmp);
        se64_skee_sb_cstr64(&sb, "\"n\":"); se64_skee_sb_jstr64(&sb, t->node);
        se64_skee_sb_cstr64(&sb, ",\"k\":"); se64_skee_sb_jstr64(&sb, t->key);
        snprintf(tmp, sizeof(tmp),
                 ",\"p\":[%.6g,%.6g,%.6g],\"r\":[%.6g,%.6g,%.6g],\"s\":%.6g,\"sm\":%d}",
                 (double)t->pos[0], (double)t->pos[1], (double)t->pos[2],
                 (double)t->rot_euler[0], (double)t->rot_euler[1], (double)t->rot_euler[2],
                 (double)t->scale, t->scale_mode);
        se64_skee_sb_cstr64(&sb, tmp);
    }
    se64_skee_sb_cstr64(&sb, "\n  ],\n  \"morphs\": [");
    first = 1;
    for (uint32_t i = 0u; i < st->morph_count; ++i) {
        const Se64SkeeBodyMorph64 *m = &st->morphs[i];
        if (!m->used || (form_id && m->form_id != form_id)) continue;
        se64_skee_sb_cstr64(&sb, first ? "\n    {" : ",\n    {"); first = 0;
        snprintf(tmp, sizeof(tmp), "\"fid\":%u,", m->form_id);
        se64_skee_sb_cstr64(&sb, tmp);
        se64_skee_sb_cstr64(&sb, "\"m\":"); se64_skee_sb_jstr64(&sb, m->morph);
        se64_skee_sb_cstr64(&sb, ",\"k\":"); se64_skee_sb_jstr64(&sb, m->key);
        snprintf(tmp, sizeof(tmp), ",\"v\":%.6g}", (double)m->value);
        se64_skee_sb_cstr64(&sb, tmp);
    }
    se64_skee_sb_cstr64(&sb, "\n  ]\n}\n");
    if (sb.data && sb.len > 0u) (void)se64_skse_atomic_write64(path, sb.data, sb.len);
    free(sb.data);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_SKEE64_H */
