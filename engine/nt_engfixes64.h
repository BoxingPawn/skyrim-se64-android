/* Opt-in provably-exact native hot-function kernels for pinned GOG SkyrimSE.exe 1.6.1179.0.
 * Zero private game bytes embedded: generation-time SHA-256 pinning lives in native_tier64.py
 * (--engfixes, default OFF = byte-identical output), and runtime activation requires SE64_ENGFIXES=1
 * (default OFF). Every kernel runs in identity-mapped NT memory (guest VA == host VA), preserves
 * all Win64 callee-saved GPRs and all XMM registers, and returns:
 *   >= 0  : handled (SE_OK or SeError; C->r[0], C->r[4] and C->rip match the original `ret`),
 *   -1    : decline with ZERO guest memory or SeCpu modification -> caller runs verbatim nt_<addr>_orig.
 *
 * Kernels (selected from real Odin 3 profiles: o18-nt-functions.txt + busyprof/):
 *   1. 0x140cfaea0 (JobQueue::FindBestJob, AE ID 69396): 1.02-1.79% all-CPU across 6 JobThreads.
 *   2. 0x1402ff1a0 (NiTransform::Multiply, AE ID 20324): 1.46% main thread (O18 #1), 0.70-0.91% all-CPU.
 *   3. 0x1401dffd0 (TESForm::LookupByID, AE ID 14617, Engine Fixes FormCaching target + BGSDistantTreeBlock
 *      0x140504130 callee): 0.38-0.57% all-CPU; lock-fast uncontended read-lock + inline IEEE CRC32.
 *   4. 0x140e2ac80 (BSCullingProcess::TestBaseVisibility3): 0.16-0.61% all-CPU; 6-plane frustum sphere test.
 *   5. 0x1414abfb0 (NiTransform -> Camera-Relative Shader 4x4 Matrix): 0.13-0.40% all-CPU, 0.55% main (O18).
 *   6. 0x140e0b530 (BSMultiBoundAABB::Func41): 0.29-0.36% all-CPU, 0.25% main (O18); 8-corner AABB frustum test.
 *   7. 0x140bc4aa0 (hkaPose Bone Quat -> NiTransform Skeleton Sync): 0.33-0.42% all-CPU in actor/combat profiles.
 *   8. 0x140d39ef0 (NiBound::Update): 0.19-0.38% all-CPU, 0.10% main (O18); bounding sphere transform.
 *   9. 0x140d41930 (NiCullingProcess::Process): 1.57-1.62% all-CPU (ring1/2), 1.18% main (O18); 6-plane sphere cull + OnVisible dispatch.
 *  10. 0x140bd67d0 (hkaSkeletonUtils::transformLocalPoseToModelPose): 0.20-0.32% all-CPU (base/flames); exact IEEE-754 SIMD skeleton FK.
 *  11. 0x14147c1b0 (BSFadeNode::UpdateFadeDist): 0.18-0.30% all-CPU (ring1/2); distance + sqrtss + fade alpha.
 *  12. 0x140d3bc70 (NiBound::Merge): 0.06-0.19% all-CPU across all 4 profiles; bounding sphere merge.
 *  13. 0x14147cb10 (BSRenderPass list pop/push + 0x1414e9f10): 0.09-0.26% all-CPU across all 5 profiles.
 *  14. 0x140a99d10 (hkCrcStreamWriter::vfunc_4): 0.08-0.27% all-CPU (ring1/2); table-driven IEEE CRC-32 replacing bit-by-bit loop.
 *  15. 0x140c3ab20 (hkaSplineCompressedAnimation 40-bit quat unpack): 0.05-0.17% all-CPU (base/flames); actor spline quat decompress.
 */
#ifndef SE64_NT_ENGFIXES64_H
#define SE64_NT_ENGFIXES64_H
#pragma STDC FP_CONTRACT OFF
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
#include "runtime.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Runtime toggle: cached from SE64_ENGFIXES ("1" = on, anything else / unset = off).
 * Weak global state so every NT unit in libse64native.so shares one cache cell. */
__attribute__((weak)) int se64_engfixes_state64 = -1;

static inline int se64_engfixes_on64(void) {
    int v = __atomic_load_n(&se64_engfixes_state64, __ATOMIC_ACQUIRE);
    if (__builtin_expect(v < 0, 0)) {
        const char *e = getenv("SE64_ENGFIXES");
        v = (e && e[0] == '1' && !e[1]) ? 1 : 0;
        __atomic_store_n(&se64_engfixes_state64, v, __ATOMIC_RELEASE);
    }
    return v;
}

/* Explicit override for HOST A/B differential contracts (-1 resets to re-read env). */
static inline void se64_ef_fence_rel(void) {
#if defined(__aarch64__)
    __asm__ __volatile__("dmb ishst" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
}

static inline void se64_engfixes_set64(int mode) {
    __atomic_store_n(&se64_engfixes_state64, mode < 0 ? -1 : (mode ? 1 : 0), __ATOMIC_RELEASE);
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 1: 0x140cfaea0 (BSJobs job-queue best-slot scan, AE ID 69396)
 * Exact semantics of the 93-byte leaf loop:
 *   r11 = *(uint64_t *)(rcx + 0xa58);
 *   best = 0;
 *   for (i = 0; i < 256; ++i) {
 *       slot = r11 + (i << 5);
 *       if (slot == 0) break;
 *       job = *(uint64_t *)slot;
 *       if (!job) continue;
 *       if (*(uint64_t *)(job + 0x60) != *(uint64_t *)(rdx + 0x60)) continue;
 *       prio = *(int32_t *)(slot + 0x10);
 *       if (prio > *(int32_t *)(rdx + 0xa0)) continue;
 *       if (!best || prio > *(int32_t *)(best + 0x10)) best = slot;
 *   }
 *   return best;
 * Lazy-loads [rdx+0x60]/[rdx+0xa0] only on the first non-null job slot (preserving exact fault
 * semantics when the queue is empty and rdx is not dereferenced). One acquire fence replaces 256+
 * per-slot LDAPR acquire loads in lifted TSO code.
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_ef_job_find_best64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint64_t rcx = C->r[1], rdx = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!rcx || !rsp, 0)) return -1;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint64_t r11 = 0;
    memcpy(&r11, (const void *)(uintptr_t)(rcx + 0xa58u), 8);
    uint64_t best = 0;
    int32_t best_prio = 0;
    int have_rdx = 0;
    uint64_t want_ctx = 0;
    int32_t max_prio = 0;
    for (uint64_t i = 0; i < 256u; ++i) {
        uint64_t slot = r11 + (i << 5);
        if (__builtin_expect(!slot, 0)) break;
        uint64_t job = 0;
        memcpy(&job, (const void *)(uintptr_t)slot, 8);
        if (!job) continue;
        if (!have_rdx) {
            if (__builtin_expect(!rdx, 0)) return -1;
            memcpy(&want_ctx, (const void *)(uintptr_t)(rdx + 0x60u), 8);
            memcpy(&max_prio, (const void *)(uintptr_t)(rdx + 0xa0u), 4);
            have_rdx = 1;
        }
        uint64_t job_ctx = 0;
        memcpy(&job_ctx, (const void *)(uintptr_t)(job + 0x60u), 8);
        if (job_ctx != want_ctx) continue;
        int32_t prio = 0;
        memcpy(&prio, (const void *)(uintptr_t)(slot + 0x10u), 4);
        if (prio > max_prio) continue;
        if (!best || prio > best_prio) {
            best = slot;
            best_prio = prio;
        }
    }
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[0] = best;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 2: 0x1402ff1a0 (NiTransform::Multiply, AE ID 20324)
 * Exact IEEE-754 single-precision transform composition with identical operation order (zero FMA
 * contraction). Declines (-1 -> verbatim _orig fallback) on:
 *   - non-default MXCSR mode ((mxcsr & 0xFFC0) != 0x1F80: non-RN, DAZ/FTZ, unmasked traps),
 *   - NULL pointers or any byte overlap between out[0..52) and lhs[0..52)/rhs[0..52),
 *   - any NaN output (preserving exact x86-64 QNaN payload/sign propagation via _orig).
 * ---------------------------------------------------------------------------------------------- */
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
static inline float se64_ef_fmul32(float x, float y) { return x * y; }
static inline float se64_ef_fadd32(float x, float y) { return x + y; }
static inline float se64_ef_fsub32(float x, float y) { return x - y; }
static inline float se64_ef_fdiv32(float x, float y) { return x / y; }
static inline float se64_ef_fsqrt32(float x) { return __builtin_sqrtf(x); }

static inline float se64_ef_negbits32(float x) {
    uint32_t u = 0;
    memcpy(&u, &x, 4);
    u ^= UINT32_C(0x80000000);
    memcpy(&x, &u, 4);
    return x;
}

static inline float se64_ef_u32_to_f32(uint32_t u) {
    float x = 0.0f;
    memcpy(&x, &u, 4);
    return x;
}

static inline int se64_ef_overlap_rng64(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) {
    if (!alen || !blen) return 0;
    if (a > UINT64_MAX - alen || b > UINT64_MAX - blen) return 1;
    return (a < b + blen && b < a + alen);
}

static inline int se64_ef_overlap52(uint64_t a, uint64_t b) {
    return (a < b + 52u && b < a + 52u);
}

