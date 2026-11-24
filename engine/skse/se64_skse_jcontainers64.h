/* SE64-SKSE64 Native ARM64 JContainers SE (v4.3.2, API 4) Implementation
 *
 * Pure C11 + POSIX (pthread / stdio / stdlib / dirent / math).
 * ZERO _Thread_local / __thread (Gate G2 compliant).
 * ZERO __attribute__((weak)) on undefined symbols (Gate G3 compliant).
 *
 * Implements native handle-based JSON/map/array containers:
 *   - JContainers, JValue, JMap, JIntMap, JFormMap, JArray, JDB, JFormDB,
 *     JString, JAtomic, and safe JLua fallbacks.
 *   - Persistent handle 1 reserved for JDB.root().
 *   - Thread-safe recursive JSON parser/serializer, ".a.b[i]" path solver,
 *     "__formData|<Plugin>|0x<LocalID>" encoding/decoding, refcount/tag/pool GC,
 *     and sandboxed file I/O under <runDir>/SKSE/Plugins/JCUser/ (+ Data/, Mods/).
 */
#ifndef SE64_SKSE_JCONTAINERS64_H
#define SE64_SKSE_JCONTAINERS64_H

#include "se64_skse_storage64.h"
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_JC_API_VERSION    = 4,
    SE64_JC_FEATURE_VER    = 3,
    SE64_JC_MINOR_VER      = 2,
    SE64_JC_PATCH_VER      = 0,
    SE64_JC_MAX_OBJECTS    = 4096u,
    SE64_JC_JDB_HANDLE     = 1,
    SE64_JC_ROOT_FORMDB    = 0
};

/* JContainers JValue::valueType enum */
typedef enum Se64JcValType64 {
    SE64_JC_VT_NONE   = 0,
    SE64_JC_VT_NULL   = 1,
    SE64_JC_VT_INT    = 2,
    SE64_JC_VT_FLOAT  = 3,
    SE64_JC_VT_FORM   = 4,
    SE64_JC_VT_OBJECT = 5,
    SE64_JC_VT_STRING = 6
} Se64JcValType64;

typedef enum Se64JcObjKind64 {
    SE64_JC_KIND_FREE    = 0,
    SE64_JC_KIND_ARRAY   = 1,
    SE64_JC_KIND_MAP     = 2,
    SE64_JC_KIND_INTMAP  = 3,
    SE64_JC_KIND_FORMMAP = 4
} Se64JcObjKind64;

typedef struct Se64JcVal64 {
    uint8_t  type;
    int32_t  i_val;
    float    f_val;
    uint32_t form_id;
    int32_t  obj_handle;
    char    *s_val;
} Se64JcVal64;

typedef struct Se64JcEntry64 {
    int32_t     ikey;
    uint32_t    fkey;
    char       *skey;
    Se64JcVal64 val;
} Se64JcEntry64;

typedef struct Se64JcObject64 {
    uint8_t        used;
    uint8_t        kind;
    uint8_t        retained_perm;
    int32_t        refcount;
    uint64_t       seq;
    char           tag[64];
    char           pool[64];
    Se64JcEntry64 *items;
    uint32_t       count;
    uint32_t       cap;
} Se64JcObject64;

typedef struct Se64JcStore64 {
    uint8_t         initialized;
    pthread_mutex_t mu;
    char            run_dir[SE64_SKSE_STOR_MAX_PATH];
    char            user_dir[SE64_SKSE_STOR_MAX_PATH];
    uint64_t        seq_counter;
    uint64_t        uuid_counter;
    Se64JcObject64 *objs; /* heap-allocated SE64_JC_MAX_OBJECTS slots */
} Se64JcStore64;

/* FormID <-> "__formData|Plugin.esp|0xLocal" helper callbacks (optional, caller-supplied) */
typedef int (*Se64JcEncodeFormFn64)(void *ctx, uint32_t form_id, char *out, size_t out_sz);
typedef uint32_t (*Se64JcDecodeFormFn64)(void *ctx, const char *mod_name, uint32_t local_id);

typedef struct Se64JcResolver64 {
    Se64JcEncodeFormFn64 encode_fn;
    Se64JcDecodeFormFn64 decode_fn;
    void                *ctx;
} Se64JcResolver64;

/* ==============================================================================================
 * Internal Helpers (caller holds st->mu)
 * ============================================================================================== */
static inline char *se64_jc_strdup64(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1u);
    if (p) memcpy(p, s, n + 1u);
    return p;
}

static inline void se64_jc_val_clear64(Se64JcVal64 *v) {
    if (!v) return;
    free(v->s_val);
    memset(v, 0, sizeof(*v));
}

static inline void se64_jc_val_copy64(Se64JcVal64 *dst, const Se64JcVal64 *src) {
    if (!dst) return;
    se64_jc_val_clear64(dst);
    if (!src) return;
    *dst = *src;
    if (src->type == SE64_JC_VT_STRING) {
        dst->s_val = se64_jc_strdup64(src->s_val ? src->s_val : "");
    } else {
        dst->s_val = NULL;
    }
}

static inline void se64_jc_entry_clear64(Se64JcEntry64 *e) {
    if (!e) return;
    free(e->skey);
    e->skey = NULL;
    se64_jc_val_clear64(&e->val);
    e->ikey = 0;
    e->fkey = 0u;
}

static inline void se64_jc_obj_reset_unlocked64(Se64JcObject64 *obj) {
    if (!obj) return;
    for (uint32_t i = 0u; i < obj->count; ++i) {
        se64_jc_entry_clear64(&obj->items[i]);
    }
    free(obj->items);
    memset(obj, 0, sizeof(*obj));
}

static inline Se64JcObject64 *se64_jc_get_obj_unlocked64(Se64JcStore64 *st, int32_t handle) {
    if (!st || !st->initialized || !st->objs || handle <= 0) return NULL;
    uint32_t idx = (uint32_t)(handle - 1);
    if (idx >= SE64_JC_MAX_OBJECTS) return NULL;
    Se64JcObject64 *o = &st->objs[idx];
    return o->used ? o : NULL;
}

