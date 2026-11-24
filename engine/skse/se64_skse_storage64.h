/* SE64-SKSE64 Thread-Safe Storage, JSON Persistence, ModEvent/UICallback & Sandboxed File I/O
 *
 * Pure C11 + POSIX (pthread / stdio / stdlib / dirent / sys/stat).
 * ZERO _Thread_local / __thread (Gate G2 compliant).
 * ZERO __attribute__((weak)) on undefined symbols (Gate G3 compliant).
 *
 * Provides native ARM64 backing for:
 *   - StorageUtil (per-FormID + global(0) scalar & typed-list values: Int/Float/String/Form)
 *   - JsonUtil    (in-memory JSON documents persisted under <runDir>/SKSE/Plugins/StorageUtilData/)
 *   - MiscUtil    (sandboxed file I/O under <runDir>/SKSE/ and <runDir>/Data/, no path traversal)
 *   - ModEvent    (handle allocator + typed arg list for SendModEvent / RegisterForModEvent)
 *   - UICallback  (handle allocator + typed arg list for UI.Invoke* callbacks)
 *   - ConsoleUtil (last console message ring buffer + selected reference mirror)
 *   - Input/Menu  (virtual hold/tap key state + menu open/close & key/control listener tables)
 */
#ifndef SE64_SKSE_STORAGE64_H
#define SE64_SKSE_STORAGE64_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_SKSE_STOR_MAX_PATH        = 512u,
    SE64_SKSE_STOR_MAX_KEY         = 128u,
    SE64_SKSE_STOR_MAX_STR         = 4096u,
    SE64_SKSE_STOR_MAX_DOCS        = 64u,
    SE64_SKSE_STOR_MAX_LIST_CAP    = 256u,
    SE64_SKSE_STOR_MAX_MODEVENTS   = 64u,
    SE64_SKSE_STOR_MAX_UICALLBACKS = 64u,
    SE64_SKSE_STOR_MAX_ARGS        = 16u,
    SE64_SKSE_STOR_MAX_LISTENERS   = 256u,
    SE64_SKSE_STOR_MAX_CONSOLE_MSG = 1024u
};

typedef enum Se64SkseValType64 {
    SE64_SKSE_VAL_NONE    = 0,
    SE64_SKSE_VAL_INT     = 1,
    SE64_SKSE_VAL_FLOAT   = 2,
    SE64_SKSE_VAL_STRING  = 3,
    SE64_SKSE_VAL_FORM    = 4,
    SE64_SKSE_VAL_BOOL    = 5,
    SE64_SKSE_VAL_INTLIST = 11,
    SE64_SKSE_VAL_FLTLIST = 12,
    SE64_SKSE_VAL_STRLIST = 13,
    SE64_SKSE_VAL_FRMLIST = 14
} Se64SkseValType64;

typedef struct Se64SkseStorageList64 {
    int32_t  *ints;
    float    *floats;
    char    **strs;
    uint32_t *forms;
    uint32_t  count;
    uint32_t  cap;
} Se64SkseStorageList64;

typedef struct Se64SkseStorageEntry64 {
    uint32_t             obj_form_id; /* 0 = global scope */
    char                 key[SE64_SKSE_STOR_MAX_KEY];
    uint8_t              type;        /* Se64SkseValType64 */
    int32_t              i_val;
    float                f_val;
    uint32_t             form_val;
    char                *s_val;
    Se64SkseStorageList64 list;
} Se64SkseStorageEntry64;

typedef struct Se64SkseJsonDoc64 {
    char                   rel_name[SE64_SKSE_STOR_MAX_PATH];
    uint8_t                dirty;
    uint8_t                load_attempted;
    Se64SkseStorageEntry64 *entries;
    uint32_t               count;
    uint32_t               cap;
} Se64SkseJsonDoc64;

typedef struct Se64SkseEventArg64 {
    uint8_t  type; /* 0=none, 1=int, 2=float, 3=string, 4=form, 5=bool */
    int32_t  i_val;
    float    f_val;
    uint32_t form_val;
    uint8_t  b_val;
    char    *s_val;
} Se64SkseEventArg64;

typedef struct Se64SkseHandleObj64 {
    uint32_t           handle;
    uint8_t            active;
    char               name[SE64_SKSE_STOR_MAX_KEY];
    char               menu[64];
    char               target[SE64_SKSE_STOR_MAX_KEY];
    Se64SkseEventArg64 args[SE64_SKSE_STOR_MAX_ARGS];
    uint32_t           arg_count;
} Se64SkseHandleObj64;

typedef enum Se64SkseListenerKind64 {
    SE64_SKSE_LISTEN_MENU    = 1,
    SE64_SKSE_LISTEN_MODEV   = 2,
    SE64_SKSE_LISTEN_KEY     = 3,
    SE64_SKSE_LISTEN_CONTROL = 4,
    SE64_SKSE_LISTEN_MODEV_FORM = 5
} Se64SkseListenerKind64;

typedef struct Se64SkseListener64 {
    uint8_t  used;
    uint8_t  kind;
    uint64_t vm_handle;
    uint32_t form_id;
    uint32_t code; /* key DX scan code for SE64_SKSE_LISTEN_KEY */
    char     script_name[SE64_SKSE_STOR_MAX_KEY];
    char     filter[SE64_SKSE_STOR_MAX_KEY];   /* menu/event/control name */
    char     callback[SE64_SKSE_STOR_MAX_KEY]; /* callback for ModEvent */
} Se64SkseListener64;

typedef struct Se64SksePendingEvent64 {
    uint8_t            valid;
    uint8_t            is_form_target;
    uint64_t           vm_handle;
    uint32_t           form_id;
    char               script_name[SE64_SKSE_STOR_MAX_KEY];
    char               event_name[SE64_SKSE_STOR_MAX_KEY];
    Se64SkseEventArg64 args[SE64_SKSE_STOR_MAX_ARGS];
    uint32_t           arg_count;
} Se64SksePendingEvent64;

typedef struct Se64SkseStorageStore64 {
    pthread_mutex_t         mu;
    uint8_t                 initialized;
    char                    run_dir[SE64_SKSE_STOR_MAX_PATH];
    char                    data_dir[SE64_SKSE_STOR_MAX_PATH];      /* writable StorageUtilData */
    char                    mods_data_dir[SE64_SKSE_STOR_MAX_PATH]; /* <runDir>/Mods/SKSE/Plugins/StorageUtilData */

    /* StorageUtil global + per-form store */
    Se64SkseStorageEntry64 *mem_entries;
    uint32_t                mem_count;
    uint32_t                mem_cap;

    /* JsonUtil document cache */
    Se64SkseJsonDoc64       docs[SE64_SKSE_STOR_MAX_DOCS];

    /* ModEvent & UICallback handle tables */
    Se64SkseHandleObj64     mod_events[SE64_SKSE_STOR_MAX_MODEVENTS];
    uint32_t                next_mod_handle;
    Se64SkseHandleObj64     ui_callbacks[SE64_SKSE_STOR_MAX_UICALLBACKS];
    uint32_t                next_ui_handle;

    /* Papyrus event registration & pending dispatch queue */
    Se64SkseListener64      listeners[SE64_SKSE_STOR_MAX_LISTENERS];
    Se64SksePendingEvent64  queue[128];
    uint32_t                queue_head;
    uint32_t                queue_count;

    /* Virtual keyboard hold/tap override state (DIK 0..255) */
    uint8_t                 held_keys[256];
    uint8_t                 tap_frames[256];
    uint8_t                 host_keys[256];
    uint32_t                last_keycode;
    char                    last_control[64];

    /* ConsoleUtil buffered state */
    char                    last_console_msg[SE64_SKSE_STOR_MAX_CONSOLE_MSG];
    uint32_t                console_selected_form_id;
} Se64SkseStorageStore64;

/* ---- Internal String & Directory Helpers ---- */

static inline char *se64_skse_strdup64(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1u);
    if (!p) return NULL;
    memcpy(p, s, n + 1u);
    return p;
}

static inline void se64_skse_str_lower_copy64(char *dst, size_t dst_sz, const char *src) {
    if (!dst || !dst_sz) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0u;
    while (src[i] && i + 1u < dst_sz) {
        unsigned char ch = (unsigned char)src[i];
        dst[i] = (char)tolower(ch);
        ++i;
    }
    dst[i] = '\0';
}

