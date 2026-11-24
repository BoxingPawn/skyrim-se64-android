/* Opt-in / fail-closed stability & gameplay-bug fixes for GOG Skyrim SE 1.6.1179.0
 * (ported from SSE Engine Fixes, zero private PE bytes in git).
 *
 * Control env var: SE64_CTDFIXES (allowlisted in android/app/src/main/cpp/se64_env_override.h):
 *   "0"    : ALL fixes OFF (100% vanilla 64 MiB save cap & vanilla bug behavior).
 *   unset  : Strictly-safer SaveGameMaxSize (64 MiB -> 128 MiB reserve & write cap) ON;
 *            all other gameplay/shader/animation fixes OFF.
 *   "1"    : ALL 6 verified fixes ON:
 *              1. SaveGameMaxSize          (0x141530ffa VirtualAlloc reserve [driver-side, no NT rebuild!]
 *                                           + 0x141532080 Win32FileType::Write 64 -> 128 MiB [NT --ctdfixes])
 *              2. DoublePerkApply          (0x140717810 ActorProcess::AddPerkEntry duplicate-entry guard [NT])
 *              3. CellInit                 (0x1402b5340 TESObjectCELL::GetLocation raw FormID resolve [NT])
 *              4. AnimationLoadSignedCrash (0x140bb56e0 BShkbAnimationGraph::GetAnimationFile uint16 [NT])
 *              5. VerticalLookSensitivity  (0x14079dd60 @ 0x14079e1ef FPS-independent Y mouse look [NT])
 *              6. WaterflowAnimation       (0x14064ed70 GetShaderTimer(0) timescale-decoupled timer [NT])
 *
 * Fail-closed guarantees:
 *   - Driver-side SaveGameMaxSize verifies exact SHA-256 of the 23 guest code bytes at
 *     [0x141530ffa..0x141531011] before raising the VirtualAlloc reservation size (cached once).
 *   - NT-side fixes verify all 16 pinned GOG 1.6.1179.0 SHA-256 ranges at generation time
 *     in native_tier64.py (--ctdfixes, default OFF = byte-identical output), keep verbatim
 *     _orig fallbacks, preserve all Win64 callee-saved GPRs and XMM registers, and never leave
 *     C->error dirty when declining (-1) to _orig.
 */
#ifndef SE64_CTDFIXES64_H
#define SE64_CTDFIXES64_H
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif
#include "runtime.h"
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

/* ----------------------------------------------------------------------------------------------
 * Runtime toggle (SE64_CTDFIXES):
 *   cached state: -1 = uninitialized, 0 = all OFF ("0"), 1 = default (SaveGameMaxSize ON only),
 *                  2 = all ON ("1").
 * Weak global so driver & NT units share one state slot if linked together.
 * ---------------------------------------------------------------------------------------------- */
__attribute__((weak)) int se64_ctdfixes_state64 = -1;

static inline int se64_ctdfixes_mode64(void) {
    int v = __atomic_load_n(&se64_ctdfixes_state64, __ATOMIC_ACQUIRE);
    if (__builtin_expect(v < 0, 0)) {
        const char *e = getenv("SE64_CTDFIXES");
        if (!e || !*e) {
            v = 1; /* default: strictly-safer SaveGameMaxSize ON, others OFF */
        } else if (e[0] == '0' && !e[1]) {
            v = 0; /* explicit opt-out: 100% vanilla */
        } else if (e[0] == '1' && !e[1]) {
            v = 2; /* explicit opt-in: all 6 fixes ON */
        } else {
            v = 1; /* unrecognized value -> safe default */
        }
        __atomic_store_n(&se64_ctdfixes_state64, v, __ATOMIC_RELEASE);
    }
    return v;
}

static inline int se64_ctdfixes_save_size_on64(void) {
    return se64_ctdfixes_mode64() >= 1;
}

static inline int se64_ctdfixes_all_on64(void) {
    return se64_ctdfixes_mode64() >= 2;
}

/* Explicit override for HOST unit & mutant tests (-1 resets to re-read env). */
static inline void se64_ctdfixes_set64(int mode) {
    int v = (mode < 0) ? -1 : (mode == 0 ? 0 : (mode == 1 ? 1 : 2));
    __atomic_store_n(&se64_ctdfixes_state64, v, __ATOMIC_RELEASE);
}