static inline int32_t se64_jc_alloc_obj_unlocked64(Se64JcStore64 *st, uint8_t kind) {
    if (!st || !st->initialized || !st->objs) return 0;
    for (uint32_t i = 1u; i < SE64_JC_MAX_OBJECTS; ++i) {
        if (!st->objs[i].used) {
            Se64JcObject64 *o = &st->objs[i];
            memset(o, 0, sizeof(*o));
            o->used = 1u;
            o->kind = kind;
            o->seq  = ++st->seq_counter;
            return (int32_t)(i + 1u);
        }
    }
    /* Evict oldest unretained object (refcount == 0 && !retained_perm && !pool[0]) */
    uint32_t best = 0u;
    uint64_t best_seq = UINT64_MAX;
    for (uint32_t i = 1u; i < SE64_JC_MAX_OBJECTS; ++i) {
        Se64JcObject64 *o = &st->objs[i];
        if (o->used && !o->retained_perm && o->refcount <= 0 && o->pool[0] == '\0' && o->seq < best_seq) {
            best = i;
            best_seq = o->seq;
        }
    }
    if (best != 0u) {
        Se64JcObject64 *o = &st->objs[best];
        se64_jc_obj_reset_unlocked64(o);
        o->used = 1u;
        o->kind = kind;
        o->seq  = ++st->seq_counter;
        return (int32_t)(best + 1u);
    }
    return 0;
}

static inline int se64_jc_ensure_cap_unlocked64(Se64JcObject64 *o, uint32_t need) {
    if (need <= o->cap) return 0;
    uint32_t ncap = o->cap ? o->cap * 2u : 8u;
    while (ncap < need) ncap *= 2u;
    if (ncap > 65536u) return -1;
    Se64JcEntry64 *np = (Se64JcEntry64 *)realloc(o->items, (size_t)ncap * sizeof(*np));
    if (!np) return -1;
    memset(np + o->cap, 0, (size_t)(ncap - o->cap) * sizeof(*np));
    o->items = np;
    o->cap   = ncap;
    return 0;
}

static inline int32_t se64_jc_find_map_idx_unlocked64(const Se64JcObject64 *o, const char *key) {
    if (!o || o->kind != SE64_JC_KIND_MAP || !key) return -1;
    for (uint32_t i = 0u; i < o->count; ++i) {
        if (o->items[i].skey && se64_skse_strcasecmp64(o->items[i].skey, key) == 0) {
            return (int32_t)i;
        }
    }
    return -1;
}

static inline int32_t se64_jc_find_int_idx_unlocked64(const Se64JcObject64 *o, int32_t key) {
    if (!o || o->kind != SE64_JC_KIND_INTMAP) return -1;
    for (uint32_t i = 0u; i < o->count; ++i) {
        if (o->items[i].ikey == key) return (int32_t)i;
    }
    return -1;
}

static inline int32_t se64_jc_find_form_idx_unlocked64(const Se64JcObject64 *o, uint32_t fkey) {
    if (!o || o->kind != SE64_JC_KIND_FORMMAP) return -1;
    for (uint32_t i = 0u; i < o->count; ++i) {
        if (o->items[i].fkey == fkey) return (int32_t)i;
    }
    return -1;
}

/* ==============================================================================================
 * Lifecycle Init / Destroy / Retain / Release / Pool
 * ============================================================================================== */
static inline int se64_jc_init64(Se64JcStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';
    snprintf(st->user_dir, sizeof(st->user_dir), "%s/SKSE/Plugins/JCUser", st->run_dir);
    (void)se64_skse_mkdirs64(st->user_dir);
    if (access(st->user_dir, W_OK) != 0) {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            char fb[SE64_SKSE_STOR_MAX_PATH];
            int n = snprintf(fb, sizeof(fb), "%s/SKSE/Plugins/JCUser", home);
            if (n > 0 && (size_t)n < sizeof(fb) && se64_skse_mkdirs64(fb) == 0 && access(fb, W_OK) == 0) {
                snprintf(st->user_dir, sizeof(st->user_dir), "%s", fb);
            }
        }
    }

    st->objs = (Se64JcObject64 *)calloc(SE64_JC_MAX_OBJECTS, sizeof(Se64JcObject64));
    if (!st->objs) return -1;

    /* Slot 0 (handle 1) = permanent JDB.root() */
    st->objs[0].used = 1u;
    st->objs[0].kind = SE64_JC_KIND_MAP;
    st->objs[0].retained_perm = 1u;
    st->objs[0].refcount = 1;
    st->objs[0].seq = 1u;
    st->seq_counter = 1u;
    st->uuid_counter = (uint64_t)time(NULL) ^ UINT64_C(0x5E644A43);
    st->initialized = 1u;
    return 0;
}

static inline void se64_jc_destroy64(Se64JcStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    if (st->objs) {
        for (uint32_t i = 0u; i < SE64_JC_MAX_OBJECTS; ++i) {
            if (st->objs[i].used) se64_jc_obj_reset_unlocked64(&st->objs[i]);
        }
        free(st->objs);
        st->objs = NULL;
    }
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline int32_t se64_jc_new_object64(Se64JcStore64 *st, uint8_t kind) {
    if (!st || !st->initialized) return 0;
    pthread_mutex_lock(&st->mu);
    int32_t h = se64_jc_alloc_obj_unlocked64(st, kind);
    pthread_mutex_unlock(&st->mu);
    return h;
}

static inline int32_t se64_jc_retain64(Se64JcStore64 *st, int32_t handle, const char *tag) {
    if (!st || !st->initialized) return 0;
    pthread_mutex_lock(&st->mu);
    Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, handle);
    int32_t out = 0;
    if (o) {
        if (o->refcount < INT32_MAX - 1) o->refcount++;
        if (tag && tag[0]) {
            snprintf(o->tag, sizeof(o->tag), "%s", tag);
        }
        out = handle;
    }
    pthread_mutex_unlock(&st->mu);
    return out;
}

static inline int32_t se64_jc_release64(Se64JcStore64 *st, int32_t handle) {
    if (!st || !st->initialized || handle == SE64_JC_JDB_HANDLE) return handle ? 1 : 0;
    pthread_mutex_lock(&st->mu);
    Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, handle);
    int32_t rem = 0;
    if (o && !o->retained_perm) {
        if (o->refcount > 0) o->refcount--;
        rem = o->refcount;
        if (o->refcount <= 0 && o->pool[0] == '\0') {
            se64_jc_obj_reset_unlocked64(o);
        }
    }
    pthread_mutex_unlock(&st->mu);
    return rem;
}

static inline int32_t se64_jc_release_and_retain64(
    Se64JcStore64 *st, int32_t prev_h, int32_t new_h, const char *tag
) {
    if (new_h > 0 && new_h != prev_h) (void)se64_jc_retain64(st, new_h, tag);
    if (prev_h > 0 && prev_h != new_h) (void)se64_jc_release64(st, prev_h);
    else if (prev_h > 0 && prev_h == new_h && tag && tag[0]) {
        pthread_mutex_lock(&st->mu);
        Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, new_h);
        if (o) snprintf(o->tag, sizeof(o->tag), "%s", tag);
        pthread_mutex_unlock(&st->mu);
    }
    return new_h;
}