static inline int se64_ef_nitransform_mul64(SeCpu *C) {
    if (__builtin_expect(!C || C->error || (C->mxcsr & 0xFFC0u) != 0x1F80u, 0)) return -1;
    uint64_t a_va = C->r[1], out_va = C->r[2], b_va = C->r[8], rsp = C->r[4];
    if (__builtin_expect(!a_va || !out_va || !b_va || !rsp, 0)) return -1;
    if (__builtin_expect(a_va > UINT64_MAX - 52u || out_va > UINT64_MAX - 52u || b_va > UINT64_MAX - 52u, 0))
        return -1;
    if (__builtin_expect(se64_ef_overlap52(out_va, a_va) || se64_ef_overlap52(out_va, b_va), 0))
        return -1;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    float a[13], b[13], o[13];
    memcpy(a, (const void *)(uintptr_t)a_va, sizeof a);
    memcpy(b, (const void *)(uintptr_t)b_va, sizeof b);
    /* Exact parenthesization from GOG 1.6.1179.0 0x1402ff1a0..0x1402ff4b8:
     * indices: 0..8 = 3x3 row-major matrix, 9..11 = tx,ty,tz (0x24..0x2c), 12 = scale (0x30). */
    o[12] = se64_ef_fmul32(b[12], a[12]);
    o[0]  = se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(a[0], b[0]), se64_ef_fmul32(a[1], b[3])), se64_ef_fmul32(a[2], b[6]));
    o[1]  = se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(a[0], b[1]), se64_ef_fmul32(a[1], b[4])), se64_ef_fmul32(a[2], b[7]));
    o[2]  = se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(a[0], b[2]), se64_ef_fmul32(a[1], b[5])), se64_ef_fmul32(a[2], b[8]));
    o[3]  = se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(b[0], a[3]), se64_ef_fmul32(a[4], b[3])), se64_ef_fmul32(b[6], a[5]));
    o[4]  = se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(a[4], b[4]), se64_ef_fmul32(b[1], a[3])), se64_ef_fmul32(b[7], a[5]));
    o[5]  = se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(a[4], b[5]), se64_ef_fmul32(b[2], a[3])), se64_ef_fmul32(b[8], a[5]));
    o[6]  = se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(b[3], a[7]), se64_ef_fmul32(b[0], a[6])), se64_ef_fmul32(b[6], a[8]));
    o[7]  = se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(b[1], a[6]), se64_ef_fmul32(b[4], a[7])), se64_ef_fmul32(b[7], a[8]));
    o[8]  = se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(b[2], a[6]), se64_ef_fmul32(b[5], a[7])), se64_ef_fmul32(b[8], a[8]));
    o[9]  = se64_ef_fadd32(se64_ef_fmul32(se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(b[10], a[1]), se64_ef_fmul32(b[9], a[0])), se64_ef_fmul32(b[11], a[2])), a[12]), a[9]);
    o[10] = se64_ef_fadd32(se64_ef_fmul32(se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(b[9], a[3]), se64_ef_fmul32(b[10], a[4])), se64_ef_fmul32(b[11], a[5])), a[12]), a[10]);
    o[11] = se64_ef_fadd32(se64_ef_fmul32(se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(b[9], a[6]), se64_ef_fmul32(b[10], a[7])), se64_ef_fmul32(b[11], a[8])), a[12]), a[11]);
    /* Decline on any NaN output before touching destination memory. */
    int any_nan = 0;
    for (unsigned i = 0; i < 13u; ++i) any_nan |= !(o[i] == o[i]);
    if (__builtin_expect(any_nan, 0)) return -1;
    memcpy((void *)(uintptr_t)out_va, o, sizeof o);
    se64_ef_fence_rel();
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[0] = out_va;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 3: 0x1401dffd0 (TESForm::LookupByID, AE ID 14617, Engine Fixes FormCaching target)
 * Fast uncontended read-lock + inline IEEE 0xEDB88320 CRC32 (seed 0, no final XOR) + BSTHashMap
 * lookup. Declines (-1 -> verbatim _orig fallback) whenever a writer holds or contends the
 * BSReadWriteLock (writer_tid != 0 or bits >= 0x0FFFFFFE), or on degenerate/corrupt bucket state.
 * ---------------------------------------------------------------------------------------------- */
static inline const uint32_t *se64_ef_crc32_tbl64(void) {
    /* Standard IEEE 802.3 CRC-32 polynomial 0xEDB88320, initial CRC 0, no final inversion. */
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
    return tbl;
}

static inline uint32_t se64_ef_crc32_u32_64(uint32_t v) {
    const uint32_t *tbl = se64_ef_crc32_tbl64();
    uint32_t c = tbl[v & 0xffu];
    c = tbl[(c ^ ((v >> 8) & 0xffu)) & 0xffu] ^ (c >> 8);
    c = tbl[(c ^ ((v >> 16) & 0xffu)) & 0xffu] ^ (c >> 8);
    c = tbl[(c ^ ((v >> 24) & 0xffu)) & 0xffu] ^ (c >> 8);
    return c;
}

#define SE64_EF_FORMMAP_LOCK_VA UINT64_C(0x1420fd418)
#define SE64_EF_FORMMAP_PTR_VA  UINT64_C(0x1420fcf88)

static inline int se64_ef_lookup_form_by_id_at64(SeCpu *C, uint64_t lock_va, uint64_t map_ptr_va) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint64_t rsp = C->r[4];
    if (__builtin_expect(!rsp || !lock_va || !map_ptr_va, 0)) return -1;
    uint32_t *writer_tid_p = (uint32_t *)(uintptr_t)lock_va;
    uint32_t *bits_p = (uint32_t *)(uintptr_t)(lock_va + 4u);
    /* Fast uncontended read-lock acquire (matching BSReadWriteLock::LockForRead 0x140ccab80):
     * Succeeds ONLY when no writer owns the lock (writer_tid == 0, upper 4 bits of bits == 0,
     * reader count < 0x0FFFFFFE). Any writer/contention declines immediately to _orig. */
    int locked = 0;
    for (unsigned tries = 0; tries < 2u; ++tries) {
        if (__atomic_load_n(writer_tid_p, __ATOMIC_ACQUIRE) != 0u) return -1;
        uint32_t old = __atomic_load_n(bits_p, __ATOMIC_ACQUIRE);
        if ((old & UINT32_C(0xF0000000)) != 0u || old >= UINT32_C(0x0FFFFFFE)) return -1;
        if (__atomic_compare_exchange_n(bits_p, &old, old + 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            locked = 1;
            break;
        }
    }
    if (!locked) return -1;

    uint32_t form_id = (uint32_t)C->r[1];
    uint64_t map = 0;
    memcpy(&map, (const void *)(uintptr_t)map_ptr_va, 8);
    uint64_t result = 0;
    int decline = 0;
    if (map) {
        uint64_t buckets = 0;
        memcpy(&buckets, (const void *)(uintptr_t)(map + 0x28u), 8);
        if (buckets) {
            uint32_t cap = 0;
            memcpy(&cap, (const void *)(uintptr_t)(map + 0x0cu), 4);
            if (__builtin_expect(!cap, 0)) {
                decline = 1;
            } else {
                uint64_t sentinel = 0;
                memcpy(&sentinel, (const void *)(uintptr_t)(map + 0x18u), 8);
                uint32_t h = se64_ef_crc32_u32_64(form_id);
                uint64_t idx = (uint64_t)(h & (cap - 1u));
                uint64_t cur = buckets + idx * 24u;
                uint64_t next = 0;
                memcpy(&next, (const void *)(uintptr_t)(cur + 0x10u), 8);
                if (next != 0u) {
                    uint32_t steps = 0;
                    for (;;) {
                        uint32_t key = 0;
                        memcpy(&key, (const void *)(uintptr_t)cur, 4);
                        if (key == form_id) {
                            memcpy(&result, (const void *)(uintptr_t)(cur + 0x08u), 8);
                            break;
                        }
                        if (next == sentinel) break;
                        if (__builtin_expect(!next || ++steps >= cap, 0)) {
                            decline = 1;
                            break;
                        }
                        cur = next;
                        memcpy(&next, (const void *)(uintptr_t)(cur + 0x10u), 8);
                    }
                }
            }
        }
    }
    /* Exact match to BSReadWriteLock::UnlockForRead (0x140ccae40: lock dec [rcx+4]). */
    __atomic_fetch_sub(bits_p, 1u, __ATOMIC_RELEASE);
    if (__builtin_expect(decline, 0)) return -1;
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[0] = result;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

static inline int se64_ef_lookup_form_by_id64(SeCpu *C) {
    return se64_ef_lookup_form_by_id_at64(C, SE64_EF_FORMMAP_LOCK_VA, SE64_EF_FORMMAP_PTR_VA);
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 4: 0x140e2ac80 (BSCullingProcess::TestBaseVisibility3)
 * Exact 6-plane frustum sphere visibility test matching GOG 1.6.1179.0 0x140e2ac80..0x140e2ad45.
 *   rcx: frustum planes[6] at +0x3c..+0x9b (4 floats each: nx, ny, nz, dist),
 *        active plane mask uint32_t at +0x9c, update_planes uint8_t at +0x120.
 *   rdx: NiBound {cx, cy, cz, radius} at +0x0..+0xf (lazy-loaded only when a plane bit is active).
 * Declines (-1 -> verbatim _orig fallback) on non-default MXCSR, NULL rcx/rsp, address wrap,
 * NULL rdx when any plane bit in 0..5 is active, or byte overlap between [rcx+0x9c, +4) and
 * rdx[0..16) / planes[0..96) / [rcx+0x120, +1).
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_ef_frustum_sphere_vis64(SeCpu *C) {
    if (__builtin_expect(!C || C->error || (C->mxcsr & 0xFFC0u) != 0x1F80u, 0)) return -1;
    uint64_t rcx = C->r[1], rdx = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!rcx || !rsp || rcx > UINT64_MAX - 0x124u, 0)) return -1;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint32_t mask = 0;
    memcpy(&mask, (const void *)(uintptr_t)(rcx + 0x9cu), 4);
    uint8_t visible = 1u;
    if ((mask & 0x3fu) != 0u) {
        if (__builtin_expect(!rdx || rdx > UINT64_MAX - 16u, 0)) return -1;
        if (__builtin_expect(se64_ef_overlap_rng64(rcx + 0x9cu, 4u, rdx, 16u), 0)) return -1;
        float b[4];
        memcpy(b, (const void *)(uintptr_t)rdx, sizeof b);
        float neg_r = se64_ef_negbits32(b[3]);
        uint8_t upd = 0;
        memcpy(&upd, (const void *)(uintptr_t)(rcx + 0x120u), 1);
        int wrote_mask = 0;
        for (uint32_t i = 0; i < 6u; ++i) {
            uint32_t bit = UINT32_C(1) << i;
            if ((mask & bit) == 0u) continue;
            float p[4];
            memcpy(p, (const void *)(uintptr_t)(rcx + 0x3cu + (uint64_t)i * 16u), sizeof p);
            float t0 = se64_ef_fmul32(p[0], b[0]);
            float t1 = se64_ef_fmul32(b[2], p[2]);
            float t2 = se64_ef_fmul32(p[1], b[1]);
            float d  = se64_ef_fsub32(se64_ef_fadd32(se64_ef_fadd32(t2, t0), t1), p[3]);
            /* comiss d, -r; ja L_not_culled -> !(d > -r) includes NaN identically */
            if (!(d > neg_r)) {
                visible = 0u;
                break;
            }
            /* comiss d, r; setae cl -> ordered d >= r */
            if (d >= b[3] && upd != 0u) {
                mask &= ~bit;
                memcpy((void *)(uintptr_t)(rcx + 0x9cu), &mask, 4);
                wrote_mask = 1;
            }
        }
        if (wrote_mask) se64_ef_fence_rel();
    }
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[0] = (uint64_t)visible;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 5: 0x1414abfb0 (NiTransform -> Camera-Relative Shader World 4x4 Matrix)
 * Exact 190-byte straight-line leaf matching GOG 1.6.1179.0 0x1414abfb0..0x1414ac06d.
 *   rcx: float out[16] (64B transposed scaled 3x3 + camera-relative translation + w={0,0,0,1})
 *   rdx: const float in[13] (52B NiTransform: row-major 3x3 [0..8], tx/ty/tz [9..11], scale [12])
 *   eye_va: 0x14202becc (3 floats: camera eye x,y,z)
 * Declines (-1 -> verbatim _orig fallback) on non-default MXCSR, NULL/wrap pointers, overlap
 * between out[0..64) and in[0..52) or eye[0..12), or any NaN output before touching out.
 * ---------------------------------------------------------------------------------------------- */
#define SE64_EF_CAMERA_EYE_VA UINT64_C(0x14202becc)

static inline int se64_ef_xform_to_shader_mat4_at64(SeCpu *C, uint64_t eye_va) {
    if (__builtin_expect(!C || C->error || (C->mxcsr & 0xFFC0u) != 0x1F80u, 0)) return -1;
    uint64_t out_va = C->r[1], in_va = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!out_va || !in_va || !eye_va || !rsp, 0)) return -1;
    if (__builtin_expect(out_va > UINT64_MAX - 64u || in_va > UINT64_MAX - 52u || eye_va > UINT64_MAX - 12u, 0))
        return -1;
    if (__builtin_expect(se64_ef_overlap_rng64(out_va, 64u, in_va, 52u) ||
                         se64_ef_overlap_rng64(out_va, 64u, eye_va, 12u), 0))
        return -1;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    float in[13], eye[3], o[16];
    memcpy(in, (const void *)(uintptr_t)in_va, sizeof in);
    memcpy(eye, (const void *)(uintptr_t)eye_va, sizeof eye);
    float s = in[12];
    o[0]  = se64_ef_fmul32(s, in[0]);
    o[1]  = se64_ef_fmul32(s, in[3]);
    o[2]  = se64_ef_fmul32(s, in[6]);
    o[3]  = 0.0f;
    o[4]  = se64_ef_fmul32(s, in[1]);
    o[5]  = se64_ef_fmul32(s, in[4]);
    o[6]  = se64_ef_fmul32(s, in[7]);
    o[7]  = 0.0f;
    o[8]  = se64_ef_fmul32(s, in[2]);
    o[9]  = se64_ef_fmul32(s, in[5]);
    o[10] = se64_ef_fmul32(s, in[8]);
    o[11] = 0.0f;
    o[12] = se64_ef_fsub32(in[9],  eye[0]);
    o[13] = se64_ef_fsub32(in[10], eye[1]);
    o[14] = se64_ef_fsub32(in[11], eye[2]);
    o[15] = 1.0f;
    int any_nan = 0;
    for (unsigned i = 0; i < 16u; ++i) any_nan |= !(o[i] == o[i]);
    if (__builtin_expect(any_nan, 0)) return -1;
    memcpy((void *)(uintptr_t)out_va, o, sizeof o);
    se64_ef_fence_rel();
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[0] = 0u;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