static inline int se64_skse_strcasecmp64(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        ++a;
        ++b;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static inline int se64_skse_mkdirs64(const char *dir_path) {
    if (!dir_path || !dir_path[0]) return -1;
    char tmp[SE64_SKSE_STOR_MAX_PATH];
    size_t len = strlen(dir_path);
    if (len >= sizeof(tmp)) return -1;
    memcpy(tmp, dir_path, len + 1u);
    if (len > 1u && tmp[len - 1u] == '/') tmp[len - 1u] = '\0';
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

static inline char *se64_skse_read_entire_file64(
    const char *path, size_t max_bytes, size_t *len_out
) {
    if (len_out) *len_out = 0u;
    if (!path || !path[0] || max_bytes == 0u) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long lsz = ftell(f);
    if (lsz < 0 || (size_t)lsz > max_bytes) {
        fclose(f);
        return NULL;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    size_t sz = (size_t)lsz;
    char *buf = (char *)malloc(sz + 1u);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = (sz > 0u) ? fread(buf, 1u, sz, f) : 0u;
    fclose(f);
    if (got != sz) {
        free(buf);
        return NULL;
    }
    buf[sz] = '\0';
    if (len_out) *len_out = sz;
    return buf;
}

static inline int se64_skse_atomic_write64(
    const char *path, const void *data, size_t len
) {
    if (!path || !path[0] || (len > 0u && !data)) return -1;
    char tmp[1024];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return -1;
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    size_t wrote = (len > 0u) ? fwrite(data, 1u, len, f) : 0u;
    int close_rc = fclose(f);
    if (wrote != len || close_rc != 0) {
        (void)remove(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        (void)remove(tmp);
        return -1;
    }
    return 0;
}

static inline void se64_skse_entry_clear64(Se64SkseStorageEntry64 *e) {
    if (!e) return;
    free(e->s_val);
    e->s_val = NULL;
    free(e->list.ints);
    e->list.ints = NULL;
    free(e->list.floats);
    e->list.floats = NULL;
    if (e->list.strs) {
        for (uint32_t i = 0u; i < e->list.count; ++i) {
            free(e->list.strs[i]);
        }
        free(e->list.strs);
        e->list.strs = NULL;
    }
    free(e->list.forms);
    e->list.forms = NULL;
    e->list.count = 0u;
    e->list.cap = 0u;
    e->i_val = 0;
    e->f_val = 0.0f;
    e->form_val = 0u;
    e->type = SE64_SKSE_VAL_NONE;
}

static inline void se64_skse_args_clear64(Se64SkseEventArg64 *args, uint32_t count) {
    if (!args) return;
    for (uint32_t i = 0u; i < count; ++i) {
        free(args[i].s_val);
        memset(&args[i], 0, sizeof(args[i]));
    }
}

/* ---- Sandbox Path Normalization ---- */

static inline int se64_skse_sanitize_rel_path64(
    const char *raw, char *out, size_t out_sz, int append_json_ext
) {
    if (!raw || !raw[0] || !out || out_sz < 8u) return -1;
    char norm[SE64_SKSE_STOR_MAX_PATH];
    size_t len = strlen(raw);
    if (len >= sizeof(norm) - 8u) return -1;
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)raw[i];
        if (c < 0x20u || c == 0x7fu || c == ':') return -1;
        norm[i] = (c == '\\') ? '/' : (char)c;
    }
    norm[len] = '\0';

    const char *p = norm;
    while (*p == '/') return -1; /* reject absolute POSIX path */
    /* Optional stripping of accidental StorageUtilData/ prefix used by some scripts */
    if (strncmp(p, "StorageUtilData/", 16u) == 0 ||
        strncmp(p, "storageutildata/", 16u) == 0) {
        p += 16u;
    }
    if (!*p) return -1;

    /* Walk path segments and forbid empty, ".", or ".." */
    char clean[SE64_SKSE_STOR_MAX_PATH];
    size_t cpos = 0u;
    while (*p) {
        while (*p == '/') ++p;
        if (!*p) break;
        const char *seg_start = p;
        while (*p && *p != '/') ++p;
        size_t slen = (size_t)(p - seg_start);
        if (slen == 0u || (slen == 1u && seg_start[0] == '.') ||
            (slen == 2u && seg_start[0] == '.' && seg_start[1] == '.')) {
            return -1;
        }
        if (cpos > 0u) {
            if (cpos + 1u >= sizeof(clean)) return -1;
            clean[cpos++] = '/';
        }
        if (cpos + slen >= sizeof(clean)) return -1;
        memcpy(clean + cpos, seg_start, slen);
        cpos += slen;
    }
    if (cpos == 0u) return -1;
    clean[cpos] = '\0';

    if (append_json_ext) {
        int has_json = (cpos >= 5u && se64_skse_strcasecmp64(clean + cpos - 5u, ".json") == 0);
        if (!has_json) {
            if (cpos + 5u >= out_sz) return -1;
            memcpy(out, clean, cpos);
            memcpy(out + cpos, ".json", 6u);
            return 0;
        }
    }
    if (cpos + 1u > out_sz) return -1;
    memcpy(out, clean, cpos + 1u);
    return 0;
}

static inline int se64_skse_resolve_json_path64(
    const Se64SkseStorageStore64 *st, const char *file_name,
    char *rel_out, size_t rel_sz, char *abs_out, size_t abs_sz
) {
    if (!st || !st->data_dir[0]) return -1;
    char rel[SE64_SKSE_STOR_MAX_PATH];
    if (se64_skse_sanitize_rel_path64(file_name, rel, sizeof(rel), 1) != 0) return -1;
    if (rel_out && rel_sz) {
        if (strlen(rel) + 1u > rel_sz) return -1;
        strcpy(rel_out, rel);
    }
    if (abs_out && abs_sz) {
        int n = snprintf(abs_out, abs_sz, "%s/%s", st->data_dir, rel);
        if (n < 0 || (size_t)n >= abs_sz) return -1;
    }
    return 0;
}

static inline int se64_skse_resolve_misc_path64(
    const Se64SkseStorageStore64 *st, const char *raw_path,
    char *abs_out, size_t abs_sz
) {
    if (!st || !st->run_dir[0] || !abs_out || !abs_sz) return -1;
    char norm[SE64_SKSE_STOR_MAX_PATH];
    if (se64_skse_sanitize_rel_path64(raw_path, norm, sizeof(norm), 0) != 0) return -1;

    /* Allow only Data/... or SKSE/... relative paths inside <runDir> */
    char low_head[6];
    se64_skse_str_lower_copy64(low_head, sizeof(low_head), norm);
    int allowed = (strncmp(low_head, "data/", 5u) == 0 ||
                   strcmp(low_head, "data") == 0 ||
                   strncmp(low_head, "skse/", 5u) == 0 ||
                   strcmp(low_head, "skse") == 0);
    if (!allowed) {
        /* Also allow plain filename relative to StorageUtilData */
        if (strchr(norm, '/') != NULL) return -1;
        int n = snprintf(abs_out, abs_sz, "%s/%s", st->data_dir, norm);
        return (n > 0 && (size_t)n < abs_sz) ? 0 : -1;
    }
    int n = snprintf(abs_out, abs_sz, "%s/%s", st->run_dir, norm);
    return (n > 0 && (size_t)n < abs_sz) ? 0 : -1;
}

/* ---- Entry Table Search / Upsert (caller holds store->mu) ---- */

static inline Se64SkseStorageEntry64 *se64_skse_find_entry_unlocked64(
    Se64SkseStorageEntry64 *arr, uint32_t count,
    uint32_t obj_form_id, const char *key, uint8_t type_filter
) {
    if (!arr || !key || !key[0]) return NULL;
    for (uint32_t i = 0u; i < count; ++i) {
        if (arr[i].obj_form_id != obj_form_id) continue;
        if (type_filter != SE64_SKSE_VAL_NONE && arr[i].type != type_filter) continue;
        if (se64_skse_strcasecmp64(arr[i].key, key) == 0) return &arr[i];
    }
    return NULL;
}

static inline Se64SkseStorageEntry64 *se64_skse_upsert_entry_unlocked64(
    Se64SkseStorageEntry64 **arr_io, uint32_t *count_io, uint32_t *cap_io,
    uint32_t obj_form_id, const char *key, uint8_t new_type
) {
    if (!arr_io || !count_io || !cap_io || !key || !key[0]) return NULL;
    Se64SkseStorageEntry64 *arr = *arr_io;
    uint32_t cnt = *count_io;
    for (uint32_t i = 0u; i < cnt; ++i) {
        if (arr[i].obj_form_id == obj_form_id &&
            se64_skse_strcasecmp64(arr[i].key, key) == 0) {
            if (arr[i].type != new_type && new_type != SE64_SKSE_VAL_NONE) {
                se64_skse_entry_clear64(&arr[i]);
                arr[i].type = new_type;
            }
            return &arr[i];
        }
    }
    if (cnt >= *cap_io) {
        uint32_t ncap = (*cap_io == 0u) ? 32u : (*cap_io * 2u);
        if (ncap > 65536u) return NULL;
        Se64SkseStorageEntry64 *nptr = (Se64SkseStorageEntry64 *)realloc(
            arr, (size_t)ncap * sizeof(*nptr)
        );
        if (!nptr) return NULL;
        *arr_io = nptr;
        *cap_io = ncap;
        arr = nptr;
    }
    Se64SkseStorageEntry64 *e = &arr[cnt];
    memset(e, 0, sizeof(*e));
    e->obj_form_id = obj_form_id;
    se64_skse_str_lower_copy64(e->key, sizeof(e->key), key);
    e->type = new_type;
    *count_io = cnt + 1u;
    return e;
}

static inline int se64_skse_unset_entry_unlocked64(
    Se64SkseStorageEntry64 *arr, uint32_t *count_io,
    uint32_t obj_form_id, const char *key, uint8_t type_filter
) {
    if (!arr || !count_io || !key || !key[0]) return 0;
    uint32_t cnt = *count_io;
    for (uint32_t i = 0u; i < cnt; ++i) {
        if (arr[i].obj_form_id != obj_form_id) continue;
        if (type_filter != SE64_SKSE_VAL_NONE && arr[i].type != type_filter) continue;
        if (se64_skse_strcasecmp64(arr[i].key, key) == 0) {
            se64_skse_entry_clear64(&arr[i]);
            if (i + 1u < cnt) arr[i] = arr[cnt - 1u];
            memset(&arr[cnt - 1u], 0, sizeof(arr[cnt - 1u]));
            *count_io = cnt - 1u;
            return 1;
        }
    }
    return 0;
}

/* ---- Typed List Helpers ---- */

static inline int se64_skse_list_ensure_cap64(Se64SkseStorageList64 *l, uint8_t kind, uint32_t need) {
    if (!l || need > 65536u) return -1;
    if (need <= l->cap) return 0;
    uint32_t ncap = (l->cap == 0u) ? 8u : l->cap;
    while (ncap < need) ncap *= 2u;
    if (kind == SE64_SKSE_VAL_INTLIST) {
        int32_t *p = (int32_t *)realloc(l->ints, (size_t)ncap * sizeof(int32_t));
        if (!p) return -1;
        l->ints = p;
    } else if (kind == SE64_SKSE_VAL_FLTLIST) {
        float *p = (float *)realloc(l->floats, (size_t)ncap * sizeof(float));
        if (!p) return -1;
        l->floats = p;
    } else if (kind == SE64_SKSE_VAL_STRLIST) {
        char **p = (char **)realloc(l->strs, (size_t)ncap * sizeof(char *));
        if (!p) return -1;
        for (uint32_t i = l->cap; i < ncap; ++i) p[i] = NULL;
        l->strs = p;
    } else if (kind == SE64_SKSE_VAL_FRMLIST) {
        uint32_t *p = (uint32_t *)realloc(l->forms, (size_t)ncap * sizeof(uint32_t));
        if (!p) return -1;
        l->forms = p;
    } else {
        return -1;
    }
    l->cap = ncap;
    return 0;
}

/* ---- Recursive-Descent JSON Parser / Serializer (for JsonUtil) ---- */

typedef struct Se64SkseJsonCur64 {
    const char *p;
    const char *end;
} Se64SkseJsonCur64;

static inline void se64_skse_json_ws64(Se64SkseJsonCur64 *c) {
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n')) {
        ++c->p;
    }
}

static inline char *se64_skse_json_parse_string64(Se64SkseJsonCur64 *c) {
    se64_skse_json_ws64(c);
    if (c->p >= c->end || *c->p != '"') return NULL;
    ++c->p;
    size_t cap = 64u, len = 0u;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    while (c->p < c->end) {
        char ch = *c->p++;
        if (ch == '"') {
            buf[len] = '\0';
            return buf;
        }
        if (ch == '\\') {
            if (c->p >= c->end) { free(buf); return NULL; }
            char esc = *c->p++;
            switch (esc) {
                case '"':  ch = '"';  break;
                case '\\': ch = '\\'; break;
                case '/':  ch = '/';  break;
                case 'b':  ch = '\b'; break;
                case 'f':  ch = '\f'; break;
                case 'n':  ch = '\n'; break;
                case 'r':  ch = '\r'; break;
                case 't':  ch = '\t'; break;
                case 'u': {
                    if (c->p + 4 > c->end) { free(buf); return NULL; }
                    unsigned code = 0u;
                    for (int i = 0; i < 4; ++i) {
                        char hc = c->p[i];
                        code <<= 4;
                        if (hc >= '0' && hc <= '9') code |= (unsigned)(hc - '0');
                        else if (hc >= 'a' && hc <= 'f') code |= (unsigned)(hc - 'a' + 10);
                        else if (hc >= 'A' && hc <= 'F') code |= (unsigned)(hc - 'A' + 10);
                        else { free(buf); return NULL; }
                    }
                    c->p += 4;
                    ch = (code <= 0x7fu) ? (char)code : '?';
                    break;
                }
                default: ch = esc; break;
            }
        }
        if (len + 2u > cap) {
            if (cap >= 1048576u) { free(buf); return NULL; }
            cap *= 2u;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) { free(buf); return NULL; }
            buf = nb;
        }
        buf[len++] = ch;
    }
    free(buf);
    return NULL;
}