static inline int32_t se64_jc_zero_lifetime64(Se64JcStore64 *st, int32_t handle) {
    if (!st || !st->initialized || handle <= 1) return handle;
    pthread_mutex_lock(&st->mu);
    Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, handle);
    if (o && !o->retained_perm) {
        o->refcount = 0;
        o->tag[0] = '\0';
        o->pool[0] = '\0';
    }
    pthread_mutex_unlock(&st->mu);
    return handle;
}

static inline void se64_jc_release_objects_with_tag64(Se64JcStore64 *st, const char *tag) {
    if (!st || !st->initialized || !tag || !tag[0]) return;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 1u; i < SE64_JC_MAX_OBJECTS; ++i) {
        Se64JcObject64 *o = &st->objs[i];
        if (o->used && !o->retained_perm && se64_skse_strcasecmp64(o->tag, tag) == 0) {
            se64_jc_obj_reset_unlocked64(o);
        }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline int32_t se64_jc_add_to_pool64(Se64JcStore64 *st, int32_t handle, const char *pool) {
    if (!st || !st->initialized || handle <= 0 || !pool || !pool[0]) return handle;
    pthread_mutex_lock(&st->mu);
    Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, handle);
    if (o) snprintf(o->pool, sizeof(o->pool), "%s", pool);
    pthread_mutex_unlock(&st->mu);
    return handle;
}

static inline void se64_jc_clean_pool64(Se64JcStore64 *st, const char *pool) {
    if (!st || !st->initialized || !pool || !pool[0]) return;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 1u; i < SE64_JC_MAX_OBJECTS; ++i) {
        Se64JcObject64 *o = &st->objs[i];
        if (o->used && !o->retained_perm && se64_skse_strcasecmp64(o->pool, pool) == 0) {
            se64_jc_obj_reset_unlocked64(o);
        }
    }
    pthread_mutex_unlock(&st->mu);
}

/* ==============================================================================================
 * Setters / Getters for Array, Map, IntMap, FormMap (unlocked + locked wrappers)
 * ============================================================================================== */
static inline int se64_jc_map_set_unlocked64(
    Se64JcStore64 *st, int32_t handle, const char *key, const Se64JcVal64 *v
) {
    Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, handle);
    if (!o || o->kind != SE64_JC_KIND_MAP || !key || !v) return -1;
    int32_t idx = se64_jc_find_map_idx_unlocked64(o, key);
    if (idx >= 0) {
        se64_jc_val_copy64(&o->items[idx].val, v);
        return 0;
    }
    if (se64_jc_ensure_cap_unlocked64(o, o->count + 1u) != 0) return -1;
    Se64JcEntry64 *e = &o->items[o->count++];
    memset(e, 0, sizeof(*e));
    e->skey = se64_jc_strdup64(key);
    se64_jc_val_copy64(&e->val, v);
    return 0;
}

static inline int se64_jc_intmap_set_unlocked64(
    Se64JcStore64 *st, int32_t handle, int32_t key, const Se64JcVal64 *v
) {
    Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, handle);
    if (!o || o->kind != SE64_JC_KIND_INTMAP || !v) return -1;
    int32_t idx = se64_jc_find_int_idx_unlocked64(o, key);
    if (idx >= 0) {
        se64_jc_val_copy64(&o->items[idx].val, v);
        return 0;
    }
    if (se64_jc_ensure_cap_unlocked64(o, o->count + 1u) != 0) return -1;
    Se64JcEntry64 *e = &o->items[o->count++];
    memset(e, 0, sizeof(*e));
    e->ikey = key;
    se64_jc_val_copy64(&e->val, v);
    return 0;
}

static inline int se64_jc_formmap_set_unlocked64(
    Se64JcStore64 *st, int32_t handle, uint32_t fkey, const Se64JcVal64 *v
) {
    Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, handle);
    if (!o || o->kind != SE64_JC_KIND_FORMMAP || !v) return -1;
    int32_t idx = se64_jc_find_form_idx_unlocked64(o, fkey);
    if (idx >= 0) {
        se64_jc_val_copy64(&o->items[idx].val, v);
        return 0;
    }
    if (se64_jc_ensure_cap_unlocked64(o, o->count + 1u) != 0) return -1;
    Se64JcEntry64 *e = &o->items[o->count++];
    memset(e, 0, sizeof(*e));
    e->fkey = fkey;
    se64_jc_val_copy64(&e->val, v);
    return 0;
}

static inline int se64_jc_array_add_unlocked64(
    Se64JcStore64 *st, int32_t handle, const Se64JcVal64 *v, int32_t insert_idx
) {
    Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, handle);
    if (!o || o->kind != SE64_JC_KIND_ARRAY || !v) return -1;
    if (se64_jc_ensure_cap_unlocked64(o, o->count + 1u) != 0) return -1;
    uint32_t pos = o->count;
    if (insert_idx >= 0 && (uint32_t)insert_idx < o->count) {
        pos = (uint32_t)insert_idx;
        memmove(&o->items[pos + 1u], &o->items[pos], (size_t)(o->count - pos) * sizeof(Se64JcEntry64));
        memset(&o->items[pos], 0, sizeof(Se64JcEntry64));
    }
    o->count++;
    se64_jc_val_copy64(&o->items[pos].val, v);
    return 0;
}

static inline int32_t se64_jc_copy_obj_unlocked64(Se64JcStore64 *st, int32_t src_h, int deep, int depth) {
    if (depth > 32) return 0;
    Se64JcObject64 *src = se64_jc_get_obj_unlocked64(st, src_h);
    if (!src) return 0;
    int32_t dst_h = se64_jc_alloc_obj_unlocked64(st, src->kind);
    if (!dst_h) return 0;
    uint32_t cnt = src->count;
    if (cnt > 0u) {
        Se64JcObject64 *dst = se64_jc_get_obj_unlocked64(st, dst_h);
        if (!dst || se64_jc_ensure_cap_unlocked64(dst, cnt) != 0) return dst_h;
        for (uint32_t i = 0u; i < cnt; ++i) {
            /* Re-fetch src pointer in case pool didn't move (fixed array), safe anyway */
            Se64JcEntry64 se = src->items[i];
            Se64JcEntry64 *de = &dst->items[dst->count++];
            memset(de, 0, sizeof(*de));
            de->ikey = se.ikey;
            de->fkey = se.fkey;
            if (se.skey) de->skey = se64_jc_strdup64(se.skey);
            if (deep && se.val.type == SE64_JC_VT_OBJECT && se.val.obj_handle > 0) {
                de->val.type = SE64_JC_VT_OBJECT;
                de->val.obj_handle = se64_jc_copy_obj_unlocked64(st, se.val.obj_handle, 1, depth + 1);
            } else {
                se64_jc_val_copy64(&de->val, &se.val);
            }
        }
    }
    return dst_h;
}

