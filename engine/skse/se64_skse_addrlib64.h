/* SE64-SKSE64 Native ARM64 Address Library All-in-One (v13, versionlib-1-6-1179-0.bin)
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Parses Meh321 Address Library format-2 binary RLE delta databases for Skyrim SE/AE GOG 1.6.1179.0
 * and provides O(log N) binary search mapping Address Library ID -> file offset / SEVA (0x140000000 + off).
 */
#ifndef SE64_SKSE_ADDRLIB64_H
#define SE64_SKSE_ADDRLIB64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_ADDRLIB_VERSION_CODE = 13,
    SE64_ADDRLIB_MAX_ENTRIES  = 1048576u
};

typedef struct Se64AddrLibEntry64 {
    uint64_t id;
    uint64_t offset;
} Se64AddrLibEntry64;

typedef struct Se64AddrLibStore64 {
    pthread_mutex_t     mu;
    uint8_t             initialized;
    uint8_t             bin_loaded;
    uint32_t            format_ver;
    uint32_t            ver_parts[4];
    uint32_t            ptr_size;
    uint32_t            entry_count;
    char                run_dir[SE64_SKSE_STOR_MAX_PATH];
    char                loaded_path[512];
    Se64AddrLibEntry64 *entries;
} Se64AddrLibStore64;