static inline int se64_skse_json_parse_number64(
    Se64SkseJsonCur64 *c, int *is_float_out, int64_t *i_out, double *d_out
) {
    se64_skse_json_ws64(c);
    if (c->p >= c->end) return -1;
    const char *start = c->p;
    if (*c->p == '-') ++c->p;
    if (c->p >= c->end || !isdigit((unsigned char)*c->p)) return -1;
    while (c->p < c->end && isdigit((unsigned char)*c->p)) ++c->p;
    int is_flt = 0;
    if (c->p < c->end && *c->p == '.') {
        is_flt = 1;
        ++c->p;
        while (c->p < c->end && isdigit((unsigned char)*c->p)) ++c->p;
    }
    if (c->p < c->end && (*c->p == 'e' || *c->p == 'E')) {
        is_flt = 1;
        ++c->p;
        if (c->p < c->end && (*c->p == '+' || *c->p == '-')) ++c->p;
        while (c->p < c->end && isdigit((unsigned char)*c->p)) ++c->p;
    }
    size_t n = (size_t)(c->p - start);
    if (n == 0u || n >= 64u) return -1;
    char tmp[64];
    memcpy(tmp, start, n);
    tmp[n] = '\0';
    *is_float_out = is_flt;
    if (is_flt) {
        *d_out = strtod(tmp, NULL);
        *i_out = (int64_t)*d_out;
    } else {
        *i_out = strtoll(tmp, NULL, 10);
        *d_out = (double)*i_out;
    }
    return 0;
}

static inline int se64_skse_json_skip_value64(Se64SkseJsonCur64 *c, int depth);

static inline int se64_skse_json_skip_composite64(Se64SkseJsonCur64 *c, int depth, char close_ch) {
    ++c->p;
    se64_skse_json_ws64(c);
    if (c->p < c->end && *c->p == close_ch) { ++c->p; return 0; }
    while (c->p < c->end) {
        if (close_ch == '}') {
            char *k = se64_skse_json_parse_string64(c);
            free(k);
            if (!k) return -1;
            se64_skse_json_ws64(c);
            if (c->p >= c->end || *c->p != ':') return -1;
            ++c->p;
        }
        if (se64_skse_json_skip_value64(c, depth + 1) != 0) return -1;
        se64_skse_json_ws64(c);
        if (c->p < c->end && *c->p == ',') { ++c->p; continue; }
        if (c->p < c->end && *c->p == close_ch) { ++c->p; return 0; }
        return -1;
    }
    return -1;
}

static inline int se64_skse_json_skip_value64(Se64SkseJsonCur64 *c, int depth) {
    if (depth > 32) return -1;
    se64_skse_json_ws64(c);
    if (c->p >= c->end) return -1;
    char ch = *c->p;
    if (ch == '"') {
        char *s = se64_skse_json_parse_string64(c);
        free(s);
        return s ? 0 : -1;
    }
    if (ch == '{') return se64_skse_json_skip_composite64(c, depth, '}');
    if (ch == '[') return se64_skse_json_skip_composite64(c, depth, ']');
    if (c->p + 4 <= c->end && strncmp(c->p, "true", 4u) == 0) { c->p += 4; return 0; }
    if (c->p + 5 <= c->end && strncmp(c->p, "false", 5u) == 0) { c->p += 5; return 0; }
    if (c->p + 4 <= c->end && strncmp(c->p, "null", 4u) == 0) { c->p += 4; return 0; }
    int is_flt = 0; int64_t iv = 0; double dv = 0.0;
    return se64_skse_json_parse_number64(c, &is_flt, &iv, &dv);
}

static inline int se64_skse_json_parse_nested_unlocked64(
    Se64SkseJsonDoc64 *doc, const char *prefix, Se64SkseJsonCur64 *c, int depth
) {
    if (depth > 24) return -1;
    se64_skse_json_ws64(c);
    if (c->p >= c->end) return -1;
    char ch = *c->p;
    if (ch == '{') {
        ++c->p;
        se64_skse_json_ws64(c);
        if (c->p < c->end && *c->p == '}') { ++c->p; return 0; }
        while (c->p < c->end) {
            char *k = se64_skse_json_parse_string64(c);
            if (!k) return -1;
            se64_skse_json_ws64(c);
            if (c->p >= c->end || *c->p != ':') { free(k); return -1; }
            ++c->p;
            char sub[SE64_SKSE_STOR_MAX_KEY];
            snprintf(sub, sizeof(sub), "%.60s.%.60s", prefix, k);
            free(k);
            if (se64_skse_json_parse_nested_unlocked64(doc, sub, c, depth + 1) != 0) return -1;
            se64_skse_json_ws64(c);
            if (c->p < c->end && *c->p == ',') { ++c->p; continue; }
            if (c->p < c->end && *c->p == '}') { ++c->p; return 0; }
            return -1;
        }
        return -1;
    }
    if (ch == '[') {
        ++c->p;
        se64_skse_json_ws64(c);
        if (c->p < c->end && *c->p == ']') { ++c->p; return 0; }
        uint32_t idx = 0u;
        while (c->p < c->end) {
            char sub[SE64_SKSE_STOR_MAX_KEY];
            snprintf(sub, sizeof(sub), "%.100s[%u]", prefix, idx++);
            if (se64_skse_json_parse_nested_unlocked64(doc, sub, c, depth + 1) != 0) return -1;
            se64_skse_json_ws64(c);
            if (c->p < c->end && *c->p == ',') { ++c->p; continue; }
            if (c->p < c->end && *c->p == ']') { ++c->p; return 0; }
            return -1;
        }
        return -1;
    }
    if (ch == '"') {
        char *sv = se64_skse_json_parse_string64(c);
        if (!sv) return -1;
        Se64SkseStorageEntry64 *e = se64_skse_upsert_entry_unlocked64(
            &doc->entries, &doc->count, &doc->cap, 0u, prefix, SE64_SKSE_VAL_STRING);
        if (e) { free(e->s_val); e->s_val = sv; }
        else free(sv);
        return 0;
    }
    if (c->p + 4 <= c->end && strncmp(c->p, "true", 4u) == 0) {
        c->p += 4;
        Se64SkseStorageEntry64 *e = se64_skse_upsert_entry_unlocked64(
            &doc->entries, &doc->count, &doc->cap, 0u, prefix, SE64_SKSE_VAL_INT);
        if (e) { e->i_val = 1; e->f_val = 1.0f; }
        return 0;
    }
    if (c->p + 5 <= c->end && strncmp(c->p, "false", 5u) == 0) {
        c->p += 5;
        Se64SkseStorageEntry64 *e = se64_skse_upsert_entry_unlocked64(
            &doc->entries, &doc->count, &doc->cap, 0u, prefix, SE64_SKSE_VAL_INT);
        if (e) { e->i_val = 0; e->f_val = 0.0f; }
        return 0;
    }
    if (c->p + 4 <= c->end && strncmp(c->p, "null", 4u) == 0) {
        c->p += 4;
        return 0;
    }
    int is_flt = 0; int64_t iv = 0; double dv = 0.0;
    if (se64_skse_json_parse_number64(c, &is_flt, &iv, &dv) != 0) return -1;
    Se64SkseStorageEntry64 *e = se64_skse_upsert_entry_unlocked64(
        &doc->entries, &doc->count, &doc->cap, 0u, prefix,
        is_flt ? SE64_SKSE_VAL_FLOAT : SE64_SKSE_VAL_INT);
    if (e) {
        e->i_val = (int32_t)iv;
        e->f_val = (float)dv;
    }
    return 0;
}