static inline int se64_ef_xform_to_shader_mat4_64(SeCpu *C) {
    return se64_ef_xform_to_shader_mat4_at64(C, SE64_EF_CAMERA_EYE_VA);
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 6: 0x140e0b530 (BSMultiBoundAABB::Func41 — 8-corner AABB vs 6-plane frustum test)
 * Exact 394-byte pure read-only leaf matching GOG 1.6.1179.0 0x140e0b530..0x140e0b6b9.
 *   rcx: BSMultiBoundAABB (center cx,cy,cz at +0x1c..+0x24; half-extents ex,ey,ez at +0x2c..+0x34)
 *   rdx: frustum planes[6] at +0x00..+0x5f (nx, ny, nz, dist), active mask uint32_t at +0x60.
 * Returns bool (0 or 1) in rax. Lazy-loads rcx only when mask != 0. Declines on non-default
 * MXCSR, NULL/wrap pointers, or NaN box center/extent/corner coordinates.
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_ef_aabb_frustum_vis64(SeCpu *C) {
    if (__builtin_expect(!C || C->error || (C->mxcsr & 0xFFC0u) != 0x1F80u, 0)) return -1;
    uint64_t rcx = C->r[1], rdx = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!rdx || !rsp || rdx > UINT64_MAX - 0x64u, 0)) return -1;