static inline int32_t se64_jc_val_as_int64(const Se64JcVal64 *v, int32_t def) {
    if (!v) return def;
    if (v->type == SE64_JC_VT_INT) return v->i_val;
    if (v->type == SE64_JC_VT_FLOAT) return (int32_t)v->f_val;
    if (v->type == SE64_JC_VT_STRING && v->s_val) return (int32_t)strtol(v->s_val, NULL, 0);
    return def;
}

static inline float se64_jc_val_as_float64(const Se64JcVal64 *v, float def) {
    if (!v) return def;
    if (v->type == SE64_JC_VT_FLOAT) return v->f_val;
    if (v->type == SE64_JC_VT_INT) return (float)v->i_val;
    if (v->type == SE64_JC_VT_STRING && v->s_val) return strtof(v->s_val, NULL);
    return def;
}

/* ==============================================================================================
 * Path Solver (".a.b[2].c") & FormDB Helper
 * ============================================================================================== */
static inline const char *se64_jc_next_path_tok64(const char *p, char *tok, size_t cap, int *is_idx, int32_t *idx_val) {
    *is_idx = 0;
    *idx_val = -1;
    tok[0] = '\0';
    while (*p == '.') ++p;
    if (!*p) return p;
    if (*p == '[') {
        ++p;
        *is_idx = 1;
        char num[32];
        size_t ni = 0u;
        while (*p && *p != ']' && ni + 1u < sizeof(num)) num[ni++] = *p++;
        num[ni] = '\0';
        if (*p == ']') ++p;
        *idx_val = (int32_t)strtol(num, NULL, 10);
        snprintf(tok, cap, "%s", num);
        return p;
    }
    size_t ti = 0u;
    while (*p && *p != '.' && *p != '[') {
        if (ti + 1u < cap) tok[ti++] = *p;
        ++p;
    }
    tok[ti] = '\0';
    return p;
}

static inline int se64_jc_solve_get_unlocked64(
    Se64JcStore64 *st, int32_t root_h, const char *path, Se64JcVal64 *out_val
) {
    if (!st || root_h <= 0 || !path || !path[0]) return -1;
    int32_t cur_h = root_h;
    const char *p = path;
    while (*p) {
        char tok[128];
        int is_idx = 0;
        int32_t idx_val = -1;
        p = se64_jc_next_path_tok64(p, tok, sizeof(tok), &is_idx, &idx_val);
        while (*p == '.') ++p;
        int is_last = (*p == '\0');
        Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, cur_h);
        if (!o) return -1;

        const Se64JcVal64 *found = NULL;
        if (o->kind == SE64_JC_KIND_ARRAY) {
            if (!is_idx) idx_val = (int32_t)strtol(tok, NULL, 10);
            int32_t pos = idx_val < 0 ? (int32_t)o->count + idx_val : idx_val;
            if (pos >= 0 && (uint32_t)pos < o->count) found = &o->items[pos].val;
        } else if (o->kind == SE64_JC_KIND_MAP) {
            int32_t mi = se64_jc_find_map_idx_unlocked64(o, tok);
            if (mi >= 0) found = &o->items[mi].val;
        } else if (o->kind == SE64_JC_KIND_INTMAP) {
            int32_t kv = (int32_t)strtol(tok, NULL, 0);
            int32_t ii = se64_jc_find_int_idx_unlocked64(o, kv);
            if (ii >= 0) found = &o->items[ii].val;
        } else if (o->kind == SE64_JC_KIND_FORMMAP) {
            uint32_t fk = (uint32_t)strtoul(tok, NULL, 0);
            int32_t fi = se64_jc_find_form_idx_unlocked64(o, fk);
            if (fi >= 0) found = &o->items[fi].val;
        }
        if (!found) return -1;
        if (is_last) {
            if (out_val) se64_jc_val_copy64(out_val, found);
            return 0;
        }
        if (found->type != SE64_JC_VT_OBJECT || found->obj_handle <= 0) return -1;
        cur_h = found->obj_handle;
    }
    return -1;
}