static inline uint16_t se64_al_u16le(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t se64_al_u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t se64_al_u64le(const uint8_t *p) {
    return (uint64_t)se64_al_u32le(p) | ((uint64_t)se64_al_u32le(p + 4) << 32);
}

static int se64_addrlib_cmp_entry64(const void *a, const void *b) {
    const Se64AddrLibEntry64 *ea = (const Se64AddrLibEntry64 *)a;
    const Se64AddrLibEntry64 *eb = (const Se64AddrLibEntry64 *)b;
    if (ea->id < eb->id) return -1;
    if (ea->id > eb->id) return 1;
    return 0;
}

static inline int se64_addrlib_parse_mem64(
    Se64AddrLibStore64 *st, const uint8_t *buf, size_t len
) {
    if (!st || !buf || len < 32u) return -1;
    size_t pos = 0u;
    uint32_t fmt = se64_al_u32le(buf + pos); pos += 4u;
    if (fmt != 2u) return -1;

    uint32_t vp[4];
    for (int i = 0; i < 4; ++i) { vp[i] = se64_al_u32le(buf + pos); pos += 4u; }
    uint32_t nlen = se64_al_u32le(buf + pos); pos += 4u;
    if (nlen > 256u || pos + nlen + 8u > len) return -1;
    pos += nlen;

    uint32_t ptr_size = se64_al_u32le(buf + pos); pos += 4u;
    uint32_t count    = se64_al_u32le(buf + pos); pos += 4u;
    if (ptr_size != 8u && ptr_size != 4u) return -1;
    if (count == 0u || count > SE64_ADDRLIB_MAX_ENTRIES) return -1;

    Se64AddrLibEntry64 *arr = (Se64AddrLibEntry64 *)calloc(count, sizeof(Se64AddrLibEntry64));
    if (!arr) return -1;

    uint64_t pid = 0u, poff = 0u;
    int sorted = 1;
    for (uint32_t i = 0u; i < count; ++i) {
        if (pos >= len) { free(arr); return -1; }
        uint8_t t = buf[pos++];
        uint8_t lo = t & 0x0fu;
        uint8_t hi = (uint8_t)((t >> 4) & 0x0fu);

        uint64_t idv = 0u;
        switch (lo) {
            case 0u:
                if (pos + 8u > len) { free(arr); return -1; }
                idv = se64_al_u64le(buf + pos); pos += 8u;
                break;
            case 1u: idv = pid + 1u; break;
            case 2u:
                if (pos + 1u > len) { free(arr); return -1; }
                idv = pid + buf[pos++];
                break;
            case 3u:
                if (pos + 1u > len) { free(arr); return -1; }
                idv = pid - buf[pos++];
                break;
            case 4u:
                if (pos + 2u > len) { free(arr); return -1; }
                idv = pid + se64_al_u16le(buf + pos); pos += 2u;
                break;
            case 5u:
                if (pos + 2u > len) { free(arr); return -1; }
                idv = pid - se64_al_u16le(buf + pos); pos += 2u;
                break;
            case 6u:
                if (pos + 2u > len) { free(arr); return -1; }
                idv = se64_al_u16le(buf + pos); pos += 2u;
                break;
            case 7u:
                if (pos + 4u > len) { free(arr); return -1; }
                idv = se64_al_u32le(buf + pos); pos += 4u;
                break;
            default:
                free(arr);
                return -1;
        }

        uint8_t div = (hi & 8u) ? 1u : 0u;
        uint8_t oh  = hi & 7u;
        uint64_t base_off = div ? (poff / (uint64_t)ptr_size) : poff;
        uint64_t offv = 0u;
        switch (oh) {
            case 0u:
                if (pos + 8u > len) { free(arr); return -1; }
                offv = se64_al_u64le(buf + pos); pos += 8u;
                break;
            case 1u: offv = base_off + 1u; break;
            case 2u:
                if (pos + 1u > len) { free(arr); return -1; }
                offv = base_off + buf[pos++];
                break;
            case 3u:
                if (pos + 1u > len) { free(arr); return -1; }
                offv = base_off - buf[pos++];
                break;
            case 4u:
                if (pos + 2u > len) { free(arr); return -1; }
                offv = base_off + se64_al_u16le(buf + pos); pos += 2u;
                break;
            case 5u:
                if (pos + 2u > len) { free(arr); return -1; }
                offv = base_off - se64_al_u16le(buf + pos); pos += 2u;
                break;
            case 6u:
                if (pos + 2u > len) { free(arr); return -1; }
                offv = se64_al_u16le(buf + pos); pos += 2u;
                break;
            case 7u:
                if (pos + 4u > len) { free(arr); return -1; }
                offv = se64_al_u32le(buf + pos); pos += 4u;
                break;
            default:
                free(arr);
                return -1;
        }
        if (div) offv *= (uint64_t)ptr_size;

        if (i > 0u && idv < pid) sorted = 0;
        arr[i].id = idv;
        arr[i].offset = offv;
        pid = idv;
        poff = offv;
    }

    if (!sorted) {
        qsort(arr, count, sizeof(Se64AddrLibEntry64), se64_addrlib_cmp_entry64);
    }

    free(st->entries);
    st->entries = arr;
    st->entry_count = count;
    st->format_ver = fmt;
    for (int i = 0; i < 4; ++i) st->ver_parts[i] = vp[i];
    st->ptr_size = ptr_size;
    st->bin_loaded = 1u;
    return 0;
}

static inline int se64_addrlib_init64(Se64AddrLibStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    static const char *const kRelPaths[4] = {
        "Mods/SKSE/Plugins/versionlib-1-6-1179-0.bin",
        "Data/SKSE/Plugins/versionlib-1-6-1179-0.bin",
        "Mods/SKSE/Plugins/versionlib-1-6-1170-0.bin",
        "Data/SKSE/Plugins/versionlib-1-6-1170-0.bin"
    };
    for (int i = 0; i < 4; ++i) {
        char fp[1024];
        snprintf(fp, sizeof(fp), "%s/%s", st->run_dir, kRelPaths[i]);
        size_t flen = 0u;
        char *raw = se64_skse_read_entire_file64(fp, 8u * 1024u * 1024u, &flen);
        if (!raw) continue;
        int rc = se64_addrlib_parse_mem64(st, (const uint8_t *)raw, flen);
        free(raw);
        if (rc == 0) {
            snprintf(st->loaded_path, sizeof(st->loaded_path), "%.511s", fp);
            break;
        }
    }
    st->initialized = 1u;
    return 0;
}

static inline uint64_t se64_addrlib_lookup_offset64(const Se64AddrLibStore64 *st, uint64_t id) {
    if (!st || !st->bin_loaded || !st->entries || st->entry_count == 0u) return 0u;
    uint32_t lo = 0u, hi = st->entry_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint64_t mid_id = st->entries[mid].id;
        if (mid_id == id) return st->entries[mid].offset;
        if (mid_id < id) lo = mid + 1u;
        else hi = mid;
    }
    return 0u;
}

static inline uint64_t se64_addrlib_lookup_va64(const Se64AddrLibStore64 *st, uint64_t id) {
    uint64_t off = se64_addrlib_lookup_offset64(st, id);
    return off ? (UINT64_C(0x140000000) + off) : 0u;
}

static inline void se64_addrlib_destroy64(Se64AddrLibStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    free(st->entries);
    st->entries = NULL;
    st->entry_count = 0u;
    st->bin_loaded = 0u;
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_ADDRLIB64_H */