#if defined(__aarch64__)
    __asm__ __volatile__("dmb ishld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#endif
    uint32_t mask = 0;
    memcpy(&mask, (const void *)(uintptr_t)(rdx + 0x60u), 4);
    uint8_t visible = 1u;
    if (mask != 0u) {
        if (__builtin_expect(!rcx || rcx > UINT64_MAX - 0x38u, 0)) return -1;
        float ctr[3], ext[3];
        memcpy(ctr, (const void *)(uintptr_t)(rcx + 0x1cu), sizeof ctr);
        memcpy(ext, (const void *)(uintptr_t)(rcx + 0x2cu), sizeof ext);
        float x_hi = se64_ef_fadd32(ctr[0], ext[0]);
        float x_lo = se64_ef_fsub32(ctr[0], ext[0]);
        float y_hi = se64_ef_fadd32(ctr[1], ext[1]);
        float y_lo = se64_ef_fsub32(ctr[1], ext[1]);
        float z_hi = se64_ef_fadd32(ctr[2], ext[2]);
        float z_lo = se64_ef_fsub32(ctr[2], ext[2]);
        if (__builtin_expect(!(ctr[0] == ctr[0]) || !(ctr[1] == ctr[1]) || !(ctr[2] == ctr[2]) ||
                             !(ext[0] == ext[0]) || !(ext[1] == ext[1]) || !(ext[2] == ext[2]) ||
                             !(x_hi == x_hi) || !(x_lo == x_lo) || !(y_hi == y_hi) ||
                             !(y_lo == y_lo) || !(z_hi == z_hi) || !(z_lo == z_lo), 0))
            return -1;
        const int skip_even = (ext[2] == 0.0f);
        const int monotone_box = (ext[0] >= 0.0f && ext[1] >= 0.0f && ext[2] >= 0.0f);
#if defined(__aarch64__) && defined(__ARM_NEON)
        const uint32_t am = mask & 0x3fu;
        if (__builtin_expect(monotone_box && am != 0u, 1)) {
            const float *const pf = (const float *)(uintptr_t)rdx;
            const float32x4x4_t p03 = vld4q_f32(pf);
            const float32x2x4_t p45 = vld4_f32(pf + 16);
            const float32x4_t z03 = vdupq_n_f32(0.0f);
            const float32x2_t z45 = vdup_n_f32(0.0f);
            const float32x4_t vx03 = vbslq_f32(vcgeq_f32(p03.val[0], z03), vdupq_n_f32(x_hi), vdupq_n_f32(x_lo));
            const float32x4_t vy03 = vbslq_f32(vcgeq_f32(p03.val[1], z03), vdupq_n_f32(y_hi), vdupq_n_f32(y_lo));
            const float32x4_t vz03 = skip_even ? vdupq_n_f32(z_lo)
                : vbslq_f32(vcgeq_f32(p03.val[2], z03), vdupq_n_f32(z_hi), vdupq_n_f32(z_lo));
            const float32x4_t d03 = vsubq_f32(
                vaddq_f32(
                    vaddq_f32(vmulq_f32(p03.val[0], vx03), vmulq_f32(p03.val[1], vy03)),
                    vmulq_f32(vz03, p03.val[2])),
                p03.val[3]);
            const float32x2_t vx45 = vbsl_f32(vcge_f32(p45.val[0], z45), vdup_n_f32(x_hi), vdup_n_f32(x_lo));
            const float32x2_t vy45 = vbsl_f32(vcge_f32(p45.val[1], z45), vdup_n_f32(y_hi), vdup_n_f32(y_lo));
            const float32x2_t vz45 = skip_even ? vdup_n_f32(z_lo)
                : vbsl_f32(vcge_f32(p45.val[2], z45), vdup_n_f32(z_hi), vdup_n_f32(z_lo));
            const float32x2_t d45 = vsub_f32(
                vadd_f32(
                    vadd_f32(vmul_f32(p45.val[0], vx45), vmul_f32(p45.val[1], vy45)),
                    vmul_f32(vz45, p45.val[2])),
                p45.val[3]);
            const uint32x4_t ok03 = vandq_u32(
                vandq_u32(vceqq_f32(p03.val[0], p03.val[0]), vceqq_f32(p03.val[1], p03.val[1])),
                vandq_u32(vandq_u32(vceqq_f32(p03.val[2], p03.val[2]), vceqq_f32(p03.val[3], p03.val[3])),
                          vceqq_f32(d03, d03)));
            const uint32x2_t ok45 = vand_u32(
                vand_u32(vceq_f32(p45.val[0], p45.val[0]), vceq_f32(p45.val[1], p45.val[1])),
                vand_u32(vand_u32(vceq_f32(p45.val[2], p45.val[2]), vceq_f32(p45.val[3], p45.val[3])),
                         vceq_f32(d45, d45)));
            const uint32x4_t b03 = { 1u, 2u, 4u, 8u };
            const uint32x2_t b45 = { 16u, 32u };
            const uint32_t valid6 = vaddvq_u32(vandq_u32(ok03, b03)) |
                                    vaddv_u32(vand_u32(ok45, b45));
            if (__builtin_expect((am & ~valid6) == 0u, 1)) {
                const uint32_t ge0_6 = vaddvq_u32(vandq_u32(vcgeq_f32(d03, z03), b03)) |
                                       vaddv_u32(vand_u32(vcge_f32(d45, z45), b45));
                visible = ((am & ~ge0_6) == 0u) ? 1u : 0u;
                goto ef_aabb_done;
            }
        }
#endif
        for (uint32_t p = 0; p < 6u; ++p) {
            if ((mask & (UINT32_C(1) << p)) == 0u) continue;
            float pl[4];
            memcpy(pl, (const void *)(uintptr_t)(rdx + (uint64_t)p * 16u), sizeof pl);
            int pass = 0;
            if (__builtin_expect(monotone_box && pl[0] == pl[0] && pl[1] == pl[1] && pl[2] == pl[2] && pl[3] == pl[3], 1)) {
                /* IEEE-754 RN monotone P-vertex test: bit-exact iff d is non-NaN; fallback to 8 corners on NaN. */
                const float vx = (pl[0] >= 0.0f) ? x_hi : x_lo;
                const float vy = (pl[1] >= 0.0f) ? y_hi : y_lo;
                const float vz = skip_even ? z_lo : ((pl[2] >= 0.0f) ? z_hi : z_lo);
                const float d = se64_ef_fsub32(
                    se64_ef_fadd32(
                        se64_ef_fadd32(se64_ef_fmul32(pl[0], vx), se64_ef_fmul32(pl[1], vy)),
                        se64_ef_fmul32(vz, pl[2])),
                    pl[3]);
                if (d >= 0.0f) {
                    pass = 1;
                } else if (__builtin_expect(d < 0.0f, 1)) {
                    pass = 0;
                } else {
                    for (unsigned k = 0; k < 8u; ++k) {
                        if (skip_even && !(k & 1u)) continue;
                        const float kx = (k & 4u) ? x_lo : x_hi;
                        const float ky = (k & 2u) ? y_lo : y_hi;
                        const float kz = (k & 1u) ? z_lo : z_hi;
                        const float kd = se64_ef_fsub32(
                            se64_ef_fadd32(
                                se64_ef_fadd32(se64_ef_fmul32(pl[0], kx), se64_ef_fmul32(pl[1], ky)),
                                se64_ef_fmul32(kz, pl[2])),
                            pl[3]);
                        if (kd >= 0.0f) { pass = 1; break; }
                    }
                }
            } else {
                for (unsigned k = 0; k < 8u; ++k) {
                    if (skip_even && !(k & 1u)) continue;
                    const float vx = (k & 4u) ? x_lo : x_hi;
                    const float vy = (k & 2u) ? y_lo : y_hi;
                    const float vz = (k & 1u) ? z_lo : z_hi;
                    const float d = se64_ef_fsub32(
                        se64_ef_fadd32(
                            se64_ef_fadd32(se64_ef_fmul32(pl[0], vx), se64_ef_fmul32(pl[1], vy)),
                            se64_ef_fmul32(vz, pl[2])),
                        pl[3]);
                    /* comiss d, 0.0f; jae next_plane -> ordered d >= 0.0f (NaN is false) */
                    if (d >= 0.0f) {
                        pass = 1;
                        break;
                    }
                }
            }
            if (!pass) {
                visible = 0u;
                break;
            }
        }
    }
#if defined(__aarch64__) && defined(__ARM_NEON)
ef_aabb_done:;
#endif
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[0] = (uint64_t)visible;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 7: 0x140bc4aa0 (hkaPose Bone Quaternion -> NiTransform Skeleton Sync)
 * Exact 599-byte actor skeleton loop matching GOG 1.6.1179.0 0x140bc4aa0..0x140bc4cf6.
 *   rcx: const hkQsTransform pose[n] (stride 0x30: tx,ty,tz at +0x0..+0xb; qx,qy,qz,qw at +0x10..+0x1f)
 *   rdx: const BoneMap { uint64_t entries_va; uint64_t pad; int32_t count; }
 *        entry[i] (stride 16): { uint64_t node_va; int32_t idx; uint32_t pad; }
 *   r8d: int32_t max_bones (clamped to [0..map->count] when <0 or >map->count)
 * Computes all bone transforms in Pass 1 before writing any destination in Pass 2 so any NaN,
 * NULL/corrupt pointer, n > 256, or destination/source aliasing declines cleanly with ZERO
 * guest memory mutation.
 * ---------------------------------------------------------------------------------------------- */
enum { SE64_EF_BONE_SYNC_MAX = 256 };

static inline int se64_ef_bone_quat_sync64(SeCpu *C) {
    if (__builtin_expect(!C || C->error || (C->mxcsr & 0xFFC0u) != 0x1F80u, 0)) return -1;
    uint64_t pose_va = C->r[1], map_va = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!map_va || !rsp || map_va > UINT64_MAX - 0x18u, 0)) return -1;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    int32_t arr_len = 0;
    memcpy(&arr_len, (const void *)(uintptr_t)(map_va + 0x10u), 4);
    int32_t n = (int32_t)(uint32_t)C->r[8];
    if (n < 0 || n > arr_len) n = arr_len;
    if (n <= 0) {
        uint64_t ra = 0;
        memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
        C->r[0] = (uint64_t)(uint32_t)n;
        C->r[4] = rsp + 8u;
        C->rip = ra;
        return SE_OK;
    }
    if (__builtin_expect(n > SE64_EF_BONE_SYNC_MAX || !pose_va, 0)) return -1;
    uint64_t pose_bytes = (uint64_t)(uint32_t)n * 48u;
    uint64_t arr_bytes  = (uint64_t)(uint32_t)n * 16u;
    if (__builtin_expect(pose_va > UINT64_MAX - pose_bytes, 0)) return -1;
    uint64_t arr_va = 0;
    memcpy(&arr_va, (const void *)(uintptr_t)map_va, 8);
    if (__builtin_expect(!arr_va || arr_va > UINT64_MAX - arr_bytes, 0)) return -1;

    uint64_t dst_vas[SE64_EF_BONE_SYNC_MAX];
    uint32_t out_u32[SE64_EF_BONE_SYNC_MAX][12];
    for (int32_t i = 0; i < n; ++i) {
        uint64_t ent_ptr = arr_va + (uint64_t)(uint32_t)i * 16u;
        uint64_t node = 0;
        memcpy(&node, (const void *)(uintptr_t)ent_ptr, 8);
        if (!node) {
            dst_vas[i] = 0u;
            continue;
        }
        int32_t idx = 0;
        memcpy(&idx, (const void *)(uintptr_t)(ent_ptr + 8u), 4);
        uint64_t dst = 0;
        uint64_t tbl_field_va = 0, sub_field_va = 0;
        if (idx < 0) {
            if (__builtin_expect(node > UINT64_MAX - 0x78u, 0)) return -1;
            dst = node + 0x48u;
        } else {
            if (__builtin_expect(node > UINT64_MAX - 0x138u, 0)) return -1;
            tbl_field_va = node + 0x130u;
            uint64_t tbl = 0;
            memcpy(&tbl, (const void *)(uintptr_t)tbl_field_va, 8);
            uint64_t off = (uint64_t)(int64_t)idx << 7;
            if (__builtin_expect(!tbl || tbl > UINT64_MAX - off, 0)) return -1;
            uint64_t slot = tbl + off;
            if (__builtin_expect(slot > UINT64_MAX - 0x78u, 0)) return -1;
            sub_field_va = slot + 0x70u;
            uint64_t sub = 0;
            memcpy(&sub, (const void *)(uintptr_t)sub_field_va, 8);
            if (sub) {
                if (__builtin_expect(sub > UINT64_MAX - 0x78u, 0)) return -1;
                dst = sub + 0x48u;
            } else {
                dst = slot;
            }
        }
        if (__builtin_expect(!dst || dst > UINT64_MAX - 48u, 0)) return -1;
        if (__builtin_expect(se64_ef_overlap_rng64(dst, 48u, pose_va, pose_bytes) ||
                             se64_ef_overlap_rng64(dst, 48u, map_va, 0x18u) ||
                             se64_ef_overlap_rng64(dst, 48u, arr_va, arr_bytes) ||
                             (tbl_field_va && se64_ef_overlap_rng64(dst, 48u, tbl_field_va, 8u)) ||
                             (sub_field_va && se64_ef_overlap_rng64(dst, 48u, sub_field_va, 8u)), 0))
            return -1;

        uint64_t src = pose_va + (uint64_t)(uint32_t)i * 48u;
        float q[4];
        memcpy(q, (const void *)(uintptr_t)(src + 0x10u), sizeof q);
        float qx = q[0], qy = q[1], qz = q[2], qw = q[3];
        /* Exact operation order from GOG 1.6.1179.0 0x140bc4b70..0x140bc4c8a */
        float sq_w  = se64_ef_fmul32(qw, qw);
        float sq_y  = se64_ef_fmul32(qy, qy);
        float sq_x  = se64_ef_fmul32(qx, qx);
        float norm2 = se64_ef_fadd32(sq_x, sq_w);
        float sq_z  = se64_ef_fmul32(qz, qz);
        norm2 = se64_ef_fadd32(norm2, sq_y);
        norm2 = se64_ef_fadd32(norm2, sq_z);
        if (__builtin_expect(!(norm2 >= 0.0f), 0)) return -1;
        float inv_len = se64_ef_fdiv32(1.0f, se64_ef_fsqrt32(norm2));
        float nx = se64_ef_fmul32(inv_len, qx);
        float nw = se64_ef_fmul32(inv_len, qw);
        float ny = se64_ef_fmul32(inv_len, qy);
        float nz = se64_ef_fmul32(inv_len, qz);
        float tx2 = se64_ef_fadd32(nx, nx);
        float ty2 = se64_ef_fadd32(ny, ny);
        float tz2 = se64_ef_fadd32(nz, nz);
        float xx = se64_ef_fmul32(tx2, nx);
        float xw = se64_ef_fmul32(tx2, nw);
        float xy = se64_ef_fmul32(ty2, nx);
        float yw = se64_ef_fmul32(ty2, nw);
        float xz = se64_ef_fmul32(tz2, nx);
        float yy = se64_ef_fmul32(ty2, ny);
        float zw = se64_ef_fmul32(tz2, nw);
        float zz = se64_ef_fmul32(tz2, nz);
        float yz = se64_ef_fmul32(tz2, ny);
        float m[9];
        m[0] = se64_ef_fsub32(1.0f, se64_ef_fadd32(zz, yy));
        m[1] = se64_ef_fsub32(xy, zw);
        m[2] = se64_ef_fadd32(xz, yw);
        m[3] = se64_ef_fadd32(xy, zw);
        m[4] = se64_ef_fsub32(1.0f, se64_ef_fadd32(zz, xx));
        m[5] = se64_ef_fsub32(yz, xw);
        m[6] = se64_ef_fsub32(xz, yw);
        m[7] = se64_ef_fadd32(yz, xw);
        m[8] = se64_ef_fsub32(1.0f, se64_ef_fadd32(yy, xx));
        int any_nan = 0;
        for (unsigned k = 0; k < 9u; ++k) any_nan |= !(m[k] == m[k]);
        if (__builtin_expect(any_nan, 0)) return -1;
        memcpy(&out_u32[i][0], m, sizeof m);
        /* Raw 32-bit translation copy matches movss [src+0..8] -> [dst+0x24..0x2c]. */
        memcpy(&out_u32[i][9], (const void *)(uintptr_t)src, 12);
        dst_vas[i] = dst;
    }
    for (int32_t i = 0; i < n; ++i) {
        if (dst_vas[i]) memcpy((void *)(uintptr_t)dst_vas[i], out_u32[i], 48u);
    }
    se64_ef_fence_rel();
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 8: 0x140d39ef0 (NiBound::Update — transform bounding sphere by NiTransform)
 * Exact 216-byte leaf matching GOG 1.6.1179.0 0x140d39ef0..0x140d39fc7.
 *   rcx: NiBound *out (16B: cx, cy, cz, r)
 *   rdx: const NiBound *in (16B: x, y, z, r) — exact in-place out == in is safe and supported;
 *        partial overlap out != in with overlap(out,16,in,16) declines cleanly to _orig.
 *   r8 : const NiTransform *xf (52B: row-major 3x3 [0..8], tx/ty/tz [9..11], scale [12])
 * Declines (-1 -> verbatim _orig fallback) on non-default MXCSR, NULL/wrap pointers, overlap
 * with xf or partial overlap with in, or any NaN output before touching out.
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_ef_nibound_update64(SeCpu *C) {
    if (__builtin_expect(!C || C->error || (C->mxcsr & 0xFFC0u) != 0x1F80u, 0)) return -1;
    uint64_t out_va = C->r[1], in_va = C->r[2], xf_va = C->r[8], rsp = C->r[4];
    if (__builtin_expect(!out_va || !in_va || !xf_va || !rsp, 0)) return -1;
    if (__builtin_expect(out_va > UINT64_MAX - 16u || in_va > UINT64_MAX - 16u || xf_va > UINT64_MAX - 52u, 0))
        return -1;
    if (__builtin_expect(se64_ef_overlap_rng64(out_va, 16u, xf_va, 52u) ||
                         (out_va != in_va && se64_ef_overlap_rng64(out_va, 16u, in_va, 16u)), 0))
        return -1;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    float in[4], xf[13], o[4];
    memcpy(in, (const void *)(uintptr_t)in_va, sizeof in);
    memcpy(xf, (const void *)(uintptr_t)xf_va, sizeof xf);
    float x = in[0], y = in[1], z = in[2], r = in[3], s = xf[12];
    o[0] = se64_ef_fadd32(se64_ef_fmul32(se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(y, xf[1]), se64_ef_fmul32(x, xf[0])), se64_ef_fmul32(z, xf[2])), s), xf[9]);
    o[1] = se64_ef_fadd32(se64_ef_fmul32(se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(x, xf[3]), se64_ef_fmul32(y, xf[4])), se64_ef_fmul32(z, xf[5])), s), xf[10]);
    o[2] = se64_ef_fadd32(se64_ef_fmul32(se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(x, xf[6]), se64_ef_fmul32(y, xf[7])), se64_ef_fmul32(z, xf[8])), s), xf[11]);
    o[3] = se64_ef_fmul32(r, s);
    int any_nan = 0;
    for (unsigned i = 0; i < 4u; ++i) any_nan |= !(o[i] == o[i]);
    if (__builtin_expect(any_nan, 0)) return -1;
    memcpy((void *)(uintptr_t)out_va, o, sizeof o);
    se64_ef_fence_rel();
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 9: 0x140d41930 (NiCullingProcess::Process — 6-plane frustum cull + OnVisible dispatch)
 * Exact 273-byte function matching GOG 1.6.1179.0 0x140d41930..0x140d41a40.
 *   rcx: NiCullingProcess *cull (planes[6] at +0x3c..+0x9b, active mask uint32_t at +0x9c,
 *        update_obj_flag uint8_t at +0x11d, update_planes uint8_t at +0x120)
 *   rdx: NiAVObject *obj (vtable* at +0x0, worldBound {cx,cy,cz,r} at +0xe4..+0xf0, flags at +0xf4)
 *   r8d: uint32_t alpha_group (forwarded to obj->vtable[+0x1a0](obj, cull, alpha_group))
 * On radius==0 or culled nodes, executes purely in native C with zero stack frame overhead.
 * On visible nodes, builds the exact original 0x28-byte Win64 guest stack frame, commits the
 * narrowed active plane mask, dispatches obj->vtable[+0x1a0] via icall (nt_lookup_fast64/se_call
 * in libse64native.so), updates [obj+0xf4], and restores [cull+0x9c]. Declines (-1, zero mutation)
 * on non-default MXCSR, NULL/wrap pointers, overlap, or NULL vtable/vfn.
 * ---------------------------------------------------------------------------------------------- */