static inline int se64_jc_solve_set_unlocked64(
    Se64JcStore64 *st, int32_t root_h, const char *path, const Se64JcVal64 *val, int create_missing
) {
    if (!st || root_h <= 0 || !path || !path[0] || !val) return 0;
    int32_t cur_h = root_h;
    const char *p = path;
    while (*p) {
        char tok[128];
        int is_idx = 0;
        int32_t idx_val = -1;
        p = se64_jc_next_path_tok64(p, tok, sizeof(tok), &is_idx, &idx_val);
        while (*p == '.') ++p;
        int is_last = (*p == '\0');
        Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, cur_h);
        if (!o) return 0;

        if (is_last) {
            if (o->kind == SE64_JC_KIND_ARRAY) {
                if (!is_idx) idx_val = (int32_t)strtol(tok, NULL, 10);
                if (idx_val < 0) idx_val = (int32_t)o->count + idx_val;
                if (idx_val >= 0 && (uint32_t)idx_val < o->count) {
                    se64_jc_val_copy64(&o->items[idx_val].val, val);
                    return 1;
                }
                if (create_missing && idx_val == (int32_t)o->count) {
                    return se64_jc_array_add_unlocked64(st, cur_h, val, -1) == 0 ? 1 : 0;
                }
                return 0;
            }
            if (o->kind == SE64_JC_KIND_MAP) {
                return se64_jc_map_set_unlocked64(st, cur_h, tok, val) == 0 ? 1 : 0;
            }
            if (o->kind == SE64_JC_KIND_INTMAP) {
                return se64_jc_intmap_set_unlocked64(st, cur_h, (int32_t)strtol(tok, NULL, 0), val) == 0 ? 1 : 0;
            }
            if (o->kind == SE64_JC_KIND_FORMMAP) {
                return se64_jc_formmap_set_unlocked64(st, cur_h, (uint32_t)strtoul(tok, NULL, 0), val) == 0 ? 1 : 0;
            }
            return 0;
        }

        /* Intermediate traversal */
        int32_t next_h = 0;
        if (o->kind == SE64_JC_KIND_ARRAY) {
            if (!is_idx) idx_val = (int32_t)strtol(tok, NULL, 10);
            if (idx_val < 0) idx_val = (int32_t)o->count + idx_val;
            if (idx_val >= 0 && (uint32_t)idx_val < o->count &&
                o->items[idx_val].val.type == SE64_JC_VT_OBJECT) {
                next_h = o->items[idx_val].val.obj_handle;
            }
        } else if (o->kind == SE64_JC_KIND_MAP) {
            int32_t mi = se64_jc_find_map_idx_unlocked64(o, tok);
            if (mi >= 0 && o->items[mi].val.type == SE64_JC_VT_OBJECT) {
                next_h = o->items[mi].val.obj_handle;
            } else if (create_missing) {
                uint8_t next_kind = (*p == '[') ? SE64_JC_KIND_ARRAY : SE64_JC_KIND_MAP;
                next_h = se64_jc_alloc_obj_unlocked64(st, next_kind);
                if (next_h > 0) {
                    Se64JcVal64 nv; memset(&nv, 0, sizeof(nv));
                    nv.type = SE64_JC_VT_OBJECT; nv.obj_handle = next_h;
                    (void)se64_jc_map_set_unlocked64(st, cur_h, tok, &nv);
                }
            }
        } else if (o->kind == SE64_JC_KIND_INTMAP) {
            int32_t kv = (int32_t)strtol(tok, NULL, 0);
            int32_t ii = se64_jc_find_int_idx_unlocked64(o, kv);
            if (ii >= 0 && o->items[ii].val.type == SE64_JC_VT_OBJECT) {
                next_h = o->items[ii].val.obj_handle;
            } else if (create_missing) {
                uint8_t next_kind = (*p == '[') ? SE64_JC_KIND_ARRAY : SE64_JC_KIND_MAP;
                next_h = se64_jc_alloc_obj_unlocked64(st, next_kind);
                if (next_h > 0) {
                    Se64JcVal64 nv; memset(&nv, 0, sizeof(nv));
                    nv.type = SE64_JC_VT_OBJECT; nv.obj_handle = next_h;
                    (void)se64_jc_intmap_set_unlocked64(st, cur_h, kv, &nv);
                }
            }
        }
        if (next_h <= 0) return 0;
        cur_h = next_h;
    }
    return 0;
}

static inline int32_t se64_jc_get_formdb_entry_unlocked64(
    Se64JcStore64 *st, uint32_t form_id, int create
) {
    Se64JcObject64 *root = se64_jc_get_obj_unlocked64(st, SE64_JC_JDB_HANDLE);
    if (!root) return 0;
    int32_t fdb_h = 0;
    int32_t mi = se64_jc_find_map_idx_unlocked64(root, "__formDB");
    if (mi >= 0 && root->items[mi].val.type == SE64_JC_VT_OBJECT) {
        fdb_h = root->items[mi].val.obj_handle;
    } else if (create) {
        fdb_h = se64_jc_alloc_obj_unlocked64(st, SE64_JC_KIND_FORMMAP);
        if (fdb_h > 0) {
            Se64JcObject64 *fo = se64_jc_get_obj_unlocked64(st, fdb_h);
            if (fo) fo->retained_perm = 1u;
            Se64JcVal64 nv; memset(&nv, 0, sizeof(nv));
            nv.type = SE64_JC_VT_OBJECT; nv.obj_handle = fdb_h;
            (void)se64_jc_map_set_unlocked64(st, SE64_JC_JDB_HANDLE, "__formDB", &nv);
        }
    }
    if (fdb_h <= 0) return 0;
    Se64JcObject64 *fdb = se64_jc_get_obj_unlocked64(st, fdb_h);
    if (!fdb) return 0;
    int32_t fi = se64_jc_find_form_idx_unlocked64(fdb, form_id);
    if (fi >= 0 && fdb->items[fi].val.type == SE64_JC_VT_OBJECT) {
        return fdb->items[fi].val.obj_handle;
    }
    if (!create) return 0;
    int32_t entry_h = se64_jc_alloc_obj_unlocked64(st, SE64_JC_KIND_MAP);
    if (entry_h > 0) {
        Se64JcObject64 *eo = se64_jc_get_obj_unlocked64(st, entry_h);
        if (eo) eo->retained_perm = 1u;
        Se64JcVal64 nv; memset(&nv, 0, sizeof(nv));
        nv.type = SE64_JC_VT_OBJECT; nv.obj_handle = entry_h;
        (void)se64_jc_formmap_set_unlocked64(st, fdb_h, form_id, &nv);
    }
    return entry_h;
}

/* ==============================================================================================
 * Recursive JSON Parser & Serializer + Form String Decoding ("__formData|Plugin|0xLocal")
 * ============================================================================================== */
static inline const char *se64_jc_json_ws64(const char *p) {
    while (*p && ((unsigned char)*p <= 0x20u)) ++p;
    return p;
}

static inline char *se64_jc_json_parse_str64(const char **pp) {
    const char *p = *pp;
    if (*p != '"') return NULL;
    ++p;
    size_t cap = 64u, len = 0u;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        if (c == '\\' && *p) {
            char e = *p++;
            switch (e) {
                case '"':  c = '"'; break;
                case '\\': c = '\\'; break;
                case '/':  c = '/'; break;
                case 'b':  c = '\b'; break;
                case 'f':  c = '\f'; break;
                case 'n':  c = '\n'; break;
                case 'r':  c = '\r'; break;
                case 't':  c = '\t'; break;
                case 'u':
                    for (int k = 0; k < 4 && *p; ++k) ++p;
                    c = '?';
                    break;
                default: c = (unsigned char)e; break;
            }
        }
        if (len + 2u >= cap) {
            size_t ncap = cap * 2u;
            if (ncap > 262144u) { free(buf); return NULL; }
            char *nb = (char *)realloc(buf, ncap);
            if (!nb) { free(buf); return NULL; }
            buf = nb; cap = ncap;
        }
        buf[len++] = (char)c;
    }
    if (*p == '"') ++p;
    buf[len] = '\0';
    *pp = p;
    return buf;
}

static inline uint32_t se64_jc_try_decode_form_str64(
    const char *s, const Se64JcResolver64 *res, int *is_form_out
) {
    *is_form_out = 0;
    if (!s || strncmp(s, "__formData|", 11u) != 0) return 0u;
    const char *p1 = s + 11u;
    const char *bar = strchr(p1, '|');
    if (!bar || bar == p1) return 0u;
    *is_form_out = 1;
    char mod_name[260];
    size_t mlen = (size_t)(bar - p1);
    if (mlen >= sizeof(mod_name)) mlen = sizeof(mod_name) - 1u;
    memcpy(mod_name, p1, mlen);
    mod_name[mlen] = '\0';
    uint32_t local_id = (uint32_t)strtoul(bar + 1, NULL, 0);
    if (res && res->decode_fn) {
        return res->decode_fn(res->ctx, mod_name, local_id);
    }
    return local_id;
}

