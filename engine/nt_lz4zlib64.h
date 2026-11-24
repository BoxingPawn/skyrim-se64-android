/* Opt-in provably-exact native LZ4, XXH32, and zlib 1.2.7 kernels for pinned GOG SkyrimSE.exe 1.6.1179.0.
 * Zero private game bytes embedded: generation-time SHA-256 pinning lives in native_tier64.py
 * (--engfixes, default OFF = byte-identical output), and runtime activation requires SE64_ENGFIXES=1
 * (default OFF).
 *
 * Every kernel pre-validates all guest memory spans via side-effect-free SeRegion bounds checks
 * (se64_lz_region_ptr64) BEFORE writing a single guest byte, preserves all Win64 callee-saved GPRs,
 * XMM registers, flags, and MXCSR, and returns:
 *   >= 0  : handled (SE_OK; C->r[0], C->r[4], and C->rip match the original `ret`),
 *   -1    : decline with ZERO guest memory or SeCpu modification -> caller runs verbatim nt_<addr>_orig
 *           (preserving exact SE_MEMORY fault semantics, observer hooks, and edge-case behavior).
 *
 * Kernels (all 9 targets verified 100% bit-exact against real GOG 1.6.1179.0 x86-64 machine code):
 *   1. 0x1415483e0 (LZ4_decompress_safe): BSA independent blocks (LZ4F_decompress via 0x141542d30)
 *      + .ess save load (LZ4Compression::vfunc[3] 0x1415301b0).
 *   2. 0x141549620 (LZ4_decompress_safe_usingDict): BSA linked blocks (up to 25% of Textures1/2/4/8).
 *   3. 0x141544e80 (LZ4_compress_fast_extState): .ess save write (LZ4Compression::vfunc[2] ->
 *      LZ4_compress_default -> LZ4_compress_fast -> LZ4_compress_fast_extState).
 *   4. 0x14154ce20 (XXH32_update): LZ4F frame content checksums.
 *   5. 0x140a83090 (zlib 1.2.7 inflate_fast): inflate hot loop (TESFile ESM/ESP compressed records,
 *      .ess zlib saves, Scaleform GFx SWF, libpng, legacy zlib BSAs).
 *   6. 0x140a81fb0 (zlib 1.2.7 adler32): inflate & deflate checksum (12 call sites).
 *   7. 0x140a82380 (zlib 1.2.7 crc32): inflate, deflate & libpng CRC-32 entry (27 call sites).
 *   8. 0x140a82590 (zlib 1.2.7 crc32_little): slice-by-8 IEEE 802.3 CRC-32 body.
 *   9. 0x140a81de0 (zlib 1.2.7 longest_match): deflate_fast/deflate_slow match finder (.ess/PNG write).
 */
#ifndef SE64_NT_LZ4ZLIB64_H
#define SE64_NT_LZ4ZLIB64_H
#include "nt_engfixes64.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------------------------------
 * Shared side-effect-free SeRegion bounds validation & overlap helpers.
 * Unlike se_ptr(), these NEVER set C->error and NEVER invoke memory observers; if any observer
 * or trace is active, or if any span is unmapped, crosses a region boundary, lacks write
 * permission, wraps 64-bit address space, or C->regions is empty, they return NULL so the
 * kernel declines cleanly (-1) with 0 bytes written and falls back to verbatim nt_<addr>_orig.
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_lz_region_match64(const SeRegion *r, uint64_t addr, size_t min_n, int write) {
    return addr >= r->base && min_n <= r->size && (addr - r->base) <= r->size - min_n &&
           (!write || r->writable) && r->data != NULL;
}

static inline uint8_t *se64_lz_region_span64(SeCpu *C, uint64_t addr, size_t min_n, int write,
                                             size_t *avail_out) {
    if (__builtin_expect(!C || !C->regions, 0)) return NULL;
    SeShadowPlatform64 *sp = se_shadow_platform64(C);
    if (__builtin_expect(sp && (sp->observer || sp->trace), 0)) return NULL;
    if (__builtin_expect(!addr, 0)) return NULL;
    if (__builtin_expect(min_n > 0u && addr > UINT64_MAX - min_n, 0)) return NULL;
    if (C->region_gate) pthread_rwlock_rdlock(C->region_gate);
    size_t count = C->region_count_shared ? *C->region_count_shared : C->region_count;
    uint8_t *out = NULL;
    size_t avail = 0;
    if (__builtin_expect(count > 0u, 1)) {
        size_t h = se_region_hint;
        if (h < count) {
            SeRegion *r = &C->regions[h];
            if (se64_lz_region_match64(r, addr, min_n, write)) {
                uint64_t off = addr - r->base;
                out = r->data + off;
                avail = (size_t)(r->size - off);
            }
        }
        if (!out) {
            for (size_t i = 0; i < count; ++i) {
                SeRegion *r = &C->regions[i];
                if (se64_lz_region_match64(r, addr, min_n, write)) {
                    uint64_t off = addr - r->base;
                    se_region_hint = i;
                    out = r->data + off;
                    avail = (size_t)(r->size - off);
                    break;
                }
            }
        }
    }
    if (C->region_gate) pthread_rwlock_unlock(C->region_gate);
    if (out && avail_out) *avail_out = avail;
    return out;
}

static inline uint8_t *se64_lz_region_ptr64(SeCpu *C, uint64_t addr, size_t n, int write) {
    return se64_lz_region_span64(C, addr, n, write, NULL);
}

static inline int se64_lz_overlap64(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) {
    if (!alen || !blen) return 0;
    if (a > UINT64_MAX - alen || b > UINT64_MAX - blen) return 1;
    return (a < b + blen && b < a + alen);
}

static inline uint16_t se64_lz_rd16(const uint8_t *p) {
    uint16_t v = 0; memcpy(&v, p, 2); return v;
}
static inline uint32_t se64_lz_rd32(const uint8_t *p) {
    uint32_t v = 0; memcpy(&v, p, 4); return v;
}
static inline uint64_t se64_lz_rd64(const uint8_t *p) {
    uint64_t v = 0; memcpy(&v, p, 8); return v;
}
static inline void se64_lz_wr16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static inline void se64_lz_wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void se64_lz_wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static inline uint32_t se64_lz_rol32(uint32_t v, unsigned r) {
    return (v << r) | (v >> (32u - r));
}

/* ----------------------------------------------------------------------------------------------
 * Core LZ4 r131 decoder matching GOG SkyrimSE.exe 1.6.1179.0:
 *   - 0x1415483e0 (LZ4_decompress_safe: noDict)
 *   - 0x141549620 (LZ4_decompress_safe_usingDict: noDict / prefix64k / extDict)
 *
 * Exact LZ4 r131 semantics preserved down to every byte and error return code:
 *   - dec32table = {4, 1, 2, 1, 4, 4, 4, 4}, dec64table = {0, 0, 0, -1, 0, 1, 2, 3}
 *     (including exact handling of offset == 0 on corrupt streams)
 *   - exact wildcopy 8-byte writes when cpy <= oend - 12 (matching slack bytes)
 *   - exact error return code: -(int)(ip_off) - 1
 *   - zero OOB reads even on truncated/malformed streams ending in 0xF0 token
 * ---------------------------------------------------------------------------------------------- */
enum {
    SE64_LZ4_DICT_NONE = 0,
    SE64_LZ4_DICT_PREFIX64K = 1,
    SE64_LZ4_DICT_EXT = 2
};