typedef int (*Se64EfIcallFn64)(SeCpu *C, uint64_t target, uint64_t call_pc, uint64_t resume, void *ctx);

static inline int se64_ef_cull_process_with64(SeCpu *C, Se64EfIcallFn64 icall, void *icall_ctx) {
    if (__builtin_expect(!C || C->error || (C->mxcsr & 0xFFC0u) != 0x1F80u, 0)) return -1;
    uint64_t cull_va = C->r[1], obj_va = C->r[2], rsp = C->r[4];
    uint32_t alpha_grp = (uint32_t)C->r[8];
    if (__builtin_expect(!cull_va || !obj_va || !rsp, 0)) return -1;
    if (__builtin_expect(cull_va > UINT64_MAX - 0x124u || obj_va > UINT64_MAX - 0xf8u ||
                         rsp < 0x38u || rsp > UINT64_MAX - 0x18u, 0))
        return -1;
    if (__builtin_expect(se64_ef_overlap_rng64(cull_va, 0x124u, obj_va, 0xf8u) ||
                         se64_ef_overlap_rng64(rsp - 0x38u, 0x50u, cull_va, 0x124u) ||
                         se64_ef_overlap_rng64(rsp - 0x38u, 0x50u, obj_va, 0xf8u), 0))
        return -1;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);

    uint32_t rad_bits = 0;
    memcpy(&rad_bits, (const void *)(uintptr_t)(obj_va + 0xf0u), 4);
    if (rad_bits == 0u) {
        uint64_t ra = 0;
        memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
        C->r[4] = rsp + 8u;
        C->rip = ra;
        return SE_OK;
    }

    uint32_t saved_mask = 0;
    memcpy(&saved_mask, (const void *)(uintptr_t)(cull_va + 0x9cu), 4);
    uint32_t mask = saved_mask;
    float b[4];
    memcpy(b, (const void *)(uintptr_t)(obj_va + 0xe4u), sizeof b);
    float neg_r = se64_ef_negbits32(b[3]);
    uint8_t upd_planes = 0;
    memcpy(&upd_planes, (const void *)(uintptr_t)(cull_va + 0x120u), 1);

    int culled = 0;
    for (uint32_t i = 0; i < 6u; ++i) {
        uint32_t bit = UINT32_C(1) << i;
        if ((mask & bit) == 0u) continue;
        float p[4];
        memcpy(p, (const void *)(uintptr_t)(cull_va + 0x3cu + (uint64_t)i * 16u), sizeof p);
        float t0 = se64_ef_fmul32(p[0], b[0]);
        float t1 = se64_ef_fmul32(b[2], p[2]);
        float t2 = se64_ef_fmul32(p[1], b[1]);
        float d  = se64_ef_fsub32(se64_ef_fadd32(se64_ef_fadd32(t2, t0), t1), p[3]);
        if (!(d > neg_r)) {
            culled = 1;
            break;
        }
        if (d >= b[3] && upd_planes != 0u) {
            mask &= ~bit;
        }
    }

    if (culled) {
        uint8_t upd_flag = 0;
        memcpy(&upd_flag, (const void *)(uintptr_t)(cull_va + 0x11du), 1);
        if (upd_flag != 0u) {
            uint32_t fl = 0;
            memcpy(&fl, (const void *)(uintptr_t)(obj_va + 0xf4u), 4);
            fl &= UINT32_C(0xfbffffff);
            memcpy((void *)(uintptr_t)(obj_va + 0xf4u), &fl, 4);
            se64_ef_fence_rel();
        }
        uint64_t ra = 0;
        memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
        C->r[4] = rsp + 8u;
        C->rip = ra;
        return SE_OK;
    }

    /* Visible path: validate vtable/vfn before touching guest memory or stack. */
    if (__builtin_expect(!icall, 0)) return -1;
    uint64_t vtable = 0;
    memcpy(&vtable, (const void *)(uintptr_t)obj_va, 8);
    if (__builtin_expect(!vtable || vtable > UINT64_MAX - 0x1a8u, 0)) return -1;
    uint64_t vfn = 0;
    memcpy(&vfn, (const void *)(uintptr_t)(vtable + 0x1a0u), 8);
    if (__builtin_expect(!vfn, 0)) return -1;

    if (mask != saved_mask) {
        memcpy((void *)(uintptr_t)(cull_va + 0x9cu), &mask, 4);
    }
    uint64_t frame_rsp = rsp - 0x28u;
    uint64_t saved_rbx = C->r[3], saved_rsi = C->r[6], saved_rdi = C->r[7];
    memcpy((void *)(uintptr_t)(frame_rsp + 0x38u), &saved_rbx, 8);
    memcpy((void *)(uintptr_t)(frame_rsp + 0x20u), &saved_rdi, 8);
    memcpy((void *)(uintptr_t)(frame_rsp + 0x30u), &saved_rsi, 8);
    C->r[0]  = vtable;
    C->r[1]  = obj_va;
    C->r[2]  = cull_va;
    C->r[3]  = cull_va;
    C->r[4]  = frame_rsp;
    C->r[6]  = (uint64_t)saved_mask;
    C->r[7]  = obj_va;
    C->r[8]  = (uint64_t)alpha_grp;
    C->r[10] = (uint64_t)alpha_grp;
    se64_ef_fence_rel();

    int rc = icall(C, vfn, UINT64_C(0x140d419fd), UINT64_C(0x140d41a03), icall_ctx);
    if (__builtin_expect(rc != SE_OK || C->error || C->rip != UINT64_C(0x140d41a03), 0)) {
        return rc ? rc : (C->error ? C->error : SE_TARGET);
    }

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint8_t upd_flag = 0;
    memcpy(&upd_flag, (const void *)(uintptr_t)(cull_va + 0x11du), 1);
    if (upd_flag != 0u) {
        uint32_t fl = 0;
        memcpy(&fl, (const void *)(uintptr_t)(obj_va + 0xf4u), 4);
        fl |= UINT32_C(0x04000000);
        memcpy((void *)(uintptr_t)(obj_va + 0xf4u), &fl, 4);
    }
    memcpy((void *)(uintptr_t)(cull_va + 0x9cu), &saved_mask, 4);
    memcpy(&C->r[6], (const void *)(uintptr_t)(frame_rsp + 0x30u), 8);
    memcpy(&C->r[3], (const void *)(uintptr_t)(frame_rsp + 0x38u), 8);
    memcpy(&C->r[7], (const void *)(uintptr_t)(frame_rsp + 0x20u), 8);
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[4] = rsp + 8u;
    C->rip = ra;
    se64_ef_fence_rel();
    return SE_OK;
}