static inline int se64_jc_json_parse_val_unlocked64(
    Se64JcStore64 *st, const char **pp, Se64JcVal64 *out,
    const Se64JcResolver64 *res, int depth
) {
    memset(out, 0, sizeof(*out));
    if (depth > 32) return -1;
    const char *p = se64_jc_json_ws64(*pp);
    if (!*p) return -1;

    if (*p == '{') {
        ++p;
        int32_t h = se64_jc_alloc_obj_unlocked64(st, SE64_JC_KIND_MAP);
        if (!h) return -1;
        p = se64_jc_json_ws64(p);
        if (*p == '}') {
            *pp = p + 1;
            out->type = SE64_JC_VT_OBJECT;
            out->obj_handle = h;
            return 0;
        }
        while (*p) {
            p = se64_jc_json_ws64(p);
            if (*p != '"') break;
            char *k = se64_jc_json_parse_str64(&p);
            if (!k) break;
            p = se64_jc_json_ws64(p);
            if (*p == ':') ++p;
            Se64JcVal64 cv;
            if (se64_jc_json_parse_val_unlocked64(st, &p, &cv, res, depth + 1) == 0) {
                (void)se64_jc_map_set_unlocked64(st, h, k, &cv);
                se64_jc_val_clear64(&cv);
            }
            free(k);
            p = se64_jc_json_ws64(p);
            if (*p == ',') { ++p; continue; }
            if (*p == '}') { ++p; break; }
            break;
        }
        *pp = p;
        out->type = SE64_JC_VT_OBJECT;
        out->obj_handle = h;
        return 0;
    }

    if (*p == '[') {
        ++p;
        int32_t h = se64_jc_alloc_obj_unlocked64(st, SE64_JC_KIND_ARRAY);
        if (!h) return -1;
        p = se64_jc_json_ws64(p);
        if (*p == ']') {
            *pp = p + 1;
            out->type = SE64_JC_VT_OBJECT;
            out->obj_handle = h;
            return 0;
        }
        while (*p) {
            Se64JcVal64 cv;
            if (se64_jc_json_parse_val_unlocked64(st, &p, &cv, res, depth + 1) != 0) break;
            (void)se64_jc_array_add_unlocked64(st, h, &cv, -1);
            se64_jc_val_clear64(&cv);
            p = se64_jc_json_ws64(p);
            if (*p == ',') { ++p; continue; }
            if (*p == ']') { ++p; break; }
            break;
        }
        *pp = p;
        out->type = SE64_JC_VT_OBJECT;
        out->obj_handle = h;
        return 0;
    }

    if (*p == '"') {
        char *s = se64_jc_json_parse_str64(&p);
        *pp = p;
        if (!s) return -1;
        int is_form = 0;
        uint32_t fid = se64_jc_try_decode_form_str64(s, res, &is_form);
        if (is_form) {
            free(s);
            out->type = SE64_JC_VT_FORM;
            out->form_id = fid;
        } else {
            out->type = SE64_JC_VT_STRING;
            out->s_val = s;
        }
        return 0;
    }

    if (strncmp(p, "true", 4u) == 0) {
        *pp = p + 4; out->type = SE64_JC_VT_INT; out->i_val = 1; return 0;
    }
    if (strncmp(p, "false", 5u) == 0) {
        *pp = p + 5; out->type = SE64_JC_VT_INT; out->i_val = 0; return 0;
    }
    if (strncmp(p, "null", 4u) == 0) {
        *pp = p + 4; out->type = SE64_JC_VT_NONE; return 0;
    }

    const char *num_start = p;
    if (*p == '-' || *p == '+') ++p;
    int is_flt = 0;
    while (isdigit((unsigned char)*p)) ++p;
    if (*p == '.' || *p == 'e' || *p == 'E') {
        is_flt = 1;
        if (*p == '.') { ++p; while (isdigit((unsigned char)*p)) ++p; }
        if (*p == 'e' || *p == 'E') {
            ++p;
            if (*p == '-' || *p == '+') ++p;
            while (isdigit((unsigned char)*p)) ++p;
        }
    }
    if (p == num_start) return -1;
    char *endp = NULL;
    if (is_flt) {
        out->type = SE64_JC_VT_FLOAT;
        out->f_val = strtof(num_start, &endp);
    } else {
        out->type = SE64_JC_VT_INT;
        out->i_val = (int32_t)strtol(num_start, &endp, 10);
    }
    *pp = (endp && endp > num_start) ? endp : p;
    return 0;
}

typedef struct Se64JcStrBuf64 {
    char  *data;
    size_t len;
    size_t cap;
} Se64JcStrBuf64;

static inline int se64_jc_sb_append64(Se64JcStrBuf64 *sb, const char *s, size_t n) {
    if (sb->len + n + 1u > sb->cap) {
        size_t ncap = sb->cap ? sb->cap * 2u : 256u;
        while (ncap < sb->len + n + 1u) ncap *= 2u;
        if (ncap > 8u * 1024u * 1024u) return -1;
        char *np = (char *)realloc(sb->data, ncap);
        if (!np) return -1;
        sb->data = np; sb->cap = ncap;
    }
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return 0;
}

static inline void se64_jc_sb_cstr64(Se64JcStrBuf64 *sb, const char *s) {
    (void)se64_jc_sb_append64(sb, s, strlen(s));
}

static inline void se64_jc_sb_jstr64(Se64JcStrBuf64 *sb, const char *s) {
    se64_jc_sb_cstr64(sb, "\"");
    if (s) {
        for (const char *p = s; *p; ++p) {
            unsigned char c = (unsigned char)*p;
            if (c == '"') se64_jc_sb_cstr64(sb, "\\\"");
            else if (c == '\\') se64_jc_sb_cstr64(sb, "\\\\");
            else if (c == '\n') se64_jc_sb_cstr64(sb, "\\n");
            else if (c == '\r') se64_jc_sb_cstr64(sb, "\\r");
            else if (c == '\t') se64_jc_sb_cstr64(sb, "\\t");
            else if (c >= 0x20u) (void)se64_jc_sb_append64(sb, p, 1u);
        }
    }
    se64_jc_sb_cstr64(sb, "\"");
}