static inline int se64_skse_json_parse_section64(
    Se64SkseJsonDoc64 *doc, const char *sec_name, Se64SkseJsonCur64 *c
) {
    uint8_t val_type = SE64_SKSE_VAL_NONE;
    if (strcmp(sec_name, "int") == 0) val_type = SE64_SKSE_VAL_INT;
    else if (strcmp(sec_name, "float") == 0) val_type = SE64_SKSE_VAL_FLOAT;
    else if (strcmp(sec_name, "string") == 0) val_type = SE64_SKSE_VAL_STRING;
    else if (strcmp(sec_name, "form") == 0) val_type = SE64_SKSE_VAL_FORM;
    else if (strcmp(sec_name, "intList") == 0) val_type = SE64_SKSE_VAL_INTLIST;
    else if (strcmp(sec_name, "floatList") == 0) val_type = SE64_SKSE_VAL_FLTLIST;
    else if (strcmp(sec_name, "stringList") == 0) val_type = SE64_SKSE_VAL_STRLIST;
    else if (strcmp(sec_name, "formList") == 0) val_type = SE64_SKSE_VAL_FRMLIST;
    else {
        char prefix[SE64_SKSE_STOR_MAX_KEY];
        snprintf(prefix, sizeof(prefix), ".%s", sec_name);
        return se64_skse_json_parse_nested_unlocked64(doc, prefix, c, 1);
    }

    se64_skse_json_ws64(c);
    if (c->p >= c->end || *c->p != '{') return -1;
    ++c->p;
    se64_skse_json_ws64(c);
    if (c->p < c->end && *c->p == '}') { ++c->p; return 0; }

    while (c->p < c->end) {
        char *key = se64_skse_json_parse_string64(c);
        if (!key) return -1;
        se64_skse_json_ws64(c);
        if (c->p >= c->end || *c->p != ':') { free(key); return -1; }
        ++c->p;
        se64_skse_json_ws64(c);

        if (val_type == SE64_SKSE_VAL_INT || val_type == SE64_SKSE_VAL_FLOAT ||
            val_type == SE64_SKSE_VAL_FORM) {
            int is_flt = 0; int64_t iv = 0; double dv = 0.0;
            if (val_type == SE64_SKSE_VAL_FORM && c->p < c->end && *c->p == '"') {
                char *fs = se64_skse_json_parse_string64(c);
                if (!fs) { free(key); return -1; }
                iv = (int64_t)strtoull(fs, NULL, 0);
                free(fs);
            } else if (se64_skse_json_parse_number64(c, &is_flt, &iv, &dv) != 0) {
                free(key);
                return -1;
            }
            Se64SkseStorageEntry64 *e = se64_skse_upsert_entry_unlocked64(
                &doc->entries, &doc->count, &doc->cap, 0u, key, val_type
            );
            if (e) {
                if (val_type == SE64_SKSE_VAL_INT) e->i_val = (int32_t)iv;
                else if (val_type == SE64_SKSE_VAL_FLOAT) e->f_val = (float)dv;
                else e->form_val = (uint32_t)iv;
            }
        } else if (val_type == SE64_SKSE_VAL_STRING) {
            char *sv = se64_skse_json_parse_string64(c);
            if (!sv) { free(key); return -1; }
            Se64SkseStorageEntry64 *e = se64_skse_upsert_entry_unlocked64(
                &doc->entries, &doc->count, &doc->cap, 0u, key, val_type
            );
            if (e) { free(e->s_val); e->s_val = sv; }
            else free(sv);
        } else {
            /* List section: [...] */
            if (c->p >= c->end || *c->p != '[') { free(key); return -1; }
            ++c->p;
            Se64SkseStorageEntry64 *e = se64_skse_upsert_entry_unlocked64(
                &doc->entries, &doc->count, &doc->cap, 0u, key, val_type
            );
            if (e) {
                se64_skse_entry_clear64(e);
                e->type = val_type;
            }
            se64_skse_json_ws64(c);
            if (c->p < c->end && *c->p == ']') {
                ++c->p;
            } else {
                while (c->p < c->end) {
                    se64_skse_json_ws64(c);
                    if (val_type == SE64_SKSE_VAL_STRLIST) {
                        char *sv = se64_skse_json_parse_string64(c);
                        if (!sv) { free(key); return -1; }
                        if (e && se64_skse_list_ensure_cap64(&e->list, val_type, e->list.count + 1u) == 0) {
                            e->list.strs[e->list.count++] = sv;
                        } else {
                            free(sv);
                        }
                    } else {
                        int is_flt = 0; int64_t iv = 0; double dv = 0.0;
                        if (val_type == SE64_SKSE_VAL_FRMLIST && c->p < c->end && *c->p == '"') {
                            char *fs = se64_skse_json_parse_string64(c);
                            if (!fs) { free(key); return -1; }
                            iv = (int64_t)strtoull(fs, NULL, 0);
                            free(fs);
                        } else if (se64_skse_json_parse_number64(c, &is_flt, &iv, &dv) != 0) {
                            free(key);
                            return -1;
                        }
                        if (e && se64_skse_list_ensure_cap64(&e->list, val_type, e->list.count + 1u) == 0) {
                            uint32_t idx = e->list.count++;
                            if (val_type == SE64_SKSE_VAL_INTLIST) e->list.ints[idx] = (int32_t)iv;
                            else if (val_type == SE64_SKSE_VAL_FLTLIST) e->list.floats[idx] = (float)dv;
                            else e->list.forms[idx] = (uint32_t)iv;
                        }
                    }
                    se64_skse_json_ws64(c);
                    if (c->p < c->end && *c->p == ',') { ++c->p; continue; }
                    if (c->p < c->end && *c->p == ']') { ++c->p; break; }
                    free(key);
                    return -1;
                }
            }
        }
        free(key);
        se64_skse_json_ws64(c);
        if (c->p < c->end && *c->p == ',') { ++c->p; continue; }
        if (c->p < c->end && *c->p == '}') { ++c->p; return 0; }
        return -1;
    }
    return -1;
}

static inline void se64_skse_json_write_escaped64(FILE *f, const char *s) {
    fputc('"', f);
    if (s) {
        for (; *s; ++s) {
            unsigned char ch = (unsigned char)*s;
            if (ch == '"') fputs("\\\"", f);
            else if (ch == '\\') fputs("\\\\", f);
            else if (ch == '\b') fputs("\\b", f);
            else if (ch == '\f') fputs("\\f", f);
            else if (ch == '\n') fputs("\\n", f);
            else if (ch == '\r') fputs("\\r", f);
            else if (ch == '\t') fputs("\\t", f);
            else if (ch < 0x20u) fprintf(f, "\\u%04x", (unsigned)ch);
            else fputc((int)ch, f);
        }
    }
    fputc('"', f);
}

static inline int se64_skse_json_save_doc_unlocked64(
    Se64SkseStorageStore64 *st, Se64SkseJsonDoc64 *doc
) {
    if (!st || !doc || !doc->rel_name[0]) return -1;
    char abs_path[SE64_SKSE_STOR_MAX_PATH];
    if (se64_skse_resolve_json_path64(st, doc->rel_name, NULL, 0u, abs_path, sizeof(abs_path)) != 0)
        return -1;
    /* Ensure parent directory exists */
    char dir_buf[SE64_SKSE_STOR_MAX_PATH];
    snprintf(dir_buf, sizeof(dir_buf), "%s", abs_path);
    char *slash = strrchr(dir_buf, '/');
    if (slash) {
        *slash = '\0';
        if (se64_skse_mkdirs64(dir_buf) != 0) return -1;
    }

    char tmp_path[SE64_SKSE_STOR_MAX_PATH + 16];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", abs_path);
    FILE *f = fopen(tmp_path, "wb");
    if (!f) return -1;

    static const uint8_t kSecTypes[8] = {
        SE64_SKSE_VAL_INT, SE64_SKSE_VAL_FLOAT, SE64_SKSE_VAL_STRING, SE64_SKSE_VAL_FORM,
        SE64_SKSE_VAL_INTLIST, SE64_SKSE_VAL_FLTLIST, SE64_SKSE_VAL_STRLIST, SE64_SKSE_VAL_FRMLIST
    };
    static const char *kSecNames[8] = {
        "int", "float", "string", "form",
        "intList", "floatList", "stringList", "formList"
    };

    fputs("{\n", f);
    int first_sec = 1;
    for (int s = 0; s < 8; ++s) {
        uint8_t stype = kSecTypes[s];
        uint32_t match_cnt = 0u;
        for (uint32_t i = 0u; i < doc->count; ++i) {
            if (doc->entries[i].type == stype) ++match_cnt;
        }
        if (match_cnt == 0u) continue;
        if (!first_sec) fputs(",\n", f);
        first_sec = 0;
        fprintf(f, "  \"%s\": {\n", kSecNames[s]);
        int first_k = 1;
        for (uint32_t i = 0u; i < doc->count; ++i) {
            const Se64SkseStorageEntry64 *e = &doc->entries[i];
            if (e->type != stype) continue;
            if (!first_k) fputs(",\n", f);
            first_k = 0;
            fputs("    ", f);
            se64_skse_json_write_escaped64(f, e->key);
            fputs(": ", f);
            if (stype == SE64_SKSE_VAL_INT) {
                fprintf(f, "%d", (int)e->i_val);
            } else if (stype == SE64_SKSE_VAL_FLOAT) {
                double d = isfinite((double)e->f_val) ? (double)e->f_val : 0.0;
                fprintf(f, "%.9g", d);
            } else if (stype == SE64_SKSE_VAL_STRING) {
                se64_skse_json_write_escaped64(f, e->s_val ? e->s_val : "");
            } else if (stype == SE64_SKSE_VAL_FORM) {
                fprintf(f, "%u", (unsigned)e->form_val);
            } else {
                fputc('[', f);
                for (uint32_t j = 0u; j < e->list.count; ++j) {
                    if (j > 0u) fputs(", ", f);
                    if (stype == SE64_SKSE_VAL_INTLIST) fprintf(f, "%d", (int)e->list.ints[j]);
                    else if (stype == SE64_SKSE_VAL_FLTLIST) {
                        double d = isfinite((double)e->list.floats[j]) ? (double)e->list.floats[j] : 0.0;
                        fprintf(f, "%.9g", d);
                    } else if (stype == SE64_SKSE_VAL_STRLIST) {
                        se64_skse_json_write_escaped64(f, e->list.strs[j] ? e->list.strs[j] : "");
                    } else {
                        fprintf(f, "%u", (unsigned)e->list.forms[j]);
                    }
                }
                fputc(']', f);
            }
        }
        fputs("\n  }", f);
    }
    fputs("\n}\n", f);
    int werr = ferror(f);
    if (fclose(f) != 0 || werr != 0) {
        remove(tmp_path);
        return -1;
    }
    if (rename(tmp_path, abs_path) != 0) {
        remove(tmp_path);
        return -1;
    }
    doc->dirty = 0u;
    return 0;
}