#ifdef NT_LIKELY
static inline int se64_ef_nt_icall64(SeCpu *C, uint64_t target, uint64_t call_pc, uint64_t resume, void *ctx) {
    (void)ctx;
    SeNtFn64 nf = nt_lookup_fast64(target);
    if (NT_LIKELY(nf != 0)) {
        C->r[4] -= 8u;
        memcpy((void *)(uintptr_t)C->r[4], &resume, 8);
        se64_ef_fence_rel();
        int rc = nf(C);
        if (NT_UNLIKELY(rc | C->error | (C->rip != resume)))
            return (rc || C->rip != resume) ? nt_bubble64(C, rc, resume) : nt_error64(C, resume);
        return SE_OK;
    }
    C->rip = call_pc;
    int rc = se_call(C, target, resume);
    if (NT_UNLIKELY(rc | C->error))
        return rc ? rc : nt_error64(C, resume);
    return SE_OK;
}

static inline int se64_ef_cull_process64(SeCpu *C) {
    return se64_ef_cull_process_with64(C, se64_ef_nt_icall64, NULL);
}
#endif

/* ----------------------------------------------------------------------------------------------
 * Kernel 10: 0x140bd67d0 (hkaSkeletonUtils::transformLocalPoseToModelPose)
 * Exact 368-byte pure-leaf SIMD skeleton forward kinematics matching GOG 1.6.1179.0
 * 0x140bd67d0..0x140bd693f (zero rcpps/rsqrtps; exact IEEE-754 parenthesization).
 *   ecx      : int32_t numBones (<= 0 returns immediately without touching pointers)
 *   rdx      : const int16_t *parentIndices
 *   r8       : const hkQsTransform *rootTransform (48B, 16B-aligned)
 *   r9       : const hkQsTransform *poseLocal (numBones * 48B, 16B-aligned)
 *   [rsp+0x28]: hkQsTransform *poseModelOut (numBones * 48B, 16B-aligned; exact out == poseLocal OK)
 * Stages all bone outputs in Pass 1 before committing to poseModelOut in Pass 2 so any NaN,
 * out-of-order parent (parent >= i or < -1), misalignment, numBones > 256, or unsafe overlap
 * declines cleanly (-1) with ZERO guest memory mutation.
 * ---------------------------------------------------------------------------------------------- */
enum { SE64_EF_FK_MAX_BONES = 256 };

static inline int se64_ef_local_to_model_pose64(SeCpu *C) {
    if (__builtin_expect(!C || C->error || (C->mxcsr & 0xFFC0u) != 0x1F80u, 0)) return -1;
    uint64_t rsp = C->r[4];
    if (__builtin_expect(!rsp, 0)) return -1;
    int32_t n = (int32_t)(uint32_t)C->r[1];
    if (n <= 0) {
        uint64_t ra = 0;
        memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
        C->r[4] = rsp + 8u;
        C->rip = ra;
        return SE_OK;
    }
    if (__builtin_expect(n > SE64_EF_FK_MAX_BONES || rsp > UINT64_MAX - 0x30u, 0)) return -1;
    uint64_t parents_va = C->r[2], root_va = C->r[8], local_va = C->r[9], out_va = 0;
    memcpy(&out_va, (const void *)(uintptr_t)(rsp + 0x28u), 8);
    if (__builtin_expect(!parents_va || !root_va || !local_va || !out_va, 0)) return -1;
    /* Exact 16-byte alignment check matching movaps in 0x140bd681a..0x140bd691e. */
    if (__builtin_expect(((root_va | local_va | out_va) & 15u) != 0u, 0)) return -1;
    uint64_t pose_bytes = (uint64_t)(uint32_t)n * 48u;
    uint64_t par_bytes  = (uint64_t)(uint32_t)n * 2u;
    if (__builtin_expect(parents_va > UINT64_MAX - par_bytes || root_va > UINT64_MAX - 48u ||
                         local_va > UINT64_MAX - pose_bytes || out_va > UINT64_MAX - pose_bytes, 0))
        return -1;
    if (__builtin_expect(se64_ef_overlap_rng64(out_va, pose_bytes, parents_va, par_bytes) ||
                         se64_ef_overlap_rng64(out_va, pose_bytes, root_va, 48u) ||
                         (out_va != local_va && se64_ef_overlap_rng64(out_va, pose_bytes, local_va, pose_bytes)), 0))
        return -1;

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    float root_xf[12];
    memcpy(root_xf, (const void *)(uintptr_t)root_va, sizeof root_xf);
    float out_buf[SE64_EF_FK_MAX_BONES][12];

    for (int32_t i = 0; i < n; ++i) {
        int16_t par = 0;
        memcpy(&par, (const void *)(uintptr_t)(parents_va + (uint64_t)(uint32_t)i * 2u), 2);
        if (__builtin_expect(par < -1 || par >= i, 0)) return -1;
        const float *A = (par == -1) ? root_xf : out_buf[par];
        float B[12];
        memcpy(B, (const void *)(uintptr_t)(local_va + (uint64_t)(uint32_t)i * 48u), sizeof B);

        /* Part 1: Op = Ap + rotate(Aq, Bp) — exact instruction order 0x140bd681a..0x140bd688d */
        float qx = A[4], qy = A[5], qz = A[6], qw = A[7];
        float vx = B[0], vy = B[1], vz = B[2], vw = B[3];
        float p0 = se64_ef_fmul32(qx, vx);
        float p1 = se64_ef_fmul32(qy, vy);
        float p2 = se64_ef_fmul32(qz, vz);
        float dot = se64_ef_fadd32(p2, se64_ef_fadd32(p1, p0));

        float c0 = se64_ef_fsub32(se64_ef_fmul32(qy, vz), se64_ef_fmul32(qz, vy));
        float c1 = se64_ef_fsub32(se64_ef_fmul32(qz, vx), se64_ef_fmul32(qx, vz));
        float c2 = se64_ef_fsub32(se64_ef_fmul32(qx, vy), se64_ef_fmul32(qy, vx));
        float c3 = se64_ef_fsub32(se64_ef_fmul32(qw, vw), se64_ef_fmul32(qw, vw));
        float w2m = se64_ef_fadd32(se64_ef_fmul32(qw, qw), -0.5f);

        float rx0 = se64_ef_fadd32(se64_ef_fmul32(c0, qw), se64_ef_fadd32(se64_ef_fmul32(w2m, vx), se64_ef_fmul32(dot, qx)));
        float rx1 = se64_ef_fadd32(se64_ef_fmul32(c1, qw), se64_ef_fadd32(se64_ef_fmul32(w2m, vy), se64_ef_fmul32(dot, qy)));
        float rx2 = se64_ef_fadd32(se64_ef_fmul32(c2, qw), se64_ef_fadd32(se64_ef_fmul32(w2m, vz), se64_ef_fmul32(dot, qz)));
        float rx3 = se64_ef_fadd32(se64_ef_fmul32(c3, qw), se64_ef_fadd32(se64_ef_fmul32(w2m, vw), se64_ef_fmul32(dot, qw)));

        out_buf[i][0] = se64_ef_fadd32(se64_ef_fadd32(rx0, rx0), A[0]);
        out_buf[i][1] = se64_ef_fadd32(se64_ef_fadd32(rx1, rx1), A[1]);
        out_buf[i][2] = se64_ef_fadd32(se64_ef_fadd32(rx2, rx2), A[2]);
        out_buf[i][3] = se64_ef_fadd32(se64_ef_fadd32(rx3, rx3), A[3]);

        /* Part 2: Oq = Aq * Bq — exact instruction order 0x140bd6893..0x140bd6911 */
        float bx = B[4], by = B[5], bz = B[6], bw = B[7];
        float qc0 = se64_ef_fsub32(se64_ef_fmul32(bz, qy), se64_ef_fmul32(by, qz));
        float qc1 = se64_ef_fsub32(se64_ef_fmul32(bx, qz), se64_ef_fmul32(bz, qx));
        float qc2 = se64_ef_fsub32(se64_ef_fmul32(by, qx), se64_ef_fmul32(bx, qy));
        out_buf[i][4] = se64_ef_fadd32(se64_ef_fadd32(qc0, se64_ef_fmul32(bx, qw)), se64_ef_fmul32(qx, bw));
        out_buf[i][5] = se64_ef_fadd32(se64_ef_fadd32(qc1, se64_ef_fmul32(by, qw)), se64_ef_fmul32(qy, bw));
        out_buf[i][6] = se64_ef_fadd32(se64_ef_fadd32(qc2, se64_ef_fmul32(bz, qw)), se64_ef_fmul32(qz, bw));
        float qb0 = se64_ef_fmul32(bx, qx);
        float qb1 = se64_ef_fmul32(by, qy);
        float qb2 = se64_ef_fmul32(bz, qz);
        float qb3 = se64_ef_fmul32(bw, qw);
        float qdot = se64_ef_fadd32(qb2, se64_ef_fadd32(qb1, qb0));
        out_buf[i][7] = se64_ef_fsub32(qb3, qdot);

        /* Part 3: Os = Bs * As — exact instruction order 0x140bd6916..0x140bd691e */
        out_buf[i][8]  = se64_ef_fmul32(B[8],  A[8]);
        out_buf[i][9]  = se64_ef_fmul32(B[9],  A[9]);
        out_buf[i][10] = se64_ef_fmul32(B[10], A[10]);
        out_buf[i][11] = se64_ef_fmul32(B[11], A[11]);

        int any_nan = 0;
        for (unsigned k = 0; k < 12u; ++k) any_nan |= !(out_buf[i][k] == out_buf[i][k]);
        if (__builtin_expect(any_nan, 0)) return -1;
    }

    memcpy((void *)(uintptr_t)out_va, out_buf, (size_t)pose_bytes);
    se64_ef_fence_rel();
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 11: 0x14147c1b0 (BSFadeNode::UpdateFadeDist)
 * Exact 283-byte pure leaf matching GOG 1.6.1179.0 0x14147c1b0..0x14147c2ca.
 *   rcx: BSFadeNode *node (+0xe4..+0xec world pos, +0xf4 flags, +0x128..+0x12c fade thresholds,
 *        +0x130 currentFade, +0x144 curDist, +0x148 prevDist, +0x153 kind byte)
 *   rdx: const float cam[4] (cam x, y, z, lodScale)
 *   r8 : float *out_dist
 * Returns fade alpha float in C->xmm[0] (low 32 bits, upper 96 bits zero matching movaps xmm0,xmm1)
 * and old curDist bits in C->r[0]. Declines (-1, zero mutation) on non-default MXCSR, NULL/wrap
 * pointers, aliasing, or any NaN output / NaN override global.
 * ---------------------------------------------------------------------------------------------- */
#define SE64_EF_FADE_TBL_VA      UINT64_C(0x142033e20)
#define SE64_EF_FADE_MULT_VA     UINT64_C(0x142033e68)
#define SE64_EF_FADE_ENABLE_VA   UINT64_C(0x142033e1c)
#define SE64_EF_FADE_OVERRIDE_VA UINT64_C(0x14332b624)

static inline int se64_ef_fade_update_dist_at64(SeCpu *C, uint64_t tbl_va, uint64_t mult_va,
                                                uint64_t enable_va, uint64_t override_va) {
    if (__builtin_expect(!C || C->error || (C->mxcsr & 0xFFC0u) != 0x1F80u, 0)) return -1;
    uint64_t node_va = C->r[1], cam_va = C->r[2], outd_va = C->r[8], rsp = C->r[4];
    if (__builtin_expect(!node_va || !cam_va || !outd_va || !rsp ||
                         !tbl_va || !mult_va || !enable_va || !override_va, 0))
        return -1;
    if (__builtin_expect(node_va > UINT64_MAX - 0x154u || cam_va > UINT64_MAX - 16u ||
                         outd_va > UINT64_MAX - 4u || tbl_va > UINT64_MAX - 64u ||
                         mult_va > UINT64_MAX - 4u || override_va > UINT64_MAX - 4u, 0))
        return -1;
    if (__builtin_expect(se64_ef_overlap_rng64(node_va, 0x154u, cam_va, 16u) ||
                         se64_ef_overlap_rng64(node_va, 0x154u, outd_va, 4u) ||
                         se64_ef_overlap_rng64(node_va, 0x154u, tbl_va, 64u) ||
                         se64_ef_overlap_rng64(node_va, 0x154u, mult_va, 4u) ||
                         se64_ef_overlap_rng64(node_va, 0x154u, enable_va, 1u) ||
                         se64_ef_overlap_rng64(node_va, 0x154u, override_va, 4u) ||
                         se64_ef_overlap_rng64(outd_va, 4u, cam_va, 16u) ||
                         se64_ef_overlap_rng64(outd_va, 4u, tbl_va, 64u) ||
                         se64_ef_overlap_rng64(outd_va, 4u, mult_va, 4u) ||
                         se64_ef_overlap_rng64(outd_va, 4u, enable_va, 1u) ||
                         se64_ef_overlap_rng64(outd_va, 4u, override_va, 4u), 0))
        return -1;

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint8_t b153 = 0;
    memcpy(&b153, (const void *)(uintptr_t)(node_va + 0x153u), 1);
    uint32_t kind = (uint32_t)(b153 & 0x0fu);
    float tbl_v = 0.0f;
    memcpy(&tbl_v, (const void *)(uintptr_t)(tbl_va + (uint64_t)kind * 4u), 4);
    float cam[4];
    memcpy(cam, (const void *)(uintptr_t)cam_va, sizeof cam);

    float scale_f;
    int set_fade_flag = 0;
    if (tbl_v > 0.0f) {
        scale_f = se64_ef_fdiv32(cam[3], tbl_v);
    } else {
        scale_f = se64_ef_u32_to_f32(UINT32_C(0x3e4ccccd)); /* 0.2f */
        if (kind != 6u) set_fade_flag = 1;
    }

    float npos[3];
    memcpy(npos, (const void *)(uintptr_t)(node_va + 0xe4u), sizeof npos);
    float dx = se64_ef_fsub32(npos[0], cam[0]);
    float dy = se64_ef_fsub32(npos[1], cam[1]);
    float dz = se64_ef_fsub32(npos[2], cam[2]);
    float d2 = se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(dy, dy), se64_ef_fmul32(dx, dx)),
                              se64_ef_fmul32(dz, dz));
    if (__builtin_expect(!(d2 >= 0.0f), 0)) return -1;
    float dist = se64_ef_fsqrt32(d2);

    float g_mult = 0.0f;
    memcpy(&g_mult, (const void *)(uintptr_t)mult_va, 4);
    float scaled_d = se64_ef_fmul32(dist, scale_f);
    float fade_lo = 0.0f, fade_hi = 0.0f;
    memcpy(&fade_lo, (const void *)(uintptr_t)(node_va + 0x128u), 4);
    float thresh = se64_ef_fmul32(g_mult, fade_lo);
    float ret_val = 1.0f;
    uint8_t g_en = 0;
    memcpy(&g_en, (const void *)(uintptr_t)enable_va, 1);
    if (scaled_d > thresh && g_en != 0u) {
        memcpy(&fade_hi, (const void *)(uintptr_t)(node_va + 0x12cu), 4);
        float max_d = se64_ef_fmul32(g_mult, fade_hi);
        float num = se64_ef_fsub32(scaled_d, thresh);
        float den = se64_ef_fsub32(max_d, thresh);
        ret_val = se64_ef_fsub32(ret_val, se64_ef_fdiv32(num, den));
    }

    uint32_t old_cur = 0;
    memcpy(&old_cur, (const void *)(uintptr_t)(node_va + 0x144u), 4);
    float c_144 = se64_ef_u32_to_f32(UINT32_C(0x3911a2b4));
    float new_cur = se64_ef_fmul32(scaled_d, c_144);
    float ov = 0.0f;
    memcpy(&ov, (const void *)(uintptr_t)override_va, 4);
    if (__builtin_expect(!(ov == ov), 0)) return -1;
    float final_144 = (ov != -1.0f) ? ov : new_cur;
    if (__builtin_expect(!(dist == dist) || !(final_144 == final_144) || !(ret_val == ret_val), 0))
        return -1;

    if (set_fade_flag) {
        uint32_t fl = 0;
        memcpy(&fl, (const void *)(uintptr_t)(node_va + 0xf4u), 4);
        fl |= UINT32_C(0x00004000);
        memcpy((void *)(uintptr_t)(node_va + 0xf4u), &fl, 4);
        uint32_t one_u = UINT32_C(0x3f800000);
        memcpy((void *)(uintptr_t)(node_va + 0x130u), &one_u, 4);
    }
    memcpy((void *)(uintptr_t)outd_va, &dist, 4);
    memcpy((void *)(uintptr_t)(node_va + 0x148u), &old_cur, 4);
    memcpy((void *)(uintptr_t)(node_va + 0x144u), &final_144, 4);
    se64_ef_fence_rel();

    memset(C->xmm[0], 0, 16);
    memcpy(C->xmm[0], &ret_val, 4);
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[0] = (uint64_t)old_cur;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