static inline void se64_jc_serialize_val_unlocked64(
    Se64JcStore64 *st, const Se64JcVal64 *v, Se64JcStrBuf64 *sb,
    const Se64JcResolver64 *res, int depth
);

static inline void se64_jc_serialize_obj_unlocked64(
    Se64JcStore64 *st, int32_t handle, Se64JcStrBuf64 *sb,
    const Se64JcResolver64 *res, int depth
) {
    if (depth > 32) { se64_jc_sb_cstr64(sb, "null"); return; }
    Se64JcObject64 *o = se64_jc_get_obj_unlocked64(st, handle);
    if (!o) { se64_jc_sb_cstr64(sb, "null"); return; }
    if (o->kind == SE64_JC_KIND_ARRAY) {
        se64_jc_sb_cstr64(sb, "[");
        for (uint32_t i = 0u; i < o->count; ++i) {
            if (i > 0u) se64_jc_sb_cstr64(sb, ",");
            se64_jc_serialize_val_unlocked64(st, &o->items[i].val, sb, res, depth + 1);
        }
        se64_jc_sb_cstr64(sb, "]");
        return;
    }
    se64_jc_sb_cstr64(sb, "{");
    for (uint32_t i = 0u; i < o->count; ++i) {
        if (i > 0u) se64_jc_sb_cstr64(sb, ",");
        char kbuf[128];
        if (o->kind == SE64_JC_KIND_INTMAP) {
            snprintf(kbuf, sizeof(kbuf), "%d", o->items[i].ikey);
            se64_jc_sb_jstr64(sb, kbuf);
        } else if (o->kind == SE64_JC_KIND_FORMMAP) {
            if (res && res->encode_fn && res->encode_fn(res->ctx, o->items[i].fkey, kbuf, sizeof(kbuf)) == 0) {
                se64_jc_sb_jstr64(sb, kbuf);
            } else {
                snprintf(kbuf, sizeof(kbuf), "__formData||0x%x", o->items[i].fkey);
                se64_jc_sb_jstr64(sb, kbuf);
            }
        } else {
            se64_jc_sb_jstr64(sb, o->items[i].skey ? o->items[i].skey : "");
        }
        se64_jc_sb_cstr64(sb, ":");
        se64_jc_serialize_val_unlocked64(st, &o->items[i].val, sb, res, depth + 1);
    }
    se64_jc_sb_cstr64(sb, "}");
}

static inline void se64_jc_serialize_val_unlocked64(
    Se64JcStore64 *st, const Se64JcVal64 *v, Se64JcStrBuf64 *sb,
    const Se64JcResolver64 *res, int depth
) {
    char num[64];
    switch (v->type) {
        case SE64_JC_VT_INT:
            snprintf(num, sizeof(num), "%d", v->i_val);
            se64_jc_sb_cstr64(sb, num);
            break;
        case SE64_JC_VT_FLOAT:
            snprintf(num, sizeof(num), "%.6g", (double)(isfinite(v->f_val) ? v->f_val : 0.0f));
            se64_jc_sb_cstr64(sb, num);
            break;
        case SE64_JC_VT_FORM:
            if (v->form_id == 0u) {
                se64_jc_sb_cstr64(sb, "null");
            } else if (res && res->encode_fn && res->encode_fn(res->ctx, v->form_id, num, sizeof(num)) == 0) {
                se64_jc_sb_jstr64(sb, num);
            } else {
                snprintf(num, sizeof(num), "__formData||0x%x", v->form_id);
                se64_jc_sb_jstr64(sb, num);
            }
            break;
        case SE64_JC_VT_OBJECT:
            se64_jc_serialize_obj_unlocked64(st, v->obj_handle, sb, res, depth);
            break;
        case SE64_JC_VT_STRING:
            se64_jc_sb_jstr64(sb, v->s_val ? v->s_val : "");
            break;
        default:
            se64_jc_sb_cstr64(sb, "null");
            break;
    }
}

/* ==============================================================================================
 * Sandboxed File / Directory Helpers (JCUser/ + Data/ + Mods/, rejects "..")
 * ============================================================================================== */
static inline int se64_jc_resolve_path64(
    const Se64JcStore64 *st, const char *raw, char *abs_out, size_t abs_sz, int for_write
) {
    if (!st || !st->initialized || !raw || !raw[0] || !abs_out || abs_sz < 16u) return -1;
    char norm[SE64_SKSE_STOR_MAX_PATH];
    size_t len = strlen(raw);
    if (len >= sizeof(norm)) return -1;
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)raw[i];
        if (c < 0x20u || c == 0x7fu) return -1;
        norm[i] = (c == '\\') ? '/' : (char)c;
    }
    norm[len] = '\0';

    /* Reject Windows drive letters or parent traversal anywhere */
    if (strchr(norm, ':') != NULL) return -1;
    if (strstr(norm, "..") != NULL) return -1;

    /* If already inside run_dir (e.g. from userDirectory()), verify prefix */
    size_t rlen = strlen(st->run_dir);
    if (norm[0] == '/') {
        if (strncmp(norm, st->run_dir, rlen) == 0 && (norm[rlen] == '/' || norm[rlen] == '\0')) {
            int n = snprintf(abs_out, abs_sz, "%s", norm);
            return (n > 0 && (size_t)n < abs_sz) ? 0 : -1;
        }
        return -1;
    }

    char clean[SE64_SKSE_STOR_MAX_PATH];
    if (se64_skse_sanitize_rel_path64(norm, clean, sizeof(clean), 0) != 0) return -1;
    char low[SE64_SKSE_STOR_MAX_PATH];
    se64_skse_str_lower_copy64(low, sizeof(low), clean);

    if (strncmp(low, "data/", 5u) == 0 || strcmp(low, "data") == 0) {
        if (!for_write) {
            /* Try <runDir>/Mods/<subpath>, then <runDir>/Data/<subpath>, then <runDir>/Game/Data/<subpath> */
            const char *sub = (strlen(clean) > 5u) ? clean + 5u : "";
            int n = snprintf(abs_out, abs_sz, "%s/Mods/%s", st->run_dir, sub);
            struct stat sb;
            if (n > 0 && (size_t)n < abs_sz && stat(abs_out, &sb) == 0) return 0;
            n = snprintf(abs_out, abs_sz, "%s/%s", st->run_dir, clean);
            if (n > 0 && (size_t)n < abs_sz && stat(abs_out, &sb) == 0) return 0;
            n = snprintf(abs_out, abs_sz, "%s/Game/Data/%s", st->run_dir, sub);
            return (n > 0 && (size_t)n < abs_sz) ? 0 : -1;
        }
        int n = snprintf(abs_out, abs_sz, "%s/Mods/%s", st->run_dir, (strlen(clean) > 5u) ? clean + 5u : "");
        return (n > 0 && (size_t)n < abs_sz) ? 0 : -1;
    }
    if (strncmp(low, "skse/", 5u) == 0 || strncmp(low, "mods/", 5u) == 0) {
        int n = snprintf(abs_out, abs_sz, "%s/%s", st->run_dir, clean);
        return (n > 0 && (size_t)n < abs_sz) ? 0 : -1;
    }
    int n = snprintf(abs_out, abs_sz, "%s/%s", st->user_dir, clean);
    return (n > 0 && (size_t)n < abs_sz) ? 0 : -1;
}