static inline int se64_skse_json_load_doc_unlocked64(
    Se64SkseStorageStore64 *st, Se64SkseJsonDoc64 *doc
) {
    char abs_path[SE64_SKSE_STOR_MAX_PATH];
    if (se64_skse_resolve_json_path64(st, doc->rel_name, NULL, 0u, abs_path, sizeof(abs_path)) != 0)
        return -1;
    doc->load_attempted = 1u;
    FILE *f = fopen(abs_path, "rb");
    if (!f && st->mods_data_dir[0]) {
        char mods_path[SE64_SKSE_STOR_MAX_PATH];
        int n = snprintf(mods_path, sizeof(mods_path), "%s/%s", st->mods_data_dir, doc->rel_name);
        if (n > 0 && (size_t)n < sizeof(mods_path)) f = fopen(mods_path, "rb");
    }
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 4 * 1024 * 1024) { fclose(f); return -1; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(f); return -1; }
    size_t got = fread(buf, 1u, (size_t)sz, f);
    fclose(f);
    buf[got] = '\0';

    /* Clear existing entries before loading */
    for (uint32_t i = 0u; i < doc->count; ++i) se64_skse_entry_clear64(&doc->entries[i]);
    doc->count = 0u;

    Se64SkseJsonCur64 cur = { buf, buf + got };
    se64_skse_json_ws64(&cur);
    if (cur.p >= cur.end || *cur.p != '{') { free(buf); return -1; }
    ++cur.p;
    se64_skse_json_ws64(&cur);
    int rc = 0;
    if (cur.p < cur.end && *cur.p == '}') {
        ++cur.p;
    } else {
        while (cur.p < cur.end) {
            char *sec = se64_skse_json_parse_string64(&cur);
            if (!sec) { rc = -1; break; }
            se64_skse_json_ws64(&cur);
            if (cur.p >= cur.end || *cur.p != ':') { free(sec); rc = -1; break; }
            ++cur.p;
            rc = se64_skse_json_parse_section64(doc, sec, &cur);
            free(sec);
            if (rc != 0) break;
            se64_skse_json_ws64(&cur);
            if (cur.p < cur.end && *cur.p == ',') { ++cur.p; continue; }
            if (cur.p < cur.end && *cur.p == '}') { ++cur.p; break; }
            rc = -1;
            break;
        }
    }
    free(buf);
    doc->dirty = 0u;
    return rc;
}

static inline Se64SkseJsonDoc64 *se64_skse_get_doc_unlocked64(
    Se64SkseStorageStore64 *st, const char *file_name, int auto_load
) {
    char rel[SE64_SKSE_STOR_MAX_PATH];
    if (se64_skse_resolve_json_path64(st, file_name, rel, sizeof(rel), NULL, 0u) != 0) return NULL;
    Se64SkseJsonDoc64 *free_slot = NULL;
    for (uint32_t i = 0u; i < SE64_SKSE_STOR_MAX_DOCS; ++i) {
        if (st->docs[i].rel_name[0]) {
            if (se64_skse_strcasecmp64(st->docs[i].rel_name, rel) == 0) {
                if (auto_load && !st->docs[i].load_attempted) {
                    (void)se64_skse_json_load_doc_unlocked64(st, &st->docs[i]);
                }
                return &st->docs[i];
            }
        } else if (!free_slot) {
            free_slot = &st->docs[i];
        }
    }
    if (!free_slot) return NULL;
    memset(free_slot, 0, sizeof(*free_slot));
    snprintf(free_slot->rel_name, sizeof(free_slot->rel_name), "%s", rel);
    if (auto_load) (void)se64_skse_json_load_doc_unlocked64(st, free_slot);
    return free_slot;
}

/* ---- Public Lifecycle ---- */

static inline int se64_skse_storage_init64(Se64SkseStorageStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->next_mod_handle = 1u;
    st->next_ui_handle = 1u;
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';
    snprintf(st->data_dir, sizeof(st->data_dir), "%s/SKSE/Plugins/StorageUtilData", st->run_dir);
    snprintf(st->mods_data_dir, sizeof(st->mods_data_dir), "%s/Mods/SKSE/Plugins/StorageUtilData", st->run_dir);
    (void)se64_skse_mkdirs64(st->data_dir);
    if (access(st->data_dir, W_OK) != 0) {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            char fb[SE64_SKSE_STOR_MAX_PATH];
            int n = snprintf(fb, sizeof(fb), "%s/SKSE/Plugins/StorageUtilData", home);
            if (n > 0 && (size_t)n < sizeof(fb) && se64_skse_mkdirs64(fb) == 0 && access(fb, W_OK) == 0) {
                snprintf(st->data_dir, sizeof(st->data_dir), "%s", fb);
            }
        }
    }
    st->initialized = 1u;
    return 0;
}

static inline void se64_skse_storage_destroy64(Se64SkseStorageStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 0u; i < SE64_SKSE_STOR_MAX_DOCS; ++i) {
        if (st->docs[i].rel_name[0] && st->docs[i].dirty) {
            (void)se64_skse_json_save_doc_unlocked64(st, &st->docs[i]);
        }
        for (uint32_t j = 0u; j < st->docs[i].count; ++j) {
            se64_skse_entry_clear64(&st->docs[i].entries[j]);
        }
        free(st->docs[i].entries);
        st->docs[i].entries = NULL;
        st->docs[i].count = 0u;
        st->docs[i].cap = 0u;
    }
    for (uint32_t i = 0u; i < st->mem_count; ++i) {
        se64_skse_entry_clear64(&st->mem_entries[i]);
    }
    free(st->mem_entries);
    st->mem_entries = NULL;
    st->mem_count = 0u;
    st->mem_cap = 0u;

    for (uint32_t i = 0u; i < SE64_SKSE_STOR_MAX_MODEVENTS; ++i) {
        se64_skse_args_clear64(st->mod_events[i].args, st->mod_events[i].arg_count);
    }
    for (uint32_t i = 0u; i < SE64_SKSE_STOR_MAX_UICALLBACKS; ++i) {
        se64_skse_args_clear64(st->ui_callbacks[i].args, st->ui_callbacks[i].arg_count);
    }
    for (uint32_t i = 0u; i < 128u; ++i) {
        se64_skse_args_clear64(st->queue[i].args, st->queue[i].arg_count);
    }
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

/* ---- Thread-Safe StorageUtil / JsonUtil Operations ---- */

static inline int32_t se64_skse_stor_set_int64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, int32_t val
) {
    if (!st || !st->initialized) return 0;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) {
            e = se64_skse_upsert_entry_unlocked64(&doc->entries, &doc->count, &doc->cap, 0u, key, SE64_SKSE_VAL_INT);
            if (e) doc->dirty = 1u;
        }
    } else {
        e = se64_skse_upsert_entry_unlocked64(&st->mem_entries, &st->mem_count, &st->mem_cap, obj_id, key, SE64_SKSE_VAL_INT);
    }
    if (e) e->i_val = val;
    pthread_mutex_unlock(&st->mu);
    return val;
}

static inline int32_t se64_skse_stor_get_int64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, int32_t def_val
) {
    if (!st || !st->initialized) return def_val;
    int32_t res = def_val;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, SE64_SKSE_VAL_INT);
    } else {
        e = se64_skse_find_entry_unlocked64(st->mem_entries, st->mem_count, obj_id, key, SE64_SKSE_VAL_INT);
    }
    if (e) res = e->i_val;
    pthread_mutex_unlock(&st->mu);
    return res;
}

static inline int32_t se64_skse_stor_adjust_int64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, int32_t delta
) {
    if (!st || !st->initialized) return delta;
    int32_t res = delta;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) {
            e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, SE64_SKSE_VAL_INT);
            if (!e) e = se64_skse_upsert_entry_unlocked64(&doc->entries, &doc->count, &doc->cap, 0u, key, SE64_SKSE_VAL_INT);
            if (e) doc->dirty = 1u;
        }
    } else {
        e = se64_skse_find_entry_unlocked64(st->mem_entries, st->mem_count, obj_id, key, SE64_SKSE_VAL_INT);
        if (!e) e = se64_skse_upsert_entry_unlocked64(&st->mem_entries, &st->mem_count, &st->mem_cap, obj_id, key, SE64_SKSE_VAL_INT);
    }
    if (e) { e->i_val += delta; res = e->i_val; }
    pthread_mutex_unlock(&st->mu);
    return res;
}

static inline float se64_skse_stor_set_float64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, float val
) {
    if (!st || !st->initialized) return 0.0f;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) {
            e = se64_skse_upsert_entry_unlocked64(&doc->entries, &doc->count, &doc->cap, 0u, key, SE64_SKSE_VAL_FLOAT);
            if (e) doc->dirty = 1u;
        }
    } else {
        e = se64_skse_upsert_entry_unlocked64(&st->mem_entries, &st->mem_count, &st->mem_cap, obj_id, key, SE64_SKSE_VAL_FLOAT);
    }
    if (e) e->f_val = val;
    pthread_mutex_unlock(&st->mu);
    return val;
}

static inline float se64_skse_stor_get_float64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, float def_val
) {
    if (!st || !st->initialized) return def_val;
    float res = def_val;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, SE64_SKSE_VAL_FLOAT);
    } else {
        e = se64_skse_find_entry_unlocked64(st->mem_entries, st->mem_count, obj_id, key, SE64_SKSE_VAL_FLOAT);
    }
    if (e) res = e->f_val;
    pthread_mutex_unlock(&st->mu);
    return res;
}

static inline float se64_skse_stor_adjust_float64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, float delta
) {
    if (!st || !st->initialized) return delta;
    float res = delta;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) {
            e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, SE64_SKSE_VAL_FLOAT);
            if (!e) e = se64_skse_upsert_entry_unlocked64(&doc->entries, &doc->count, &doc->cap, 0u, key, SE64_SKSE_VAL_FLOAT);
            if (e) doc->dirty = 1u;
        }
    } else {
        e = se64_skse_find_entry_unlocked64(st->mem_entries, st->mem_count, obj_id, key, SE64_SKSE_VAL_FLOAT);
        if (!e) e = se64_skse_upsert_entry_unlocked64(&st->mem_entries, &st->mem_count, &st->mem_cap, obj_id, key, SE64_SKSE_VAL_FLOAT);
    }
    if (e) { e->f_val += delta; res = e->f_val; }
    pthread_mutex_unlock(&st->mu);
    return res;
}