static inline int se64_ef_fade_update_dist64(SeCpu *C) {
    return se64_ef_fade_update_dist_at64(C, SE64_EF_FADE_TBL_VA, SE64_EF_FADE_MULT_VA,
                                          SE64_EF_FADE_ENABLE_VA, SE64_EF_FADE_OVERRIDE_VA);
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 12: 0x140d3bc70 (NiBound::Merge — merge bounding sphere b into a)
 * Exact 314-byte pure leaf matching GOG 1.6.1179.0 0x140d3bc70..0x140d3bda9.
 *   rcx: NiBound *a (16B: ax, ay, az, ar) — exact in-place a == b supported.
 *   rdx: const NiBound *b (16B: bx, by, bz, br)
 *   eps_va: 0x14202afe4 (float epsilon, default 1e-6f)
 * Declines (-1, zero mutation) on non-default MXCSR, NULL/wrap pointers, overlap with eps_va or
 * partial overlap between a and b, or any NaN intermediate/output.
 * ---------------------------------------------------------------------------------------------- */
#define SE64_EF_NIBOUND_EPS_VA UINT64_C(0x14202afe4)

static inline int se64_ef_nibound_merge_at64(SeCpu *C, uint64_t eps_va) {
    if (__builtin_expect(!C || C->error || (C->mxcsr & 0xFFC0u) != 0x1F80u, 0)) return -1;
    uint64_t a_va = C->r[1], b_va = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!a_va || !b_va || !eps_va || !rsp, 0)) return -1;
    if (__builtin_expect(a_va > UINT64_MAX - 16u || b_va > UINT64_MAX - 16u || eps_va > UINT64_MAX - 4u, 0))
        return -1;
    if (__builtin_expect(se64_ef_overlap_rng64(a_va, 16u, eps_va, 4u) ||
                         (a_va != b_va && se64_ef_overlap_rng64(a_va, 16u, b_va, 16u)), 0))
        return -1;

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    float a[4], b[4], eps = 0.0f;
    memcpy(a, (const void *)(uintptr_t)a_va, sizeof a);
    memcpy(b, (const void *)(uintptr_t)b_va, sizeof b);
    memcpy(&eps, (const void *)(uintptr_t)eps_va, 4);

    float dx = se64_ef_fsub32(a[0], b[0]);
    float dy = se64_ef_fsub32(a[1], b[1]);
    float dz = se64_ef_fsub32(a[2], b[2]);
    float dist2 = se64_ef_fadd32(se64_ef_fadd32(se64_ef_fmul32(dx, dx), se64_ef_fmul32(dy, dy)),
                                 se64_ef_fmul32(dz, dz));
    float dr = se64_ef_fsub32(b[3], a[3]);
    float dr2 = se64_ef_fmul32(dr, dr);
    if (__builtin_expect(!(dr == dr) || !(dist2 == dist2) || !(dr2 == dr2) || !(eps == eps), 0))
        return -1;

    int write_out = 0;
    float out[4];
    if (dr >= 0.0f) {
        if (dr2 >= dist2) {
            memcpy(out, b, sizeof out);
            write_out = 1;
        }
    } else {
        if (dr2 >= dist2) {
            /* a completely contains b: no-op */
            uint64_t ra = 0;
            memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
            C->r[4] = rsp + 8u;
            C->rip = ra;
            return SE_OK;
        }
    }

    if (!write_out) {
        float dist = se64_ef_fsqrt32(dist2);
        memcpy(out, a, sizeof out);
        if (dist > eps) {
            float t = se64_ef_fmul32(se64_ef_fsub32(dist, dr), se64_ef_fdiv32(0.5f, dist));
            out[0] = se64_ef_fadd32(se64_ef_fmul32(t, dx), b[0]);
            out[1] = se64_ef_fadd32(se64_ef_fmul32(t, dy), b[1]);
            out[2] = se64_ef_fadd32(se64_ef_fmul32(t, dz), b[2]);
        }
        out[3] = se64_ef_fmul32(se64_ef_fadd32(se64_ef_fadd32(b[3], dist), a[3]), 0.5f);
        int any_nan = 0;
        for (unsigned i = 0; i < 4u; ++i) any_nan |= !(out[i] == out[i]);
        if (__builtin_expect(any_nan, 0)) return -1;
    }

    memcpy((void *)(uintptr_t)a_va, out, sizeof out);
    se64_ef_fence_rel();
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