/* ----------------------------------------------------------------------------------------------
 * Self-contained FIPS 180-4 SHA-256 (zero external deps, zero private PE bytes in git).
 * Used for driver-side fail-closed byte pinning of the VirtualAlloc callsite.
 * ---------------------------------------------------------------------------------------------- */
static inline uint32_t se64_ctdfix_rotr32_64(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32u - n));
}

static inline void se64_ctdfix_sha256_block64(uint32_t st[8], const uint8_t blk[64]) {
    static const uint32_t K[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (unsigned i = 0; i < 16u; ++i) {
        w[i] = ((uint32_t)blk[i * 4u] << 24) | ((uint32_t)blk[i * 4u + 1u] << 16) |
               ((uint32_t)blk[i * 4u + 2u] << 8) | (uint32_t)blk[i * 4u + 3u];
    }
    for (unsigned i = 16u; i < 64u; ++i) {
        uint32_t s0 = se64_ctdfix_rotr32_64(w[i - 15u], 7) ^ se64_ctdfix_rotr32_64(w[i - 15u], 18) ^ (w[i - 15u] >> 3);
        uint32_t s1 = se64_ctdfix_rotr32_64(w[i - 2u], 17) ^ se64_ctdfix_rotr32_64(w[i - 2u], 19) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3], e = st[4], f = st[5], g = st[6], h = st[7];
    for (unsigned i = 0; i < 64u; ++i) {
        uint32_t S1 = se64_ctdfix_rotr32_64(e, 6) ^ se64_ctdfix_rotr32_64(e, 11) ^ se64_ctdfix_rotr32_64(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = se64_ctdfix_rotr32_64(a, 2) ^ se64_ctdfix_rotr32_64(a, 13) ^ se64_ctdfix_rotr32_64(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
    st[4] += e; st[5] += f; st[6] += g; st[7] += h;
}

static inline void se64_ctdfix_sha256_64(const uint8_t *msg, size_t len, uint8_t out[32]) {
    uint32_t st[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    uint8_t blk[64];
    size_t pos = 0;
    while (len - pos >= 64u) {
        se64_ctdfix_sha256_block64(st, msg + pos);
        pos += 64u;
    }
    size_t rem = len - pos;
    memset(blk, 0, sizeof blk);
    if (rem) memcpy(blk, msg + pos, rem);
    blk[rem] = 0x80u;
    if (rem >= 56u) {
        se64_ctdfix_sha256_block64(st, blk);
        memset(blk, 0, sizeof blk);
    }
    uint64_t bits = (uint64_t)len * 8u;
    for (unsigned i = 0; i < 8u; ++i)
        blk[56u + i] = (uint8_t)(bits >> (56u - i * 8u));
    se64_ctdfix_sha256_block64(st, blk);
    for (unsigned i = 0; i < 8u; ++i) {
        out[i * 4u]      = (uint8_t)(st[i] >> 24);
        out[i * 4u + 1u] = (uint8_t)(st[i] >> 16);
        out[i * 4u + 2u] = (uint8_t)(st[i] >> 8);
        out[i * 4u + 3u] = (uint8_t)st[i];
    }
}

/* Safe non-mutating guest memory peek: returns NULL on unmapped/fault without leaving C->error set. */
static inline uint8_t *se64_ctdfix_peek_ptr64(SeCpu *C, uint64_t addr, size_t n, int write) {
    if (__builtin_expect(!C || !addr || !n, 0)) return NULL;
    int saved_err = C->error;
    uint8_t *p = se_ptr(C, addr, n, write);
    if (!p) C->error = saved_err;
    return p;
}

static inline int se64_ctdfix_read_u8_64(SeCpu *C, uint64_t addr, uint8_t *out) {
    const uint8_t *p = se64_ctdfix_peek_ptr64(C, addr, 1u, 0);
    if (!p) return 0;
    *out = *p;
    return 1;
}

static inline int se64_ctdfix_read_u16_64(SeCpu *C, uint64_t addr, uint16_t *out) {
    const uint8_t *p = se64_ctdfix_peek_ptr64(C, addr, 2u, 0);
    if (!p) return 0;
    memcpy(out, p, 2u);
    return 1;
}

static inline int se64_ctdfix_read_u32_64(SeCpu *C, uint64_t addr, uint32_t *out) {
    const uint8_t *p = se64_ctdfix_peek_ptr64(C, addr, 4u, 0);
    if (!p) return 0;
    memcpy(out, p, 4u);
    return 1;
}

static inline int se64_ctdfix_read_u64_64(SeCpu *C, uint64_t addr, uint64_t *out) {
    const uint8_t *p = se64_ctdfix_peek_ptr64(C, addr, 8u, 0);
    if (!p) return 0;
    memcpy(out, p, 8u);
    return 1;
}

/* ----------------------------------------------------------------------------------------------
 * Fix 1A (Driver-side, works immediately with ZERO NT rebuild!): SaveGameMaxSize VirtualAlloc
 * GOG 1.6.1179.0 BSWin32SaveDataSystemUtility::vfunc_5 (0x141530df0, AE ID 109355):
 *   0x141530ffa..0x141531011 (23B): VirtualAlloc(NULL, 0x4000000, MEM_RESERVE, PAGE_READWRITE)
 *   Return PC on guest stack [rsp] = 0x141531011.
 * Raises reservation from 64 MiB (0x4000000) to 128 MiB (0x8000000) after verifying the exact
 * SHA-256 digest of the 23 guest code bytes at 0x141530ffa (fail-closed on any mismatch).
 * VirtualAlloc MEM_RESERVE costs zero physical RAM until Win32FileType::Commit (0x141531ff0)
 * commits 64 KiB chunks on demand.
 * ---------------------------------------------------------------------------------------------- */
#define SE64_CTDFIX_SAVE_VALLOC_CODE_VA UINT64_C(0x141530ffa)
#define SE64_CTDFIX_SAVE_VALLOC_CODE_LEN 23u
#define SE64_CTDFIX_SAVE_VALLOC_RET_PC  UINT64_C(0x141531011)
#define SE64_CTDFIX_SAVE_OLD_SIZE       UINT64_C(0x4000000)
#define SE64_CTDFIX_SAVE_NEW_SIZE       UINT64_C(0x8000000)

__attribute__((weak)) int se64_ctdfix_save_valloc_verified64 = 0; /* 0 unknown, 1 ok, -1 mismatch */

static inline int se64_ctdfix_virtual_alloc_reserve_at64(SeCpu *C, uint64_t code_va, int *verified_cache) {
    if (__builtin_expect(!C || C->error || !se64_ctdfixes_save_size_on64(), 0)) return 0;
    /* Exact argument match: VirtualAlloc(NULL, 0x4000000, MEM_RESERVE(0x2000), PAGE_READWRITE(4)). */
    if (__builtin_expect(C->r[1] != 0u || C->r[2] != SE64_CTDFIX_SAVE_OLD_SIZE ||
                         (uint32_t)C->r[8] != 0x2000u || (uint32_t)C->r[9] != 4u, 1))
        return 0;
    uint64_t ret_pc = 0;
    if (!se64_ctdfix_read_u64_64(C, C->r[4], &ret_pc) || ret_pc != SE64_CTDFIX_SAVE_VALLOC_RET_PC)
        return 0;
    int v = __atomic_load_n(verified_cache, __ATOMIC_ACQUIRE);
    if (__builtin_expect(v == 0, 0)) {
        /* SHA-256 of GOG 1.6.1179.0 [0x141530ffa..0x141531011] (23 bytes; zero PE bytes in git). */
        static const uint8_t want[32] = {
            0x10, 0x57, 0x08, 0x87, 0x00, 0xfd, 0x23, 0xc2,
            0x98, 0x96, 0x27, 0x53, 0x21, 0x18, 0xaa, 0x0a,
            0x53, 0x84, 0x6e, 0xbf, 0x6d, 0xc2, 0x82, 0x5d,
            0x61, 0xe5, 0x18, 0x90, 0x7c, 0x67, 0x74, 0x0d
        };
        const uint8_t *code = se64_ctdfix_peek_ptr64(C, code_va, SE64_CTDFIX_SAVE_VALLOC_CODE_LEN, 0);
        if (!code) {
            v = -1;
        } else {
            uint8_t got[32];
            se64_ctdfix_sha256_64(code, SE64_CTDFIX_SAVE_VALLOC_CODE_LEN, got);
            v = (memcmp(got, want, 32u) == 0) ? 1 : -1;
        }
        __atomic_store_n(verified_cache, v, __ATOMIC_RELEASE);
        fprintf(stderr, "se64 ctdfixes SaveGameMaxSize VirtualAlloc site verified=%d\n", v);
    }
    if (v != 1) return 0;
    C->r[2] = SE64_CTDFIX_SAVE_NEW_SIZE;
    return 1;
}

static inline int se64_ctdfix_virtual_alloc_reserve64(SeCpu *C) {
    return se64_ctdfix_virtual_alloc_reserve_at64(C, SE64_CTDFIX_SAVE_VALLOC_CODE_VA,
                                                  &se64_ctdfix_save_valloc_verified64);
}

/* ----------------------------------------------------------------------------------------------
 * Fix 2 (NT-side): DoublePerkApply
 * GOG 1.6.1179.0 ActorProcess::AddPerkEntry (0x140717810, AE ID 40022, 415 bytes):
 *   On save reload, Actor::FinishLoadGame (0x14068a9da) AND Actor::Set3D (0x14066109e) both
 *   queue task 0x5f (ApplyPerksFromBase), and AddPerkEntry inserts BGSEntryPointPerkEntry*
 *   into middleHigh->perkEntryLists[entryPoint] without checking if the exact pointer is
 *   already present.
 * Returns SE_OK (skipping duplicate insert) iff `entry` is already in perkEntryLists[ep];
 * returns -1 (zero mutations -> verbatim nt_140717810_orig) in all other cases.
 * ---------------------------------------------------------------------------------------------- */
#define SE64_CTDFIX_ENTRY_POINT_PERK_VTABLE UINT64_C(0x1417de680)
#define SE64_CTDFIX_PERK_ENTRY_POINTS_MAX   0x5cu

static inline int se64_ctdfix_add_perk_entry_dedup64(SeCpu *C) {
    if (__builtin_expect(!C || C->error || !se64_ctdfixes_all_on64(), 0)) return -1;
    uint64_t proc = C->r[1], entry = C->r[2], rsp = C->r[4];
    if (!proc || !entry || !rsp) return -1;
    uint64_t vtbl = 0;
    if (!se64_ctdfix_read_u64_64(C, entry, &vtbl) || vtbl != SE64_CTDFIX_ENTRY_POINT_PERK_VTABLE)
        return -1;
    uint8_t ep = 0;
    if (!se64_ctdfix_read_u8_64(C, entry + 0x10u, &ep) || ep >= SE64_CTDFIX_PERK_ENTRY_POINTS_MAX)
        return -1;
    uint64_t mid = 0;
    if (!se64_ctdfix_read_u64_64(C, proc + 0x08u, &mid) || !mid) return -1;
    uint64_t lists = 0;
    if (!se64_ctdfix_read_u64_64(C, mid + 0x288u, &lists) || !lists) return -1;
    uint64_t arr = lists + (uint64_t)ep * 24u;
    uint64_t data = 0;
    uint32_t count = 0;
    if (!se64_ctdfix_read_u64_64(C, arr, &data) || !se64_ctdfix_read_u32_64(C, arr + 0x10u, &count))
        return -1;
    if (!data || !count || count > 4096u) return -1;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t cur = 0;
        if (!se64_ctdfix_read_u64_64(C, data + (uint64_t)i * 8u, &cur)) return -1;
        if (cur == entry) {
            uint64_t ra = 0;
            if (!se64_ctdfix_read_u64_64(C, rsp, &ra)) return -1;
            C->r[4] = rsp + 8u;
            C->rip = ra;
            return SE_OK;
        }
    }
    return -1;
}

/* ----------------------------------------------------------------------------------------------
 * Fix 3 (NT-side): CellInit
 * GOG 1.6.1179.0 TESObjectCELL::GetLocation (0x1402b5340, AE ID 18905, 320 bytes):
 *   Lines 0x1402b5388..0x1402b544b resolve raw FormIDs for uninitialized EncounterZones,
 *   but 0x1402b5450..0x1402b545c returns ExtraDataList::GetLocation() (ExtraLocation type 0x89)
 *   directly WITHOUT checking (cell->formFlags & 0x08). On an uninitialized cell, that field
 *   still holds a raw 32-bit FormID instead of a BGSLocation* pointer -> instant SIGSEGV CTD.
 * Post-hook runs after verbatim nt_1402b5340_orig(C): if !(cell->formFlags & 0x08) and the
 * returned value is a non-zero 32-bit FormID (<= 0xFFFFFFFF), resolves it through
 * TESForm::GetFile(-1) -> TESForm::AddCompileIndex (regular & ESL) -> gFormMap lookup ->
 * BGSLocation formType (0x68 = 104) check, or zeroes C->r[0] to NULL if unresolvable.
 * ---------------------------------------------------------------------------------------------- */
#define SE64_CTDFIX_FORMMAP_LOCK_VA UINT64_C(0x1420fd418)
#define SE64_CTDFIX_FORMMAP_PTR_VA  UINT64_C(0x1420fcf88)
#define SE64_CTDFIX_FORMTYPE_LOC    0x68u

static inline uint32_t se64_ctdfix_crc32_u32_64(uint32_t v) {
    static uint32_t tbl[256];
    static int ready = 0;
    if (__builtin_expect(!__atomic_load_n(&ready, __ATOMIC_ACQUIRE), 0)) {
        for (uint32_t i = 0; i < 256u; ++i) {
            uint32_t c = i;
            for (unsigned b = 0; b < 8u; ++b)
                c = (c >> 1) ^ ((c & 1u) ? UINT32_C(0xEDB88320) : 0u);
            tbl[i] = c;
        }
        __atomic_store_n(&ready, 1, __ATOMIC_RELEASE);
    }
    uint32_t c = tbl[v & 0xffu];
    c = tbl[(c ^ ((v >> 8) & 0xffu)) & 0xffu] ^ (c >> 8);
    c = tbl[(c ^ ((v >> 16) & 0xffu)) & 0xffu] ^ (c >> 8);
    c = tbl[(c ^ ((v >> 24) & 0xffu)) & 0xffu] ^ (c >> 8);
    return c;
}

static inline uint32_t se64_ctdfix_add_compile_index64(SeCpu *C, uint64_t cell, uint32_t raw_id) {
    /* Exact semantics of TESForm::GetFile(cell, -1) (0x1401e0250) +
     * TESForm::AddCompileIndex (0x1401e1470) + TESFile::GetMaster (0x1401c6400) +
     * TESFile::ConvertFormID (0x1401c8ba0). */
    if ((uint32_t)(raw_id - 1u) <= 0x7feu) return raw_id; /* reserved built-in IDs 0x1..0x7ff */
    uint64_t sf_arr = 0;
    if (!se64_ctdfix_read_u64_64(C, cell + 0x08u, &sf_arr) || !sf_arr) return raw_id;
    uint32_t sf_len_u = 0;
    if (!se64_ctdfix_read_u32_64(C, sf_arr + 0x08u, &sf_len_u)) return raw_id;
    int32_t sf_len = (int32_t)sf_len_u;
    if (sf_len <= 0) return raw_id;
    uint64_t sf_data = 0, file = 0;
    if (!se64_ctdfix_read_u64_64(C, sf_arr, &sf_data) || !sf_data) return raw_id;
    if (!se64_ctdfix_read_u64_64(C, sf_data + (uint64_t)(uint32_t)(sf_len - 1) * 8u, &file) || !file)
        return raw_id;
    uint32_t master_idx = (raw_id >> 24) + 1u;
    uint32_t master_cnt = 0;
    uint64_t src_file = 0;
    if (se64_ctdfix_read_u32_64(C, file + 0x460u, &master_cnt) && master_idx <= master_cnt) {
        if (master_idx == 0u) {
            src_file = file;
        } else {
            uint64_t mptrs = 0;
            if (se64_ctdfix_read_u64_64(C, file + 0x468u, &mptrs) && mptrs)
                (void)se64_ctdfix_read_u64_64(C, mptrs + (uint64_t)(master_idx - 1u) * 8u, &src_file);
        }
    }
    if (!src_file) src_file = file;
    uint32_t fflags = 0;
    if (!se64_ctdfix_read_u32_64(C, src_file + 0x438u, &fflags)) return raw_id;
    if ((fflags >> 9) & 1u) {
        /* ESL light plugin (0xFE000000 | (smallIndex << 12) | (id & 0xFFF)) */
        uint16_t small_idx = 0;
        if (!se64_ctdfix_read_u16_64(C, src_file + 0x47au, &small_idx)) return raw_id;
        return UINT32_C(0xFE000000) | ((uint32_t)small_idx << 12) | (raw_id & 0xFFFu);
    } else {
        /* Regular ESM/ESP plugin ((compileIndex << 24) | (id & 0x00FFFFFF)) */
        uint8_t comp_idx = 0;
        if (!se64_ctdfix_read_u8_64(C, src_file + 0x478u, &comp_idx)) return raw_id;
        return ((uint32_t)comp_idx << 24) | (raw_id & UINT32_C(0x00FFFFFF));
    }
}

static inline uint64_t se64_ctdfix_lookup_form_at64(SeCpu *C, uint32_t form_id,
                                                    uint64_t lock_va, uint64_t map_ptr_va) {
    uint8_t *lock_raw = se64_ctdfix_peek_ptr64(C, lock_va, 8u, 1);
    const uint8_t *map_raw = se64_ctdfix_peek_ptr64(C, map_ptr_va, 8u, 0);
    if (!lock_raw || !map_raw) return 0;
    uint32_t *writer_tid_p = (uint32_t *)(void *)lock_raw;
    uint32_t *bits_p = (uint32_t *)(void *)(lock_raw + 4u);
    int locked = 0;
    for (unsigned tries = 0; tries < 64u; ++tries) {
        if (__atomic_load_n(writer_tid_p, __ATOMIC_ACQUIRE) != 0u) continue;
        uint32_t old = __atomic_load_n(bits_p, __ATOMIC_ACQUIRE);
        if ((old & UINT32_C(0xF0000000)) != 0u || old >= UINT32_C(0x0FFFFFFE)) continue;
        if (__atomic_compare_exchange_n(bits_p, &old, old + 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            locked = 1;
            break;
        }
    }
    if (!locked) return 0;
    uint64_t map = 0, result = 0;
    memcpy(&map, map_raw, 8u);
    if (map) {
        uint64_t buckets = 0, sentinel = 0;
        uint32_t cap = 0;
        if (se64_ctdfix_read_u64_64(C, map + 0x28u, &buckets) && buckets &&
            se64_ctdfix_read_u32_64(C, map + 0x0cu, &cap) && cap &&
            se64_ctdfix_read_u64_64(C, map + 0x18u, &sentinel)) {
            uint32_t h = se64_ctdfix_crc32_u32_64(form_id);
            uint64_t cur = buckets + (uint64_t)(h & (cap - 1u)) * 24u;
            uint64_t next = 0;
            if (se64_ctdfix_read_u64_64(C, cur + 0x10u, &next) && next != 0u) {
                for (uint32_t steps = 0; steps < cap; ++steps) {
                    uint32_t key = 0;
                    if (!se64_ctdfix_read_u32_64(C, cur, &key)) break;
                    if (key == form_id) {
                        (void)se64_ctdfix_read_u64_64(C, cur + 0x08u, &result);
                        break;
                    }
                    if (next == sentinel || !next) break;
                    cur = next;
                    if (!se64_ctdfix_read_u64_64(C, cur + 0x10u, &next)) break;
                }
            }
        }
    }
    __atomic_fetch_sub(bits_p, 1u, __ATOMIC_RELEASE);
    return result;
}

static inline void se64_ctdfix_cell_get_location_post_at64(SeCpu *C, uint64_t cell,
                                                           uint64_t lock_va, uint64_t map_ptr_va) {
    if (__builtin_expect(!C || C->error || !cell || !se64_ctdfixes_all_on64(), 0)) return;
    uint64_t ret = C->r[0];
    if (ret == 0u || ret > UINT64_C(0xFFFFFFFF)) return;
    uint32_t flags = 0;
    if (!se64_ctdfix_read_u32_64(C, cell + 0x10u, &flags)) return;
    if ((flags & 0x08u) != 0u) return; /* kInitialized set: not a raw FormID */
    uint32_t fid = se64_ctdfix_add_compile_index64(C, cell, (uint32_t)ret);
    uint64_t form = se64_ctdfix_lookup_form_at64(C, fid, lock_va, map_ptr_va);
    uint8_t ftype = 0;
    if (form && se64_ctdfix_read_u8_64(C, form + 0x1au, &ftype) && ftype == SE64_CTDFIX_FORMTYPE_LOC) {
        C->r[0] = form;
    } else {
        C->r[0] = 0u; /* fail safe: never return a raw 32-bit FormID as a BGSLocation* */
    }
}

static inline void se64_ctdfix_cell_get_location_post64(SeCpu *C, uint64_t cell) {
    se64_ctdfix_cell_get_location_post_at64(C, cell, SE64_CTDFIX_FORMMAP_LOCK_VA, SE64_CTDFIX_FORMMAP_PTR_VA);
}

/* ----------------------------------------------------------------------------------------------
 * Fix 4 (NT-side): AnimationLoadSignedCrash
 * GOG 1.6.1179.0 BShkbAnimationGraph::GetAnimationFile (0x140bb56e0, 34 bytes):
 *   Vanilla does `test dx, dx; js empty; movsx eax, dx; cmp eax, [proj+0x50]; jae empty`,
 *   rejecting animation indices >= 32768 (0x8000..0xFFFF) due to signed int16 handling.
 * Treats dx as unsigned uint16_t (0..65535) when in bounds (< projectData->count), falling
 * through to _orig (empty sentinel 0x140baa1f0) when out of bounds or on any error.
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_ctdfix_anim_get_file64(SeCpu *C) {
    if (__builtin_expect(!C || C->error || !se64_ctdfixes_all_on64(), 0)) return -1;
    uint64_t graph = C->r[1], rsp = C->r[4];
    if (!graph || !rsp) return -1;
    uint32_t idx = (uint32_t)(uint16_t)C->r[2];
    uint64_t proj = 0;
    if (!se64_ctdfix_read_u64_64(C, graph + 0x200u, &proj) || !proj) return -1;
    uint32_t count = 0;
    if (!se64_ctdfix_read_u32_64(C, proj + 0x50u, &count)) return -1;
    if (idx >= count) return -1; /* out of bounds -> verbatim _orig empty sentinel */
    uint64_t base = 0, ra = 0;
    if (!se64_ctdfix_read_u64_64(C, proj + 0x40u, &base)) return -1;
    if (!se64_ctdfix_read_u64_64(C, rsp, &ra)) return -1;
    C->r[0] = base + ((uint64_t)idx << 5);
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Fix 5 (NT-side): VerticalLookSensitivity
 * GOG 1.6.1179.0 PlayerControls::LookUpdate (0x14079dd60, AE ID 42351, mouse block 0x14079e1ad):
 *   Horizontal mouse look divides by gSecondsSinceLastFrame_RealTime (xmm1), whereas vertical
 *   mouse look omits the division, causing vertical sensitivity to scale with frame time.
 * Applied right after 0x14079e1ef (`mulss xmm0, [fMouseHeadingYScale]`): scales xmm0[0..3] by
 * `(1.0f / 60.0f) / dt`, where dt = xmm1[0..3] (already tested != 0 at 0x14079e1b8).
 * At 60 FPS (dt = 1/60), factor == 1.0f (exact vanilla feel); at 30/90/120/240 FPS, vertical
 * look speed stays strictly framerate-independent.
 * ---------------------------------------------------------------------------------------------- */
#define SE64_CTDFIX_DELTA_REAL_VA UINT64_C(0x1431cd6cc)

static inline void se64_ctdfix_vlook_scale_xmm64(uint8_t xmm0[16], const uint8_t xmm1[16]) {
    if (__builtin_expect(!se64_ctdfixes_all_on64(), 0)) return;
    float y_factor = 0.0f, dt = 0.0f;
    memcpy(&y_factor, xmm0, 4u);
    memcpy(&dt, xmm1, 4u);
    if (!isfinite(y_factor) || !isfinite(dt) || dt <= 0.0f) return;
    const float ref_dt = 1.0f / 60.0f;
    float scaled = y_factor * (ref_dt / dt);
    if (!isfinite(scaled)) return;
    memcpy(xmm0, &scaled, 4u);
}

static inline void se64_ctdfix_vlook_scale_cpu_at64(SeCpu *C, uint8_t lxmm0[16], uint64_t dt_real_va) {
    if (__builtin_expect(!C || C->error || !lxmm0 || !se64_ctdfixes_all_on64(), 0)) return;
    uint32_t dt_bits = 0;
    if (!se64_ctdfix_read_u32_64(C, dt_real_va, &dt_bits)) return;
    uint8_t dt_xmm[16] = {0};
    memcpy(dt_xmm, &dt_bits, 4u);
    se64_ctdfix_vlook_scale_xmm64(lxmm0, dt_xmm);
    memcpy(C->xmm[0], lxmm0, 4u);
}

static inline void se64_ctdfix_vlook_scale_cpu64(SeCpu *C, uint8_t lxmm0[16]) {
    se64_ctdfix_vlook_scale_cpu_at64(C, lxmm0, SE64_CTDFIX_DELTA_REAL_VA);
}

/* ----------------------------------------------------------------------------------------------
 * Fix 6 (NT-side): WaterflowAnimation
 * GOG 1.6.1179.0 GetShaderTimer (0x14064ed70, AE ID 36650, 157 bytes):
 *   When timerIndex == 0 (gShaderTimer[0] at 0x1420340a0, consumed by BSWaterShader::Func4),
 *   vanilla returns Calendar::GetHour() * 60.0f * 60.0f, coupling water animation speed directly
 *   to timescale (changing timescale breaks water animation speed).
 * Replaces timerIndex == 0 with a timescale-decoupled double accumulator advancing by
 * (double)gSecondsSinceLastFrame_WorldTime * 20.0 (vanilla default timescale=20 speed),
 * paused in menu mode (dl != 0), wrapped modulo 86400.0 so float32 never loses precision.
 * All other timer indices (1..4) decline (-1) to verbatim nt_14064ed70_orig.
 * ---------------------------------------------------------------------------------------------- */
#define SE64_CTDFIX_DELTA_WORLD_VA UINT64_C(0x1431cd6c8)

__attribute__((weak)) double se64_ctdfix_waterflow_accum64 = 0.0;
__attribute__((weak)) pthread_mutex_t se64_ctdfix_waterflow_mu64 = PTHREAD_MUTEX_INITIALIZER;

static inline int se64_ctdfix_waterflow_timer_at64(SeCpu *C, uint64_t dt_world_va,
                                                   double *accum_state, pthread_mutex_t *mu) {
    if (__builtin_expect(!C || C->error || !se64_ctdfixes_all_on64(), 0)) return -1;
    if ((uint32_t)C->r[1] != 0u) return -1; /* only timerIndex == 0 (waterflow) */
    uint64_t rsp = C->r[4];
    if (!rsp) return -1;
    uint32_t dt_bits = 0;
    if (!se64_ctdfix_read_u32_64(C, dt_world_va, &dt_bits)) return -1;
    uint64_t ra = 0;
    if (!se64_ctdfix_read_u64_64(C, rsp, &ra)) return -1;
    float dt = 0.0f;
    memcpy(&dt, &dt_bits, 4u);
    uint8_t in_menu = (uint8_t)C->r[2];
    if (mu) pthread_mutex_lock(mu);
    double cur = *accum_state;
    if (!in_menu && isfinite(dt) && dt > 0.0f && dt < 10.0f) {
        cur += (double)dt * 20.0;
        if (cur >= 86400.0 || cur < 0.0 || !isfinite(cur))
            cur = fmod(cur, 86400.0);
        if (cur < 0.0 || !isfinite(cur)) cur = 0.0;
        *accum_state = cur;
    }
    if (mu) pthread_mutex_unlock(mu);
    float out_f = (float)cur;
    memset(C->xmm[0], 0, 16u);
    memcpy(C->xmm[0], &out_f, 4u);
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

static inline int se64_ctdfix_waterflow_timer64(SeCpu *C) {
    return se64_ctdfix_waterflow_timer_at64(C, SE64_CTDFIX_DELTA_WORLD_VA,
                                            &se64_ctdfix_waterflow_accum64,
                                            &se64_ctdfix_waterflow_mu64);
}

#ifdef __cplusplus
}
#endif
#endif