static inline char *se64_jc_serialize_to_cstr64(
    Se64JcStore64 *st, int32_t handle, const Se64JcResolver64 *res
) {
    if (!st || !st->initialized) return se64_jc_strdup64("");
    Se64JcStrBuf64 sb;
    memset(&sb, 0, sizeof(sb));
    pthread_mutex_lock(&st->mu);
    se64_jc_serialize_obj_unlocked64(st, handle, &sb, res, 0);
    pthread_mutex_unlock(&st->mu);
    return sb.data ? sb.data : se64_jc_strdup64("null");
}

static inline int32_t se64_jc_parse_json_str64(
    Se64JcStore64 *st, const char *json_text, const Se64JcResolver64 *res
) {
    if (!st || !st->initialized || !json_text) return 0;
    pthread_mutex_lock(&st->mu);
    const char *p = json_text;
    Se64JcVal64 v;
    int32_t h = 0;
    if (se64_jc_json_parse_val_unlocked64(st, &p, &v, res, 0) == 0 && v.type == SE64_JC_VT_OBJECT) {
        h = v.obj_handle;
    } else {
        se64_jc_val_clear64(&v);
    }
    pthread_mutex_unlock(&st->mu);
    return h;
}

static inline int32_t se64_jc_read_from_file64(
    Se64JcStore64 *st, const char *path, const Se64JcResolver64 *res
) {
    char abs[SE64_SKSE_STOR_MAX_PATH];
    if (se64_jc_resolve_path64(st, path, abs, sizeof(abs), 0) != 0) return 0;
    size_t len = 0u;
    char *raw = se64_skse_read_entire_file64(abs, 8u * 1024u * 1024u, &len);
    if (!raw) return 0;
    int32_t h = se64_jc_parse_json_str64(st, raw, res);
    free(raw);
    return h;
}

static inline int se64_jc_write_to_file64(
    Se64JcStore64 *st, int32_t handle, const char *path, const Se64JcResolver64 *res
) {
    char abs[SE64_SKSE_STOR_MAX_PATH];
    if (se64_jc_resolve_path64(st, path, abs, sizeof(abs), 1) != 0) return -1;
    char *slash = strrchr(abs, '/');
    if (slash && slash > abs) {
        char parent[SE64_SKSE_STOR_MAX_PATH];
        size_t plen = (size_t)(slash - abs);
        if (plen < sizeof(parent)) {
            memcpy(parent, abs, plen);
            parent[plen] = '\0';
            (void)se64_skse_mkdirs64(parent);
        }
    }
    char *json = se64_jc_serialize_to_cstr64(st, handle, res);
    if (!json) return -1;
    int rc = se64_skse_atomic_write64(abs, json, strlen(json));
    free(json);
    return rc;
}

static inline int32_t se64_jc_read_from_directory64(
    Se64JcStore64 *st, const char *dir_path, const char *ext, const Se64JcResolver64 *res
) {
    char abs_dir[SE64_SKSE_STOR_MAX_PATH];
    if (se64_jc_resolve_path64(st, dir_path, abs_dir, sizeof(abs_dir), 0) != 0) return 0;
    DIR *dp = opendir(abs_dir);
    if (!dp) return 0;
    int32_t map_h = se64_jc_new_object64(st, SE64_JC_KIND_MAP);
    if (!map_h) { closedir(dp); return 0; }
    const char *want_ext = (ext && ext[0]) ? ext : "";
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (de->d_name[0] == '.') continue;
        size_t nlen = strlen(de->d_name);
        if (want_ext[0]) {
            size_t elen = strlen(want_ext);
            if (nlen < elen || se64_skse_strcasecmp64(de->d_name + nlen - elen, want_ext) != 0) {
                continue;
            }
        }
        char fpath[SE64_SKSE_STOR_MAX_PATH];
        int fn = snprintf(fpath, sizeof(fpath), "%s/%s", abs_dir, de->d_name);
        if (fn <= 0 || (size_t)fn >= sizeof(fpath)) continue;
        char *raw = se64_skse_read_entire_file64(fpath, 4u * 1024u * 1024u, NULL);
        if (!raw) continue;
        int32_t ch = se64_jc_parse_json_str64(st, raw, res);
        free(raw);
        if (ch > 0) {
            pthread_mutex_lock(&st->mu);
            Se64JcVal64 nv; memset(&nv, 0, sizeof(nv));
            nv.type = SE64_JC_VT_OBJECT; nv.obj_handle = ch;
            (void)se64_jc_map_set_unlocked64(st, map_h, de->d_name, &nv);
            pthread_mutex_unlock(&st->mu);
        }
    }
    closedir(dp);
    return map_h;
}

static inline void se64_jc_generate_uuid64(Se64JcStore64 *st, char *out, size_t out_sz) {
    uint64_t a = 0u, b = 0u;
    if (st && st->initialized) {
        pthread_mutex_lock(&st->mu);
        st->uuid_counter = st->uuid_counter * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        a = st->uuid_counter;
        st->uuid_counter = st->uuid_counter * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        b = st->uuid_counter;
        pthread_mutex_unlock(&st->mu);
    } else {
        a = UINT64_C(0x1122334455667788);
        b = UINT64_C(0x99aabbccddeeff00);
    }
    uint32_t d1 = (uint32_t)(a >> 32);
    uint16_t d2 = (uint16_t)(a >> 16);
    uint16_t d3 = (uint16_t)((a & 0x0fffu) | 0x4000u); /* UUID v4 */
    uint16_t d4 = (uint16_t)((b >> 48) & 0x3fffu) | 0x8000u; /* RFC 4122 variant */
    uint64_t d5 = b & UINT64_C(0xffffffffffff);
    snprintf(out, out_sz, "%08x-%04x-%04x-%04x-%012llx",
             d1, d2, d3, d4, (unsigned long long)d5);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_JCONTAINERS64_H */