static inline int se64_ef_nibound_merge64(SeCpu *C) {
    return se64_ef_nibound_merge_at64(C, SE64_EF_NIBOUND_EPS_VA);
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 13: 0x14147cb10 (BSRenderPass intrusive list pop/push + inline 0x1414e9f10)
 * Exact 51-byte + 5-byte helper matching GOG 1.6.1179.0 0x14147cb10..0x14147cb42 & 0x1414e9f10.
 *   rcx: uint64_t *head_a (pops node = *head_a; *head_a = *(node + 0x28))
 *   rdx: uint64_t *head_b (pushes *(node + 0x28) = *head_b; *head_b = node; exact head_a==head_b OK)
 * Returns popped node in rax. Declines (-1, zero mutation) on NULL/wrap/partial overlap.
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_ef_rpass_list_splice64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint64_t head_a = C->r[1], head_b = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!head_a || !head_b || !rsp ||
                         head_a > UINT64_MAX - 8u || head_b > UINT64_MAX - 8u, 0))
        return -1;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint64_t node = 0;
    memcpy(&node, (const void *)(uintptr_t)head_a, 8);
    if (__builtin_expect(!node || node > UINT64_MAX - 0x30u, 0)) return -1;
    uint64_t link_va = node + 0x28u;
    if (__builtin_expect((head_a != head_b && se64_ef_overlap_rng64(head_a, 8u, head_b, 8u)) ||
                         se64_ef_overlap_rng64(head_a, 8u, link_va, 8u) ||
                         se64_ef_overlap_rng64(head_b, 8u, link_va, 8u), 0))
        return -1;

    uint64_t next_a = 0;
    memcpy(&next_a, (const void *)(uintptr_t)link_va, 8);
    memcpy((void *)(uintptr_t)head_a, &next_a, 8);
    uint64_t old_b = 0;
    memcpy(&old_b, (const void *)(uintptr_t)head_b, 8);
    memcpy((void *)(uintptr_t)link_va, &old_b, 8);
    memcpy((void *)(uintptr_t)head_b, &node, 8);
    se64_ef_fence_rel();

    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[0] = node;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 14: 0x140a99d10 (hkCrcStreamWriter::vfunc_4 — IEEE 802.3 CRC-32 byte-stream update)
 * Exact 190-byte integer leaf matching GOG 1.6.1179.0 0x140a99d10..0x140a99dcd.
 * Replaces 8-branch/byte bit-by-bit polynomial loop with shared 256-entry lookup table.
 *   rcx: hkCrcStreamWriter *this (uint32_t crc at +0x10)
 *   rdx: const uint8_t *buf (lazy-checked only when len > 0)
 *   r8d: int32_t len (returned zero-extended in rax)
 * ---------------------------------------------------------------------------------------------- */
static inline int se64_ef_hk_crc32_write64(SeCpu *C) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    uint64_t writer_va = C->r[1], buf_va = C->r[2], rsp = C->r[4];
    int32_t len = (int32_t)(uint32_t)C->r[8];
    if (__builtin_expect(!writer_va || !rsp || writer_va > UINT64_MAX - 0x14u, 0)) return -1;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint32_t crc = 0;
    memcpy(&crc, (const void *)(uintptr_t)(writer_va + 0x10u), 4);
    if (len > 0) {
        uint64_t ulen = (uint64_t)(uint32_t)len;
        if (__builtin_expect(!buf_va || buf_va > UINT64_MAX - ulen, 0)) return -1;
        if (__builtin_expect(se64_ef_overlap_rng64(writer_va + 0x10u, 4u, buf_va, ulen), 0)) return -1;
        const uint32_t *tbl = se64_ef_crc32_tbl64();
        const uint8_t *p = (const uint8_t *)(uintptr_t)buf_va;
        for (uint64_t i = 0; i < ulen; ++i)
            crc = tbl[(crc ^ p[i]) & 0xffu] ^ (crc >> 8);
    }
    memcpy((void *)(uintptr_t)(writer_va + 0x10u), &crc, 4);
    se64_ef_fence_rel();
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[0] = (uint64_t)(uint32_t)len;
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ----------------------------------------------------------------------------------------------
 * Kernel 15: 0x140c3ab20 (hkaSplineCompressedAnimation 40-bit Quaternion Unpack)
 * Exact 418-byte Havok animation decompressor matching GOG 1.6.1179.0 0x140c3ab20..0x140c3acc1.
 *   rcx: const uint8_t src[5] (three 12-bit signed components + 2-bit dropped-lane + sign bit)
 *   rdx: float dst[4] (16-byte aligned matching movaps [rbx], xmm0)
 * Declines (-1, zero mutation) if the one-time MSVC magic-static guard has not yet completed
 * for this thread (guard == 0 || guard == -1 || guard > tls_epoch), on non-default MXCSR,
 * NULL/misaligned/overlapping pointers, or negative/NaN radicand before sqrtss.
 * ---------------------------------------------------------------------------------------------- */
#define SE64_EF_QUAT40_TLS_IDX_VA UINT64_C(0x1435f1a58)
#define SE64_EF_QUAT40_GUARD_VA   UINT64_C(0x1431cb018)
#define SE64_EF_QUAT40_SCALE_VA   UINT64_C(0x1431cb014)

static inline int se64_ef_unpack_quat40_at64(SeCpu *C, uint64_t tls_idx_va, uint64_t guard_va, uint64_t scale_va) {
    if (__builtin_expect(!C || C->error || (C->mxcsr & 0xFFC0u) != 0x1F80u, 0)) return -1;
    uint64_t src_va = C->r[1], dst_va = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!src_va || !dst_va || !rsp || !C->gs_base ||
                         !tls_idx_va || !guard_va || !scale_va, 0))
        return -1;
    if (__builtin_expect((dst_va & 15u) != 0u, 0)) return -1;
    if (__builtin_expect(src_va > UINT64_MAX - 5u || dst_va > UINT64_MAX - 16u ||
                         C->gs_base > UINT64_MAX - 0x60u, 0))
        return -1;
    if (__builtin_expect(se64_ef_overlap_rng64(dst_va, 16u, src_va, 5u) ||
                         se64_ef_overlap_rng64(dst_va, 16u, guard_va, 4u) ||
                         se64_ef_overlap_rng64(dst_va, 16u, scale_va, 4u), 0))
        return -1;

    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint64_t tls_arr = 0;
    memcpy(&tls_arr, (const void *)(uintptr_t)(C->gs_base + 0x58u), 8);
    if (__builtin_expect(!tls_arr, 0)) return -1;
    uint32_t tidx = 0;
    memcpy(&tidx, (const void *)(uintptr_t)tls_idx_va, 4);
    uint64_t tls_slot = tls_arr + (uint64_t)tidx * 8u;
    if (__builtin_expect(tls_slot < tls_arr || tls_slot > UINT64_MAX - 8u, 0)) return -1;
    uint64_t tls = 0;
    memcpy(&tls, (const void *)(uintptr_t)tls_slot, 8);
    if (__builtin_expect(!tls || tls > UINT64_MAX - 0x2a0cu, 0)) return -1;
    int32_t epoch = 0, guard = 0;
    memcpy(&epoch, (const void *)(uintptr_t)(tls + 0x2a08u), 4);
    memcpy(&guard, (const void *)(uintptr_t)guard_va, 4);
    if (__builtin_expect(guard == 0 || guard == -1 || guard > epoch, 0)) return -1;

    uint8_t b[5];
    memcpy(b, (const void *)(uintptr_t)src_va, sizeof b);
    float scale = 0.0f;
    memcpy(&scale, (const void *)(uintptr_t)scale_va, 4);

    int32_t raw0 = (int32_t)((((uint32_t)(b[1] & 0x0fu)) << 8) | (uint32_t)b[0]);
    int32_t raw1 = (int32_t)((((uint32_t)b[2]) << 4) | (uint32_t)(b[1] >> 4));
    int32_t raw2 = (int32_t)((((uint32_t)(b[4] & 0x0fu)) << 8) | (uint32_t)b[3]);
    uint32_t drop = ((uint32_t)b[4] >> 4) & 3u;

    float q[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t idx = (drop == 0u) ? 1u : 0u;
    q[idx] = se64_ef_fmul32((float)(raw0 - 0x7ff), scale);
    idx += 1u;
    if (idx == drop) idx += 1u;
    q[idx] = se64_ef_fmul32((float)(raw1 - 0x7ff), scale);
    idx += 1u;
    if (idx == drop) idx += 1u;
    q[idx] = se64_ef_fmul32((float)(raw2 - 0x7ff), scale);

    float s0 = se64_ef_fmul32(q[0], q[0]);
    float s1 = se64_ef_fmul32(q[1], q[1]);
    float s2 = se64_ef_fmul32(q[2], q[2]);
    float s3 = se64_ef_fmul32(q[3], q[3]);
    float rem = se64_ef_fsub32(se64_ef_fsub32(se64_ef_fsub32(se64_ef_fsub32(1.0f, s0), s1), s2), s3);
    if (__builtin_expect(!(rem >= 0.0f), 0)) return -1;
    float w = se64_ef_fsqrt32(rem);
    if ((b[4] & 0x40u) != 0u) w = se64_ef_negbits32(w);
    q[drop] = w;

    int any_nan = 0;
    for (unsigned i = 0; i < 4u; ++i) any_nan |= !(q[i] == q[i]);
    if (__builtin_expect(any_nan, 0)) return -1;

    memcpy((void *)(uintptr_t)dst_va, q, sizeof q);
    se64_ef_fence_rel();
    uint64_t ra = 0;
    memcpy(&ra, (const void *)(uintptr_t)rsp, 8);
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

static inline int se64_ef_unpack_quat40_64(SeCpu *C) {
    return se64_ef_unpack_quat40_at64(C, SE64_EF_QUAT40_TLS_IDX_VA, SE64_EF_QUAT40_GUARD_VA,
                                       SE64_EF_QUAT40_SCALE_VA);
}

#ifdef __cplusplus
}
#endif
#endif