static inline int se64_skse_stor_set_string64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, const char *val
) {
    if (!st || !st->initialized) return 0;
    int ok = 0;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) {
            e = se64_skse_upsert_entry_unlocked64(&doc->entries, &doc->count, &doc->cap, 0u, key, SE64_SKSE_VAL_STRING);
            if (e) doc->dirty = 1u;
        }
    } else {
        e = se64_skse_upsert_entry_unlocked64(&st->mem_entries, &st->mem_count, &st->mem_cap, obj_id, key, SE64_SKSE_VAL_STRING);
    }
    if (e) {
        free(e->s_val);
        e->s_val = se64_skse_strdup64(val ? val : "");
        ok = 1;
    }
    pthread_mutex_unlock(&st->mu);
    return ok;
}

static inline int se64_skse_stor_get_string64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key,
    const char *def_val, char *out, size_t out_sz
) {
    if (!out || !out_sz) return 0;
    snprintf(out, out_sz, "%s", def_val ? def_val : "");
    if (!st || !st->initialized) return 0;
    int found = 0;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, SE64_SKSE_VAL_STRING);
    } else {
        e = se64_skse_find_entry_unlocked64(st->mem_entries, st->mem_count, obj_id, key, SE64_SKSE_VAL_STRING);
    }
    if (e && e->s_val) {
        snprintf(out, out_sz, "%s", e->s_val);
        found = 1;
    }
    pthread_mutex_unlock(&st->mu);
    return found;
}

static inline uint32_t se64_skse_stor_set_form64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, uint32_t form_id
) {
    if (!st || !st->initialized) return 0u;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) {
            e = se64_skse_upsert_entry_unlocked64(&doc->entries, &doc->count, &doc->cap, 0u, key, SE64_SKSE_VAL_FORM);
            if (e) doc->dirty = 1u;
        }
    } else {
        e = se64_skse_upsert_entry_unlocked64(&st->mem_entries, &st->mem_count, &st->mem_cap, obj_id, key, SE64_SKSE_VAL_FORM);
    }
    if (e) e->form_val = form_id;
    pthread_mutex_unlock(&st->mu);
    return form_id;
}

static inline uint32_t se64_skse_stor_get_form64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, uint32_t def_id
) {
    if (!st || !st->initialized) return def_id;
    uint32_t res = def_id;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, SE64_SKSE_VAL_FORM);
    } else {
        e = se64_skse_find_entry_unlocked64(st->mem_entries, st->mem_count, obj_id, key, SE64_SKSE_VAL_FORM);
    }
    if (e) res = e->form_val;
    pthread_mutex_unlock(&st->mu);
    return res;
}

static inline int se64_skse_stor_has64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, uint8_t kind
) {
    if (!st || !st->initialized) return 0;
    int has = 0;
    pthread_mutex_lock(&st->mu);
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc && se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, kind)) has = 1;
    } else {
        if (se64_skse_find_entry_unlocked64(st->mem_entries, st->mem_count, obj_id, key, kind)) has = 1;
    }
    pthread_mutex_unlock(&st->mu);
    return has;
}

static inline int se64_skse_stor_unset64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, uint8_t kind
) {
    if (!st || !st->initialized) return 0;
    int removed = 0;
    pthread_mutex_lock(&st->mu);
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) {
            removed = se64_skse_unset_entry_unlocked64(doc->entries, &doc->count, 0u, key, kind);
            if (removed) doc->dirty = 1u;
        }
    } else {
        removed = se64_skse_unset_entry_unlocked64(st->mem_entries, &st->mem_count, obj_id, key, kind);
    }
    pthread_mutex_unlock(&st->mu);
    return removed;
}

/* ---- Thread-Safe Typed List Operations ---- */

static inline int32_t se64_skse_list_add64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key,
    uint8_t list_kind, int allow_dups, int32_t iv, float fv, const char *sv, uint32_t fid
) {
    if (!st || !st->initialized) return -1;
    int32_t ret_idx = -1;
    pthread_mutex_lock(&st->mu);
    Se64SkseJsonDoc64 *doc = NULL;
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) e = se64_skse_upsert_entry_unlocked64(&doc->entries, &doc->count, &doc->cap, 0u, key, list_kind);
    } else {
        e = se64_skse_upsert_entry_unlocked64(&st->mem_entries, &st->mem_count, &st->mem_cap, obj_id, key, list_kind);
    }
    if (e) {
        if (!allow_dups) {
            for (uint32_t i = 0u; i < e->list.count; ++i) {
                int dup = 0;
                if (list_kind == SE64_SKSE_VAL_INTLIST && e->list.ints[i] == iv) dup = 1;
                else if (list_kind == SE64_SKSE_VAL_FLTLIST && e->list.floats[i] == fv) dup = 1;
                else if (list_kind == SE64_SKSE_VAL_FRMLIST && e->list.forms[i] == fid) dup = 1;
                else if (list_kind == SE64_SKSE_VAL_STRLIST &&
                         se64_skse_strcasecmp64(e->list.strs[i], sv ? sv : "") == 0) dup = 1;
                if (dup) { ret_idx = -1; goto done; }
            }
        }
        if (se64_skse_list_ensure_cap64(&e->list, list_kind, e->list.count + 1u) == 0) {
            uint32_t idx = e->list.count++;
            if (list_kind == SE64_SKSE_VAL_INTLIST) e->list.ints[idx] = iv;
            else if (list_kind == SE64_SKSE_VAL_FLTLIST) e->list.floats[idx] = fv;
            else if (list_kind == SE64_SKSE_VAL_FRMLIST) e->list.forms[idx] = fid;
            else if (list_kind == SE64_SKSE_VAL_STRLIST) e->list.strs[idx] = se64_skse_strdup64(sv ? sv : "");
            ret_idx = (int32_t)idx;
            if (doc) doc->dirty = 1u;
        }
    }
done:
    pthread_mutex_unlock(&st->mu);
    return ret_idx;
}

static inline int32_t se64_skse_list_count64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, uint8_t list_kind
) {
    if (!st || !st->initialized) return 0;
    int32_t cnt = 0;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, list_kind);
    } else {
        e = se64_skse_find_entry_unlocked64(st->mem_entries, st->mem_count, obj_id, key, list_kind);
    }
    if (e) cnt = (int32_t)e->list.count;
    pthread_mutex_unlock(&st->mu);
    return cnt;
}

static inline int se64_skse_list_get64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key,
    uint8_t list_kind, int32_t index, int32_t *i_out, float *f_out, char *s_out, size_t s_sz, uint32_t *fid_out
) {
    if (s_out && s_sz) s_out[0] = '\0';
    if (!st || !st->initialized || index < 0) return -1;
    int rc = -1;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, list_kind);
    } else {
        e = se64_skse_find_entry_unlocked64(st->mem_entries, st->mem_count, obj_id, key, list_kind);
    }
    if (e && (uint32_t)index < e->list.count) {
        uint32_t idx = (uint32_t)index;
        if (list_kind == SE64_SKSE_VAL_INTLIST && i_out) *i_out = e->list.ints[idx];
        else if (list_kind == SE64_SKSE_VAL_FLTLIST && f_out) *f_out = e->list.floats[idx];
        else if (list_kind == SE64_SKSE_VAL_FRMLIST && fid_out) *fid_out = e->list.forms[idx];
        else if (list_kind == SE64_SKSE_VAL_STRLIST && s_out && s_sz) {
            snprintf(s_out, s_sz, "%s", e->list.strs[idx] ? e->list.strs[idx] : "");
        }
        rc = 0;
    }
    pthread_mutex_unlock(&st->mu);
    return rc;
}

static inline int32_t se64_skse_list_find64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key,
    uint8_t list_kind, int32_t iv, float fv, const char *sv, uint32_t fid
) {
    if (!st || !st->initialized) return -1;
    int32_t res = -1;
    pthread_mutex_lock(&st->mu);
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, list_kind);
    } else {
        e = se64_skse_find_entry_unlocked64(st->mem_entries, st->mem_count, obj_id, key, list_kind);
    }
    if (e) {
        for (uint32_t i = 0u; i < e->list.count; ++i) {
            if ((list_kind == SE64_SKSE_VAL_INTLIST && e->list.ints[i] == iv) ||
                (list_kind == SE64_SKSE_VAL_FLTLIST && e->list.floats[i] == fv) ||
                (list_kind == SE64_SKSE_VAL_FRMLIST && e->list.forms[i] == fid) ||
                (list_kind == SE64_SKSE_VAL_STRLIST &&
                 se64_skse_strcasecmp64(e->list.strs[i], sv ? sv : "") == 0)) {
                res = (int32_t)i;
                break;
            }
        }
    }
    pthread_mutex_unlock(&st->mu);
    return res;
}

static inline int32_t se64_skse_list_clear64(
    Se64SkseStorageStore64 *st, const char *doc_file, uint32_t obj_id, const char *key, uint8_t list_kind
) {
    if (!st || !st->initialized) return 0;
    int32_t prev = 0;
    pthread_mutex_lock(&st->mu);
    Se64SkseJsonDoc64 *doc = NULL;
    Se64SkseStorageEntry64 *e = NULL;
    if (doc_file) {
        doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
        if (doc) e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, list_kind);
    } else {
        e = se64_skse_find_entry_unlocked64(st->mem_entries, st->mem_count, obj_id, key, list_kind);
    }
    if (e) {
        prev = (int32_t)e->list.count;
        se64_skse_entry_clear64(e);
        e->type = list_kind;
        if (doc) doc->dirty = 1u;
    }
    pthread_mutex_unlock(&st->mu);
    return prev;
}

static inline int se64_skse_json_save64(Se64SkseStorageStore64 *st, const char *doc_file) {
    if (!st || !st->initialized || !doc_file) return 0;
    int ok = 0;
    pthread_mutex_lock(&st->mu);
    Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 0);
    if (doc) ok = (se64_skse_json_save_doc_unlocked64(st, doc) == 0) ? 1 : 0;
    pthread_mutex_unlock(&st->mu);
    return ok;
}

static inline int se64_skse_json_load64(Se64SkseStorageStore64 *st, const char *doc_file) {
    if (!st || !st->initialized || !doc_file) return 0;
    int ok = 0;
    pthread_mutex_lock(&st->mu);
    Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 0);
    if (doc) ok = (se64_skse_json_load_doc_unlocked64(st, doc) == 0) ? 1 : 0;
    pthread_mutex_unlock(&st->mu);
    return ok;
}