static inline int32_t se64_lz4_decode_core64(
    const uint8_t *src, uint8_t *dst, int32_t csize, int32_t osize,
    int dict_mode, const uint8_t *dict, int32_t dict_size)
{
    static const int8_t dec32table[8] = {4, 1, 2, 1, 4, 4, 4, 4};
    static const int8_t dec64table[8] = {0, 0, 0, -1, 0, 1, 2, 3};

    if (__builtin_expect(osize == 0, 0)) {
        return (csize == 1 && src[0] == 0u) ? 0 : -1;
    }

    const int64_t iend = (int64_t)csize;
    const int64_t oend = (int64_t)osize;
    const int64_t iend_m15 = iend - 15;
    const int64_t iend_m8  = iend - 8;
    const int64_t iend_m5  = iend - 5;
    const int64_t oend_m12 = oend - 12;
    const int64_t oend_m8  = oend - 8;
    const int64_t oend_m5  = oend - 5;

    const int64_t low_prefix = (dict_mode == SE64_LZ4_DICT_PREFIX64K)
                               ? -((dict_size >= 65535) ? 65536 : (int64_t)dict_size)
                               : 0;
    const int check_ext_off = (dict_mode == SE64_LZ4_DICT_EXT) && (dict_size < 65536);
    const int64_t ext_limit = -(int64_t)dict_size;
    const uint8_t *const dict_end = dict ? (dict + (size_t)dict_size) : NULL;

    int64_t ip = 0;
    int64_t op = 0;

    for (;;) {
        if (__builtin_expect(ip >= iend, 0)) {
            ++ip;
            goto output_error;
        }
        uint32_t token = src[ip++];
        uint64_t length = token >> 4;
        if (length == 15u) {
            uint32_t s;
            do {
                if (__builtin_expect(ip >= iend, 0)) {
                    ++ip;
                    goto output_error;
                }
                s = src[ip++];
                length += s;
            } while (ip < iend_m15 && s == 255u);
            if (__builtin_expect(length > (uint64_t)(INT64_MAX - op) ||
                                 length > (uint64_t)(INT64_MAX - ip), 0))
                goto output_error;
        }

        int64_t cpy = op + (int64_t)length;
        if (cpy > oend_m12 || ip + (int64_t)length > iend_m8) {
            if (ip + (int64_t)length != iend || cpy > oend)
                goto output_error;
            if (length > 0u) memcpy(dst + op, src + ip, (size_t)length);
            return (int32_t)cpy;
        }

        /* Fast literal wildcopy (8B chunks, at least one 8B copy, matching GOG PE 0x141548550). */
        {
            int64_t wp = op;
            int64_t rp = ip;
            do {
                memcpy(dst + wp, src + rp, 8);
                wp += 8;
                rp += 8;
            } while (wp < cpy);
        }
        ip += (int64_t)length;
        op = cpy;

        /* Match offset (16-bit LE). ip <= iend - 8 so ip + 2 <= iend - 6. */
        uint32_t offset = (uint32_t)se64_lz_rd16(src + ip);
        ip += 2;
        int64_t match = op - (int64_t)offset;
        if (dict_mode != SE64_LZ4_DICT_EXT) {
            if (__builtin_expect(match < low_prefix, 0)) goto output_error;
        } else {
            if (__builtin_expect(check_ext_off && match < ext_limit, 0)) goto output_error;
        }

        /* Match length */
        length = token & 15u;
        if (length == 15u) {
            for (;;) {
                if (__builtin_expect(ip > iend_m5, 0)) goto output_error;
                uint32_t s = src[ip++];
                length += s;
                if (s != 255u) break;
            }
            if (__builtin_expect(length > (uint64_t)(INT64_MAX - op), 0))
                goto output_error;
        }
        length += 4u;

        /* External dictionary match copy when match < 0 (in dict_end + match). */
        if (dict_mode == SE64_LZ4_DICT_EXT && match < 0) {
            cpy = op + (int64_t)length;
            if (__builtin_expect(cpy > oend_m5, 0)) goto output_error;
            uint64_t from_dict = (uint64_t)(-match);
            if (length <= from_dict) {
                memmove(dst + op, dict_end - from_dict, (size_t)length);
                op = cpy;
            } else {
                memcpy(dst + op, dict_end - from_dict, (size_t)from_dict);
                op += (int64_t)from_dict;
                uint64_t rem = length - from_dict;
                if (rem > (uint64_t)op) {
                    int64_t r = 0;
                    while (op < cpy) dst[op++] = dst[r++];
                } else {
                    memcpy(dst + op, dst, (size_t)rem);
                    op = cpy;
                }
            }
            continue;
        }

        /* Internal / contiguous prefix64k match copy (dst + match is guaranteed in-bounds). */
        cpy = op + (int64_t)length;
        int64_t diff = op - match;
        if (__builtin_expect(diff < 8, 0)) {
            dst[op + 0] = dst[match + 0];
            dst[op + 1] = dst[match + 1];
            dst[op + 2] = dst[match + 2];
            dst[op + 3] = dst[match + 3];
            match += dec32table[diff];
            memcpy(dst + op + 4, dst + match, 4);
            match -= dec64table[diff];
            op += 8;
        } else {
            memcpy(dst + op, dst + match, 8);
            op += 8;
            match += 8;
        }

        if (__builtin_expect(cpy > oend_m12, 0)) {
            if (__builtin_expect(cpy > oend_m5, 0)) goto output_error;
            if (op < oend_m8) {
                do {
                    memcpy(dst + op, dst + match, 8);
                    op += 8;
                    match += 8;
                } while (op < oend_m8);
                int64_t over = op - oend_m8;
                op = oend_m8;
                match -= over;
            }
            while (op < cpy) dst[op++] = dst[match++];
            op = cpy;
        } else {
            do {
                memcpy(dst + op, dst + match, 8);
                op += 8;
                match += 8;
            } while (op < cpy);
            op = cpy;
        }
    }

output_error:
    return (int32_t)(-(int64_t)ip) - 1;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 1: 0x1415483e0 (LZ4_decompress_safe)
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_lz_decompress_safe64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint64_t src_va = C->r[1], dst_va = C->r[2], rsp = C->r[4];
    int32_t csize = (int32_t)(uint32_t)C->r[8];
    int32_t osize = (int32_t)(uint32_t)C->r[9];
    if (__builtin_expect(csize < 0 || osize < 0, 0)) return -1;
    if (__builtin_expect(osize > 0 && csize == 0, 0)) return -1;
    const uint8_t *rsp_p = se64_lz_region_ptr64(C, rsp, 8u, 0);
    if (__builtin_expect(!rsp_p, 0)) return -1;

    if (__builtin_expect(osize == 0, 0)) {
        int32_t ret = -1;
        if (csize == 1) {
            const uint8_t *sp = se64_lz_region_ptr64(C, src_va, 1u, 0);
            if (__builtin_expect(!sp, 0)) return -1;
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            ret = (sp[0] == 0u) ? 0 : -1;
        }
        uint64_t ra = se64_lz_rd64(rsp_p);
        C->r[0] = (uint64_t)(uint32_t)ret;
        C->r[4] = rsp + 8u;
        C->rip = ra;
        return SE_OK;
    }

    if (__builtin_expect(src_va < 16u || dst_va < 16u, 0)) return -1;
    if (__builtin_expect(se64_lz_overlap64(src_va, (uint64_t)csize, dst_va, (uint64_t)osize) ||
                         se64_lz_overlap64(rsp, 8u, dst_va, (uint64_t)osize), 0))
        return -1;
    const uint8_t *src = se64_lz_region_ptr64(C, src_va, (size_t)csize, 0);
    uint8_t *dst = se64_lz_region_ptr64(C, dst_va, (size_t)osize, 1);
    if (__builtin_expect(!src || !dst, 0)) return -1;

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    int32_t ret = se64_lz4_decode_core64(src, dst, csize, osize, SE64_LZ4_DICT_NONE, NULL, 0);
    __atomic_thread_fence(__ATOMIC_RELEASE);

    uint64_t ra = se64_lz_rd64(rsp_p);
    C->r[0] = (uint64_t)(uint32_t)ret;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 2: 0x141549620 (LZ4_decompress_safe_usingDict)
 * Win64 args: rcx=src, rdx=dst, r8d=compressedSize, r9d=maxDecompressedSize,
 *             [rsp+0x28]=dictStart, [rsp+0x30]=dictSize.
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_lz_decompress_dict64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint64_t src_va = C->r[1], dst_va = C->r[2], rsp = C->r[4];
    int32_t csize = (int32_t)(uint32_t)C->r[8];
    int32_t osize = (int32_t)(uint32_t)C->r[9];
    if (__builtin_expect(csize < 0 || osize < 0, 0)) return -1;
    const uint8_t *rsp_p = se64_lz_region_ptr64(C, rsp, 0x34u, 0);
    if (__builtin_expect(!rsp_p, 0)) return -1;

    uint64_t dict_va = se64_lz_rd64(rsp_p + 0x28u);
    int32_t dict_size = (int32_t)se64_lz_rd32(rsp_p + 0x30u);
    if (__builtin_expect(dict_size < 0, 0)) return -1;
    if (__builtin_expect(osize > 0 && csize == 0, 0)) return -1;

    if (__builtin_expect(osize == 0, 0)) {
        int32_t ret = -1;
        if (csize == 1) {
            const uint8_t *sp = se64_lz_region_ptr64(C, src_va, 1u, 0);
            if (__builtin_expect(!sp, 0)) return -1;
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            ret = (sp[0] == 0u) ? 0 : -1;
        }
        uint64_t ra = se64_lz_rd64(rsp_p);
        C->r[0] = (uint64_t)(uint32_t)ret;
        C->r[4] = rsp + 8u;
        C->rip = ra;
        return SE_OK;
    }

    if (__builtin_expect(src_va < 16u || dst_va < 16u, 0)) return -1;
    if (__builtin_expect(se64_lz_overlap64(src_va, (uint64_t)csize, dst_va, (uint64_t)osize) ||
                         se64_lz_overlap64(rsp, 0x34u, dst_va, (uint64_t)osize), 0))
        return -1;

    const uint8_t *src = se64_lz_region_ptr64(C, src_va, (size_t)csize, 0);
    uint8_t *dst = se64_lz_region_ptr64(C, dst_va, (size_t)osize, 1);
    if (__builtin_expect(!src || !dst, 0)) return -1;

    int dict_mode = SE64_LZ4_DICT_NONE;
    const uint8_t *dict = NULL;
    if (dict_size > 0) {
        if (__builtin_expect(!dict_va || dict_va > UINT64_MAX - (uint64_t)dict_size, 0))
            return -1;
        if (__builtin_expect(se64_lz_overlap64(dict_va, (uint64_t)dict_size, dst_va, (uint64_t)osize), 0))
            return -1;
        if (dict_va + (uint64_t)dict_size == dst_va) {
            /* Contiguous prefix64k: validate dict + dst reside contiguously in host memory. */
            const uint8_t *dp = se64_lz_region_ptr64(C, dict_va, (size_t)dict_size, 0);
            if (__builtin_expect(!dp || dp + (size_t)dict_size != dst, 0)) return -1;
            if (__builtin_expect(dst_va < 65536u && dict_size >= 65535, 0)) return -1;
            dict_mode = SE64_LZ4_DICT_PREFIX64K;
            dict = dp;
        } else {
            const uint8_t *dp = se64_lz_region_ptr64(C, dict_va, (size_t)dict_size, 0);
            if (__builtin_expect(!dp, 0)) return -1;
            if (__builtin_expect(dst_va < (uint64_t)dict_size, 0)) return -1;
            dict_mode = SE64_LZ4_DICT_EXT;
            dict = dp;
        }
    }

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    int32_t ret = se64_lz4_decode_core64(src, dst, csize, osize, dict_mode, dict, dict_size);
    __atomic_thread_fence(__ATOMIC_RELEASE);

    uint64_t ra = se64_lz_rd64(rsp_p);
    C->r[0] = (uint64_t)(uint32_t)ret;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 3: 0x141544e80 (LZ4_compress_fast_extState — LZ4 r131, 64-bit hash, 0x4020 state)
 * Win64 args: rcx=state, rdx=src, r8=dst, r9d=inputSize,
 *             [rsp+0x28]=maxOutputSize, [rsp+0x30]=acceleration.
 * Matches GOG 1.6.1179.0 0x141544e80 (+ 0x14154a500 + 0x141546d30) bit-for-bit across all 4
 * specializations: (notLimited / limitedOutput) x (byU16 < 65547 / byU32 >= 65547).
 * ---------------------------------------------------------------------------------------------- */
static inline uint32_t se64_lz4_hash64(uint64_t seq, int by_u16) {
    /* Exact prime5bytes = 889523592379ULL (0xcf1bbcdcbbULL):
     * byU16: HASHLOG+1=13 -> (seq * prime) >> 27 & 0x1fff
     * byU32: HASHLOG  =12 -> (seq * prime) >> 28 & 0x0fff */
    uint64_t prod = seq * UINT64_C(0xcf1bbcdcbb);
    return by_u16 ? (uint32_t)((prod >> 27) & 0x1fffu) : (uint32_t)((prod >> 28) & 0x0fffu);
}

static inline size_t se64_lz4_count64(const uint8_t *p_in, const uint8_t *p_match,
                                      const uint8_t *p_in_limit) {
    const uint8_t *const p_start = p_in;
    while (p_in < p_in_limit - 7) {
        uint64_t diff = se64_lz_rd64(p_match) ^ se64_lz_rd64(p_in);
        if (diff) {
            return (size_t)(p_in - p_start) + (size_t)(__builtin_ctzll(diff) >> 3);
        }
        p_in += 8;
        p_match += 8;
    }
    if ((p_in < p_in_limit - 3) && (se64_lz_rd32(p_match) == se64_lz_rd32(p_in))) {
        p_in += 4; p_match += 4;
    }
    if ((p_in < p_in_limit - 1) && (se64_lz_rd16(p_match) == se64_lz_rd16(p_in))) {
        p_in += 2; p_match += 2;
    }
    if ((p_in < p_in_limit) && (*p_match == *p_in)) {
        ++p_in;
    }
    return (size_t)(p_in - p_start);
}

static inline int32_t se64_lz4_compress_core64(
    uint8_t *state, const uint8_t *src, uint8_t *dst,
    int32_t input_size, int32_t max_output_size, int32_t acceleration)
{
    memset(state, 0, 0x4020u);
    if (acceleration < 1) acceleration = 1;

    int32_t bound = (input_size > 0x7e000000) ? 0 : (input_size + (input_size / 255) + 16);
    int limited = (max_output_size < bound);
    int by_u16 = (input_size < 0x1000b);

    const uint8_t *ip = src;
    const uint8_t *const base = src;
    const uint8_t *anchor = src;
    const uint8_t *const iend = (input_size > 0) ? (src + input_size) : src;

    uint8_t *op = dst;
    uint8_t *const olimit = (max_output_size > 0) ? (dst + max_output_size) : dst;

    if ((uint32_t)input_size > 0x7e000000u) return 0;
    if (input_size < 13) goto last_literals;

    const uint8_t *const mflimit = iend - 12;
    const uint8_t *const matchlimit = iend - 5;

    /* First byte */
    {
        uint32_t h0 = se64_lz4_hash64(se64_lz_rd64(ip), by_u16);
        if (by_u16) se64_lz_wr16(state + h0 * 2u, 0u);
        else        se64_lz_wr32(state + h0 * 4u, 0u);
    }
    ip++;
    uint32_t forward_h = se64_lz4_hash64(se64_lz_rd64(ip), by_u16);
    const uint32_t accel_step = (uint32_t)acceleration << 6;

    for (;;) {
        const uint8_t *match;
        uint8_t *token;

        /* Find a match */
        {
            const uint8_t *forward_ip = ip;
            uint32_t step = 1u;
            uint32_t search_match_nb = accel_step;
            do {
                uint32_t h = forward_h;
                ip = forward_ip;
                forward_ip += step;
                step = search_match_nb++ >> 6;
                if (__builtin_expect(forward_ip > mflimit, 0)) goto last_literals;

                if (by_u16) {
                    match = base + se64_lz_rd16(state + h * 2u);
                    se64_lz_wr16(state + h * 2u, (uint16_t)(ip - base));
                } else {
                    match = base + se64_lz_rd32(state + h * 4u);
                    se64_lz_wr32(state + h * 4u, (uint32_t)(ip - base));
                }
                forward_h = se64_lz4_hash64(se64_lz_rd64(forward_ip), by_u16);
            } while ((!by_u16 && (match + 65535 < ip)) ||
                     (se64_lz_rd32(match) != se64_lz_rd32(ip)));
        }

        /* Catch up backward */
        while (ip > anchor && match > base && ip[-1] == match[-1]) {
            --ip;
            --match;
        }

        /* Encode literal length */
        {
            size_t lit_len = (size_t)(ip - anchor);
            token = op++;
            if (limited && __builtin_expect(op + lit_len + (2u + 1u + 5u) + (lit_len / 255u) > olimit, 0))
                return 0;
            if (lit_len >= 15u) {
                size_t len = lit_len - 15u;
                *token = 0xf0u;
                while (len >= 255u) { *op++ = 255u; len -= 255u; }
                *op++ = (uint8_t)len;
            } else {
                *token = (uint8_t)(lit_len << 4);
            }

            /* Wildcopy literals (8B chunks, always >= 1 chunk; safe since olimit has +8 slack in limited
             * and bound has +16 in notLimited, and ip <= mflimit so anchor + lit_len + 8 <= iend - 4). */
            {
                uint8_t *e = op + lit_len;
                const uint8_t *s = anchor;
                uint8_t *d = op;
                do {
                    memcpy(d, s, 8);
                    d += 8;
                    s += 8;
                } while (d < e);
                op = e;
            }
        }

    next_match:
        /* Encode offset */
        se64_lz_wr16(op, (uint16_t)(ip - match));
        op += 2;

        /* Encode match length */
        {
            size_t match_code = se64_lz4_count64(ip + 4, match + 4, matchlimit);
            ip += 4u + match_code;
            if (limited && __builtin_expect(op + (1u + 5u) + (match_code >> 8) > olimit, 0))
                return 0;
            if (match_code >= 15u) {
                *token |= 15u;
                match_code -= 15u;
                while (match_code >= 510u) { *op++ = 255u; *op++ = 255u; match_code -= 510u; }
                if (match_code >= 255u) { *op++ = 255u; match_code -= 255u; }
                *op++ = (uint8_t)match_code;
            } else {
                *token |= (uint8_t)match_code;
            }
        }

        anchor = ip;
        if (ip > mflimit) break;

        /* Fill hash table at ip - 2 */
        {
            uint32_t h_prev = se64_lz4_hash64(se64_lz_rd64(ip - 2), by_u16);
            if (by_u16) se64_lz_wr16(state + h_prev * 2u, (uint16_t)((ip - 2) - base));
            else        se64_lz_wr32(state + h_prev * 4u, (uint32_t)((ip - 2) - base));
        }

        /* Test next position immediately */
        {
            uint32_t h = se64_lz4_hash64(se64_lz_rd64(ip), by_u16);
            if (by_u16) {
                match = base + se64_lz_rd16(state + h * 2u);
                se64_lz_wr16(state + h * 2u, (uint16_t)(ip - base));
            } else {
                match = base + se64_lz_rd32(state + h * 4u);
                se64_lz_wr32(state + h * 4u, (uint32_t)(ip - base));
            }
            if ((by_u16 || (match + 65535 >= ip)) && (se64_lz_rd32(match) == se64_lz_rd32(ip))) {
                token = op++;
                *token = 0u;
                goto next_match;
            }
        }

        /* Prepare next loop */
        ++ip;
        forward_h = se64_lz4_hash64(se64_lz_rd64(ip), by_u16);
    }

last_literals:
    {
        size_t last_run = (size_t)(iend - anchor);
        if (limited && ((op - dst) + (ptrdiff_t)last_run + 1 + (ptrdiff_t)((last_run + 255u - 15u) / 255u) >
                        (ptrdiff_t)max_output_size))
            return 0;
        if (last_run >= 15u) {
            size_t acc = last_run - 15u;
            *op++ = 0xf0u;
            while (acc >= 255u) { *op++ = 255u; acc -= 255u; }
            *op++ = (uint8_t)acc;
        } else {
            *op++ = (uint8_t)(last_run << 4);
        }
        if (last_run > 0u) {
            memcpy(op, anchor, last_run);
            op += last_run;
        }
    }
    return (int32_t)(op - dst);
}

static inline int se64_lz_compress_fast_ext64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint64_t state_va = C->r[1], src_va = C->r[2], dst_va = C->r[8], rsp = C->r[4];
    int32_t input_size = (int32_t)(uint32_t)C->r[9];
    if (__builtin_expect(input_size < 0 || input_size > 0x7e000000, 0)) return -1;
    const uint8_t *rsp_p = se64_lz_region_ptr64(C, rsp, 0x34u, 0);
    if (__builtin_expect(!rsp_p, 0)) return -1;
    int32_t max_out = (int32_t)se64_lz_rd32(rsp_p + 0x28u);
    int32_t accel = (int32_t)se64_lz_rd32(rsp_p + 0x30u);
    if (__builtin_expect(max_out < 0 || accel > 65535, 0)) return -1;

    uint8_t *state = se64_lz_region_ptr64(C, state_va, 0x4020u, 1);
    if (__builtin_expect(!state, 0)) return -1;
    const uint8_t *src = NULL;
    if (input_size > 0) {
        src = se64_lz_region_ptr64(C, src_va, (size_t)input_size, 0);
        if (__builtin_expect(!src, 0)) return -1;
    }
    uint8_t *dst = NULL;
    if (max_out > 0) {
        dst = se64_lz_region_ptr64(C, dst_va, (size_t)max_out, 1);
        if (__builtin_expect(!dst, 0)) return -1;
    } else {
        /* max_out == 0: check if limited triggers immediately (bound >= 16 > 0), safe with dummy ptr */
        if (input_size >= 0 && max_out == 0) {
            /* Still validate no overlap with state/rsp before zeroing state */
            if (__builtin_expect(se64_lz_overlap64(state_va, 0x4020u, rsp, 0x34u), 0)) return -1;
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            memset(state, 0, 0x4020u);
            __atomic_thread_fence(__ATOMIC_RELEASE);
            uint64_t ra = se64_lz_rd64(rsp_p);
            C->r[0] = 0u;
            C->r[4] = rsp + 8u;
            C->rip = ra;
            return SE_OK;
        }
    }

    if (__builtin_expect(se64_lz_overlap64(state_va, 0x4020u, src_va, (uint64_t)input_size) ||
                         se64_lz_overlap64(state_va, 0x4020u, dst_va, (uint64_t)max_out) ||
                         se64_lz_overlap64(state_va, 0x4020u, rsp, 0x34u) ||
                         se64_lz_overlap64(dst_va, (uint64_t)max_out, src_va, (uint64_t)input_size) ||
                         se64_lz_overlap64(dst_va, (uint64_t)max_out, rsp, 0x34u), 0))
        return -1;

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    int32_t ret = se64_lz4_compress_core64(state, src, dst, input_size, max_out, accel);
    __atomic_thread_fence(__ATOMIC_RELEASE);

    uint64_t ra = se64_lz_rd64(rsp_p);
    C->r[0] = (uint64_t)(uint32_t)ret;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 4: 0x14154ce20 (XXH32_update — LZ4F frame content checksum)
 * Win64 args: rcx=state (48B), rdx=input, r8=len. Returns 0 (XXH_OK).
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_lz_xxh32_update64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint64_t st_va = C->r[1], in_va = C->r[2], len = C->r[8], rsp = C->r[4];
    const uint8_t *rsp_p = se64_lz_region_ptr64(C, rsp, 8u, 0);
    uint8_t *st = se64_lz_region_ptr64(C, st_va, 0x30u, 1);
    if (__builtin_expect(!rsp_p || !st, 0)) return -1;
    if (__builtin_expect(se64_lz_overlap64(st_va, 0x30u, rsp, 8u), 0)) return -1;
    if (__builtin_expect(len > (uint64_t)SIZE_MAX, 0)) return -1;

    const uint8_t *p = NULL;
    if (len > 0u) {
        if (__builtin_expect(se64_lz_overlap64(st_va, 0x30u, in_va, len), 0)) return -1;
        p = se64_lz_region_ptr64(C, in_va, (size_t)len, 0);
        if (__builtin_expect(!p, 0)) return -1;
    }

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint32_t memsize = se64_lz_rd32(st + 0x2cu);
    if (__builtin_expect(memsize >= 16u, 0)) return -1;

    const uint32_t P1 = UINT32_C(0x9E3779B1);
    const uint32_t P2 = UINT32_C(0x85EBCA77);

    uint64_t total_len = se64_lz_rd64(st + 0x00u) + len;
    se64_lz_wr64(st + 0x00u, total_len);

    if (len > 0u) {
        if (memsize + len < 16u) {
            memcpy(st + 0x1cu + memsize, p, (size_t)len);
            se64_lz_wr32(st + 0x2cu, memsize + (uint32_t)len);
        } else {
            const uint8_t *const b_end = p + (size_t)len;
            uint32_t v1 = se64_lz_rd32(st + 0x0cu);
            uint32_t v2 = se64_lz_rd32(st + 0x10u);
            uint32_t v3 = se64_lz_rd32(st + 0x14u);
            uint32_t v4 = se64_lz_rd32(st + 0x18u);

            if (memsize > 0u) {
                size_t fill = 16u - memsize;
                memcpy(st + 0x1cu + memsize, p, fill);
                v1 = se64_lz_rol32(v1 + se64_lz_rd32(st + 0x1cu) * P2, 13u) * P1;
                v2 = se64_lz_rol32(v2 + se64_lz_rd32(st + 0x20u) * P2, 13u) * P1;
                v3 = se64_lz_rol32(v3 + se64_lz_rd32(st + 0x24u) * P2, 13u) * P1;
                v4 = se64_lz_rol32(v4 + se64_lz_rd32(st + 0x28u) * P2, 13u) * P1;
                p += fill;
                memsize = 0u;
            }

            if (p <= b_end - 16) {
                const uint8_t *const limit = b_end - 16;
                do {
                    v1 = se64_lz_rol32(v1 + se64_lz_rd32(p + 0)  * P2, 13u) * P1;
                    v2 = se64_lz_rol32(v2 + se64_lz_rd32(p + 4)  * P2, 13u) * P1;
                    v3 = se64_lz_rol32(v3 + se64_lz_rd32(p + 8)  * P2, 13u) * P1;
                    v4 = se64_lz_rol32(v4 + se64_lz_rd32(p + 12) * P2, 13u) * P1;
                    p += 16;
                } while (p <= limit);
            }

            se64_lz_wr32(st + 0x0cu, v1);
            se64_lz_wr32(st + 0x10u, v2);
            se64_lz_wr32(st + 0x14u, v3);
            se64_lz_wr32(st + 0x18u, v4);

            if (p < b_end) {
                size_t rem = (size_t)(b_end - p);
                memcpy(st + 0x1cu, p, rem);
                memsize = (uint32_t)rem;
            }
            se64_lz_wr32(st + 0x2cu, memsize);
        }
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);

    uint64_t ra = se64_lz_rd64(rsp_p);
    C->r[0] = 0u;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 5: 0x140a83090 (zlib 1.2.7 inflate_fast)
 * Win64 args: rcx=z_streamp strm, edx=unsigned start.
 * Exact pinned .rdata error string VAs from GOG 1.6.1179.0:
 *   0x1419390f0 ("invalid literal/length code")
 *   0x141939110 ("invalid distance code")
 *   0x141939128 ("invalid distance too far back")
 * Pre-validates ALL pointers (strm, state, in, beg..out+avail_out, window, lencode, distcode,
 * incl. secondary Huffman subtable bounds) BEFORE writing a single guest byte.
 * ---------------------------------------------------------------------------------------------- */
#define SE64_ZLIB_MSG_LITLEN_VA UINT64_C(0x1419390f0)
#define SE64_ZLIB_MSG_DIST_VA   UINT64_C(0x141939110)
#define SE64_ZLIB_MSG_FAR_VA    UINT64_C(0x141939128)

static inline int se64_lz_huff_table_valid64(const uint8_t *tbl, uint32_t root_bits,
                                             size_t avail_bytes) {
    size_t root_n = (size_t)1u << root_bits;
    size_t avail_entries = avail_bytes >> 2;
    if (avail_entries < root_n) return 0;
    /* Fast accept when region holds full ENOUGH_LENS/ENOUGH_DISTS table? Still scan root entries
     * (at most 512..1024 entries, typically <= 512) to guarantee 0 OOB even on corrupt tables. */
    for (size_t i = 0; i < root_n; ++i) {
        uint32_t entry = se64_lz_rd32(tbl + i * 4u);
        uint32_t op = entry & 0xffu;
        if (op != 0u && !(op & 0x50u)) {
            uint32_t sub_bits = op & 0x0fu;
            uint32_t sub_off = entry >> 16;
            size_t need_end = (size_t)sub_off + ((size_t)1u << sub_bits);
            if (need_end > avail_entries) return 0;
            /* Verify secondary entries don't chain to a 3rd level beyond avail_entries */
            for (size_t j = sub_off; j < need_end; ++j) {
                uint32_t e2 = se64_lz_rd32(tbl + j * 4u);
                uint32_t op2 = e2 & 0xffu;
                if (op2 != 0u && !(op2 & 0x50u)) return 0;
            }
        }
    }
    return 1;
}

static inline int se64_lz_inflate_fast64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint64_t strm_va = C->r[1], rsp = C->r[4];
    uint32_t start = (uint32_t)C->r[2];

    const uint8_t *rsp_p = se64_lz_region_ptr64(C, rsp, 8u, 0);
    uint8_t *strm = se64_lz_region_ptr64(C, strm_va, 0x58u, 1);
    if (__builtin_expect(!rsp_p || !strm, 0)) return -1;
    if (__builtin_expect(se64_lz_overlap64(strm_va, 0x58u, rsp, 8u), 0)) return -1;

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint64_t state_va = se64_lz_rd64(strm + 0x28u);
    uint8_t *state = se64_lz_region_ptr64(C, state_va, 0x1be0u, 1);
    if (__builtin_expect(!state, 0)) return -1;
    if (__builtin_expect(se64_lz_overlap64(state_va, 0x1be0u, strm_va, 0x58u) ||
                         se64_lz_overlap64(state_va, 0x1be0u, rsp, 8u), 0))
        return -1;

    uint64_t in_va   = se64_lz_rd64(strm + 0x00u);
    uint32_t avail_in = se64_lz_rd32(strm + 0x08u);
    uint64_t out_va  = se64_lz_rd64(strm + 0x10u);
    uint32_t avail_out = se64_lz_rd32(strm + 0x18u);

    /* Standard zlib precondition: avail_in >= 6, avail_out >= 258, start >= avail_out. */
    if (__builtin_expect(avail_in < 6u || avail_out < 258u || start < avail_out, 0))
        return -1;

    uint32_t wsize    = se64_lz_rd32(state + 0x2cu);
    uint32_t whave    = se64_lz_rd32(state + 0x30u);
    uint32_t wnext    = se64_lz_rd32(state + 0x34u);
    uint64_t win_va   = se64_lz_rd64(state + 0x38u);
    uint32_t hold     = se64_lz_rd32(state + 0x40u);
    uint32_t bits     = se64_lz_rd32(state + 0x44u);
    uint64_t lcode_va = se64_lz_rd64(state + 0x58u);
    uint64_t dcode_va = se64_lz_rd64(state + 0x60u);
    uint32_t lbits    = se64_lz_rd32(state + 0x68u);
    uint32_t dbits    = se64_lz_rd32(state + 0x6cu);
    int32_t  sane     = (int32_t)se64_lz_rd32(state + 0x1bd8u);

    if (__builtin_expect(lbits == 0u || lbits > 15u || dbits == 0u || dbits > 15u || bits > 32u, 0))
        return -1;
    if (__builtin_expect(whave > 0u && (wsize == 0u || whave > wsize || wnext >= wsize), 0))
        return -1;

    uint32_t prev_out = start - avail_out;
    if (__builtin_expect(out_va < (uint64_t)prev_out, 0)) return -1;
    uint64_t beg_va = out_va - (uint64_t)prev_out;
    uint64_t total_out_span = (uint64_t)prev_out + (uint64_t)avail_out;
    if (__builtin_expect(total_out_span > (uint64_t)SIZE_MAX, 0)) return -1;

    const uint8_t *in_base = se64_lz_region_ptr64(C, in_va, (size_t)avail_in, 0);
    uint8_t *beg_base = se64_lz_region_ptr64(C, beg_va, (size_t)total_out_span, 1);
    if (__builtin_expect(!in_base || !beg_base, 0)) return -1;

    if (__builtin_expect(!sane, 0)) return -1;
    const uint8_t *window = NULL;
    if (whave > 0u) {
        window = se64_lz_region_ptr64(C, win_va, (size_t)wsize, 0);
        if (__builtin_expect(!window, 0)) return -1;
    }

    size_t lcode_avail = 0, dcode_avail = 0;
    const uint8_t *lcode = se64_lz_region_span64(C, lcode_va, ((size_t)1u << lbits) * 4u, 0, &lcode_avail);
    const uint8_t *dcode = se64_lz_region_span64(C, dcode_va, ((size_t)1u << dbits) * 4u, 0, &dcode_avail);
    if (__builtin_expect(!lcode || !dcode, 0)) return -1;
    if (__builtin_expect(!se64_lz_huff_table_valid64(lcode, lbits, lcode_avail) ||
                         !se64_lz_huff_table_valid64(dcode, dbits, dcode_avail), 0))
        return -1;

    /* Ensure output buffer does not alias any input/metadata/table/stack span. */
    if (__builtin_expect(se64_lz_overlap64(beg_va, total_out_span, in_va, avail_in) ||
                         se64_lz_overlap64(beg_va, total_out_span, strm_va, 0x58u) ||
                         se64_lz_overlap64(beg_va, total_out_span, state_va, 0x1be0u) ||
                         se64_lz_overlap64(beg_va, total_out_span, rsp, 8u) ||
                         (whave > 0u && se64_lz_overlap64(beg_va, total_out_span, win_va, wsize)) ||
                         se64_lz_overlap64(beg_va, total_out_span, lcode_va, lcode_avail) ||
                         se64_lz_overlap64(beg_va, total_out_span, dcode_va, dcode_avail), 0))
        return -1;

    /* Exact zlib 1.2.7 inflate_fast main loop (inffast.c, GOG 0x140a83150..0x140a83584). */
    const uint8_t *in   = in_base;
    const uint8_t *last = in_base + (avail_in - 5u);
    uint8_t *beg        = beg_base;
    uint8_t *out        = beg_base + prev_out;
    uint8_t *end        = out + (avail_out - 257u);
    const uint32_t lmask = (1u << lbits) - 1u;
    const uint32_t dmask = (1u << dbits) - 1u;

    do {
        if (bits < 15u) {
            hold += (uint32_t)(*in++) << bits;
            bits += 8u;
            hold += (uint32_t)(*in++) << bits;
            bits += 8u;
        }
        uint32_t here = se64_lz_rd32(lcode + (size_t)(hold & lmask) * 4u);
    dolen:
        {
            uint32_t op_b = (here >> 8) & 0xffu;
            hold >>= op_b;
            bits -= op_b;
            uint32_t op = here & 0xffu;
            if (op == 0u) {
                *out++ = (uint8_t)(here >> 16);
            } else if (op & 16u) {
                uint32_t len = here >> 16;
                uint32_t extra = op & 15u;
                if (extra) {
                    if (bits < extra) {
                        hold += (uint32_t)(*in++) << bits;
                        bits += 8u;
                    }
                    len += hold & ((1u << extra) - 1u);
                    hold >>= extra;
                    bits -= extra;
                }
                if (bits < 15u) {
                    hold += (uint32_t)(*in++) << bits;
                    bits += 8u;
                    hold += (uint32_t)(*in++) << bits;
                    bits += 8u;
                }
                here = se64_lz_rd32(dcode + (size_t)(hold & dmask) * 4u);
            dodist:
                {
                    uint32_t db = (here >> 8) & 0xffu;
                    hold >>= db;
                    bits -= db;
                    uint32_t dop = here & 0xffu;
                    if (dop & 16u) {
                        uint32_t dist = here >> 16;
                        uint32_t dextra = dop & 15u;
                        if (bits < dextra) {
                            hold += (uint32_t)(*in++) << bits;
                            bits += 8u;
                            if (bits < dextra) {
                                hold += (uint32_t)(*in++) << bits;
                                bits += 8u;
                            }
                        }
                        dist += hold & ((1u << dextra) - 1u);
                        hold >>= dextra;
                        bits -= dextra;
                        uint32_t max_in_out = (uint32_t)(out - beg);
                        if (dist > max_in_out) {
                            uint32_t back = dist - max_in_out;
                            if (back > whave && sane) {
                                se64_lz_wr64(strm + 0x20u, SE64_ZLIB_MSG_FAR_VA);
                                se64_lz_wr32(state + 0x00u, 29u);
                                break;
                            }
                            const uint8_t *from;
                            if (wnext == 0u) {
                                from = window + (wsize - back);
                                if (back < len) {
                                    len -= back;
                                    memcpy(out, from, back);
                                    out += back;
                                    from = out - dist;
                                }
                            } else if (wnext < back) {
                                uint32_t tail = back - wnext;
                                from = window + (wsize - tail);
                                if (tail < len) {
                                    len -= tail;
                                    memcpy(out, from, tail);
                                    out += tail;
                                    from = window;
                                    if (wnext < len) {
                                        len -= wnext;
                                        memcpy(out, from, wnext);
                                        out += wnext;
                                        from = out - dist;
                                    }
                                }
                            } else {
                                from = window + (wnext - back);
                                if (back < len) {
                                    len -= back;
                                    memcpy(out, from, back);
                                    out += back;
                                    from = out - dist;
                                }
                            }
                            while (len > 0u) { *out++ = *from++; --len; }
                        } else {
                            uint8_t *from = out - dist;
                            if (dist >= 8u && len >= 8u) {
                                while (len >= 8u) {
                                    memcpy(out, from, 8);
                                    out += 8;
                                    from += 8;
                                    len -= 8u;
                                }
                            }
                            while (len > 0u) { *out++ = *from++; --len; }
                        }
                    } else if ((dop & 64u) == 0u) {
                        uint32_t sub = (here >> 16) + (hold & ((1u << dop) - 1u));
                        here = se64_lz_rd32(dcode + (size_t)sub * 4u);
                        goto dodist;
                    } else {
                        se64_lz_wr64(strm + 0x20u, SE64_ZLIB_MSG_DIST_VA);
                        se64_lz_wr32(state + 0x00u, 29u);
                        break;
                    }
                }
            } else if ((op & 64u) == 0u) {
                uint32_t sub = (here >> 16) + (hold & ((1u << op) - 1u));
                here = se64_lz_rd32(lcode + (size_t)sub * 4u);
                goto dolen;
            } else if (op & 32u) {
                se64_lz_wr32(state + 0x00u, 11u);
                break;
            } else {
                se64_lz_wr64(strm + 0x20u, SE64_ZLIB_MSG_LITLEN_VA);
                se64_lz_wr32(state + 0x00u, 29u);
                break;
            }
        }
    } while (in < last && out < end);

    /* Return unused bytes (on average, may be one or two). */
    uint32_t unused = bits >> 3;
    in -= unused;
    bits -= unused << 3;
    hold &= (1u << bits) - 1u;

    /* Update strm and state with exact guest VAs and counts. */
    uint64_t new_in_va  = in_va + (uint64_t)(in - in_base);
    uint64_t new_out_va = beg_va + (uint64_t)(out - beg);
    uint32_t new_avail_in  = (uint32_t)((last - in) + 5);
    uint32_t new_avail_out = (uint32_t)((end - out) + 257);

    se64_lz_wr64(strm + 0x00u, new_in_va);
    se64_lz_wr32(strm + 0x08u, new_avail_in);
    se64_lz_wr64(strm + 0x10u, new_out_va);
    se64_lz_wr32(strm + 0x18u, new_avail_out);
    se64_lz_wr32(state + 0x40u, hold);
    se64_lz_wr32(state + 0x44u, bits);
    __atomic_thread_fence(__ATOMIC_RELEASE);

    uint64_t ra = se64_lz_rd64(rsp_p);
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 6: 0x140a81fb0 (zlib 1.2.7 adler32)
 * Win64 args: ecx=uint32_t adler, rdx=const uint8_t *buf, r8d=uint32_t len.
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_lz_adler32_64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint32_t adler = (uint32_t)C->r[1];
    uint64_t buf_va = C->r[2], rsp = C->r[4];
    uint32_t len = (uint32_t)C->r[8];

    const uint8_t *rsp_p = se64_lz_region_ptr64(C, rsp, 8u, 0);
    if (__builtin_expect(!rsp_p, 0)) return -1;

    uint32_t s2 = (adler >> 16) & 0xffffu;
    uint32_t s1 = adler & 0xffffu;
    uint32_t res;

    if (len == 1u) {
        const uint8_t *buf = se64_lz_region_ptr64(C, buf_va, 1u, 0);
        if (__builtin_expect(!buf, 0)) return -1;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        s1 += buf[0];
        if (s1 >= 65521u) s1 -= 65521u;
        s2 += s1;
        if (s2 >= 65521u) s2 -= 65521u;
        res = (s2 << 16) | s1;
    } else if (!buf_va) {
        res = 1u;
    } else if (len == 0u) {
        if (s1 >= 65521u) s1 -= 65521u;
        s2 %= 65521u;
        res = (s2 << 16) | s1;
    } else {
        const uint8_t *buf = se64_lz_region_ptr64(C, buf_va, (size_t)len, 0);
        if (__builtin_expect(!buf, 0)) return -1;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (len < 16u) {
            while (len--) { s1 += *buf++; s2 += s1; }
            if (s1 >= 65521u) s1 -= 65521u;
            s2 %= 65521u;
        } else {
            while (len >= 5552u) {
                len -= 5552u;
                unsigned n = 5552u / 16u;
                do {
                    s1 += buf[0];  s2 += s1; s1 += buf[1];  s2 += s1;
                    s1 += buf[2];  s2 += s1; s1 += buf[3];  s2 += s1;
                    s1 += buf[4];  s2 += s1; s1 += buf[5];  s2 += s1;
                    s1 += buf[6];  s2 += s1; s1 += buf[7];  s2 += s1;
                    s1 += buf[8];  s2 += s1; s1 += buf[9];  s2 += s1;
                    s1 += buf[10]; s2 += s1; s1 += buf[11]; s2 += s1;
                    s1 += buf[12]; s2 += s1; s1 += buf[13]; s2 += s1;
                    s1 += buf[14]; s2 += s1; s1 += buf[15]; s2 += s1;
                    buf += 16;
                } while (--n);
                s1 %= 65521u;
                s2 %= 65521u;
            }
            if (len) {
                while (len >= 16u) {
                    len -= 16u;
                    s1 += buf[0];  s2 += s1; s1 += buf[1];  s2 += s1;
                    s1 += buf[2];  s2 += s1; s1 += buf[3];  s2 += s1;
                    s1 += buf[4];  s2 += s1; s1 += buf[5];  s2 += s1;
                    s1 += buf[6];  s2 += s1; s1 += buf[7];  s2 += s1;
                    s1 += buf[8];  s2 += s1; s1 += buf[9];  s2 += s1;
                    s1 += buf[10]; s2 += s1; s1 += buf[11]; s2 += s1;
                    s1 += buf[12]; s2 += s1; s1 += buf[13]; s2 += s1;
                    s1 += buf[14]; s2 += s1; s1 += buf[15]; s2 += s1;
                    buf += 16;
                }
                while (len--) { s1 += *buf++; s2 += s1; }
                s1 %= 65521u;
                s2 %= 65521u;
            }
        }
        res = (s2 << 16) | s1;
    }

    uint64_t ra = se64_lz_rd64(rsp_p);
    C->r[0] = (uint64_t)res;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernels 7 & 8: 0x140a82380 (zlib 1.2.7 crc32) & 0x140a82590 (zlib 1.2.7 crc32_little)
 * Slice-by-8 IEEE 802.3 CRC-32 (poly 0xEDB88320, ~crc pre/post inversion).
 * ---------------------------------------------------------------------------------------------- */
static inline const uint32_t (*se64_lz_crc32_s8_tbl64(void))[256] {
    static uint32_t tbl[8][256];
    static int ready = 0;
    if (__builtin_expect(!__atomic_load_n(&ready, __ATOMIC_ACQUIRE), 0)) {
        for (uint32_t i = 0; i < 256u; ++i) {
            uint32_t c = i;
            for (unsigned b = 0; b < 8u; ++b)
                c = (c >> 1) ^ ((c & 1u) ? UINT32_C(0xEDB88320) : 0u);
            tbl[0][i] = c;
        }
        for (unsigned k = 1; k < 8u; ++k) {
            for (uint32_t i = 0; i < 256u; ++i) {
                uint32_t prev = tbl[k - 1u][i];
                tbl[k][i] = (prev >> 8) ^ tbl[0][prev & 0xffu];
            }
        }
        __atomic_store_n(&ready, 1, __ATOMIC_RELEASE);
    }
    return tbl;
}

static inline uint32_t se64_lz_crc32_compute64(uint32_t crc, const uint8_t *buf, uint32_t len) {
    const uint32_t (*t)[256] = se64_lz_crc32_s8_tbl64();
    uint32_t c = ~crc;
    while (len >= 8u) {
        uint32_t lo = se64_lz_rd32(buf) ^ c;
        uint32_t hi = se64_lz_rd32(buf + 4);
        c = t[7][lo & 0xffu] ^
            t[6][(lo >> 8) & 0xffu] ^
            t[5][(lo >> 16) & 0xffu] ^
            t[4][(lo >> 24) & 0xffu] ^
            t[3][hi & 0xffu] ^
            t[2][(hi >> 8) & 0xffu] ^
            t[1][(hi >> 16) & 0xffu] ^
            t[0][(hi >> 24) & 0xffu];
        buf += 8;
        len -= 8u;
    }
    while (len--) {
        c = t[0][(c ^ *buf++) & 0xffu] ^ (c >> 8);
    }
    return ~c;
}

static inline int se64_lz_crc32_64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint32_t crc = (uint32_t)C->r[1];
    uint64_t buf_va = C->r[2], rsp = C->r[4];
    uint32_t len = (uint32_t)C->r[8];
    const uint8_t *rsp_p = se64_lz_region_ptr64(C, rsp, 8u, 0);
    if (__builtin_expect(!rsp_p, 0)) return -1;

    uint32_t res;
    if (!buf_va) {
        res = 0u;
    } else if (len == 0u) {
        res = crc;
    } else {
        const uint8_t *buf = se64_lz_region_ptr64(C, buf_va, (size_t)len, 0);
        if (__builtin_expect(!buf, 0)) return -1;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        res = se64_lz_crc32_compute64(crc, buf, len);
    }

    uint64_t ra = se64_lz_rd64(rsp_p);
    C->r[0] = (uint64_t)res;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

static inline int se64_lz_crc32_little64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint32_t crc = (uint32_t)C->r[1];
    uint64_t buf_va = C->r[2], rsp = C->r[4];
    uint32_t len = (uint32_t)C->r[8];
    const uint8_t *rsp_p = se64_lz_region_ptr64(C, rsp, 8u, 0);
    if (__builtin_expect(!rsp_p, 0)) return -1;

    uint32_t res = crc;
    if (len > 0u) {
        const uint8_t *buf = se64_lz_region_ptr64(C, buf_va, (size_t)len, 0);
        if (__builtin_expect(!buf, 0)) return -1;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        res = se64_lz_crc32_compute64(crc, buf, len);
    }

    uint64_t ra = se64_lz_rd64(rsp_p);
    C->r[0] = (uint64_t)res;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 9: 0x140a81de0 (zlib 1.2.7 longest_match)
 * Win64 args: rcx=deflate_state *s, edx=uint32_t cur_match.
 * Matches GOG 1.6.1179.0 0x140a81de0..0x140a81fa2 bit-for-bit, including zlib 1.2.7's exact
 * scan[2]/match[2] skip and 8-byte comparison cadence up to strstart + 258 (0x102).
 * Writes s->match_start (+0x98) only at completion so any corrupt prev[] declines with 0 writes.
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_lz_longest_match64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint64_t s_va = C->r[1], rsp = C->r[4];
    uint32_t cur_match = (uint32_t)C->r[2];

    const uint8_t *rsp_p = se64_lz_region_ptr64(C, rsp, 8u, 0);
    uint8_t *s = se64_lz_region_ptr64(C, s_va, 0xc0u, 1);
    if (__builtin_expect(!rsp_p || !s, 0)) return -1;
    if (__builtin_expect(se64_lz_overlap64(s_va, 0xc0u, rsp, 8u), 0)) return -1;

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint32_t w_size    = se64_lz_rd32(s + 0x44u);
    uint32_t w_mask    = se64_lz_rd32(s + 0x4cu);
    uint64_t win_va    = se64_lz_rd64(s + 0x50u);
    uint64_t prev_va   = se64_lz_rd64(s + 0x60u);
    uint32_t strstart  = se64_lz_rd32(s + 0x94u);
    uint32_t lookahead = se64_lz_rd32(s + 0x9cu);
    int32_t  best_len  = (int32_t)se64_lz_rd32(s + 0xa0u);
    uint32_t chain_len = se64_lz_rd32(s + 0xa4u);
    uint32_t good_m    = se64_lz_rd32(s + 0xb4u);
    int32_t  nice_m    = (int32_t)se64_lz_rd32(s + 0xb8u);

    if (__builtin_expect(w_size < 0x106u || w_size > 0x10000u || w_mask >= w_size ||
                         best_len < 1 || best_len > 258 || chain_len == 0u || nice_m < 0, 0))
        return -1;
    uint32_t win_bytes = w_size * 2u;
    if (__builtin_expect(strstart > win_bytes - 260u || cur_match > win_bytes - 260u, 0))
        return -1;

    const uint8_t *window = se64_lz_region_ptr64(C, win_va, (size_t)win_bytes, 0);
    const uint8_t *prev   = se64_lz_region_ptr64(C, prev_va, ((size_t)w_mask + 1u) * 2u, 0);
    if (__builtin_expect(!window || !prev, 0)) return -1;
    if (__builtin_expect(se64_lz_overlap64(s_va + 0x98u, 4u, win_va, win_bytes) ||
                         se64_lz_overlap64(s_va + 0x98u, 4u, prev_va, ((uint64_t)w_mask + 1u) * 2u), 0))
        return -1;

    uint32_t limit = (strstart > w_size - 0x106u) ? (strstart - (w_size - 0x106u)) : 0u;
    if ((uint32_t)best_len >= good_m) chain_len >>= 2;
    if (__builtin_expect(chain_len == 0u, 0)) return -1;
    if ((uint32_t)nice_m > lookahead) nice_m = (int32_t)lookahead;

    const uint8_t *const scan = window + strstart;
    uint8_t scan_end1 = scan[best_len - 1];
    uint8_t scan_end  = scan[best_len];
    uint16_t scan_01  = se64_lz_rd16(scan);

    int wrote_ms = 0;
    uint32_t best_match_start = 0u;

    do {
        if (__builtin_expect(cur_match > win_bytes - 260u, 0)) return -1;
        const uint8_t *m = window + cur_match;
        if (m[best_len] == scan_end && m[best_len - 1] == scan_end1 &&
            se64_lz_rd16(m) == scan_01) {
            /* Exact zlib 1.2.7 loop: compares scan[3..258] vs m[3..258] in 8-byte blocks (32 iters). */
            int32_t len = 258;
            for (int32_t off = 3; off < 259; off += 8) {
                uint64_t diff = se64_lz_rd64(scan + off) ^ se64_lz_rd64(m + off);
                if (diff) {
                    len = off + (int32_t)(__builtin_ctzll(diff) >> 3);
                    break;
                }
            }
            if (len > best_len) {
                best_match_start = cur_match;
                wrote_ms = 1;
                best_len = len;
                if (len >= nice_m) break;
                scan_end1 = scan[best_len - 1];
                scan_end  = scan[best_len];
            }
        }
        cur_match = (uint32_t)se64_lz_rd16(prev + (size_t)(cur_match & w_mask) * 2u);
    } while (cur_match > limit && --chain_len != 0u);

    if (wrote_ms) {
        se64_lz_wr32(s + 0x98u, best_match_start);
        __atomic_thread_fence(__ATOMIC_RELEASE);
    }

    uint32_t ret = ((uint32_t)best_len <= lookahead) ? (uint32_t)best_len : lookahead;
    uint64_t ra = se64_lz_rd64(rsp_p);
    C->r[0] = (uint64_t)ret;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

#ifdef __cplusplus
}
#endif
#endif