static inline int se64_skse_json_exists64(Se64SkseStorageStore64 *st, const char *doc_file) {
    if (!st || !st->initialized || !doc_file) return 0;
    char rel[SE64_SKSE_STOR_MAX_PATH], abs_path[SE64_SKSE_STOR_MAX_PATH];
    if (se64_skse_resolve_json_path64(st, doc_file, rel, sizeof(rel), abs_path, sizeof(abs_path)) != 0)
        return 0;
    struct stat sb;
    if (stat(abs_path, &sb) == 0 && S_ISREG(sb.st_mode)) return 1;
    if (st->mods_data_dir[0]) {
        char mpath[SE64_SKSE_STOR_MAX_PATH];
        int n = snprintf(mpath, sizeof(mpath), "%s/%s", st->mods_data_dir, rel);
        if (n > 0 && (size_t)n < sizeof(mpath) && stat(mpath, &sb) == 0 && S_ISREG(sb.st_mode)) return 1;
    }
    return 0;
}

static inline void se64_skse_norm_json_path64(const char *path, char *out, size_t out_sz) {
    if (!out || !out_sz) return;
    out[0] = '\0';
    if (!path || !path[0]) return;
    size_t pos = 0u;
    if (path[0] != '.' && pos + 1u < out_sz) out[pos++] = '.';
    for (size_t i = 0u; path[i] && pos + 1u < out_sz; ++i) {
        out[pos++] = (char)tolower((unsigned char)path[i]);
    }
    out[pos] = '\0';
}

static inline int32_t se64_skse_json_path_get_int64(
    Se64SkseStorageStore64 *st, const char *doc_file, const char *path, int32_t def_val
) {
    if (!st || !st->initialized || !doc_file || !path || !path[0]) return def_val;
    char key[SE64_SKSE_STOR_MAX_KEY];
    se64_skse_norm_json_path64(path, key, sizeof(key));
    int32_t res = def_val;
    pthread_mutex_lock(&st->mu);
    Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
    if (doc) {
        Se64SkseStorageEntry64 *e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, SE64_SKSE_VAL_NONE);
        if (!e && key[0] == '.') e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key + 1, SE64_SKSE_VAL_NONE);
        if (e) {
            if (e->type == SE64_SKSE_VAL_INT) res = e->i_val;
            else if (e->type == SE64_SKSE_VAL_FLOAT) res = (int32_t)e->f_val;
        }
    }
    pthread_mutex_unlock(&st->mu);
    return res;
}

static inline void se64_skse_json_path_set_int64(
    Se64SkseStorageStore64 *st, const char *doc_file, const char *path, int32_t val
) {
    if (!st || !st->initialized || !doc_file || !path || !path[0]) return;
    char key[SE64_SKSE_STOR_MAX_KEY];
    se64_skse_norm_json_path64(path, key, sizeof(key));
    pthread_mutex_lock(&st->mu);
    Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
    if (doc) {
        Se64SkseStorageEntry64 *e = se64_skse_upsert_entry_unlocked64(&doc->entries, &doc->count, &doc->cap, 0u, key, SE64_SKSE_VAL_INT);
        if (e) { e->i_val = val; e->f_val = (float)val; doc->dirty = 1u; }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline float se64_skse_json_path_get_float64(
    Se64SkseStorageStore64 *st, const char *doc_file, const char *path, float def_val
) {
    if (!st || !st->initialized || !doc_file || !path || !path[0]) return def_val;
    char key[SE64_SKSE_STOR_MAX_KEY];
    se64_skse_norm_json_path64(path, key, sizeof(key));
    float res = def_val;
    pthread_mutex_lock(&st->mu);
    Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
    if (doc) {
        Se64SkseStorageEntry64 *e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, SE64_SKSE_VAL_NONE);
        if (!e && key[0] == '.') e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key + 1, SE64_SKSE_VAL_NONE);
        if (e) {
            if (e->type == SE64_SKSE_VAL_FLOAT) res = e->f_val;
            else if (e->type == SE64_SKSE_VAL_INT) res = (float)e->i_val;
        }
    }
    pthread_mutex_unlock(&st->mu);
    return res;
}

static inline void se64_skse_json_path_set_float64(
    Se64SkseStorageStore64 *st, const char *doc_file, const char *path, float val
) {
    if (!st || !st->initialized || !doc_file || !path || !path[0]) return;
    char key[SE64_SKSE_STOR_MAX_KEY];
    se64_skse_norm_json_path64(path, key, sizeof(key));
    pthread_mutex_lock(&st->mu);
    Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
    if (doc) {
        Se64SkseStorageEntry64 *e = se64_skse_upsert_entry_unlocked64(&doc->entries, &doc->count, &doc->cap, 0u, key, SE64_SKSE_VAL_FLOAT);
        if (e) { e->f_val = val; e->i_val = (int32_t)val; doc->dirty = 1u; }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline int se64_skse_json_path_get_string64(
    Se64SkseStorageStore64 *st, const char *doc_file, const char *path,
    const char *def_val, char *out, size_t out_sz
) {
    if (out && out_sz) snprintf(out, out_sz, "%s", def_val ? def_val : "");
    if (!st || !st->initialized || !doc_file || !path || !path[0] || !out || !out_sz) return 0;
    char key[SE64_SKSE_STOR_MAX_KEY];
    se64_skse_norm_json_path64(path, key, sizeof(key));
    int found = 0;
    pthread_mutex_lock(&st->mu);
    Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
    if (doc) {
        Se64SkseStorageEntry64 *e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key, SE64_SKSE_VAL_STRING);
        if (!e && key[0] == '.') e = se64_skse_find_entry_unlocked64(doc->entries, doc->count, 0u, key + 1, SE64_SKSE_VAL_STRING);
        if (e && e->s_val) { snprintf(out, out_sz, "%s", e->s_val); found = 1; }
    }
    pthread_mutex_unlock(&st->mu);
    return found;
}

static inline void se64_skse_json_path_set_string64(
    Se64SkseStorageStore64 *st, const char *doc_file, const char *path, const char *val
) {
    if (!st || !st->initialized || !doc_file || !path || !path[0]) return;
    char key[SE64_SKSE_STOR_MAX_KEY];
    se64_skse_norm_json_path64(path, key, sizeof(key));
    pthread_mutex_lock(&st->mu);
    Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
    if (doc) {
        Se64SkseStorageEntry64 *e = se64_skse_upsert_entry_unlocked64(&doc->entries, &doc->count, &doc->cap, 0u, key, SE64_SKSE_VAL_STRING);
        if (e) { free(e->s_val); e->s_val = se64_skse_strdup64(val ? val : ""); doc->dirty = 1u; }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_skse_json_clear_path64(
    Se64SkseStorageStore64 *st, const char *doc_file, const char *path
) {
    if (!st || !st->initialized || !doc_file || !path || !path[0]) return;
    char key[SE64_SKSE_STOR_MAX_KEY];
    se64_skse_norm_json_path64(path, key, sizeof(key));
    size_t klen = strlen(key);
    pthread_mutex_lock(&st->mu);
    Se64SkseJsonDoc64 *doc = se64_skse_get_doc_unlocked64(st, doc_file, 1);
    if (doc) {
        uint32_t i = 0u;
        while (i < doc->count) {
            const char *ek = doc->entries[i].key;
            int match = (se64_skse_strcasecmp64(ek, key) == 0 ||
                         (strncmp(ek, key, klen) == 0 && (ek[klen] == '.' || ek[klen] == '[')));
            if (match) {
                se64_skse_entry_clear64(&doc->entries[i]);
                if (i + 1u < doc->count) doc->entries[i] = doc->entries[doc->count - 1u];
                memset(&doc->entries[doc->count - 1u], 0, sizeof(doc->entries[doc->count - 1u]));
                doc->count--;
                doc->dirty = 1u;
            } else {
                ++i;
            }
        }
    }
    pthread_mutex_unlock(&st->mu);
}

static inline int se64_skse_json_unload64(
    Se64SkseStorageStore64 *st, const char *doc_file, int save_changes
) {
    if (!st || !st->initialized || !doc_file) return 0;
    char rel[SE64_SKSE_STOR_MAX_PATH];
    if (se64_skse_resolve_json_path64(st, doc_file, rel, sizeof(rel), NULL, 0u) != 0) return 0;
    int ok = 1;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 0u; i < SE64_SKSE_STOR_MAX_DOCS; ++i) {
        if (st->docs[i].rel_name[0] && se64_skse_strcasecmp64(st->docs[i].rel_name, rel) == 0) {
            if (save_changes && st->docs[i].dirty) {
                if (se64_skse_json_save_doc_unlocked64(st, &st->docs[i]) != 0) ok = 0;
            }
            for (uint32_t j = 0u; j < st->docs[i].count; ++j) se64_skse_entry_clear64(&st->docs[i].entries[j]);
            free(st->docs[i].entries);
            memset(&st->docs[i], 0, sizeof(st->docs[i]));
            break;
        }
    }
    pthread_mutex_unlock(&st->mu);
    return ok;
}

static inline uint32_t se64_skse_json_in_folder64(
    Se64SkseStorageStore64 *st, const char *folder_rel,
    char out_names[][128], uint32_t max_out
) {
    if (!st || !st->initialized || !out_names || !max_out) return 0u;
    char norm[SE64_SKSE_STOR_MAX_PATH] = {0};
    if (folder_rel && folder_rel[0]) {
        if (se64_skse_sanitize_rel_path64(folder_rel, norm, sizeof(norm), 0) != 0) return 0u;
    }
    const char *bases[2] = { st->data_dir, st->mods_data_dir };
    uint32_t cnt = 0u;
    for (int b = 0; b < 2; ++b) {
        if (!bases[b][0]) continue;
        char dirp[SE64_SKSE_STOR_MAX_PATH];
        int n = norm[0] ? snprintf(dirp, sizeof(dirp), "%s/%s", bases[b], norm)
                        : snprintf(dirp, sizeof(dirp), "%s", bases[b]);
        if (n <= 0 || (size_t)n >= sizeof(dirp)) continue;
        DIR *dp = opendir(dirp);
        if (!dp) continue;
        struct dirent *de;
        while ((de = readdir(dp)) != NULL && cnt < max_out) {
            size_t len = strlen(de->d_name);
            if (len < 6u || se64_skse_strcasecmp64(de->d_name + len - 5u, ".json") != 0) continue;
            int dup = 0;
            for (uint32_t j = 0u; j < cnt; ++j) {
                if (se64_skse_strcasecmp64(out_names[j], de->d_name) == 0) { dup = 1; break; }
            }
            if (!dup) snprintf(out_names[cnt++], 128u, "%.127s", de->d_name);
        }
        closedir(dp);
    }
    return cnt;
}

/* ---- Sandboxed MiscUtil File Ops ---- */

static inline int se64_skse_misc_read64(
    Se64SkseStorageStore64 *st, const char *rel_path, char *out, size_t out_sz
) {
    if (!out || !out_sz) return 0;
    out[0] = '\0';
    if (!st || !st->initialized) return 0;
    char abs_path[SE64_SKSE_STOR_MAX_PATH];
    if (se64_skse_resolve_misc_path64(st, rel_path, abs_path, sizeof(abs_path)) != 0) return 0;
    FILE *f = fopen(abs_path, "rb");
    if (!f) return 0;
    size_t n = fread(out, 1u, out_sz - 1u, f);
    out[n] = '\0';
    fclose(f);
    return 1;
}

static inline int se64_skse_misc_write64(
    Se64SkseStorageStore64 *st, const char *rel_path, const char *text, int append
) {
    if (!st || !st->initialized || !text) return 0;
    char abs_path[SE64_SKSE_STOR_MAX_PATH];
    if (se64_skse_resolve_misc_path64(st, rel_path, abs_path, sizeof(abs_path)) != 0) return 0;
    char dir_buf[SE64_SKSE_STOR_MAX_PATH];
    snprintf(dir_buf, sizeof(dir_buf), "%s", abs_path);
    char *slash = strrchr(dir_buf, '/');
    if (slash) {
        *slash = '\0';
        (void)se64_skse_mkdirs64(dir_buf);
    }
    FILE *f = fopen(abs_path, append ? "ab" : "wb");
    if (!f) return 0;
    size_t len = strlen(text);
    size_t wr = len ? fwrite(text, 1u, len, f) : 0u;
    int err = ferror(f);
    fclose(f);
    return (wr == len && !err) ? 1 : 0;
}

static inline int se64_skse_misc_exists64(Se64SkseStorageStore64 *st, const char *rel_path) {
    if (!st || !st->initialized) return 0;
    char abs_path[SE64_SKSE_STOR_MAX_PATH];
    if (se64_skse_resolve_misc_path64(st, rel_path, abs_path, sizeof(abs_path)) != 0) return 0;
    struct stat sb;
    return (stat(abs_path, &sb) == 0 && S_ISREG(sb.st_mode)) ? 1 : 0;
}

/* ---- ModEvent & UICallback Handle Allocators ---- */

static inline int32_t se64_skse_handle_create64(
    Se64SkseStorageStore64 *st, int is_ui, const char *a_name, const char *b_target
) {
    if (!st || !st->initialized) return 0;
    int32_t handle_out = 0;
    pthread_mutex_lock(&st->mu);
    Se64SkseHandleObj64 *pool = is_ui ? st->ui_callbacks : st->mod_events;
    uint32_t cap = is_ui ? SE64_SKSE_STOR_MAX_UICALLBACKS : SE64_SKSE_STOR_MAX_MODEVENTS;
    for (uint32_t i = 0u; i < cap; ++i) {
        if (!pool[i].active) {
            uint32_t h = is_ui ? st->next_ui_handle++ : st->next_mod_handle++;
            if (h == 0u) h = is_ui ? st->next_ui_handle++ : st->next_mod_handle++;
            memset(&pool[i], 0, sizeof(pool[i]));
            pool[i].handle = h;
            pool[i].active = 1u;
            if (is_ui) {
                snprintf(pool[i].menu, sizeof(pool[i].menu), "%s", a_name ? a_name : "");
                snprintf(pool[i].target, sizeof(pool[i].target), "%s", b_target ? b_target : "");
            } else {
                snprintf(pool[i].name, sizeof(pool[i].name), "%s", a_name ? a_name : "");
            }
            handle_out = (int32_t)h;
            break;
        }
    }
    pthread_mutex_unlock(&st->mu);
    return handle_out;
}

static inline int se64_skse_handle_push_arg64(
    Se64SkseStorageStore64 *st, int is_ui, int32_t handle, const Se64SkseEventArg64 *arg
) {
    if (!st || !st->initialized || handle <= 0 || !arg) return 0;
    int ok = 0;
    pthread_mutex_lock(&st->mu);
    Se64SkseHandleObj64 *pool = is_ui ? st->ui_callbacks : st->mod_events;
    uint32_t cap = is_ui ? SE64_SKSE_STOR_MAX_UICALLBACKS : SE64_SKSE_STOR_MAX_MODEVENTS;
    for (uint32_t i = 0u; i < cap; ++i) {
        if (pool[i].active && pool[i].handle == (uint32_t)handle) {
            if (pool[i].arg_count < SE64_SKSE_STOR_MAX_ARGS) {
                Se64SkseEventArg64 *dst = &pool[i].args[pool[i].arg_count++];
                *dst = *arg;
                if (arg->type == 3u) dst->s_val = se64_skse_strdup64(arg->s_val ? arg->s_val : "");
                ok = 1;
            }
            break;
        }
    }
    pthread_mutex_unlock(&st->mu);
    return ok;
}

static inline void se64_skse_handle_release64(Se64SkseStorageStore64 *st, int is_ui, int32_t handle) {
    if (!st || !st->initialized || handle <= 0) return;
    pthread_mutex_lock(&st->mu);
    Se64SkseHandleObj64 *pool = is_ui ? st->ui_callbacks : st->mod_events;
    uint32_t cap = is_ui ? SE64_SKSE_STOR_MAX_UICALLBACKS : SE64_SKSE_STOR_MAX_MODEVENTS;
    for (uint32_t i = 0u; i < cap; ++i) {
        if (pool[i].active && pool[i].handle == (uint32_t)handle) {
            se64_skse_args_clear64(pool[i].args, pool[i].arg_count);
            memset(&pool[i], 0, sizeof(pool[i]));
            break;
        }
    }
    pthread_mutex_unlock(&st->mu);
}

/* ---- Listener & Queue Helpers ---- */

static inline void se64_skse_listener_add64(
    Se64SkseStorageStore64 *st, uint8_t kind, uint64_t vm_handle, uint32_t form_id,
    const char *script_name, const char *filter, const char *callback, uint32_t code
) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    int free_idx = -1;
    for (uint32_t i = 0u; i < SE64_SKSE_STOR_MAX_LISTENERS; ++i) {
        Se64SkseListener64 *l = &st->listeners[i];
        if (!l->used) {
            if (free_idx < 0) free_idx = (int)i;
            continue;
        }
        if (l->kind == kind && l->vm_handle == vm_handle && l->form_id == form_id &&
            l->code == code &&
            se64_skse_strcasecmp64(l->script_name, script_name ? script_name : "") == 0 &&
            se64_skse_strcasecmp64(l->filter, filter ? filter : "") == 0) {
            if (callback) snprintf(l->callback, sizeof(l->callback), "%s", callback);
            pthread_mutex_unlock(&st->mu);
            return;
        }
    }
    if (free_idx >= 0) {
        Se64SkseListener64 *l = &st->listeners[free_idx];
        memset(l, 0, sizeof(*l));
        l->used = 1u;
        l->kind = kind;
        l->vm_handle = vm_handle;
        l->form_id = form_id;
        l->code = code;
        snprintf(l->script_name, sizeof(l->script_name), "%s", script_name ? script_name : "");
        snprintf(l->filter, sizeof(l->filter), "%s", filter ? filter : "");
        snprintf(l->callback, sizeof(l->callback), "%s", callback ? callback : "");
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_skse_listener_remove64(
    Se64SkseStorageStore64 *st, uint8_t kind, uint64_t vm_handle, uint32_t form_id,
    const char *filter, uint32_t code
) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 0u; i < SE64_SKSE_STOR_MAX_LISTENERS; ++i) {
        Se64SkseListener64 *l = &st->listeners[i];
        if (!l->used || l->kind != kind) continue;
        if (vm_handle != 0u && l->vm_handle != vm_handle) continue;
        if (form_id != 0u && l->form_id != form_id) continue;
        if (kind == SE64_SKSE_LISTEN_KEY && code != 0u && l->code != code) continue;
        if (filter && se64_skse_strcasecmp64(l->filter, filter) != 0) continue;
        memset(l, 0, sizeof(*l));
    }
    pthread_mutex_unlock(&st->mu);
}

static inline void se64_skse_queue_push_unlocked64(
    Se64SkseStorageStore64 *st, uint64_t vm_handle, uint32_t form_id, int is_form_target,
    const char *script_name, const char *event_name,
    const Se64SkseEventArg64 *args, uint32_t arg_count
) {
    if (!st || st->queue_count >= 128u || !event_name || !event_name[0]) return;
    uint32_t tail = (st->queue_head + st->queue_count) % 128u;
    Se64SksePendingEvent64 *ev = &st->queue[tail];
    memset(ev, 0, sizeof(*ev));
    ev->valid = 1u;
    ev->is_form_target = is_form_target ? 1u : 0u;
    ev->vm_handle = vm_handle;
    ev->form_id = form_id;
    snprintf(ev->script_name, sizeof(ev->script_name), "%s", script_name ? script_name : "");
    snprintf(ev->event_name, sizeof(ev->event_name), "%s", event_name);
    uint32_t n = arg_count < SE64_SKSE_STOR_MAX_ARGS ? arg_count : SE64_SKSE_STOR_MAX_ARGS;
    ev->arg_count = n;
    for (uint32_t i = 0u; i < n; ++i) {
        ev->args[i] = args[i];
        if (args[i].type == 3u) ev->args[i].s_val = se64_skse_strdup64(args[i].s_val ? args[i].s_val : "");
    }
    st->queue_count++;
}

static inline int se64_skse_queue_pop64(Se64SkseStorageStore64 *st, Se64SksePendingEvent64 *out) {
    if (!st || !st->initialized || !out) return 0;
    int got = 0;
    pthread_mutex_lock(&st->mu);
    if (st->queue_count > 0u) {
        *out = st->queue[st->queue_head];
        memset(&st->queue[st->queue_head], 0, sizeof(st->queue[st->queue_head]));
        st->queue_head = (st->queue_head + 1u) % 128u;
        st->queue_count--;
        got = 1;
    }
    pthread_mutex_unlock(&st->mu);
    return got;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_STORAGE64_H */
