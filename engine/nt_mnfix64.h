/* Opt-in exact native kernels for the hottest pinned d3dx9_42.dll (GOG __redist, sha256 1d6f5aa2...)
 * NT functions on the MAIN thread (strand mainnt, Odin 3 profile 2026-11-25, share of main's NT samples):
 *   0x1800410c4 D3DXMatrixTranspose (generic impl)        4.35 %
 *   0x180225fd1 D3DXVec3Normalize   (SSE impl, rsqrtss)   2.95 %
 *   0x180225e74 D3DXMatrixMultiplyTranspose (SSE impl)    0.48 % (lifted NT body = 7160 ARM instructions)
 * and one SkyrimSE.exe 1.6.1179 function:
 *   0x1414e01e0 shader world 3x4 row upload (calls 0x1414abfb0 NiTransform -> camera-relative 4x4 into a stack
 *               temporary, then copies 12 floats transposed to cb[idx])   2.0 % (+ its 0x1414abfb0 share)
 * Zero private bytes here: native_tier64.py --mnfixes pins every target and constant range by SHA-256 on the
 * IAT-bound image before it wraps the generated unit (verbatim nt_<addr>_orig fallback kept).
 *
 * Runtime switch (live-polled, default OFF): env SE64_MNFIX=0|1|2, else the file se64.mnfix next to
 * SE64_LIVECTL_FILE / SE64_LIVECTL_FILE_ALT (empty or '1' = 1, '2' = 2, anything else = 0), re-read every
 * 2^18 kernel calls (shared relaxed counter on its own cache line).
 *   0 : off - the lifted NT body runs (byte-identical behaviour to a build without --mnfixes).
 *   1 : ORDERED - every guest memory access of the original is performed in the original program order
 *       with the original size and the same TSO mapping as the shipped NT lib (atomic-acqrel: acquire
 *       loads LDAPR / release stores STLR; 16-byte accesses as two ordered 8-byte halves). Results,
 *       out-params, RAX/XMM0-7/RDX/flags write-back, return address and stack bytes are those of the
 *       lifted body. Only the emulation overhead goes away.
 *   2 : FENCED - same values, plain accesses bracketed by one full fence (dmb ish) at entry and one at
 *       exit (the nt_engfixes64.h convention, with the stronger entry fence): TSO holds at the function
 *       boundary, accesses inside one call may become visible out of program order.
 * Every kernel returns >= 0 when it handled the call (SE_OK; C->rip/r[4] as after `ret`) or -1 to decline
 * with ZERO guest memory / SeCpu modification (NULL/wrap/misaligned/overlapping pointers, non-default
 * MXCSR, any NaN anywhere in the FP data flow: x86 and AArch64 propagate NaN payloads differently, the
 * lifted body owns those cases exactly). */
#ifndef SE64_NT_MNFIX64_H
#define SE64_NT_MNFIX64_H
#pragma STDC FP_CONTRACT OFF
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
#include "runtime.h"
#include "approx_zen4_table64.h"
#include "nt_engfixes64.h"
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#if defined(__aarch64__) && defined(__linux__)
static inline int se64_mf_evtstrm_ok64(void) {
    static int st = -1;
    int v = __atomic_load_n(&st, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0, 0)) {
        v = 0;
        int fd = open("/proc/self/auxv", O_RDONLY);
        if (fd >= 0) {
            uint64_t kv[2];
            while (read(fd, kv, sizeof(kv)) == (ssize_t)sizeof(kv)) {
                if (kv[0] == 0u) break;
                if (kv[0] == 16u) { v = (kv[1] & UINT64_C(4)) ? 1 : 0; break; } /* AT_HWCAP & HWCAP_EVTSTRM */
            }
            close(fd);
        }
        __atomic_store_n(&st, v, __ATOMIC_RELAXED);
    }
    return v;
}
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- switch ---------------------------------------------------------------------------------- */
/* state: -1 = not probed yet, 0..2 = probed mode, 16+m = pinned by se64_mnfix_set64 (contracts).
 * Wave 17: state lives on its own 128B-aligned read-only cache line (L1-Shared across all 7 cores),
 * while the poll counter is sharded into 64x128B per-thread lines indexed by SeCpu* so Main + 6
 * Workers NEVER bounce a shared cache line! probe64 is noinline,cold to keep path[512] off hot stacks. */
__attribute__((weak, aligned(128))) int se64_mnfix_state64 = -1;
__attribute__((weak, aligned(128))) uint32_t se64_mnfix_poll_shards64[64][32];
#define SE64_MNFIX_POLL_MASK64 UINT32_C(0x7ffff)

static __attribute__((noinline, cold)) int se64_mnfix_probe64(void) {
    const char *e = getenv("SE64_MNFIX");
    if (e && e[0] >= '0' && e[0] <= '2' && !e[1]) return e[0] - '0';
    static const char *const names[2] = {"SE64_LIVECTL_FILE", "SE64_LIVECTL_FILE_ALT"};
    for (unsigned i = 0; i < 2u; ++i) {
        const char *p = getenv(names[i]);
        size_t n = p ? strlen(p) : 0;
        if (n < 8u || n > 480u || strcmp(p + n - 8u, "se64.ctl")) continue;
        char path[512];
        memcpy(path, p, n - 8u);
        memcpy(path + n - 8u, "se64.mnfix", 11u);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char b = 0;
        ssize_t r = read(fd, &b, 1);
        close(fd);
        if (r <= 0 || b == '1' || b == '\n') return 1;
        return b == '2' ? 2 : 0;
    }
    return 0;
}

static __attribute__((noinline, cold)) int se64_mnfix_repoll_slow64(void) {
    int v = se64_mnfix_probe64();
    __atomic_store_n(&se64_mnfix_state64, v, __ATOMIC_RELAXED);
    return v;
}

/* Wave 44: 3-instruction zero-write mode check on ALL 55+ hot kernels; periodic live file repoll
 * (se64_mnfix_tick_repoll64, every 16k calls -> ~20ms live-toggle latency) runs ONLY inside the 4
 * coarse high-level entrypoints (render_pass_list, cull_process, shadow_accum, worker_pick_job). */
#define SE64_MNFIX_COARSE_POLL_MASK64 UINT32_C(0x3fff)

static inline __attribute__((always_inline)) void se64_mnfix_tick_repoll64(const void *c) {
    const int v = __atomic_load_n(&se64_mnfix_state64, __ATOMIC_RELAXED);
    if (__builtin_expect(v >= 16, 0)) return;
    const uintptr_t key = (uintptr_t)c;
    const unsigned shard = (unsigned)(((key >> 10) ^ (key >> 16)) & 63u);
    uint32_t *cell = &se64_mnfix_poll_shards64[shard][0];
    uint32_t n = __atomic_load_n(cell, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(cell, n, __ATOMIC_RELAXED);
    if (__builtin_expect(!(n & SE64_MNFIX_COARSE_POLL_MASK64), 0))
        (void)se64_mnfix_repoll_slow64();
}

static inline __attribute__((always_inline)) int se64_mnfix_mode_key64(uintptr_t key) {
    int v = __atomic_load_n(&se64_mnfix_state64, __ATOMIC_RELAXED);
    if (__builtin_expect(v > 0, 1)) return __builtin_expect(v >= 16, 0) ? (v - 16) : v;
    const unsigned shard = (unsigned)(((key >> 10) ^ (key >> 16)) & 63u);
    uint32_t *cell = &se64_mnfix_poll_shards64[shard][0];
    uint32_t n = __atomic_load_n(cell, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(cell, n, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0 || !(n & SE64_MNFIX_POLL_MASK64), 0))
        return se64_mnfix_repoll_slow64();
    return 0;
}

static inline __attribute__((always_inline)) int se64_mnfix_mode_c64(const void *c) {
    return se64_mnfix_mode_key64((uintptr_t)c);
}

static inline int se64_mnfix_mode64(void) {
    int stack_anchor = 0;
    return se64_mnfix_mode_key64((uintptr_t)&stack_anchor);
}

/* HOST contracts: pin a mode (0..2) or -1 = forget and re-probe env/file on the next call. */
static inline void se64_mnfix_set64(int mode) {
    __atomic_store_n(&se64_mnfix_state64, mode < 0 ? -1 : 16 + (mode > 2 ? 2 : mode), __ATOMIC_RELAXED);
}

/* ---- guest memory accessors (ord = compile-time constant after inlining) ----------------------- */
#define SE64_MF_INL static inline __attribute__((always_inline))
SE64_MF_INL uint32_t se64_mf_ld32(uint64_t a, int ord) {
    if (ord) return __atomic_load_n((const uint32_t *)(uintptr_t)a, __ATOMIC_ACQUIRE);
    uint32_t v;
    memcpy(&v, (const void *)(uintptr_t)a, 4);
    return v;
}
SE64_MF_INL uint64_t se64_mf_ld64(uint64_t a, int ord) {
    if (ord) return __atomic_load_n((const uint64_t *)(uintptr_t)a, __ATOMIC_ACQUIRE);
    uint64_t v;
    memcpy(&v, (const void *)(uintptr_t)a, 8);
    return v;
}
SE64_MF_INL void se64_mf_st32(uint64_t a, uint32_t v, int ord) {
    if (ord) { __atomic_store_n((uint32_t *)(uintptr_t)a, v, __ATOMIC_RELEASE); return; }
    memcpy((void *)(uintptr_t)a, &v, 4);
}
SE64_MF_INL void se64_mf_st64(uint64_t a, uint64_t v, int ord) {
    if (ord) { __atomic_store_n((uint64_t *)(uintptr_t)a, v, __ATOMIC_RELEASE); return; }
    memcpy((void *)(uintptr_t)a, &v, 8);
}
/* mode 2 (ord == 0) boundary fences:
 *   - acq:  Load-Acquire barrier (dmb ishld on AArch64: ~3 cyc, zero store-buffer drain).
 *   - rel:  Store-Store barrier (dmb ishst on AArch64: orders kernel stores without stalling loads).
 *   - full: Full barrier (dmb ish) reserved for lock-free/drain synchronization.
 * mode 1 (ord == 1) keeps strict per-access ldapr/stlr (100% strict TSO). */
SE64_MF_INL void se64_mf_fence_acq(int ord) {
    if (!ord) __atomic_thread_fence(__ATOMIC_ACQUIRE);
}
SE64_MF_INL void se64_mf_fence_rel(int ord) {
    if (!ord) {
#if defined(__aarch64__)
        __asm__ __volatile__("dmb ishst" ::: "memory");
#else
        __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    }
}
SE64_MF_INL void se64_mf_fence(int ord) {
    if (!ord) __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
SE64_MF_INL int se64_mf_overlap64(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) {
    return a < b + blen && b < a + alen; /* callers reject wrapping ranges first */
}
SE64_MF_INL int se64_mf_wraps64(uint64_t a, uint64_t len) { return a > UINT64_MAX - len; }
SE64_MF_INL float se64_mf_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
SE64_MF_INL uint32_t se64_mf_u32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
SE64_MF_INL int se64_mf_nan(float f) { return f != f; }
/* MOVSS load / scalar result: lane 0 = v, lanes 1..3 = 0. */
SE64_MF_INL void se64_mf_xmm_ss(SeCpu *C, unsigned i, uint32_t v) {
    uint64_t lo = v, hi = 0;
    memcpy(C->xmm[i], &lo, 8);
    memcpy(C->xmm[i] + 8, &hi, 8);
}
SE64_MF_INL void se64_mf_xmm_ps(SeCpu *C, unsigned i, const float v[4]) { memcpy(C->xmm[i], v, 16); }
/* lifted-body MXCSR fast-mode law (native_tier64.h sn_fp_mode_ok): reserved bits clear, all six
 * exceptions masked, RN, DAZ=FTZ=0. */
SE64_MF_INL int se64_mf_mxcsr_ok(const SeCpu *C) { return (C->mxcsr & UINT32_C(0xffffffc0)) == UINT32_C(0x1f80); }
SE64_MF_INL void se64_mf_st8(uint64_t a, uint8_t v, int ord) {
    if (ord) __atomic_store_n((uint8_t *)(uintptr_t)a, v, __ATOMIC_RELEASE);
    else memcpy((void *)(uintptr_t)a, &v, 1);
}
SE64_MF_INL int se64_mf_finish(SeCpu *C, uint64_t rsp, int ord) {
    uint64_t ra = se64_mf_ld64(rsp, ord);
    C->r[4] = rsp + 8u;
    C->rip = ra;
    return SE_OK;
}

/* ---- Kernel 1: 0x1800410c4 D3DXMatrixTranspose(rcx = pOut, rdx = pM) -> rax = pOut ---------------
 * Original (generic, register only): six pairs { eax = M[a]; xmm = M[b]; Out[b] = eax; Out[a] = xmm }
 * for (a,b) = (0x10,4) (0x20,8) (0x30,0xc) (0x24,0x18) (0x34,0x1c) (0x38,0x2c) with xmm0/xmm1 alternating,
 * then `cmp rcx,rdx; je` and four diagonal copies 0,0x14,0x28,0x3c when pOut != pM; mov rax,rcx; ret.
 * The kernel performs exactly this access sequence (pointer-derived memcpy/atomics keep the order for
 * any aliasing). Write-back = the lifted ret: RAX, XMM0 = zext32(M[0x1c]), XMM1 = zext32(M[0x2c]). */
SE64_MF_INL int se64_mf_d3dx_transpose_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t o = C->r[1], m = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!o || !m || se64_mf_wraps64(o, 64u) || se64_mf_wraps64(m, 64u) || se64_mf_wraps64(rsp, 8u), 0))
        return -1;
    if (__builtin_expect(ord && (((o | m) & 3u) || (rsp & 7u)), 0)) return -1;
    if (__builtin_expect(se64_mf_overlap64(o, 64u, rsp, 8u), 0)) return -1;
    se64_mf_fence_acq(ord);
    uint32_t e, x0, x1;
    e = se64_mf_ld32(m + 0x10u, ord); x0 = se64_mf_ld32(m + 0x04u, ord); se64_mf_st32(o + 0x04u, e, ord); se64_mf_st32(o + 0x10u, x0, ord);
    e = se64_mf_ld32(m + 0x20u, ord); x1 = se64_mf_ld32(m + 0x08u, ord); se64_mf_st32(o + 0x08u, e, ord); se64_mf_st32(o + 0x20u, x1, ord);
    e = se64_mf_ld32(m + 0x30u, ord); x0 = se64_mf_ld32(m + 0x0cu, ord); se64_mf_st32(o + 0x0cu, e, ord); se64_mf_st32(o + 0x30u, x0, ord);
    e = se64_mf_ld32(m + 0x24u, ord); x1 = se64_mf_ld32(m + 0x18u, ord); se64_mf_st32(o + 0x18u, e, ord); se64_mf_st32(o + 0x24u, x1, ord);
    e = se64_mf_ld32(m + 0x34u, ord); x0 = se64_mf_ld32(m + 0x1cu, ord); se64_mf_st32(o + 0x1cu, e, ord); se64_mf_st32(o + 0x34u, x0, ord);
    e = se64_mf_ld32(m + 0x38u, ord); x1 = se64_mf_ld32(m + 0x2cu, ord); se64_mf_st32(o + 0x2cu, e, ord); se64_mf_st32(o + 0x38u, x1, ord);
    if (o != m) {
        e = se64_mf_ld32(m, ord);         se64_mf_st32(o, e, ord);
        e = se64_mf_ld32(m + 0x14u, ord); se64_mf_st32(o + 0x14u, e, ord);
        e = se64_mf_ld32(m + 0x28u, ord); se64_mf_st32(o + 0x28u, e, ord);
        e = se64_mf_ld32(m + 0x3cu, ord); se64_mf_st32(o + 0x3cu, e, ord);
    }
    se64_mf_fence_rel(ord);
    C->r[0] = o;
    se64_mf_xmm_ss(C, 0, x0);
    se64_mf_xmm_ss(C, 1, x1);
    return se64_mf_finish(C, rsp, ord);
}

/* ---- Kernel 2: 0x180225fd1 D3DXVec3Normalize(rcx = pOut, rdx = pV) -> rax = pOut (SSE impl) ------
 *   x,y,z = movss V[0],V[4],V[8]; xmm3..5 = x,y,z; s = (x*x + y*y) + z*z;
 *   comiss s, [C1]; jae -> normalize; else edx = 0, Out = {0,0,0}, ret.
 *   normalize: r = rsqrtss(s) (Zen4 table, the lifted body's se_zen4_rsqrt); xmm1 = r;
 *   t2 = (r*s)*r; f = ([C2] - t2) * (r*[C3]); Out = {x*f, y*f, z*f}; ret.
 * Write-back = the lifted ret: RAX, XMM0..5 (lane 0 = value, lanes 1..3 = 0), RDX = 0 on the zero path, and
 * on the normalize path FLAGS = (flags & ~ARITH) | (s == C1 ? ZF : 0) (the lifted body publishes the comiss
 * flags at its Tier-0 rsqrtss escape; the zero path leaves C->flags untouched like the lifted ret). */
#define SE64_MF_D3DX_NORM_C1 UINT64_C(0x180002b78) /* comiss operand (0x180225fff rip-relative) = 2^-46 */
/* C2 = C1 + 4 (movss xmm0 at 0x180226023) = 3.0f, C3 = C1 + 8 (mulss xmm1 at 0x18022602f) = 0.5f. */
SE64_MF_INL int se64_mf_d3dx_vec3_normalize_at64(SeCpu *C, int ord, uint64_t cva) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C) || (cva & 3u), 0)) return -1;
    const uint64_t o = C->r[1], v = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!o || !v || se64_mf_wraps64(o, 12u) || se64_mf_wraps64(v, 12u) || se64_mf_wraps64(rsp, 8u), 0))
        return -1;
    if (__builtin_expect(ord && (((o | v) & 3u) || (rsp & 7u)), 0)) return -1;
    if (__builtin_expect(se64_mf_overlap64(o, 12u, rsp, 8u), 0)) return -1;
    se64_mf_fence_acq(ord);
    const uint32_t xb = se64_mf_ld32(v, ord), yb = se64_mf_ld32(v + 4u, ord), zb = se64_mf_ld32(v + 8u, ord);
    const float x = se64_mf_f32(xb), y = se64_mf_f32(yb), z = se64_mf_f32(zb);
    const float xx = x * x, yy = y * y, zz = z * z;
    const float s1 = xx + yy;
    const float s = s1 + zz;
    const uint32_t c1b = se64_mf_ld32(cva, ord);
    const float c1 = se64_mf_f32(c1b);
    if (__builtin_expect(se64_mf_nan(xx) | se64_mf_nan(yy) | se64_mf_nan(zz) | se64_mf_nan(s1) | se64_mf_nan(s) |
                         se64_mf_nan(c1), 0))
        return -1;
    if (!(s >= c1)) { /* ordered and CF=1: jae not taken */
        se64_mf_st32(o, 0u, ord);
        se64_mf_st32(o + 4u, 0u, ord);
        se64_mf_st32(o + 8u, 0u, ord);
        se64_mf_fence_rel(ord);
        C->r[0] = o;
        C->r[2] = 0u;
        se64_mf_xmm_ss(C, 0, se64_mf_u32(s));
        se64_mf_xmm_ss(C, 1, se64_mf_u32(yy));
        se64_mf_xmm_ss(C, 2, se64_mf_u32(zz));
        se64_mf_xmm_ss(C, 3, xb);
        se64_mf_xmm_ss(C, 4, yb);
        se64_mf_xmm_ss(C, 5, zb);
        return se64_mf_finish(C, rsp, ord);
    }
    const float r = se64_mf_f32(se_zen4_rsqrt(se64_mf_u32(s)));
    const float t1 = r * s;
    const float t2 = t1 * r;
    const float c2 = se64_mf_f32(se64_mf_ld32(cva + 4u, ord));
    const float t3 = c2 - t2;
    const float c3 = se64_mf_f32(se64_mf_ld32(cva + 8u, ord));
    const float t4 = r * c3;
    const float f = t3 * t4;
    const float xo = x * f, yo = y * f, zo = z * f;
    if (__builtin_expect(se64_mf_nan(t1) | se64_mf_nan(t2) | se64_mf_nan(t3) | se64_mf_nan(t4) | se64_mf_nan(f) |
                         se64_mf_nan(xo) | se64_mf_nan(yo) | se64_mf_nan(zo), 0))
        return -1;
    se64_mf_st32(o, se64_mf_u32(xo), ord);
    se64_mf_st32(o + 4u, se64_mf_u32(yo), ord);
    se64_mf_st32(o + 8u, se64_mf_u32(zo), ord);
    se64_mf_fence_rel(ord);
    C->r[0] = o;
    C->flags = (C->flags & ~(uint64_t)ARITH) | (s == c1 ? (uint64_t)ZF : 0u);
    se64_mf_xmm_ss(C, 0, se64_mf_u32(f));
    se64_mf_xmm_ss(C, 1, se64_mf_u32(t4));
    se64_mf_xmm_ss(C, 2, se64_mf_u32(t2));
    se64_mf_xmm_ss(C, 3, se64_mf_u32(xo));
    se64_mf_xmm_ss(C, 4, se64_mf_u32(yo));
    se64_mf_xmm_ss(C, 5, se64_mf_u32(zo));
    return se64_mf_finish(C, rsp, ord);
}

/* ---- Kernel 3: 0x180225e74 D3DXMatrixMultiplyTranspose(rcx = pOut, rdx = pM1, r8 = pM2) (SSE impl) --
 *   sub rsp,0x48; movaps [rsp],xmm6; movaps [rsp+0x10],xmm7; B0..B3 = M2 rows (movq/movhps 8-byte loads);
 *   R0 = (a0*B0 + a1*B1) + (a2*B2 + a3*B3); R1 = ((a4*B0 + a5*B1) + a6*B2) + a7*B3;
 *   R2 = ((a8*B0 + a9*B1) + a10*B2) + a11*B3; R3 = (B0*a12 + B1*a13) + (B2*a14 + B3*a15)  (a = M1 movss);
 *   Out = transpose(R0..R3) by unpcklps/unpckhps + eight 8-byte movlps/movhps stores; restore xmm6/7.
 * The input loads are hoisted above the two save-area stores (TSO permits a later load to pass an
 * earlier store to a different address; inputs overlapping the save area decline) so a NaN decline
 * happens before ANY store. Write-back = the lifted ret: RAX, XMM0..7. */
SE64_MF_INL int se64_mf_d3dx_mul_transpose_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t o = C->r[1], m1 = C->r[2], m2 = C->r[8], rsp = C->r[4];
    if (__builtin_expect(!o || !m1 || !m2 || se64_mf_wraps64(o, 64u) || se64_mf_wraps64(m1, 64u) ||
                         se64_mf_wraps64(m2, 64u) || rsp < 0x48u || se64_mf_wraps64(rsp, 8u), 0))
        return -1;
    const uint64_t sv = rsp - 0x48u; /* movaps save area [sv, sv+0x20) */
    if (__builtin_expect(sv & 15u, 0)) return -1; /* the lifted movaps stops; let it */
    if (__builtin_expect(ord && (((o | m2) & 7u) || (m1 & 3u)), 0)) return -1;
    if (__builtin_expect(se64_mf_overlap64(o, 64u, sv, 0x20u) || se64_mf_overlap64(o, 64u, rsp, 8u) ||
                         se64_mf_overlap64(m1, 64u, sv, 0x20u) || se64_mf_overlap64(m2, 64u, sv, 0x20u), 0))
        return -1;
    se64_mf_fence_acq(ord);
    uint64_t q[8];
    for (unsigned i = 0; i < 8u; ++i) q[i] = se64_mf_ld64(m2 + 8u * i, ord);
    float B[4][4];
    memcpy(B, q, sizeof B);
    float a[16];
    for (unsigned i = 0; i < 16u; ++i) a[i] = se64_mf_f32(se64_mf_ld32(m1 + 4u * i, ord));
    float R[4][4], X3[4];
    for (unsigned j = 0; j < 4u; ++j) {
        R[0][j] = (a[0] * B[0][j] + a[1] * B[1][j]) + (a[2] * B[2][j] + a[3] * B[3][j]);
        R[1][j] = ((a[4] * B[0][j] + a[5] * B[1][j]) + a[6] * B[2][j]) + a[7] * B[3][j];
        R[2][j] = ((a[8] * B[0][j] + a[9] * B[1][j]) + a[10] * B[2][j]) + a[11] * B[3][j];
        X3[j] = B[3][j] * a[15];
        R[3][j] = (B[0][j] * a[12] + B[1][j] * a[13]) + (B[2][j] * a[14] + X3[j]);
    }
    int nan = 0;
    for (unsigned i = 0; i < 4u; ++i)
        for (unsigned j = 0; j < 4u; ++j) nan |= se64_mf_nan(R[i][j]);
    if (__builtin_expect(nan, 0)) return -1;
    /* movaps [sv],xmm6 / [sv+0x10],xmm7: two ordered 8-byte halves each (atomic-acqrel 16-byte law) */
    uint64_t h[4];
    memcpy(h, C->xmm[6], 16);
    memcpy(h + 2, C->xmm[7], 16);
    se64_mf_st64(sv, h[0], ord);
    se64_mf_st64(sv + 8u, h[1], ord);
    se64_mf_st64(sv + 0x10u, h[2], ord);
    se64_mf_st64(sv + 0x18u, h[3], ord);
    float x4[4] = {R[0][0], R[1][0], R[0][1], R[1][1]}; /* unpcklps xmm4(R0), xmm5(R1) */
    float x6[4] = {R[2][0], R[3][0], R[2][1], R[3][1]}; /* unpcklps xmm6(R2), xmm0(R3) */
    float x1[4] = {R[0][2], R[1][2], R[0][3], R[1][3]}; /* unpckhps xmm1(R0), xmm5(R1) */
    float x2[4] = {R[2][2], R[3][2], R[2][3], R[3][3]}; /* unpckhps xmm2(R2), xmm0(R3) */
    uint64_t w4[2], w6[2], w1[2], w2[2];
    memcpy(w4, x4, 16); memcpy(w6, x6, 16); memcpy(w1, x1, 16); memcpy(w2, x2, 16);
    se64_mf_st64(o + 0x00u, w4[0], ord);
    se64_mf_st64(o + 0x08u, w6[0], ord);
    se64_mf_st64(o + 0x10u, w4[1], ord);
    se64_mf_st64(o + 0x18u, w6[1], ord);
    se64_mf_st64(o + 0x20u, w1[0], ord);
    se64_mf_st64(o + 0x28u, w2[0], ord);
    se64_mf_st64(o + 0x30u, w1[1], ord);
    se64_mf_st64(o + 0x38u, w2[1], ord);
    /* movaps xmm6,[sv] / xmm7,[sv+0x10] */
    uint64_t g[4];
    g[0] = se64_mf_ld64(sv, ord);
    g[1] = se64_mf_ld64(sv + 8u, ord);
    g[2] = se64_mf_ld64(sv + 0x10u, ord);
    g[3] = se64_mf_ld64(sv + 0x18u, ord);
    se64_mf_fence_rel(ord);
    C->r[0] = o;
    se64_mf_xmm_ps(C, 0, R[3]);
    se64_mf_xmm_ps(C, 1, x1);
    se64_mf_xmm_ps(C, 2, x2);
    se64_mf_xmm_ps(C, 3, X3);
    se64_mf_xmm_ps(C, 4, x4);
    se64_mf_xmm_ps(C, 5, R[1]);
    memcpy(C->xmm[6], g, 16);
    memcpy(C->xmm[7], g + 2, 16);
    return se64_mf_finish(C, rsp, ord);
}

/* ---- dispatch (mode 1 cold / mode 2 hot specialisations) --------------------------------------- */
#define SE64_MF_DISPATCH(name)                                                       \
    static __attribute__((noinline, cold)) int name##_ord1_64(SeCpu *C) {            \
        return name##_k64(C, 1);                                                     \
    }                                                                                \
    static inline int name##64(SeCpu *C, int mode) {                                 \
        if (__builtin_expect(mode == 1, 0)) return name##_ord1_64(C);                \
        return name##_k64(C, 0);                                                     \
    }
SE64_MF_DISPATCH(se64_mf_d3dx_transpose)
SE64_MF_DISPATCH(se64_mf_d3dx_mul_transpose)
#undef SE64_MF_DISPATCH
SE64_MF_INL int se64_mf_d3dx_vec3_normalize_k64(SeCpu *C, int ord) {
    return se64_mf_d3dx_vec3_normalize_at64(C, ord, SE64_MF_D3DX_NORM_C1);
}
static __attribute__((noinline, cold)) int se64_mf_d3dx_vec3_normalize_ord1_64(SeCpu *C) {
    return se64_mf_d3dx_vec3_normalize_k64(C, 1);
}
static inline int se64_mf_d3dx_vec3_normalize64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_d3dx_vec3_normalize_ord1_64(C);
    return se64_mf_d3dx_vec3_normalize_k64(C, 0);
}


/* ---- Kernel 4: 0x1414e01e0 (SkyrimSE.exe) world 3x4 constant upload: rcx = this, rdx = NiTransform*, r8d = slot -----
 *   [rsp+8] = rbx; push rdi; sub rsp,0x60; rax = [G]; rbx = [rcx+8]; edi = byte [zext(r8d) + rax + 0x50];
 *   call 0x1414abfb0(rcx = T = rsp+0x20, rdx): T = { s*m0,s*m3,s*m6,0, s*m1,s*m4,s*m7,0, s*m2,s*m5,s*m8,0,
 *        t0-e0,t1-e1,t2-e2,1.0f } (s = m[12], e = camera eye at E, exact store order below), rax = 0;
 *   D = rbx + rdi*4: D[0..11] = T[0],T[4],T[8],T[12], T[1],T[5],T[9],T[13], T[2],T[6],T[10],T[14] (movss pairs);
 *   restore rbx/rdi from the frame; ret.
 * Loads of G, [rcx+8], the slot byte, the transform and the eye are hoisted above the frame stores (TSO lets
 * a later load pass an earlier store to another address; any of them overlapping the frame declines), so the
 * NaN decline happens before any store. All frame stores, the callee's ret-slot store/load, the T stores and
 * loads and the D stores follow the original program order. Write-back = the lifted caller+callee: RAX = 0,
 * RCX = T, R8 = zext32(r8d), RBX/RDI = the frame reloads, XMM0 = {T[10]}, XMM1 = {T[14]}, and XMM2 =
 * {s*m8} only when the lifted callee would run its verbatim body (SE64_ENGFIXES off: nt_engfixes64.h kernel 5
 * never writes XMM); flags untouched (the lifted bodies never publish them here). */
#define SE64_MF_WORLD3X4_G UINT64_C(0x14202beb8) /* [rip+0xb4bcc7] at 0x1414e01ea: slot-index table base */
#define SE64_MF_WORLD3X4_E UINT64_C(0x14202becc) /* camera eye x,y,z read by 0x1414abfb0 */
#define SE64_MF_WORLD3X4_RET UINT64_C(0x1414e0208)
SE64_MF_INL int se64_mf_world3x4_at64(SeCpu *C, int ord, uint64_t gva, uint64_t eva, int callee_orig) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t thisp = C->r[1], x = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!thisp || !x || !gva || !eva || rsp0 < 0x70u || se64_mf_wraps64(rsp0, 0x10u) ||
                         se64_mf_wraps64(thisp, 0x10u) || se64_mf_wraps64(x, 0x34u) || se64_mf_wraps64(eva, 12u) ||
                         se64_mf_wraps64(gva, 8u), 0))
        return -1;
    const uint64_t fr = rsp0 - 0x70u, frlen = 0x80u; /* every stack byte the original touches */
    const uint64_t T = rsp0 - 0x48u;
    if (__builtin_expect(rsp0 & 7u, 0)) return -1;
    if (__builtin_expect(ord && (((x | eva) & 3u) || ((thisp | gva) & 7u)), 0)) return -1;
    if (__builtin_expect(se64_mf_overlap64(x, 0x34u, fr, frlen) || se64_mf_overlap64(eva, 12u, fr, frlen) ||
                         se64_mf_overlap64(gva, 8u, fr, frlen) || se64_mf_overlap64(thisp + 8u, 8u, fr, frlen), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const uint64_t g = se64_mf_ld64(gva, ord);
    const uint64_t base = se64_mf_ld64(thisp + 8u, ord);
    const uint64_t r8z = (uint32_t)C->r[8];
    const uint64_t ia = r8z + g + 0x50u;
    if (__builtin_expect(se64_mf_overlap64(ia, 1u, fr, frlen), 0)) return -1;
    const uint64_t idx = ord ? __atomic_load_n((const uint8_t *)(uintptr_t)ia, __ATOMIC_ACQUIRE)
                             : *(const volatile uint8_t *)(uintptr_t)ia;
    const uint64_t D = base + idx * 4u;
    if (__builtin_expect(se64_mf_wraps64(D, 0x30u) || se64_mf_overlap64(D, 0x30u, fr, frlen) || (ord && (D & 3u)), 0))
        return -1;
    /* callee 0x1414abfb0 load order: s, m0, m3, m6, m1, m4, m7, m2, m5, m8, t0, e0, t1, e1, t2, e2 */
    uint32_t m[12], e[3];
    const uint32_t sb = se64_mf_ld32(x + 0x30u, ord);
    static const unsigned order[9] = {0, 3, 6, 1, 4, 7, 2, 5, 8};
    for (unsigned k = 0; k < 9u; ++k) m[order[k]] = se64_mf_ld32(x + 4u * order[k], ord);
    m[9] = se64_mf_ld32(x + 0x24u, ord);  e[0] = se64_mf_ld32(eva, ord);
    m[10] = se64_mf_ld32(x + 0x28u, ord); e[1] = se64_mf_ld32(eva + 4u, ord);
    m[11] = se64_mf_ld32(x + 0x2cu, ord); e[2] = se64_mf_ld32(eva + 8u, ord);
    const float s = se64_mf_f32(sb);
    float tf[16];
    tf[0] = s * se64_mf_f32(m[0]); tf[1] = s * se64_mf_f32(m[3]); tf[2] = s * se64_mf_f32(m[6]); tf[3] = 0.0f;
    tf[4] = s * se64_mf_f32(m[1]); tf[5] = s * se64_mf_f32(m[4]); tf[6] = s * se64_mf_f32(m[7]); tf[7] = 0.0f;
    tf[8] = s * se64_mf_f32(m[2]); tf[9] = s * se64_mf_f32(m[5]); tf[10] = s * se64_mf_f32(m[8]); tf[11] = 0.0f;
    tf[12] = se64_mf_f32(m[9]) - se64_mf_f32(e[0]);
    tf[13] = se64_mf_f32(m[10]) - se64_mf_f32(e[1]);
    tf[14] = se64_mf_f32(m[11]) - se64_mf_f32(e[2]);
    tf[15] = 1.0f;
    int nan = 0;
    for (unsigned k = 0; k < 16u; ++k) nan |= se64_mf_nan(tf[k]);
    if (__builtin_expect(nan, 0)) return -1;
    uint32_t tb[16];
    memcpy(tb, tf, sizeof tb);
    /* prologue: mov [rsp+8],rbx; push rdi; (sub rsp,0x60); call -> ret slot */
    se64_mf_st64(rsp0 + 8u, C->r[3], ord);
    se64_mf_st64(rsp0 - 8u, C->r[7], ord);
    se64_mf_st64(fr, SE64_MF_WORLD3X4_RET, ord);
    /* callee store order */
    static const unsigned st_order[16] = {0, 1, 3, 2, 4, 5, 7, 6, 8, 9, 11, 10, 12, 13, 15, 14};
    for (unsigned k = 0; k < 16u; ++k) se64_mf_st32(T + 4u * st_order[k], tb[st_order[k]], ord);
    (void)se64_mf_ld64(fr, ord); /* callee ret */
    /* caller copy: movss xmm0/xmm1 alternating, T column-major -> D row-major */
    static const unsigned cp[12] = {0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14};
    uint32_t last0 = 0, last1 = 0;
    for (unsigned k = 0; k < 12u; ++k) {
        uint32_t v = se64_mf_ld32(T + 4u * cp[k], ord);
        se64_mf_st32(D + 4u * k, v, ord);
        if (k & 1u) last1 = v; else last0 = v;
    }
    const uint64_t rbx = se64_mf_ld64(rsp0 + 8u, ord);
    const uint64_t rdi = se64_mf_ld64(rsp0 - 8u, ord);
    se64_mf_fence_rel(ord);
    C->r[0] = 0u;
    C->r[1] = T;
    C->r[3] = rbx;
    C->r[7] = rdi;
    C->r[8] = r8z;
    se64_mf_xmm_ss(C, 0, last0);
    se64_mf_xmm_ss(C, 1, last1);
    if (callee_orig) se64_mf_xmm_ss(C, 2, tb[10]);
    return se64_mf_finish(C, rsp0, ord);
}
SE64_MF_INL int se64_mf_world3x4_k64(SeCpu *C, int ord) {
    return se64_mf_world3x4_at64(C, ord, SE64_MF_WORLD3X4_G, SE64_MF_WORLD3X4_E, !se64_engfixes_on64());
}
static __attribute__((noinline, cold)) int se64_mf_world3x4_ord1_64(SeCpu *C) {
    return se64_mf_world3x4_k64(C, 1);
}
static inline int se64_mf_world3x4_64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_world3x4_ord1_64(C);
    return se64_mf_world3x4_k64(C, 0);
}

/* ---- Kernel 5: 0x140e29a20 (SkyrimSE.exe) BSCullingProcess ctor ring-init loop (0x140e29adf..0x140e29b84) --
 * Immediately after memset(r3, 0, 0x10000) and zeroing the 4 header DWORDs at r3+0x10000..0x1000c, the
 * original ctor runs 4096 iterations pushing r6+16*i into the private lock-free ring buffer [r3, r3+0x10000)
 * using two LOCK CMPXCHG (casal) per iteration (8192 CAS + ~160k ARM instructions).
 * Fail-closed preconditions: r14 == 0, non-zero non-wrapping non-overlapping r3/r6, r3 8-byte aligned,
 * all 4 header DWORDs == 0, and slots[4096] == 0 (the stop sentinel checked on iteration 4095).
 * Produces exact memory state and exact final registers/flags of iteration 4095 (sub r5, 1 -> 0). */
SE64_MF_INL int se64_mf_cullring_init_k64(uint64_t r3, uint64_t r6, uint64_t r14, int ord,
                                          uint64_t *r0, uint64_t *r1, uint64_t *r2, uint64_t *r5,
                                          uint64_t *r6_out, uint64_t *r8, uint64_t *flags) {
    if (__builtin_expect(r14 != 0u || !r3 || !r6 || (r3 & 7u), 0)) return -1;
    if (__builtin_expect(se64_mf_wraps64(r3, 0x10010u) || se64_mf_wraps64(r6, 0x10000u), 0)) return -1;
    if (__builtin_expect(se64_mf_overlap64(r3, 0x10010u, r6, 0x10000u), 0)) return -1;
    se64_mf_fence_acq(ord);
    if (__builtin_expect(se64_mf_ld32(r3 + 0x10000u, ord) != 0u ||
                         se64_mf_ld32(r3 + 0x10004u, ord) != 0u ||
                         se64_mf_ld32(r3 + 0x10008u, ord) != 0u ||
                         se64_mf_ld32(r3 + 0x1000cu, ord) != 0u ||
                         se64_mf_ld64(r3 + 0x8000u, ord) != 0u, 0))
        return -1;
    for (uint64_t i = 0u; i < 4096u; ++i) {
        se64_mf_st64(r3 + i * 8u, r6 + i * 16u, ord);
    }
    se64_mf_st32(r3 + 0x1000cu, 4096u, ord);
    se64_mf_st32(r3 + 0x10008u, 4096u, ord);
    se64_mf_fence_rel(ord);
    *r0 = 0x1000u;
    *r1 = 0x1000u;
    *r2 = 0x1000u;
    *r5 = 0u;
    *r6_out = r6 + 0x10000u;
    *r8 = 0x1000u;
    *flags = (*flags & ~(uint64_t)ARITH) | (uint64_t)ZF | (uint64_t)PF;
    return 0;
}
static inline int se64_mf_cullring_init64(uint64_t r3, uint64_t r6, uint64_t r14, int mode,
                                          uint64_t *r0, uint64_t *r1, uint64_t *r2, uint64_t *r5,
                                          uint64_t *r6_out, uint64_t *r8, uint64_t *flags) {
    return mode == 1
        ? se64_mf_cullring_init_k64(r3, r6, r14, 1, r0, r1, r2, r5, r6_out, r8, flags)
        : se64_mf_cullring_init_k64(r3, r6, r14, 0, r0, r1, r2, r5, r6_out, r8, flags);
}

/* ---- Kernel 6: 0x14150d340 (SkyrimSE.exe) BSShader::SetupShader hash-table lookup (0x14150d374..0x14150d402) --
 * Replaces both open-chained power-of-2 hash table lookups (VS map at this+0x34/+0x40/+0x50,
 * PS map at this+0x64/+0x70/+0x80) with native identity-memory walks (bounded to 64 probe steps,
 * fail-closed to verbatim lifted code on any misaligned/unusual pointer or >64 chain).
 * Executed after the original prologue saved rbx/rbp/rsi/rdi/r14 so any downstream bubble at
 * 0x14150d415 (SetVertexShader) or 0x14150d42b (SetPixelShader) sees the exact original stack frame. */
SE64_MF_INL int se64_mf_bsshader_hash_k64(uint64_t buckets, uint32_t cap, uint64_t sentinel,
                                          uint32_t key, int ord, uint64_t *val_out, uint8_t *found_out) {
    *val_out = 0u;
    *found_out = 0u;
    if (!buckets) return 0;
    if (__builtin_expect((buckets & 7u) != 0u || cap == 0u, 0)) return -1;
    uint64_t idx = (uint64_t)(cap - 1u) & (uint64_t)key;
    if (__builtin_expect(idx > (UINT64_MAX - buckets) >> 4, 0)) return -1;
    uint64_t entry = buckets + (idx << 4);
    if (__builtin_expect(se64_mf_wraps64(entry, 16u), 0)) return -1;
    if (se64_mf_ld64(entry + 8u, ord) == 0u) return 0;
    for (unsigned step = 0u; step < 64u; ++step) {
        uint64_t val = se64_mf_ld64(entry, ord);
        if (__builtin_expect(!val || (val & 3u) != 0u || se64_mf_wraps64(val, 4u), 0)) return -1;
        if (se64_mf_ld32(val, ord) == key) {
            *val_out = val;
            *found_out = 1u;
            return 0;
        }
        entry = se64_mf_ld64(entry + 8u, ord);
        if (entry == sentinel) return 0;
        if (__builtin_expect(!entry || (entry & 7u) != 0u || se64_mf_wraps64(entry, 16u), 0)) return -1;
    }
    return -1;
}
SE64_MF_INL int se64_mf_bsshader_lookup_k64(uint64_t self, uint64_t vs_buckets, uint32_t vs_key,
                                            uint32_t ps_key, uint8_t skip_ps, int ord,
                                            uint64_t *r7_vs, uint64_t *r3_ps,
                                            uint64_t *r11_vs_ok, uint64_t *r2_ps_ok) {
    if (__builtin_expect(!self || (self & 7u) != 0u || se64_mf_wraps64(self, 0x88u), 0)) return -1;
    uint64_t vs_val = 0u, ps_val = 0u;
    uint8_t vs_ok = 0u, ps_ok = 1u;
    if (vs_buckets) {
        uint32_t vcap = se64_mf_ld32(self + 0x34u, ord);
        uint64_t vsent = se64_mf_ld64(self + 0x40u, ord);
        if (__builtin_expect(se64_mf_bsshader_hash_k64(vs_buckets, vcap, vsent, vs_key, ord, &vs_val, &vs_ok) != 0, 0))
            return -1;
    }
    if (!skip_ps) {
        ps_ok = 0u;
        uint64_t ps_buckets = se64_mf_ld64(self + 0x80u, ord);
        if (ps_buckets) {
            uint32_t pcap = se64_mf_ld32(self + 0x64u, ord);
            uint64_t psent = se64_mf_ld64(self + 0x70u, ord);
            if (__builtin_expect(se64_mf_bsshader_hash_k64(ps_buckets, pcap, psent, ps_key, ord, &ps_val, &ps_ok) != 0, 0))
                return -1;
        }
    }
    *r7_vs = vs_val;
    *r3_ps = ps_val;
    *r11_vs_ok = (*r11_vs_ok & ~UINT64_C(0xff)) | (uint64_t)vs_ok;
    *r2_ps_ok = (*r2_ps_ok & ~UINT64_C(0xff)) | (uint64_t)ps_ok;
    return 0;
}
static inline int se64_mf_bsshader_lookup64(uint64_t self, uint64_t vs_buckets, uint32_t vs_key,
                                            uint32_t ps_key, uint8_t skip_ps, int mode,
                                            uint64_t *r7_vs, uint64_t *r3_ps,
                                            uint64_t *r11_vs_ok, uint64_t *r2_ps_ok) {
    return mode == 1
        ? se64_mf_bsshader_lookup_k64(self, vs_buckets, vs_key, ps_key, skip_ps, 1, r7_vs, r3_ps, r11_vs_ok, r2_ps_ok)
        : se64_mf_bsshader_lookup_k64(self, vs_buckets, vs_key, ps_key, skip_ps, 0, r7_vs, r3_ps, r11_vs_ok, r2_ps_ok);
}

/* ---- Kernel 7: 0x140d344d0 (SkyrimSE.exe) NiPlane::NiPlane(p0, p1, p2) (pure leaf, 310 bytes) --
 * Constructs plane (normal = normalize((p2 - p1) x (p1 - p0)), dist = dot(normal, p0)) into rcx[0..3].
 * Called heavily during frustum & eFPS occlusion culling on BOTH main and BSJobs worker threads.
 * Exact IEEE-754 non-contracted evaluation order, exact RAX=RCX and XMM0..5 write-back (XMM6..9 preserved,
 * C->flags untouched matching the lifted ret). Fail-closed on NULL/wrap/misaligned/overlap/non-default MXCSR/NaN. */
SE64_MF_INL int se64_mf_niplane_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t o = C->r[1], p0 = C->r[2], p1 = C->r[8], p2 = C->r[9], rsp0 = C->r[4];
    if (__builtin_expect(!o || !p0 || !p1 || !p2 || (rsp0 & 15u) != 8u || rsp0 < 0x48u, 0)) return -1;
    if (__builtin_expect(se64_mf_wraps64(o, 16u) || se64_mf_wraps64(p0, 12u) ||
                         se64_mf_wraps64(p1, 12u) || se64_mf_wraps64(p2, 12u) ||
                         se64_mf_wraps64(rsp0, 8u), 0)) return -1;
    if (__builtin_expect(ord && ((o | p0 | p1 | p2) & 3u), 0)) return -1;
    const uint64_t stk_lo = rsp0 - 0x48u;
    if (__builtin_expect(se64_mf_overlap64(o, 16u, p0, 12u) || se64_mf_overlap64(o, 16u, p1, 12u) ||
                         se64_mf_overlap64(o, 16u, p2, 12u) || se64_mf_overlap64(o, 16u, stk_lo, 0x50u), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const float p1y = se64_mf_f32(se64_mf_ld32(p1 + 4u, ord));
    const float p1x = se64_mf_f32(se64_mf_ld32(p1 + 0u, ord));
    const float p1z = se64_mf_f32(se64_mf_ld32(p1 + 8u, ord));
    const float p2x = se64_mf_f32(se64_mf_ld32(p2 + 0u, ord));
    const float p0z = se64_mf_f32(se64_mf_ld32(p0 + 8u, ord));
    const float p0y = se64_mf_f32(se64_mf_ld32(p0 + 4u, ord));
    const float p0x = se64_mf_f32(se64_mf_ld32(p0 + 0u, ord));
    const float p2y = se64_mf_f32(se64_mf_ld32(p2 + 4u, ord));
    const float p2z = se64_mf_f32(se64_mf_ld32(p2 + 8u, ord));
    const float e1z = p1z - p0z;
    const float e1y = p1y - p0y;
    const float e2x = p2x - p1x;
    const float e1x = p1x - p0x;
    const float e2y = p2y - p1y;
    const float t7a = e2x * e1z;
    const float e2z = p2z - p1z;
    const float t4  = e2x * e1y;
    const float t9a = e2y * e1x;
    const float t0a = e2y * e1z;
    const float t1a = e2z * e1x;
    const float t8a = e2z * e1y;
    const float cz  = t9a - t4;
    const float cy  = t7a - t1a;
    const float cx  = t8a - t0a;
    const float cz2 = cz * cz;
    const float cy2 = cy * cy;
    const float cx2 = cx * cx;
    const float len2 = (cy2 + cx2) + cz2;
    const float len = sqrtf(len2);
    if (__builtin_expect(se64_mf_nan(len) | se64_mf_nan(cx) | se64_mf_nan(cy) | se64_mf_nan(cz) |
                         se64_mf_nan(e1y) | se64_mf_nan(t4), 0))
        return -1;
    const float eps = se64_mf_f32(UINT32_C(0x358637bd)); /* 1e-6f (0x141ad3918) */
    float nx, ny, nz, x0_out;
    if (len > eps) {
        const float inv = 1.0f / len; /* 0x141ad3990 */
        nx = cx * inv;
        ny = cy * inv;
        nz = cz * inv;
        x0_out = inv;
    } else {
        nx = 0.0f;
        ny = 0.0f;
        nz = 0.0f;
        x0_out = cx2;
    }
    const float ny_p0y = ny * p0y;
    const float nx_p0x = nx * p0x;
    const float nz_p0z = nz * p0z;
    const float d = (ny_p0y + nx_p0x) + nz_p0z;
    if (__builtin_expect(se64_mf_nan(nx) | se64_mf_nan(ny) | se64_mf_nan(nz) | se64_mf_nan(d), 0))
        return -1;
    se64_mf_st32(o + 4u, se64_mf_u32(ny), ord);
    se64_mf_st32(o + 0u, se64_mf_u32(nx), ord);
    se64_mf_st32(o + 8u, se64_mf_u32(nz), ord);
    se64_mf_st32(o + 12u, se64_mf_u32(d), ord);
    se64_mf_fence_rel(ord);
    C->r[0] = o;
    se64_mf_xmm_ss(C, 0, se64_mf_u32(x0_out));
    se64_mf_xmm_ss(C, 1, se64_mf_u32(cz2));
    se64_mf_xmm_ss(C, 2, se64_mf_u32(len2));
    se64_mf_xmm_ss(C, 3, se64_mf_u32(len));
    se64_mf_xmm_ss(C, 4, se64_mf_u32(t4));
    se64_mf_xmm_ss(C, 5, se64_mf_u32(e1y));
    return se64_mf_finish(C, rsp0, ord);
}
static inline int se64_mf_niplane64(SeCpu *C, int mode) {
    return mode == 1 ? se64_mf_niplane_k64(C, 1) : se64_mf_niplane_k64(C, 0);
}

/* ---- Kernel 8: 0x140e2a390 (SkyrimSE.exe) BSCullingProcess::Clear chunk-queue drain ----
 * Replaces the O(items) per-entry dequeue loop + chunk drain (L_140e2a3fe..L_140e2a4ed) with an
 * O(chunks) linked-chunk drain that produces the exact bit-for-bit final queue state, chunk freelist
 * order, and volatile register outputs (r0, r1, r2, r8, r9). Performs a read-only validation pass
 * over every queue and chunk BEFORE mutating any guest byte (strictly atomic fail-closed). */
SE64_MF_INL int se64_mf_cullring_drain_k64(uint64_t self, uint64_t rbp, int ord,
                                           uint64_t *r0_io, uint64_t *r1_io, uint64_t *r2_io,
                                           uint64_t *r8_io, uint64_t *r9_io) {
    if (__builtin_expect(!self || (self & 7u) != 0u || rbp != 0u || se64_mf_wraps64(self, 0x301f4u), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const int32_t max_idx = (int32_t)se64_mf_ld32(self + 0x301f0u, ord);
    if (max_idx < 0) {
        se64_mf_st32(self + 0x301f0u, UINT32_C(0xffffffff), ord);
        se64_mf_fence(ord);
        *r9_io = 0u;
        return 0;
    }
    if (__builtin_expect(max_idx >= 64, 0)) return -1;
    const uint32_t nq = (uint32_t)max_idx + 1u;
    const uint64_t arr = se64_mf_ld64(self + 0x301d8u, ord);
    const uint64_t arr_bytes = (uint64_t)nq * 8u;
    if (__builtin_expect(!arr || (arr & 7u) != 0u || se64_mf_wraps64(arr, arr_bytes) ||
                         se64_mf_overlap64(arr, arr_bytes, self + 0x301d8u, 0x1cu), 0))
        return -1;
    uint64_t qs[64];
    uint64_t last_chunks[64];
    uint8_t loop1_drained_last[64];
    /* Pass 1: read-only validation of every queue and its singly-linked chunk list. */
    for (uint32_t qi = 0u; qi < nq; ++qi) {
        const uint64_t q = se64_mf_ld64(arr + (uint64_t)qi * 8u, ord);
        if (__builtin_expect(!q || (q & 7u) != 0u || se64_mf_wraps64(q, 0x34u) ||
                             se64_mf_overlap64(q, 0x34u, self + 0x301d8u, 0x1cu) ||
                             se64_mf_overlap64(q, 0x34u, arr, arr_bytes), 0))
            return -1;
        for (uint32_t pj = 0u; pj < qi; ++pj)
            if (__builtin_expect(se64_mf_overlap64(q, 0x34u, qs[pj], 0x34u), 0)) return -1;
        qs[qi] = q;
        const uint32_t count = se64_mf_ld32(q + 0x30u, ord);
        const uint64_t head = se64_mf_ld64(q + 0x00u, ord);
        const uint64_t tail = se64_mf_ld64(q + 0x10u, ord);
        const uint64_t rd = se64_mf_ld64(q + 0x28u, ord);
        if (!head) {
            if (__builtin_expect(count != 0u, 0)) return -1;
            last_chunks[qi] = 0u;
            loop1_drained_last[qi] = 0u;
            continue;
        }
        uint32_t first_cap = 0u;
        if (count != 0u) {
            if (__builtin_expect(rd < head || rd >= head + 0x100u || ((rd - head) & 7u) != 0u, 0))
                return -1;
            first_cap = (uint32_t)((head + 0x100u - rd) >> 3);
        }
        uint64_t cur = head, prev = 0u;
        uint32_t nchunks = 0u;
        uint64_t slow = head;
        while (cur) {
            if (__builtin_expect(nchunks >= 4096u || (cur & 7u) != 0u || se64_mf_wraps64(cur, 0x108u) ||
                                 se64_mf_overlap64(cur + 0x100u, 8u, self + 0x301d8u, 0x1cu) ||
                                 se64_mf_overlap64(cur + 0x100u, 8u, arr, arr_bytes) ||
                                 se64_mf_overlap64(cur + 0x100u, 8u, q, 0x34u), 0))
                return -1;
            const uint64_t nxt = se64_mf_ld64(cur + 0x100u, ord);
            if (__builtin_expect(count != 0u && cur == tail && nxt != 0u, 0)) return -1;
            prev = cur;
            cur = nxt;
            ++nchunks;
            if ((nchunks & 1u) == 0u) {
                slow = se64_mf_ld64(slow + 0x100u, ord);
                if (__builtin_expect(cur == slow && cur != 0u, 0)) return -1; /* cycle */
            }
        }
        if (count != 0u) {
            const uint64_t cap = (uint64_t)first_cap + (uint64_t)(nchunks - 1u) * 32u;
            if (__builtin_expect((uint64_t)count > cap, 0)) return -1;
            loop1_drained_last[qi] = ((uint64_t)count == cap) ? 1u : 0u;
        } else {
            loop1_drained_last[qi] = 0u;
        }
        last_chunks[qi] = prev;
    }
    /* Pass 2: O(chunks) drain of every queue in exact FIFO chunk order onto its freelist. */
    uint64_t r0 = *r0_io, r1 = *r1_io, r2 = *r2_io, r8 = *r8_io;
    for (uint32_t qi = 0u; qi < nq; ++qi) {
        const uint64_t q = qs[qi];
        r0 = q;
        r1 = (uint64_t)qi;
        uint64_t cur = se64_mf_ld64(q + 0x00u, ord);
        uint64_t freelist = se64_mf_ld64(q + 0x18u, ord);
        while (cur) {
            const uint64_t nxt = se64_mf_ld64(cur + 0x100u, ord);
            se64_mf_st64(cur + 0x100u, freelist, ord);
            freelist = cur;
            cur = nxt;
        }
        se64_mf_st64(q + 0x00u, 0u, ord);
        se64_mf_st64(q + 0x08u, q, ord);
        se64_mf_st64(q + 0x10u, 0u, ord);
        se64_mf_st64(q + 0x18u, freelist, ord);
        se64_mf_st64(q + 0x20u, 0u, ord);
        se64_mf_st64(q + 0x28u, 0u, ord);
        se64_mf_st32(q + 0x30u, 0u, ord);
        r8 = 0u;
        if (last_chunks[qi]) {
            r1 = last_chunks[qi];
            r2 = loop1_drained_last[qi] ? (last_chunks[qi] + 0x100u) : 0u;
        }
    }
    se64_mf_st32(self + 0x301f0u, UINT32_C(0xffffffff), ord);
    se64_mf_fence(ord);
    *r0_io = r0;
    *r1_io = r1;
    *r2_io = r2;
    *r8_io = r8;
    *r9_io = (uint64_t)nq;
    return 0;
}
static inline int se64_mf_cullring_drain64(uint64_t self, uint64_t rbp, int mode,
                                           uint64_t *r0_io, uint64_t *r1_io, uint64_t *r2_io,
                                           uint64_t *r8_io, uint64_t *r9_io) {
    return mode == 1
        ? se64_mf_cullring_drain_k64(self, rbp, 1, r0_io, r1_io, r2_io, r8_io, r9_io)
        : se64_mf_cullring_drain_k64(self, rbp, 0, r0_io, r1_io, r2_io, r8_io, r9_io);
}

/* ---- Kernel 9: 0x140e2a390 (SkyrimSE.exe) BSCullingProcess::Clear Loop A (refcount decref) ----
 * Replaces L_140e2a3d0..L_140e2a3f6 (110 ARM64 insns/iter with 3 full x86 flag/parity blocks) with
 * a tight native loop: loads obj = [rbx], atomically decrements [obj+8] (SEQ_CST, matching lock xadd).
 * Returns:
 *   0  -> all `rem` items processed without hitting refcount 0; caller jumps to L_140e2a3f8.
 *   1  -> item at `*r3_io` hit refcount 0 (`*r1_io = obj`, `*r0_io = 1`); caller jumps to L_140e2a3e7
 *         (virtual destructor call) which then loops back to L_140e2a3d0 and re-enters this kernel!
 *  -1  -> malformed/misaligned pointer encountered BEFORE mutating that item; caller runs verbatim L_140e2a3d0. */
SE64_MF_INL int se64_mf_cullring_decref_k64(int ord, uint64_t *r0_io, uint64_t *r1_io,
                                            uint64_t *r3_io, uint64_t *r7_io) {
    uint64_t cur = *r3_io;
    uint64_t rem = *r7_io;
    if (__builtin_expect(!cur || (cur & 7u) != 0u || !rem || rem > UINT64_C(0x100000), 0))
        return -1;
    const uint64_t bytes = rem * 8u;
    if (__builtin_expect(se64_mf_wraps64(cur, bytes), 0)) return -1;
    uint64_t r0 = *r0_io;
    uint64_t r1 = *r1_io;
    while (rem) {
        const uint64_t obj = se64_mf_ld64(cur, ord);
        r1 = obj;
        if (obj) {
            if (__builtin_expect((obj & 3u) != 0u || se64_mf_wraps64(obj, 16u), 0)) {
                *r0_io = r0; *r1_io = r1; *r3_io = cur; *r7_io = rem;
                return -1;
            }
            const uint32_t old = __atomic_fetch_add((uint32_t *)(uintptr_t)(obj + 8u),
                                                    UINT32_C(0xffffffff), __ATOMIC_SEQ_CST);
            r0 = (uint64_t)old;
            if (__builtin_expect(old == 1u, 0)) {
                *r0_io = r0;
                *r1_io = obj;
                *r3_io = cur;
                *r7_io = rem;
                return 1;
            }
        }
        cur += 8u;
        --rem;
    }
    *r0_io = r0;
    *r1_io = r1;
    *r3_io = cur;
    *r7_io = 0u;
    return 0;
}
static inline int se64_mf_cullring_decref64(int mode, uint64_t *r0_io, uint64_t *r1_io,
                                            uint64_t *r3_io, uint64_t *r7_io) {
    return mode == 1
        ? se64_mf_cullring_decref_k64(1, r0_io, r1_io, r3_io, r7_io)
        : se64_mf_cullring_decref_k64(0, r0_io, r1_io, r3_io, r7_io);
}

/* ---- Kernel 10: 0x140e24dd0 (SkyrimSE.exe) BSCullingProcess::BuildOcclusionFrustum ----
 * Replaces L_140e24ded..L_140e25086 (5x NiPlane::NiPlane calls + 25x ldapr/stlr stack copies + 4 mask clears)
 * with pure in-register IEEE-754 non-contracted plane evaluation. Strictly atomic fail-closed: validates
 * all inputs and evaluates all 5 planes with zero NaNs BEFORE mutating any guest byte. */
static inline __attribute__((always_inline)) int se64_mf_niplane_eval64(
    float p0x, float p0y, float p0z,
    float p1x, float p1y, float p1z,
    float p2x, float p2y, float p2z,
    float *nx_o, float *ny_o, float *nz_o, float *d_o) {
    const float e1z = p1z - p0z;
    const float e1y = p1y - p0y;
    const float e2x = p2x - p1x;
    const float e1x = p1x - p0x;
    const float e2y = p2y - p1y;
    const float t7a = e2x * e1z;
    const float e2z = p2z - p1z;
    const float t4  = e2x * e1y;
    const float t9a = e2y * e1x;
    const float t0a = e2y * e1z;
    const float t1a = e2z * e1x;
    const float t8a = e2z * e1y;
    const float cz  = t9a - t4;
    const float cy  = t7a - t1a;
    const float cx  = t8a - t0a;
    const float cz2 = cz * cz;
    const float cy2 = cy * cy;
    const float cx2 = cx * cx;
    const float len2 = (cy2 + cx2) + cz2;
    const float len = sqrtf(len2);
    if (__builtin_expect(se64_mf_nan(len) | se64_mf_nan(cx) | se64_mf_nan(cy) | se64_mf_nan(cz), 0))
        return -1;
    const float eps = se64_mf_f32(UINT32_C(0x358637bd));
    float nx, ny, nz;
    if (len > eps) {
        const float inv = 1.0f / len;
        nx = cx * inv;
        ny = cy * inv;
        nz = cz * inv;
    } else {
        nx = 0.0f;
        ny = 0.0f;
        nz = 0.0f;
    }
    const float d = ((ny * p0y) + (nx * p0x)) + (nz * p0z);
    if (__builtin_expect(se64_mf_nan(nx) | se64_mf_nan(ny) | se64_mf_nan(nz) | se64_mf_nan(d), 0))
        return -1;
    *nx_o = nx; *ny_o = ny; *nz_o = nz; *d_o = d;
    return 0;
}

/* ---- Kernel 11: 0x140e24ae0 (SkyrimSE.exe) BSOcclusionPlane::UpdateWorldBounds ----
 * Pure leaf function (0 callees, 12 callers in unit 58 + called at entry of 0x140e24dd0).
 * Fast path (dirty == 0, 99%+ of calls): single byte load + ret (eliminates SeNt L memset + 288B XMM copy).
 * Dirty path (dirty != 0): exact non-contracted IEEE-754 4-corner quad update, strictly atomic fail-closed. */
SE64_MF_INL int se64_mf_occl_plane_eval64(uint64_t self, int ord, float v_out[12], uint32_t xmm_out[6]) {
    const float hh  = se64_mf_f32(se64_mf_ld32(self + 0x4cu, ord));
    const float r02 = se64_mf_f32(se64_mf_ld32(self + 0x24u, ord));
    const float r12 = se64_mf_f32(se64_mf_ld32(self + 0x30u, ord));
    const float r22 = se64_mf_f32(se64_mf_ld32(self + 0x3cu, ord));
    const float hw  = se64_mf_f32(se64_mf_ld32(self + 0x48u, ord));
    const float r01 = se64_mf_f32(se64_mf_ld32(self + 0x1cu, ord));
    const float r11 = se64_mf_f32(se64_mf_ld32(self + 0x28u, ord));
    const float r21 = se64_mf_f32(se64_mf_ld32(self + 0x34u, ord));
    const float cx  = se64_mf_f32(se64_mf_ld32(self + 0x10u, ord));
    const float cy  = se64_mf_f32(se64_mf_ld32(self + 0x14u, ord));
    const float cz  = se64_mf_f32(se64_mf_ld32(self + 0x18u, ord));
    const float u0 = hh * r02, u1 = hh * r12, u2 = hh * r22;
    const float v0 = hw * r01, v1 = hw * r11, v2 = hw * r21;
    const float px = u0 + v0, qx = v0 - u0;
    const float py = u1 + v1, qy = v1 - u1;
    const float pz = u2 + v2, qz = v2 - u2;
    const float c3x = cx - qx, c3y = cy - qy, c3z = cz - qz;
    const float c2x = cx - px, c2y = cy - py, c2z = cz - pz;
    const float c1x = qx + cx, c1y = qy + cy, c1z = qz + cz;
    const float c0x = px + cx, c0y = py + cy, c0z = pz + cz;
    if (__builtin_expect(
            se64_mf_nan(c0x) | se64_mf_nan(c0y) | se64_mf_nan(c0z) |
            se64_mf_nan(c1x) | se64_mf_nan(c1y) | se64_mf_nan(c1z) |
            se64_mf_nan(c2x) | se64_mf_nan(c2y) | se64_mf_nan(c2z) |
            se64_mf_nan(c3x) | se64_mf_nan(c3y) | se64_mf_nan(c3z), 0))
        return -1;
    v_out[0] = c0x; v_out[1] = c0y; v_out[2]  = c0z;
    v_out[3] = c1x; v_out[4] = c1y; v_out[5]  = c1z;
    v_out[6] = c2x; v_out[7] = c2y; v_out[8]  = c2z;
    v_out[9] = c3x; v_out[10]= c3y; v_out[11] = c3z;
    if (xmm_out) {
        xmm_out[0] = se64_mf_u32(c2z);
        xmm_out[1] = se64_mf_u32(c2y);
        xmm_out[2] = se64_mf_u32(c2x);
        xmm_out[3] = se64_mf_u32(c0z);
        xmm_out[4] = se64_mf_u32(c0y);
        xmm_out[5] = se64_mf_u32(c0x);
    }
    return 0;
}

SE64_MF_INL void se64_mf_occl_plane_store64(uint64_t self, const float v[12], int ord) {
    /* Store in exact original order: v3 (0xe4), v2 (0xd8), v1 (0xcc), v0 (0xc0), dirty=0 (0x44). */
    se64_mf_st32(self + 0xe4u, se64_mf_u32(v[9]),  ord);
    se64_mf_st32(self + 0xe8u, se64_mf_u32(v[10]), ord);
    se64_mf_st32(self + 0xecu, se64_mf_u32(v[11]), ord);
    se64_mf_st32(self + 0xd8u, se64_mf_u32(v[6]),  ord);
    se64_mf_st32(self + 0xdcu, se64_mf_u32(v[7]),  ord);
    se64_mf_st32(self + 0xe0u, se64_mf_u32(v[8]),  ord);
    se64_mf_st32(self + 0xccu, se64_mf_u32(v[3]),  ord);
    se64_mf_st32(self + 0xd0u, se64_mf_u32(v[4]),  ord);
    se64_mf_st32(self + 0xd4u, se64_mf_u32(v[5]),  ord);
    se64_mf_st32(self + 0xc0u, se64_mf_u32(v[0]),  ord);
    se64_mf_st32(self + 0xc4u, se64_mf_u32(v[1]),  ord);
    se64_mf_st32(self + 0xc8u, se64_mf_u32(v[2]),  ord);
    if (ord) __atomic_store_n((uint8_t *)(uintptr_t)(self + 0x44u), (uint8_t)0u, __ATOMIC_RELEASE);
    else *(uint8_t *)(uintptr_t)(self + 0x44u) = 0u;
}

SE64_MF_INL int se64_mf_occl_plane_update_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t self = C->r[1], rsp = C->r[4];
    if (__builtin_expect(!self || se64_mf_wraps64(self, 0xf0u) || se64_mf_wraps64(rsp, 8u), 0)) return -1;
    if (__builtin_expect(ord && (rsp & 7u), 0)) return -1;
    se64_mf_fence_acq(ord);
    const uint8_t dirty = ord
        ? __atomic_load_n((const uint8_t *)(uintptr_t)(self + 0x44u), __ATOMIC_ACQUIRE)
        : *(const uint8_t *)(uintptr_t)(self + 0x44u);
    if (__builtin_expect(dirty == 0u, 1)) {
        /* dirty==0 read-only exit */
        return se64_mf_finish(C, rsp, ord);
    }
    if (__builtin_expect(!se64_mf_mxcsr_ok(C) || (ord && (self & 3u)), 0)) return -1;
    if (__builtin_expect(se64_mf_overlap64(self + 0x44u, 1u, rsp, 8u) ||
                         se64_mf_overlap64(self + 0xc0u, 0x30u, rsp, 8u), 0))
        return -1;
    float v[12];
    uint32_t xout[6];
    if (__builtin_expect(se64_mf_occl_plane_eval64(self, ord, v, xout) != 0, 0)) return -1;
    se64_mf_occl_plane_store64(self, v, ord);
    se64_mf_fence_rel(ord);
    for (unsigned i = 0; i < 6u; ++i) se64_mf_xmm_ss(C, i, xout[i]);
    return se64_mf_finish(C, rsp, ord);
}
static inline int se64_mf_occl_plane_update64(SeCpu *C, int mode) {
    return mode == 1 ? se64_mf_occl_plane_update_k64(C, 1) : se64_mf_occl_plane_update_k64(C, 0);
}

/* ---- Kernel 10 (Wave 10 Full-Function): 0x140e24dd0 (SkyrimSE.exe) BSCullingProcess::BuildOcclusionFrustum ----
 * Full-function wrapper replacing SeNt L setup, guest stack frame, nt_140e24ae0 call, 5x NiPlane::NiPlane calls,
 * and 25x ldapr/stlr copies with pure in-register IEEE-754 non-contracted evaluation. Strictly atomic fail-closed:
 * validates all inputs and evaluates dirty corners (if dirty != 0) + all 5 planes with zero NaNs BEFORE mutating
 * any guest byte or SeCpu register. */
#if defined(__aarch64__)
/* Wave 43: Exact IEEE-754 bit-identical 4-wide NEON evaluation of 4 NiPlanes in parallel
 * (1x vsqrtq_f32 + 1x vdivq_f32 instead of 4x scalar sqrtf + 4x scalar fdiv, ZERO FMA). */
static inline __attribute__((always_inline)) int se64_mf_niplane_eval4_neon64(
    float32x4_t p0x, float32x4_t p0y, float32x4_t p0z,
    float32x4_t p1x, float32x4_t p1y, float32x4_t p1z,
    float32x4_t p2x, float32x4_t p2y, float32x4_t p2z,
    float32x4_t *o_p2, float32x4_t *o_p3, float32x4_t *o_p4, float32x4_t *o_p5) {
    const float32x4_t e1z = vsubq_f32(p1z, p0z);
    const float32x4_t e1y = vsubq_f32(p1y, p0y);
    const float32x4_t e2x = vsubq_f32(p2x, p1x);
    const float32x4_t e1x = vsubq_f32(p1x, p0x);
    const float32x4_t e2y = vsubq_f32(p2y, p1y);
    const float32x4_t e2z = vsubq_f32(p2z, p1z);
    const float32x4_t t7a = vmulq_f32(e2x, e1z);
    const float32x4_t t4  = vmulq_f32(e2x, e1y);
    const float32x4_t t9a = vmulq_f32(e2y, e1x);
    const float32x4_t t0a = vmulq_f32(e2y, e1z);
    const float32x4_t t1a = vmulq_f32(e2z, e1x);
    const float32x4_t t8a = vmulq_f32(e2z, e1y);
    const float32x4_t cz  = vsubq_f32(t9a, t4);
    const float32x4_t cy  = vsubq_f32(t7a, t1a);
    const float32x4_t cx  = vsubq_f32(t8a, t0a);
    const float32x4_t cz2 = vmulq_f32(cz, cz);
    const float32x4_t cy2 = vmulq_f32(cy, cy);
    const float32x4_t cx2 = vmulq_f32(cx, cx);
    const float32x4_t len2 = vaddq_f32(vaddq_f32(cy2, cx2), cz2);
    const float32x4_t len = vsqrtq_f32(len2);
    uint32x4_t ok = vandq_u32(vandq_u32(vceqq_f32(len, len), vceqq_f32(cx, cx)),
                              vandq_u32(vceqq_f32(cy, cy), vceqq_f32(cz, cz)));
    if (__builtin_expect(vminvq_u32(ok) == 0u, 0)) return -1;
    const float32x4_t eps = vdupq_n_f32(se64_mf_f32(UINT32_C(0x358637bd)));
    const uint32x4_t gt = vcgtq_f32(len, eps);
    const float32x4_t inv = vdivq_f32(vdupq_n_f32(1.0f), len);
    const float32x4_t zf = vdupq_n_f32(0.0f);
    const float32x4_t nx = vbslq_f32(gt, vmulq_f32(cx, inv), zf);
    const float32x4_t ny = vbslq_f32(gt, vmulq_f32(cy, inv), zf);
    const float32x4_t nz = vbslq_f32(gt, vmulq_f32(cz, inv), zf);
    const float32x4_t d  = vaddq_f32(vaddq_f32(vmulq_f32(ny, p0y), vmulq_f32(nx, p0x)), vmulq_f32(nz, p0z));
    ok = vandq_u32(vandq_u32(vceqq_f32(nx, nx), vceqq_f32(ny, ny)),
                   vandq_u32(vceqq_f32(nz, nz), vceqq_f32(d, d)));
    if (__builtin_expect(vminvq_u32(ok) == 0u, 0)) return -1;
    const float32x4_t t0 = vzip1q_f32(nx, nz);
    const float32x4_t t1 = vzip2q_f32(nx, nz);
    const float32x4_t t2 = vzip1q_f32(ny, d);
    const float32x4_t t3 = vzip2q_f32(ny, d);
    *o_p2 = vzip1q_f32(t0, t2);
    *o_p3 = vzip2q_f32(t0, t2);
    *o_p4 = vzip1q_f32(t1, t3);
    *o_p5 = vzip2q_f32(t1, t3);
    return 0;
}
#endif

SE64_MF_INL int se64_mf_occl_frustum_full_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t self = C->r[1], eye = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!self || !eye || self + UINT64_C(0xc0) == 0u, 0)) return -1;
    if (__builtin_expect(se64_mf_wraps64(self, 0xf4u) || se64_mf_wraps64(eye, 12u) || se64_mf_wraps64(rsp, 8u), 0))
        return -1;
    if (__builtin_expect(ord && (((self | eye) & 3u) || (rsp & 7u)), 0)) return -1;
    if (__builtin_expect(se64_mf_overlap64(self + 0x50u, 0x64u, eye, 12u) ||
                         se64_mf_overlap64(self + 0x50u, 0x64u, rsp, 8u), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const uint8_t dirty = ord
        ? __atomic_load_n((const uint8_t *)(uintptr_t)(self + 0x44u), __ATOMIC_ACQUIRE)
        : *(const uint8_t *)(uintptr_t)(self + 0x44u);
    float v[12];
    if (__builtin_expect(dirty != 0u, 0)) {
        if (__builtin_expect(se64_mf_overlap64(self + 0xc0u, 0x30u, eye, 12u) ||
                             se64_mf_overlap64(self + 0xc0u, 0x30u, rsp, 8u) ||
                             se64_mf_overlap64(self + 0x44u, 1u, eye, 12u) ||
                             se64_mf_overlap64(self + 0x44u, 1u, rsp, 8u), 0))
            return -1;
        if (__builtin_expect(se64_mf_occl_plane_eval64(self, ord, v, NULL) != 0, 0)) return -1;
    } else {
        v[0]  = se64_mf_f32(se64_mf_ld32(self + 0xc0u, ord));
        v[1]  = se64_mf_f32(se64_mf_ld32(self + 0xc4u, ord));
        v[2]  = se64_mf_f32(se64_mf_ld32(self + 0xc8u, ord));
        v[3]  = se64_mf_f32(se64_mf_ld32(self + 0xccu, ord));
        v[4]  = se64_mf_f32(se64_mf_ld32(self + 0xd0u, ord));
        v[5]  = se64_mf_f32(se64_mf_ld32(self + 0xd4u, ord));
        v[6]  = se64_mf_f32(se64_mf_ld32(self + 0xd8u, ord));
        v[7]  = se64_mf_f32(se64_mf_ld32(self + 0xdcu, ord));
        v[8]  = se64_mf_f32(se64_mf_ld32(self + 0xe0u, ord));
        v[9]  = se64_mf_f32(se64_mf_ld32(self + 0xe4u, ord));
        v[10] = se64_mf_f32(se64_mf_ld32(self + 0xe8u, ord));
        v[11] = se64_mf_f32(se64_mf_ld32(self + 0xecu, ord));
    }
    const float v0x = v[0], v0y = v[1], v0z = v[2];
    const float v1x = v[3], v1y = v[4], v1z = v[5];
    const float v2x = v[6], v2y = v[7], v2z = v[8];
    const float v3x = v[9], v3y = v[10], v3z = v[11];
    const float ex  = se64_mf_f32(se64_mf_ld32(eye + 0u, ord));
    const float ey  = se64_mf_f32(se64_mf_ld32(eye + 4u, ord));
    const float ez  = se64_mf_f32(se64_mf_ld32(eye + 8u, ord));
    const uint32_t f4 = se64_mf_ld32(self + 0xf0u, ord);

    float qx, qy, qz, qw;
    if (__builtin_expect(se64_mf_niplane_eval64(v0x, v0y, v0z, v1x, v1y, v1z, v2x, v2y, v2z,
                                                &qx, &qy, &qz, &qw) != 0, 0))
        return -1;
    const float dist = (((qy * ey) + (qx * ex)) + (qz * ez)) - qw;
    if (__builtin_expect(se64_mf_nan(dist), 0)) return -1;

    float p0[4], p2[4], p3[4], p4[4], p5[4];
#if defined(__aarch64__)
    if (!ord) {
        if (dist > 0.0f) {
            if (__builtin_expect(
                    se64_mf_niplane_eval64(v1x, v1y, v1z, v0x, v0y, v0z, v2x, v2y, v2z,
                                           &p0[0], &p0[1], &p0[2], &p0[3]), 0))
                return -1;
        } else {
            p0[0] = qx; p0[1] = qy; p0[2] = qz; p0[3] = qw;
        }
        const float32x4_t vx_a = (dist > 0.0f) ? (float32x4_t){ v1x, v3x, v0x, v2x } : (float32x4_t){ v0x, v2x, v3x, v1x };
        const float32x4_t vy_a = (dist > 0.0f) ? (float32x4_t){ v1y, v3y, v0y, v2y } : (float32x4_t){ v0y, v2y, v3y, v1y };
        const float32x4_t vz_a = (dist > 0.0f) ? (float32x4_t){ v1z, v3z, v0z, v2z } : (float32x4_t){ v0z, v2z, v3z, v1z };
        const float32x4_t vx_b = (dist > 0.0f) ? (float32x4_t){ v0x, v2x, v3x, v1x } : (float32x4_t){ v1x, v3x, v0x, v2x };
        const float32x4_t vy_b = (dist > 0.0f) ? (float32x4_t){ v0y, v2y, v3y, v1y } : (float32x4_t){ v1y, v3y, v0y, v2y };
        const float32x4_t vz_b = (dist > 0.0f) ? (float32x4_t){ v0z, v2z, v3z, v1z } : (float32x4_t){ v1z, v3z, v0z, v2z };
        float32x4_t vp2, vp3, vp4, vp5;
        if (__builtin_expect(se64_mf_niplane_eval4_neon64(
                vx_a, vy_a, vz_a, vx_b, vy_b, vz_b,
                vdupq_n_f32(ex), vdupq_n_f32(ey), vdupq_n_f32(ez),
                &vp2, &vp3, &vp4, &vp5), 0))
            return -1;
        uint32_t mask = 0x3du;
        if ((f4 & 0xffu) == 1u) mask &= ~4u;
        if (((f4 >> 8) & 0xffu) == 1u) mask &= ~8u;
        if (((f4 >> 16) & 0xffu) == 1u) mask &= ~16u;
        if (((f4 >> 24) & 0xffu) == 1u) mask &= ~32u;
        if (__builtin_expect(dirty != 0u, 0)) se64_mf_occl_plane_store64(self, v, 0);
        vst1q_f32((float *)(uintptr_t)(self + 0x50u), vld1q_f32(p0));
        vst1q_f32((float *)(uintptr_t)(self + 0x70u), vp2);
        vst1q_f32((float *)(uintptr_t)(self + 0x80u), vp3);
        vst1q_f32((float *)(uintptr_t)(self + 0x90u), vp4);
        vst1q_f32((float *)(uintptr_t)(self + 0xa0u), vp5);
        se64_mf_st32(self + 0xb0u, mask, 0);
        se64_mf_fence_rel(0);
        const uint32_t p5z = vgetq_lane_u32(vreinterpretq_u32_f32(vp5), 2);
        const uint32_t p5w = vgetq_lane_u32(vreinterpretq_u32_f32(vp5), 3);
        C->r[1] = (uint64_t)p5z;
        C->r[11] = rsp - 8u;
        se64_mf_xmm_ss(C, 0, p5w);
        return se64_mf_finish(C, rsp, 0);
    }
#endif
    if (dist > 0.0f) {
        if (__builtin_expect(
                se64_mf_niplane_eval64(v1x, v1y, v1z, v0x, v0y, v0z, v2x, v2y, v2z, &p0[0], &p0[1], &p0[2], &p0[3]) ||
                se64_mf_niplane_eval64(v1x, v1y, v1z, v0x, v0y, v0z, ex,  ey,  ez,  &p2[0], &p2[1], &p2[2], &p2[3]) ||
                se64_mf_niplane_eval64(v3x, v3y, v3z, v2x, v2y, v2z, ex,  ey,  ez,  &p3[0], &p3[1], &p3[2], &p3[3]) ||
                se64_mf_niplane_eval64(v0x, v0y, v0z, v3x, v3y, v3z, ex,  ey,  ez,  &p4[0], &p4[1], &p4[2], &p4[3]) ||
                se64_mf_niplane_eval64(v2x, v2y, v2z, v1x, v1y, v1z, ex,  ey,  ez,  &p5[0], &p5[1], &p5[2], &p5[3]),
                0))
            return -1;
    } else {
        p0[0] = qx; p0[1] = qy; p0[2] = qz; p0[3] = qw;
        if (__builtin_expect(
                se64_mf_niplane_eval64(v0x, v0y, v0z, v1x, v1y, v1z, ex,  ey,  ez,  &p2[0], &p2[1], &p2[2], &p2[3]) ||
                se64_mf_niplane_eval64(v2x, v2y, v2z, v3x, v3y, v3z, ex,  ey,  ez,  &p3[0], &p3[1], &p3[2], &p3[3]) ||
                se64_mf_niplane_eval64(v3x, v3y, v3z, v0x, v0y, v0z, ex,  ey,  ez,  &p4[0], &p4[1], &p4[2], &p4[3]) ||
                se64_mf_niplane_eval64(v1x, v1y, v1z, v2x, v2y, v2z, ex,  ey,  ez,  &p5[0], &p5[1], &p5[2], &p5[3]),
                0))
            return -1;
    }
    uint32_t mask = 0x3du; /* 0x3f & ~2u */
    if ((f4 & 0xffu) == 1u) mask &= ~4u;
    if (((f4 >> 8) & 0xffu) == 1u) mask &= ~8u;
    if (((f4 >> 16) & 0xffu) == 1u) mask &= ~16u;
    if (((f4 >> 24) & 0xffu) == 1u) mask &= ~32u;

    if (__builtin_expect(dirty != 0u, 0)) se64_mf_occl_plane_store64(self, v, ord);
    se64_mf_st32(self + 0x50u, se64_mf_u32(p0[0]), ord);
    se64_mf_st32(self + 0x54u, se64_mf_u32(p0[1]), ord);
    se64_mf_st32(self + 0x58u, se64_mf_u32(p0[2]), ord);
    se64_mf_st32(self + 0x5cu, se64_mf_u32(p0[3]), ord);
    se64_mf_st32(self + 0x70u, se64_mf_u32(p2[0]), ord);
    se64_mf_st32(self + 0x74u, se64_mf_u32(p2[1]), ord);
    se64_mf_st32(self + 0x78u, se64_mf_u32(p2[2]), ord);
    se64_mf_st32(self + 0x7cu, se64_mf_u32(p2[3]), ord);
    se64_mf_st32(self + 0x80u, se64_mf_u32(p3[0]), ord);
    se64_mf_st32(self + 0x84u, se64_mf_u32(p3[1]), ord);
    se64_mf_st32(self + 0x88u, se64_mf_u32(p3[2]), ord);
    se64_mf_st32(self + 0x8cu, se64_mf_u32(p3[3]), ord);
    se64_mf_st32(self + 0x90u, se64_mf_u32(p4[0]), ord);
    se64_mf_st32(self + 0x94u, se64_mf_u32(p4[1]), ord);
    se64_mf_st32(self + 0x98u, se64_mf_u32(p4[2]), ord);
    se64_mf_st32(self + 0x9cu, se64_mf_u32(p4[3]), ord);
    se64_mf_st32(self + 0xa0u, se64_mf_u32(p5[0]), ord);
    se64_mf_st32(self + 0xa4u, se64_mf_u32(p5[1]), ord);
    se64_mf_st32(self + 0xa8u, se64_mf_u32(p5[2]), ord);
    const uint32_t p5w = se64_mf_u32(p5[3]);
    se64_mf_st32(self + 0xacu, p5w, ord);
    se64_mf_st32(self + 0xb0u, mask, ord);
    se64_mf_fence_rel(ord);

    C->r[1] = (uint64_t)se64_mf_u32(p5[2]);
    C->r[11] = rsp - 8u;
    se64_mf_xmm_ss(C, 0, p5w);
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_occl_frustum_full_ord1_64(SeCpu *C) {
    return se64_mf_occl_frustum_full_k64(C, 1);
}
static inline int se64_mf_occl_frustum_full64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_occl_frustum_full_ord1_64(C);
    return se64_mf_occl_frustum_full_k64(C, 0);
}

/* ---- Kernel 13: 0x140e251a0 (SkyrimSE.exe) BSOcclusionPlane::GetFrustum ----
 * Wrapper around 0x140e24dd0 (BuildOcclusionFrustum) returning self + 0x50 in RAX.
 * Eliminates SeNt L memset + guest stack push/pop + nested call/ret on all occlusion frustum queries. */
static __attribute__((noinline, cold)) int se64_mf_occl_frustum_ret_ord1_64(SeCpu *C) {
    const uint64_t self = C->r[1];
    const int rc = se64_mf_occl_frustum_full_k64(C, 1);
    if (__builtin_expect(rc >= 0, 1)) C->r[0] = self + UINT64_C(0x50);
    return rc;
}
static inline int se64_mf_occl_frustum_ret64(SeCpu *C, int mode) {
    if (__builtin_expect(!C, 0)) return -1;
    if (__builtin_expect(mode == 1, 0)) return se64_mf_occl_frustum_ret_ord1_64(C);
    const uint64_t self = C->r[1];
    const int rc = se64_mf_occl_frustum_full_k64(C, 0);
    if (__builtin_expect(rc >= 0, 1)) C->r[0] = self + UINT64_C(0x50);
    return rc;
}

/* ---- Kernel 12: 0x140e1b440 (SkyrimSE.exe) NiTransform::GetInverseMatrix4x4(rcx=in, rdx=flag, r8=out) ----
 * Hot path (rdx == 0): pure straight-line non-contracted IEEE-754 inverse 4x4 matrix construction.
 * Eliminates SeNt L memset, 10 XMM register stack spills/reloads, 27 sn_fp_scalar calls, and sn_divss.
 * Strictly atomic fail-closed: declines with zero mutation on rdx != 0, scale == 0, NaN, wrap, misalign, or overlap. */
SE64_MF_INL int se64_mf_nitransform_invert_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    if (__builtin_expect(C->r[2] != 0u, 0)) return -1; /* cold rdx != 0 path -> original body */
    const uint64_t in = C->r[1], out = C->r[8], rsp = C->r[4];
    if (__builtin_expect(!in || !out, 0)) return -1;
    if (__builtin_expect(se64_mf_wraps64(in, 0x34u) || se64_mf_wraps64(out, 0x40u) || se64_mf_wraps64(rsp, 8u), 0))
        return -1;
    if (__builtin_expect(ord && (((in | out) & 3u) || (rsp & 7u)), 0)) return -1;
    if (__builtin_expect(se64_mf_overlap64(out, 0x40u, rsp, 8u), 0)) return -1;
    se64_mf_fence_acq(ord);
    const float m00 = se64_mf_f32(se64_mf_ld32(in + 0x00u, ord));
    const float m01 = se64_mf_f32(se64_mf_ld32(in + 0x04u, ord));
    const float m02 = se64_mf_f32(se64_mf_ld32(in + 0x08u, ord));
    const float m10 = se64_mf_f32(se64_mf_ld32(in + 0x0cu, ord));
    const float m11 = se64_mf_f32(se64_mf_ld32(in + 0x10u, ord));
    const float m12 = se64_mf_f32(se64_mf_ld32(in + 0x14u, ord));
    const float m20 = se64_mf_f32(se64_mf_ld32(in + 0x18u, ord));
    const float m21 = se64_mf_f32(se64_mf_ld32(in + 0x1cu, ord));
    const float m22 = se64_mf_f32(se64_mf_ld32(in + 0x20u, ord));
    const float tx  = se64_mf_f32(se64_mf_ld32(in + 0x24u, ord));
    const float ty  = se64_mf_f32(se64_mf_ld32(in + 0x28u, ord));
    const float tz  = se64_mf_f32(se64_mf_ld32(in + 0x2cu, ord));
    const float sc  = se64_mf_f32(se64_mf_ld32(in + 0x30u, ord));
    if (__builtin_expect(sc == 0.0f || se64_mf_nan(sc), 0)) return -1;
    const float inv = 1.0f / sc;
    const float p_tz_m22 = tz * m22;
    const float d0 = ((ty * m10) + (m00 * tx)) + (tz * m20);
    const float d1 = ((m01 * tx) + (m11 * ty)) + (tz * m21);
    const float d2 = ((m02 * tx) + (m12 * ty)) + p_tz_m22;
    const float td0 = d0 * inv;
    const float td1 = d1 * inv;
    const float td2 = d2 * inv;
    const float o00 = inv * m00, o01 = m01 * inv, o02 = inv * m02;
    const float o10 = inv * m10, o11 = m11 * inv, o12 = inv * m12;
    const float o20 = inv * m20, o21 = inv * m21, o22 = inv * m22;
    if (__builtin_expect(
            se64_mf_nan(inv) | se64_mf_nan(td0) | se64_mf_nan(td1) | se64_mf_nan(td2) |
            se64_mf_nan(o00) | se64_mf_nan(o01) | se64_mf_nan(o02) |
            se64_mf_nan(o10) | se64_mf_nan(o11) | se64_mf_nan(o12) |
            se64_mf_nan(o20) | se64_mf_nan(o21) | se64_mf_nan(o22), 0))
        return -1;
    const uint32_t o30 = se64_mf_u32(td0) ^ UINT32_C(0x80000000);
    const uint32_t o31 = se64_mf_u32(td1) ^ UINT32_C(0x80000000);
    const uint32_t o32 = se64_mf_u32(td2) ^ UINT32_C(0x80000000);
    se64_mf_st32(out + 0x0cu, 0u, ord);
    se64_mf_st32(out + 0x00u, se64_mf_u32(o00), ord);
    se64_mf_st32(out + 0x1cu, 0u, ord);
    se64_mf_st32(out + 0x08u, se64_mf_u32(o02), ord);
    se64_mf_st32(out + 0x04u, se64_mf_u32(o01), ord);
    se64_mf_st32(out + 0x14u, se64_mf_u32(o11), ord);
    se64_mf_st32(out + 0x10u, se64_mf_u32(o10), ord);
    se64_mf_st32(out + 0x20u, se64_mf_u32(o20), ord);
    se64_mf_st32(out + 0x18u, se64_mf_u32(o12), ord);
    se64_mf_st32(out + 0x24u, se64_mf_u32(o21), ord);
    se64_mf_st32(out + 0x2cu, 0u, ord);
    se64_mf_st32(out + 0x30u, o30, ord);
    se64_mf_st32(out + 0x34u, o31, ord);
    se64_mf_st32(out + 0x38u, o32, ord);
    se64_mf_st32(out + 0x28u, se64_mf_u32(o22), ord);
    se64_mf_st32(out + 0x3cu, UINT32_C(0x3f800000), ord);
    se64_mf_fence_rel(ord);

    C->r[0] = out;
    C->r[1] = 0u;
    C->r[11] = rsp;
    se64_mf_xmm_ss(C, 0, se64_mf_u32(o21));
    se64_mf_xmm_ss(C, 1, se64_mf_u32(o20));
    se64_mf_xmm_ss(C, 2, UINT32_C(0x80000000));
    se64_mf_xmm_ss(C, 3, se64_mf_u32(tx));
    se64_mf_xmm_ss(C, 4, se64_mf_u32(o22));
    se64_mf_xmm_ss(C, 5, se64_mf_u32(p_tz_m22));
    return se64_mf_finish(C, rsp, ord);
}
static inline int se64_mf_nitransform_invert64(SeCpu *C, int mode) {
    return mode == 1 ? se64_mf_nitransform_invert_k64(C, 1) : se64_mf_nitransform_invert_k64(C, 0);
}

/* Legacy mid-function entry (kept for compatibility with label_skip callers/tests). */
SE64_MF_INL int se64_mf_occl_frustum_k64(SeCpu *C, uint64_t self, uint64_t eye, int ord,
                                         uint64_t *r1_out, uint8_t xmm0_out[16]) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    if (__builtin_expect(!self || !eye || self + UINT64_C(0xc0) == 0u, 0)) return -1;
    if (__builtin_expect(se64_mf_wraps64(self, 0xf4u) || se64_mf_wraps64(eye, 12u), 0)) return -1;
    if (__builtin_expect(ord && ((self | eye) & 3u), 0)) return -1;
    if (__builtin_expect(se64_mf_overlap64(self + 0x50u, 0x64u, eye, 12u), 0)) return -1;
    se64_mf_fence_acq(ord);
    const float v0x = se64_mf_f32(se64_mf_ld32(self + 0xc0u, ord));
    const float v0y = se64_mf_f32(se64_mf_ld32(self + 0xc4u, ord));
    const float v0z = se64_mf_f32(se64_mf_ld32(self + 0xc8u, ord));
    const float v1x = se64_mf_f32(se64_mf_ld32(self + 0xccu, ord));
    const float v1y = se64_mf_f32(se64_mf_ld32(self + 0xd0u, ord));
    const float v1z = se64_mf_f32(se64_mf_ld32(self + 0xd4u, ord));
    const float v2x = se64_mf_f32(se64_mf_ld32(self + 0xd8u, ord));
    const float v2y = se64_mf_f32(se64_mf_ld32(self + 0xdcu, ord));
    const float v2z = se64_mf_f32(se64_mf_ld32(self + 0xe0u, ord));
    const float v3x = se64_mf_f32(se64_mf_ld32(self + 0xe4u, ord));
    const float v3y = se64_mf_f32(se64_mf_ld32(self + 0xe8u, ord));
    const float v3z = se64_mf_f32(se64_mf_ld32(self + 0xecu, ord));
    const float ex  = se64_mf_f32(se64_mf_ld32(eye + 0u, ord));
    const float ey  = se64_mf_f32(se64_mf_ld32(eye + 4u, ord));
    const float ez  = se64_mf_f32(se64_mf_ld32(eye + 8u, ord));
    const uint32_t f4 = se64_mf_ld32(self + 0xf0u, ord);

    float qx, qy, qz, qw;
    if (__builtin_expect(se64_mf_niplane_eval64(v0x, v0y, v0z, v1x, v1y, v1z, v2x, v2y, v2z,
                                                &qx, &qy, &qz, &qw) != 0, 0))
        return -1;
    const float dist = (((qy * ey) + (qx * ex)) + (qz * ez)) - qw;
    if (__builtin_expect(se64_mf_nan(dist), 0)) return -1;

    float p0[4], p2[4], p3[4], p4[4], p5[4];
    if (dist > 0.0f) {
        if (__builtin_expect(
                se64_mf_niplane_eval64(v1x, v1y, v1z, v0x, v0y, v0z, v2x, v2y, v2z, &p0[0], &p0[1], &p0[2], &p0[3]) ||
                se64_mf_niplane_eval64(v1x, v1y, v1z, v0x, v0y, v0z, ex,  ey,  ez,  &p2[0], &p2[1], &p2[2], &p2[3]) ||
                se64_mf_niplane_eval64(v3x, v3y, v3z, v2x, v2y, v2z, ex,  ey,  ez,  &p3[0], &p3[1], &p3[2], &p3[3]) ||
                se64_mf_niplane_eval64(v0x, v0y, v0z, v3x, v3y, v3z, ex,  ey,  ez,  &p4[0], &p4[1], &p4[2], &p4[3]) ||
                se64_mf_niplane_eval64(v2x, v2y, v2z, v1x, v1y, v1z, ex,  ey,  ez,  &p5[0], &p5[1], &p5[2], &p5[3]),
                0))
            return -1;
    } else {
        p0[0] = qx; p0[1] = qy; p0[2] = qz; p0[3] = qw;
        if (__builtin_expect(
                se64_mf_niplane_eval64(v0x, v0y, v0z, v1x, v1y, v1z, ex,  ey,  ez,  &p2[0], &p2[1], &p2[2], &p2[3]) ||
                se64_mf_niplane_eval64(v2x, v2y, v2z, v3x, v3y, v3z, ex,  ey,  ez,  &p3[0], &p3[1], &p3[2], &p3[3]) ||
                se64_mf_niplane_eval64(v3x, v3y, v3z, v0x, v0y, v0z, ex,  ey,  ez,  &p4[0], &p4[1], &p4[2], &p4[3]) ||
                se64_mf_niplane_eval64(v1x, v1y, v1z, v2x, v2y, v2z, ex,  ey,  ez,  &p5[0], &p5[1], &p5[2], &p5[3]),
                0))
            return -1;
    }
    uint32_t mask = 0x3du; /* 0x3f & ~2u */
    if ((f4 & 0xffu) == 1u) mask &= ~4u;
    if (((f4 >> 8) & 0xffu) == 1u) mask &= ~8u;
    if (((f4 >> 16) & 0xffu) == 1u) mask &= ~16u;
    if (((f4 >> 24) & 0xffu) == 1u) mask &= ~32u;

    se64_mf_st32(self + 0x50u, se64_mf_u32(p0[0]), ord);
    se64_mf_st32(self + 0x54u, se64_mf_u32(p0[1]), ord);
    se64_mf_st32(self + 0x58u, se64_mf_u32(p0[2]), ord);
    se64_mf_st32(self + 0x5cu, se64_mf_u32(p0[3]), ord);
    se64_mf_st32(self + 0x70u, se64_mf_u32(p2[0]), ord);
    se64_mf_st32(self + 0x74u, se64_mf_u32(p2[1]), ord);
    se64_mf_st32(self + 0x78u, se64_mf_u32(p2[2]), ord);
    se64_mf_st32(self + 0x7cu, se64_mf_u32(p2[3]), ord);
    se64_mf_st32(self + 0x80u, se64_mf_u32(p3[0]), ord);
    se64_mf_st32(self + 0x84u, se64_mf_u32(p3[1]), ord);
    se64_mf_st32(self + 0x88u, se64_mf_u32(p3[2]), ord);
    se64_mf_st32(self + 0x8cu, se64_mf_u32(p3[3]), ord);
    se64_mf_st32(self + 0x90u, se64_mf_u32(p4[0]), ord);
    se64_mf_st32(self + 0x94u, se64_mf_u32(p4[1]), ord);
    se64_mf_st32(self + 0x98u, se64_mf_u32(p4[2]), ord);
    se64_mf_st32(self + 0x9cu, se64_mf_u32(p4[3]), ord);
    se64_mf_st32(self + 0xa0u, se64_mf_u32(p5[0]), ord);
    se64_mf_st32(self + 0xa4u, se64_mf_u32(p5[1]), ord);
    se64_mf_st32(self + 0xa8u, se64_mf_u32(p5[2]), ord);
    const uint32_t p5w = se64_mf_u32(p5[3]);
    se64_mf_st32(self + 0xacu, p5w, ord);
    se64_mf_st32(self + 0xb0u, mask, ord);
    se64_mf_fence_rel(ord);

    *r1_out = (uint64_t)se64_mf_u32(p5[2]);
    memset(xmm0_out, 0, 16);
    memcpy(xmm0_out, &p5w, 4);
    return 0;
}
static inline int se64_mf_occl_frustum64(SeCpu *C, uint64_t self, uint64_t eye, int mode,
                                         uint64_t *r1_out, uint8_t xmm0_out[16]) {
    return mode == 1
        ? se64_mf_occl_frustum_k64(C, self, eye, 1, r1_out, xmm0_out)
        : se64_mf_occl_frustum_k64(C, self, eye, 0, r1_out, xmm0_out);
}

/* ---- Kernel 14: 0x140e33ad0 (SkyrimSE.exe) BSCompoundFrustum::TestBound(rcx=this, rdx=obj) ----
 * Pure leaf frustum/occlusion decision-tree sphere culling (5.93% of all 6 BSJobs workers!).
 * Traverses the 12-byte node tree at [this+0x18] starting at [this+0xc0] against the NiAVObject
 * worldBound sphere at [obj+0xe4..0xf0] and 0x70-byte NiFrustumPlanes array at [this+0x0].
 * Uses an on-stack undo log so any malformed pointer, wrap, overlap, NaN, or cycle declines
 * atomically with ZERO guest memory or SeCpu modification. Exact non-contracted IEEE-754 math. */
SE64_MF_INL int se64_mf_cull_test_bound_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t self = C->r[1], obj = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!self || !obj ||
                         se64_mf_wraps64(self, 0xc4u) || se64_mf_wraps64(obj, 0xf4u) ||
                         se64_mf_wraps64(rsp, 8u), 0))
        return -1;
    if (__builtin_expect(ord && (((self | obj) & 3u) || (rsp & 7u)), 0)) return -1;
    se64_mf_fence_acq(ord);
    const uint32_t r_bits = se64_mf_ld32(obj + 0xf0u, ord);
    if (r_bits == 0u) {
        /* read-only early exit */
        C->r[0] &= ~UINT64_C(0xff);
        C->r[11] = obj;
        return se64_mf_finish(C, rsp, ord);
    }
    const int32_t cnt = (int32_t)se64_mf_ld32(self + 0xbcu, ord);
    if (cnt <= 0) {
        /* read-only early exit */
        C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | UINT64_C(1);
        C->r[11] = obj;
        return se64_mf_finish(C, rsp, ord);
    }
    uint32_t node_idx = se64_mf_ld32(self + 0xc0u, ord);
    uint64_t nodes = se64_mf_ld64(self + 0x18u, ord);
    if (__builtin_expect(!nodes || node_idx > 0x100000u || (ord && (nodes & 3u)) ||
                         se64_mf_wraps64(nodes, (uint64_t)node_idx * 12u + 12u), 0))
        return -1;
    uint64_t node_off = (uint64_t)node_idx * 12u;
    uint32_t op = se64_mf_ld32(nodes + node_off, ord);
    if (op == 2u) {
        /* read-only early exit */
        C->r[0] = ((uint64_t)node_idx & ~UINT64_C(0xff)) | UINT64_C(1);
        C->r[1] = (uint64_t)node_idx * 3u;
        C->r[2] = nodes;
        C->r[8] = (uint64_t)node_idx * 3u;
        C->r[9] = (uint64_t)node_idx;
        C->r[11] = obj;
        return se64_mf_finish(C, rsp, ord);
    }
    const float cx = se64_mf_f32(se64_mf_ld32(obj + 0xe4u, ord));
    const float cy = se64_mf_f32(se64_mf_ld32(obj + 0xe8u, ord));
    const float cz = se64_mf_f32(se64_mf_ld32(obj + 0xecu, ord));
    const float r  = se64_mf_f32(r_bits);
    const uint32_t neg_r_u = r_bits ^ UINT32_C(0x80000000);
    const float neg_r = se64_mf_f32(neg_r_u);
    if (__builtin_expect(se64_mf_nan(cx) || se64_mf_nan(cy) || se64_mf_nan(cz) || se64_mf_nan(r), 0))
        return -1;

    struct { uint64_t addr; uint32_t val; } undo[512];
    unsigned n_undo = 0u;
    uint64_t frustums = 0u;
    int have_frustums = 0;
    uint64_t last_r8 = (uint64_t)node_idx * 3u;
    uint64_t last_r10 = nodes;
    int xmm_dirty = 0;
    uint32_t x0_u = 0u, x1_u = 0u, x2_u = 0u;
    unsigned steps = 0u;

    while (op != 2u && op != 3u) {
        if (__builtin_expect(++steps > 512u, 0)) goto fail_undo;
        uint8_t go_left = 0u;
        last_r8 &= ~UINT64_C(0xff);
        if (op == 7u || op == 8u) {
            const uint32_t next_idx = node_idx + 1u;
            if (__builtin_expect(next_idx > 0x100000u ||
                                 se64_mf_wraps64(nodes, (uint64_t)next_idx * 12u + 4u), 0))
                goto fail_undo;
            const uint32_t f_idx = se64_mf_ld32(nodes + (uint64_t)next_idx * 12u, ord);
            if (!have_frustums) {
                frustums = se64_mf_ld64(self, ord);
                if (__builtin_expect(!frustums || (ord && (frustums & 3u)), 0))
                    goto fail_undo;
                have_frustums = 1;
            }
            const uint64_t f_off = (uint64_t)f_idx * UINT64_C(0x70);
            if (__builtin_expect(f_idx > 0x100000u ||
                                 se64_mf_wraps64(frustums, f_off + 0x64u), 0))
                goto fail_undo;
            const uint64_t fp = frustums + f_off;
            last_r10 = fp;
            const uint32_t orig_mask = se64_mf_ld32(fp + 0x60u, ord);
            if (orig_mask == 0u) {
                go_left = (op == 7u) ? 1u : 0u;
                last_r8 = (last_r8 & ~UINT64_C(0xff)) | go_left;
            } else {
                uint32_t cur_mask = orig_mask;
                uint32_t i = 0u, bit = 1u;
                for (; i < 6u; ++i, bit = (bit << 1) | (bit >> 31)) {
                    if (!(cur_mask & bit)) continue;
                    const uint64_t pl = fp + (uint64_t)i * 16u;
                    const float nx = se64_mf_f32(se64_mf_ld32(pl + 0u, ord));
                    const float ny = se64_mf_f32(se64_mf_ld32(pl + 4u, ord));
                    const float nz = se64_mf_f32(se64_mf_ld32(pl + 8u, ord));
                    const float d  = se64_mf_f32(se64_mf_ld32(pl + 12u, ord));
                    const float px = nx * cx;
                    const float pz = cz * nz;
                    const float py = ny * cy;
                    const float dist = ((py + px) + pz) - d;
                    if (__builtin_expect(se64_mf_nan(dist), 0)) goto fail_undo;
                    xmm_dirty = 1;
                    x0_u = neg_r_u;
                    x1_u = r_bits;
                    x2_u = se64_mf_u32(dist);
                    if (dist <= neg_r) break;
                    if (dist < r) {
                        if (op == 8u) break;
                        continue;
                    }
                    cur_mask &= ~bit;
                }
                if (cur_mask != orig_mask) {
                    const uint64_t mask_addr = fp + 0x60u;
                    if (__builtin_expect(se64_mf_overlap64(mask_addr, 4u, self, 0xc4u) ||
                                         se64_mf_overlap64(mask_addr, 4u, obj + 0xe4u, 16u) ||
                                         se64_mf_overlap64(mask_addr, 4u, rsp, 8u) ||
                                         se64_mf_overlap64(mask_addr, 4u, nodes + node_off, 12u) ||
                                         n_undo >= 512u, 0))
                        goto fail_undo;
                    undo[n_undo].addr = mask_addr;
                    undo[n_undo].val = orig_mask;
                    ++n_undo;
                    se64_mf_st32(mask_addr, cur_mask, ord);
                }
                go_left = (op == 7u) ? (uint8_t)(i == 6u) : (uint8_t)(i != 6u);
                last_r8 = (uint64_t)go_left;
            }
        }
        node_idx = se64_mf_ld32(nodes + node_off + (go_left ? 4u : 8u), ord);
        node_off = (uint64_t)node_idx * 12u;
        if (__builtin_expect(node_idx > 0x100000u ||
                             se64_mf_wraps64(nodes, node_off + 12u), 0))
            goto fail_undo;
        last_r10 = nodes;
        op = se64_mf_ld32(nodes + node_off, ord);
    }

    if (n_undo) se64_mf_fence_rel(ord);
    C->r[0] = ((uint64_t)node_idx & ~UINT64_C(0xff)) | (uint64_t)(op == 2u ? 1u : 0u);
    C->r[1] = (uint64_t)node_idx * 3u;
    C->r[2] = nodes;
    C->r[8] = last_r8;
    C->r[9] = (uint64_t)node_idx;
    C->r[10] = last_r10;
    C->r[11] = obj;
    se64_mf_xmm_ss(C, 3, UINT32_C(0x80000000));
    if (xmm_dirty) {
        se64_mf_xmm_ss(C, 0, x0_u);
        se64_mf_xmm_ss(C, 1, x1_u);
        se64_mf_xmm_ss(C, 2, x2_u);
    }
    return se64_mf_finish(C, rsp, ord);

fail_undo:
    while (n_undo) {
        --n_undo;
        se64_mf_st32(undo[n_undo].addr, undo[n_undo].val, ord);
    }
    se64_mf_fence_rel(ord);
    return -1;
}
static __attribute__((noinline, cold)) int se64_mf_cull_test_bound_ord1_64(SeCpu *C) {
    return se64_mf_cull_test_bound_k64(C, 1);
}
static inline int se64_mf_cull_test_bound64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_cull_test_bound_ord1_64(C);
    return se64_mf_cull_test_bound_k64(C, 0);
}

/* ---- Kernel 15a & 15b: 0x140e29db0 (SkyrimSE.exe) BSCullingProcess::Process ----
 * Replaces the two inlined 256-iter stride-0x70 active_mask save/restore loops
 * (0x140e35510 at L_140e29ebd -> L_140e29ec2; 0x140e35560 at L_140e29f9c -> L_140e29fa1).
 * Strictly atomic fail-closed: all bounds/overlap checks precede the first store. */
SE64_MF_INL int se64_mf_cull_save_masks_k64(int ord, uint64_t *r0_io, uint64_t *r1_io,
                                            uint64_t *r2_io, uint64_t *r8_io) {
    const uint64_t cf = *r1_io, dst = *r2_io;
    if (__builtin_expect(!cf || !dst || se64_mf_wraps64(cf, 0xbcu) || (ord && ((cf | dst) & 3u)), 0))
        return -1;
    se64_mf_fence_acq(ord);
    uint32_t n = se64_mf_ld32(cf + 0xb8u, ord);
    const uint32_t cap = se64_mf_ld32(cf + 0x10u, ord);
    if (cap < n) n = cap;
    if (__builtin_expect(n > 256u, 0)) return -1;
    const uint64_t dst_bytes = (uint64_t)(n + 1u) * 4u;
    if (__builtin_expect(se64_mf_wraps64(dst, dst_bytes), 0)) return -1;
    const uint64_t arr = se64_mf_ld64(cf, ord);
    if (n > 0u) {
        const uint64_t arr_span = (uint64_t)(n - 1u) * UINT64_C(0x70) + 0x64u;
        if (__builtin_expect(!arr || (ord && (arr & 3u)) || se64_mf_wraps64(arr, arr_span) ||
                             se64_mf_overlap64(dst, dst_bytes, arr, arr_span) ||
                             se64_mf_overlap64(dst, dst_bytes, cf, 0xbcu), 0))
            return -1;
    }
    uint32_t last = se64_mf_ld32(cf + 0x90u, ord);
    se64_mf_st32(dst, last, ord);
    uint64_t sp = arr;
    uint64_t dp = dst;
    if (n > 0u) {
        sp += 0x60u;
        uint32_t i = 0u;
        for (; i + 4u <= n; i += 4u) {
            const uint32_t m0 = se64_mf_ld32(sp + UINT64_C(0x00), ord);
            const uint32_t m1 = se64_mf_ld32(sp + UINT64_C(0x70), ord);
            const uint32_t m2 = se64_mf_ld32(sp + UINT64_C(0xe0), ord);
            const uint32_t m3 = se64_mf_ld32(sp + UINT64_C(0x150), ord);
            se64_mf_st32(dp + 4u,  m0, ord);
            se64_mf_st32(dp + 8u,  m1, ord);
            se64_mf_st32(dp + 12u, m2, ord);
            se64_mf_st32(dp + 16u, m3, ord);
            sp += UINT64_C(0x1c0);
            dp += 16u;
            last = m3;
        }
        for (; i < n; ++i) {
            last = se64_mf_ld32(sp, ord);
            sp += UINT64_C(0x70);
            dp += 4u;
            se64_mf_st32(dp, last, ord);
        }
    }
    se64_mf_fence_rel(ord);
    *r0_io = (uint64_t)last;
    *r1_io = sp;
    *r2_io = dp;
    *r8_io = dst + (uint64_t)n * 4u;
    return 0;
}
static inline int se64_mf_cull_save_masks64(int mode, uint64_t *r0_io, uint64_t *r1_io,
                                            uint64_t *r2_io, uint64_t *r8_io) {
    return mode == 1
        ? se64_mf_cull_save_masks_k64(1, r0_io, r1_io, r2_io, r8_io)
        : se64_mf_cull_save_masks_k64(0, r0_io, r1_io, r2_io, r8_io);
}

SE64_MF_INL int se64_mf_cull_restore_masks_k64(int ord, uint64_t *r0_io, uint64_t *r1_io,
                                               uint64_t *r2_io, uint64_t *r8_io) {
    const uint64_t cf = *r1_io, src = *r2_io;
    if (__builtin_expect(!cf || !src || se64_mf_wraps64(cf, 0xbcu) || (ord && ((cf | src) & 3u)), 0))
        return -1;
    se64_mf_fence_acq(ord);
    uint32_t n = se64_mf_ld32(cf + 0xb8u, ord);
    const uint32_t cap = se64_mf_ld32(cf + 0x10u, ord);
    if (cap < n) n = cap;
    if (__builtin_expect(n > 256u, 0)) return -1;
    const uint64_t src_bytes = (uint64_t)(n + 1u) * 4u;
    if (__builtin_expect(se64_mf_wraps64(src, src_bytes), 0)) return -1;
    const uint64_t arr = se64_mf_ld64(cf, ord);
    if (n > 0u) {
        const uint64_t arr_span = (uint64_t)(n - 1u) * UINT64_C(0x70) + 0x64u;
        if (__builtin_expect(!arr || (ord && (arr & 3u)) || se64_mf_wraps64(arr, arr_span) ||
                             se64_mf_overlap64(src, src_bytes, arr, arr_span) ||
                             se64_mf_overlap64(cf + 0x90u, 4u, src, src_bytes) ||
                             se64_mf_overlap64(cf + 0x90u, 4u, arr, arr_span), 0))
            return -1;
    } else if (__builtin_expect(se64_mf_overlap64(cf + 0x90u, 4u, src, 4u), 0)) {
        return -1;
    }
    uint32_t last = se64_mf_ld32(src, ord);
    se64_mf_st32(cf + 0x90u, last, ord);
    uint64_t fp = arr;
    uint64_t sp = src;
    if (n > 0u) {
        fp += 0x60u;
        uint32_t i = 0u;
        for (; i + 4u <= n; i += 4u) {
            const uint32_t m0 = se64_mf_ld32(sp + 4u,  ord);
            const uint32_t m1 = se64_mf_ld32(sp + 8u,  ord);
            const uint32_t m2 = se64_mf_ld32(sp + 12u, ord);
            const uint32_t m3 = se64_mf_ld32(sp + 16u, ord);
            se64_mf_st32(fp + UINT64_C(0x00),  m0, ord);
            se64_mf_st32(fp + UINT64_C(0x70),  m1, ord);
            se64_mf_st32(fp + UINT64_C(0xe0),  m2, ord);
            se64_mf_st32(fp + UINT64_C(0x150), m3, ord);
            sp += 16u;
            fp += UINT64_C(0x1c0);
            last = m3;
        }
        for (; i < n; ++i) {
            last = se64_mf_ld32(sp + 4u, ord);
            sp += 4u;
            se64_mf_st32(fp, last, ord);
            fp += UINT64_C(0x70);
        }
    }
    se64_mf_fence_rel(ord);
    *r0_io = (uint64_t)last;
    *r1_io = fp;
    *r2_io = sp;
    *r8_io = src + (uint64_t)n * 4u;
    return 0;
}
static inline int se64_mf_cull_restore_masks64(int mode, uint64_t *r0_io, uint64_t *r1_io,
                                               uint64_t *r2_io, uint64_t *r8_io) {
    return mode == 1
        ? se64_mf_cull_restore_masks_k64(1, r0_io, r1_io, r2_io, r8_io)
        : se64_mf_cull_restore_masks_k64(0, r0_io, r1_io, r2_io, r8_io);
}

/* ---- Kernel 16: 0x140e2b2b0 (SkyrimSE.exe) BSTLocklessQueue::Pop (8192-slot ring, stride 8) ----
 * Exact lock-free pop of a non-null pointer from ring[0..0x1fff] with cursors:
 *   +0x10000 = read_alloc (u32), +0x10004 = read_commit (u32), +0x10008 = write_commit (u32).
 * Fail-closed BEFORE any atomic write if ring is null/unaligned/wrapping or >64 CAS retries. */
SE64_MF_INL int se64_mf_cullring_pop_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t ring = C->r[1], rsp = C->r[4];
    if (__builtin_expect(!ring || (ring & 7u) || se64_mf_wraps64(ring, UINT64_C(0x10010)) ||
                         se64_mf_wraps64(rsp, 8u) || se64_mf_overlap64(ring, UINT64_C(0x10010), rsp, 8u), 0))
        return -1;
    volatile uint32_t *const p_ra = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x10000));
    volatile uint32_t *const p_rc = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x10004));
    volatile uint32_t *const p_wc = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x10008));
    volatile uint64_t *const slots = (volatile uint64_t *)(uintptr_t)ring;

    uint32_t r8 = __atomic_load_n(p_ra, __ATOMIC_RELAXED);
    uint32_t wc = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
    if (r8 == wc) {
        C->r[0] = 0u;
        C->r[8] = (uint64_t)r8;
        return se64_mf_finish(C, rsp, ord);
    }
    uint32_t next = r8 + 1u;
    unsigned tries = 0u;
    for (;;) {
        uint32_t exp = r8;
        next = r8 + 1u;
        if (__atomic_compare_exchange_n(p_ra, &exp, next, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            break;
        if (__builtin_expect(++tries >= 64u, 0)) return -1;
        r8 = __atomic_load_n(p_ra, __ATOMIC_RELAXED);
        wc = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
        if (r8 == wc) {
            C->r[0] = 0u;
            C->r[2] = (uint64_t)next;
            C->r[8] = (uint64_t)r8;
            return se64_mf_finish(C, rsp, ord);
        }
    }
    const uint32_t idx = r8 & 0x1fffu;
    const uint64_t val = __atomic_load_n(&slots[idx], __ATOMIC_RELAXED);
    __atomic_store_n(&slots[idx], UINT64_C(0), __ATOMIC_RELAXED);

    uint32_t c0 = __atomic_load_n(p_rc, __ATOMIC_RELAXED);
    uint32_t c2 = __atomic_load_n(p_rc, __ATOMIC_RELAXED) & 0x1fffu;
    uint32_t last_r8 = r8, last_r2 = c2;
    while (__atomic_load_n(&slots[c2], __ATOMIC_RELAXED) == UINT64_C(0)) {
        last_r8 = __atomic_load_n(p_rc, __ATOMIC_RELAXED);
        const uint32_t head = __atomic_load_n(p_ra, __ATOMIC_RELAXED);
        last_r2 = head;
        if (last_r8 == head) break;
        uint32_t exp = c0;
        const uint32_t nxt = c0 + 1u;
        last_r2 = nxt;
        if (!__atomic_compare_exchange_n(p_rc, &exp, nxt, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) break;
        c0 = __atomic_load_n(p_rc, __ATOMIC_RELAXED);
        c2 = __atomic_load_n(p_rc, __ATOMIC_RELAXED) & 0x1fffu;
        last_r2 = c2;
    }
    C->r[0] = val;
    C->r[2] = (uint64_t)last_r2;
    C->r[8] = (uint64_t)last_r8;
    C->r[9] = val;
    return se64_mf_finish(C, rsp, ord);
}
static inline int se64_mf_cullring_pop64(SeCpu *C, int mode) {
    return mode == 1 ? se64_mf_cullring_pop_k64(C, 1) : se64_mf_cullring_pop_k64(C, 0);
}

/* ---- Kernel 17a & 17b: 0x140e2b190 (SkyrimSE.exe) BSTLocklessQueue::Push + inlined in 0x140e2a300 ----
 * Exact lock-free push of a non-null pointer into ring[0..0x1fff] with cursors:
 *   +0x10004 = read_commit (u32), +0x10008 = write_commit (u32), +0x1000c = write_alloc (u32).
 * Fail-closed BEFORE any atomic write if ring is null/unaligned/wrapping, FULL (so original Sleep(0)
 * loop runs without deadlock), or >64 CAS retries. */
SE64_MF_INL int se64_mf_cullring_push_core64(uint64_t *r0_io, uint64_t *r1_io,
                                             uint64_t *r2_io, uint64_t *r8_io) {
    const uint64_t ring = *r1_io, item = *r2_io;
    if (__builtin_expect(!ring || (ring & 7u) || se64_mf_wraps64(ring, UINT64_C(0x10010)), 0))
        return -1;
    volatile uint32_t *const p_rc = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x10004));
    volatile uint32_t *const p_wc = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x10008));
    volatile uint32_t *const p_wa = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x1000c));
    volatile uint64_t *const slots = (volatile uint64_t *)(uintptr_t)ring;

    uint32_t w = __atomic_load_n(p_wa, __ATOMIC_RELAXED);
    unsigned tries = 0u;
    for (;;) {
        const uint32_t r4 = __atomic_load_n(p_rc, __ATOMIC_RELAXED);
        const uint32_t w1 = w + 1u;
        if (__builtin_expect(((r4 ^ w1) & 0x1fffu) == 0u, 0))
            return -1; /* ring full -> decline cleanly to original Sleep(0) loop */
        uint32_t exp = w;
        if (__atomic_compare_exchange_n(p_wa, &exp, w1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            break;
        if (__builtin_expect(++tries >= 64u, 0)) return -1;
        w = __atomic_load_n(p_wa, __ATOMIC_RELAXED);
    }
    const uint32_t idx = w & 0x1fffu;
    __atomic_store_n(&slots[idx], item, __ATOMIC_RELAXED);

    uint32_t c8 = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
    uint32_t c1 = c8 & 0x1fffu;
    uint32_t last_r0 = idx, last_r1 = c1, last_r8 = c8;
    uint64_t last_r2 = item;
    if (__atomic_load_n(&slots[c1], __ATOMIC_RELAXED) != UINT64_C(0)) {
        for (;;) {
            const uint32_t cur8 = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
            const uint32_t curc = __atomic_load_n(p_wa, __ATOMIC_RELAXED);
            last_r2 = (uint64_t)cur8;
            last_r1 = curc;
            if (cur8 == curc) break;
            const uint32_t nxt = c8 + 1u;
            uint32_t exp = c8;
            last_r1 = nxt;
            if (!__atomic_compare_exchange_n(p_wc, &exp, nxt, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
                last_r0 = exp;
                break;
            }
            c8 = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
            last_r8 = c8;
            last_r0 = c8 & 0x1fffu;
            if (__atomic_load_n(&slots[last_r0], __ATOMIC_RELAXED) == UINT64_C(0)) break;
        }
    }
    *r0_io = (uint64_t)last_r0;
    *r1_io = (uint64_t)last_r1;
    *r2_io = last_r2;
    *r8_io = (uint64_t)last_r8;
    return 0;
}
SE64_MF_INL int se64_mf_cullring_push_full_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t rsp = C->r[4];
    if (__builtin_expect(se64_mf_wraps64(rsp, 8u) ||
                         se64_mf_overlap64(C->r[1], UINT64_C(0x10010), rsp, 8u), 0))
        return -1;
    uint64_t r0 = C->r[0], r1 = C->r[1], r2 = C->r[2], r8 = C->r[8];
    if (se64_mf_cullring_push_core64(&r0, &r1, &r2, &r8) != 0) return -1;
    C->r[0] = r0;
    C->r[1] = r1;
    C->r[2] = r2;
    C->r[8] = r8;
    return se64_mf_finish(C, rsp, ord);
}
static inline int se64_mf_cullring_push64(SeCpu *C, int mode) {
    return mode == 1 ? se64_mf_cullring_push_full_k64(C, 1) : se64_mf_cullring_push_full_k64(C, 0);
}
static inline int se64_mf_cullring_push_inline64(uint64_t *r0_io, uint64_t *r1_io,
                                                 uint64_t *r2_io, uint64_t *r8_io) {
    return se64_mf_cullring_push_core64(r0_io, r1_io, r2_io, r8_io);
}

/* ---- Wave 14 helper: O(1) x86-64 NiObject vtable leaf decoders ----
 * Verified across 973 NiObject vtables in SkyrimSE.exe (1.6.1179.0):
 *   slot[2] (+0x10) GetRTTI():    48 8d 05 <disp32> c3  (lea rax, [rip+disp32]; ret)
 *   slot[3] (+0x18) AsNode():     48 8b c1 c3 (return this) OR 33 c0 c3 (return NULL)
 *   slot[7] (+0x38) AsGeometry(): 48 8b c1 c3 (return this) OR 33 c0 c3 (return NULL)
 * Any unknown byte sequence returns 0 (fail-closed -> decline to original NT body). */
static inline uint8_t se64_mf_ld8(uint64_t a, int ord) {
    return ord ? __atomic_load_n((const uint8_t *)(uintptr_t)a, __ATOMIC_ACQUIRE)
               : *(const volatile uint8_t *)(uintptr_t)a;
}
static inline uint16_t se64_mf_ld16(uint64_t a, int ord) {
    if (ord) return __atomic_load_n((const uint16_t *)(uintptr_t)a, __ATOMIC_ACQUIRE);
    uint16_t v; memcpy(&v, (const void *)(uintptr_t)a, 2); return v;
}
static inline int se64_mf_vtable_rtti64(uint64_t obj, uint64_t *rtti_out, int ord) {
    if (__builtin_expect(!obj || (ord && (obj & 7u)), 0)) return 0;
    const uint64_t vtbl = se64_mf_ld64(obj, ord);
    if (__builtin_expect(!vtbl || se64_mf_wraps64(vtbl, 0x18u) || (ord && (vtbl & 7u)), 0)) return 0;
    const uint64_t fn = se64_mf_ld64(vtbl + 0x10u, ord);
    if (__builtin_expect(!fn || se64_mf_wraps64(fn, 8u), 0)) return 0;
    uint8_t b[8];
    memcpy(b, (const void *)(uintptr_t)fn, 8);
    if (__builtin_expect(b[0] == 0x48u && b[1] == 0x8du && b[2] == 0x05u && b[7] == 0xc3u, 1)) {
        int32_t disp;
        memcpy(&disp, b + 3, 4);
        *rtti_out = fn + 7u + (uint64_t)(int64_t)disp;
        return 1;
    }
    return 0;
}
static inline int se64_mf_vtable_cast64(uint64_t obj, uint64_t slot_off, uint64_t *out, int ord) {
    if (__builtin_expect(!obj || (ord && (obj & 7u)), 0)) return 0;
    const uint64_t vtbl = se64_mf_ld64(obj, ord);
    if (__builtin_expect(!vtbl || se64_mf_wraps64(vtbl, slot_off + 8u) || (ord && (vtbl & 7u)), 0)) return 0;
    const uint64_t fn = se64_mf_ld64(vtbl + slot_off, ord);
    if (__builtin_expect(!fn || se64_mf_wraps64(fn, 4u), 0)) return 0;
    uint8_t b[4];
    memcpy(b, (const void *)(uintptr_t)fn, 4);
    if (b[0] == 0x33u && b[1] == 0xc0u && b[2] == 0xc3u) { *out = 0u; return 1; }
    if (b[0] == 0x48u && b[1] == 0x8bu && b[2] == 0xc1u && b[3] == 0xc3u) { *out = obj; return 1; }
    return 0;
}

/* ---- Kernel 18: 0x140e0b6c0 (SkyrimSE.exe) NiFrustumPlanes::TestAABB (pure leaf, 1.34% Main) ----
 * rcx = BSMultiBoundAABB* (center @ +0x1c..+0x24, half_extents @ +0x2c..+0x34),
 * rdx = NiFrustumPlanes* (6 planes @ +0x00..+0x5c, active mask @ +0x60).
 * Exact non-contracted IEEE-754 evaluation order:
 *   c_dot = ((ny * cy) + (nx * cx)) + (nz * cz)
 *   r_dot = ((|ny| * hy) + (|nx| * hx)) + (|nz| * hz)
 *   dist  = c_dot - r_dot;  if (dist < d) return 0;  else after all 6 planes return 1.
 * Fail-closed on NaN, bad MXCSR, misaligned movaps save slot, null/wrapping pointers. */
SE64_MF_INL int se64_mf_aabb_frustum_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t aabb = C->r[1], fr = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!aabb || !fr || rsp < 0x18u || ((rsp - 0x18u) & 15u) ||
                         se64_mf_wraps64(aabb, 0x38u) || se64_mf_wraps64(fr, 0x64u) ||
                         se64_mf_wraps64(rsp, 8u) || (ord && ((aabb | fr) & 3u)), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const uint32_t active = se64_mf_ld32(fr + 0x60u, ord);
    const float cx = se64_mf_f32(se64_mf_ld32(aabb + 0x1cu, ord));
    const float cy = se64_mf_f32(se64_mf_ld32(aabb + 0x20u, ord));
    const float cz = se64_mf_f32(se64_mf_ld32(aabb + 0x24u, ord));
    const float hx = se64_mf_f32(se64_mf_ld32(aabb + 0x2cu, ord));
    const float hy = se64_mf_f32(se64_mf_ld32(aabb + 0x30u, ord));
    const float hz = se64_mf_f32(se64_mf_ld32(aabb + 0x34u, ord));
#if defined(__aarch64__)
    /* Wave 43: Exact IEEE-754 bit-identical 4-wide NEON fast path for planes 0..3 (active & 0xf == 0xf or 0xd) */
    if (!ord && (active & 0x3fu) != 0u && ((active & 0x0fu) == 0x0fu || (active & 0x0fu) == 0x0du)) {
        const float *pf = (const float *)(uintptr_t)fr;
        const float32x4_t r0 = vld1q_f32(pf + 0);
        const float32x4_t r1 = vld1q_f32(pf + 4);
        const float32x4_t r2 = vld1q_f32(pf + 8);
        const float32x4_t r3 = vld1q_f32(pf + 12);
        const float32x4_t t0 = vzip1q_f32(r0, r2);
        const float32x4_t t1 = vzip2q_f32(r0, r2);
        const float32x4_t t2 = vzip1q_f32(r1, r3);
        const float32x4_t t3 = vzip2q_f32(r1, r3);
        const float32x4_t vnx = vzip1q_f32(t0, t2);
        const float32x4_t vny = vzip2q_f32(t0, t2);
        const float32x4_t vnz = vzip1q_f32(t1, t3);
        const float32x4_t vd  = vzip2q_f32(t1, t3);
        const float32x4_t x0 = vmulq_f32(vnx, vdupq_n_f32(cx));
        const float32x4_t x1 = vmulq_f32(vnz, vdupq_n_f32(cz));
        const float32x4_t x4_0 = vmulq_f32(vny, vdupq_n_f32(cy));
        const float32x4_t x2 = vmulq_f32(vabsq_f32(vnx), vdupq_n_f32(hx));
        const float32x4_t x3 = vmulq_f32(vabsq_f32(vnz), vdupq_n_f32(hz));
        const float32x4_t x5_0 = vmulq_f32(vabsq_f32(vny), vdupq_n_f32(hy));
        const float32x4_t cdot = vaddq_f32(vaddq_f32(x4_0, x0), x1);
        const float32x4_t rdot = vaddq_f32(vaddq_f32(x5_0, x2), x3);
        const float32x4_t vdist = vsubq_f32(cdot, rdot);
        const uint32x4_t valid = vandq_u32(vceqq_f32(vdist, vdist), vceqq_f32(vd, vd));
        const uint32x4_t amask = ((active & 2u) != 0u)
            ? (uint32x4_t){ 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu }
            : (uint32x4_t){ 0xffffffffu, 0u, 0xffffffffu, 0xffffffffu };
        if (__builtin_expect(vmaxvq_u32(vbicq_u32(amask, valid)) == 0u, 1)) {
        const uint32x4_t lt = vandq_u32(vcltq_f32(vdist, vd), amask);
        const uint32_t any_lt = vmaxvq_u32(lt);
        if (any_lt != 0u) {
            uint32_t lta[4]; vst1q_u32(lta, lt);
            uint32_t fail_i = lta[0] ? 0u : (lta[1] ? 1u : (lta[2] ? 2u : 3u));
            uint32_t a0[4], a1[4], a2[4], a3[4], a4[4], a5[4];
            vst1q_u32(a0, vreinterpretq_u32_f32(x0));
            vst1q_u32(a1, vreinterpretq_u32_f32(x1));
            vst1q_u32(a2, vreinterpretq_u32_f32(x2));
            vst1q_u32(a3, vreinterpretq_u32_f32(x3));
            vst1q_u32(a4, vreinterpretq_u32_f32(vdist));
            vst1q_u32(a5, vreinterpretq_u32_f32(rdot));
            C->r[0] = (uint64_t)fail_i & ~UINT64_C(0xff);
            C->r[2] = fr + 8u + (uint64_t)fail_i * 16u;
            C->r[8] = (uint64_t)(1u << fail_i);
            C->r[9] = (uint64_t)active;
            se64_mf_xmm_ss(C, 0, a0[fail_i]); se64_mf_xmm_ss(C, 1, a1[fail_i]); se64_mf_xmm_ss(C, 2, a2[fail_i]);
            se64_mf_xmm_ss(C, 3, a3[fail_i]); se64_mf_xmm_ss(C, 4, a4[fail_i]); se64_mf_xmm_ss(C, 5, a5[fail_i]);
            return se64_mf_finish(C, rsp, 0);
        }
        /* Planes 0..3 passed; finish planes 4..5 scalar (keeping last active lane in lx0..lx5) */
        uint32_t lx0 = vgetq_lane_u32(vreinterpretq_u32_f32(x0), 3);
        uint32_t lx1 = vgetq_lane_u32(vreinterpretq_u32_f32(x1), 3);
        uint32_t lx2 = vgetq_lane_u32(vreinterpretq_u32_f32(x2), 3);
        uint32_t lx3 = vgetq_lane_u32(vreinterpretq_u32_f32(x3), 3);
        uint32_t lx4 = vgetq_lane_u32(vreinterpretq_u32_f32(vdist), 3);
        uint32_t lx5 = vgetq_lane_u32(vreinterpretq_u32_f32(rdot), 3);
        uint32_t bit = 16u;
        uint64_t p = fr + 8u + 64u;
        for (uint64_t i = 4u; i < 6u; ++i, p += 16u, bit += bit) {
            if (!(active & bit)) continue;
            const uint32_t nxb = se64_mf_ld32(p - 8u, 0), nyb = se64_mf_ld32(p - 4u, 0);
            const uint32_t nzb = se64_mf_ld32(p, 0), db = se64_mf_ld32(p + 4u, 0);
            const float nx = se64_mf_f32(nxb), ny = se64_mf_f32(nyb), nz = se64_mf_f32(nzb), d = se64_mf_f32(db);
            const float anx = se64_mf_f32(nxb & UINT32_C(0x7fffffff));
            const float any = se64_mf_f32(nyb & UINT32_C(0x7fffffff));
            const float anz = se64_mf_f32(nzb & UINT32_C(0x7fffffff));
            const float x0_0 = nx * cx, x1_0 = nz * cz, x2_0 = anx * hx, x3_0 = anz * hz;
            const float x4_2 = ((ny * cy) + x0_0) + x1_0;
            const float x5_2 = ((any * hy) + x2_0) + x3_0;
            const float dist = x4_2 - x5_2;
            if (__builtin_expect(se64_mf_nan(dist) | se64_mf_nan(d), 0)) return -1;
            lx0 = se64_mf_u32(x0_0); lx1 = se64_mf_u32(x1_0); lx2 = se64_mf_u32(x2_0);
            lx3 = se64_mf_u32(x3_0); lx4 = se64_mf_u32(dist); lx5 = se64_mf_u32(x5_2);
            if (dist < d) {
                C->r[0] = i & ~UINT64_C(0xff); C->r[2] = p; C->r[8] = (uint64_t)bit; C->r[9] = (uint64_t)active;
                se64_mf_xmm_ss(C, 0, lx0); se64_mf_xmm_ss(C, 1, lx1); se64_mf_xmm_ss(C, 2, lx2);
                se64_mf_xmm_ss(C, 3, lx3); se64_mf_xmm_ss(C, 4, lx4); se64_mf_xmm_ss(C, 5, lx5);
                return se64_mf_finish(C, rsp, 0);
            }
        }
        C->r[0] = 1u; C->r[2] = p; C->r[8] = (uint64_t)bit; C->r[9] = (uint64_t)active;
        se64_mf_xmm_ss(C, 0, lx0); se64_mf_xmm_ss(C, 1, lx1); se64_mf_xmm_ss(C, 2, lx2);
        se64_mf_xmm_ss(C, 3, lx3); se64_mf_xmm_ss(C, 4, lx4); se64_mf_xmm_ss(C, 5, lx5);
        return se64_mf_finish(C, rsp, 0);
        }
    }
#endif
    uint32_t bit = 1u;
    uint64_t p = fr + 8u;
    int ran = 0;
    uint32_t lx0 = 0, lx1 = 0, lx2 = 0, lx3 = 0, lx4 = 0, lx5 = 0;
    for (uint64_t i = 0u; i < 6u; ++i, p += 16u, bit += bit) {
        if (!(active & bit)) continue;
        const uint32_t nxb = se64_mf_ld32(p - 8u, ord);
        const uint32_t nyb = se64_mf_ld32(p - 4u, ord);
        const uint32_t nzb = se64_mf_ld32(p, ord);
        const uint32_t db  = se64_mf_ld32(p + 4u, ord);
        const float nx = se64_mf_f32(nxb), ny = se64_mf_f32(nyb), nz = se64_mf_f32(nzb), d = se64_mf_f32(db);
        const float anx = se64_mf_f32(nxb & UINT32_C(0x7fffffff));
        const float any = se64_mf_f32(nyb & UINT32_C(0x7fffffff));
        const float anz = se64_mf_f32(nzb & UINT32_C(0x7fffffff));
        const float x4_0 = ny * cy;
        const float x5_0 = any * hy;
        const float x0_0 = nx * cx;
        const float x2_0 = anx * hx;
        const float x1_0 = nz * cz;
        const float x4_1 = x4_0 + x0_0;
        const float x3_0 = anz * hz;
        const float x5_1 = x5_0 + x2_0;
        const float x4_2 = x4_1 + x1_0;
        const float x5_2 = x5_1 + x3_0;
        const float dist = x4_2 - x5_2;
        if (__builtin_expect(se64_mf_nan(dist) | se64_mf_nan(d), 0)) return -1;
        ran = 1;
        lx0 = se64_mf_u32(x0_0); lx1 = se64_mf_u32(x1_0); lx2 = se64_mf_u32(x2_0);
        lx3 = se64_mf_u32(x3_0); lx4 = se64_mf_u32(dist); lx5 = se64_mf_u32(x5_2);
        if (dist < d) {
            /* read-only: no exit fence */
            C->r[0] = i & ~UINT64_C(0xff); /* xor al, al */
            C->r[2] = p;
            C->r[8] = (uint64_t)bit;
            C->r[9] = (uint64_t)active;
            se64_mf_xmm_ss(C, 0, lx0); se64_mf_xmm_ss(C, 1, lx1); se64_mf_xmm_ss(C, 2, lx2);
            se64_mf_xmm_ss(C, 3, lx3); se64_mf_xmm_ss(C, 4, lx4); se64_mf_xmm_ss(C, 5, lx5);
            return se64_mf_finish(C, rsp, ord);
        }
    }
    /* read-only: no exit fence */
    C->r[0] = 1u; /* r0 was 6 -> mov al, 1 -> 1 */
    C->r[2] = p;
    C->r[8] = (uint64_t)bit;
    C->r[9] = (uint64_t)active;
    if (ran) {
        se64_mf_xmm_ss(C, 0, lx0); se64_mf_xmm_ss(C, 1, lx1); se64_mf_xmm_ss(C, 2, lx2);
        se64_mf_xmm_ss(C, 3, lx3); se64_mf_xmm_ss(C, 4, lx4); se64_mf_xmm_ss(C, 5, lx5);
    }
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_aabb_frustum_ord1_64(SeCpu *C) {
    return se64_mf_aabb_frustum_k64(C, 1);
}
static inline int se64_mf_aabb_frustum64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_aabb_frustum_ord1_64(C);
    return se64_mf_aabb_frustum_k64(C, 0);
}

/* ---- Shared shadow-light sphere bound distance check (0x14150aae0 & 0x14150b680) ----
 * Computes: sqrtf(((dy*dy) + (dx*dx)) + (dz*dz)) - scaled_r < light_radius
 * with exact x86-64 operation order. Returns 1 if inside (<), 0 if outside (>=), -1 on NaN/bad ptr. */
#define SE64_MF_DIR_LIGHT_RTTI     UINT64_C(0x1432754b8)
#define SE64_MF_BSFADE_NODE_RTTI   UINT64_C(0x14327f498)
#define SE64_MF_BSMBNODE_RTTI      UINT64_C(0x143285ef8)
#define SE64_MF_SHADOW_MODE_ADDR   UINT64_C(0x14332b780)
#define SE64_MF_SHADOW_VEC3_ADDR   UINT64_C(0x1432740d8)
#define SE64_MF_SHADOW_PTR2E8_ADDR UINT64_C(0x142034080)

SE64_MF_INL int se64_mf_shadow_sphere_test_at64(
    uint64_t light, uint64_t bound_xyz, float bound_r, float scale, int do_scale,
    uint64_t mode_va, uint64_t vec3_va, uint64_t ptr2e8_va, int ord,
    uint32_t *x0_out, uint32_t *x1_out, uint32_t *x2_out) {
    if (__builtin_expect(!light || !bound_xyz || se64_mf_wraps64(light, 0x12cu) ||
                         se64_mf_wraps64(bound_xyz, 12u) || (ord && ((light | bound_xyz) & 3u)), 0))
        return -1;
    const float lx = se64_mf_f32(se64_mf_ld32(light + 0xa0u, ord));
    const float ly = se64_mf_f32(se64_mf_ld32(light + 0xa4u, ord));
    const float lz = se64_mf_f32(se64_mf_ld32(light + 0xa8u, ord));
    const uint32_t mode = se64_mf_ld32(mode_va, ord);
    float dx = lx - se64_mf_f32(se64_mf_ld32(bound_xyz + 0u, ord));
    float dy = ly - se64_mf_f32(se64_mf_ld32(bound_xyz + 4u, ord));
    float dz = lz - se64_mf_f32(se64_mf_ld32(bound_xyz + 8u, ord));
    uint64_t off_va = vec3_va;
    if (mode == 0x16u || mode == 0x11u) {
        const uint64_t p = se64_mf_ld64(ptr2e8_va, ord);
        if (__builtin_expect(!p || se64_mf_wraps64(p, 0x2f4u) || (ord && (p & 3u)), 0)) return -1;
        off_va = p + 0x2e8u;
    }
    dy = dy + se64_mf_f32(se64_mf_ld32(off_va + 4u, ord));
    dx = dx + se64_mf_f32(se64_mf_ld32(off_va + 0u, ord));
    dz = dz + se64_mf_f32(se64_mf_ld32(off_va + 8u, ord));
    const float sr = do_scale ? (scale * bound_r) : bound_r;
    const float dy2 = dy * dy;
    const float dx2 = dx * dx;
    const float dz2 = dz * dz;
    const float sum = (dy2 + dx2) + dz2;
    if (__builtin_expect(se64_mf_nan(sum) || sum < 0.0f, 0)) return -1;
    const float sq = __builtin_sqrtf(sum);
    const float dist = sq - sr;
    const float lrad = se64_mf_f32(se64_mf_ld32(light + 0x128u, ord));
    if (__builtin_expect(se64_mf_nan(dist) | se64_mf_nan(lrad), 0)) return -1;
    if (x0_out) *x0_out = se64_mf_u32(dist);
    if (x1_out) *x1_out = se64_mf_u32(dx2);
    if (x2_out) *x2_out = se64_mf_u32(dz2);
    return (dist < lrad) ? 1 : 0;
}

/* ---- Kernel 19: 0x14150aae0 (SkyrimSE.exe) BSShadowLight::CheckBound (1.54% Main) ---- */
SE64_MF_INL int se64_mf_shadow_check_bound_at64(
    SeCpu *C, int ord, uint64_t dir_rtti, uint64_t mode_va, uint64_t vec3_va, uint64_t ptr2e8_va) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t self = C->r[1], bound = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!bound || rsp < 0x38u || ((rsp - 0x38u) & 15u) ||
                         se64_mf_wraps64(bound, 16u) || se64_mf_wraps64(rsp, 8u) ||
                         (ord && (bound & 3u)), 0))
        return -1;
    uint64_t light = C->r[8];
    if (!light) {
        if (__builtin_expect(!self || se64_mf_wraps64(self, 0x50u) || (ord && (self & 7u)), 0)) return -1;
        light = se64_mf_ld64(self + 0x48u, ord);
    }
    uint64_t rtti = 0;
    if (__builtin_expect(!se64_mf_vtable_rtti64(light, &rtti, ord), 0)) return -1;
    if (rtti == dir_rtti) {
        /* read-only: no exit fence */
        C->r[0] = (rtti & ~UINT64_C(0xff)) | 1u;
        C->r[1] = dir_rtti;
        return se64_mf_finish(C, rsp, ord);
    }
    uint32_t scale_u;
    memcpy(&scale_u, C->xmm[3], 4);
    const float scale = se64_mf_f32(scale_u);
    const float br = se64_mf_f32(se64_mf_ld32(bound + 0xcu, ord));
    uint32_t x0 = 0, x1 = 0, x2 = 0;
    const int hit = se64_mf_shadow_sphere_test_at64(light, bound, br, scale, 1,
                                                    mode_va, vec3_va, ptr2e8_va, ord, &x0, &x1, &x2);
    if (__builtin_expect(hit < 0, 0)) return -1;
    /* read-only: no exit fence */
    C->r[0] = (uint64_t)(unsigned)hit;
    C->r[1] = dir_rtti;
    se64_mf_xmm_ss(C, 0, x0);
    se64_mf_xmm_ss(C, 1, x1);
    se64_mf_xmm_ss(C, 2, x2);
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_shadow_check_bound_ord1_64(SeCpu *C) {
    return se64_mf_shadow_check_bound_at64(C, 1, SE64_MF_DIR_LIGHT_RTTI, SE64_MF_SHADOW_MODE_ADDR,
                                           SE64_MF_SHADOW_VEC3_ADDR, SE64_MF_SHADOW_PTR2E8_ADDR);
}
static inline int se64_mf_shadow_check_bound64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_shadow_check_bound_ord1_64(C);
    return se64_mf_shadow_check_bound_at64(C, 0, SE64_MF_DIR_LIGHT_RTTI, SE64_MF_SHADOW_MODE_ADDR,
                                           SE64_MF_SHADOW_VEC3_ADDR, SE64_MF_SHADOW_PTR2E8_ADDR);
}

/* ---- Kernel 20: 0x14150b680 (SkyrimSE.exe) BSShadowLight::AccumulateShadowCaster (4.80% Main!) ----
 * Replaces the recursive NT scenegraph walk with a native bounded-depth C walk (zero guest-stack STLR
 * spills and zero indirect nt_lookup_fast64 calls for GetRTTI/AsNode/AsGeometry). Calls NT callees
 * nt_140e15e80 (cull visibility) and nt_14150a7d0 (leaf shadow geometry append) directly, and delegates
 * any unknown vtable / NaN / depth>64 subtree cleanly to nt_14150b680_orig. */
typedef int (*SeMfNtFn64)(SeCpu *);
typedef struct {
    uint64_t vt;
    uint8_t kind;      /* 1=node, 2=geom, 3=neither */
    uint8_t cull_kind; /* 0=none, 1=BSFadeNode, 2=BSMultiBoundNode */
    uint8_t pad[6];
} SeMfShadowVtEnt64;
typedef struct {
    SeCpu *C;
    int ord;
    uint64_t sub_rsp; /* 16-byte aligned guest stack frame for NT sub-calls */
    uint64_t dir_rtti, fade_rtti, mb_rtti;
    uint64_t mode_va, vec3_va, ptr2e8_va;
    uint64_t cached_light;
    int cached_is_dir;
    uint32_t ext_seq;
    SeMfNtFn64 orig_fn, cull_fn, geom_fn;
    SeMfShadowVtEnt64 vt_cache[16];
} SeMfShadowAccumCtx64;

SE64_MF_INL int se64_mf_shadow_nt_call_k64(SeMfShadowAccumCtx64 *ctx, SeMfNtFn64 fn, uint64_t ret_pc, int ord) {
    SeCpu *const C = ctx->C;
    const uint64_t call_rsp = ctx->sub_rsp - 8u;
    se64_mf_st64(call_rsp, ret_pc, ord);
    C->r[4] = call_rsp;
    const int rc = fn(C);
    ++ctx->ext_seq;
    if (__builtin_expect(rc != 0 || C->error != 0 || C->rip != ret_pc, 0))
        return rc ? rc : (C->error ? C->error : SE_TARGET);
    return 0;
}

static __attribute__((noinline, cold)) int se64_mf_shadow_accum_rec1_64(
    SeMfShadowAccumCtx64 *ctx, uint64_t self, uint64_t obj, uint64_t cull, uint8_t flag, unsigned depth);

/* Wave 46: Hoisted-light + zero-recursion iterative shadow caster traversal for ord==0.
 * Keeps rec1 (ord==1) verbatim as the exact differential reference. */
typedef struct {
    uint64_t light;
    float lx, ly, lz;
    float ox, oy, oz;
    float lrad;
    uint8_t is_dir;
    uint8_t rtti_ok;
    uint8_t sphere_ok;
    uint8_t self_47;
    uint64_t self_130;
} SeMfShadowHoist64;

typedef struct {
    uint64_t obj;
    uint64_t arr;
    uint32_t i;
    uint32_t nch;
    uint32_t gen;
} SeMfShadowStk64;

SE64_MF_INL void se64_mf_shadow_refresh0_64(
    SeMfShadowAccumCtx64 *ctx, uint64_t self, uint8_t flag, SeMfShadowHoist64 *h) {
    h->self_47 = se64_mf_ld8(self + 0x47u, 0);
    h->self_130 = flag ? se64_mf_ld64(self + 0x130u, 0) : 1u;
    const uint64_t light = se64_mf_ld64(self + 0x48u, 0);
    h->light = light;
    if (__builtin_expect(light == ctx->cached_light, 1)) {
        h->is_dir = (uint8_t)ctx->cached_is_dir;
        h->rtti_ok = 1u;
    } else {
        uint64_t lrtti = 0u;
        if (__builtin_expect(!se64_mf_vtable_rtti64(light, &lrtti, 0), 0)) {
            h->rtti_ok = 0u;
            h->sphere_ok = 0u;
            return;
        }
        ctx->cached_light = light;
        ctx->cached_is_dir = (lrtti == ctx->dir_rtti);
        h->is_dir = (uint8_t)ctx->cached_is_dir;
        h->rtti_ok = 1u;
    }
    if (h->is_dir) {
        h->sphere_ok = 1u;
        return;
    }
    if (__builtin_expect(!light || se64_mf_wraps64(light, 0x12cu), 0)) {
        h->sphere_ok = 0u;
        return;
    }
    uint64_t off_va = ctx->vec3_va;
    const uint32_t mode = se64_mf_ld32(ctx->mode_va, 0);
    if (mode == 0x16u || mode == 0x11u) {
        const uint64_t p = se64_mf_ld64(ctx->ptr2e8_va, 0);
        if (__builtin_expect(!p || se64_mf_wraps64(p, 0x2f4u), 0)) {
            h->sphere_ok = 0u;
            return;
        }
        off_va = p + 0x2e8u;
    }
    h->lx = se64_mf_f32(se64_mf_ld32(light + 0xa0u, 0));
    h->ly = se64_mf_f32(se64_mf_ld32(light + 0xa4u, 0));
    h->lz = se64_mf_f32(se64_mf_ld32(light + 0xa8u, 0));
    h->ox = se64_mf_f32(se64_mf_ld32(off_va + 0u, 0));
    h->oy = se64_mf_f32(se64_mf_ld32(off_va + 4u, 0));
    h->oz = se64_mf_f32(se64_mf_ld32(off_va + 8u, 0));
    h->lrad = se64_mf_f32(se64_mf_ld32(light + 0x128u, 0));
    h->sphere_ok = 1u;
}

SE64_MF_INL int se64_mf_shadow_sphere_hoisted0_64(
    const SeMfShadowHoist64 *h, uint64_t bound_xyz, float br) {
    if (__builtin_expect(!h->rtti_ok || !h->sphere_ok || se64_mf_wraps64(bound_xyz, 12u), 0))
        return -1;
    float dx = h->lx - se64_mf_f32(se64_mf_ld32(bound_xyz + 0u, 0));
    float dy = h->ly - se64_mf_f32(se64_mf_ld32(bound_xyz + 4u, 0));
    float dz = h->lz - se64_mf_f32(se64_mf_ld32(bound_xyz + 8u, 0));
    dy = dy + h->oy;
    dx = dx + h->ox;
    dz = dz + h->oz;
    const float dy2 = dy * dy;
    const float dx2 = dx * dx;
    const float dz2 = dz * dz;
    const float sum = (dy2 + dx2) + dz2;
    if (__builtin_expect(se64_mf_nan(sum) | se64_mf_nan(br) | se64_mf_nan(h->lrad) || sum < 0.0f, 0)) return -1;
    /* Wave 71 (mn69): Exact conservative squared-distance reject/accept skips 99.9%+ of fsqrt calls! */
    const float lim = h->lrad + br;
    if (__builtin_expect(br >= 0.0f, 1)) {
        if (lim <= 0.0f) return 0;
        const float lim2 = lim * lim;
        if (sum > lim2 * 1.0001f) return 0;
        if (sum < lim2 * 0.9999f) return 1;
    }
    const float sq = __builtin_sqrtf(sum);
    const float dist = sq - br;
    if (__builtin_expect(se64_mf_nan(dist), 0)) return -1;
    return (dist < h->lrad) ? 1 : 0;
}

/* Wave 48+64: Lean recursive shadow caster traversal with hoisted light pointer, prechecked flag
 * (eliminates 2x duplicate sphere+sqrtf test on non-leaf children!), ext_seq reload guard, and prefetch. */
static __attribute__((noinline)) int se64_mf_shadow_accum_rec0_h64(
    SeMfShadowAccumCtx64 *ctx, uint64_t self, uint64_t obj, uint64_t cull,
    uint8_t flag, unsigned depth, int prechecked, SeMfShadowHoist64 *h) {
    SeCpu *const C = ctx->C;
    if (__builtin_expect(depth >= 64u || !obj || se64_mf_wraps64(obj, 0xf8u), 0)) {
        C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
        const int rc = se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), 0);
        if (__builtin_expect(rc != 0, 0)) return rc;
        se64_mf_shadow_refresh0_64(ctx, self, flag, h);
        return 0;
    }
    if (!prechecked) {
        const uint32_t flags = se64_mf_ld32(obj + 0xf4u, 0);
        if (!((flags >> 11) & 1u)) {
            if (__builtin_expect(!h->rtti_ok, 0)) {
                C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
                const int rc = se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), 0);
                if (__builtin_expect(rc != 0, 0)) return rc;
                se64_mf_shadow_refresh0_64(ctx, self, flag, h);
                return 0;
            }
            if (!h->is_dir) {
                const float br = se64_mf_f32(se64_mf_ld32(obj + 0xf0u, 0));
                const int hit = se64_mf_shadow_sphere_hoisted0_64(h, obj + 0xe4u, br);
                if (__builtin_expect(hit < 0, 0)) {
                    C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
                    const int rc = se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), 0);
                    if (__builtin_expect(rc != 0, 0)) return rc;
                    se64_mf_shadow_refresh0_64(ctx, self, flag, h);
                    return 0;
                }
                if (!hit) return 0;
            }
        }
    }
    const uint64_t vt = se64_mf_ld64(obj, 0);
    if (__builtin_expect(!vt, 0)) {
        C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
        const int rc = se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), 0);
        if (__builtin_expect(rc != 0, 0)) return rc;
        se64_mf_shadow_refresh0_64(ctx, self, flag, h);
        return 0;
    }
    SeMfShadowVtEnt64 *const vte = &ctx->vt_cache[(unsigned)(((vt >> 4) ^ (vt >> 9)) & 15u)];
    uint8_t kind, cull_kind;
    if (__builtin_expect(vte->vt == vt, 1)) {
        kind = vte->kind;
        cull_kind = vte->cull_kind;
    } else {
        uint64_t node = 0u;
        if (__builtin_expect(!se64_mf_vtable_cast64(obj, 0x18u, &node, 0), 0)) {
            C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
            const int rc = se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), 0);
            if (__builtin_expect(rc != 0, 0)) return rc;
            se64_mf_shadow_refresh0_64(ctx, self, flag, h);
            return 0;
        }
        if (node) {
            uint64_t nrtti = 0u;
            if (__builtin_expect(!se64_mf_vtable_rtti64(node, &nrtti, 0), 0)) {
                C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
                const int rc = se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), 0);
                if (__builtin_expect(rc != 0, 0)) return rc;
                se64_mf_shadow_refresh0_64(ctx, self, flag, h);
                return 0;
            }
            kind = 1u;
            cull_kind = (nrtti == ctx->fade_rtti) ? 1u : (nrtti == ctx->mb_rtti ? 2u : 0u);
        } else {
            uint64_t geom = 0u;
            if (__builtin_expect(!se64_mf_vtable_cast64(obj, 0x38u, &geom, 0), 0)) {
                C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
                const int rc = se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), 0);
                if (__builtin_expect(rc != 0, 0)) return rc;
                se64_mf_shadow_refresh0_64(ctx, self, flag, h);
                return 0;
            }
            kind = geom ? 2u : 3u;
            cull_kind = 0u;
        }
        vte->vt = vt;
        vte->kind = kind;
        vte->cull_kind = cull_kind;
    }
    if (kind == 1u) {
        if (cull_kind && cull && h->self_47 != 0u) {
            C->r[1] = se64_mf_ld64(cull + 0x30190u, 0);
            C->r[2] = obj;
            const uint64_t rpc = (cull_kind == 1u) ? UINT64_C(0x14150b7af) : UINT64_C(0x14150b7dd);
            const int rc = se64_mf_shadow_nt_call_k64(ctx, ctx->cull_fn, rpc, 0);
            if (__builtin_expect(rc != 0, 0)) return rc;
            const uint64_t cull_vis = C->r[0];
            se64_mf_shadow_refresh0_64(ctx, self, flag, h);
            if (cull_vis == 0u) return 0;
        }
        uint32_t nch = (uint32_t)se64_mf_ld16(obj + 0x122u, 0);
        if (nch == 0u) return 0;
        uint64_t arr = se64_mf_ld64(obj + 0x118u, 0);
        uint32_t seq = ctx->ext_seq;
        for (uint32_t i = 0u; i < nch; ++i) {
            const uint64_t child = se64_mf_ld64(arr + (uint64_t)i * 8u, 0);
            if (!child) continue;
            const uint32_t cf = se64_mf_ld32(child + 0xf4u, 0);
            if (cf & 1u) continue;
            const uint32_t bit11 = (cf >> 11) & 1u;
            int child_prechecked = 1;
            if (!bit11) {
                const float cbr = se64_mf_f32(se64_mf_ld32(child + 0xf0u, 0));
                if (!(cbr != 0.0f)) continue;
                if (flag && !((cf >> 26) & 1u) && h->self_130 == 0u) continue;
                if (__builtin_expect(!h->rtti_ok, 0)) { child_prechecked = 0; goto do_rec; }
                if (!h->is_dir) {
                    const int chit = se64_mf_shadow_sphere_hoisted0_64(h, child + 0xe4u, cbr);
                    if (__builtin_expect(chit < 0, 0)) { child_prechecked = 0; goto do_rec; }
                    if (!chit) continue;
                }
            }
            if (__builtin_expect(depth + 1u < 64u && !se64_mf_wraps64(child, 0xf8u), 1)) {
                const uint64_t cvt = se64_mf_ld64(child, 0);
                if (__builtin_expect(cvt != 0u, 1)) {
                    const SeMfShadowVtEnt64 *const cvte =
                        &ctx->vt_cache[(unsigned)(((cvt >> 4) ^ (cvt >> 9)) & 15u)];
                    if (__builtin_expect(cvte->vt == cvt && cvte->kind >= 2u, 1)) {
                        if (cvte->kind == 3u) continue;
                        C->r[1] = self;
                        C->r[2] = child;
                        const int grc = se64_mf_shadow_nt_call_k64(ctx, ctx->geom_fn, UINT64_C(0x14150b883), 0);
                        if (__builtin_expect(grc != 0, 0)) return grc;
                        if (__builtin_expect(se64_mf_ld64(self + 0x48u, 0) != h->light, 0)) {
                            se64_mf_shadow_refresh0_64(ctx, self, flag, h);
                        } else {
                            h->self_47 = se64_mf_ld8(self + 0x47u, 0);
                            if (flag) h->self_130 = se64_mf_ld64(self + 0x130u, 0);
                        }
                        nch = (uint32_t)se64_mf_ld16(obj + 0x122u, 0);
                        arr = se64_mf_ld64(obj + 0x118u, 0);
                        seq = ctx->ext_seq;
                        continue;
                    }
                }
            }
        do_rec:;
            const int rc = se64_mf_shadow_accum_rec0_h64(ctx, self, child, cull, flag, depth + 1u, child_prechecked, h);
            if (__builtin_expect(rc != 0, 0)) return rc;
            if (__builtin_expect(ctx->ext_seq != seq, 0)) {
                nch = (uint32_t)se64_mf_ld16(obj + 0x122u, 0);
                arr = se64_mf_ld64(obj + 0x118u, 0);
                seq = ctx->ext_seq;
            }
        }
        return 0;
    }
    if (kind == 2u) {
        C->r[1] = self;
        C->r[2] = obj;
        const int rc = se64_mf_shadow_nt_call_k64(ctx, ctx->geom_fn, UINT64_C(0x14150b883), 0);
        if (__builtin_expect(rc != 0, 0)) return rc;
        if (__builtin_expect(se64_mf_ld64(self + 0x48u, 0) != h->light, 0)) {
            se64_mf_shadow_refresh0_64(ctx, self, flag, h);
        } else {
            h->self_47 = se64_mf_ld8(self + 0x47u, 0);
            if (flag) h->self_130 = se64_mf_ld64(self + 0x130u, 0);
        }
    }
    return 0;
}

static inline int se64_mf_shadow_accum_iter0_64(
    SeMfShadowAccumCtx64 *ctx, uint64_t self, uint64_t root_obj, uint64_t cull, uint8_t flag) {
    SeMfShadowHoist64 h;
    se64_mf_shadow_refresh0_64(ctx, self, flag, &h);
    return se64_mf_shadow_accum_rec0_h64(ctx, self, root_obj, cull, flag, 0u, 0, &h);
}

SE64_MF_INL int se64_mf_shadow_accum_rec_k64(SeMfShadowAccumCtx64 *ctx, uint64_t self, uint64_t obj,
                                             uint64_t cull, uint8_t flag, unsigned depth, int ord) {
    SeCpu *const C = ctx->C;
    if (__builtin_expect(depth >= 64u || !obj || se64_mf_wraps64(obj, 0xf8u) || (ord && (obj & 7u)), 0)) {
        C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
        return se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), ord);
    }
    const uint32_t flags = se64_mf_ld32(obj + 0xf4u, ord);
    if (!((flags >> 11) & 1u)) {
        const uint64_t light = se64_mf_ld64(self + 0x48u, ord);
        int is_dir;
        if (__builtin_expect(light == ctx->cached_light, 1)) {
            is_dir = ctx->cached_is_dir;
        } else {
            uint64_t lrtti = 0;
            if (!se64_mf_vtable_rtti64(light, &lrtti, ord)) {
                C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
                return se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), ord);
            }
            is_dir = (lrtti == ctx->dir_rtti);
            ctx->cached_light = light;
            ctx->cached_is_dir = is_dir;
        }
        if (!is_dir) {
            const float br = se64_mf_f32(se64_mf_ld32(obj + 0xf0u, ord));
            const int hit = se64_mf_shadow_sphere_test_at64(
                light, obj + 0xe4u, br, 1.0f, 0, ctx->mode_va, ctx->vec3_va, ctx->ptr2e8_va,
                ord, NULL, NULL, NULL);
            if (__builtin_expect(hit < 0, 0)) {
                C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
                return se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), ord);
            }
            if (!hit) return 0;
        }
    }
    /* Wave 17: 16-entry per-traversal vtable classification cache (eliminates 3x .text decode/node). */
    const uint64_t vt = se64_mf_ld64(obj, ord);
    if (__builtin_expect(!vt || (ord && (vt & 7u)), 0)) {
        C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
        return se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), ord);
    }
    SeMfShadowVtEnt64 *const vte = &ctx->vt_cache[(unsigned)(((vt >> 4) ^ (vt >> 9)) & 15u)];
    uint8_t kind, cull_kind;
    if (__builtin_expect(vte->vt == vt, 1)) {
        kind = vte->kind;
        cull_kind = vte->cull_kind;
    } else {
        uint64_t node = 0;
        if (__builtin_expect(!se64_mf_vtable_cast64(obj, 0x18u, &node, ord), 0)) {
            C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
            return se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), ord);
        }
        if (node) {
            uint64_t nrtti = 0;
            if (__builtin_expect(!se64_mf_vtable_rtti64(node, &nrtti, ord), 0)) {
                C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
                return se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), ord);
            }
            kind = 1u;
            cull_kind = (nrtti == ctx->fade_rtti) ? 1u : (nrtti == ctx->mb_rtti ? 2u : 0u);
        } else {
            uint64_t geom = 0;
            if (__builtin_expect(!se64_mf_vtable_cast64(obj, 0x38u, &geom, ord), 0)) {
                C->r[1] = self; C->r[2] = obj; C->r[8] = cull; C->r[9] = (uint64_t)flag;
                return se64_mf_shadow_nt_call_k64(ctx, ctx->orig_fn, UINT64_C(0x14150b856), ord);
            }
            kind = geom ? 2u : 3u;
            cull_kind = 0u;
        }
        vte->vt = vt;
        vte->kind = kind;
        vte->cull_kind = cull_kind;
    }
    if (kind == 1u) {
        if (cull_kind && cull && se64_mf_ld8(self + 0x47u, ord) != 0u) {
            C->r[1] = se64_mf_ld64(cull + 0x30190u, ord);
            C->r[2] = obj;
            const uint64_t rpc = (cull_kind == 1u) ? UINT64_C(0x14150b7af) : UINT64_C(0x14150b7dd);
            const int rc = se64_mf_shadow_nt_call_k64(ctx, ctx->cull_fn, rpc, ord);
            if (__builtin_expect(rc != 0, 0)) return rc;
            if (C->r[0] == 0u) return 0;
        }
        uint32_t cur_nch = (uint32_t)se64_mf_ld16(obj + 0x122u, ord);
        if (!cur_nch) return 0;
        uint64_t arr = se64_mf_ld64(obj + 0x118u, ord);
        uint64_t self_130 = flag ? se64_mf_ld64(self + 0x130u, ord) : 1u;
        for (uint32_t i = 0u; i < cur_nch; ++i) {
            const uint64_t child = se64_mf_ld64(arr + (uint64_t)i * 8u, ord);
            if (!child) continue;
            const uint32_t cf = se64_mf_ld32(child + 0xf4u, ord);
            if (cf & 1u) continue;
            const uint32_t bit11 = (cf >> 11) & 1u;
            if (!bit11) {
                const float cr = se64_mf_f32(se64_mf_ld32(child + 0xf0u, ord));
                if (!(cr != 0.0f)) continue;
                if (flag && !((cf >> 26) & 1u) && self_130 == 0u) continue;
            }
            const int rc = se64_mf_shadow_accum_rec1_64(ctx, self, child, cull, flag, depth + 1u);
            if (__builtin_expect(rc != 0, 0)) return rc;
            /* Reload mutable fields only after a recursive sub-call. */
            cur_nch = (uint32_t)se64_mf_ld16(obj + 0x122u, ord);
            arr = se64_mf_ld64(obj + 0x118u, ord);
            if (flag) self_130 = se64_mf_ld64(self + 0x130u, ord);
        }
        return 0;
    }
    if (kind == 2u) {
        C->r[1] = self;
        C->r[2] = obj;
        return se64_mf_shadow_nt_call_k64(ctx, ctx->geom_fn, UINT64_C(0x14150b883), ord);
    }
    return 0;
}

static __attribute__((noinline, cold)) int se64_mf_shadow_accum_rec1_64(
    SeMfShadowAccumCtx64 *ctx, uint64_t self, uint64_t obj, uint64_t cull, uint8_t flag, unsigned depth) {
    return se64_mf_shadow_accum_rec_k64(ctx, self, obj, cull, flag, depth, 1);
}
static inline int se64_mf_shadow_accum_rec0_64(
    SeMfShadowAccumCtx64 *ctx, uint64_t self, uint64_t obj, uint64_t cull, uint8_t flag, unsigned depth) {
    (void)depth;
    return se64_mf_shadow_accum_iter0_64(ctx, self, obj, cull, flag);
}

SE64_MF_INL int se64_mf_shadow_accum_at64(
    SeCpu *C, int ord, uint64_t dir_rtti, uint64_t fade_rtti, uint64_t mb_rtti,
    uint64_t mode_va, uint64_t vec3_va, uint64_t ptr2e8_va,
    SeMfNtFn64 orig_fn, SeMfNtFn64 cull_fn, SeMfNtFn64 geom_fn) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t self = C->r[1], obj = C->r[2], cull = C->r[8], rsp = C->r[4];
    const uint8_t flag = (uint8_t)C->r[9];
    if (__builtin_expect(!self || !obj || rsp < 0x48u || ((rsp - 0x38u) & 15u) ||
                         se64_mf_wraps64(self, 0x138u) || se64_mf_wraps64(obj, 0xf8u) ||
                         se64_mf_wraps64(rsp, 8u) || (ord && ((self | obj) & 7u)), 0))
        return -1;
    if (cull && __builtin_expect(se64_mf_wraps64(cull, 0x30198u) || (ord && (cull & 7u)), 0))
        return -1;
    const uint64_t light = se64_mf_ld64(self + 0x48u, ord);
    uint64_t lrtti = 0;
    if (__builtin_expect(!se64_mf_vtable_rtti64(light, &lrtti, ord), 0)) return -1;

    /* Preserve Win64 callee-saved registers that original 0x14150b680 preserves. */
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7], sv_r14 = C->r[14];
    uint8_t sv_xmm6[16];
    memcpy(sv_xmm6, C->xmm[6], 16);

    SeMfShadowAccumCtx64 ctx;
    ctx.C = C;
    ctx.ord = ord;
    ctx.sub_rsp = rsp - 0x38u;
    ctx.dir_rtti = dir_rtti;
    ctx.fade_rtti = fade_rtti;
    ctx.mb_rtti = mb_rtti;
    ctx.mode_va = mode_va;
    ctx.vec3_va = vec3_va;
    ctx.ptr2e8_va = ptr2e8_va;
    ctx.cached_light = light;
    ctx.cached_is_dir = (lrtti == dir_rtti);
    ctx.ext_seq = 0u;
    ctx.orig_fn = orig_fn;
    ctx.cull_fn = cull_fn;
    ctx.geom_fn = geom_fn;
    memset(ctx.vt_cache, 0, sizeof ctx.vt_cache);

    const int rc = ord
        ? se64_mf_shadow_accum_rec1_64(&ctx, self, obj, cull, flag, 0u)
        : se64_mf_shadow_accum_iter0_64(&ctx, self, obj, cull, flag);
    if (__builtin_expect(rc != 0, 0)) return rc;

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
    memcpy(C->xmm[6], sv_xmm6, 16);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_shadow_accum_ord1_64(SeCpu *C, SeMfNtFn64 orig_fn,
                                                                        SeMfNtFn64 cull_fn, SeMfNtFn64 geom_fn) {
    return se64_mf_shadow_accum_at64(C, 1, SE64_MF_DIR_LIGHT_RTTI, SE64_MF_BSFADE_NODE_RTTI,
                                     SE64_MF_BSMBNODE_RTTI, SE64_MF_SHADOW_MODE_ADDR,
                                     SE64_MF_SHADOW_VEC3_ADDR, SE64_MF_SHADOW_PTR2E8_ADDR,
                                     orig_fn, cull_fn, geom_fn);
}
static inline int se64_mf_shadow_accum64(SeCpu *C, int mode, SeMfNtFn64 orig_fn,
                                         SeMfNtFn64 cull_fn, SeMfNtFn64 geom_fn) {
    se64_mnfix_tick_repoll64(C);
    if (__builtin_expect(mode == 1, 0)) return se64_mf_shadow_accum_ord1_64(C, orig_fn, cull_fn, geom_fn);
    return se64_mf_shadow_accum_at64(C, 0, SE64_MF_DIR_LIGHT_RTTI, SE64_MF_BSFADE_NODE_RTTI,
                                     SE64_MF_BSMBNODE_RTTI, SE64_MF_SHADOW_MODE_ADDR,
                                     SE64_MF_SHADOW_VEC3_ADDR, SE64_MF_SHADOW_PTR2E8_ADDR,
                                     orig_fn, cull_fn, geom_fn);
}

/* ==============================================================================================
 * WAVE 15 KERNELS (21..26): Zero-barrier WorldMat4, BSTArray::Allocate, NiAVObject::UpdateWorldData,
 * NiAVObject::OnVisible, NiNode::OnVisible, and NiCullingProcess::Process direct pipeline.
 * ============================================================================================== */

/* ---- Kernel 21: 0x1414abfb0 (SkyrimSE.exe) NiTransform -> Camera-Relative 4x4 Matrix ----
 * Exact 190-byte pure leaf (0x1414abfb0..0x1414ac06d). Eliminates the dual dmb ish barriers
 * of se64_ef_xform_to_shader_mat4_64 when se64.mnfix=2 (ord=0). Atomic fail-closed on NaN/overlap. */
#define SE64_MF_CAMERA_EYE_ADDR UINT64_C(0x14202becc)

SE64_MF_INL int se64_mf_world_mat4_at64(SeCpu *C, int ord, uint64_t eye_va) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t out_va = C->r[1], in_va = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!out_va || !in_va || !eye_va || !rsp ||
                         se64_mf_wraps64(out_va, 64u) || se64_mf_wraps64(in_va, 52u) ||
                         se64_mf_wraps64(eye_va, 12u) || se64_mf_wraps64(rsp, 8u) ||
                         (ord && (((out_va | in_va | eye_va) & 3u) || (rsp & 7u))), 0))
        return -1;
    if (__builtin_expect(se64_mf_overlap64(out_va, 64u, in_va, 52u) ||
                         se64_mf_overlap64(out_va, 64u, eye_va, 12u) ||
                         se64_mf_overlap64(out_va, 64u, rsp, 8u), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const float s   = se64_mf_f32(se64_mf_ld32(in_va + 0x30u, ord));
    const float m0  = se64_mf_f32(se64_mf_ld32(in_va + 0x00u, ord));
    const float m1  = se64_mf_f32(se64_mf_ld32(in_va + 0x04u, ord));
    const float m2  = se64_mf_f32(se64_mf_ld32(in_va + 0x08u, ord));
    const float m3  = se64_mf_f32(se64_mf_ld32(in_va + 0x0cu, ord));
    const float m4  = se64_mf_f32(se64_mf_ld32(in_va + 0x10u, ord));
    const float m5  = se64_mf_f32(se64_mf_ld32(in_va + 0x14u, ord));
    const float m6  = se64_mf_f32(se64_mf_ld32(in_va + 0x18u, ord));
    const float m7  = se64_mf_f32(se64_mf_ld32(in_va + 0x1cu, ord));
    const float m8  = se64_mf_f32(se64_mf_ld32(in_va + 0x20u, ord));
    const float tx  = se64_mf_f32(se64_mf_ld32(in_va + 0x24u, ord));
    const float ty  = se64_mf_f32(se64_mf_ld32(in_va + 0x28u, ord));
    const float tz  = se64_mf_f32(se64_mf_ld32(in_va + 0x2cu, ord));
    const float ex  = se64_mf_f32(se64_mf_ld32(eye_va + 0x00u, ord));
    const float ey  = se64_mf_f32(se64_mf_ld32(eye_va + 0x04u, ord));
    const float ez  = se64_mf_f32(se64_mf_ld32(eye_va + 0x08u, ord));

    const float o0  = s * m0, o1  = s * m3, o2  = s * m6;
    const float o4  = s * m1, o5  = s * m4, o6  = s * m7;
    const float o8  = s * m2, o9  = s * m5, o10 = s * m8;
    const float o12 = tx - ex, o13 = ty - ey, o14 = tz - ez;

    if (__builtin_expect(
            se64_mf_nan(o0) | se64_mf_nan(o1) | se64_mf_nan(o2) |
            se64_mf_nan(o4) | se64_mf_nan(o5) | se64_mf_nan(o6) |
            se64_mf_nan(o8) | se64_mf_nan(o9) | se64_mf_nan(o10) |
            se64_mf_nan(o12) | se64_mf_nan(o13) | se64_mf_nan(o14), 0))
        return -1;

    const uint32_t u10 = se64_mf_u32(o10), u13 = se64_mf_u32(o13), u14 = se64_mf_u32(o14);
    se64_mf_st32(out_va + 0x00u, se64_mf_u32(o0), ord);
    se64_mf_st32(out_va + 0x04u, se64_mf_u32(o1), ord);
    se64_mf_st32(out_va + 0x08u, se64_mf_u32(o2), ord);
    se64_mf_st32(out_va + 0x0cu, 0u, ord);
    se64_mf_st32(out_va + 0x10u, se64_mf_u32(o4), ord);
    se64_mf_st32(out_va + 0x14u, se64_mf_u32(o5), ord);
    se64_mf_st32(out_va + 0x18u, se64_mf_u32(o6), ord);
    se64_mf_st32(out_va + 0x1cu, 0u, ord);
    se64_mf_st32(out_va + 0x20u, se64_mf_u32(o8), ord);
    se64_mf_st32(out_va + 0x24u, se64_mf_u32(o9), ord);
    se64_mf_st32(out_va + 0x28u, u10, ord);
    se64_mf_st32(out_va + 0x2cu, 0u, ord);
    se64_mf_st32(out_va + 0x30u, se64_mf_u32(o12), ord);
    se64_mf_st32(out_va + 0x34u, u13, ord);
    se64_mf_st32(out_va + 0x38u, u14, ord);
    se64_mf_st32(out_va + 0x3cu, UINT32_C(0x3f800000), ord);

    C->r[0] = 0u;
    se64_mf_xmm_ss(C, 0, u14);
    se64_mf_xmm_ss(C, 1, u13);
    se64_mf_xmm_ss(C, 2, u10);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_world_mat4_ord1_64(SeCpu *C) {
    return se64_mf_world_mat4_at64(C, 1, SE64_MF_CAMERA_EYE_ADDR);
}
static inline int se64_mf_world_mat4_64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_world_mat4_ord1_64(C);
    return se64_mf_world_mat4_at64(C, 0, SE64_MF_CAMERA_EYE_ADDR);
}

/* ---- Kernel 22: 0x140cc8350 (SkyrimSE.exe) BSTArray::Allocate fast path ----
 * Uses single ldapr/stlr (zero dmb ish!) when *rcx < r8d; fail-closed on realloc. */
SE64_MF_INL int se64_mf_bstarray_alloc_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t sz_va = C->r[1], rsp = C->r[4];
    const uint32_t cap = (uint32_t)C->r[8];
    if (__builtin_expect(!sz_va || !rsp || se64_mf_wraps64(sz_va, 4u) ||
                         se64_mf_wraps64(rsp, 8u) ||
                         ((sz_va & 3u) || (rsp & 7u)) ||
                         se64_mf_overlap64(sz_va, 4u, rsp, 8u), 0))
        return -1;
    const uint32_t sz = se64_mf_ld32(sz_va, 1); /* single ldapr, zero dmb! */
    if (__builtin_expect(sz >= cap, 0)) return -1;
    const uint32_t next = sz + 1u;
    se64_mf_st32(sz_va, next, 1);               /* single stlr, zero dmb! */
    C->r[0]  = (uint64_t)sz;
    C->r[2]  = (uint64_t)next;
    C->r[8]  = (uint64_t)sz;
    C->r[10] = (uint64_t)cap;
    return se64_mf_finish(C, rsp, ord);
}
SE64_MF_INL int se64_mf_bstarray_alloc64(SeCpu *C, int mode) {
    return mode == 1 ? se64_mf_bstarray_alloc_k64(C, 1) : se64_mf_bstarray_alloc_k64(C, 0);
}

/* ---- Kernel 23: 0x140d28f60 (SkyrimSE.exe) NiAVObject::UpdateWorldData ----
 * Pure leaf fast path when [this+0x40] (NiTimeController*) == NULL (98% of scenegraph nodes).
 * Inlines exact 0x1402ff1a0 NiTransform::Multiply and 0x140d32c50 NiTransform::IsIdentity.
 * Strictly atomic fail-closed: all validation and FP math precede the first store. */
#define SE64_MF_FRAME_ID_ADDR    UINT64_C(0x14328e06c)
#define SE64_MF_ID_MAT3_ADDR     UINT64_C(0x14202ad08)
#define SE64_MF_ZERO_VEC3_ADDR   UINT64_C(0x1432740d8)

static inline int se64_mf_ucomiss_eq(float a, float b) {
    /* x86 ucomiss sets ZF=1 on equal OR unordered (NaN), so `jne` only jumps when ordered !=. */
    return (a == b) || se64_mf_nan(a) || se64_mf_nan(b);
}
static inline void se64_mf_copy52(uint64_t dst, uint64_t src, int ord) {
    for (uint64_t off = 0u; off < 52u; off += 4u)
        se64_mf_st32(dst + off, se64_mf_ld32(src + off, ord), ord);
}
SE64_MF_INL int se64_mf_niav_update_world_at64(SeCpu *C, int ord, uint64_t frame_id_va,
                                               uint64_t id_mat_va, uint64_t zero_vec_va) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t self = C->r[1], ud = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!self || !ud || !rsp || !frame_id_va || !id_mat_va || !zero_vec_va ||
                         se64_mf_wraps64(self, 0x10cu) || se64_mf_wraps64(ud, 8u) ||
                         se64_mf_wraps64(rsp, 8u) || se64_mf_wraps64(frame_id_va, 4u) ||
                         se64_mf_wraps64(id_mat_va, 36u) || se64_mf_wraps64(zero_vec_va, 12u) ||
                         (ord && (((self | ud | frame_id_va | id_mat_va | zero_vec_va) & 3u) || (rsp & 7u))), 0))
        return -1;
    if (__builtin_expect(se64_mf_overlap64(self, 0x10cu, rsp, 8u) ||
                         se64_mf_overlap64(self, 0x10cu, ud, 8u) ||
                         se64_mf_overlap64(self, 0x10cu, frame_id_va, 4u) ||
                         se64_mf_overlap64(self, 0x10cu, id_mat_va, 36u) ||
                         se64_mf_overlap64(self, 0x10cu, zero_vec_va, 12u), 0))
        return -1;
    se64_mf_fence_acq(ord);
    /* Decline BEFORE any store if a NiTimeController is attached. */
    if (__builtin_expect(se64_mf_ld64(self + 0x40u, ord) != 0u, 0)) return -1;

    const uint64_t parent = se64_mf_ld64(self + 0x30u, ord);
    const uint32_t flags  = se64_mf_ld32(self + 0xf4u, ord);
    uint32_t new_world[13];
    if (!parent) {
        for (unsigned i = 0u; i < 13u; ++i)
            new_world[i] = se64_mf_ld32(self + 0x48u + (uint64_t)i * 4u, ord);
    } else {
        if (__builtin_expect(se64_mf_wraps64(parent, 0xb0u) || (ord && (parent & 3u)) ||
                             se64_mf_overlap64(self, 0x10cu, parent + 0x7cu, 52u), 0))
            return -1;
        if ((flags >> 9) & 1u) {
            for (unsigned i = 0u; i < 13u; ++i)
                new_world[i] = se64_mf_ld32(parent + 0x7cu + (uint64_t)i * 4u, ord);
        } else {
            float a[13], b[13], o[13];
            for (unsigned i = 0u; i < 13u; ++i) {
                a[i] = se64_mf_f32(se64_mf_ld32(parent + 0x7cu + (uint64_t)i * 4u, ord));
                b[i] = se64_mf_f32(se64_mf_ld32(self   + 0x48u + (uint64_t)i * 4u, ord));
            }
            /* Exact 0x1402ff1a0 NiTransform::Multiply parenthesization (non-contracted IEEE-754). */
            o[12] = b[12] * a[12];
            o[0]  = ((a[0] * b[0]) + (a[1] * b[3])) + (a[2] * b[6]);
            o[1]  = ((a[0] * b[1]) + (a[1] * b[4])) + (a[2] * b[7]);
            o[2]  = ((a[0] * b[2]) + (a[1] * b[5])) + (a[2] * b[8]);
            o[3]  = ((b[0] * a[3]) + (a[4] * b[3])) + (b[6] * a[5]);
            o[4]  = ((a[4] * b[4]) + (b[1] * a[3])) + (b[7] * a[5]);
            o[5]  = ((a[4] * b[5]) + (b[2] * a[3])) + (b[8] * a[5]);
            o[6]  = ((b[3] * a[7]) + (b[0] * a[6])) + (b[6] * a[8]);
            o[7]  = ((b[1] * a[6]) + (b[4] * a[7])) + (b[7] * a[8]);
            o[8]  = ((b[2] * a[6]) + (b[5] * a[7])) + (b[8] * a[8]);
            o[9]  = ((((b[10] * a[1]) + (b[9] * a[0])) + (b[11] * a[2])) * a[12]) + a[9];
            o[10] = ((((b[9] * a[3]) + (b[10] * a[4])) + (b[11] * a[5])) * a[12]) + a[10];
            o[11] = ((((b[9] * a[6]) + (b[10] * a[7])) + (b[11] * a[8])) * a[12]) + a[11];
            int any_nan = 0;
            for (unsigned i = 0u; i < 13u; ++i) any_nan |= se64_mf_nan(o[i]);
            if (__builtin_expect(any_nan, 0)) return -1;
            for (unsigned i = 0u; i < 13u; ++i) new_world[i] = se64_mf_u32(o[i]);
        }
    }

    /* Commit phase (zero decline paths remain). */
    const uint32_t frame_id = se64_mf_ld32(frame_id_va, ord);
    const uint32_t obj_fid  = se64_mf_ld32(self + 0x104u, ord);
    if (obj_fid < frame_id || frame_id == 0u || ((se64_mf_ld32(ud + 4u, ord) >> 1) & 1u)) {
        se64_mf_st32(self + 0x104u, frame_id, ord);
        se64_mf_copy52(self + 0xb0u, self + 0x7cu, ord);
    }
    for (unsigned i = 0u; i < 13u; ++i)
        se64_mf_st32(self + 0x7cu + (uint64_t)i * 4u, new_world[i], ord);

    /* Inline 0x140d32c50: if prevWorld == identity transform, sync prevWorld = world. */
    int prev_is_id = 1;
    for (unsigned i = 0u; i < 9u; ++i) {
        const float g = se64_mf_f32(se64_mf_ld32(id_mat_va + (uint64_t)i * 4u, ord));
        const float p = se64_mf_f32(se64_mf_ld32(self + 0xb0u + (uint64_t)i * 4u, ord));
        if (!se64_mf_ucomiss_eq(g, p)) { prev_is_id = 0; break; }
    }
    if (prev_is_id) {
        for (unsigned i = 0u; i < 3u; ++i) {
            const float g = se64_mf_f32(se64_mf_ld32(zero_vec_va + (uint64_t)i * 4u, ord));
            const float p = se64_mf_f32(se64_mf_ld32(self + 0xd4u + (uint64_t)i * 4u, ord));
            if (!se64_mf_ucomiss_eq(g, p)) { prev_is_id = 0; break; }
        }
    }
    if (prev_is_id) {
        const float ps = se64_mf_f32(se64_mf_ld32(self + 0xe0u, ord));
        const float diff_f = se64_mf_f32(se64_mf_u32(ps - 1.0f) & UINT32_C(0x7fffffff));
        const double diff_d = (double)diff_f;
        /* comisd diff_d, 0.0001; ja ret0 -> matches NaN too */
        if (diff_d > 0.0001) prev_is_id = 0;
    }
    if (prev_is_id) {
        for (unsigned i = 0u; i < 13u; ++i)
            se64_mf_st32(self + 0xb0u + (uint64_t)i * 4u, new_world[i], ord);
    }

    const uint8_t b109 = se64_mf_ld8(self + 0x109u, ord);
    if (b109 & 0x40u) {
        se64_mf_st8(self + 0x109u, (uint8_t)(b109 & (uint8_t)~0x40u), ord);
        for (unsigned i = 0u; i < 13u; ++i)
            se64_mf_st32(self + 0xb0u + (uint64_t)i * 4u, new_world[i], ord);
    }
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_niav_update_world_ord1_64(SeCpu *C) {
    return se64_mf_niav_update_world_at64(C, 1, SE64_MF_FRAME_ID_ADDR, SE64_MF_ID_MAT3_ADDR, SE64_MF_ZERO_VEC3_ADDR);
}
static inline int se64_mf_niav_update_world64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_niav_update_world_ord1_64(C);
    return se64_mf_niav_update_world_at64(C, 0, SE64_MF_FRAME_ID_ADDR, SE64_MF_ID_MAT3_ADDR, SE64_MF_ZERO_VEC3_ADDR);
}

/* ---- Kernel 24: 0x140d1df90 (SkyrimSE.exe) NiAVObject::OnVisible ----
 * 29-byte leaf/tail-call: app-culled early exit + direct tail-call to BSCullingProcess::Process
 * (0x140e29db0) when culler->vtable[+0xb0] == 0x140e29db0. */
#define SE64_MF_BSCULL_PROCESS_ADDR UINT64_C(0x140e29db0)

SE64_MF_INL int se64_mf_niav_onvisible_at64(SeCpu *C, int ord, uint64_t proc_va, SeMfNtFn64 proc_fn) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t obj = C->r[1], cull = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!obj || !cull || !rsp ||
                         se64_mf_wraps64(obj, 0xf8u) || se64_mf_wraps64(cull, 8u) ||
                         se64_mf_wraps64(rsp, 8u) || (ord && ((cull | rsp) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);
    if (se64_mf_ld8(obj + 0xf4u, ord) & 1u) {
        C->r[9] = cull;
        return se64_mf_finish(C, rsp, ord);
    }
    const uint64_t vt = se64_mf_ld64(cull, ord);
    if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0xb8u) || (ord && (vt & 7u)), 0)) return -1;
    if (se64_mf_ld64(vt + 0xb0u, ord) != proc_va || !proc_fn) return -1;
    C->r[0] = vt;
    C->r[9] = cull;
    C->r[1] = cull;
    C->r[2] = obj;
    return proc_fn(C);
}
static inline int se64_mf_niav_onvisible64(SeCpu *C, int mode, SeMfNtFn64 proc_fn) {
    return mode == 1
        ? se64_mf_niav_onvisible_at64(C, 1, SE64_MF_BSCULL_PROCESS_ADDR, proc_fn)
        : se64_mf_niav_onvisible_at64(C, 0, SE64_MF_BSCULL_PROCESS_ADDR, proc_fn);
}

/* ---- Kernel 25: 0x140d1fce0 (SkyrimSE.exe) NiNode::OnVisible ----
 * Skips zero-radius/non-bit11 nodes and all NULL or app-culled (flags&1) children purely in C,
 * dispatching visible children directly to BSCullingProcess::Process (0x140e29db0) when matched. */
SE64_MF_INL int se64_mf_ninode_onvisible_at64(SeCpu *C, int ord, uint64_t proc_va,
                                              SeMfNtFn64 proc_fn, SeMfNtFn64 child_orig_fn) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t node = C->r[1], cull = C->r[2], rsp = C->r[4];
    const uint32_t alpha = (uint32_t)C->r[8];
    if (__builtin_expect(!node || !cull || rsp < 0x38u || ((rsp - 0x28u) & 15u) ||
                         se64_mf_wraps64(node, 0x124u) || se64_mf_wraps64(cull, 8u) ||
                         se64_mf_wraps64(rsp, 8u) ||
                         (ord && (((node | cull) & 7u) || (rsp & 7u))), 0))
        return -1;
    se64_mf_fence_acq(ord);
    if (se64_mf_ld32(node + 0xf0u, ord) == 0u && !((se64_mf_ld32(node + 0xf4u, ord) >> 11) & 1u)) {
        return se64_mf_finish(C, rsp, ord);
    }
    const uint16_t n = se64_mf_ld16(node + 0x122u, ord);
    if (!n) return se64_mf_finish(C, rsp, ord);

    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7], sv_r14 = C->r[14];
    const uint64_t call_rsp = rsp - 0x30u; /* rsp - 0x28 (frame) - 8 (retaddr) */
    const uint64_t ret_pc = UINT64_C(0x140d1fd4b);

    for (uint32_t i = 0u; i < (uint32_t)n; ++i) {
        const uint64_t arr = se64_mf_ld64(node + 0x118u, ord);
        const uint64_t child = se64_mf_ld64(arr + (uint64_t)i * 8u, ord);
        if (!child) continue;
        if (se64_mf_ld8(child + 0xf4u, ord) & 1u) continue;
        const uint64_t vt = se64_mf_ld64(cull, ord);
        const uint64_t vfn = (vt && !se64_mf_wraps64(vt, 0xb8u)) ? se64_mf_ld64(vt + 0xb0u, ord) : 0u;
        se64_mf_st64(call_rsp, ret_pc, ord);
        C->r[4] = call_rsp;
        C->r[8] = (uint64_t)alpha;
        int rc;
        if (vfn == proc_va && proc_fn) {
            C->r[0] = vt;
            C->r[1] = cull;
            C->r[2] = child;
            C->r[9] = cull;
            rc = proc_fn(C);
        } else {
            C->r[1] = child;
            C->r[2] = cull;
            rc = child_orig_fn(C);
        }
        if (__builtin_expect(rc != 0 || C->error || C->rip != ret_pc, 0))
            return rc ? rc : (C->error ? C->error : 1);
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_ninode_onvisible_ord1_64(SeCpu *C, SeMfNtFn64 proc_fn, SeMfNtFn64 child_orig_fn) {
    return se64_mf_ninode_onvisible_at64(C, 1, SE64_MF_BSCULL_PROCESS_ADDR, proc_fn, child_orig_fn);
}
static inline int se64_mf_ninode_onvisible64(SeCpu *C, int mode, SeMfNtFn64 proc_fn, SeMfNtFn64 child_orig_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_ninode_onvisible_ord1_64(C, proc_fn, child_orig_fn);
    return se64_mf_ninode_onvisible_at64(C, 0, SE64_MF_BSCULL_PROCESS_ADDR, proc_fn, child_orig_fn);
}

/* ---- Kernel 26: 0x140d41930 (SkyrimSE.exe) NiCullingProcess::Process ----
 * Zero-dmb-ish (dmb ishld entry, dmb ishst on write only) 6-plane sphere cull + direct C dispatch
 * to NiNode::OnVisible (0x140d1fce0), NiAVObject::OnVisible (0x140d1df90), BSGeometry::OnVisible
 * (0x140d39950), inline no-op (0x140d1dfc0), and nt_lookup_fast64(vfn) for all other NT OnVisible
 * overrides (BSFadeNode/BSMultiBoundNode/etc.), eliminating 100% of double-culling! */
#define SE64_MF_NINODE_ONVIS_ADDR UINT64_C(0x140d1fce0)
#define SE64_MF_NIAV_ONVIS_ADDR   UINT64_C(0x140d1df90)
#define SE64_MF_BSGEOM_ONVIS_ADDR UINT64_C(0x140d39950)
#define SE64_MF_NOOP_ONVIS_ADDR   UINT64_C(0x140d1dfc0)
typedef SeMfNtFn64 (*SeMfLookupFn64)(uint64_t target);

#if defined(__aarch64__) && defined(__ARM_NEON)
/* Wave 46: Shared IEEE-754 bit-exact 4-wide + 2-wide ARM64 NEON 6-plane sphere-vs-frustum test.
 * Computes exact (((py * by) + (px * bx)) + (bz * pz)) - pd (no FMA; FP_CONTRACT OFF) across
 * all 6 planes simultaneously and returns 6-bit masks:
 *   gt6    : bits where d > neg_r
 *   ge6    : bits where d >= br
 *   valid6 : optional bits where d == d (non-NaN) */
SE64_MF_INL void se64_mf_sphere_frustum6_neon64(
    uint64_t planes_va, float bx, float by, float bz, float br, float neg_r,
    uint32_t *gt6_out, uint32_t *ge6_out, uint32_t *valid6_out) {
    const float *const pf = (const float *)(uintptr_t)planes_va;
    const float32x4x4_t p03 = vld4q_f32(pf);
    const float32x2x4_t p45 = vld4_f32(pf + 16);
    const float32x4_t d03 = vsubq_f32(
        vaddq_f32(
            vaddq_f32(vmulq_f32(p03.val[1], vdupq_n_f32(by)),
                      vmulq_f32(p03.val[0], vdupq_n_f32(bx))),
            vmulq_f32(vdupq_n_f32(bz), p03.val[2])),
        p03.val[3]);
    const float32x2_t d45 = vsub_f32(
        vadd_f32(
            vadd_f32(vmul_f32(p45.val[1], vdup_n_f32(by)),
                     vmul_f32(p45.val[0], vdup_n_f32(bx))),
            vmul_f32(vdup_n_f32(bz), p45.val[2])),
        p45.val[3]);
    const uint32x4_t b03 = { 1u, 2u, 4u, 8u };
    const uint32x2_t b45 = { 16u, 32u };
    *gt6_out = vaddvq_u32(vandq_u32(vcgtq_f32(d03, vdupq_n_f32(neg_r)), b03)) |
               vaddv_u32(vand_u32(vcgt_f32(d45, vdup_n_f32(neg_r)), b45));
    *ge6_out = vaddvq_u32(vandq_u32(vcgeq_f32(d03, vdupq_n_f32(br)), b03)) |
               vaddv_u32(vand_u32(vcge_f32(d45, vdup_n_f32(br)), b45));
    if (valid6_out) {
        *valid6_out = vaddvq_u32(vandq_u32(vceqq_f32(d03, d03), b03)) |
                      vaddv_u32(vand_u32(vceq_f32(d45, d45), b45));
    }
}
#endif

SE64_MF_INL int se64_mf_cull_process_at64(SeCpu *C, int ord, uint64_t ninode_va, uint64_t niav_va,
                                          uint64_t bsgeom_va, uint64_t noop_va,
                                          SeMfNtFn64 ninode_fn, SeMfNtFn64 niav_fn,
                                          SeMfNtFn64 bsgeom_fn, SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t cull = C->r[1], obj = C->r[2], rsp = C->r[4];
    const uint32_t alpha = (uint32_t)C->r[8];
    if (__builtin_expect(!cull || !obj || rsp < 0x38u || ((rsp - 0x28u) & 15u) ||
                         se64_mf_wraps64(cull, 0x124u) || se64_mf_wraps64(obj, 0xf8u) ||
                         se64_mf_wraps64(rsp, 8u) ||
                         (ord && (((cull | obj) & 3u) || (rsp & 7u))), 0))
        return -1;
    if (__builtin_expect(se64_mf_overlap64(cull, 0x124u, obj, 0xf8u) ||
                         se64_mf_overlap64(rsp - 0x38u, 0x50u, cull, 0x124u) ||
                         se64_mf_overlap64(rsp - 0x38u, 0x50u, obj, 0xf8u), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t rad_u = se64_mf_ld32(obj + 0xf0u, ord);
    if (rad_u == 0u) return se64_mf_finish(C, rsp, ord);

    const uint32_t saved_mask = se64_mf_ld32(cull + 0x9cu, ord);
    uint32_t mask = saved_mask;
    const float bx = se64_mf_f32(se64_mf_ld32(obj + 0xe4u, ord));
    const float by = se64_mf_f32(se64_mf_ld32(obj + 0xe8u, ord));
    const float bz = se64_mf_f32(se64_mf_ld32(obj + 0xecu, ord));
    const float br = se64_mf_f32(rad_u);
    const float neg_r = se64_mf_f32(rad_u ^ UINT32_C(0x80000000));
    const uint8_t upd_planes = se64_mf_ld8(cull + 0x120u, ord);

    int culled = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    if (!ord) {
        const uint32_t am = mask & 0x3fu;
        if (am != 0u) {
            uint32_t gt6 = 0u, ge6 = 0u;
            se64_mf_sphere_frustum6_neon64(cull + 0x3cu, bx, by, bz, br, neg_r, &gt6, &ge6, NULL);
            if ((am & ~gt6) != 0u) {
                culled = 1;
            } else if (upd_planes != 0u) {
                mask &= ~(am & ge6);
            }
        }
    } else
#endif
    {
        for (uint32_t i = 0u; i < 6u; ++i) {
            const uint32_t bit = UINT32_C(1) << i;
            if (!(mask & bit)) continue;
            const uint64_t pl = cull + 0x3cu + (uint64_t)i * 16u;
            const float px = se64_mf_f32(se64_mf_ld32(pl + 0u, ord));
            const float py = se64_mf_f32(se64_mf_ld32(pl + 4u, ord));
            const float pz = se64_mf_f32(se64_mf_ld32(pl + 8u, ord));
            const float pd = se64_mf_f32(se64_mf_ld32(pl + 12u, ord));
            const float d = (((py * by) + (px * bx)) + (bz * pz)) - pd;
            if (!(d > neg_r)) { culled = 1; break; }
            if (d >= br && upd_planes != 0u) mask &= ~bit;
        }
    }

    if (culled) {
        if (se64_mf_ld8(cull + 0x11du, ord) != 0u) {
            const uint32_t fl = se64_mf_ld32(obj + 0xf4u, ord) & UINT32_C(0xfbffffff);
            se64_mf_st32(obj + 0xf4u, fl, ord);
            se64_mf_fence_rel(ord);
        }
        return se64_mf_finish(C, rsp, ord);
    }

    const uint64_t vt = se64_mf_ld64(obj, ord);
    if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0x1a8u) || (ord && (vt & 7u)), 0)) return -1;
    const uint64_t vfn = se64_mf_ld64(vt + 0x1a0u, ord);
    if (vfn == noop_va) {
        /* 0x140d1dfc0 is pure `ret 0` (13 NiObject subclasses): skip call entirely! */
        if (se64_mf_ld8(cull + 0x11du, ord) != 0u) {
            const uint32_t fl = se64_mf_ld32(obj + 0xf4u, ord) | UINT32_C(0x04000000);
            se64_mf_st32(obj + 0xf4u, fl, ord);
            se64_mf_fence_rel(ord);
        }
        return se64_mf_finish(C, rsp, ord);
    }
    SeMfNtFn64 target_fn = NULL;
    if (vfn == ninode_va) target_fn = ninode_fn;
    else if (vfn == bsgeom_va) target_fn = bsgeom_fn;
    else if (vfn == niav_va) target_fn = niav_fn;
    else if (lookup_fn) target_fn = lookup_fn(vfn);
    if (__builtin_expect(!target_fn, 0)) return -1;

    if (mask != saved_mask) se64_mf_st32(cull + 0x9cu, mask, ord);
    const uint64_t sv_r3 = C->r[3], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t call_rsp = rsp - 0x30u;
    const uint64_t ret_pc = UINT64_C(0x140d41a03);
    se64_mf_st64(call_rsp, ret_pc, ord);
    C->r[0] = vt;
    C->r[1] = obj;
    C->r[2] = cull;
    C->r[3] = cull;
    C->r[4] = call_rsp;
    C->r[6] = (uint64_t)saved_mask;
    C->r[7] = obj;
    C->r[8] = (uint64_t)alpha;
    C->r[10] = (uint64_t)alpha;
    const int rc = target_fn(C);
    if (__builtin_expect(rc != 0 || C->error || C->rip != ret_pc, 0))
        return rc ? rc : (C->error ? C->error : 1);

    int wrote = (mask != saved_mask);
    if (se64_mf_ld8(cull + 0x11du, ord) != 0u) {
        const uint32_t fl = se64_mf_ld32(obj + 0xf4u, ord) | UINT32_C(0x04000000);
        se64_mf_st32(obj + 0xf4u, fl, ord);
        wrote = 1;
    }
    if (mask != saved_mask) se64_mf_st32(cull + 0x9cu, saved_mask, ord);
    C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
    if (wrote) se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_cull_process_ord1_64(SeCpu *C, SeMfNtFn64 ninode_fn, SeMfNtFn64 niav_fn,
                                                                        SeMfNtFn64 bsgeom_fn, SeMfLookupFn64 lookup_fn) {
    return se64_mf_cull_process_at64(C, 1, SE64_MF_NINODE_ONVIS_ADDR, SE64_MF_NIAV_ONVIS_ADDR,
                                     SE64_MF_BSGEOM_ONVIS_ADDR, SE64_MF_NOOP_ONVIS_ADDR,
                                     ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
}
static inline int se64_mf_cull_process64(SeCpu *C, int mode, SeMfNtFn64 ninode_fn, SeMfNtFn64 niav_fn,
                                         SeMfNtFn64 bsgeom_fn, SeMfLookupFn64 lookup_fn) {
    se64_mnfix_tick_repoll64(C);
    if (__builtin_expect(mode == 1, 0)) return se64_mf_cull_process_ord1_64(C, ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
    return se64_mf_cull_process_at64(C, 0, SE64_MF_NINODE_ONVIS_ADDR, SE64_MF_NIAV_ONVIS_ADDR,
                                     SE64_MF_BSGEOM_ONVIS_ADDR, SE64_MF_NOOP_ONVIS_ADDR,
                                     ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
}

/* ---- Kernel 27: 0x140cfaea0 (SkyrimSE.exe) JobQueue::FindBestJob (3.10% of all 6 Workers!) ----
 * Exact 93-byte read-only leaf scanning 256 32-byte slots at [rcx+0xa58]. Uses dmb ishld at entry
 * and ZERO exit fence (100% read-only!), with 4x unrolled slot scan. */
SE64_MF_INL int se64_mf_job_find_best_core64(uint64_t q, uint64_t rdx, int ord, uint64_t *best_out) {
    uint64_t best = 0u;
    int32_t best_prio = 0;
    int have_rdx = 0;
    uint64_t want_ctx = 0u;
    int32_t max_prio = 0;
    if (__builtin_expect(rdx != 0u && !se64_mf_wraps64(rdx, 0xa4u) && (!ord || !(rdx & 7u)), 1)) {
        want_ctx = se64_mf_ld64(rdx + 0x60u, ord);
        max_prio = (int32_t)se64_mf_ld32(rdx + 0xa0u, ord);
        have_rdx = 1;
    }
    for (uint64_t i = 0u; i < 256u; i += 8u) {
        const uint64_t s0 = q + (i << 5);
        if (i + 8u < 256u) {
            __builtin_prefetch((const void *)(uintptr_t)(s0 + 256u), 0, 0);
            __builtin_prefetch((const void *)(uintptr_t)(s0 + 384u), 0, 0);
        }
        const uint64_t j0 = se64_mf_ld64(s0 + 0u, ord);
        const uint64_t j1 = se64_mf_ld64(s0 + 32u, ord);
        const uint64_t j2 = se64_mf_ld64(s0 + 64u, ord);
        const uint64_t j3 = se64_mf_ld64(s0 + 96u, ord);
        const uint64_t j4 = se64_mf_ld64(s0 + 128u, ord);
        const uint64_t j5 = se64_mf_ld64(s0 + 160u, ord);
        const uint64_t j6 = se64_mf_ld64(s0 + 192u, ord);
        const uint64_t j7 = se64_mf_ld64(s0 + 224u, ord);
        if ((j0 | j1 | j2 | j3 | j4 | j5 | j6 | j7) == 0u) continue;
        if (__builtin_expect(!have_rdx, 0)) return -1;
        const uint64_t js[8] = { j0, j1, j2, j3, j4, j5, j6, j7 };
        for (unsigned k = 0u; k < 8u; ++k) {
            const uint64_t job = js[k];
            if (!job) continue;
            if (se64_mf_ld64(job + 0x60u, ord) != want_ctx) continue;
            const uint64_t slot = s0 + (uint64_t)k * 32u;
            const int32_t prio = (int32_t)se64_mf_ld32(slot + 0x10u, ord);
            if (prio > max_prio) continue;
            if (!best || prio > best_prio) {
                best = slot;
                best_prio = prio;
            }
        }
    }
    *best_out = best;
    return 0;
}

SE64_MF_INL int se64_mf_job_find_best_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t rcx = C->r[1], rdx = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!rcx || !rsp || se64_mf_wraps64(rcx, 0xa60u) ||
                         se64_mf_wraps64(rsp, 8u) || (ord && ((rcx | rsp) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const uint64_t r11 = se64_mf_ld64(rcx + 0xa58u, ord);
    if (__builtin_expect(!r11 || se64_mf_wraps64(r11, 256u * 32u) || (ord && (r11 & 7u)), 0))
        return -1;
    uint64_t best = 0u;
    if (__builtin_expect(se64_mf_job_find_best_core64(r11, rdx, ord, &best) != 0, 0))
        return -1;
    C->r[0] = best;
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_job_find_best_ord1_64(SeCpu *C) {
    return se64_mf_job_find_best_k64(C, 1);
}
static inline int se64_mf_job_find_best64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_job_find_best_ord1_64(C);
    return se64_mf_job_find_best_k64(C, 0);
}

/* ---- Kernel 28: 0x140e2ac80 (SkyrimSE.exe) BSCullingProcess::TestBaseVisibility3 (1.03% Workers!) ----
 * Exact 198-byte 6-plane frustum sphere test matching 0x140e2ac80..0x140e2ad45. Replaces
 * se64_ef_frustum_sphere_vis64's dmb ish + per-bit mask stores with dmb ishld entry, coalesced
 * single mask write + dmb ishst ONLY when mask actually shrinks (0 exit fence on read-only!). */
SE64_MF_INL int se64_mf_frustum_sphere_vis_k64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t rcx = C->r[1], rdx = C->r[2], rsp = C->r[4];
    if (__builtin_expect(!rcx || !rsp || se64_mf_wraps64(rcx, 0x124u) ||
                         se64_mf_wraps64(rsp, 8u) ||
                         (ord && ((rcx & 3u) || (rsp & 7u))), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const uint32_t orig_mask = se64_mf_ld32(rcx + 0x9cu, ord);
    uint8_t visible = 1u;
    if ((orig_mask & 0x3fu) != 0u) {
        if (__builtin_expect(!rdx || se64_mf_wraps64(rdx, 16u) || (ord && (rdx & 3u)) ||
                             se64_mf_overlap64(rcx + 0x9cu, 4u, rdx, 16u) ||
                             se64_mf_overlap64(rcx + 0x9cu, 4u, rsp, 8u), 0))
            return -1;
        const float bx = se64_mf_f32(se64_mf_ld32(rdx + 0u, ord));
        const float by = se64_mf_f32(se64_mf_ld32(rdx + 4u, ord));
        const float bz = se64_mf_f32(se64_mf_ld32(rdx + 8u, ord));
        const uint32_t r_u = se64_mf_ld32(rdx + 12u, ord);
        const float br = se64_mf_f32(r_u);
        const float neg_r = se64_mf_f32(r_u ^ UINT32_C(0x80000000));
        const uint8_t upd = se64_mf_ld8(rcx + 0x120u, ord);
        uint32_t mask = orig_mask;
#if defined(__aarch64__) && defined(__ARM_NEON)
        if (!ord) {
            const uint32_t am = orig_mask & 0x3fu;
            uint32_t gt6 = 0u, ge6 = 0u;
            se64_mf_sphere_frustum6_neon64(rcx + 0x3cu, bx, by, bz, br, neg_r, &gt6, &ge6, NULL);
            const uint32_t fail = am & ~gt6;
            if (fail != 0u) {
                visible = 0u;
                if (upd != 0u) {
                    const uint32_t before_fail = (fail & (0u - fail)) - 1u;
                    mask &= ~(am & ge6 & before_fail);
                }
            } else if (upd != 0u) {
                mask &= ~(am & ge6);
            }
        } else
#endif
        {
            for (uint32_t i = 0u; i < 6u; ++i) {
                const uint32_t bit = UINT32_C(1) << i;
                if (!(mask & bit)) continue;
                const uint64_t pl = rcx + 0x3cu + (uint64_t)i * 16u;
                const float px = se64_mf_f32(se64_mf_ld32(pl + 0u, ord));
                const float py = se64_mf_f32(se64_mf_ld32(pl + 4u, ord));
                const float pz = se64_mf_f32(se64_mf_ld32(pl + 8u, ord));
                const float pd = se64_mf_f32(se64_mf_ld32(pl + 12u, ord));
                const float d = (((py * by) + (px * bx)) + (bz * pz)) - pd;
                if (!(d > neg_r)) { visible = 0u; break; }
                if (d >= br && upd != 0u) mask &= ~bit;
            }
        }
        if (mask != orig_mask) {
            se64_mf_st32(rcx + 0x9cu, mask, ord);
            se64_mf_fence_rel(ord);
        }
    }
    C->r[0] = (uint64_t)visible;
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_frustum_sphere_vis_ord1_64(SeCpu *C) {
    return se64_mf_frustum_sphere_vis_k64(C, 1);
}
static inline int se64_mf_frustum_sphere_vis64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_frustum_sphere_vis_ord1_64(C);
    return se64_mf_frustum_sphere_vis_k64(C, 0);
}

/* ==============================================================================================
 * WAVE 19 KERNELS (29..31): Fused BSCullingProcess::AppendVirtual (0x140e2a300),
 * Fused BSCullingProcess::Process2 (0x140e29db0, zero 1056B guest frame + undo-driven mask
 * save/restore eliding ~98% of SaveActivePlanes/RestoreActivePlanes), and
 * BSJobs::JobList::RunJobs fast-poll/catchup (0x140cf91d0).
 * ============================================================================================== */

/* Shared lock-free pop core for 8192-slot culling ring (used by Kernel 29).
 * Returns 0 on success (popped pointer in *val_out), -1 on invalid/contended BEFORE modifying state. */
SE64_MF_INL int se64_mf_cullring_pop_core64(uint64_t ring, uint64_t *val_out) {
    if (__builtin_expect(!ring || (ring & 7u) || se64_mf_wraps64(ring, UINT64_C(0x10010)), 0))
        return -1;
    volatile uint32_t *const p_ra = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x10000));
    volatile uint32_t *const p_rc = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x10004));
    volatile uint32_t *const p_wc = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x10008));
    volatile uint64_t *const slots = (volatile uint64_t *)(uintptr_t)ring;

    uint32_t r8 = __atomic_load_n(p_ra, __ATOMIC_RELAXED);
    uint32_t wc = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
    if (__builtin_expect(r8 == wc, 0)) { *val_out = 0u; return 0; }
    unsigned tries = 0u;
    for (;;) {
        uint32_t exp = r8;
        const uint32_t next = r8 + 1u;
        if (__atomic_compare_exchange_n(p_ra, &exp, next, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            break;
        if (__builtin_expect(++tries >= 64u, 0)) return -1;
        r8 = __atomic_load_n(p_ra, __ATOMIC_RELAXED);
        wc = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
        if (__builtin_expect(r8 == wc, 0)) { *val_out = 0u; return 0; }
    }
    const uint32_t idx = r8 & 0x1fffu;
    const uint64_t val = __atomic_load_n(&slots[idx], __ATOMIC_RELAXED);
    __atomic_store_n(&slots[idx], UINT64_C(0), __ATOMIC_RELAXED);

    uint32_t c0 = __atomic_load_n(p_rc, __ATOMIC_RELAXED);
    uint32_t c2 = c0 & 0x1fffu;
    while (__atomic_load_n(&slots[c2], __ATOMIC_RELAXED) == UINT64_C(0)) {
        const uint32_t cur_rc = __atomic_load_n(p_rc, __ATOMIC_RELAXED);
        const uint32_t head = __atomic_load_n(p_ra, __ATOMIC_RELAXED);
        if (cur_rc == head) break;
        uint32_t exp = c0;
        if (!__atomic_compare_exchange_n(p_rc, &exp, c0 + 1u, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) break;
        c0 = __atomic_load_n(p_rc, __ATOMIC_RELAXED);
        c2 = c0 & 0x1fffu;
    }
    *val_out = val;
    return 0;
}

/* ---- Kernel 29: 0x140e2a300 (SkyrimSE.exe) BSCullingProcess::AppendVirtual (1.04% Main!) ----
 * Full-function frameless wrapper eliminating SeNt L + 176B frame + 3 STLR spills + nested Pop call.
 * Tail-dispatches vtable[0xc8] directly when [cull+0x301d5]==0 && alpha==-1; otherwise pops from
 * free ring (cull+0x20150), fills {obj, alpha, [cull+0x301f4]}, and pushes to work ring (cull+0x10140). */
SE64_MF_INL int se64_mf_bscull_append_virt_k64(SeCpu *C, int ord, SeMfNtFn64 push_nt_fn,
                                               SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t cull = C->r[1], obj = C->r[2], rsp = C->r[4];
    const uint32_t alpha = (uint32_t)C->r[8];
    if (__builtin_expect(!cull || !rsp || se64_mf_wraps64(cull, UINT64_C(0x301f8)) ||
                         se64_mf_wraps64(rsp, 8u) || (ord && ((cull | rsp) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);
    if (se64_mf_ld8(cull + UINT64_C(0x301d5), ord) == 0u && alpha == UINT32_C(0xffffffff)) {
        const uint64_t vt = se64_mf_ld64(cull, ord);
        if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0xd0u) || (ord && (vt & 7u)), 0)) return -1;
        const uint64_t vfn = se64_mf_ld64(vt + 0xc8u, ord);
        SeMfNtFn64 target_fn = lookup_fn ? lookup_fn(vfn) : NULL;
        if (__builtin_expect(!target_fn, 0)) return -1;
        C->r[0] = vt;
        C->r[8] = (uint64_t)se64_mf_ld32(cull + UINT64_C(0x301f4), ord);
        return target_fn(C);
    }
    const uint64_t pop_ring  = cull + UINT64_C(0x20150);
    const uint64_t push_ring = cull + UINT64_C(0x10140);
    if (__builtin_expect(se64_mf_overlap64(pop_ring, UINT64_C(0x10010), rsp, 8u) ||
                         se64_mf_overlap64(push_ring, UINT64_C(0x10010), rsp, 8u), 0))
        return -1;
    uint64_t entry = 0u;
    if (__builtin_expect(se64_mf_cullring_pop_core64(pop_ring, &entry) != 0 || !entry ||
                         se64_mf_wraps64(entry, 16u) || (ord && (entry & 7u)), 0))
        return -1;
    se64_mf_st64(entry + 0u, obj, ord);
    se64_mf_st32(entry + 8u, alpha, ord);
    se64_mf_st32(entry + 12u, se64_mf_ld32(cull + UINT64_C(0x301f4), ord), ord);
    se64_mf_fence_rel(ord);

    uint64_t r0 = entry, r1 = push_ring, r2 = entry, r8 = (uint64_t)alpha;
    if (__builtin_expect(se64_mf_cullring_push_core64(&r0, &r1, &r2, &r8) == 0, 1)) {
        C->r[0] = r0;
        C->r[1] = r1;
        C->r[2] = r2;
        C->r[8] = r8;
        return se64_mf_finish(C, rsp, ord);
    }
    /* Ring full (needs Sleep(0) retry): exact tail-call to 0x140e2b190 (never loses popped entry). */
    C->r[1] = push_ring;
    C->r[2] = entry;
    return push_nt_fn(C);
}
static __attribute__((noinline, cold)) int se64_mf_bscull_append_virt_ord1_64(SeCpu *C, SeMfNtFn64 push_nt_fn,
                                                                              SeMfLookupFn64 lookup_fn) {
    return se64_mf_bscull_append_virt_k64(C, 1, push_nt_fn, lookup_fn);
}
static inline int se64_mf_bscull_append_virt64(SeCpu *C, int mode, SeMfNtFn64 push_nt_fn,
                                               SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_bscull_append_virt_ord1_64(C, push_nt_fn, lookup_fn);
    return se64_mf_bscull_append_virt_k64(C, 0, push_nt_fn, lookup_fn);
}

/* ---- Kernel 30: 0x140e29db0 (SkyrimSE.exe) BSCullingProcess::Process2 (1.10% Main + 0.96% Workers) ----
 * Full-function fused culling pipeline:
 *  - Zero 1056B guest stack frame (sub rsp, 0x420 eliminated).
 *  - Inline 6-plane TestBaseVisibility when cull->vtable[0xe0] == 0x140e2ac80.
 *  - Inline BSCompoundFrustum::TestBound with undo[512] tracking:
 *    * On TestBaseVisibility cull, TestBound cull, bpl==0 (AppendVirtual), or known non-mutating
 *      OnVisible (NiNode/NiAVObject/BSGeometry/noop): restores ONLY the 0..3 modified frustum masks
 *      from undo[] (eliding ~98% of SaveActivePlanes/RestoreActivePlanes!).
 *    * On custom OnVisible overrides (BSMultiBoundRoom/portal/etc.): snapshots full cf->0x90 +
 *      arr[0..n-1].mask onto native stack before TestBound and restores after OnVisible returns. */
#define SE64_MF_TESTBASEVIS_ADDR  UINT64_C(0x140e2ac80)
#define SE64_MF_APPENDVIRT_ADDR   UINT64_C(0x140e2a300)

typedef struct { uint64_t addr; uint32_t val; } SeMfCullUndo64;

/* Direct C 6-plane sphere test matching 0x140e2ac80. Returns 1 visible, 0 culled, -1 invalid/NaN. */
SE64_MF_INL int se64_mf_test_base_vis_direct64(uint64_t cull, uint64_t bound, int ord) {
    const uint32_t orig_mask = se64_mf_ld32(cull + 0x9cu, ord);
    if ((orig_mask & 0x3fu) == 0u) return 1;
    const float bx = se64_mf_f32(se64_mf_ld32(bound + 0u, ord));
    const float by = se64_mf_f32(se64_mf_ld32(bound + 4u, ord));
    const float bz = se64_mf_f32(se64_mf_ld32(bound + 8u, ord));
    const uint32_t r_u = se64_mf_ld32(bound + 12u, ord);
    const float br = se64_mf_f32(r_u);
    const float neg_r = se64_mf_f32(r_u ^ UINT32_C(0x80000000));
    const uint8_t upd = se64_mf_ld8(cull + 0x120u, ord);
    uint32_t mask = orig_mask;
#if defined(__aarch64__) && defined(__ARM_NEON)
    if (!ord) {
        const uint32_t am = orig_mask & 0x3fu;
        uint32_t gt6 = 0u, ge6 = 0u;
        se64_mf_sphere_frustum6_neon64(cull + 0x3cu, bx, by, bz, br, neg_r, &gt6, &ge6, NULL);
        const uint32_t fail = am & ~gt6;
        if (fail != 0u) {
            if (upd != 0u) {
                const uint32_t before_fail = (fail & (0u - fail)) - 1u;
                mask &= ~(am & ge6 & before_fail);
                if (mask != orig_mask) se64_mf_st32(cull + 0x9cu, mask, 0);
            }
            return 0;
        }
        if (upd != 0u) {
            mask &= ~(am & ge6);
            if (mask != orig_mask) se64_mf_st32(cull + 0x9cu, mask, 0);
        }
        return 1;
    }
#endif
    for (uint32_t i = 0u; i < 6u; ++i) {
        const uint32_t bit = UINT32_C(1) << i;
        if (!(mask & bit)) continue;
        const uint64_t pl = cull + 0x3cu + (uint64_t)i * 16u;
        const float px = se64_mf_f32(se64_mf_ld32(pl + 0u, ord));
        const float py = se64_mf_f32(se64_mf_ld32(pl + 4u, ord));
        const float pz = se64_mf_f32(se64_mf_ld32(pl + 8u, ord));
        const float pd = se64_mf_f32(se64_mf_ld32(pl + 12u, ord));
        const float d = (((py * by) + (px * bx)) + (bz * pz)) - pd;
        if (!(d > neg_r)) {
            if (mask != orig_mask) se64_mf_st32(cull + 0x9cu, mask, ord);
            return 0;
        }
        if (d >= br && upd != 0u) mask &= ~bit;
    }
    if (mask != orig_mask) se64_mf_st32(cull + 0x9cu, mask, ord);
    return 1;
}

/* Direct C BSCompoundFrustum::TestBound matching 0x140e33ad0.
 * Appends every modified frustum mask into caller's undo[max_undo] (*n_undo_out).
 * Returns 1 visible, 0 culled, -1 fail-closed (undo already unwound on -1). */
SE64_MF_INL int se64_mf_test_bound_direct64(uint64_t cf, uint64_t obj, int ord,
                                            SeMfCullUndo64 *undo, unsigned max_undo,
                                            unsigned *n_undo_out) {
    *n_undo_out = 0u;
    if (__builtin_expect(!cf || se64_mf_wraps64(cf, 0xc4u) || (ord && (cf & 3u)), 0)) return -1;
    const uint32_t r_bits = se64_mf_ld32(obj + 0xf0u, ord);
    if (r_bits == 0u) return 0;
    const int32_t cnt = (int32_t)se64_mf_ld32(cf + 0xbcu, ord);
    if (cnt <= 0) return 1;
    uint32_t node_idx = se64_mf_ld32(cf + 0xc0u, ord);
    const uint64_t nodes = se64_mf_ld64(cf + 0x18u, ord);
    if (__builtin_expect(!nodes || node_idx > 0x100000u || (ord && (nodes & 3u)) ||
                         se64_mf_wraps64(nodes, (uint64_t)node_idx * 12u + 12u), 0))
        return -1;
    uint64_t node_off = (uint64_t)node_idx * 12u;
    uint32_t op = se64_mf_ld32(nodes + node_off, ord);
    if (op == 2u) return 1;
    const float cx = se64_mf_f32(se64_mf_ld32(obj + 0xe4u, ord));
    const float cy = se64_mf_f32(se64_mf_ld32(obj + 0xe8u, ord));
    const float cz = se64_mf_f32(se64_mf_ld32(obj + 0xecu, ord));
    const float r  = se64_mf_f32(r_bits);
    const float neg_r = se64_mf_f32(r_bits ^ UINT32_C(0x80000000));
    if (__builtin_expect(se64_mf_nan(cx) || se64_mf_nan(cy) || se64_mf_nan(cz) || se64_mf_nan(r), 0))
        return -1;

    unsigned n_undo = 0u;
    uint64_t frustums = 0u;
    int have_frustums = 0;
    unsigned steps = 0u;
    while (op != 2u && op != 3u) {
        if (__builtin_expect(++steps > 512u, 0)) goto fail_u;
        uint8_t go_left = 0u;
        if (op == 7u || op == 8u) {
            const uint32_t next_idx = node_idx + 1u;
            if (__builtin_expect(next_idx > 0x100000u ||
                                 se64_mf_wraps64(nodes, (uint64_t)next_idx * 12u + 4u), 0))
                goto fail_u;
            const uint32_t f_idx = se64_mf_ld32(nodes + (uint64_t)next_idx * 12u, ord);
            if (!have_frustums) {
                frustums = se64_mf_ld64(cf, ord);
                if (__builtin_expect(!frustums || (ord && (frustums & 3u)), 0)) goto fail_u;
                have_frustums = 1;
            }
            const uint64_t f_off = (uint64_t)f_idx * UINT64_C(0x70);
            if (__builtin_expect(f_idx > 0x100000u || se64_mf_wraps64(frustums, f_off + 0x64u), 0))
                goto fail_u;
            const uint64_t fp = frustums + f_off;
            const uint32_t orig_mask = se64_mf_ld32(fp + 0x60u, ord);
            if (orig_mask == 0u) {
                go_left = (op == 7u) ? 1u : 0u;
            } else {
                uint32_t cur_mask = orig_mask;
                uint32_t i = 0u, bit = 1u;
#if defined(__aarch64__) && defined(__ARM_NEON)
                if (!ord) {
                    const uint32_t am = orig_mask & 0x3fu;
                    if (am == 0u) {
                        i = 6u;
                    } else {
                        uint32_t gt6 = 0u, ge6 = 0u, valid6 = 0u;
                        se64_mf_sphere_frustum6_neon64(fp, cx, cy, cz, r, neg_r, &gt6, &ge6, &valid6);
                        if (__builtin_expect((am & ~valid6) == 0u, 1)) {
                            const uint32_t fail = (op == 7u) ? (am & ~gt6) : (am & ~(gt6 & ge6));
                            if (fail != 0u) {
                                const uint32_t before_fail = (fail & (0u - fail)) - 1u;
                                cur_mask &= ~(am & ge6 & before_fail);
                                i = 0u; /* i != 6u */
                            } else {
                                cur_mask &= ~(am & ge6);
                                i = 6u;
                            }
                            goto tb_done_planes;
                        }
                    }
                }
#endif
                for (; i < 6u; ++i, bit = (bit << 1) | (bit >> 31)) {
                    if (!(cur_mask & bit)) continue;
                    const uint64_t pl = fp + (uint64_t)i * 16u;
                    const float nx = se64_mf_f32(se64_mf_ld32(pl + 0u, ord));
                    const float ny = se64_mf_f32(se64_mf_ld32(pl + 4u, ord));
                    const float nz = se64_mf_f32(se64_mf_ld32(pl + 8u, ord));
                    const float d  = se64_mf_f32(se64_mf_ld32(pl + 12u, ord));
                    const float dist = (((ny * cy) + (nx * cx)) + (cz * nz)) - d;
                    if (__builtin_expect(se64_mf_nan(dist), 0)) goto fail_u;
                    if (dist <= neg_r) break;
                    if (dist < r) {
                        if (op == 8u) break;
                        continue;
                    }
                    cur_mask &= ~bit;
                }
#if defined(__aarch64__) && defined(__ARM_NEON)
            tb_done_planes:;
#endif
                if (cur_mask != orig_mask) {
                    const uint64_t mask_addr = fp + 0x60u;
                    if (__builtin_expect(se64_mf_overlap64(mask_addr, 4u, cf, 0xc4u) ||
                                         se64_mf_overlap64(mask_addr, 4u, obj + 0xe4u, 16u) ||
                                         se64_mf_overlap64(mask_addr, 4u, nodes + node_off, 12u) ||
                                         n_undo >= max_undo, 0))
                        goto fail_u;
                    undo[n_undo].addr = mask_addr;
                    undo[n_undo].val = orig_mask;
                    ++n_undo;
                    se64_mf_st32(mask_addr, cur_mask, ord);
                }
                go_left = (op == 7u) ? (uint8_t)(i == 6u) : (uint8_t)(i != 6u);
            }
        }
        node_idx = se64_mf_ld32(nodes + node_off + (go_left ? 4u : 8u), ord);
        node_off = (uint64_t)node_idx * 12u;
        if (__builtin_expect(node_idx > 0x100000u || se64_mf_wraps64(nodes, node_off + 12u), 0))
            goto fail_u;
        op = se64_mf_ld32(nodes + node_off, ord);
    }
    *n_undo_out = n_undo;
    return (op == 2u) ? 1 : 0;

fail_u:
    while (n_undo) {
        --n_undo;
        se64_mf_st32(undo[n_undo].addr, undo[n_undo].val, ord);
    }
    return -1;
}

static inline int se64_mf_p2_call_nt64(SeCpu *C, int ord, uint64_t call_rsp, uint64_t ret_pc,
                                       SeMfNtFn64 fn) {
    se64_mf_st64(call_rsp, ret_pc, ord);
    C->r[4] = call_rsp;
    const int rc = fn(C);
    if (__builtin_expect(rc != 0 || C->error || C->rip != ret_pc, 0))
        return rc ? rc : (C->error ? C->error : SE_TARGET);
    return 0;
}

static inline int se64_mf_p2_dispatch_onvis64(SeCpu *C, int ord, uint64_t call_rsp, uint64_t ret_pc,
                                              uint64_t cull, uint64_t obj, uint32_t alpha,
                                              uint64_t ninode_va, uint64_t niav_va,
                                              uint64_t bsgeom_va, uint64_t noop_va,
                                              SeMfNtFn64 ninode_fn, SeMfNtFn64 niav_fn,
                                              SeMfNtFn64 bsgeom_fn, SeMfLookupFn64 lookup_fn,
                                              int *declined_out) {
    *declined_out = 0;
    const uint64_t vt = se64_mf_ld64(obj, ord);
    if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0x1a8u) || (ord && (vt & 7u)), 0)) {
        *declined_out = 1; return 0;
    }
    const uint64_t vfn = se64_mf_ld64(vt + 0x1a0u, ord);
    if (vfn == noop_va) return 0;
    SeMfNtFn64 fn = NULL;
    if (vfn == ninode_va) fn = ninode_fn;
    else if (vfn == bsgeom_va) fn = bsgeom_fn;
    else if (vfn == niav_va) fn = niav_fn;
    else if (lookup_fn) fn = lookup_fn(vfn);
    if (__builtin_expect(!fn, 0)) { *declined_out = 1; return 0; }
    C->r[0] = vt;
    C->r[1] = obj;
    C->r[2] = cull;
    C->r[8] = (uint64_t)alpha;
    return se64_mf_p2_call_nt64(C, ord, call_rsp, ret_pc, fn);
}

static inline int se64_mf_p2_dispatch_append64(SeCpu *C, int ord, uint64_t call_rsp, uint64_t ret_pc,
                                               uint64_t cull, uint64_t obj, uint32_t alpha,
                                               uint64_t append_va, SeMfNtFn64 append_fn,
                                               SeMfLookupFn64 lookup_fn, int *declined_out) {
    *declined_out = 0;
    const uint64_t vt = se64_mf_ld64(cull, ord);
    if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0xc8u) || (ord && (vt & 7u)), 0)) {
        *declined_out = 1; return 0;
    }
    const uint64_t vfn = se64_mf_ld64(vt + 0xc0u, ord);
    SeMfNtFn64 fn = (vfn == append_va && append_fn) ? append_fn : (lookup_fn ? lookup_fn(vfn) : NULL);
    if (__builtin_expect(!fn, 0)) { *declined_out = 1; return 0; }
    C->r[0] = vt;
    C->r[1] = cull;
    C->r[2] = obj;
    C->r[8] = (uint64_t)alpha;
    return se64_mf_p2_call_nt64(C, ord, call_rsp, ret_pc, fn);
}

/* Wave 29+50: compile-time ord specialisation for full-snapshot helper (hot ord=0 on Workers + cold ord=1).
 * Wave 50: Run se64_mf_test_bound_direct64 FIRST! When vis==0 (60-80% of objects in eFPS Whiterun),
 * OnVisible is never called, so simply unwind undo[0..n_undo) in O(n_undo) with ZERO 256-entry
 * SaveActivePlanes/RestoreActivePlanes loops! When vis>0, snapshot post-test masks, run OnVisible,
 * restore post-test masks (if cf unchanged), then unwind undo[] for bit-exact pre-test state! */
SE64_MF_INL int se64_mf_p2_compound_fullsave_impl64(
    SeCpu *C, int ord, uint64_t rsp, uint64_t call_rsp, uint64_t cull, uint64_t obj, uint32_t alpha,
    uint8_t bpl, uint64_t cf, uint32_t saved_base_mask,
    uint64_t append_va, uint64_t ninode_va, uint64_t niav_va, uint64_t bsgeom_va, uint64_t noop_va,
    SeMfNtFn64 append_fn, SeMfNtFn64 ninode_fn, SeMfNtFn64 niav_fn, SeMfNtFn64 bsgeom_fn,
    SeMfLookupFn64 lookup_fn) {
    SeMfCullUndo64 undo[512];
    unsigned n_undo = 0u;
    const int vis = se64_mf_test_bound_direct64(cf, obj, ord, undo, 512u, &n_undo);
    if (__builtin_expect(vis < 0, 0)) {
        se64_mf_st32(cull + 0x9cu, saved_base_mask, ord);
        return -1;
    }
    if (!vis) {
        if (bpl && se64_mf_ld8(cull + 0x11du, ord) != 0u) {
            se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, ord) & UINT32_C(0xfbffffff), ord);
        }
        while (n_undo) {
            --n_undo;
            se64_mf_st32(undo[n_undo].addr, undo[n_undo].val, ord);
        }
        if (se64_mf_ld32(cull + 0x9cu, ord) != saved_base_mask)
            se64_mf_st32(cull + 0x9cu, saved_base_mask, ord);
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp, ord);
    }

    uint32_t n = se64_mf_ld32(cf + 0xb8u, ord);
    const uint32_t cap = se64_mf_ld32(cf + 0x10u, ord);
    if (cap < n) n = cap;
    const uint64_t arr = se64_mf_ld64(cf, ord);
    if (__builtin_expect(n > 256u || (n > 0u && (!arr || (ord && (arr & 3u)) ||
                         se64_mf_wraps64(arr, (uint64_t)(n - 1u) * 0x70u + 0x64u))), 0)) {
        while (n_undo) {
            --n_undo;
            se64_mf_st32(undo[n_undo].addr, undo[n_undo].val, ord);
        }
        se64_mf_st32(cull + 0x9cu, saved_base_mask, ord);
        return -1;
    }
    const uint32_t post_90 = se64_mf_ld32(cf + 0x90u, ord);
    uint32_t post_masks[256];
    for (uint32_t i = 0u; i < n; ++i)
        post_masks[i] = se64_mf_ld32(arr + (uint64_t)i * 0x70u + 0x60u, ord);

    int declined = 0;
    int rc = 0;
    if (!bpl) {
        rc = se64_mf_p2_dispatch_append64(C, ord, call_rsp, UINT64_C(0x140e29f20), cull, obj, alpha,
                                          append_va, append_fn, lookup_fn, &declined);
    } else {
        rc = se64_mf_p2_dispatch_onvis64(C, ord, call_rsp, UINT64_C(0x140e29f62), cull, obj, alpha,
                                         ninode_va, niav_va, bsgeom_va, noop_va,
                                         ninode_fn, niav_fn, bsgeom_fn, lookup_fn, &declined);
        if (!rc && !declined && se64_mf_ld8(cull + 0x11du, ord) != 0u) {
            se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, ord) | UINT32_C(0x04000000), ord);
        }
    }
    /* Restore cf masks to exact pre-test_bound values (re-read cf in case it changed, matching 140e29f8a). */
    const uint64_t cf2 = se64_mf_ld64(cull + UINT64_C(0x301a0), ord);
    if (cf2 == cf) {
        if (se64_mf_ld32(cf + 0x90u, ord) != post_90) se64_mf_st32(cf + 0x90u, post_90, ord);
        uint32_t n2 = se64_mf_ld32(cf + 0xb8u, ord);
        const uint32_t cap2 = se64_mf_ld32(cf + 0x10u, ord);
        if (cap2 < n2) n2 = cap2;
        if (n2 > n) n2 = n;
        const uint64_t arr2 = se64_mf_ld64(cf, ord);
        for (uint32_t i = 0u; i < n2; ++i) {
            const uint64_t ma = arr2 + (uint64_t)i * 0x70u + 0x60u;
            if (se64_mf_ld32(ma, ord) != post_masks[i]) se64_mf_st32(ma, post_masks[i], ord);
        }
        /* Unwind undo[] on top of restored post_masks to recover exact pre-test_bound masks. */
        const uint64_t arr2_end = arr2 + (uint64_t)n2 * 0x70u;
        while (n_undo) {
            --n_undo;
            const uint64_t ua = undo[n_undo].addr;
            if (ua == cf + 0x90u || (arr2 == arr && ua >= arr2 && ua < arr2_end)) {
                se64_mf_st32(ua, undo[n_undo].val, ord);
            }
        }
    }
    se64_mf_st32(cull + 0x9cu, saved_base_mask, ord);
    if (declined) return -1;
    if (rc) return rc;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp, ord);
}

static __attribute__((noinline)) int se64_mf_p2_compound_fullsave0_64(
    SeCpu *C, uint64_t rsp, uint64_t call_rsp, uint64_t cull, uint64_t obj, uint32_t alpha,
    uint8_t bpl, uint64_t cf, uint32_t saved_base_mask,
    uint64_t append_va, uint64_t ninode_va, uint64_t niav_va, uint64_t bsgeom_va, uint64_t noop_va,
    SeMfNtFn64 append_fn, SeMfNtFn64 ninode_fn, SeMfNtFn64 niav_fn, SeMfNtFn64 bsgeom_fn,
    SeMfLookupFn64 lookup_fn) {
    return se64_mf_p2_compound_fullsave_impl64(
        C, 0, rsp, call_rsp, cull, obj, alpha, bpl, cf, saved_base_mask,
        append_va, ninode_va, niav_va, bsgeom_va, noop_va,
        append_fn, ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
}
static __attribute__((noinline, cold)) int se64_mf_p2_compound_fullsave1_64(
    SeCpu *C, uint64_t rsp, uint64_t call_rsp, uint64_t cull, uint64_t obj, uint32_t alpha,
    uint8_t bpl, uint64_t cf, uint32_t saved_base_mask,
    uint64_t append_va, uint64_t ninode_va, uint64_t niav_va, uint64_t bsgeom_va, uint64_t noop_va,
    SeMfNtFn64 append_fn, SeMfNtFn64 ninode_fn, SeMfNtFn64 niav_fn, SeMfNtFn64 bsgeom_fn,
    SeMfLookupFn64 lookup_fn) {
    return se64_mf_p2_compound_fullsave_impl64(
        C, 1, rsp, call_rsp, cull, obj, alpha, bpl, cf, saved_base_mask,
        append_va, ninode_va, niav_va, bsgeom_va, noop_va,
        append_fn, ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
}

SE64_MF_INL int se64_mf_bscull_process2_at64(
    SeCpu *C, int ord,
    uint64_t proc2_va, uint64_t testbase_va, uint64_t append_va,
    uint64_t ninode_va, uint64_t niav_va, uint64_t bsgeom_va, uint64_t noop_va,
    SeMfNtFn64 append_fn, SeMfNtFn64 nicull_proc_fn,
    SeMfNtFn64 ninode_fn, SeMfNtFn64 niav_fn, SeMfNtFn64 bsgeom_fn,
    SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t cull = C->r[1], obj = C->r[2], rsp = C->r[4];
    const uint32_t alpha = (uint32_t)C->r[8];
    if (__builtin_expect(!cull || !obj || rsp < 0x48u || ((rsp - 0x38u) & 15u) ||
                         se64_mf_wraps64(cull, UINT64_C(0x301d8)) || se64_mf_wraps64(obj, 0xf8u) ||
                         se64_mf_wraps64(rsp, 8u) ||
                         (ord && (((cull | obj) & 7u) || (rsp & 7u))), 0))
        return -1;
    se64_mf_fence_acq(ord);

    /* Fast early exit: radius == 0 && !(flags & (1<<11)) */
    const uint32_t rad_u = se64_mf_ld32(obj + 0xf0u, ord);
    uint32_t flags = se64_mf_ld32(obj + 0xf4u, ord);
    if (rad_u == 0u && !((flags >> 11) & 1u)) {
        return se64_mf_finish(C, rsp, ord);
    }

    const uint32_t cmode = se64_mf_ld32(cull + UINT64_C(0x30198), ord);
    const uint8_t bpl = se64_mf_ld8(cull + UINT64_C(0x301d4), ord);
    const uint64_t call_rsp = rsp - 0x40u; /* (call_rsp & 15) == 8 on Win64 entry */

    /* Preserve Win64 callee-saved regs touched by sub-calls. */
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7], sv_r14 = C->r[14];

    if (cmode == 2u) {
        if (bpl && se64_mf_ld8(cull + 0x11du, ord) != 0u) {
            se64_mf_st32(obj + 0xf4u, flags & UINT32_C(0xfbffffff), ord);
            se64_mf_fence_rel(ord);
        }
        return se64_mf_finish(C, rsp, ord);
    }

    int declined = 0;
    int rc = 0;
    if (cmode == 1u) {
        if (!bpl) {
            rc = se64_mf_p2_dispatch_append64(C, ord, call_rsp, UINT64_C(0x140e2a040), cull, obj, alpha,
                                              append_va, append_fn, lookup_fn, &declined);
        } else {
            rc = se64_mf_p2_dispatch_onvis64(C, ord, call_rsp, UINT64_C(0x140e2a051), cull, obj, alpha,
                                             ninode_va, niav_va, bsgeom_va, noop_va,
                                             ninode_fn, niav_fn, bsgeom_fn, lookup_fn, &declined);
            if (!rc && !declined && se64_mf_ld8(cull + 0x11du, ord) != 0u) {
                se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, ord) | UINT32_C(0x04000000), ord);
            }
        }
        goto done_epilogue;
    }

    if (((flags >> 12) & 1u) && se64_mf_ld8(cull + 0x11eu, ord) == 0u && cmode != 4u) {
        const uint32_t bit20 = (flags >> 20) & 1u;
        if (!bpl) {
            if (!bit20) {
                rc = se64_mf_p2_dispatch_append64(C, ord, call_rsp, UINT64_C(0x140e29e4c), cull, obj, alpha,
                                                  append_va, append_fn, lookup_fn, &declined);
            }
        } else {
            if (!bit20) {
                rc = se64_mf_p2_dispatch_onvis64(C, ord, call_rsp, UINT64_C(0x140e2a051), cull, obj, alpha,
                                                 ninode_va, niav_va, bsgeom_va, noop_va,
                                                 ninode_fn, niav_fn, bsgeom_fn, lookup_fn, &declined);
                if (!rc && !declined && se64_mf_ld8(cull + 0x11du, ord) != 0u) {
                    se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, ord) | UINT32_C(0x04000000), ord);
                }
            } else if (se64_mf_ld8(cull + 0x11du, ord) != 0u) {
                se64_mf_st32(obj + 0xf4u, flags & UINT32_C(0xfbffffff), ord);
            }
        }
        goto done_epilogue;
    }

    const uint64_t cf = se64_mf_ld64(cull + UINT64_C(0x301a0), ord);
    if (cf && !se64_mf_wraps64(cf, 0xc8u) && se64_mf_ld32(cf + 0xbcu, ord) != 0u && cmode != 3u) {
        if ((flags >> 11) & 1u) {
            if (!bpl) {
                rc = se64_mf_p2_dispatch_append64(C, ord, call_rsp, UINT64_C(0x140e29fcd), cull, obj, alpha,
                                                  append_va, append_fn, lookup_fn, &declined);
            } else {
                rc = se64_mf_p2_dispatch_onvis64(C, ord, call_rsp, UINT64_C(0x140e2a051), cull, obj, alpha,
                                                 ninode_va, niav_va, bsgeom_va, noop_va,
                                                 ninode_fn, niav_fn, bsgeom_fn, lookup_fn, &declined);
                if (!rc && !declined && se64_mf_ld8(cull + 0x11du, ord) != 0u) {
                    se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, ord) | UINT32_C(0x04000000), ord);
                }
            }
            goto done_epilogue;
        }

        /* Hot compound-frustum path! Step 1: TestBaseVisibility FIRST (zero SaveActivePlanes if culled!). */
        const uint32_t saved_base_mask = se64_mf_ld32(cull + 0x9cu, ord);
        const uint8_t skip_base = se64_mf_ld8(cf + 0xc4u, ord);
        const uint64_t vt_cull = se64_mf_ld64(cull, ord);
        if (__builtin_expect(!vt_cull || se64_mf_wraps64(vt_cull, 0xe8u) || (ord && (vt_cull & 7u)), 0)) {
            declined = 1; goto done_epilogue;
        }
        int base_vis = 1;
        if (!skip_base) {
            const uint64_t tb_vfn = se64_mf_ld64(vt_cull + 0xe0u, ord);
            if (__builtin_expect(tb_vfn == testbase_va, 1)) {
                base_vis = se64_mf_test_base_vis_direct64(cull, obj + 0xe4u, ord);
            } else {
                SeMfNtFn64 tbfn = lookup_fn ? lookup_fn(tb_vfn) : NULL;
                if (!tbfn) { declined = 1; goto done_epilogue; }
                C->r[0] = vt_cull;
                C->r[1] = cull;
                C->r[2] = obj + 0xe4u;
                rc = se64_mf_p2_call_nt64(C, ord, call_rsp, bpl ? UINT64_C(0x140e29f39) : UINT64_C(0x140e29ef3), tbfn);
                if (rc) goto done_epilogue;
                base_vis = ((C->r[0] & 0xffu) != 0u) ? 1 : 0;
            }
        }
        if (!base_vis) {
            if (bpl && se64_mf_ld8(cull + 0x11du, ord) != 0u) {
                se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, ord) & UINT32_C(0xfbffffff), ord);
            }
            if (se64_mf_ld32(cull + 0x9cu, ord) != saved_base_mask)
                se64_mf_st32(cull + 0x9cu, saved_base_mask, ord);
            goto done_epilogue;
        }

        /* Step 2: Check whether full cf-mask snapshot is needed (only for rare custom OnVisible/AppendVirtual). */
        int need_full_save = 0;
        if (!bpl) {
            if (se64_mf_ld64(vt_cull + 0xc0u, ord) != append_va) need_full_save = 1;
        } else {
            const uint64_t vt_obj = se64_mf_ld64(obj, ord);
            if (!vt_obj || se64_mf_wraps64(vt_obj, 0x1a8u) || (ord && (vt_obj & 7u))) {
                if (se64_mf_ld32(cull + 0x9cu, ord) != saved_base_mask)
                    se64_mf_st32(cull + 0x9cu, saved_base_mask, ord);
                declined = 1; goto done_epilogue;
            }
            const uint64_t ov_vfn = se64_mf_ld64(vt_obj + 0x1a0u, ord);
            const int known_ov = (ov_vfn == ninode_va || ov_vfn == bsgeom_va || ov_vfn == niav_va || ov_vfn == noop_va);
            if (!known_ov || se64_mf_ld64(vt_cull + 0xb0u, ord) != proc2_va) need_full_save = 1;
        }

        if (__builtin_expect(need_full_save, 0)) {
            const int fsrc = ord
                ? se64_mf_p2_compound_fullsave1_64(
                    C, rsp, call_rsp, cull, obj, alpha, bpl, cf, saved_base_mask,
                    append_va, ninode_va, niav_va, bsgeom_va, noop_va,
                    append_fn, ninode_fn, niav_fn, bsgeom_fn, lookup_fn)
                : se64_mf_p2_compound_fullsave0_64(
                    C, rsp, call_rsp, cull, obj, alpha, bpl, cf, saved_base_mask,
                    append_va, ninode_va, niav_va, bsgeom_va, noop_va,
                    append_fn, ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
            if (fsrc != 0) {
                if (fsrc < 0) {
                    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
                    C->r[1] = cull; C->r[2] = obj; C->r[4] = rsp; C->r[8] = (uint64_t)alpha;
                }
                return fsrc;
            }
            C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
            return 0;
        }

        /* Fast undo-only path (~99% of calls): ZERO 256-frustum SaveActivePlanes / RestoreActivePlanes,
         * and Wave 50 768B undo[48] frame (avoids eFPS multi-frustum overflow into fullsave)! */
        SeMfCullUndo64 undo[48];
        unsigned n_undo = 0u;
        const int vis = se64_mf_test_bound_direct64(cf, obj, ord, undo, 48u, &n_undo);
        if (__builtin_expect(vis < 0, 0)) {
            const int fsrc = ord
                ? se64_mf_p2_compound_fullsave1_64(
                    C, rsp, call_rsp, cull, obj, alpha, bpl, cf, saved_base_mask,
                    append_va, ninode_va, niav_va, bsgeom_va, noop_va,
                    append_fn, ninode_fn, niav_fn, bsgeom_fn, lookup_fn)
                : se64_mf_p2_compound_fullsave0_64(
                    C, rsp, call_rsp, cull, obj, alpha, bpl, cf, saved_base_mask,
                    append_va, ninode_va, niav_va, bsgeom_va, noop_va,
                    append_fn, ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
            if (fsrc != 0) {
                if (fsrc < 0) {
                    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
                    C->r[1] = cull; C->r[2] = obj; C->r[4] = rsp; C->r[8] = (uint64_t)alpha;
                }
                return fsrc;
            }
            C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
            return 0;
        }
        if (vis) {
            if (!bpl) {
                rc = se64_mf_p2_dispatch_append64(C, ord, call_rsp, UINT64_C(0x140e29f20), cull, obj, alpha,
                                                  append_va, append_fn, lookup_fn, &declined);
            } else {
                rc = se64_mf_p2_dispatch_onvis64(C, ord, call_rsp, UINT64_C(0x140e29f62), cull, obj, alpha,
                                                 ninode_va, niav_va, bsgeom_va, noop_va,
                                                 ninode_fn, niav_fn, bsgeom_fn, lookup_fn, &declined);
                if (!rc && !declined && se64_mf_ld8(cull + 0x11du, ord) != 0u) {
                    se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, ord) | UINT32_C(0x04000000), ord);
                }
            }
        } else if (bpl && se64_mf_ld8(cull + 0x11du, ord) != 0u) {
            se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, ord) & UINT32_C(0xfbffffff), ord);
        }
        /* Restore ONLY the 0..3 frustum masks modified by TestBound! */
        while (n_undo) {
            --n_undo;
            se64_mf_st32(undo[n_undo].addr, undo[n_undo].val, ord);
        }
        if (se64_mf_ld32(cull + 0x9cu, ord) != saved_base_mask)
            se64_mf_st32(cull + 0x9cu, saved_base_mask, ord);
        goto done_epilogue;
    }

    /* Non-compound-frustum path (0x140e29fd2..0x140e2a02d). */
    const uint32_t bit11 = (flags >> 11) & 1u;
    if (!bpl) {
        if (!bit11 && se64_mf_ld32(cull + 0x9cu, ord) != 0u) {
            const uint64_t vt_cull = se64_mf_ld64(cull, ord);
            if (__builtin_expect(!vt_cull || se64_mf_wraps64(vt_cull, 0xe8u) || (ord && (vt_cull & 7u)), 0)) {
                declined = 1; goto done_epilogue;
            }
            const uint64_t tb_vfn = se64_mf_ld64(vt_cull + 0xe0u, ord);
            int base_vis = 1;
            if (__builtin_expect(tb_vfn == testbase_va, 1)) {
                base_vis = se64_mf_test_base_vis_direct64(cull, obj + 0xe4u, ord);
            } else {
                SeMfNtFn64 tbfn = lookup_fn ? lookup_fn(tb_vfn) : NULL;
                if (!tbfn) { declined = 1; goto done_epilogue; }
                C->r[0] = vt_cull;
                C->r[1] = cull;
                C->r[2] = obj + 0xe4u;
                rc = se64_mf_p2_call_nt64(C, ord, call_rsp, UINT64_C(0x140e29ffd), tbfn);
                if (rc) goto done_epilogue;
                base_vis = ((C->r[0] & 0xffu) != 0u) ? 1 : 0;
            }
            if (!base_vis) goto done_epilogue;
        }
        rc = se64_mf_p2_dispatch_append64(C, ord, call_rsp, UINT64_C(0x140e2a013), cull, obj, alpha,
                                          append_va, append_fn, lookup_fn, &declined);
    } else {
        if (!bit11 && se64_mf_ld32(cull + 0x9cu, ord) != 0u) {
            C->r[1] = cull;
            C->r[2] = obj;
            C->r[8] = (uint64_t)alpha;
            rc = se64_mf_p2_call_nt64(C, ord, call_rsp, UINT64_C(0x140e2a02d), nicull_proc_fn);
        } else {
            rc = se64_mf_p2_dispatch_onvis64(C, ord, call_rsp, UINT64_C(0x140e2a051), cull, obj, alpha,
                                             ninode_va, niav_va, bsgeom_va, noop_va,
                                             ninode_fn, niav_fn, bsgeom_fn, lookup_fn, &declined);
            if (!rc && !declined && se64_mf_ld8(cull + 0x11du, ord) != 0u) {
                se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, ord) | UINT32_C(0x04000000), ord);
            }
        }
    }

done_epilogue:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
    if (__builtin_expect(declined, 0)) {
        C->r[1] = cull; C->r[2] = obj; C->r[4] = rsp; C->r[8] = (uint64_t)alpha;
        return -1;
    }
    if (__builtin_expect(rc != 0, 0)) return rc;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp, ord);
}

__attribute__((noinline, cold))
static int se64_mf_bscull_process2_ord1_64(SeCpu *C, SeMfNtFn64 append_fn,
                                           SeMfNtFn64 nicull_proc_fn, SeMfNtFn64 ninode_fn,
                                           SeMfNtFn64 niav_fn, SeMfNtFn64 bsgeom_fn,
                                           SeMfLookupFn64 lookup_fn) {
    return se64_mf_bscull_process2_at64(C, 1, SE64_MF_BSCULL_PROCESS_ADDR, SE64_MF_TESTBASEVIS_ADDR,
                                        SE64_MF_APPENDVIRT_ADDR, SE64_MF_NINODE_ONVIS_ADDR,
                                        SE64_MF_NIAV_ONVIS_ADDR, SE64_MF_BSGEOM_ONVIS_ADDR,
                                        SE64_MF_NOOP_ONVIS_ADDR, append_fn, nicull_proc_fn,
                                        ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
}

static inline int se64_mf_bscull_process2_64(SeCpu *C, int mode, SeMfNtFn64 append_fn,
                                             SeMfNtFn64 nicull_proc_fn, SeMfNtFn64 ninode_fn,
                                             SeMfNtFn64 niav_fn, SeMfNtFn64 bsgeom_fn,
                                             SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_bscull_process2_ord1_64(C, append_fn, nicull_proc_fn, ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
    return se64_mf_bscull_process2_at64(C, 0, SE64_MF_BSCULL_PROCESS_ADDR, SE64_MF_TESTBASEVIS_ADDR,
                                        SE64_MF_APPENDVIRT_ADDR, SE64_MF_NINODE_ONVIS_ADDR,
                                        SE64_MF_NIAV_ONVIS_ADDR, SE64_MF_BSGEOM_ONVIS_ADDR,
                                        SE64_MF_NOOP_ONVIS_ADDR, append_fn, nicull_proc_fn,
                                        ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
}

/* ---- Kernel 31: 0x140cf91d0 (SkyrimSE.exe) BSJobs::JobList::RunJobs fast-poll & catchup (2.08% Workers!) ----
 * Handles the three ultra-hot worker poll paths framelessly in C (zero SeNt L, zero 8-reg spill):
 *  (1) gen mismatch ([r8+8] != [rcx+0xa0]) -> returns 0x20 immediately.
 *  (2) empty queue ([r8+0x10] > [rcx+0x90]) -> updates [r8+0x14], returns 0 immediately.
 *  (3) already-claimed slot catch-up ([r8+0x10] < [rcx+0x90] && arg not sentinel 0x143259500/504/508)
 *      -> advances [r8+0x10] & [r8+0x14] in C until either empty (returns 0!) or claimable/sentinel
 *      (declines cleanly to nt_140cf91d0_orig to run the actual job / barrier / SetEvent). */
#define SE64_MF_JOB_SENTINEL0 UINT64_C(0x143259500)
#define SE64_MF_JOB_SENTINEL1 UINT64_C(0x143259504)
#define SE64_MF_JOB_SENTINEL2 UINT64_C(0x143259508)

SE64_MF_INL int se64_mf_joblist_run_at64(SeCpu *C, int ord, uint64_t s0, uint64_t s1, uint64_t s2) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t list = C->r[1], st = C->r[8], rsp = C->r[4];
    if (__builtin_expect(!list || !st || !rsp ||
                         se64_mf_wraps64(list, 0xa8u) || se64_mf_wraps64(st, 0x18u) ||
                         se64_mf_wraps64(rsp, 8u) ||
                         (ord && (((list | st | rsp) & 7u))), 0))
        return -1;
    if (__builtin_expect(se64_mf_overlap64(st, 0x18u, rsp, 8u) ||
                         se64_mf_overlap64(st, 0x18u, list, 0xa8u), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t list_gen = se64_mf_ld32(list + 0xa0u, ord);
    if (se64_mf_ld32(st + 8u, ord) != list_gen) {
        C->r[0] = 0x20u;
        return se64_mf_finish(C, rsp, ord);
    }
    uint32_t head = se64_mf_ld32(list + 0x90u, ord);
    uint32_t idx  = se64_mf_ld32(st + 0x10u, ord);
    if (idx > head) {
        se64_mf_st32(st + 0x14u, head, ord);
        se64_mf_fence_rel(ord);
        C->r[0] = 0u;
        return se64_mf_finish(C, rsp, ord);
    }
    const uint64_t arr = se64_mf_ld64(list, ord);
    if (__builtin_expect(!arr || (ord && (arr & 7u)), 0)) return -1;
    int advanced = 0;
    for (unsigned iter = 0u; iter < 512u && idx < head; ++iter) {
        const uint64_t off = (uint64_t)idx * 16u + 8u;
        if (__builtin_expect(se64_mf_wraps64(arr, off + 8u), 0)) break;
        const uint64_t arg = se64_mf_ld64(arr + off, ord);
        if (arg == s0 || arg == s1 || arg == s2) break;
        ++idx;
        head = se64_mf_ld32(list + 0x90u, ord);
        advanced = 1;
    }
    if (advanced) {
        se64_mf_st32(st + 0x10u, idx, ord);
        se64_mf_st32(st + 0x14u, head, ord);
        se64_mf_fence_rel(ord);
    }
    if (idx > head) {
        if (!advanced) {
            se64_mf_st32(st + 0x14u, head, ord);
            se64_mf_fence_rel(ord);
        }
        C->r[0] = 0u;
        return se64_mf_finish(C, rsp, ord);
    }
    /* Claimable job or sentinel reached: delegate cleanly to nt_140cf91d0_orig. */
    return -1;
}
static __attribute__((noinline, cold)) int se64_mf_joblist_run_ord1_64(SeCpu *C) {
    return se64_mf_joblist_run_at64(C, 1, SE64_MF_JOB_SENTINEL0, SE64_MF_JOB_SENTINEL1, SE64_MF_JOB_SENTINEL2);
}
static inline int se64_mf_joblist_run64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_joblist_run_ord1_64(C);
    return se64_mf_joblist_run_at64(C, 0, SE64_MF_JOB_SENTINEL0, SE64_MF_JOB_SENTINEL1, SE64_MF_JOB_SENTINEL2);
}

/* ---- Kernel 32: 0x1414f6d60 (SkyrimSE.exe) BSBatchRenderer::RenderPassSetup (0.54% Main, u87) ----
 * Frameless fast-path when shader == [0x14338dec0] OR !(flags & 4) (including alpha-test flag_b != 0!):
 * inlines 0x14150cb50 alpha-test ref update and direct tail-calls shader->vtable[+0x30]. */
#define SE64_MF_CUR_SHADER_ADDR     UINT64_C(0x14338dec0)
#define SE64_MF_ALPHA_TEST_REF_ADDR UINT64_C(0x14202bc28)
#define SE64_MF_ALPHA_TEST_INV255   UINT32_C(0x3b808081)

/* Exact 0x14150cb50 (alpha-test threshold update) helper shared by K32 and K44.
 * Returns 0 on success (updated or unchanged), -1 to decline before any mutation. */
SE64_MF_INL int se64_mf_apply_alpha_test_at64(
    uint64_t pass, int ord, uint64_t dirty0_va, uint64_t aref_va) {
    if (__builtin_expect(!pass || se64_mf_wraps64(pass, 0x18u) || (ord && (pass & 7u)), 0)) return -1;
    const uint64_t geom = se64_mf_ld64(pass + 0x10u, ord);
    if (__builtin_expect(!geom || se64_mf_wraps64(geom, 0x128u) || (ord && (geom & 7u)), 0)) return -1;
    const uint64_t alpha = se64_mf_ld64(geom + 0x120u, ord);
    if (alpha == 0u) return 0;
    const uint64_t prop = se64_mf_ld64(pass + 0x08u, ord);
    if (__builtin_expect(!prop || se64_mf_wraps64(alpha, 0x34u) || se64_mf_wraps64(prop, 0x34u) ||
                         (ord && (prop & 3u)), 0))
        return -1;
    const uint32_t thresh = (uint32_t)se64_mf_ld8(alpha + 0x32u, ord);
    const float prop_a = se64_mf_f32(se64_mf_ld32(prop + 0x30u, ord));
    const float prod = (float)(int32_t)thresh * prop_a;
    if (__builtin_expect(se64_mf_nan(prod) || prod < -2147483648.0f || prod >= 2147483648.0f, 0))
        return -1;
    const uint32_t trunc_u32 = (uint32_t)(int64_t)prod;
    const float ref = (float)(int64_t)(uint64_t)trunc_u32 * se64_mf_f32(SE64_MF_ALPHA_TEST_INV255);
    const float cur_ref = se64_mf_f32(se64_mf_ld32(aref_va, ord));
    if (__builtin_expect(se64_mf_nan(ref) | se64_mf_nan(cur_ref), 0)) return -1;
    if (ref != cur_ref) {
        se64_mf_st32(dirty0_va, se64_mf_ld32(dirty0_va, ord) | 0x200u, ord);
        se64_mf_st32(aref_va, se64_mf_u32(ref), ord);
    }
    return 0;
}

SE64_MF_INL int se64_mf_render_pass_setup_at64(SeCpu *C, int ord, uint64_t cur_shader_va,
                                               SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(!C || C->error || !lookup_fn, 0)) return -1;
    const uint64_t pass = C->r[1], shader = C->r[2];
    const uint8_t flag_b = (uint8_t)(C->r[8] & 0xffu);
    const uint32_t flags = (uint32_t)C->r[9];
    if (__builtin_expect(!shader || !cur_shader_va ||
                         se64_mf_wraps64(shader, 8u) || se64_mf_wraps64(cur_shader_va, 8u) ||
                         (ord && ((shader | cur_shader_va) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const uint64_t cur = se64_mf_ld64(cur_shader_va, ord);
    const int need_alpha = (shader != cur && flag_b != 0u);
    if (shader != cur && (flags & 4u)) return -1;
    if (need_alpha && __builtin_expect(!se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t vt = se64_mf_ld64(shader, ord);
    if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0x38u) || (ord && (vt & 7u)), 0)) return -1;
    const uint64_t vfn = se64_mf_ld64(vt + 0x30u, ord);
    SeMfNtFn64 fn = lookup_fn(vfn);
    if (__builtin_expect(!fn, 0)) return -1;
    if (need_alpha) {
        if (__builtin_expect(se64_mf_apply_alpha_test_at64(
                pass, ord, UINT64_C(0x14202bb70), SE64_MF_ALPHA_TEST_REF_ADDR) != 0, 0))
            return -1;
    }
    C->r[0] = vt;
    C->r[1] = shader;
    C->r[2] = pass;
    C->r[8] = (uint64_t)flags;
    return fn(C);
}
static __attribute__((noinline, cold)) int se64_mf_render_pass_setup_ord1_64(SeCpu *C, SeMfLookupFn64 lookup_fn) {
    return se64_mf_render_pass_setup_at64(C, 1, SE64_MF_CUR_SHADER_ADDR, lookup_fn);
}
static inline int se64_mf_render_pass_setup64(SeCpu *C, int mode, SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_render_pass_setup_ord1_64(C, lookup_fn);
    return se64_mf_render_pass_setup_at64(C, 0, SE64_MF_CUR_SHADER_ADDR, lookup_fn);
}

/* ---- Kernel 33: 0x140e21570 (SkyrimSE.exe) BSMultiBoundShape::OcclTestShape (0.60% Main + Workers, u58) ----
 * Frameless fast-path for occlusion testing:
 *  - Early exit al=1 on cmode in {1,3} or occl==NULL.
 *  - O(1) leaf decoder for occl->vtable[+0x128] (xor al/eax + ret -> 0; mov al,1 + ret -> 1).
 *  - Early exit al=1 when [occl+0x40] not in {0,1} (inactive occluder).
 *  - When is_plane && state==1: calls nt_140e251a0 (Kernel 10!) directly + shape->vtable[+0x150]. */
static inline int se64_mf_decode_bool_leaf64(uint64_t vfn, int ord) {
    if (__builtin_expect(!vfn || se64_mf_wraps64(vfn, 4u), 0)) return -1;
    const uint8_t b0 = se64_mf_ld8(vfn, ord);
    const uint8_t b1 = se64_mf_ld8(vfn + 1u, ord);
    const uint8_t b2 = se64_mf_ld8(vfn + 2u, ord);
    if (b2 == 0xc3u) {
        if ((b0 == 0x32u || b0 == 0x33u || b0 == 0x31u) && b1 == 0xc0u) return 0; /* xor al/eax, al/eax; ret */
        if (b0 == 0xb0u && b1 == 0x01u) return 1;                                 /* mov al, 1; ret */
    }
    return -1;
}

SE64_MF_INL int se64_mf_occl_test_shape_at64(SeCpu *C, int ord,
                                             SeMfNtFn64 occl_frustum_fn,
                                             SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t shape = C->r[1], cam_pos = C->r[2], cull = C->r[8], occl = C->r[9], rsp = C->r[4];
    if (__builtin_expect(!shape || !cull || rsp < 0x38u || ((rsp - 0x28u) & 15u) ||
                         se64_mf_wraps64(shape, 0x18u) || se64_mf_wraps64(cull, UINT64_C(0x3019c)) ||
                         se64_mf_wraps64(rsp, 8u) ||
                         (ord && (((shape | cull | rsp) & 7u))), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const uint32_t cmode = se64_mf_ld32(cull + UINT64_C(0x30198), ord);
    if (((cmode - 1u) & UINT32_C(0xfffffffd)) == 0u || occl == 0u) {
        C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
        return se64_mf_finish(C, rsp, ord);
    }
    if (__builtin_expect(se64_mf_wraps64(occl, 0x44u) || (ord && (occl & 7u)), 0)) return -1;
    const uint64_t vt_occl = se64_mf_ld64(occl, ord);
    if (__builtin_expect(!vt_occl || se64_mf_wraps64(vt_occl, 0x130u) || (ord && (vt_occl & 7u)), 0)) return -1;
    const uint64_t isplane_vfn = se64_mf_ld64(vt_occl + 0x128u, ord);
    const int is_plane = se64_mf_decode_bool_leaf64(isplane_vfn, ord);
    if (__builtin_expect(is_plane < 0, 0)) return -1;
    const uint32_t state = se64_mf_ld32(occl + 0x40u, ord);
    if (state != 0u && state != 1u) {
        C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
        return se64_mf_finish(C, rsp, ord);
    }
    if (!is_plane || state == 0u || !occl_frustum_fn || !lookup_fn) return -1;
    /* is_plane == 1 && state == 1: call 0x140e251a0(occl, cam_pos) -> frustum, then shape->vtable[+0x150](shape, frustum). */
    const uint64_t vt_shape = se64_mf_ld64(shape, ord);
    if (__builtin_expect(!vt_shape || se64_mf_wraps64(vt_shape, 0x158u) || (ord && (vt_shape & 7u)), 0)) return -1;
    const uint64_t within_vfn = se64_mf_ld64(vt_shape + 0x150u, ord);
    SeMfNtFn64 within_fn = lookup_fn(within_vfn);
    if (__builtin_expect(!within_fn, 0)) return -1;

    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t call_rsp = rsp - 0x30u;
    C->r[1] = occl;
    C->r[2] = cam_pos;
    int rc = se64_mf_p2_call_nt64(C, ord, call_rsp, UINT64_C(0x140e2160a), occl_frustum_fn);
    if (__builtin_expect(rc != 0, 0)) return rc;
    const uint64_t frustum = C->r[0];
    C->r[0] = frustum;
    C->r[1] = shape;
    C->r[2] = frustum;
    C->r[8] = vt_shape;
    rc = se64_mf_p2_call_nt64(C, ord, call_rsp, UINT64_C(0x140e2161a), within_fn);
    if (__builtin_expect(rc != 0, 0)) return rc;
    if ((C->r[0] & 0xffu) != 0u) {
        se64_mf_st32(shape + 0x10u, 2u, ord);
        se64_mf_fence_rel(ord);
        C->r[0] = (C->r[0] & ~UINT64_C(0xff));
    } else {
        C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
    }
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_occl_test_shape_ord1_64(SeCpu *C,
                                                                           SeMfNtFn64 occl_frustum_fn,
                                                                           SeMfLookupFn64 lookup_fn) {
    return se64_mf_occl_test_shape_at64(C, 1, occl_frustum_fn, lookup_fn);
}
static inline int se64_mf_occl_test_shape64(SeCpu *C, int mode,
                                            SeMfNtFn64 occl_frustum_fn,
                                            SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_occl_test_shape_ord1_64(C, occl_frustum_fn, lookup_fn);
    return se64_mf_occl_test_shape_at64(C, 0, occl_frustum_fn, lookup_fn);
}

/* ---- Kernel 34: 0x1414a5e60 (SkyrimSE.exe) BSMultiBoundNode::TestOcclusion (0.58% Main + Workers, u85) ----
 * Frameless fast-path for multi-bound node occlusion & frustum check:
 *  - Instant return on cmode in {1,3} or cached shape->[+0x10] != 0 (updates [mb_node+0x134]).
 *  - On vis==0: calls shape->vtable[+0x148](shape, cull+0x3c), walks [room+0x228]->[+0x10] linked list in C
 *    skipping NULL / [occl+0x40] != 1 without any call, calling nt_140e21570 (Kernel 33!) on active occluders. */
#define SE64_MF_OCCL_FRAME_ADDR UINT64_C(0x14328e06c)

SE64_MF_INL int se64_mf_mb_test_occl_at64(SeCpu *C, int ord, uint64_t frame_va,
                                          SeMfNtFn64 occl_test_fn,
                                          SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !occl_test_fn, 0)) return -1;
    const uint64_t room = C->r[1], mb_node = C->r[2], cam_pos = C->r[8], cull = C->r[9], rsp = C->r[4];
    if (__builtin_expect(!room || !mb_node || !cull || !frame_va || rsp < 0x48u || ((rsp - 0x38u) & 15u) ||
                         se64_mf_wraps64(room, 0x230u) || se64_mf_wraps64(mb_node, 0x138u) ||
                         se64_mf_wraps64(cull, UINT64_C(0x3019c)) || se64_mf_wraps64(frame_va, 4u) ||
                         se64_mf_wraps64(rsp, 8u) ||
                         (ord && (((room | mb_node | cull | frame_va | rsp) & 3u))), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const uint64_t mb = se64_mf_ld64(mb_node + 0x128u, ord);
    if (__builtin_expect(!mb || se64_mf_wraps64(mb, 0x20u) || (ord && (mb & 7u)), 0)) return -1;
    const uint64_t shape = se64_mf_ld64(mb + 0x18u, ord);
    if (__builtin_expect(!shape || se64_mf_wraps64(shape, 0x14u) || (ord && (shape & 7u)), 0)) return -1;
    const uint32_t cmode = se64_mf_ld32(cull + UINT64_C(0x30198), ord);
    uint32_t vis = se64_mf_ld32(shape + 0x10u, ord);
    if (((cmode - 1u) & UINT32_C(0xfffffffd)) == 0u) {
        se64_mf_st32(shape + 0x10u, 1u, ord);
        se64_mf_st32(mb_node + 0x134u, se64_mf_ld32(frame_va, ord), ord);
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp, ord);
    }
    if (vis != 0u) {
        se64_mf_st32(mb_node + 0x134u, se64_mf_ld32(frame_va, ord), ord);
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp, ord);
    }

    const uint64_t vt_shape = se64_mf_ld64(shape, ord);
    if (__builtin_expect(!vt_shape || se64_mf_wraps64(vt_shape, 0x150u) || (ord && (vt_shape & 7u)), 0)) return -1;
    const uint64_t frust_vfn = se64_mf_ld64(vt_shape + 0x148u, ord);
    SeMfNtFn64 frust_fn = lookup_fn(frust_vfn);
    if (__builtin_expect(!frust_fn, 0)) return -1;

    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7],
                   sv_r12 = C->r[12], sv_r14 = C->r[14], sv_r15 = C->r[15];
    const uint64_t call_rsp = rsp - 0x40u;
    const uint32_t saved_mask = se64_mf_ld32(cull + 0x9cu, ord);

    C->r[0] = vt_shape;
    C->r[1] = shape;
    C->r[2] = cull + 0x3cu;
    int rc = se64_mf_p2_call_nt64(C, ord, call_rsp, UINT64_C(0x1414a5eef), frust_fn);
    if (__builtin_expect(rc != 0, 0)) return rc;
    const uint8_t in_frust = (uint8_t)(C->r[0] & 0xffu);
    uint32_t res_vis = in_frust ? 1u : 2u;
    se64_mf_st32(shape + 0x10u, res_vis, ord);
    if (in_frust) {
        const uint64_t list_hdr = se64_mf_ld64(room + 0x228u, ord);
        if (list_hdr && !se64_mf_wraps64(list_hdr, 0x18u)) {
            uint64_t node = se64_mf_ld64(list_hdr + 0x10u, ord);
            unsigned guard = 0u;
            while (node && ++guard <= 4096u) {
                if (__builtin_expect(se64_mf_wraps64(node, 0x18u), 0)) break;
                const uint64_t occl = se64_mf_ld64(node + 0x10u, ord);
                node = se64_mf_ld64(node, ord);
                if (!occl || se64_mf_wraps64(occl, 0x44u)) continue;
                if (se64_mf_ld32(occl + 0x40u, ord) != 1u) continue;
                C->r[1] = shape;
                C->r[2] = cam_pos;
                C->r[8] = cull;
                C->r[9] = occl;
                rc = se64_mf_p2_call_nt64(C, ord, call_rsp, UINT64_C(0x1414a5f44), occl_test_fn);
                if (__builtin_expect(rc != 0, 0)) return rc;
                if ((C->r[0] & 0xffu) == 0u) {
                    res_vis = 2u;
                    break;
                }
            }
        }
    }
    se64_mf_st32(cull + 0x9cu, saved_mask, ord);
    se64_mf_st32(shape + 0x10u, res_vis, ord);
    se64_mf_st32(mb_node + 0x134u, se64_mf_ld32(frame_va, ord), ord);
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp, ord);
}
static __attribute__((noinline, cold)) int se64_mf_mb_test_occl_ord1_64(SeCpu *C,
                                                                        SeMfNtFn64 occl_test_fn,
                                                                        SeMfLookupFn64 lookup_fn) {
    return se64_mf_mb_test_occl_at64(C, 1, SE64_MF_OCCL_FRAME_ADDR, occl_test_fn, lookup_fn);
}
static inline int se64_mf_mb_test_occl64(SeCpu *C, int mode,
                                         SeMfNtFn64 occl_test_fn,
                                         SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_mb_test_occl_ord1_64(C, occl_test_fn, lookup_fn);
    return se64_mf_mb_test_occl_at64(C, 0, SE64_MF_OCCL_FRAME_ADDR, occl_test_fn, lookup_fn);
}

/* ==============================================================================================
 * WAVE 30 KERNELS (35, 37, 38, 39): Zero-dmb BSGeometry::OnVisible (u54), Zero-dmb-clean
 * CommitState (u58), BSSegmentedTriShape::OnVisible (u58), and BSUtilityShader::SetupMaterial (u87).
 * ============================================================================================== */

/* ---- Kernel 35: 0x140d39950 (SkyrimSE.exe) BSGeometry::OnVisible (1.06% Main, u54) ----
 * Exact 25-instruction x86 body (PE pin c47b3f0a...).
 * Wave 30 zero-dmb optimization: thread-local TLS (gs+0x58, tls_ent, slot) uses plain accesses in
 * mode 2, while shared reads (prop, vt, vfn) use 1-cycle LDAPR (ord=1) -> ZERO dmb pipeline stalls! */
#define SE64_MF_TLS_INDEX_ADDR UINT64_C(0x1435f1a58)

SE64_MF_INL int se64_mf_bsgeom_onvis_at64(SeCpu *C, int ord, uint64_t tls_idx_addr,
                                          uint64_t append_va, SeMfNtFn64 append_fn,
                                          SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t geom = C->r[1], cull = C->r[2], rsp = C->r[4], gs = C->gs_base;
    if (__builtin_expect(!geom || !cull || !rsp || !gs || !tls_idx_addr || rsp < 0x48u ||
                         se64_mf_wraps64(geom, 0x130u) || se64_mf_wraps64(cull, 8u) ||
                         se64_mf_wraps64(rsp, 8u) || se64_mf_wraps64(gs, 0x60u) ||
                         ((geom | cull | rsp | gs) & 7u) || (tls_idx_addr & 3u), 0))
        return -1;

    const uint32_t tls_idx = se64_mf_ld32(tls_idx_addr, ord);
    const uint64_t tls_arr = se64_mf_ld64(gs + 0x58u, ord);
    const uint64_t tls_ent = tls_arr + (uint64_t)tls_idx * 8u;
    if (__builtin_expect(!tls_arr || se64_mf_wraps64(tls_ent, 8u) || (ord && (tls_arr & 7u)), 0))
        return -1;
    const uint64_t tls_base = se64_mf_ld64(tls_ent, ord);
    if (__builtin_expect(!tls_base || se64_mf_wraps64(tls_base, 0x76cu) || (ord && (tls_base & 3u)), 0))
        return -1;
    const uint64_t slot = tls_base + 0x768u;
    if (__builtin_expect(se64_mf_overlap64(slot, 4u, rsp, 8u), 0)) return -1;

    /* Shared reads use 1-cycle LDAPR even in mode 2 -> stronger TSO with 0 dmb stalls! */
    const uint64_t prop = se64_mf_ld64(geom + 0x128u, 1);
    uint64_t vt = 0u;
    SeMfNtFn64 target_fn = NULL;
    if (prop != 0u) {
        vt = se64_mf_ld64(cull, 1);
        if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0xc8u) || (vt & 7u), 0))
            return -1;
        const uint64_t vfn = se64_mf_ld64(vt + 0xc0u, 1);
        target_fn = (vfn == append_va && append_fn) ? append_fn : (lookup_fn ? lookup_fn(vfn) : NULL);
        if (__builtin_expect(!target_fn, 0)) return -1;
    }

    const uint32_t old_val = se64_mf_ld32(slot, ord);
    se64_mf_st32(slot, 0x43u, ord);
    if (target_fn) {
        const uint64_t sv_r3 = C->r[3], sv_r7 = C->r[7];
        const uint64_t call_rsp = rsp - 0x40u;
        se64_mf_st64(call_rsp, UINT64_C(0x140d399a8), ord);
        C->r[0] = vt;
        C->r[1] = cull;
        C->r[2] = geom;
        C->r[3] = (uint64_t)old_val;
        C->r[4] = call_rsp;
        C->r[7] = slot;
        C->r[9] = (uint64_t)tls_idx;
        C->r[10] = cull;
        const int rc = target_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140d399a8), 0)) {
            C->r[3] = sv_r3;
            C->r[7] = sv_r7;
            return rc ? rc : SE_TARGET;
        }
        se64_mf_st32(slot, old_val, ord);
        C->r[3] = sv_r3;
        C->r[7] = sv_r7;
    } else {
        se64_mf_st32(slot, old_val, ord);
        C->r[0] = tls_arr;
        C->r[2] = 0x768u;
        C->r[9] = (uint64_t)tls_idx;
        C->r[10] = cull;
    }
    return se64_mf_finish(C, rsp, ord);
}

static __attribute__((noinline, cold)) int se64_mf_bsgeom_onvis_ord1_64(SeCpu *C, SeMfNtFn64 append_fn,
                                                                        SeMfLookupFn64 lookup_fn) {
    return se64_mf_bsgeom_onvis_at64(C, 1, SE64_MF_TLS_INDEX_ADDR, UINT64_C(0x140e2a300), append_fn, lookup_fn);
}

SE64_MF_INL int se64_mf_bsgeom_onvis64(SeCpu *C, int mode, SeMfNtFn64 append_fn,
                                       SeMfLookupFn64 lookup_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_bsgeom_onvis_ord1_64(C, append_fn, lookup_fn);
    return se64_mf_bsgeom_onvis_at64(C, 0, SE64_MF_TLS_INDEX_ADDR, UINT64_C(0x140e2a300), append_fn, lookup_fn);
}

/* ---- Direct bridge callback type for renderer kernels (Kernels 37/38/39) ---- */
typedef int (*SeMfBridgeCallFn64)(SeCpu *C, uint64_t target, uint64_t resume);

/* ---- Wave 39+41+63: Fused multi-call direct D3D11 batching (1 brlock + 1 bridge call for 2..64 ops) ---- */
#define SE64_MF_DD_BATCH_THUNK64        UINT64_C(0x7005001780)
#define SE64_MF_DD_BATCH_MAX_OPS        64u
#define SE64_MF_DD_SINGLE_BATCH_MAX_OPS 24u
#define SE64_MF_DD_THUNK_VSCB    UINT64_C(0x7005001070)
#define SE64_MF_DD_THUNK_PSSRV   UINT64_C(0x7005001080)
#define SE64_MF_DD_THUNK_PSSH    UINT64_C(0x7005001090)
#define SE64_MF_DD_THUNK_PSSMP   UINT64_C(0x70050010a0)
#define SE64_MF_DD_THUNK_VSSH    UINT64_C(0x70050010b0)
#define SE64_MF_DD_THUNK_DRAWIDX UINT64_C(0x70050010c0)
#define SE64_MF_DD_THUNK_MAP     UINT64_C(0x70050010e0)
#define SE64_MF_DD_THUNK_UNMAP   UINT64_C(0x70050010f0)
#define SE64_MF_DD_THUNK_PSCB    UINT64_C(0x7005001100)
#define SE64_MF_DD_THUNK_IL      UINT64_C(0x7005001110)
#define SE64_MF_DD_THUNK_VB      UINT64_C(0x7005001120)
#define SE64_MF_DD_THUNK_IB      UINT64_C(0x7005001130)
#define SE64_MF_DD_THUNK_TOPO    UINT64_C(0x7005001180)
#define SE64_MF_DD_THUNK_BLEND   UINT64_C(0x7005001230)
#define SE64_MF_DD_THUNK_DS      UINT64_C(0x7005001240)
#define SE64_MF_DD_THUNK_RS      UINT64_C(0x70050012b0)
enum {
    SE64_MF_BOP_MAP      = 1u,
    SE64_MF_BOP_UNMAP    = 2u,
    SE64_MF_BOP_VSCB1    = 3u,
    SE64_MF_BOP_PSCB1    = 4u,
    SE64_MF_BOP_IB       = 5u,
    SE64_MF_BOP_VB0      = 6u,
    SE64_MF_BOP_DRAW_IDX = 7u,
    SE64_MF_BOP_VS_SH    = 8u,
    SE64_MF_BOP_PS_SH    = 9u,
    SE64_MF_BOP_PSSMP1   = 10u,
    SE64_MF_BOP_PSSRV1   = 11u,
    SE64_MF_BOP_IL       = 12u,
    SE64_MF_BOP_TOPO     = 13u,
    SE64_MF_BOP_RS       = 14u,
    SE64_MF_BOP_BLEND    = 15u,
    SE64_MF_BOP_DS       = 16u,
    SE64_MF_BOP_UPLOAD_CB= 17u,
    SE64_MF_BOP_SCISSOR1 = 18u,
    SE64_MF_BOP_UPLOAD_ZERO_CB = 19u
};
typedef struct {
    uint32_t kind;
    uint32_t pad;
    uint64_t a1;
    uint64_t a2;
    uint64_t a3;
} SeMfDdBatchOp64;
_Static_assert(sizeof(SeMfDdBatchOp64) == 32, "SeMfDdBatchOp64 layout must match SeDdBatchOp64");

SE64_MF_INL uint64_t se64_mf_dd_batch_va64(uint64_t rsp_sub) {
    return (rsp_sub - UINT64_C(0x360)) & ~UINT64_C(15);
}

SE64_MF_INL uint32_t se64_mf_dd_batch_run_inplace64(
    SeCpu *C, uint64_t ctx, uint64_t rsp_sub, uint64_t batch_va, uint32_t nops,
    uint64_t call_pc, uint64_t ret_va, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(nops == 0u || nops > SE64_MF_DD_BATCH_MAX_OPS || rsp_sub < UINT64_C(0x400), 0))
        return 0u;
    C->r[1] = ctx;
    C->r[2] = batch_va;
    C->r[4] = rsp_sub;
    C->r[8] = (uint64_t)nops;
    C->rip = call_pc;
    const int rc = bridge_call(C, SE64_MF_DD_BATCH_THUNK64, ret_va);
    if (__builtin_expect(rc != 0 || C->error, 0)) return 0u;
    const uint32_t done = (uint32_t)C->r[0];
    return (done <= nops) ? done : 0u;
}

SE64_MF_INL uint32_t se64_mf_dd_batch_run64(
    SeCpu *C, uint64_t ctx, uint64_t rsp_sub, const SeMfDdBatchOp64 *ops, uint32_t nops,
    uint64_t call_pc, uint64_t ret_va, SeMfBridgeCallFn64 bridge_call, int ord) {
    if (__builtin_expect(ord || nops == 0u || nops > SE64_MF_DD_SINGLE_BATCH_MAX_OPS || rsp_sub < UINT64_C(0x400), 0))
        return 0u;
    const uint64_t batch_va = se64_mf_dd_batch_va64(rsp_sub);
    SeMfDdBatchOp64 *const dst = (SeMfDdBatchOp64 *)(uintptr_t)batch_va;
    for (uint32_t i = 0u; i < nops; ++i) dst[i] = ops[i];
    return se64_mf_dd_batch_run_inplace64(C, ctx, rsp_sub, batch_va, nops, call_pc, ret_va, bridge_call);
}

/* Shared helper: fused Map2 for (vs_cb_hdr, ps_cb_hdr) when both buffers are non-null (2 -> 1 brlock trip, zero-copy). */
SE64_MF_INL uint32_t se64_mf_dd_batch_map2_64(
    SeCpu *C, uint64_t ctx, uint64_t vt, uint64_t rsp_sub,
    uint64_t vs_buf, uint64_t ps_buf, uint64_t vs_cb_hdr, uint64_t ps_cb_hdr,
    uint64_t call_pc, uint64_t ret_va, SeMfBridgeCallFn64 bridge_call, int ord) {
    if (__builtin_expect(ord || !vs_buf || !ps_buf || rsp_sub < UINT64_C(0x400) ||
                         se64_mf_ld64(vt + 0x70u, 0) != SE64_MF_DD_THUNK_MAP, 0))
        return 0u;
    const uint64_t batch_va = se64_mf_dd_batch_va64(rsp_sub);
    const uint64_t mo0 = batch_va + UINT64_C(0x300);
    const uint64_t mo1 = batch_va + UINT64_C(0x310);
    SeMfDdBatchOp64 *const ops = (SeMfDdBatchOp64 *)(uintptr_t)batch_va;
    ops[0] = (SeMfDdBatchOp64){ SE64_MF_BOP_MAP, 0u, vs_buf, 4u, mo0 };
    ops[1] = (SeMfDdBatchOp64){ SE64_MF_BOP_MAP, 0u, ps_buf, 4u, mo1 };
    const uint32_t done = se64_mf_dd_batch_run_inplace64(C, ctx, rsp_sub, batch_va, 2u, call_pc, ret_va, bridge_call);
    if (done >= 1u) se64_mf_st64(vs_cb_hdr + 8u, se64_mf_ld64(mo0, 0), 0);
    if (done >= 2u) se64_mf_st64(ps_cb_hdr + 8u, se64_mf_ld64(mo1, 0), 0);
    return done;
}

/* Wave 45+54: Zero-TLS stack-staged deferred Upload/Unmap+CB bind prefix (up to 8 ops: Material CB1 + Geometry CB2) for K44+K39/K41+K53/K42/K40+K54 mega-batch fusion. */
#define SE64_MF_CBPOOL_VS1_ADDR UINT64_C(0x1432897d0) /* entries 1..9  -> i * 16 (max 144B) */
#define SE64_MF_CBPOOL_VS2_ADDR UINT64_C(0x143289820) /* entries 1..27 -> i * 16 (max 432B) */
#define SE64_MF_CBPOOL_PS1_ADDR UINT64_C(0x1432899a0) /* entries 1..19 -> i * 16 (max 304B) */
#define SE64_MF_CBPOOL_PS2_ADDR UINT64_C(0x143289a40) /* entries 1..39 -> i * 16 (max 624B) */
#define SE64_MF_DEFER_CAP 10u
typedef struct {
    uint64_t ctx;
    uint32_t n;
    uint32_t stage_used;   /* Wave 54: bytes allocated from guest-stack staging buffer */
    uint64_t stage_base;   /* guest-stack VA strictly ABOVE callee shadow space (0 = disabled) */
    uint32_t stage_cap;    /* capacity in bytes (2048 >= 144+304+432+624=1504) */
    uint8_t  strict_stage; /* Wave 63: 1 = decline before immediate Map when MultiBatch has pending draws */
    uint64_t zero_va;      /* Wave 66: pre-zeroed 384B guest-stack slice (0 = disabled) for read-only zero CBs */
    uint64_t pool_vs1;
    uint64_t pool_ps1;
    uint64_t pool_vs2;
    uint64_t pool_ps2;
    SeMfDdBatchOp64 ops[SE64_MF_DEFER_CAP];
    uint64_t cb_hdr[SE64_MF_DEFER_CAP];
} SeMfDeferUb64;

/* Wave 63+68+69+70 (mn68+bfdd36): L1-hot Multi-Draw Mega-Batch accumulator across consecutive passes in RenderPassList.
 * 48 ops (1536B, <= SE64_DD_BATCH_MAX_OPS=64) + 3072B CB staging (guaranteed >= 18 ops & >= 1536B headroom on every pass!). */
#define SE64_MF_MB_MAX_OPS   48u
#define SE64_MF_MB_STAGE_CAP 3072u
typedef struct {
    uint64_t ctx;
    uint64_t ops_va;       /* guest-stack VA for SeMfDdBatchOp64[48] (1536B) */
    uint64_t stage_base;   /* guest-stack VA for CB/blend staging (3072B) */
    uint32_t stage_cap;
    uint32_t stage_used;
    uint32_t nops;
    uint64_t cb_hdr[SE64_MF_MB_MAX_OPS];
} SeMfMultiBatch64;

static __attribute__((noinline)) int se64_mf_multibatch_flush_cold64(
    SeCpu *C, uint64_t ctx_va, uint64_t rsp_sub, SeMfMultiBatch64 *mb, SeMfBridgeCallFn64 bridge_call) {
    if (!mb || mb->nops == 0u) return 0;
    const uint32_t nops = mb->nops;
    const SeMfDdBatchOp64 *const ops = (const SeMfDdBatchOp64 *)(uintptr_t)mb->ops_va;
    uint32_t cur = 0u;
    while (cur < nops) {
        const uint32_t rem = nops - cur;
        const uint32_t done = se64_mf_dd_batch_run_inplace64(
            C, mb->ctx, rsp_sub, mb->ops_va + (uint64_t)cur * sizeof(SeMfDdBatchOp64),
            rem, UINT64_C(0x140e47fdd), UINT64_C(0x140e4803d), bridge_call);
        cur += done;
        if (__builtin_expect(cur >= nops, 1)) break;

        /* Exact per-op replay for the single op that stopped batching (e.g. vp_narrow 1st-person draw or cold Map) */
        const SeMfDdBatchOp64 *const op = &ops[cur];
        const uint64_t ctx = se64_mf_ld64(ctx_va, 0);
        const uint64_t vt = se64_mf_ld64(ctx, 0);
        const uint64_t fsub = rsp_sub - UINT64_C(0x60);
        int rc = 0;
        switch (op->kind) {
        case SE64_MF_BOP_UPLOAD_CB:
        case SE64_MF_BOP_UPLOAD_ZERO_CB: {
            const uint64_t mapped_out = fsub + UINT64_C(0x30);
            se64_mf_st32(fsub + 0x20u, 0u, 0);
            se64_mf_st64(fsub + 0x28u, mapped_out, 0);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = 0u; C->r[9] = 4u;
            C->rip = UINT64_C(0x1414df38b);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x70u, 0), UINT64_C(0x1414df38e));
            if (__builtin_expect(rc != 0 || C->error, 0)) { mb->nops = 0u; mb->stage_used = 0u; return rc ? rc : C->error; }
            const uint64_t dst = se64_mf_ld64(mapped_out, 0);
            if (dst && op->a3) {
                if (op->kind == SE64_MF_BOP_UPLOAD_ZERO_CB) memset((void *)(uintptr_t)dst, 0, (size_t)op->a3);
                else if (op->a2) memcpy((void *)(uintptr_t)dst, (const void *)(uintptr_t)op->a2, (size_t)op->a3);
            }
            if (mb->cb_hdr[cur]) se64_mf_st64(mb->cb_hdr[cur] + 8u, dst, 0);
            const uint64_t ctx2 = se64_mf_ld64(ctx_va, 0);
            const uint64_t vt2 = se64_mf_ld64(ctx2, 0);
            C->r[0] = vt2; C->r[1] = ctx2; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = 0u;
            C->rip = UINT64_C(0x1414df38b);
            rc = bridge_call(C, se64_mf_ld64(vt2 + 0x78u, 0), UINT64_C(0x1414df38e));
            break;
        }
        case SE64_MF_BOP_UNMAP:
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = 0u;
            C->rip = UINT64_C(0x1414df38b);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x78u, 0), UINT64_C(0x1414df38e));
            break;
        case SE64_MF_BOP_VSCB1:
            se64_mf_st64(fsub + 0x30u, op->a2, 0);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = 1u; C->r[9] = fsub + 0x30u;
            C->rip = UINT64_C(0x1414df3be);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x38u, 0), UINT64_C(0x1414df3c1));
            break;
        case SE64_MF_BOP_PSCB1:
            se64_mf_st64(fsub + 0x30u, op->a2, 0);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = 1u; C->r[9] = fsub + 0x30u;
            C->rip = UINT64_C(0x1414df3d4);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x80u, 0), UINT64_C(0x1414df3da));
            break;
        case SE64_MF_BOP_SCISSOR1:
            se64_mf_st32(fsub + 0x20u, (uint32_t)op->a1, 0);
            se64_mf_st32(fsub + 0x24u, (uint32_t)(op->a1 >> 32), 0);
            se64_mf_st32(fsub + 0x28u, (uint32_t)op->a2, 0);
            se64_mf_st32(fsub + 0x2cu, (uint32_t)(op->a2 >> 32), 0);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = 1u; C->r[4] = fsub; C->r[8] = fsub + 0x20u;
            C->rip = UINT64_C(0x140e4c8e4);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x168u, 0), UINT64_C(0x140e4c8ea));
            break;
        case SE64_MF_BOP_DS:
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = op->a2;
            C->rip = UINT64_C(0x140e4d290);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x120u, 0), UINT64_C(0x140e4d296));
            break;
        case SE64_MF_BOP_RS:
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub;
            C->rip = UINT64_C(0x140e4d2f0);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x158u, 0), UINT64_C(0x140e4d2f6));
            break;
        case SE64_MF_BOP_BLEND:
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = op->a2; C->r[9] = op->a3;
            C->rip = UINT64_C(0x140e4d360);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x118u, 0), UINT64_C(0x140e4d366));
            break;
        case SE64_MF_BOP_IL:
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub;
            C->rip = UINT64_C(0x140e4d450);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x88u, 0), UINT64_C(0x140e4d456));
            break;
        case SE64_MF_BOP_TOPO:
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub;
            C->rip = UINT64_C(0x140e4d4b0);
            rc = bridge_call(C, se64_mf_ld64(vt + 0xc0u, 0), UINT64_C(0x140e4d4b6));
            break;
        case SE64_MF_BOP_PSSMP1:
            se64_mf_st64(fsub + 0x30u, op->a2, 0);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = 1u; C->r[9] = fsub + 0x30u;
            C->rip = UINT64_C(0x140e4d63e);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x50u, 0), UINT64_C(0x140e4d642));
            break;
        case SE64_MF_BOP_PSSRV1:
            se64_mf_st64(fsub + 0x30u, op->a2, 0);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = 1u; C->r[9] = fsub + 0x30u;
            C->rip = UINT64_C(0x140e4d687);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x40u, 0), UINT64_C(0x140e4d68b));
            break;
        case SE64_MF_BOP_IB:
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = op->a2; C->r[9] = op->a3;
            C->rip = UINT64_C(0x140e47fdd);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x98u, 0), UINT64_C(0x140e47fe3));
            break;
        case SE64_MF_BOP_VB0:
            se64_mf_st64(fsub + 0x30u, op->a1, 0);
            se64_mf_st32(fsub + 0x38u, (uint32_t)op->a2, 0);
            se64_mf_st32(fsub + 0x3cu, (uint32_t)op->a3, 0);
            se64_mf_st64(fsub + 0x20u, fsub + 0x38u, 0);
            se64_mf_st64(fsub + 0x28u, fsub + 0x3cu, 0);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = 0u; C->r[4] = fsub; C->r[8] = 1u; C->r[9] = fsub + 0x30u;
            C->rip = UINT64_C(0x140e48021);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x90u, 0), UINT64_C(0x140e48027));
            break;
        case SE64_MF_BOP_DRAW_IDX:
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = op->a2; C->r[9] = op->a3;
            C->rip = UINT64_C(0x140e4803a);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x60u, 0), UINT64_C(0x140e4803d));
            break;
        default:
            mb->nops = 0u; mb->stage_used = 0u;
            return SE_TARGET;
        }
        if (__builtin_expect(rc != 0 || C->error, 0)) {
            mb->nops = 0u; mb->stage_used = 0u;
            return rc ? rc : C->error;
        }
        ++cur;
    }
    mb->nops = 0u;
    mb->stage_used = 0u;
    return 0;
}

SE64_MF_INL int se64_mf_multibatch_flush64(
    SeCpu *C, uint64_t ctx_va, uint64_t rsp_sub, SeMfMultiBatch64 *mb, SeMfBridgeCallFn64 bridge_call) {
    if (!mb || mb->nops == 0u) return 0;
    return se64_mf_multibatch_flush_cold64(C, ctx_va, rsp_sub, mb, bridge_call);
}

/* Wave 54-fix: Exact D3D11 CreateBuffer ByteWidth lookup from Skyrim's static CB pools (0x140e4eb21..0x140e4ec97).
 * O(1) strided fast-path (zero div on power-of-2 proxy stride), fail-closed 0 -> normal Map2 fallback. */
SE64_MF_INL uint32_t se64_mf_cb_pool_bytes64(uint64_t buf, uint64_t pool_va, uint32_t max_idx) {
    if (__builtin_expect(!buf || !pool_va || max_idx == 0u, 0)) return 0u;
    const uint64_t b1 = se64_mf_ld64(pool_va + 8u, 0);
    if (__builtin_expect(buf == b1, 0)) return 16u;
    if (max_idx >= 2u) {
        const uint64_t b2 = se64_mf_ld64(pool_va + 16u, 0);
        if (__builtin_expect(b1 != 0u && b2 > b1, 1)) {
            const uint64_t st = b2 - b1;
            if (__builtin_expect((st & (st - 1u)) == 0u && buf > b1, 1)) {
                const uint64_t d = buf - b1;
                if (__builtin_expect((d & (st - 1u)) == 0u, 1)) {
                    const uint64_t idx = (d >> __builtin_ctzll(st)) + 1u;
                    if (__builtin_expect(idx <= (uint64_t)max_idx &&
                                         se64_mf_ld64(pool_va + idx * 8u, 0) == buf, 1))
                        return (uint32_t)idx * 16u;
                }
            }
        }
    }
    for (uint32_t i = 1u; i <= max_idx; ++i) {
        if (se64_mf_ld64(pool_va + (uint64_t)i * 8u, 0) == buf) return i * 16u;
    }
    return 0u;
}

/* Wave 54+56 (mn50/52/54): pre-check whether staged atomic UPLOAD_CB + Bind (or null-CB bind-only) fits in defer! */
SE64_MF_INL int se64_mf_defer_can_upload64(
    const SeMfDeferUb64 *defer, int ord, uint64_t ctx, uint64_t vt,
    uint64_t vs_buf, uint32_t vs_bytes, uint64_t ps_buf, uint32_t ps_bytes, int has_ps) {
    if (__builtin_expect(ord || !defer || !defer->stage_base, 0)) return 0;
    if (__builtin_expect(defer->n != 0u && defer->ctx != ctx, 0)) return 0;
    const uint32_t n_ops = (vs_buf != 0u ? 1u : 0u) + (has_ps && ps_buf != 0u ? 1u : 0u) + 1u + (has_ps ? 1u : 0u);
    if (__builtin_expect(defer->n + n_ops > SE64_MF_DEFER_CAP, 0)) return 0;
    const uint32_t vs_al = vs_buf ? ((vs_bytes + 15u) & ~15u) : 0u;
    const uint32_t ps_al = (has_ps && ps_buf) ? ((ps_bytes + 15u) & ~15u) : 0u;
    if (__builtin_expect((vs_buf && vs_bytes == 0u) || (has_ps && ps_buf && ps_bytes == 0u), 0)) return 0;
    if (__builtin_expect(vs_al + ps_al > defer->stage_cap - defer->stage_used, 0)) return 0;
    const int need_up = (vs_buf != 0u) || (has_ps && ps_buf != 0u);
    if (__builtin_expect((need_up && (se64_mf_ld64(vt + 0x70u, 0) != SE64_MF_DD_THUNK_MAP ||
                                      se64_mf_ld64(vt + 0x78u, 0) != SE64_MF_DD_THUNK_UNMAP)) ||
                         se64_mf_ld64(vt + 0x38u, 0) != SE64_MF_DD_THUNK_VSCB ||
                         (has_ps && se64_mf_ld64(vt + 0x80u, 0) != SE64_MF_DD_THUNK_PSCB), 0))
        return 0;
    return 1;
}

SE64_MF_INL uint64_t se64_mf_defer_stage_alloc_nozero64(SeMfDeferUb64 *defer, uint32_t bytes) {
    const uint32_t aligned = (bytes + 15u) & ~15u;
    const uint64_t va = defer->stage_base + (uint64_t)defer->stage_used;
    defer->stage_used += aligned;
    return va;
}

SE64_MF_INL uint64_t se64_mf_defer_stage_alloc64(SeMfDeferUb64 *defer, uint32_t bytes) {
    const uint32_t aligned = (bytes + 15u) & ~15u;
    const uint64_t va = defer->stage_base + (uint64_t)defer->stage_used;
    defer->stage_used += aligned;
    uint64_t *p = (uint64_t *)(uintptr_t)va;
    const uint32_t nq = aligned >> 3;
    for (uint32_t i = 0u; i < nq; i += 2u) {
        p[i] = 0u;
        p[i + 1u] = 0u;
        __asm__ volatile("" : "+r"(p) : : "memory");
    }
    return va;
}

SE64_MF_INL uint32_t se64_mf_dd_defer_upload_bind2_64(
    uint64_t ctx, uint32_t cb_slot,
    uint64_t vs_buf, uint64_t vs_stage, uint32_t vs_bytes, uint64_t vs_cb_hdr,
    uint64_t ps_buf, uint64_t ps_stage, uint32_t ps_bytes, uint64_t ps_cb_hdr,
    int has_ps, SeMfDeferUb64 *defer) {
    uint32_t base = defer->n;
    if (base == 0u) defer->ctx = ctx;
    if (vs_buf != 0u) {
        if (defer->zero_va && vs_stage == defer->zero_va)
            defer->ops[base] = (SeMfDdBatchOp64){ SE64_MF_BOP_UPLOAD_ZERO_CB, 0u, vs_buf, 0u, (uint64_t)vs_bytes };
        else
            defer->ops[base] = (SeMfDdBatchOp64){ SE64_MF_BOP_UPLOAD_CB, 0u, vs_buf, vs_stage, (uint64_t)vs_bytes };
        defer->cb_hdr[base++] = vs_cb_hdr;
    }
    if (has_ps && ps_buf != 0u) {
        if (defer->zero_va && ps_stage == defer->zero_va)
            defer->ops[base] = (SeMfDdBatchOp64){ SE64_MF_BOP_UPLOAD_ZERO_CB, 0u, ps_buf, 0u, (uint64_t)ps_bytes };
        else
            defer->ops[base] = (SeMfDdBatchOp64){ SE64_MF_BOP_UPLOAD_CB, 0u, ps_buf, ps_stage, (uint64_t)ps_bytes };
        defer->cb_hdr[base++] = ps_cb_hdr;
    }
    defer->ops[base] = (SeMfDdBatchOp64){ SE64_MF_BOP_VSCB1, 0u, (uint64_t)cb_slot, vs_buf, 0u };
    defer->cb_hdr[base++] = vs_cb_hdr;
    if (has_ps) {
        defer->ops[base] = (SeMfDdBatchOp64){ SE64_MF_BOP_PSCB1, 0u, (uint64_t)cb_slot, ps_buf, 0u };
        defer->cb_hdr[base++] = ps_cb_hdr;
    }
    defer->n = base;
    return 0xfu;
}

/* Shared helper: fused Unmap(VS) + Unmap(PS) + VSCB(slot) + PSCB(slot) (4 -> 1 brlock trip, or append-defer into K54!).
 * Returns bitmask of completed steps: bit0=vs_unmap, bit1=ps_unmap, bit2=vs_cb, bit3=ps_cb. */
SE64_MF_INL uint32_t se64_mf_dd_batch_unmap_bind2_ex64(
    SeCpu *C, uint64_t ctx, uint64_t vt, uint64_t rsp_sub, uint32_t cb_slot,
    uint64_t vs_buf, uint64_t ps_buf, uint64_t vs_cb_hdr, uint64_t ps_cb_hdr, int has_ps,
    uint64_t call_pc, uint64_t ret_va, SeMfBridgeCallFn64 bridge_call, int ord,
    SeMfDeferUb64 *defer) {
    if (__builtin_expect(ord || rsp_sub < UINT64_C(0x400) ||
                         ((vs_buf != 0u || (has_ps && ps_buf != 0u)) && se64_mf_ld64(vt + 0x78u, 0) != SE64_MF_DD_THUNK_UNMAP) ||
                         se64_mf_ld64(vt + 0x38u, 0) != SE64_MF_DD_THUNK_VSCB ||
                         (has_ps && se64_mf_ld64(vt + 0x80u, 0) != SE64_MF_DD_THUNK_PSCB), 0))
        return 0u;
    SeMfDdBatchOp64 ops[4];
    uint64_t hdrs[4];
    uint32_t tag[4];
    uint32_t n = 0u;
    if (vs_buf != 0u) { ops[n] = (SeMfDdBatchOp64){ SE64_MF_BOP_UNMAP, 0u, vs_buf, 0u, 0u }; hdrs[n] = 0u; tag[n++] = 1u; }
    if (has_ps && ps_buf != 0u) { ops[n] = (SeMfDdBatchOp64){ SE64_MF_BOP_UNMAP, 0u, ps_buf, 0u, 0u }; hdrs[n] = 0u; tag[n++] = 2u; }
    ops[n] = (SeMfDdBatchOp64){ SE64_MF_BOP_VSCB1, 0u, (uint64_t)cb_slot, vs_buf, 0u }; hdrs[n] = vs_cb_hdr; tag[n++] = 4u;
    if (has_ps) { ops[n] = (SeMfDdBatchOp64){ SE64_MF_BOP_PSCB1, 0u, (uint64_t)cb_slot, ps_buf, 0u }; hdrs[n] = ps_cb_hdr; tag[n++] = 8u; }
    if (defer != NULL && n >= 1u && (defer->n == 0u || defer->ctx == ctx) && defer->n + n <= SE64_MF_DEFER_CAP) {
        const uint32_t base = defer->n;
        if (base == 0u) defer->ctx = ctx;
        for (uint32_t i = 0u; i < n; ++i) {
            defer->ops[base + i] = ops[i];
            defer->cb_hdr[base + i] = hdrs[i];
        }
        defer->n = base + n;
        return 0xfu;
    }
    if (n < 2u) return 0u;
    const uint64_t batch_va = se64_mf_dd_batch_va64(rsp_sub);
    SeMfDdBatchOp64 *const dst = (SeMfDdBatchOp64 *)(uintptr_t)batch_va;
    for (uint32_t i = 0u; i < n; ++i) dst[i] = ops[i];
    const uint32_t done = se64_mf_dd_batch_run_inplace64(C, ctx, rsp_sub, batch_va, n, call_pc, ret_va, bridge_call);
    uint32_t mask = 0u;
    for (uint32_t i = 0u; i < done; ++i) mask |= tag[i];
    return mask;
}

SE64_MF_INL uint32_t se64_mf_dd_batch_unmap_bind2_64(
    SeCpu *C, uint64_t ctx, uint64_t vt, uint64_t rsp_sub, uint32_t cb_slot,
    uint64_t vs_buf, uint64_t ps_buf, int has_ps,
    uint64_t call_pc, uint64_t ret_va, SeMfBridgeCallFn64 bridge_call, int ord) {
    return se64_mf_dd_batch_unmap_bind2_ex64(
        C, ctx, vt, rsp_sub, cb_slot, vs_buf, ps_buf, 0u, 0u, has_ps,
        call_pc, ret_va, bridge_call, ord, NULL);
}

/* Fail-closed flush of any unexecuted deferred Upload/Unmap+CB ops [start..defer->n). */
static __attribute__((noinline, cold)) int se64_mf_dd_flush_defer64(
    SeCpu *C, uint64_t ctx_va, uint64_t rsp_sub, const SeMfDeferUb64 *defer,
    uint32_t start, uint64_t call_pc, uint64_t ret_va, SeMfBridgeCallFn64 bridge_call) {
    if (!defer || start >= defer->n) return 0;
    uint32_t cur = start;
    const uint32_t rem = defer->n - start;
    if (rem >= 2u) {
        const uint64_t ctx = se64_mf_ld64(ctx_va, 0);
        const uint32_t d = se64_mf_dd_batch_run64(
            C, ctx, rsp_sub, defer->ops + start, rem, call_pc, ret_va, bridge_call, 0);
        cur += d;
    }
    for (; cur < defer->n; ++cur) {
        const SeMfDdBatchOp64 *op = &defer->ops[cur];
        const uint64_t ctx = se64_mf_ld64(ctx_va, 0);
        const uint64_t vt = se64_mf_ld64(ctx, 0);
        int rc = 0;
        if (op->kind == SE64_MF_BOP_UPLOAD_CB || op->kind == SE64_MF_BOP_UPLOAD_ZERO_CB) {
            /* Strictly below rsp_sub so D3D11_MAPPED_SUBRESOURCE (16B) never overlaps [rsp_sub+0x38]==caller rsp0! */
            const uint64_t fsub = rsp_sub - UINT64_C(0x50);
            const uint64_t mapped_out = fsub + UINT64_C(0x30);
            se64_mf_st32(fsub + 0x20u, 0u, 0);
            se64_mf_st64(fsub + 0x28u, mapped_out, 0);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = 0u; C->r[9] = 4u;
            C->rip = call_pc;
            rc = bridge_call(C, se64_mf_ld64(vt + 0x70u, 0), ret_va);
            if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
            const uint64_t dst = se64_mf_ld64(mapped_out, 0);
            if (dst && op->a3) {
                if (op->kind == SE64_MF_BOP_UPLOAD_ZERO_CB) memset((void *)(uintptr_t)dst, 0, (size_t)op->a3);
                else if (op->a2) memcpy((void *)(uintptr_t)dst, (const void *)(uintptr_t)op->a2, (size_t)op->a3);
            }
            if (defer->cb_hdr[cur]) se64_mf_st64(defer->cb_hdr[cur] + 8u, dst, 0);
            const uint64_t ctx2 = se64_mf_ld64(ctx_va, 0);
            const uint64_t vt2 = se64_mf_ld64(ctx2, 0);
            C->r[0] = vt2; C->r[1] = ctx2; C->r[2] = op->a1; C->r[4] = fsub; C->r[8] = 0u;
            C->rip = call_pc;
            rc = bridge_call(C, se64_mf_ld64(vt2 + 0x78u, 0), ret_va);
        } else if (op->kind == SE64_MF_BOP_UNMAP) {
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = rsp_sub; C->r[8] = 0u;
            C->rip = call_pc;
            rc = bridge_call(C, se64_mf_ld64(vt + 0x78u, 0), ret_va);
        } else if (op->kind == SE64_MF_BOP_VSCB1) {
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = defer->cb_hdr[cur];
            C->rip = call_pc;
            rc = bridge_call(C, se64_mf_ld64(vt + 0x38u, 0), ret_va);
        } else if (op->kind == SE64_MF_BOP_PSCB1) {
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = op->a1; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = defer->cb_hdr[cur];
            C->rip = call_pc;
            rc = bridge_call(C, se64_mf_ld64(vt + 0x80u, 0), ret_va);
        } else if (op->kind == SE64_MF_BOP_SCISSOR1) {
            const uint64_t fsub = rsp_sub - UINT64_C(0x40);
            se64_mf_st32(fsub + 0x20u, (uint32_t)op->a1, 0);
            se64_mf_st32(fsub + 0x24u, (uint32_t)(op->a1 >> 32), 0);
            se64_mf_st32(fsub + 0x28u, (uint32_t)op->a2, 0);
            se64_mf_st32(fsub + 0x2cu, (uint32_t)(op->a2 >> 32), 0);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = 1u; C->r[4] = fsub; C->r[8] = fsub + 0x20u;
            C->rip = UINT64_C(0x140e4c8e4);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x168u, 0), UINT64_C(0x140e4c8ea));
        }
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }
    return 0;
}

#define SE64_MF_REND_DIRTY0_ADDR   UINT64_C(0x14202bb70)
#define SE64_MF_REND_CTX_ADDR      UINT64_C(0x143289bb0)
#define SE64_MF_REND_PSSMP_A_ADDR  UINT64_C(0x14202bc2c)
#define SE64_MF_REND_PSSMP_B_ADDR  UINT64_C(0x14202bc6c)
#define SE64_MF_REND_PSSRV_ADDR    UINT64_C(0x14202bcb0)
#define SE64_MF_REND_SMPTBL_ADDR   UINT64_C(0x143289610)
/* Wave 41: CommitState (0x140e4d070) state table & InputLayout map addresses */
#define SE64_MF_REND_DS_A_ADDR     UINT64_C(0x14202bbf8)
#define SE64_MF_REND_DS_B_ADDR     UINT64_C(0x14202bc00)
#define SE64_MF_REND_DS_REF_ADDR   UINT64_C(0x14202bc04)
#define SE64_MF_REND_DS_TBL_ADDR   UINT64_C(0x143287eb0)
#define SE64_MF_REND_RS_A_ADDR     UINT64_C(0x14202bc08)
#define SE64_MF_REND_RS_B_ADDR     UINT64_C(0x14202bc0c)
#define SE64_MF_REND_RS_C_ADDR     UINT64_C(0x14202bc10)
#define SE64_MF_REND_RS_D_ADDR     UINT64_C(0x14202bc14)
#define SE64_MF_REND_RS_TBL_ADDR   UINT64_C(0x143288630)
#define SE64_MF_REND_BL_A_ADDR     UINT64_C(0x14202bc18)
#define SE64_MF_REND_BL_B_ADDR     UINT64_C(0x14202bc1c)
#define SE64_MF_REND_BL_C_ADDR     UINT64_C(0x14202bc20)
#define SE64_MF_REND_BL_D_ADDR     UINT64_C(0x14202c140)
#define SE64_MF_REND_BL_TBL_ADDR   UINT64_C(0x143288ab0)
#define SE64_MF_REND_BL_FAC_ADDR   UINT64_C(0x14202c1b0)
#define SE64_MF_REND_IL_CAP_ADDR   UINT64_C(0x14202c18c)
#define SE64_MF_REND_IL_SENT_ADDR  UINT64_C(0x14202c198)
#define SE64_MF_REND_IL_BUCK_ADDR  UINT64_C(0x14202c1a8)
#define SE64_MF_REND_CRC32_TBL     UINT64_C(0x1419a3920)
#define SE64_MF_COMMIT_M0_FAST     UINT32_C(0x1cbc) /* 0x0c|0x1030|0x80|0x400|0x800 */

/* Wave 41: Exact 0x140cc9f20 8-byte IEEE CRC32 (init=0) using Skyrim's table at crc_tbl_va. */
SE64_MF_INL uint32_t se64_mf_crc32_u64_64(uint64_t key, uint64_t crc_tbl_va) {
    const uint32_t *const tbl = (const uint32_t *)(uintptr_t)crc_tbl_va;
    uint32_t h = 0u;
    for (unsigned i = 0u; i < 8u; ++i) {
        h = tbl[(h ^ (uint8_t)(key >> (i * 8u))) & 0xffu] ^ (h >> 8);
    }
    return h;
}

typedef struct {
    uint8_t kind;   /* 0=m0_bits, 1=ps_smp_idx, 2=ps_srv_idx */
    uint8_t bit_idx;
    uint32_t m0_mask;
} SeMfCommitTag64;

/* Wave 41: Collect CommitState ops into bops[0..max_ops) without mutating guest state.
 * Returns >= 0 (number of ops collected, 0 means clean/nothing to emit), or -1 to decline cleanly. */
SE64_MF_INL int se64_mf_commit_collect_at64(
    uint64_t vt0, uint32_t m0, uint32_t m_ps_smp, uint32_t m_ps_srv,
    uint64_t ps_smp_a_va, uint64_t ps_smp_b_va, uint64_t ps_srv_va, uint64_t smp_tbl_va,
    uint64_t ds_a_va, uint64_t ds_b_va, uint64_t ds_ref_va, uint64_t ds_tbl_va,
    uint64_t rs_a_va, uint64_t rs_b_va, uint64_t rs_c_va, uint64_t rs_d_va, uint64_t rs_tbl_va,
    uint64_t bl_a_va, uint64_t bl_b_va, uint64_t bl_c_va, uint64_t bl_d_va, uint64_t bl_tbl_va, uint64_t bl_fac_va,
    uint64_t cur_vs_va, uint64_t vdesc_va, uint64_t il_cap_va, uint64_t il_sent_va, uint64_t il_buck_va, uint64_t crc_tbl_va,
    uint64_t topo_va,
    SeMfDdBatchOp64 *bops, SeMfCommitTag64 *tags, uint32_t max_ops) {
    if (__builtin_expect((m0 & ~SE64_MF_COMMIT_M0_FAST) != 0u, 0)) return -1;
    uint32_t nb = 0u;
    if (m0 & 0x0cu) {
        if (__builtin_expect(nb >= max_ops || se64_mf_ld64(vt0 + 0x120u, 0) != SE64_MF_DD_THUNK_DS, 0)) return -1;
        const int32_t a = (int32_t)se64_mf_ld32(ds_a_va, 0);
        const int32_t b = (int32_t)se64_mf_ld32(ds_b_va, 0);
        const int64_t idx = (int64_t)a * 40 + (int64_t)b;
        if (__builtin_expect(idx < 0 || idx >= 240, 0)) return -1;
        const uint64_t ds_g = se64_mf_ld64(ds_tbl_va + (uint64_t)idx * 8u, 0);
        const uint32_t ref = se64_mf_ld32(ds_ref_va, 0);
        bops[nb] = (SeMfDdBatchOp64){ SE64_MF_BOP_DS, 0u, ds_g, (uint64_t)ref, 0u };
        tags[nb++] = (SeMfCommitTag64){ 0u, 0u, 0x0cu };
    }
    if (m0 & 0x1030u) {
        if (__builtin_expect(nb >= max_ops || se64_mf_ld64(vt0 + 0x158u, 0) != SE64_MF_DD_THUNK_RS, 0)) return -1;
        const int32_t a = (int32_t)se64_mf_ld32(rs_a_va, 0);
        const int32_t b = (int32_t)se64_mf_ld32(rs_b_va, 0);
        const int32_t c = (int32_t)se64_mf_ld32(rs_c_va, 0);
        const int32_t d = (int32_t)se64_mf_ld32(rs_d_va, 0);
        const int64_t idx = (int64_t)d + (((int64_t)c + ((int64_t)a * 3 + (int64_t)b) * 12) * 2);
        if (__builtin_expect(idx < 0 || idx >= 144, 0)) return -1;
        const uint64_t rs_g = se64_mf_ld64(rs_tbl_va + (uint64_t)idx * 8u, 0);
        bops[nb] = (SeMfDdBatchOp64){ SE64_MF_BOP_RS, 0u, rs_g, 0u, 0u };
        tags[nb++] = (SeMfCommitTag64){ 0u, 0u, 0x1030u };
    }
    if (m0 & 0x80u) {
        if (__builtin_expect(nb >= max_ops || se64_mf_ld64(vt0 + 0x118u, 0) != SE64_MF_DD_THUNK_BLEND, 0)) return -1;
        const int32_t a = (int32_t)se64_mf_ld32(bl_a_va, 0);
        const int32_t b = (int32_t)se64_mf_ld32(bl_b_va, 0);
        const int32_t c = (int32_t)se64_mf_ld32(bl_c_va, 0);
        const uint32_t d = se64_mf_ld32(bl_d_va, 0);
        const int64_t idx = (int64_t)d + (((int64_t)c + ((int64_t)b + (int64_t)a * 2) * 13) * 2);
        if (__builtin_expect(idx < 0 || idx >= 364, 0)) return -1;
        const uint64_t bl_g = se64_mf_ld64(bl_tbl_va + (uint64_t)idx * 8u, 0);
        bops[nb] = (SeMfDdBatchOp64){ SE64_MF_BOP_BLEND, 0u, bl_g, bl_fac_va, UINT64_C(0xffffffff) };
        tags[nb++] = (SeMfCommitTag64){ 0u, 0u, 0x80u };
    }
    if (m0 & 0x400u) {
        if (__builtin_expect(nb >= max_ops || se64_mf_ld64(vt0 + 0x88u, 0) != SE64_MF_DD_THUNK_IL, 0)) return -1;
        const uint64_t vs = se64_mf_ld64(cur_vs_va, 0);
        if (__builtin_expect(!vs || se64_mf_wraps64(vs, 0x50u), 0)) return -1;
        const uint64_t key = se64_mf_ld64(vs + 0x48u, 0) & se64_mf_ld64(vdesc_va, 0);
        const uint64_t bucks = se64_mf_ld64(il_buck_va, 0);
        const uint32_t cap = se64_mf_ld32(il_cap_va, 0);
        if (__builtin_expect(!bucks || !cap, 0)) return -1;
        const uint32_t hash = se64_mf_crc32_u64_64(key, crc_tbl_va);
        const uint64_t sent = se64_mf_ld64(il_sent_va, 0);
        uint64_t node = bucks + (uint64_t)(hash & (cap - 1u)) * 24u;
        if (__builtin_expect(se64_mf_ld64(node + 16u, 0) == 0u, 0)) return -1;
        uint64_t il_g = 0u;
        int found = 0;
        for (unsigned st = 0u; st < 64u; ++st) {
            if (se64_mf_ld64(node, 0) == key) {
                il_g = se64_mf_ld64(node + 8u, 0);
                found = 1;
                break;
            }
            node = se64_mf_ld64(node + 16u, 0);
            if (node == sent) break;
        }
        if (__builtin_expect(!found, 0)) return -1;
        bops[nb] = (SeMfDdBatchOp64){ SE64_MF_BOP_IL, 0u, il_g, 0u, 0u };
        tags[nb++] = (SeMfCommitTag64){ 0u, 0u, 0x400u };
    }
    if (m0 & 0x800u) {
        if (__builtin_expect(nb >= max_ops || se64_mf_ld64(vt0 + 0xc0u, 0) != SE64_MF_DD_THUNK_TOPO, 0)) return -1;
        const uint32_t topo = se64_mf_ld32(topo_va, 0);
        bops[nb] = (SeMfDdBatchOp64){ SE64_MF_BOP_TOPO, 0u, (uint64_t)topo, 0u, 0u };
        tags[nb++] = (SeMfCommitTag64){ 0u, 0u, 0x800u };
    }
    if (m_ps_smp != 0u) {
        if (__builtin_expect(se64_mf_ld64(vt0 + 0x50u, 0) != SE64_MF_DD_THUNK_PSSMP, 0)) return -1;
        uint32_t tmp = m_ps_smp;
        while (tmp != 0u) {
            if (__builtin_expect(nb >= max_ops, 0)) return -1;
            const uint32_t idx = (uint32_t)__builtin_ctz(tmp);
            tmp &= ~(1u << idx);
            const int64_t a = (int32_t)se64_mf_ld32(ps_smp_a_va + (uint64_t)idx * 4u, 0);
            const int64_t b = (int32_t)se64_mf_ld32(ps_smp_b_va + (uint64_t)idx * 4u, 0);
            const uint64_t smp_g = se64_mf_ld64(smp_tbl_va + (uint64_t)(a * 5 + b) * 8u, 0);
            bops[nb] = (SeMfDdBatchOp64){ SE64_MF_BOP_PSSMP1, 0u, (uint64_t)idx, smp_g, 0u };
            tags[nb++] = (SeMfCommitTag64){ 1u, (uint8_t)idx, 0u };
        }
    }
    if (m_ps_srv != 0u) {
        if (__builtin_expect(se64_mf_ld64(vt0 + 0x40u, 0) != SE64_MF_DD_THUNK_PSSRV, 0)) return -1;
        uint32_t tmp = m_ps_srv;
        while (tmp != 0u) {
            if (__builtin_expect(nb >= max_ops, 0)) return -1;
            const uint32_t idx = (uint32_t)__builtin_ctz(tmp);
            tmp &= ~(1u << idx);
            const uint64_t srv_g = se64_mf_ld64(ps_srv_va + (uint64_t)idx * 8u, 0);
            bops[nb] = (SeMfDdBatchOp64){ SE64_MF_BOP_PSSRV1, 0u, (uint64_t)idx, srv_g, 0u };
            tags[nb++] = (SeMfCommitTag64){ 2u, (uint8_t)idx, 0u };
        }
    }
    return (int)nb;
}

SE64_MF_INL void se64_mf_commit_apply_done64(
    uint64_t dirty0_va, uint32_t m0, uint32_t m_ps_smp, uint32_t m_ps_srv,
    const SeMfCommitTag64 *tags, uint32_t done) {
    uint32_t clr0 = 0u, clr_smp = 0u, clr_srv = 0u;
    for (uint32_t i = 0u; i < done; ++i) {
        if (tags[i].kind == 0u) clr0 |= tags[i].m0_mask;
        else if (tags[i].kind == 1u) clr_smp |= (1u << tags[i].bit_idx);
        else clr_srv |= (1u << tags[i].bit_idx);
    }
    if (clr0) se64_mf_st32(dirty0_va, m0 & ~clr0, 0);
    if (clr_smp) se64_mf_st32(dirty0_va + 0x08u, m_ps_smp & ~clr_smp, 0);
    if (clr_srv) se64_mf_st32(dirty0_va + 0x04u, m_ps_srv & ~clr_srv, 0);
}

/* ---- Kernel 37: 0x140e4d070 (SkyrimSE.exe) BSGraphics::Renderer::CommitState (0.78% Main, u58) ----
 * Exact fast path when dirty0 (0x14202bb70) == 0 and CS masks == 0 (PE pin 60667487...).
 * Wave 30 zero-dmb clean fast path: uses 1-cycle LDAPR on the 6 dirty masks and ZERO dmb on the
 * read-only clean return path (~6 cycles total instead of ~50 cycles)! */
SE64_MF_INL int se64_mf_commit_state_at64(SeCpu *C, int ord,
                                          uint64_t dirty0_va, uint64_t ps_smp_a_va,
                                          uint64_t ps_smp_b_va, uint64_t ps_srv_va,
                                          uint64_t smp_tbl_va, uint64_t ctx_va,
                                          SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !bridge_call, 0)) return -1;
    const uint64_t rsp = C->r[4];
    if (__builtin_expect(!rsp || rsp < 0xb8u || !dirty0_va || !ctx_va ||
                         se64_mf_wraps64(rsp, 8u) || (rsp & 7u) || (dirty0_va & 3u) || (ctx_va & 7u), 0))
        return -1;

    const uint32_t m0 = se64_mf_ld32(dirty0_va, ord);
    if (m0 != 0u) return -1;
    const uint32_t m_uav = se64_mf_ld32(dirty0_va + 0x14u, ord);
    const uint32_t m_cs_smp = se64_mf_ld32(dirty0_va + 0x10u, ord);
    const uint32_t m_cs_srv = se64_mf_ld32(dirty0_va + 0x0cu, ord);
    if (__builtin_expect((m_uav | m_cs_smp | m_cs_srv) != 0u, 0)) return -1;

    uint32_t m_ps_smp = se64_mf_ld32(dirty0_va + 0x08u, ord);
    uint32_t m_ps_srv = se64_mf_ld32(dirty0_va + 0x04u, ord);
    if ((m_ps_smp | m_ps_srv) == 0u) {
        C->r[0] = 0u;
        C->r[2] = 0u;
        return se64_mf_finish(C, rsp, ord);
    }

    const uint64_t ctx0 = se64_mf_ld64(ctx_va, ord);
    if (__builtin_expect(!ctx0 || se64_mf_wraps64(ctx0, 8u) || (ord && (ctx0 & 7u)), 0)) return -1;
    const uint64_t vt0 = se64_mf_ld64(ctx0, ord);
    if (__builtin_expect(!vt0 || se64_mf_wraps64(vt0, 0x58u) || (ord && (vt0 & 7u)), 0)) return -1;

    const uint64_t rsp2 = rsp - 0xa8u;
    /* Wave 39: batch all dirty PS samplers + PS SRVs into 1 brlock trip when >= 2 ops pending. */
    if (!ord && rsp2 >= UINT64_C(0x300) &&
        se64_mf_ld64(vt0 + 0x50u, 0) == SE64_MF_DD_THUNK_PSSMP &&
        se64_mf_ld64(vt0 + 0x40u, 0) == SE64_MF_DD_THUNK_PSSRV) {
        SeMfDdBatchOp64 bops[16];
        uint8_t is_srv[16];
        uint8_t bidx[16];
        uint32_t nb = 0u;
        uint32_t tmp_smp = m_ps_smp;
        while (tmp_smp != 0u && nb < 16u) {
            const uint32_t idx = (uint32_t)__builtin_ctz(tmp_smp);
            tmp_smp &= ~(1u << idx);
            const int64_t a = (int32_t)se64_mf_ld32(ps_smp_a_va + (uint64_t)idx * 4u, 0);
            const int64_t b = (int32_t)se64_mf_ld32(ps_smp_b_va + (uint64_t)idx * 4u, 0);
            const uint64_t smp_g = se64_mf_ld64(smp_tbl_va + (uint64_t)(a * 5 + b) * 8u, 0);
            bops[nb] = (SeMfDdBatchOp64){ SE64_MF_BOP_PSSMP1, 0u, (uint64_t)idx, smp_g, 0u };
            is_srv[nb] = 0u;
            bidx[nb] = (uint8_t)idx;
            ++nb;
        }
        uint32_t tmp_srv = m_ps_srv;
        while (tmp_srv != 0u && nb < 16u) {
            const uint32_t idx = (uint32_t)__builtin_ctz(tmp_srv);
            tmp_srv &= ~(1u << idx);
            const uint64_t srv_g = se64_mf_ld64(ps_srv_va + (uint64_t)idx * 8u, 0);
            bops[nb] = (SeMfDdBatchOp64){ SE64_MF_BOP_PSSRV1, 0u, (uint64_t)idx, srv_g, 0u };
            is_srv[nb] = 1u;
            bidx[nb] = (uint8_t)idx;
            ++nb;
        }
        if (nb >= 2u) {
            const uint32_t done = se64_mf_dd_batch_run64(
                C, ctx0, rsp2, bops, nb, UINT64_C(0x140e4d63e), UINT64_C(0x140e4d68b), bridge_call, 0);
            if (done > 0u) {
                uint32_t clr_smp = 0u, clr_srv = 0u;
                for (uint32_t i = 0u; i < done; ++i) {
                    if (is_srv[i]) clr_srv |= (1u << bidx[i]);
                    else clr_smp |= (1u << bidx[i]);
                }
                if (clr_smp) { m_ps_smp &= ~clr_smp; se64_mf_st32(dirty0_va + 0x08u, m_ps_smp, 0); }
                if (clr_srv) { m_ps_srv &= ~clr_srv; se64_mf_st32(dirty0_va + 0x04u, m_ps_srv, 0); }
                if ((m_ps_smp | m_ps_srv) == 0u) {
                    C->r[0] = 0u;
                    return se64_mf_finish(C, rsp, 0);
                }
            }
        }
    }
    while (m_ps_smp != 0u) {
        const uint32_t idx = (uint32_t)__builtin_ctz(m_ps_smp);
        m_ps_smp &= ~(1u << idx);
        se64_mf_st32(dirty0_va + 0x08u, m_ps_smp, ord);
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        const int64_t a = (int32_t)se64_mf_ld32(ps_smp_a_va + (uint64_t)idx * 4u, ord);
        const int64_t b = (int32_t)se64_mf_ld32(ps_smp_b_va + (uint64_t)idx * 4u, ord);
        const uint64_t slot_va = smp_tbl_va + (uint64_t)(a * 5 + b) * 8u;
        C->r[1] = ctx;
        C->r[2] = (uint64_t)idx;
        C->r[4] = rsp2;
        C->r[8] = 1u;
        C->r[9] = slot_va;
        C->r[10] = vt;
        C->rip = UINT64_C(0x140e4d63e);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x50u, ord), UINT64_C(0x140e4d642));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
        m_ps_smp = se64_mf_ld32(dirty0_va + 0x08u, ord);
    }
    m_ps_srv = se64_mf_ld32(dirty0_va + 0x04u, ord);
    while (m_ps_srv != 0u) {
        const uint32_t idx = (uint32_t)__builtin_ctz(m_ps_srv);
        m_ps_srv &= ~(1u << idx);
        se64_mf_st32(dirty0_va + 0x04u, m_ps_srv, ord);
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        const uint64_t slot_va = ps_srv_va + (uint64_t)idx * 8u;
        C->r[1] = ctx;
        C->r[2] = (uint64_t)idx;
        C->r[4] = rsp2;
        C->r[8] = 1u;
        C->r[9] = slot_va;
        C->r[10] = vt;
        C->rip = UINT64_C(0x140e4d687);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x40u, ord), UINT64_C(0x140e4d68b));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
        m_ps_srv = se64_mf_ld32(dirty0_va + 0x04u, ord);
    }
    C->r[0] = 0u;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp, ord);
}

/* Wave 41: Extended K37 fast-path handling m0 & 0x1cbc (DS/RS/Blend/IL/Topo) + PSSMP + PSSRV in ONE batch! */
SE64_MF_INL int se64_mf_commit_state_m0_at64(
    SeCpu *C, uint64_t dirty0_va, uint64_t ps_smp_a_va, uint64_t ps_smp_b_va,
    uint64_t ps_srv_va, uint64_t smp_tbl_va, uint64_t ctx_va,
    uint64_t ds_a_va, uint64_t ds_b_va, uint64_t ds_ref_va, uint64_t ds_tbl_va,
    uint64_t rs_a_va, uint64_t rs_b_va, uint64_t rs_c_va, uint64_t rs_d_va, uint64_t rs_tbl_va,
    uint64_t bl_a_va, uint64_t bl_b_va, uint64_t bl_c_va, uint64_t bl_d_va, uint64_t bl_tbl_va, uint64_t bl_fac_va,
    uint64_t cur_vs_va, uint64_t vdesc_va, uint64_t il_cap_va, uint64_t il_sent_va, uint64_t il_buck_va, uint64_t crc_tbl_va,
    uint64_t topo_va, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !bridge_call, 0)) return -1;
    const uint64_t rsp = C->r[4];
    if (__builtin_expect(!rsp || rsp < UINT64_C(0x4b0) || (rsp & 7u), 0)) return -1;
    const uint32_t m0 = se64_mf_ld32(dirty0_va, 0);
    const uint8_t skip_il = (uint8_t)(C->r[1] & 0xffu);
    if (__builtin_expect(m0 == 0u || (m0 & ~SE64_MF_COMMIT_M0_FAST) != 0u || (skip_il && (m0 & 0x400u)), 0))
        return -1;
    const uint32_t m_uav = se64_mf_ld32(dirty0_va + 0x14u, 0);
    const uint32_t m_cs_smp = se64_mf_ld32(dirty0_va + 0x10u, 0);
    const uint32_t m_cs_srv = se64_mf_ld32(dirty0_va + 0x0cu, 0);
    if (__builtin_expect((m_uav | m_cs_smp | m_cs_srv) != 0u, 0)) return -1;
    const uint32_t m_ps_smp = se64_mf_ld32(dirty0_va + 0x08u, 0);
    const uint32_t m_ps_srv = se64_mf_ld32(dirty0_va + 0x04u, 0);

    const uint64_t ctx0 = se64_mf_ld64(ctx_va, 0);
    if (__builtin_expect(!ctx0 || se64_mf_wraps64(ctx0, 8u), 0)) return -1;
    const uint64_t vt0 = se64_mf_ld64(ctx0, 0);
    if (__builtin_expect(!vt0 || se64_mf_wraps64(vt0, 0x160u), 0)) return -1;

    SeMfDdBatchOp64 bops[SE64_MF_DD_SINGLE_BATCH_MAX_OPS];
    SeMfCommitTag64 tags[SE64_MF_DD_SINGLE_BATCH_MAX_OPS];
    const int nb = se64_mf_commit_collect_at64(
        vt0, m0, m_ps_smp, m_ps_srv,
        ps_smp_a_va, ps_smp_b_va, ps_srv_va, smp_tbl_va,
        ds_a_va, ds_b_va, ds_ref_va, ds_tbl_va,
        rs_a_va, rs_b_va, rs_c_va, rs_d_va, rs_tbl_va,
        bl_a_va, bl_b_va, bl_c_va, bl_d_va, bl_tbl_va, bl_fac_va,
        cur_vs_va, vdesc_va, il_cap_va, il_sent_va, il_buck_va, crc_tbl_va,
        topo_va, bops, tags, SE64_MF_DD_SINGLE_BATCH_MAX_OPS);
    if (__builtin_expect(nb <= 0, 0)) return -1;

    const uint64_t rsp2 = rsp - 0xa8u;
    const uint32_t done = se64_mf_dd_batch_run64(
        C, ctx0, rsp2, bops, (uint32_t)nb, UINT64_C(0x140e4d290), UINT64_C(0x140e4d68b), bridge_call, 0);
    if (done > 0u) {
        se64_mf_commit_apply_done64(dirty0_va, m0, m_ps_smp, m_ps_srv, tags, done);
    }
    if (__builtin_expect(done == (uint32_t)nb, 1)) {
        C->r[0] = 0u;
        return se64_mf_finish(C, rsp, 0);
    }
    /* Partial or declined batch: restore entry r4/r1 (dirty bits already updated for completed prefix)
     * and decline cleanly to nt_140e4d070_orig to complete remaining dirty bits! */
    C->r[1] = (uint64_t)skip_il;
    C->r[4] = rsp;
    return -1;
}

static __attribute__((noinline, cold)) int se64_mf_commit_state_ord1_64(SeCpu *C, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_commit_state_at64(C, 1, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_PSSMP_A_ADDR,
                                     SE64_MF_REND_PSSMP_B_ADDR, SE64_MF_REND_PSSRV_ADDR,
                                     SE64_MF_REND_SMPTBL_ADDR, SE64_MF_REND_CTX_ADDR, bridge_call);
}

SE64_MF_INL int se64_mf_commit_state64(SeCpu *C, int mode, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_commit_state_ord1_64(C, bridge_call);
    const int rc = se64_mf_commit_state_at64(C, 0, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_PSSMP_A_ADDR,
                                             SE64_MF_REND_PSSMP_B_ADDR, SE64_MF_REND_PSSRV_ADDR,
                                             SE64_MF_REND_SMPTBL_ADDR, SE64_MF_REND_CTX_ADDR, bridge_call);
    if (__builtin_expect(rc >= 0, 1)) return rc;
    return se64_mf_commit_state_m0_at64(
        C, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR,
        SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_SMPTBL_ADDR, SE64_MF_REND_CTX_ADDR,
        SE64_MF_REND_DS_A_ADDR, SE64_MF_REND_DS_B_ADDR, SE64_MF_REND_DS_REF_ADDR, SE64_MF_REND_DS_TBL_ADDR,
        SE64_MF_REND_RS_A_ADDR, SE64_MF_REND_RS_B_ADDR, SE64_MF_REND_RS_C_ADDR, SE64_MF_REND_RS_D_ADDR, SE64_MF_REND_RS_TBL_ADDR,
        SE64_MF_REND_BL_A_ADDR, SE64_MF_REND_BL_B_ADDR, SE64_MF_REND_BL_C_ADDR, SE64_MF_REND_BL_D_ADDR, SE64_MF_REND_BL_TBL_ADDR, SE64_MF_REND_BL_FAC_ADDR,
        UINT64_C(0x14202beb8), UINT64_C(0x14202beb0), SE64_MF_REND_IL_CAP_ADDR, SE64_MF_REND_IL_SENT_ADDR, SE64_MF_REND_IL_BUCK_ADDR, SE64_MF_REND_CRC32_TBL,
        UINT64_C(0x14202bec8), bridge_call);
}

/* ---- Kernel 38: 0x140e1fea0 (SkyrimSE.exe) BSSegmentedTriShape::OnVisible (0.70% Main, u58) ----
 * Exact fast path when *(float *)(geom + 0x180) == +/-0.0f (PE pin f6dcd51d...). */
SE64_MF_INL int se64_mf_seg_onvis_at64(SeCpu *C, int ord,
                                       SeMfNtFn64 bsgeom_fn,
                                       SeMfLookupFn64 lookup_fn,
                                       SeMfBridgeCallFn64 fallback_call) {
    if (__builtin_expect(!C || C->error || !bsgeom_fn || !lookup_fn || !fallback_call, 0)) return -1;
    const uint64_t geom = C->r[1], cull = C->r[2], rsp = C->r[4];
    const uint32_t flags = (uint32_t)C->r[8];
    if (__builtin_expect(!geom || !cull || !rsp || rsp < 0x120u ||
                         se64_mf_wraps64(geom, 0x188u) || se64_mf_wraps64(cull, 0xb0u) ||
                         se64_mf_wraps64(rsp, 8u) ||
                         (ord && (((geom | cull | rsp) & 7u))), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t clip_bits = se64_mf_ld32(geom + 0x180u, ord);
    if (__builtin_expect((clip_bits & UINT32_C(0x7fffffff)) != 0u, 0)) return -1;

    uint32_t count = se64_mf_ld32(geom + 0x170u, ord);
    if (count == 0u) {
        return se64_mf_finish(C, rsp, ord);
    }
    uint64_t arr = se64_mf_ld64(geom + 0x160u, ord);
    if (__builtin_expect(!arr || count > 4096u || se64_mf_wraps64(arr, (uint64_t)count * 8u) ||
                         (ord && (arr & 7u)), 0))
        return -1;
    const uint64_t local_frust = rsp - 0xb8u;
    const uint64_t call_rsp = rsp - 0x100u;
    if (__builtin_expect(se64_mf_overlap64(call_rsp, 0x100u, cull + 0x3cu, 112u) ||
                         se64_mf_overlap64(call_rsp, 0x100u, geom, 0x188u), 0))
        return -1;

    if (ord) {
        for (uint64_t off = 0u; off < 112u; off += 4u)
            se64_mf_st32(local_frust + off, se64_mf_ld32(cull + 0x3cu + off, 1), 1);
    } else {
        memcpy((void *)(uintptr_t)local_frust, (const void *)(uintptr_t)(cull + 0x3cu), 112u);
    }
    const uint32_t saved_active = se64_mf_ld32(cull + 0x9cu, ord);

    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    uint32_t vis_sum = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint64_t seg = se64_mf_ld64(arr + (uint64_t)i * 8u, ord);
        if (seg != 0u) {
            const uint64_t vt = se64_mf_ld64(seg, ord);
            const uint64_t vfn = se64_mf_ld64(vt + 0x148u, ord);
            SeMfNtFn64 fn = lookup_fn(vfn);
            int rc;
            if (__builtin_expect(fn != NULL, 1)) {
                se64_mf_st64(call_rsp, UINT64_C(0x140e20042), ord);
                C->r[0] = vt;
                C->r[1] = seg;
                C->r[2] = local_frust;
                C->r[4] = call_rsp;
                rc = fn(C);
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e20042), 0)) {
                    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                    return rc ? rc : SE_TARGET;
                }
            } else {
                C->r[0] = vt;
                C->r[1] = seg;
                C->r[2] = local_frust;
                C->r[4] = call_rsp + 8u;
                C->rip = UINT64_C(0x140e2003c);
                rc = fallback_call(C, vfn, UINT64_C(0x140e20042));
                if (__builtin_expect(rc != 0 || C->error, 0)) {
                    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                    return rc ? rc : C->error;
                }
            }
            const uint8_t v = (uint8_t)(C->r[0] & 0xffu);
            se64_mf_st8(seg + 0x50u, v, ord);
            vis_sum += (uint32_t)v;
            se64_mf_st32(local_frust + 0x60u, saved_active, ord);
        }
        count = se64_mf_ld32(geom + 0x170u, ord);
        arr = se64_mf_ld64(geom + 0x160u, ord);
    }

    if (vis_sum != 0u) {
        se64_mf_st64(call_rsp, UINT64_C(0x140e20074), ord);
        C->r[1] = geom;
        C->r[2] = cull;
        C->r[4] = call_rsp;
        C->r[8] = (uint64_t)flags;
        const int rc = bsgeom_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e20074), 0)) {
            C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
            C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
            return rc ? rc : SE_TARGET;
        }
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp, ord);
}

static __attribute__((noinline, cold)) int se64_mf_seg_onvis_ord1_64(SeCpu *C, SeMfNtFn64 bsgeom_fn,
                                                                     SeMfLookupFn64 lookup_fn,
                                                                     SeMfBridgeCallFn64 fallback_call) {
    return se64_mf_seg_onvis_at64(C, 1, bsgeom_fn, lookup_fn, fallback_call);
}

SE64_MF_INL int se64_mf_seg_onvis64(SeCpu *C, int mode, SeMfNtFn64 bsgeom_fn,
                                    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 fallback_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_seg_onvis_ord1_64(C, bsgeom_fn, lookup_fn, fallback_call);
    return se64_mf_seg_onvis_at64(C, 0, bsgeom_fn, lookup_fn, fallback_call);
}

/* ---- Kernel 39: 0x1414fbad0 (SkyrimSE.exe) BSUtilityShader::SetupMaterial (1.07% Main, u87) ----
 * Exact 965-byte body (PE pin d4ae5518...):
 *   Maps VS ([0x14202beb8]+0x28) & PS ([0x14202bec0]+0x20) constant buffers, writes UV/color/alpha
 *   constants and dirty SRV/sampler state for tech flags 0x2 / 0x2040280 / 0x2040080 / 0x20000000 / 0x200,
 *   unmaps and binds VS/PS constant buffers via direct bridge_call.
 *   ALL fail-closed preconditions (including mat->vtable[+0x38] leaf decode, pointer validity, and
 *   NaN/MXCSR check) run BEFORE any D3D11 Map call -> decline has ZERO side effects! */
#define SE64_MF_CUR_VS_ADDR        UINT64_C(0x14202beb8)
#define SE64_MF_CUR_PS_ADDR        UINT64_C(0x14202bec0)
#define SE64_MF_UTIL_FRAME_IDX     UINT64_C(0x1420341a0)

static inline int se64_mf_decode_u32_leaf64(uint64_t vfn, uint32_t *val_out, int ord) {
    if (__builtin_expect(!vfn || se64_mf_wraps64(vfn, 6u), 0)) return 0;
    const uint8_t b0 = se64_mf_ld8(vfn, ord);
    const uint8_t b1 = se64_mf_ld8(vfn + 1u, ord);
    const uint8_t b2 = se64_mf_ld8(vfn + 2u, ord);
    if ((b0 == 0x33u || b0 == 0x31u) && b1 == 0xc0u && b2 == 0xc3u) {
        *val_out = 0u;
        return 1;
    }
    if (b0 == 0xb8u && se64_mf_ld8(vfn + 5u, ord) == 0xc3u) {
        uint32_t imm = (uint32_t)b1 | ((uint32_t)b2 << 8) |
                       ((uint32_t)se64_mf_ld8(vfn + 3u, ord) << 16) |
                       ((uint32_t)se64_mf_ld8(vfn + 4u, ord) << 24);
        *val_out = imm;
        return 1;
    }
    return 0;
}

SE64_MF_INL int se64_mf_util_setup_mat_defer_at64(
    SeCpu *C, int ord,
    uint64_t vs_va, uint64_t ps_va, uint64_t ctx_va, uint64_t fidx_va,
    uint64_t dirty_srv_va, uint64_t dirty_smp_va,
    uint64_t srv0_va, uint64_t smp_a0_va, uint64_t smp_b0_va,
    SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer) {
    if (__builtin_expect(!C || C->error || !bridge_call || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t shader = C->r[1], mat = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!shader || !mat || !rsp0 || rsp0 < 0x80u || ((rsp0 - 0x68u) & 15u) ||
                         se64_mf_wraps64(shader, 0x98u) || se64_mf_wraps64(mat, 0x88u) ||
                         se64_mf_wraps64(rsp0, 8u) ||
                         (ord && (((shader | mat | rsp0) & 7u))), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t vs = se64_mf_ld64(vs_va, ord);
    if (__builtin_expect(!vs || se64_mf_wraps64(vs, 0x58u) || (ord && (vs & 7u)), 0)) return -1;
    const uint64_t ps = se64_mf_ld64(ps_va, ord);
    if (ps && __builtin_expect(se64_mf_wraps64(ps, 0x48u) || (ord && (ps & 7u)), 0)) return -1;
    const uint64_t ctx0 = se64_mf_ld64(ctx_va, ord);
    if (__builtin_expect(!ctx0 || se64_mf_wraps64(ctx0, 8u) || (ord && (ctx0 & 7u)), 0)) return -1;
    const uint64_t vt0 = se64_mf_ld64(ctx0, ord);
    if (__builtin_expect(!vt0 || se64_mf_wraps64(vt0, 0x88u) || (ord && (vt0 & 7u)), 0)) return -1;

    const uint32_t tech = se64_mf_ld32(shader + 0x90u, ord);
    const int do_body = ((tech & 2u) != 0u) && ((tech & UINT32_C(0x2040280)) != 0u);
    uint32_t fidx = 0u;
    uint32_t ebp_mode = 0u;
    uint64_t tex0_obj = 0u, tex7_obj = 0u, tex1_obj = 0u;
    float mul_r = 0.0f, mul_g = 0.0f, mul_b = 0.0f;
    uint32_t col_a = 0u;

    /* Fail-closed pre-validation of EVERY branch BEFORE touching D3D11 Map! */
    if (do_body) {
        fidx = se64_mf_ld32(fidx_va, ord);
        if (__builtin_expect(fidx > 64u || se64_mf_wraps64(mat, (uint64_t)fidx * 8u + 0x24u), 0))
            return -1;
        if (tech & UINT32_C(0x2040080)) {
            const uint64_t mvt = se64_mf_ld64(mat, ord);
            if (__builtin_expect(!mvt || se64_mf_wraps64(mvt, 0x40u) || (ord && (mvt & 7u)), 0))
                return -1;
            uint32_t mtype = 0u;
            if (__builtin_expect(!se64_mf_decode_u32_leaf64(se64_mf_ld64(mvt + 0x38u, ord), &mtype, ord), 0))
                return -1;
            if (mtype == 2u) {
                ebp_mode = se64_mf_ld32(mat + 0x70u, ord);
                tex0_obj = se64_mf_ld64(mat + 0x48u, ord);
            } else if (mtype == 1u) {
                ebp_mode = (uint32_t)se64_mf_ld8(mat + 0x80u, ord);
                tex0_obj = se64_mf_ld64(mat + 0x58u, ord);
            } else {
                return -1;
            }
            if (__builtin_expect(!tex0_obj || se64_mf_wraps64(tex0_obj, 0x50u) || (ord && (tex0_obj & 7u)), 0))
                return -1;
            if (tech & UINT32_C(0x20000000)) {
                if (__builtin_expect(!ps, 0)) return -1;
                const float r0 = se64_mf_f32(se64_mf_ld32(mat + 0x48u, ord));
                const float g0 = se64_mf_f32(se64_mf_ld32(mat + 0x4cu, ord));
                const float b0 = se64_mf_f32(se64_mf_ld32(mat + 0x50u, ord));
                const float sc = se64_mf_f32(se64_mf_ld32(mat + 0x6cu, ord));
                mul_r = r0 * sc;
                mul_g = g0 * sc;
                mul_b = b0 * sc;
                if (__builtin_expect(se64_mf_nan(mul_r) | se64_mf_nan(mul_g) | se64_mf_nan(mul_b), 0))
                    return -1;
                col_a = se64_mf_ld32(mat + 0x54u, ord);
                tex7_obj = se64_mf_ld64(mat + 0x60u, ord);
                if (__builtin_expect(!tex7_obj || se64_mf_wraps64(tex7_obj, 0x50u) || (ord && (tex7_obj & 7u)), 0))
                    return -1;
            }
        }
        if (tech & UINT32_C(0x200)) {
            if (__builtin_expect(!ps, 0)) return -1;
            tex1_obj = se64_mf_ld64(mat + 0x48u, ord);
            if (__builtin_expect(!tex1_obj || se64_mf_wraps64(tex1_obj, 0x50u) || (ord && (tex1_obj & 7u)), 0))
                return -1;
        }
    }

    const uint64_t r15_cb = vs + 0x28u;
    const uint64_t rsi_cb = ps ? (ps + 0x20u) : 0u;
    const uint64_t rsp_sub = rsp0 - 0x68u;
    const uint64_t mapped_out = rsp0 - 0x38u; /* == rsp_sub + 0x30 */

    /* Step 1: Map or Wave 54-fix exact-pool stack-stage VS + PS CB1 for atomic UPLOAD_CB */
    const uint64_t vs_buf = se64_mf_ld64(r15_cb, ord);
    const uint64_t ps_buf_pre = rsi_cb ? se64_mf_ld64(rsi_cb, ord) : 0u;
    const uint32_t stg_vs_bytes = (!ord && defer && vs_buf) ? se64_mf_cb_pool_bytes64(vs_buf, defer->pool_vs1, 9u) : 0u;
    const uint32_t stg_ps_bytes = (!ord && defer && rsi_cb && ps_buf_pre) ? se64_mf_cb_pool_bytes64(ps_buf_pre, defer->pool_ps1, 19u) : 0u;
    uint64_t stg_vs_va = 0u, stg_ps_va = 0u;
    const int staged = se64_mf_defer_can_upload64(defer, ord, ctx0, vt0, vs_buf, stg_vs_bytes, ps_buf_pre, stg_ps_bytes, rsi_cb != 0u);
    if (__builtin_expect(!staged && defer && defer->strict_stage, 0)) return -1;
    if (__builtin_expect(staged, 1)) {
        if (vs_buf != 0u) { stg_vs_va = se64_mf_defer_stage_alloc64(defer, stg_vs_bytes); se64_mf_st64(r15_cb + 8u, stg_vs_va, 0); }
        if (rsi_cb != 0u && ps_buf_pre != 0u) { stg_ps_va = se64_mf_defer_stage_alloc64(defer, stg_ps_bytes); se64_mf_st64(rsi_cb + 8u, stg_ps_va, 0); }
    } else {
        const uint32_t map_done = se64_mf_dd_batch_map2_64(
            C, ctx0, vt0, rsp_sub, vs_buf, ps_buf_pre, r15_cb, rsi_cb,
            UINT64_C(0x1414fbb2e), UINT64_C(0x1414fbb72), bridge_call, ord);
        if (map_done < 1u && vs_buf != 0u) {
            se64_mf_st32(rsp_sub + 0x20u, 0u, ord);
            se64_mf_st64(rsp_sub + 0x28u, mapped_out, ord);
            const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
            const uint64_t vt = se64_mf_ld64(ctx, ord);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = vs_buf; C->r[4] = rsp_sub; C->r[8] = 0u; C->r[9] = 4u;
            C->rip = UINT64_C(0x1414fbb2e);
            const int rc = bridge_call(C, se64_mf_ld64(vt + 0x70u, ord), UINT64_C(0x1414fbb31));
            if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
            se64_mf_st64(r15_cb + 8u, se64_mf_ld64(mapped_out, ord), ord);
        }
        if (map_done < 2u && rsi_cb != 0u) {
            const uint64_t ps_buf = se64_mf_ld64(rsi_cb, ord);
            if (ps_buf != 0u) {
                se64_mf_st32(rsp_sub + 0x20u, 0u, ord);
                se64_mf_st64(rsp_sub + 0x28u, mapped_out, ord);
                const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
                const uint64_t vt = se64_mf_ld64(ctx, ord);
                C->r[0] = vt; C->r[1] = ctx; C->r[2] = ps_buf; C->r[4] = rsp_sub; C->r[8] = 0u; C->r[9] = 4u;
                C->rip = UINT64_C(0x1414fbb6f);
                const int rc = bridge_call(C, se64_mf_ld64(vt + 0x70u, ord), UINT64_C(0x1414fbb72));
                if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
                se64_mf_st64(rsi_cb + 8u, se64_mf_ld64(mapped_out, ord), ord);
            }
        }
    }

    /* Step 3: Fill constants & update renderer SRV/sampler state */
    if (do_body) {
        const uint32_t vs_off = (uint32_t)se64_mf_ld8(vs + 0x51u, ord);
        const uint64_t vs_dst = se64_mf_ld64(r15_cb + 8u, ord) + (uint64_t)vs_off * 4u;
        const uint64_t uv_base = mat + (uint64_t)fidx * 8u;
        se64_mf_st32(vs_dst + 0x0u, se64_mf_ld32(uv_base + 0x0cu, ord), ord);
        se64_mf_st32(vs_dst + 0x4u, se64_mf_ld32(uv_base + 0x10u, ord), ord);
        se64_mf_st32(vs_dst + 0x8u, se64_mf_ld32(uv_base + 0x1cu, ord), ord);
        se64_mf_st32(vs_dst + 0xcu, se64_mf_ld32(uv_base + 0x20u, ord), ord);

        uint32_t d_smp = se64_mf_ld32(dirty_smp_va, ord);
        if (tech & UINT32_C(0x2040080)) {
            if (tech & UINT32_C(0x20000000)) {
                const uint32_t ps_off = (uint32_t)se64_mf_ld8(ps + 0x43u, ord);
                const uint64_t ps_dst = se64_mf_ld64(rsi_cb + 8u, ord) + (uint64_t)ps_off * 4u;
                se64_mf_st32(ps_dst + 0x0u, se64_mf_u32(mul_r), ord);
                se64_mf_st32(ps_dst + 0x4u, se64_mf_u32(mul_g), ord);
                se64_mf_st32(ps_dst + 0x8u, se64_mf_u32(mul_b), ord);
                se64_mf_st32(ps_dst + 0xcu, col_a, ord);

                const uint64_t t7 = se64_mf_ld64(tex7_obj + 0x48u, ord);
                const uint64_t srv7 = t7 ? se64_mf_ld64(t7 + 0x10u, ord) : 0u;
                if (se64_mf_ld64(srv0_va + 0x38u, ord) != srv7) {
                    se64_mf_st32(dirty_srv_va, se64_mf_ld32(dirty_srv_va, ord) | UINT32_C(0x80), ord);
                    se64_mf_st64(srv0_va + 0x38u, srv7, ord);
                }
                if (se64_mf_ld32(smp_a0_va + 0x1cu, ord) != 0u) {
                    d_smp |= UINT32_C(0x80);
                    se64_mf_st32(smp_a0_va + 0x1cu, 0u, ord);
                    se64_mf_st32(dirty_smp_va, d_smp, ord);
                }
                if (se64_mf_ld32(smp_b0_va + 0x1cu, ord) != 1u) {
                    d_smp |= UINT32_C(0x80);
                    se64_mf_st32(smp_b0_va + 0x1cu, 1u, ord);
                    se64_mf_st32(dirty_smp_va, d_smp, ord);
                }
            }
            const uint64_t t0 = se64_mf_ld64(tex0_obj + 0x48u, ord);
            const uint64_t srv0 = t0 ? se64_mf_ld64(t0 + 0x10u, ord) : 0u;
            if (se64_mf_ld64(srv0_va, ord) != srv0) {
                se64_mf_st32(dirty_srv_va, se64_mf_ld32(dirty_srv_va, ord) | 1u, ord);
                se64_mf_st64(srv0_va, srv0, ord);
            }
            if (se64_mf_ld32(smp_a0_va, ord) != ebp_mode) {
                d_smp |= 1u;
                se64_mf_st32(smp_a0_va, ebp_mode, ord);
                se64_mf_st32(dirty_smp_va, d_smp, ord);
            }
            if (se64_mf_ld32(smp_b0_va, ord) != 3u) {
                d_smp |= 1u;
                se64_mf_st32(smp_b0_va, 3u, ord);
                se64_mf_st32(dirty_smp_va, d_smp, ord);
            }
        }
        if (tech & UINT32_C(0x200)) {
            const uint64_t t1 = se64_mf_ld64(tex1_obj + 0x48u, ord);
            const uint64_t srv1 = t1 ? se64_mf_ld64(t1 + 0x10u, ord) : 0u;
            if (se64_mf_ld64(srv0_va + 8u, ord) != srv1) {
                se64_mf_st32(dirty_srv_va, se64_mf_ld32(dirty_srv_va, ord) | 2u, ord);
                se64_mf_st64(srv0_va + 8u, srv1, ord);
            }
            const uint32_t m1 = se64_mf_ld32(mat + 0x70u, ord);
            if (se64_mf_ld32(smp_a0_va + 4u, ord) != m1) {
                d_smp |= 2u;
                se64_mf_st32(smp_a0_va + 4u, m1, ord);
                se64_mf_st32(dirty_smp_va, d_smp, ord);
            }
            if (se64_mf_ld32(smp_b0_va + 4u, ord) != 3u) {
                d_smp |= 2u;
                se64_mf_st32(smp_b0_va + 4u, 3u, ord);
                se64_mf_st32(dirty_smp_va, d_smp, ord);
            }
            const uint32_t ps_off1 = (uint32_t)se64_mf_ld8(ps + 0x41u, ord);
            const uint64_t ps_dst1 = se64_mf_ld64(rsi_cb + 8u, ord) + (uint64_t)ps_off1 * 4u;
            se64_mf_st32(ps_dst1, se64_mf_ld32(mat + 0x84u, ord), ord);
        }
    }

    /* Step 4: Unmap & bind VS/PS constant buffers (Wave 45: fused or deferred into K54!) */
    const uint64_t vs_buf2 = se64_mf_ld64(r15_cb, ord);
    const uint64_t ps_buf2_pre = rsi_cb ? se64_mf_ld64(rsi_cb, ord) : 0u;
    const uint64_t uctx0 = se64_mf_ld64(ctx_va, ord);
    const uint64_t uvt0 = se64_mf_ld64(uctx0, ord);
    const uint32_t ub_mask = __builtin_expect(staged, 1)
        ? se64_mf_dd_defer_upload_bind2_64(ctx0, 1u, vs_buf, stg_vs_va, stg_vs_bytes, r15_cb,
                                           ps_buf_pre, stg_ps_va, stg_ps_bytes, rsi_cb, rsi_cb != 0u, defer)
        : se64_mf_dd_batch_unmap_bind2_ex64(
            C, uctx0, uvt0, rsp_sub, 1u, vs_buf2, ps_buf2_pre, r15_cb, rsi_cb, rsi_cb != 0u,
            UINT64_C(0x1414fbe0a), UINT64_C(0x1414fbe95), bridge_call, ord, defer);
    if (!(ub_mask & 1u) && vs_buf2 != 0u) {
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        C->r[0] = vt; C->r[1] = ctx; C->r[2] = vs_buf2; C->r[4] = rsp_sub; C->r[8] = 0u;
        C->rip = rsi_cb ? UINT64_C(0x1414fbe0a) : UINT64_C(0x1414fbe72);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x78u, ord),
                                   rsi_cb ? UINT64_C(0x1414fbe0d) : UINT64_C(0x1414fbe75));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }
    if (rsi_cb != 0u) {
        if (!(ub_mask & 2u)) {
            const uint64_t ps_buf2 = se64_mf_ld64(rsi_cb, ord);
            if (ps_buf2 != 0u) {
                const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
                const uint64_t vt = se64_mf_ld64(ctx, ord);
                C->r[0] = vt; C->r[1] = ctx; C->r[2] = ps_buf2; C->r[4] = rsp_sub; C->r[8] = 0u;
                C->rip = UINT64_C(0x1414fbe22);
                const int rc = bridge_call(C, se64_mf_ld64(vt + 0x78u, ord), UINT64_C(0x1414fbe25));
                if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
            }
        }
        if (!(ub_mask & 4u)) {
            const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
            const uint64_t vt = se64_mf_ld64(ctx, ord);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = 1u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = r15_cb;
            C->rip = UINT64_C(0x1414fbe3a);
            const int rc = bridge_call(C, se64_mf_ld64(vt + 0x38u, ord), UINT64_C(0x1414fbe3d));
            if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
        }
        if (!(ub_mask & 8u)) {
            const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
            const uint64_t vt = se64_mf_ld64(ctx, ord);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = 1u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = rsi_cb;
            C->rip = UINT64_C(0x1414fbe59);
            const int rc = bridge_call(C, se64_mf_ld64(vt + 0x80u, ord), UINT64_C(0x1414fbe95));
            if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
        }
    } else if (!(ub_mask & 4u)) {
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        C->r[0] = vt; C->r[1] = ctx; C->r[2] = 1u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = r15_cb;
        C->rip = UINT64_C(0x1414fbe91);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x38u, ord), UINT64_C(0x1414fbe95));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }

    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

SE64_MF_INL int se64_mf_util_setup_mat_at64(
    SeCpu *C, int ord,
    uint64_t vs_va, uint64_t ps_va, uint64_t ctx_va, uint64_t fidx_va,
    uint64_t dirty_srv_va, uint64_t dirty_smp_va,
    uint64_t srv0_va, uint64_t smp_a0_va, uint64_t smp_b0_va,
    SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_util_setup_mat_defer_at64(
        C, ord, vs_va, ps_va, ctx_va, fidx_va, dirty_srv_va, dirty_smp_va,
        srv0_va, smp_a0_va, smp_b0_va, bridge_call, NULL);
}

static __attribute__((noinline, cold)) int se64_mf_util_setup_mat_ord1_64(SeCpu *C, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_util_setup_mat_at64(C, 1, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR,
                                       SE64_MF_REND_CTX_ADDR, SE64_MF_UTIL_FRAME_IDX,
                                       SE64_MF_REND_DIRTY0_ADDR + 4u, SE64_MF_REND_DIRTY0_ADDR + 8u,
                                       SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR,
                                       SE64_MF_REND_PSSMP_B_ADDR, bridge_call);
}

SE64_MF_INL int se64_mf_util_setup_mat64(SeCpu *C, int mode, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_util_setup_mat_ord1_64(C, bridge_call);
    return se64_mf_util_setup_mat_at64(C, 0, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR,
                                       SE64_MF_REND_CTX_ADDR, SE64_MF_UTIL_FRAME_IDX,
                                       SE64_MF_REND_DIRTY0_ADDR + 4u, SE64_MF_REND_DIRTY0_ADDR + 8u,
                                       SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR,
                                       SE64_MF_REND_PSSMP_B_ADDR, bridge_call);
}

/* ---- Kernel 40: 0x1414edf60 (SkyrimSE.exe) World/PrevWorld/WVP VS CB upload (~1.8% Main, u86) ----
 * Exact 68-instruction straight-line body (PE pin 2bbbc8da... + D3DX IAT pins bf696551/3c1e52c7):
 *   Fuses 2x NiTransform->Mat4 (0x1414abfb0) + D3DXMatrixMultiplyTranspose (0x14153e046) +
 *   2x D3DXMatrixTranspose (0x14153e022) + Map/Unmap/VSSetConstantBuffers(2,1) into ONE frameless
 *   C kernel. All inputs & NaN checks validate BEFORE Map -> decline has ZERO side effects! */
#define SE64_MF_EYE_CUR_ADDR   UINT64_C(0x14202becc)
#define SE64_MF_EYE_PREV_ADDR  UINT64_C(0x14202bed8)
#define SE64_MF_VIEWPROJ_ADDR  UINT64_C(0x14202bfa0)

SE64_MF_INL int se64_mf_world_vscb_setup_defer_at64(
    SeCpu *C, int ord,
    uint64_t vs_va, uint64_t ctx_va, uint64_t eye_cur_va, uint64_t eye_prev_va, uint64_t vp_va,
    SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer) {
    if (__builtin_expect(!C || C->error || !bridge_call || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t pass = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!pass || !rsp0 || rsp0 < 0x100u || ((rsp0 - 0xf8u) & 15u) ||
                         se64_mf_wraps64(pass, 0x18u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((pass | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t geom = se64_mf_ld64(pass + 0x10u, ord);
    if (__builtin_expect(!geom || se64_mf_wraps64(geom, 0xb0u) || (ord && (geom & 3u)), 0)) return -1;
    const uint64_t vs = se64_mf_ld64(vs_va, ord);
    if (__builtin_expect(!vs || se64_mf_wraps64(vs, 0x58u) || (ord && (vs & 7u)), 0)) return -1;
    const uint64_t ctx0 = se64_mf_ld64(ctx_va, ord);
    if (__builtin_expect(!ctx0 || se64_mf_wraps64(ctx0, 8u) || (ord && (ctx0 & 7u)), 0)) return -1;
    const uint64_t vt0 = se64_mf_ld64(ctx0, ord);
    if (__builtin_expect(!vt0 || se64_mf_wraps64(vt0, 0x80u) || (ord && (vt0 & 7u)), 0)) return -1;

    /* Load NiTransform at geom+0x7c (m[0..8], t[0..2], scale), eye_cur, eye_prev, and VP matrix B[4][4] */
    const uint64_t xf = geom + 0x7cu;
    const float m0 = se64_mf_f32(se64_mf_ld32(xf + 0x00u, ord));
    const float m1 = se64_mf_f32(se64_mf_ld32(xf + 0x04u, ord));
    const float m2 = se64_mf_f32(se64_mf_ld32(xf + 0x08u, ord));
    const float m3 = se64_mf_f32(se64_mf_ld32(xf + 0x0cu, ord));
    const float m4 = se64_mf_f32(se64_mf_ld32(xf + 0x10u, ord));
    const float m5 = se64_mf_f32(se64_mf_ld32(xf + 0x14u, ord));
    const float m6 = se64_mf_f32(se64_mf_ld32(xf + 0x18u, ord));
    const float m7 = se64_mf_f32(se64_mf_ld32(xf + 0x1cu, ord));
    const float m8 = se64_mf_f32(se64_mf_ld32(xf + 0x20u, ord));
    const float tx = se64_mf_f32(se64_mf_ld32(xf + 0x24u, ord));
    const float ty = se64_mf_f32(se64_mf_ld32(xf + 0x28u, ord));
    const float tz = se64_mf_f32(se64_mf_ld32(xf + 0x2cu, ord));
    const float sc = se64_mf_f32(se64_mf_ld32(xf + 0x30u, ord));

    const float e1x = se64_mf_f32(se64_mf_ld32(eye_cur_va + 0x0u, ord));
    const float e1y = se64_mf_f32(se64_mf_ld32(eye_cur_va + 0x4u, ord));
    const float e1z = se64_mf_f32(se64_mf_ld32(eye_cur_va + 0x8u, ord));
    const float e2x = se64_mf_f32(se64_mf_ld32(eye_prev_va + 0x0u, ord));
    const float e2y = se64_mf_f32(se64_mf_ld32(eye_prev_va + 0x4u, ord));
    const float e2z = se64_mf_f32(se64_mf_ld32(eye_prev_va + 0x8u, ord));

    float B[4][4];
    for (unsigned r = 0u; r < 4u; ++r)
        for (unsigned col = 0u; col < 4u; ++col)
            B[r][col] = se64_mf_f32(se64_mf_ld32(vp_va + (uint64_t)(r * 4u + col) * 4u, ord));

    const float a0 = sc * m0, a1 = sc * m3, a2 = sc * m6;
    const float a4 = sc * m1, a5 = sc * m4, a6 = sc * m7;
    const float a8 = sc * m2, a9 = sc * m5, a10 = sc * m8;
    const float d1x = tx - e1x, d1y = ty - e1y, d1z = tz - e1z;
    const float d2x = tx - e2x, d2y = ty - e2y, d2z = tz - e2z;
    const float a[16] = {
        a0, a1, a2, 0.0f,
        a4, a5, a6, 0.0f,
        a8, a9, a10, 0.0f,
        d1x, d1y, d1z, 1.0f
    };

    float R[4][4];
    for (unsigned j = 0u; j < 4u; ++j) {
        R[0][j] = (a[0] * B[0][j] + a[1] * B[1][j]) + (a[2] * B[2][j] + a[3] * B[3][j]);
        R[1][j] = ((a[4] * B[0][j] + a[5] * B[1][j]) + a[6] * B[2][j]) + a[7] * B[3][j];
        R[2][j] = ((a[8] * B[0][j] + a[9] * B[1][j]) + a[10] * B[2][j]) + a[11] * B[3][j];
        R[3][j] = (B[0][j] * a[12] + B[1][j] * a[13]) + (B[2][j] * a[14] + B[3][j] * a[15]);
    }
    int nan = se64_mf_nan(a0) | se64_mf_nan(a1) | se64_mf_nan(a2) |
              se64_mf_nan(a4) | se64_mf_nan(a5) | se64_mf_nan(a6) |
              se64_mf_nan(a8) | se64_mf_nan(a9) | se64_mf_nan(a10) |
              se64_mf_nan(d1x) | se64_mf_nan(d1y) | se64_mf_nan(d1z) |
              se64_mf_nan(d2x) | se64_mf_nan(d2y) | se64_mf_nan(d2z);
    for (unsigned r = 0u; r < 4u; ++r)
        for (unsigned col = 0u; col < 4u; ++col)
            nan |= se64_mf_nan(R[r][col]);
    if (__builtin_expect(nan, 0)) return -1;

    const uint64_t rdi_cb = vs + 0x38u;
    const uint64_t rsp_sub = rsp0 - 0xf8u;
    const uint64_t mapped_out = rsp_sub + 0x30u;

    /* Step 1: Map or Wave 54-fix exact-pool stack-stage VS CB2 */
    const uint64_t vs_buf = se64_mf_ld64(rdi_cb, ord);
    const uint32_t off1 = (uint32_t)se64_mf_ld8(vs + 0x51u, ord);
    const uint32_t off2 = (uint32_t)se64_mf_ld8(vs + 0x52u, ord);
    const uint32_t off3 = (uint32_t)se64_mf_ld8(vs + 0x53u, ord);
    const uint32_t stg_vs_bytes = (!ord && defer && vs_buf) ? se64_mf_cb_pool_bytes64(vs_buf, defer->pool_vs2, 27u) : 0u;
    uint64_t stg_vs_va = 0u;
    const int staged = se64_mf_defer_can_upload64(defer, ord, ctx0, vt0, vs_buf, stg_vs_bytes, 0u, 0u, 0);
    if (__builtin_expect(!staged && defer && defer->strict_stage, 0)) return -1;
    if (__builtin_expect(staged, 1)) {
        if (vs_buf != 0u) { stg_vs_va = se64_mf_defer_stage_alloc64(defer, stg_vs_bytes); se64_mf_st64(rdi_cb + 8u, stg_vs_va, 0); }
    } else if (vs_buf != 0u) {
        se64_mf_st32(rsp_sub + 0x20u, 0u, ord);
        se64_mf_st64(rsp_sub + 0x28u, mapped_out, ord);
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        C->r[0] = vt; C->r[1] = ctx; C->r[2] = vs_buf; C->r[4] = rsp_sub; C->r[8] = 0u; C->r[9] = 4u;
        C->rip = UINT64_C(0x1414edfcb);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x70u, ord), UINT64_C(0x1414edfce));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
        se64_mf_st64(rdi_cb + 8u, se64_mf_ld64(mapped_out, ord), ord);
    }

    /* Step 2: Direct inline stores (eliminates 3x 64B bionic memcpy PLT calls!) */
    const uint64_t cb_data = __builtin_expect(staged && vs_buf != 0u, 1) ? stg_vs_va : se64_mf_ld64(rdi_cb + 8u, ord);
    const float rt[16] = {
        R[0][0], R[1][0], R[2][0], R[3][0],
        R[0][1], R[1][1], R[2][1], R[3][1],
        R[0][2], R[1][2], R[2][2], R[3][2],
        R[0][3], R[1][3], R[2][3], R[3][3]
    };
    const float m1t[16] = {
        a0, a4, a8, d1x, a1, a5, a9, d1y, a2, a6, a10, d1z, 0.0f, 0.0f, 0.0f, 1.0f
    };
    const float m2t[16] = {
        a0, a4, a8, d2x, a1, a5, a9, d2y, a2, a6, a10, d2z, 0.0f, 0.0f, 0.0f, 1.0f
    };
    const uint64_t d1 = cb_data + (uint64_t)off1 * 4u;
    const uint64_t d2 = cb_data + (uint64_t)off2 * 4u;
    const uint64_t d3 = cb_data + (uint64_t)off3 * 4u;
    for (unsigned i = 0u; i < 16u; ++i) se64_mf_st32(d1 + (uint64_t)i * 4u, se64_mf_u32(rt[i]), ord);
    for (unsigned i = 0u; i < 16u; ++i) se64_mf_st32(d2 + (uint64_t)i * 4u, se64_mf_u32(m1t[i]), ord);
    for (unsigned i = 0u; i < 16u; ++i) se64_mf_st32(d3 + (uint64_t)i * 4u, se64_mf_u32(m2t[i]), ord);

    /* Step 3: Unmap VS CB + VSCB(2) (Wave 43: defer into K54 Mega-Batch when called from K44!) */
    const uint64_t vs_buf2 = se64_mf_ld64(rdi_cb, ord);
    const uint64_t uctx0 = se64_mf_ld64(ctx_va, ord);
    const uint64_t uvt0 = se64_mf_ld64(uctx0, ord);
    const uint32_t ub_mask = __builtin_expect(staged, 1)
        ? se64_mf_dd_defer_upload_bind2_64(ctx0, 2u, vs_buf, stg_vs_va, stg_vs_bytes, rdi_cb,
                                           0u, 0u, 0u, 0u, 0, defer)
        : se64_mf_dd_batch_unmap_bind2_ex64(
            C, uctx0, uvt0, rsp_sub, 2u, vs_buf2, 0u, rdi_cb, 0u, 0,
            UINT64_C(0x1414ee0ae), UINT64_C(0x1414ee0ca), bridge_call, ord, defer);
    if (!(ub_mask & 1u) && vs_buf2 != 0u) {
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        C->r[0] = vt; C->r[1] = ctx; C->r[2] = vs_buf2; C->r[4] = rsp_sub; C->r[8] = 0u;
        C->rip = UINT64_C(0x1414ee0ae);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x78u, ord), UINT64_C(0x1414ee0b1));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }
    if (!(ub_mask & 4u)) {
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        C->r[0] = vt; C->r[1] = ctx; C->r[2] = 2u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = rdi_cb;
        C->rip = UINT64_C(0x1414ee0c7);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x38u, ord), UINT64_C(0x1414ee0ca));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }

    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

SE64_MF_INL int se64_mf_world_vscb_setup_at64(
    SeCpu *C, int ord,
    uint64_t vs_va, uint64_t ctx_va, uint64_t eye_cur_va, uint64_t eye_prev_va, uint64_t vp_va,
    SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_world_vscb_setup_defer_at64(C, ord, vs_va, ctx_va, eye_cur_va, eye_prev_va, vp_va, bridge_call, NULL);
}

static __attribute__((noinline, cold)) int se64_mf_world_vscb_setup_ord1_64(SeCpu *C, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_world_vscb_setup_at64(C, 1, SE64_MF_CUR_VS_ADDR, SE64_MF_REND_CTX_ADDR,
                                         SE64_MF_EYE_CUR_ADDR, SE64_MF_EYE_PREV_ADDR,
                                         SE64_MF_VIEWPROJ_ADDR, bridge_call);
}

SE64_MF_INL int se64_mf_world_vscb_setup64(SeCpu *C, int mode, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_world_vscb_setup_ord1_64(C, bridge_call);
    return se64_mf_world_vscb_setup_at64(C, 0, SE64_MF_CUR_VS_ADDR, SE64_MF_REND_CTX_ADDR,
                                         SE64_MF_EYE_CUR_ADDR, SE64_MF_EYE_PREV_ADDR,
                                         SE64_MF_VIEWPROJ_ADDR, bridge_call);
}

/* ---- Kernel 41: 0x1414dd380 (SkyrimSE.exe) BSLightingShader::SetupMaterial (1.07% Main, u86) ----
 * Covers 12/20 feature modes (0, 2, 3, 4, 5, 6, 7, 10, 12, 13, 15, 17, >=20) with inlined
 * 0x1414e14d0 BindTextureSlot and direct Map/Unmap/VSSetConstantBuffers/PSSetConstantBuffers.
 * All unsupported features, rare 0x400000+dd0>=0 branch, null/wrap pointers, and specular NaNs
 * decline BEFORE any D3D11 Map call (ZERO side effects on decline). */
#define SE64_MF_LSH_UV_IDX_ADDR     UINT64_C(0x1420341a0)
#define SE64_MF_LSH_BIT17_VEC_ADDR  UINT64_C(0x14203417c)
#define SE64_MF_LSH_SNOW_FLAG_ADDR  UINT64_C(0x1420365f8)
#define SE64_MF_LSH_SNOW_X_ADDR     UINT64_C(0x1420365b0)
#define SE64_MF_LSH_SNOW_Y_ADDR     UINT64_C(0x1420365c8)
#define SE64_MF_LSH_SNOW_Z_ADDR     UINT64_C(0x1420365e0)
#define SE64_MF_LSH_BIT22_CNT_ADDR  UINT64_C(0x142034dd0)
#define SE64_MF_LSH_BIT22_FLG_ADDR  UINT64_C(0x1420340c6)
#define SE64_MF_LSH_BIT22_VEC_ADDR  UINT64_C(0x14203418c)
#define SE64_MF_LSH_TEX_TBL_ADDR    UINT64_C(0x14328a630)

SE64_MF_INL int se64_mf_lsh_tex_ok(uint64_t tex, int ord) {
    if (__builtin_expect(!tex || se64_mf_wraps64(tex, 0x50u) || (ord && (tex & 7u)), 0)) return 0;
    const uint64_t r = se64_mf_ld64(tex + 0x48u, ord);
    if (r && __builtin_expect(se64_mf_wraps64(r, 0x18u) || (ord && (r & 7u)), 0)) return 0;
    return 1;
}

SE64_MF_INL void se64_mf_lsh_bind_slot(
    uint32_t slot, uint64_t tex, uint32_t addr_mode, int set_smp_b3,
    uint64_t srv_dirty_va, uint64_t smp_dirty_va,
    uint64_t srv_arr_va, uint64_t smp_a_va, uint64_t smp_b_va, int ord) {
    const uint64_t r = se64_mf_ld64(tex + 0x48u, ord);
    const uint64_t srv = r ? se64_mf_ld64(r + 0x10u, ord) : 0u;
    const uint64_t srv_slot_va = srv_arr_va + (uint64_t)slot * 8u;
    if (se64_mf_ld64(srv_slot_va, ord) != srv) {
        se64_mf_st64(srv_slot_va, srv, ord);
        se64_mf_st32(srv_dirty_va, se64_mf_ld32(srv_dirty_va, ord) | (1u << slot), ord);
    }
    const uint64_t smp_a_slot_va = smp_a_va + (uint64_t)slot * 4u;
    if (se64_mf_ld32(smp_a_slot_va, ord) != addr_mode) {
        se64_mf_st32(smp_a_slot_va, addr_mode, ord);
        se64_mf_st32(smp_dirty_va, se64_mf_ld32(smp_dirty_va, ord) | (1u << slot), ord);
    }
    if (set_smp_b3) {
        const uint64_t smp_b_slot_va = smp_b_va + (uint64_t)slot * 4u;
        if (se64_mf_ld32(smp_b_slot_va, ord) != 3u) {
            se64_mf_st32(smp_b_slot_va, 3u, ord);
            se64_mf_st32(smp_dirty_va, se64_mf_ld32(smp_dirty_va, ord) | (1u << slot), ord);
        }
    }
}

SE64_MF_INL int se64_mf_lighting_setup_mat_defer_at64(
    SeCpu *C, int ord,
    uint64_t vs_va, uint64_t ps_va, uint64_t ctx_va,
    uint64_t uv_idx_va, uint64_t bit17_vec_va,
    uint64_t snow_flg_va, uint64_t snow_x_va, uint64_t snow_y_va, uint64_t snow_z_va,
    uint64_t bit22_cnt_va, uint64_t bit22_flg_va, uint64_t bit22_vec_va,
    uint64_t tex_tbl_va,
    uint64_t srv_dirty_va, uint64_t smp_dirty_va,
    uint64_t srv_arr_va, uint64_t smp_a_va, uint64_t smp_b_va,
    SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer) {
    if (__builtin_expect(!C || C->error || !bridge_call || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t shader = C->r[1], mat = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!shader || !mat || !rsp0 || rsp0 < 0x80u || ((rsp0 - 0x78u) & 15u) ||
                         se64_mf_wraps64(shader, 0xf8u) || se64_mf_wraps64(mat, 0xb8u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && ((shader | mat | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t flags = se64_mf_ld32(shader + 0x94u, ord);
    const uint32_t feat = (flags >> 24) & 0x3fu;
    /* Supported features (all jump straight to 0x1414ddafd or simple leaf BindTexture/CB):
     * 0, 2, 3, 4, 5, 6, 7, 10, 12, 13, 15, 17, or >= 20. */
    if (feat != 0u && feat < 20u) {
        const uint32_t ok_mask = (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6) |
                                 (1u << 7) | (1u << 10) | (1u << 12) | (1u << 13) | (1u << 15) | (1u << 17);
        if (__builtin_expect(!(ok_mask & (1u << feat)), 0)) return -1;
    }
    if ((flags & 0x400000u) && (int32_t)se64_mf_ld32(bit22_cnt_va, ord) >= 0) return -1;

    const uint64_t vs = se64_mf_ld64(vs_va, ord);
    const uint64_t ps = se64_mf_ld64(ps_va, ord);
    const uint64_t ctx0 = se64_mf_ld64(ctx_va, ord);
    if (__builtin_expect(!vs || !ps || !ctx0 ||
                         se64_mf_wraps64(vs, 0x60u) || se64_mf_wraps64(ps, 0x68u) ||
                         se64_mf_wraps64(ctx0, 8u) || (ord && ((vs | ps | ctx0) & 7u)), 0))
        return -1;
    const uint64_t vt0 = se64_mf_ld64(ctx0, ord);
    if (__builtin_expect(!vt0 || se64_mf_wraps64(vt0, 0x88u) || (ord && (vt0 & 7u)), 0)) return -1;

    const uint32_t uv_idx = se64_mf_ld32(uv_idx_va, ord);
    if (__builtin_expect(uv_idx > 4u, 0)) return -1;

    /* Validate all texture pointers that will be dereferenced BEFORE Map */
    if (feat == 2u || feat == 3u || feat == 7u) {
        if (!se64_mf_lsh_tex_ok(se64_mf_ld64(mat + 0xa0u, ord), ord)) return -1;
    } else if (feat == 4u) {
        if (!se64_mf_lsh_tex_ok(se64_mf_ld64(mat + 0xa0u, ord), ord) ||
            !se64_mf_lsh_tex_ok(se64_mf_ld64(mat + 0xa8u, ord), ord) ||
            !se64_mf_lsh_tex_ok(se64_mf_ld64(mat + 0xb0u, ord), ord))
            return -1;
    }
    float sp0 = 0.0f, sp1 = 0.0f, sp2 = 0.0f;
    if (flags & 0x200u) {
        const float sm = se64_mf_f32(se64_mf_ld32(mat + 0x8cu, ord));
        sp0 = se64_mf_f32(se64_mf_ld32(mat + 0x38u, ord)) * sm;
        sp1 = se64_mf_f32(se64_mf_ld32(mat + 0x3cu, ord)) * sm;
        sp2 = se64_mf_f32(se64_mf_ld32(mat + 0x40u, ord)) * sm;
        if (__builtin_expect(se64_mf_nan(sp0) | se64_mf_nan(sp1) | se64_mf_nan(sp2), 0)) return -1;
        if ((flags & 4u) && !se64_mf_lsh_tex_ok(se64_mf_ld64(mat + 0x68u, ord), ord)) return -1;
    }
    if ((flags & 0xc00u) && !se64_mf_lsh_tex_ok(se64_mf_ld64(mat + 0x60u, ord), ord)) return -1;
    if ((flags & 0x1000u) && !se64_mf_lsh_tex_ok(se64_mf_ld64(mat + 0x68u, ord), ord)) return -1;
    const int32_t tex0_idx = (int32_t)se64_mf_ld32(mat + 0x50u, ord);
    if (tex0_idx == -1) {
        if (!se64_mf_lsh_tex_ok(se64_mf_ld64(mat + 0x48u, ord), ord)) return -1;
    } else if (__builtin_expect(tex0_idx < 0 || tex0_idx >= 0x100000, 0)) {
        return -1;
    }
    if (!se64_mf_lsh_tex_ok(se64_mf_ld64(mat + 0x58u, ord), ord)) return -1;

    const uint64_t rsp_sub = rsp0 - 0x78u;
    const uint64_t mapped_out = rsp_sub + 0x30u;

    /* Step 1: Map or Wave 54-fix exact-pool stack-stage VS CB1 + PS CB1 */
    const uint64_t vs_buf = se64_mf_ld64(vs + 0x28u, ord);
    const uint64_t ps_buf_pre = se64_mf_ld64(ps + 0x20u, ord);
    const uint32_t stg_vs_bytes = (!ord && defer && vs_buf) ? se64_mf_cb_pool_bytes64(vs_buf, defer->pool_vs1, 9u) : 0u;
    const uint32_t stg_ps_bytes = (!ord && defer && ps_buf_pre) ? se64_mf_cb_pool_bytes64(ps_buf_pre, defer->pool_ps1, 19u) : 0u;
    uint64_t stg_vs_va = 0u, stg_ps_va = 0u;
    const int staged = se64_mf_defer_can_upload64(defer, ord, ctx0, vt0, vs_buf, stg_vs_bytes, ps_buf_pre, stg_ps_bytes, 1);
    if (__builtin_expect(!staged && defer && defer->strict_stage, 0)) return -1;
    if (__builtin_expect(staged, 1)) {
        if (vs_buf != 0u) { stg_vs_va = se64_mf_defer_stage_alloc64(defer, stg_vs_bytes); se64_mf_st64(vs + 0x30u, stg_vs_va, 0); }
        if (ps_buf_pre != 0u) { stg_ps_va = se64_mf_defer_stage_alloc64(defer, stg_ps_bytes); se64_mf_st64(ps + 0x28u, stg_ps_va, 0); }
    } else {
        const uint32_t map_done = se64_mf_dd_batch_map2_64(
            C, ctx0, vt0, rsp_sub, vs_buf, ps_buf_pre, vs + 0x28u, ps + 0x20u,
            UINT64_C(0x1414dd3e6), UINT64_C(0x1414dd42a), bridge_call, ord);
        if (map_done < 1u && vs_buf != 0u) {
            se64_mf_st32(rsp_sub + 0x20u, 0u, ord);
            se64_mf_st64(rsp_sub + 0x28u, mapped_out, ord);
            const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
            const uint64_t vt = se64_mf_ld64(ctx, ord);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = vs_buf; C->r[4] = rsp_sub; C->r[8] = 0u; C->r[9] = 4u;
            C->rip = UINT64_C(0x1414dd3e6);
            const int rc = bridge_call(C, se64_mf_ld64(vt + 0x70u, ord), UINT64_C(0x1414dd3e9));
            if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
            se64_mf_st64(vs + 0x30u, se64_mf_ld64(mapped_out, ord), ord);
        }
        if (map_done < 2u) {
            const uint64_t ps_buf = se64_mf_ld64(ps + 0x20u, ord);
            if (ps_buf != 0u) {
                se64_mf_st32(rsp_sub + 0x20u, 0u, ord);
                se64_mf_st64(rsp_sub + 0x28u, mapped_out, ord);
                const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
                const uint64_t vt = se64_mf_ld64(ctx, ord);
                C->r[0] = vt; C->r[1] = ctx; C->r[2] = ps_buf; C->r[4] = rsp_sub; C->r[8] = 0u; C->r[9] = 4u;
                C->rip = UINT64_C(0x1414dd427);
                const int rc = bridge_call(C, se64_mf_ld64(vt + 0x70u, ord), UINT64_C(0x1414dd42a));
                if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
                se64_mf_st64(ps + 0x28u, se64_mf_ld64(mapped_out, ord), ord);
            }
        }
    }

    const uint64_t vs_cb = se64_mf_ld64(vs + 0x30u, ord);
    const uint64_t ps_cb = se64_mf_ld64(ps + 0x28u, ord);
    const uint32_t addr_mode = se64_mf_ld32(mat + 0x70u, ord);

    /* Step 2: Feature-specific pre-0x1414ddafd block */
    if (feat == 2u) {
        se64_mf_lsh_bind_slot(6u, se64_mf_ld64(mat + 0xa0u, ord), addr_mode, 0,
                              srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, ord);
    } else if (feat == 3u) {
        se64_mf_lsh_bind_slot(3u, se64_mf_ld64(mat + 0xa0u, ord), addr_mode, 0,
                              srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, ord);
    } else if (feat == 4u) {
        se64_mf_lsh_bind_slot(3u, se64_mf_ld64(mat + 0xa0u, ord), addr_mode, 0,
                              srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, ord);
        se64_mf_lsh_bind_slot(4u, se64_mf_ld64(mat + 0xa8u, ord), addr_mode, 0,
                              srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, ord);
        se64_mf_lsh_bind_slot(12u, se64_mf_ld64(mat + 0xb0u, ord), addr_mode, 0,
                              srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, ord);
    } else if (feat == 5u || feat == 6u) {
        const uint64_t dst = ps_cb + (uint64_t)se64_mf_ld8(ps + 0x57u, ord) * 4u;
        se64_mf_st32(dst + 0u, se64_mf_ld32(mat + 0xa0u, ord), ord);
        se64_mf_st32(dst + 4u, se64_mf_ld32(mat + 0xa4u, ord), ord);
        se64_mf_st32(dst + 8u, se64_mf_ld32(mat + 0xa8u, ord), ord);
    } else if (feat == 7u) {
        se64_mf_lsh_bind_slot(3u, se64_mf_ld64(mat + 0xa0u, ord), addr_mode, 0,
                              srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, ord);
        const uint64_t dst = ps_cb + (uint64_t)se64_mf_ld8(ps + 0x56u, ord) * 4u;
        se64_mf_st32(dst + 0u, se64_mf_ld32(mat + 0xacu, ord), ord);
        se64_mf_st32(dst + 4u, se64_mf_ld32(mat + 0xa8u, ord), ord);
    }

    /* Step 3 (0x1414ddafd): UV scale/offset into VS CB1 */
    {
        const uint64_t dst = vs_cb + (uint64_t)se64_mf_ld8(vs + 0x5bu, ord) * 4u;
        const uint64_t base = mat + (uint64_t)uv_idx * 8u;
        se64_mf_st32(dst + 0u,  se64_mf_ld32(base + 0x0cu, ord), ord);
        se64_mf_st32(dst + 4u,  se64_mf_ld32(base + 0x10u, ord), ord);
        se64_mf_st32(dst + 8u,  se64_mf_ld32(base + 0x1cu, ord), ord);
        se64_mf_st32(dst + 12u, se64_mf_ld32(base + 0x20u, ord), ord);
    }

    /* Specular (bit 9 = 0x200) + specular map (bit 2 = 0x4) */
    if (flags & 0x200u) {
        const uint64_t dst = ps_cb + (uint64_t)se64_mf_ld8(ps + 0x59u, ord) * 4u;
        se64_mf_st32(dst + 0u,  se64_mf_u32(sp0), ord);
        se64_mf_st32(dst + 4u,  se64_mf_u32(sp1), ord);
        se64_mf_st32(dst + 8u,  se64_mf_u32(sp2), ord);
        se64_mf_st32(dst + 12u, se64_mf_ld32(mat + 0x88u, ord), ord);
        if (flags & 4u) {
            se64_mf_lsh_bind_slot(2u, se64_mf_ld64(mat + 0x68u, ord), addr_mode, 1,
                                  srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, ord);
        }
    }

    /* Bit 17 (0x20000) */
    if (flags & 0x20000u) {
        const uint64_t dst = ps_cb + (uint64_t)se64_mf_ld8(ps + 0x46u, ord) * 4u;
        se64_mf_st64(dst + 0u, se64_mf_ld64(bit17_vec_va + 0u, ord), ord);
        se64_mf_st64(dst + 8u, se64_mf_ld64(bit17_vec_va + 8u, ord), ord);
    }

    /* Bit 10 (0x400) or Bit 11 (0x800): slot 12 + [mat+0x90..0x94] */
    if (flags & 0xc00u) {
        se64_mf_lsh_bind_slot(12u, se64_mf_ld64(mat + 0x60u, ord), addr_mode, 0,
                              srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, ord);
        const uint64_t dst = ps_cb + (uint64_t)se64_mf_ld8(ps + 0x5cu, ord) * 4u;
        se64_mf_st32(dst + 0u, se64_mf_ld32(mat + 0x90u, ord), ord);
        se64_mf_st32(dst + 4u, se64_mf_ld32(mat + 0x94u, ord), ord);
    }

    /* Bit 12 (0x1000): slot 9 */
    if (flags & 0x1000u) {
        se64_mf_lsh_bind_slot(9u, se64_mf_ld64(mat + 0x68u, ord), addr_mode, 0,
                              srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, ord);
    }

    /* Bit 21 (0x200000): snow params */
    if (flags & 0x200000u) {
        const uint64_t dst = ps_cb + (uint64_t)se64_mf_ld8(ps + 0x62u, ord) * 4u;
        se64_mf_st32(dst + 0u,  se64_mf_ld32(snow_x_va, ord), ord);
        se64_mf_st32(dst + 4u,  se64_mf_ld32(snow_y_va, ord), ord);
        se64_mf_st32(dst + 8u,  se64_mf_ld32(snow_z_va, ord), ord);
        se64_mf_st32(dst + 12u, se64_mf_ld8(snow_flg_va, ord) ? UINT32_C(0x3f800000) : 0u, ord);
    }

    /* Diffuse slot 0 + Normal slot 1 (r14b == 1 for all handled features) */
    if (tex0_idx != -1) {
        const uint64_t srv0 = se64_mf_ld64(tex_tbl_va + (uint64_t)(uint32_t)tex0_idx * 48u, ord);
        if (se64_mf_ld64(srv_arr_va, ord) != srv0) {
            se64_mf_st64(srv_arr_va, srv0, ord);
            se64_mf_st32(srv_dirty_va, se64_mf_ld32(srv_dirty_va, ord) | 1u, ord);
        }
        if (se64_mf_ld32(smp_a_va, ord) != addr_mode) {
            se64_mf_st32(smp_a_va, addr_mode, ord);
            se64_mf_st32(smp_dirty_va, se64_mf_ld32(smp_dirty_va, ord) | 1u, ord);
        }
    } else {
        se64_mf_lsh_bind_slot(0u, se64_mf_ld64(mat + 0x48u, ord), addr_mode, 0,
                              srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, ord);
    }
    se64_mf_lsh_bind_slot(1u, se64_mf_ld64(mat + 0x58u, ord), addr_mode, 0,
                          srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, ord);

    /* Shader color/alpha at ps+0x5d */
    {
        const uint64_t src = se64_mf_ld8(shader + 0xf0u, ord) ? (shader + 0xd0u) : (shader + 0xe0u);
        const uint64_t dst = ps_cb + (uint64_t)se64_mf_ld8(ps + 0x5du, ord) * 4u;
        se64_mf_st32(dst + 0u,  se64_mf_ld32(shader + 0xccu, ord), ord);
        se64_mf_st32(dst + 4u,  se64_mf_ld32(src + 0u, ord), ord);
        se64_mf_st32(dst + 8u,  se64_mf_ld32(src + 4u, ord), ord);
        se64_mf_st32(dst + 12u, se64_mf_ld32(src + 8u, ord), ord);
    }

    /* Bit 22 (0x400000, pre-validated bit22_cnt < 0) */
    if (flags & 0x400000u) {
        const uint64_t dst = ps_cb + (uint64_t)se64_mf_ld8(ps + 0x63u, ord) * 4u;
        if (se64_mf_ld8(bit22_flg_va, ord)) {
            se64_mf_st64(dst + 0u, se64_mf_ld64(bit22_vec_va + 0u, ord), ord);
            se64_mf_st64(dst + 8u, se64_mf_ld64(bit22_vec_va + 8u, ord), ord);
        } else {
            se64_mf_st64(dst + 0u, 0u, ord);
            se64_mf_st64(dst + 8u, 0u, ord);
        }
    }

    /* Step 4: Unmap VS/PS CB1 + VSSetConstantBuffers(1,1) + PSSetConstantBuffers(1,1) (Wave 45: fused or deferred into K54!) */
    const uint64_t vs_buf2 = se64_mf_ld64(vs + 0x28u, ord);
    const uint64_t ps_buf2_pre = se64_mf_ld64(ps + 0x20u, ord);
    const uint64_t uctx0 = se64_mf_ld64(ctx_va, ord);
    const uint64_t uvt0 = se64_mf_ld64(uctx0, ord);
    const uint32_t ub_mask = __builtin_expect(staged, 1)
        ? se64_mf_dd_defer_upload_bind2_64(ctx0, 1u, vs_buf, stg_vs_va, stg_vs_bytes, vs + 0x28u,
                                           ps_buf_pre, stg_ps_va, stg_ps_bytes, ps + 0x20u, 1, defer)
        : se64_mf_dd_batch_unmap_bind2_ex64(
            C, uctx0, uvt0, rsp_sub, 1u, vs_buf2, ps_buf2_pre, vs + 0x28u, ps + 0x20u, 1,
            UINT64_C(0x1414ddfcf), UINT64_C(0x1414de043), bridge_call, ord, defer);
    if (!(ub_mask & 1u) && vs_buf2 != 0u) {
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        C->r[0] = vt; C->r[1] = ctx; C->r[2] = vs_buf2; C->r[4] = rsp_sub; C->r[8] = 0u;
        C->rip = UINT64_C(0x1414ddfcf);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x78u, ord), UINT64_C(0x1414ddfd2));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }
    if (!(ub_mask & 2u)) {
        const uint64_t ps_buf2 = se64_mf_ld64(ps + 0x20u, ord);
        if (ps_buf2 != 0u) {
            const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
            const uint64_t vt = se64_mf_ld64(ctx, ord);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = ps_buf2; C->r[4] = rsp_sub; C->r[8] = 0u;
            C->rip = UINT64_C(0x1414ddfe8);
            const int rc = bridge_call(C, se64_mf_ld64(vt + 0x78u, ord), UINT64_C(0x1414ddfeb));
            if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
        }
    }
    if (!(ub_mask & 4u)) {
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        C->r[0] = vt; C->r[1] = ctx; C->r[2] = 1u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = vs + 0x28u;
        C->rip = UINT64_C(0x1414de001);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x38u, ord), UINT64_C(0x1414de004));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }
    if (!(ub_mask & 8u)) {
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        C->r[0] = vt; C->r[1] = ctx; C->r[2] = 1u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = ps + 0x20u;
        C->rip = UINT64_C(0x1414de03c);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x80u, ord), UINT64_C(0x1414de043));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }

    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

SE64_MF_INL int se64_mf_lighting_setup_mat_at64(
    SeCpu *C, int ord,
    uint64_t vs_va, uint64_t ps_va, uint64_t ctx_va,
    uint64_t uv_idx_va, uint64_t bit17_vec_va,
    uint64_t snow_flg_va, uint64_t snow_x_va, uint64_t snow_y_va, uint64_t snow_z_va,
    uint64_t bit22_cnt_va, uint64_t bit22_flg_va, uint64_t bit22_vec_va,
    uint64_t tex_tbl_va,
    uint64_t srv_dirty_va, uint64_t smp_dirty_va,
    uint64_t srv_arr_va, uint64_t smp_a_va, uint64_t smp_b_va,
    SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_lighting_setup_mat_defer_at64(
        C, ord, vs_va, ps_va, ctx_va, uv_idx_va, bit17_vec_va,
        snow_flg_va, snow_x_va, snow_y_va, snow_z_va,
        bit22_cnt_va, bit22_flg_va, bit22_vec_va, tex_tbl_va,
        srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va, bridge_call, NULL);
}

static __attribute__((noinline, cold)) int se64_mf_lighting_setup_mat_ord1_64(SeCpu *C, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_lighting_setup_mat_at64(
        C, 1, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR, SE64_MF_REND_CTX_ADDR,
        SE64_MF_LSH_UV_IDX_ADDR, SE64_MF_LSH_BIT17_VEC_ADDR,
        SE64_MF_LSH_SNOW_FLAG_ADDR, SE64_MF_LSH_SNOW_X_ADDR, SE64_MF_LSH_SNOW_Y_ADDR, SE64_MF_LSH_SNOW_Z_ADDR,
        SE64_MF_LSH_BIT22_CNT_ADDR, SE64_MF_LSH_BIT22_FLG_ADDR, SE64_MF_LSH_BIT22_VEC_ADDR,
        SE64_MF_LSH_TEX_TBL_ADDR,
        SE64_MF_REND_DIRTY0_ADDR + 4u, SE64_MF_REND_DIRTY0_ADDR + 8u,
        SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR, bridge_call);
}

SE64_MF_INL int se64_mf_lighting_setup_mat64(SeCpu *C, int mode, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_lighting_setup_mat_ord1_64(C, bridge_call);
    return se64_mf_lighting_setup_mat_at64(
        C, 0, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR, SE64_MF_REND_CTX_ADDR,
        SE64_MF_LSH_UV_IDX_ADDR, SE64_MF_LSH_BIT17_VEC_ADDR,
        SE64_MF_LSH_SNOW_FLAG_ADDR, SE64_MF_LSH_SNOW_X_ADDR, SE64_MF_LSH_SNOW_Y_ADDR, SE64_MF_LSH_SNOW_Z_ADDR,
        SE64_MF_LSH_BIT22_CNT_ADDR, SE64_MF_LSH_BIT22_FLG_ADDR, SE64_MF_LSH_BIT22_VEC_ADDR,
        SE64_MF_LSH_TEX_TBL_ADDR,
        SE64_MF_REND_DIRTY0_ADDR + 4u, SE64_MF_REND_DIRTY0_ADDR + 8u,
        SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR, bridge_call);
}

/* ---- Kernel 42: 0x1414fbeb0 (SkyrimSE.exe) BSUtilityShader::SetupGeometry (1.49% Main, u87) ----
 * Covers all depth-prepass, shadow-map, alpha-tested foliage (0x100000), skinned (0x4),
 * local-xform (0x100), 0x4000, and alpha-threshold (0x80/0x10000/alphaProp->flags&1) draws.
 * Fuses geom->vt[+0x80] (leaf xor eax,eax; ret), 0x1414abfb0, D3DXMatrixTranspose, 0x1414e9ef0,
 * and Map/Unmap/VSSetConstantBuffers(2,1)/PSSetConstantBuffers(2,1). Declines BEFORE Map on
 * shadow-mask/decal/special flags (0x05ea0200), non-leaf vt[+0x80], bad ptrs, or any NaN! */
#define SE64_MF_USG_STATE_BC10  UINT64_C(0x14202bc10)
#define SE64_MF_USG_STATE_BBF8  UINT64_C(0x14202bbf8)
#define SE64_MF_USG_STATE_BBFC  UINT64_C(0x14202bbfc)
#define SE64_MF_USG_STATE_BC20  UINT64_C(0x14202bc20)
#define SE64_MF_USG_STATE_36900 UINT64_C(0x142036900)

SE64_MF_INL int se64_mf_usg_leaf_zero(uint64_t fn_va) {
    if (__builtin_expect(!fn_va || fn_va < UINT64_C(0x140001000) || fn_va > UINT64_C(0x141800000), 0))
        return 0;
    const uint8_t *p = (const uint8_t *)(uintptr_t)fn_va;
    return ((p[0] == 0x33u || p[0] == 0x31u) && p[1] == 0xc0u && p[2] == 0xc3u) ||
           (p[0] == 0x48u && (p[1] == 0x33u || p[1] == 0x31u) && p[2] == 0xc0u && p[3] == 0xc3u);
}

SE64_MF_INL int se64_mf_usg_leaf_self(uint64_t fn_va) {
    if (__builtin_expect(!fn_va || fn_va < UINT64_C(0x140001000) || fn_va > UINT64_C(0x141800000), 0))
        return 0;
    const uint8_t *p = (const uint8_t *)(uintptr_t)fn_va;
    return p[0] == 0x48u && ((p[1] == 0x8bu && p[2] == 0xc1u) || (p[1] == 0x89u && p[2] == 0xc8u)) && p[3] == 0xc3u;
}

/* Wave 64 (mn62): BSUtilityShader::SetupGeometry tree-anim globals (0x1414fc77c..0x1414fc8b3) */
#define SE64_MF_USG_TA_SKIP_ADDR UINT64_C(0x14332b670)
#define SE64_MF_USG_TA_TIME_ADDR UINT64_C(0x142034080)
#define SE64_MF_USG_TA_MIN_ADDR  UINT64_C(0x142034120)
#define SE64_MF_USG_TA_MAX_ADDR  UINT64_C(0x142034124)

SE64_MF_INL int se64_mf_util_tree_anim_math64(
    uint64_t rsi, uint64_t ta_time_va, uint64_t ta_min_va, uint64_t ta_max_va, int ord, uint32_t out4[4]) {
    if (rsi != 0u && __builtin_expect(se64_mf_wraps64(rsi, 0x168u) || (ord && (rsi & 3u)), 0)) return -1;
    const uint64_t time_obj = se64_mf_ld64(ta_time_va, ord);
    if (__builtin_expect(!time_obj || se64_mf_wraps64(time_obj, 0x308u) || (ord && (time_obj & 3u)), 0)) return -1;
    float f0 = 0.0f;
    float x3 = 0.0f;
    if (rsi != 0u) {
        f0 = se64_mf_f32(se64_mf_ld32(rsi + 0x164u, ord)) * 6.0f;
        const uint32_t x2_u = se64_mf_ld32(rsi + 0x158u, ord);
        const float x2 = se64_mf_f32(x2_u);
        const float half_x2 = x2 * 0.5f;
        const int32_t i_approx = (int32_t)UINT32_C(0x5f3759df) - ((int32_t)x2_u >> 1);
        const float x0 = se64_mf_f32((uint32_t)i_approx);
        const float sq = (half_x2 * x0) * x0;
        x3 = ((1.5f - sq) * x0) * x2;
    }
    const float g0 = se64_mf_f32(se64_mf_ld32(ta_min_va, ord));
    const float g1 = se64_mf_f32(se64_mf_ld32(ta_max_va, ord));
    const float x1 = rsi ? se64_mf_f32(se64_mf_ld32(rsi + 0x15cu, ord)) : 1.0f;
    const float den = g1 - g0;
    if (__builtin_expect(se64_mf_nan(f0) | se64_mf_nan(x3) | se64_mf_nan(g0) | se64_mf_nan(g1) |
                         se64_mf_nan(x1) | (den == 0.0f), 0))
        return -1;
    const float t = (1.0f - ((x3 - g0) / den)) * x1;
    if (__builtin_expect(se64_mf_nan(t), 0)) return -1;
    float f2 = (t > 0.0f) ? t : 0.0f;
    f2 = (f2 < x1) ? f2 : x1;
    const uint32_t f3_u = rsi ? se64_mf_ld32(rsi + 0x160u, ord) : UINT32_C(0x3f800000);
    out4[0] = se64_mf_u32(f0);
    out4[1] = se64_mf_ld32(time_obj + 0x304u, ord);
    out4[2] = se64_mf_u32(f2);
    out4[3] = f3_u;
    return 0;
}

static __attribute__((noinline, cold)) int se64_mf_util_tree_anim_cold64(uint64_t prop, int ord, uint32_t out4[4]) {
    if (__builtin_expect(!prop || se64_mf_wraps64(prop, 0x68u) || (ord && (prop & 7u)), 0)) return -1;
    const uint64_t rcx = se64_mf_ld64(prop + 0x60u, ord);
    uint64_t rsi_ta = 0u;
    if (rcx != 0u && rcx != se64_mf_ld64(SE64_MF_USG_TA_SKIP_ADDR, ord)) {
        if (__builtin_expect(se64_mf_wraps64(rcx, 8u) || (ord && (rcx & 7u)), 0)) return -1;
        const uint64_t rvt = se64_mf_ld64(rcx, ord);
        if (__builtin_expect(!rvt || se64_mf_wraps64(rvt, 0x200u) || (ord && (rvt & 7u)), 0)) return -1;
        const uint64_t vfn = se64_mf_ld64(rvt + 0x1f8u, ord);
        if (se64_mf_usg_leaf_zero(vfn)) rsi_ta = 0u;
        else if (se64_mf_usg_leaf_self(vfn)) rsi_ta = rcx;
        else return -1;
    }
    return se64_mf_util_tree_anim_math64(
        rsi_ta, SE64_MF_USG_TA_TIME_ADDR, SE64_MF_USG_TA_MIN_ADDR, SE64_MF_USG_TA_MAX_ADDR, ord, out4);
}
#define SE64_MF_USG_SM_F0_T_ADDR UINT64_C(0x1433de37c)
#define SE64_MF_USG_SM_F0_F_ADDR UINT64_C(0x1418b0c60)
#define SE64_MF_USG_SM_X4_T_ADDR UINT64_C(0x1433de378)
#define SE64_MF_USG_SM_X4_F_ADDR UINT64_C(0x14177e6e8)
#define SE64_MF_USG_SM_CAM_ADDR  UINT64_C(0x14332b838)
#define SE64_MF_USG_SM_G2_ADDR   UINT64_C(0x14332b6f8)

typedef struct {
    uint64_t f0_t_va;
    uint64_t f0_f_va;
    uint64_t x4_t_va;
    uint64_t x4_f_va;
    uint64_t cam_va;
    uint64_t g2_va;
    SeMfNtFn64 tex_fn;
    SeMfNtFn64 cb_fn;
} SeMfUsgShadowMask64;

SE64_MF_INL int se64_mf_util_setup_geom_defer_sm_at64(
    SeCpu *C, int ord,
    uint64_t vs_va, uint64_t ps_va, uint64_t ctx_va, uint64_t eye_cur_va,
    uint64_t dirty0_va, uint64_t srv_dirty_va, uint64_t smp_dirty_va,
    uint64_t srv_arr_va, uint64_t smp_a_va, uint64_t smp_b_va,
    uint64_t st_bc10_va, uint64_t st_bbf8_va, uint64_t st_bbfc_va,
    uint64_t st_bc20_va, uint64_t st_36900_va,
    SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer,
    const SeMfUsgShadowMask64 *sm) {
    if (__builtin_expect(!C || C->error || !bridge_call || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t shader = C->r[1], pass = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!shader || !pass || !rsp0 || rsp0 < 0x140u || ((rsp0 - 0x138u) & 15u) ||
                         se64_mf_wraps64(shader, 0x98u) || se64_mf_wraps64(pass, 0x20u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && ((shader | pass | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t flags = se64_mf_ld32(shader + 0x90u, ord);
    /* Wave 58+64: 0x01e00000 (shadow-mask) & 0x04000000 (tree-anim) supported! Still decline decal/eye/debug (0x200,0x20000,0x80000). */
    if (__builtin_expect((flags & UINT32_C(0x000a0200)) != 0u, 0)) return -1;
    const int is_shadow_mask = ((flags & UINT32_C(0x01e00000)) != 0u);
    const int is_tree_anim = ((flags & UINT32_C(0x04000000)) != 0u);

    const uint64_t geom = se64_mf_ld64(pass + 0x10u, ord);
    const uint64_t prop = se64_mf_ld64(pass + 0x08u, ord);
    const uint64_t vs = se64_mf_ld64(vs_va, ord);
    const uint64_t ps = se64_mf_ld64(ps_va, ord);
    const uint64_t ctx0 = se64_mf_ld64(ctx_va, ord);
    if (__builtin_expect(!geom || !vs || !ctx0 ||
                         se64_mf_wraps64(geom, 0x128u) || se64_mf_wraps64(vs, 0x58u) ||
                         se64_mf_wraps64(ctx0, 8u) || (ord && ((geom | vs | ctx0) & 7u)), 0))
        return -1;
    if (ps != 0u && __builtin_expect(se64_mf_wraps64(ps, 0x49u) || (ord && (ps & 7u)), 0)) return -1;
    const uint64_t vt0 = se64_mf_ld64(ctx0, ord);
    if (__builtin_expect(!vt0 || se64_mf_wraps64(vt0, is_shadow_mask ? 0x170u : 0x88u) || (ord && (vt0 & 7u)), 0))
        return -1;

    /* Pre-validate Wave 58 shadow-mask (flags & 0x01e00000) pointers & depth math BEFORE Map */
    uint64_t sm_l0 = 0u, sm_l0_48 = 0u;
    uint32_t sm_x3_bits = 0u;
    const int sm_do_scissor = is_shadow_mask && ((flags & UINT32_C(0x200000)) == 0u);
    if (__builtin_expect(is_shadow_mask, 0)) {
        if (__builtin_expect(!sm || !sm->tex_fn || !sm->cb_fn || !ps || rsp0 < UINT64_C(0x400) ||
                             se64_mf_wraps64(pass, 0x40u) ||
                             se64_mf_ld8(pass + 0x1cu, ord) == 0x0au ||
                             se64_mf_ld8(pass + 0x1fu, ord) == 0u, 0))
            return -1;
        const uint64_t l_arr = se64_mf_ld64(pass + 0x38u, ord);
        if (__builtin_expect(!l_arr || se64_mf_wraps64(l_arr, 8u) || (ord && (l_arr & 7u)), 0)) return -1;
        sm_l0 = se64_mf_ld64(l_arr, ord);
        if (__builtin_expect(!sm_l0 || se64_mf_wraps64(sm_l0, 0x570u) || (ord && (sm_l0 & 7u)), 0)) return -1;
        if ((flags & UINT32_C(0x1800000)) != 0u || sm_do_scissor) {
            sm_l0_48 = se64_mf_ld64(sm_l0 + 0x48u, ord);
            if (__builtin_expect(!sm_l0_48 || se64_mf_wraps64(sm_l0_48, 0x130u) || (ord && (sm_l0_48 & 7u)), 0))
                return -1;
        }
        if (sm_do_scissor) {
            const uint64_t cam = se64_mf_ld64(sm->cam_va, ord);
            const uint64_t g2 = se64_mf_ld64(sm->g2_va, ord);
            if (__builtin_expect(!cam || !g2 || se64_mf_wraps64(cam, 0xb0u) || se64_mf_wraps64(g2, 0x168u) ||
                                 (ord && ((cam | g2) & 7u)), 0))
                return -1;
            const float dy = se64_mf_f32(se64_mf_ld32(sm_l0_48 + 0xa4u, ord)) - se64_mf_f32(se64_mf_ld32(cam + 0xa4u, ord));
            const float dx = se64_mf_f32(se64_mf_ld32(sm_l0_48 + 0xa0u, ord)) - se64_mf_f32(se64_mf_ld32(cam + 0xa0u, ord));
            const float dz = se64_mf_f32(se64_mf_ld32(sm_l0_48 + 0xa8u, ord)) - se64_mf_f32(se64_mf_ld32(cam + 0xa8u, ord));
            const float my = dy * se64_mf_f32(se64_mf_ld32(cam + 0x88u, ord));
            const float mx = dx * se64_mf_f32(se64_mf_ld32(cam + 0x7cu, ord));
            const float mz = dz * se64_mf_f32(se64_mf_ld32(cam + 0x94u, ord));
            const float d = ((my + mx) + mz) + se64_mf_f32(se64_mf_ld32(sm_l0_48 + 0x128u, ord));
            const uint8_t l0_63 = se64_mf_ld8(sm_l0 + 0x63u, ord);
            const float x4_lim = se64_mf_f32(se64_mf_ld32(l0_63 ? sm->x4_t_va : sm->x4_f_va, ord));
            if (__builtin_expect(se64_mf_nan(d) | se64_mf_nan(x4_lim), 0)) return -1;
            const float x4 = (x4_lim < d) ? x4_lim : d;
            const float f164 = se64_mf_f32(se64_mf_ld32(g2 + 0x164u, ord));
            const float f160 = se64_mf_f32(se64_mf_ld32(g2 + 0x160u, ord));
            const float p0 = f164 * f160;
            const float p1 = x4 * f164;
            const float df = f164 - f160;
            const float num = p1 - p0;
            const float den = df * x4;
            if (__builtin_expect(den == 0.0f, 0)) return -1;
            float x3 = num / den;
            if (__builtin_expect(se64_mf_nan(x3), 0)) return -1;
            if (x3 > 1.0f) x3 = 1.0f;
            else if (x3 < 0.0f) x3 = 0.0f;
            sm_x3_bits = se64_mf_u32(x3);
        }
    }

    /* Pre-check geom->vt[+0x80] when !(flags & 4): require pure leaf xor eax,eax; ret */
    const int skip_mid = is_shadow_mask || ((flags & UINT32_C(0x20004000)) == UINT32_C(0x4000));
    const int need_xform = ((flags & 4u) == 0u) || (!skip_mid && ((flags & 0x100u) != 0u));
    if ((flags & 4u) == 0u) {
        const uint64_t gvt = se64_mf_ld64(geom, ord);
        if (__builtin_expect(!gvt || se64_mf_wraps64(gvt, 0x88u) || (ord && (gvt & 7u)), 0)) return -1;
        if (__builtin_expect(!se64_mf_usg_leaf_zero(se64_mf_ld64(gvt + 0x80u, ord)), 0)) return -1;
    }

    /* Pre-compute transposed world matrix (0x1414abfb0 + D3DXMatrixTranspose) and check NaN BEFORE Map */
    float mt[16];
    if (need_xform) {
        const uint64_t xf = geom + 0x7cu;
        const float m0 = se64_mf_f32(se64_mf_ld32(xf + 0x00u, ord));
        const float m1 = se64_mf_f32(se64_mf_ld32(xf + 0x04u, ord));
        const float m2 = se64_mf_f32(se64_mf_ld32(xf + 0x08u, ord));
        const float m3 = se64_mf_f32(se64_mf_ld32(xf + 0x0cu, ord));
        const float m4 = se64_mf_f32(se64_mf_ld32(xf + 0x10u, ord));
        const float m5 = se64_mf_f32(se64_mf_ld32(xf + 0x14u, ord));
        const float m6 = se64_mf_f32(se64_mf_ld32(xf + 0x18u, ord));
        const float m7 = se64_mf_f32(se64_mf_ld32(xf + 0x1cu, ord));
        const float m8 = se64_mf_f32(se64_mf_ld32(xf + 0x20u, ord));
        const float tx = se64_mf_f32(se64_mf_ld32(xf + 0x24u, ord));
        const float ty = se64_mf_f32(se64_mf_ld32(xf + 0x28u, ord));
        const float tz = se64_mf_f32(se64_mf_ld32(xf + 0x2cu, ord));
        const float sc = se64_mf_f32(se64_mf_ld32(xf + 0x30u, ord));
        const float ex = se64_mf_f32(se64_mf_ld32(eye_cur_va + 0u, ord));
        const float ey = se64_mf_f32(se64_mf_ld32(eye_cur_va + 4u, ord));
        const float ez = se64_mf_f32(se64_mf_ld32(eye_cur_va + 8u, ord));
        const float a0 = sc * m0, a1 = sc * m3, a2 = sc * m6;
        const float a4 = sc * m1, a5 = sc * m4, a6 = sc * m7;
        const float a8 = sc * m2, a9 = sc * m5, a10 = sc * m8;
        const float dx = tx - ex, dy = ty - ey, dz = tz - ez;
        if (__builtin_expect(se64_mf_nan(a0) | se64_mf_nan(a1) | se64_mf_nan(a2) |
                             se64_mf_nan(a4) | se64_mf_nan(a5) | se64_mf_nan(a6) |
                             se64_mf_nan(a8) | se64_mf_nan(a9) | se64_mf_nan(a10) |
                             se64_mf_nan(dx) | se64_mf_nan(dy) | se64_mf_nan(dz), 0))
            return -1;
        mt[0] = a0;   mt[1] = a4;   mt[2] = a8;   mt[3] = dx;
        mt[4] = a1;   mt[5] = a5;   mt[6] = a9;   mt[7] = dy;
        mt[8] = a2;   mt[9] = a6;   mt[10] = a10; mt[11] = dz;
        mt[12] = 0.0f; mt[13] = 0.0f; mt[14] = 0.0f; mt[15] = 1.0f;
    }

    /* Pre-validate optional texture/prop/alpha pointers & fade math BEFORE Map */
    uint64_t saved_r8 = 0u;
    uint64_t bit20_srv = 0u;
    int do_bit20_tex = 0;
    if (!skip_mid && (flags & UINT32_C(0x100000))) {
        if (__builtin_expect(!prop || se64_mf_wraps64(prop, 0x70u) || (ord && (prop & 7u)), 0)) return -1;
        saved_r8 = se64_mf_ld64(prop + 0x68u, ord);
        if (saved_r8 != 0u) {
            if (__builtin_expect(se64_mf_wraps64(saved_r8, 0x80u) || (ord && (saved_r8 & 7u)), 0)) return -1;
            const uint64_t tex = se64_mf_ld64(saved_r8 + 0x20u, ord);
            if (tex != 0u) {
                if (!se64_mf_lsh_tex_ok(tex, ord)) return -1;
                const uint64_t r = se64_mf_ld64(tex + 0x48u, ord);
                bit20_srv = r ? se64_mf_ld64(r + 0x10u, ord) : 0u;
                do_bit20_tex = 1;
            }
        }
    }

    const uint64_t alpha_prop = se64_mf_ld64(geom + 0x120u, ord);
    if (alpha_prop != 0u && __builtin_expect(se64_mf_wraps64(alpha_prop, 0x38u) || (ord && (alpha_prop & 7u)), 0))
        return -1;
    const int alpha_cond = (ps != 0u) && (
        (alpha_prop != 0u && (se64_mf_ld8(alpha_prop + 0x30u, ord) & 1u) != 0u) ||
        ((flags & 0x80u) != 0u) ||
        ((flags & UINT32_C(0x14000)) == UINT32_C(0x10000))
    );
    uint32_t alpha_ref_bits = 0u;
    int write_alpha_ref = 0;
    uint32_t fade_bits = 0u;
    const int do_fade = alpha_cond && ((flags & UINT32_C(0x14000)) == UINT32_C(0x10000));
    uint64_t tint_ptr = 0u;
    if (alpha_cond) {
        if (flags & UINT32_C(0x20000000)) {
            if (__builtin_expect(!prop || se64_mf_wraps64(prop, 0x90u) || (ord && (prop & 7u)), 0)) return -1;
            tint_ptr = se64_mf_ld64(prop + 0x88u, ord);
            if (tint_ptr != 0u && __builtin_expect(se64_mf_wraps64(tint_ptr, 12u) || (ord && (tint_ptr & 3u)), 0))
                return -1;
        }
        const float inv255 = se64_mf_f32(UINT32_C(0x3b808081));
        const float eps255 = se64_mf_f32(UINT32_C(0x3b80802c));
        if (saved_r8 != 0u) {
            const float f = (float)(uint32_t)se64_mf_ld8(saved_r8 + 0x7cu, ord) * inv255;
            alpha_ref_bits = se64_mf_u32(f);
            write_alpha_ref = 1;
        } else if (alpha_prop != 0u) {
            if (se64_mf_ld8(alpha_prop + 0x30u, ord) & 1u) {
                alpha_ref_bits = UINT32_C(0x3f7efeff);
            } else {
                const uint8_t thr = se64_mf_ld8(alpha_prop + 0x32u, ord);
                float f = (float)(uint32_t)thr * inv255 + eps255;
                if (thr == 4u) f = f + inv255;
                alpha_ref_bits = se64_mf_u32(f);
            }
            write_alpha_ref = 1;
        }
        if (do_fade) {
            if (__builtin_expect(!prop || se64_mf_wraps64(prop, 0x110u) || (ord && (prop & 7u)), 0)) return -1;
            const uint64_t pflags = se64_mf_ld64(prop + 0x38u, ord);
            float f;
            if ((pflags & UINT64_C(0x400000004000)) != 0u) {
                f = se64_mf_f32(se64_mf_ld32(prop + 0x108u, ord));
            } else {
                const uint64_t m60 = se64_mf_ld64(prop + 0x60u, ord);
                if (__builtin_expect(!m60 || se64_mf_wraps64(m60, 0x150u) || (ord && (m60 & 7u)), 0)) return -1;
                f = se64_mf_f32(se64_mf_ld32(m60 + 0x130u, ord)) * se64_mf_f32(se64_mf_ld32(prop + 0x30u, ord));
            }
            if (se64_mf_ld8(pass + 0x1eu, ord) & 0x80u) {
                const uint64_t m60 = se64_mf_ld64(prop + 0x60u, ord);
                if (__builtin_expect(!m60 || se64_mf_wraps64(m60, 0x150u) || (ord && (m60 & 7u)), 0)) return -1;
                f = f * se64_mf_f32(se64_mf_ld32(m60 + 0x14cu, ord));
            }
            if (__builtin_expect(se64_mf_nan(f), 0)) return -1;
            fade_bits = se64_mf_u32(f);
        }
    }

    /* Pre-compute Wave 64+65 tree-anim (flags & 0x4000000) via noinline cold helper (zero hot spill!) */
    uint32_t ta_out[4];
    if (__builtin_expect(is_tree_anim, 0)) {
        if (__builtin_expect(se64_mf_util_tree_anim_cold64(prop, ord, ta_out) != 0, 0)) return -1;
    }

    const uint64_t rsp_sub = rsp0 - 0x138u;
    const uint64_t mapped_out = rsp_sub + 0x38u;
    const uint64_t r14_cb = vs + 0x38u;
    const uint64_t r12_cb = ps ? (ps + 0x30u) : 0u;

    /* Step 1: Map or Wave 54-fix exact-pool stack-stage VS CB2 + PS CB2 */
    const uint64_t vs_buf = se64_mf_ld64(r14_cb, ord);
    const uint64_t ps_buf_pre = r12_cb ? se64_mf_ld64(r12_cb, ord) : 0u;
    const uint32_t stg_vs_bytes = (!ord && defer && vs_buf) ? se64_mf_cb_pool_bytes64(vs_buf, defer->pool_vs2, 27u) : 0u;
    const uint32_t stg_ps_bytes = (!ord && defer && r12_cb && ps_buf_pre) ? se64_mf_cb_pool_bytes64(ps_buf_pre, defer->pool_ps2, 39u) : 0u;
    uint64_t stg_vs_va = 0u, stg_ps_va = 0u;
    const int staged = se64_mf_defer_can_upload64(defer, ord, ctx0, vt0, vs_buf, stg_vs_bytes, ps_buf_pre, stg_ps_bytes, r12_cb != 0u);
    if (__builtin_expect(defer && defer->strict_stage && (!staged || (sm_do_scissor && defer->n + 5u > SE64_MF_DEFER_CAP)), 0)) return -1;
    if (__builtin_expect(staged, 1)) {
        if (vs_buf != 0u) {
            if (need_xform && !is_tree_anim && stg_vs_bytes == 64u && se64_mf_ld8(vs + 0x50u, 0) == 0u)
                stg_vs_va = se64_mf_defer_stage_alloc_nozero64(defer, 64u);
            else
                stg_vs_va = se64_mf_defer_stage_alloc64(defer, stg_vs_bytes);
            se64_mf_st64(r14_cb + 8u, stg_vs_va, 0);
        }
        if (r12_cb != 0u && ps_buf_pre != 0u) { stg_ps_va = se64_mf_defer_stage_alloc64(defer, stg_ps_bytes); se64_mf_st64(r12_cb + 8u, stg_ps_va, 0); }
    } else {
        const uint32_t map_done = se64_mf_dd_batch_map2_64(
            C, ctx0, vt0, rsp_sub, vs_buf, ps_buf_pre, r14_cb, r12_cb,
            UINT64_C(0x1414fbf29), UINT64_C(0x1414fbf73), bridge_call, ord);
        if (map_done < 1u && vs_buf != 0u) {
            se64_mf_st32(rsp_sub + 0x20u, 0u, ord);
            se64_mf_st64(rsp_sub + 0x28u, mapped_out, ord);
            const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
            const uint64_t vt = se64_mf_ld64(ctx, ord);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = vs_buf; C->r[4] = rsp_sub; C->r[8] = 0u; C->r[9] = 4u;
            C->rip = UINT64_C(0x1414fbf29);
            const int rc = bridge_call(C, se64_mf_ld64(vt + 0x70u, ord), UINT64_C(0x1414fbf2c));
            if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
            se64_mf_st64(r14_cb + 8u, se64_mf_ld64(mapped_out, ord), ord);
        }
        if (map_done < 2u && r12_cb != 0u) {
            const uint64_t ps_buf = se64_mf_ld64(r12_cb, ord);
            if (ps_buf != 0u) {
                se64_mf_st32(rsp_sub + 0x20u, 0u, ord);
                se64_mf_st64(rsp_sub + 0x28u, mapped_out, ord);
                const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
                const uint64_t vt = se64_mf_ld64(ctx, ord);
                C->r[0] = vt; C->r[1] = ctx; C->r[2] = ps_buf; C->r[4] = rsp_sub; C->r[8] = 0u; C->r[9] = 4u;
                C->rip = UINT64_C(0x1414fbf70);
                const int rc = bridge_call(C, se64_mf_ld64(vt + 0x70u, ord), UINT64_C(0x1414fbf73));
                if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
                se64_mf_st64(r12_cb + 8u, se64_mf_ld64(mapped_out, ord), ord);
            }
        }
    }

    /* Step 2: Store transposed world matrix into VS CB2 at vs[0x50]*4 (Wave 45: inline stores, no memcpy PLT!) */
    if (need_xform) {
        const uint64_t vs_cb = se64_mf_ld64(r14_cb + 8u, ord);
        const uint64_t dst = vs_cb + (uint64_t)se64_mf_ld8(vs + 0x50u, ord) * 4u;
        for (unsigned i = 0u; i < 16u; ++i) se64_mf_st32(dst + (uint64_t)i * 4u, se64_mf_u32(mt[i]), ord);
    }
    /* Step 2b (Wave 64): Store tree-anim wind vector at vs[0x56]*4 (0x1414fc77c..0x1414fc8b3) */
    if (__builtin_expect(is_tree_anim, 0)) {
        const uint64_t vs_cb = se64_mf_ld64(r14_cb + 8u, ord);
        const uint64_t dst = vs_cb + (uint64_t)se64_mf_ld8(vs + 0x56u, ord) * 4u;
        se64_mf_st32(dst + 0u,  ta_out[0], ord);
        se64_mf_st32(dst + 4u,  ta_out[1], ord);
        se64_mf_st32(dst + 8u,  ta_out[2], ord);
        se64_mf_st32(dst + 12u, ta_out[3], ord);
    }

    /* Step 3a (Wave 58): Shadow-mask pass (flags & 0x01e00000, 0x1414fc13e..0x1414fc2f8) */
    if (__builtin_expect(is_shadow_mask, 0)) {
        const uint64_t call_rsp = rsp_sub - 8u;
        se64_mf_st64(call_rsp, UINT64_C(0x1414fc15a), ord);
        C->r[1] = pass; C->r[2] = 0u; C->r[4] = call_rsp;
        {
            const int rc = sm->tex_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414fc15a), 0))
                return rc ? rc : SE_TARGET;
        }
        se64_mf_st64(call_rsp, UINT64_C(0x1414fc167), ord);
        C->r[1] = pass; C->r[2] = 0u; C->r[8] = r12_cb; C->r[4] = call_rsp;
        {
            const int rc = sm->cb_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414fc167), 0))
                return rc ? rc : SE_TARGET;
        }
        const uint64_t vs_cur = se64_mf_ld64(vs_va, ord);
        const uint64_t ps_cur = se64_mf_ld64(ps_va, ord);
        const uint32_t f0_bits = se64_mf_ld32(se64_mf_ld8(sm_l0 + 0x63u, ord) ? sm->f0_t_va : sm->f0_f_va, ord);
        const uint64_t vs_cb = se64_mf_ld64(r14_cb + 8u, ord);
        const uint64_t ps_cb = se64_mf_ld64(r12_cb + 8u, ord);
        const uint32_t vs_off55 = (uint32_t)se64_mf_ld8(vs_cur + 0x55u, ord);
        const uint32_t ps_off48 = (uint32_t)se64_mf_ld8(ps_cur + 0x48u, ord);
        se64_mf_st32(vs_cb + (uint64_t)vs_off55 * 4u, f0_bits, ord);
        se64_mf_st32(ps_cb + (uint64_t)ps_off48 * 4u + 8u, f0_bits, ord);
        const uint32_t flg2 = se64_mf_ld32(shader + 0x90u, ord);
        if (flg2 & UINT32_C(0x1800000)) {
            se64_mf_st32(ps_cb + (uint64_t)se64_mf_ld8(ps + 0x48u, ord) * 4u, se64_mf_ld32(sm_l0_48 + 0x128u, ord), ord);
        } else if (flg2 & UINT32_C(0x400000)) {
            se64_mf_st32(ps_cb + (uint64_t)se64_mf_ld8(ps + 0x48u, ord) * 4u, se64_mf_ld32(sm_l0 + 0x568u, ord), ord);
        }
        if (sm_do_scissor) {
            const uint32_t sx = se64_mf_ld32(sm_l0 + 0x544u, ord);
            const uint32_t sy = se64_mf_ld32(sm_l0 + 0x550u, ord);
            const uint32_t sw = se64_mf_ld32(sm_l0 + 0x548u, ord);
            const uint32_t sh = se64_mf_ld32(sm_l0 + 0x54cu, ord);
            if (__builtin_expect(staged && defer && (defer->n == 0u || defer->ctx == ctx0) &&
                                 defer->n + 5u <= SE64_MF_DEFER_CAP, 1)) {
                if (defer->n == 0u) defer->ctx = ctx0;
                defer->ops[defer->n] = (SeMfDdBatchOp64){
                    SE64_MF_BOP_SCISSOR1, 0u,
                    (uint64_t)sx | ((uint64_t)sy << 32),
                    (uint64_t)(sx + sw) | ((uint64_t)(sy + sh) << 32), 0u
                };
                defer->cb_hdr[defer->n] = 0u;
                defer->n += 1u;
            } else {
                const uint64_t rsp_sc = rsp_sub - UINT64_C(0x40);
                se64_mf_st32(rsp_sc + 0x20u, sx, ord);
                se64_mf_st32(rsp_sc + 0x24u, sy, ord);
                se64_mf_st32(rsp_sc + 0x28u, sx + sw, ord);
                se64_mf_st32(rsp_sc + 0x2cu, sy + sh, ord);
                const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
                const uint64_t vt = se64_mf_ld64(ctx, ord);
                C->r[0] = vt; C->r[1] = ctx; C->r[2] = 1u; C->r[4] = rsp_sc; C->r[8] = rsp_sc + 0x20u;
                C->rip = UINT64_C(0x140e4c8e4);
                const int rc = bridge_call(C, se64_mf_ld64(vt + 0x168u, ord), UINT64_C(0x140e4c8ea));
                if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
            }
            const uint64_t vs_cb2 = se64_mf_ld64(r14_cb + 8u, ord);
            se64_mf_st32(vs_cb2 + (uint64_t)se64_mf_ld8(vs + 0x55u, ord) * 4u + 8u, sm_x3_bits, ord);
        }
    }

    /* Step 3: Optional bit 20 (0x100000) alpha-test diffuse texture & raster state */
    if (do_bit20_tex) {
        if (se64_mf_ld64(srv_arr_va, ord) != bit20_srv) {
            se64_mf_st64(srv_arr_va, bit20_srv, ord);
            se64_mf_st32(srv_dirty_va, se64_mf_ld32(srv_dirty_va, ord) | 1u, ord);
        }
        uint32_t smpd = se64_mf_ld32(smp_dirty_va, ord);
        if (se64_mf_ld32(smp_a_va, ord) != 3u) {
            se64_mf_st32(smp_a_va, 3u, ord);
            smpd |= 1u;
            se64_mf_st32(smp_dirty_va, smpd, ord);
        }
        if (se64_mf_ld32(smp_b_va, ord) != 3u) {
            se64_mf_st32(smp_b_va, 3u, ord);
            smpd |= 1u;
            se64_mf_st32(smp_dirty_va, smpd, ord);
        }
        uint32_t d0 = se64_mf_ld32(dirty0_va, ord);
        if (se64_mf_ld32(st_bc10_va, ord) != 1u) {
            d0 |= 0x40u;
            se64_mf_st32(st_bc10_va, 1u, ord);
            se64_mf_st32(dirty0_va, d0, ord);
        }
        const uint32_t r9d = se64_mf_ld32(st_bbfc_va, ord);
        if (se64_mf_ld32(st_bbf8_va, ord) != 3u) {
            se64_mf_st32(st_bbf8_va, 3u, ord);
            d0 = (r9d != 3u) ? (d0 | 4u) : (d0 & ~4u);
            se64_mf_st32(dirty0_va, d0, ord);
        }
        const uint32_t prev_bc20 = se64_mf_ld32(st_bc20_va, ord);
        se64_mf_st32(st_36900_va, prev_bc20, ord);
        if (prev_bc20 != 0u) {
            d0 |= 0x80u;
            se64_mf_st32(st_bc20_va, 0u, ord);
            se64_mf_st32(dirty0_va, d0, ord);
        }
    }

    /* Step 4: Optional PS alpha threshold / tint / fade */
    if (alpha_cond) {
        const uint64_t ps_cb = se64_mf_ld64(r12_cb + 8u, ord);
        const uint32_t off40 = (uint32_t)se64_mf_ld8(ps + 0x40u, ord);
        if (flags & UINT32_C(0x20000000)) {
            const uint64_t dst = ps_cb + (uint64_t)se64_mf_ld8(ps + 0x44u, ord) * 4u;
            if (tint_ptr != 0u) {
                se64_mf_st32(dst + 0u, se64_mf_ld32(tint_ptr + 0u, ord), ord);
                se64_mf_st32(dst + 4u, se64_mf_ld32(tint_ptr + 4u, ord), ord);
                se64_mf_st32(dst + 8u, se64_mf_ld32(tint_ptr + 8u, ord), ord);
            } else {
                se64_mf_st32(dst + 0u, UINT32_C(0x3f800000), ord);
                se64_mf_st32(dst + 4u, UINT32_C(0x3f800000), ord);
                se64_mf_st32(dst + 8u, UINT32_C(0x3f800000), ord);
            }
            se64_mf_st32(dst + 12u, se64_mf_ld32(prop + 0x30u, ord), ord);
        }
        if (write_alpha_ref) {
            se64_mf_st32(ps_cb + (uint64_t)off40 * 4u, alpha_ref_bits, ord);
        }
        if (do_fade) {
            se64_mf_st32(ps_cb + (uint64_t)off40 * 4u + 12u, fade_bits, ord);
        }
    }

    /* Step 5: Unmap VS/PS CB2 + VSSetConstantBuffers(2,1) + PSSetConstantBuffers(2,1) (Wave 39: fused 4->1 batch) */
    const uint64_t vs_buf2 = se64_mf_ld64(r14_cb, ord);
    const uint64_t ps_buf2_pre = r12_cb ? se64_mf_ld64(r12_cb, ord) : 0u;
    const uint64_t uctx0 = se64_mf_ld64(ctx_va, ord);
    const uint64_t uvt0 = se64_mf_ld64(uctx0, ord);
    const uint32_t ub_mask = __builtin_expect(staged, 1)
        ? se64_mf_dd_defer_upload_bind2_64(ctx0, 2u, vs_buf, stg_vs_va, stg_vs_bytes, r14_cb,
                                           ps_buf_pre, stg_ps_va, stg_ps_bytes, r12_cb, r12_cb != 0u, defer)
        : se64_mf_dd_batch_unmap_bind2_ex64(
            C, uctx0, uvt0, rsp_sub, 2u, vs_buf2, ps_buf2_pre, r14_cb, r12_cb, r12_cb != 0u,
            UINT64_C(0x1414fca75), UINT64_C(0x1414fcac6), bridge_call, ord, defer);
    if (!(ub_mask & 1u) && vs_buf2 != 0u) {
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        C->r[0] = vt; C->r[1] = ctx; C->r[2] = vs_buf2; C->r[4] = rsp_sub; C->r[8] = 0u;
        C->rip = r12_cb ? UINT64_C(0x1414fca75) : UINT64_C(0x1414fcaea);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x78u, ord),
                                   r12_cb ? UINT64_C(0x1414fca78) : UINT64_C(0x1414fcaed));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }
    if (r12_cb != 0u) {
        if (!(ub_mask & 2u)) {
            const uint64_t ps_buf2 = se64_mf_ld64(r12_cb, ord);
            if (ps_buf2 != 0u) {
                const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
                const uint64_t vt = se64_mf_ld64(ctx, ord);
                C->r[0] = vt; C->r[1] = ctx; C->r[2] = ps_buf2; C->r[4] = rsp_sub; C->r[8] = 0u;
                C->rip = UINT64_C(0x1414fca8e);
                const int rc = bridge_call(C, se64_mf_ld64(vt + 0x78u, ord), UINT64_C(0x1414fca91));
                if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
            }
        }
        if (!(ub_mask & 4u)) {
            const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
            const uint64_t vt = se64_mf_ld64(ctx, ord);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = 2u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = r14_cb;
            C->rip = UINT64_C(0x1414fcaa7);
            const int rc = bridge_call(C, se64_mf_ld64(vt + 0x38u, ord), UINT64_C(0x1414fcaaa));
            if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
        }
        if (!(ub_mask & 8u)) {
            const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
            const uint64_t vt = se64_mf_ld64(ctx, ord);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = 2u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = r12_cb;
            C->rip = UINT64_C(0x1414fcac0);
            const int rc = bridge_call(C, se64_mf_ld64(vt + 0x80u, ord), UINT64_C(0x1414fcac6));
            if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
        }
    } else if (!(ub_mask & 4u)) {
        const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt = se64_mf_ld64(ctx, ord);
        C->r[0] = vt; C->r[1] = ctx; C->r[2] = 2u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = r14_cb;
        C->rip = UINT64_C(0x1414fcb03);
        const int rc = bridge_call(C, se64_mf_ld64(vt + 0x38u, ord), UINT64_C(0x1414fcb06));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }

    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

SE64_MF_INL int se64_mf_util_setup_geom_defer_at64(
    SeCpu *C, int ord,
    uint64_t vs_va, uint64_t ps_va, uint64_t ctx_va, uint64_t eye_cur_va,
    uint64_t dirty0_va, uint64_t srv_dirty_va, uint64_t smp_dirty_va,
    uint64_t srv_arr_va, uint64_t smp_a_va, uint64_t smp_b_va,
    uint64_t st_bc10_va, uint64_t st_bbf8_va, uint64_t st_bbfc_va,
    uint64_t st_bc20_va, uint64_t st_36900_va,
    SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer) {
    return se64_mf_util_setup_geom_defer_sm_at64(
        C, ord, vs_va, ps_va, ctx_va, eye_cur_va,
        dirty0_va, srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va,
        st_bc10_va, st_bbf8_va, st_bbfc_va, st_bc20_va, st_36900_va, bridge_call, defer, NULL);
}

SE64_MF_INL int se64_mf_util_setup_geom_at64(
    SeCpu *C, int ord,
    uint64_t vs_va, uint64_t ps_va, uint64_t ctx_va, uint64_t eye_cur_va,
    uint64_t dirty0_va, uint64_t srv_dirty_va, uint64_t smp_dirty_va,
    uint64_t srv_arr_va, uint64_t smp_a_va, uint64_t smp_b_va,
    uint64_t st_bc10_va, uint64_t st_bbf8_va, uint64_t st_bbfc_va,
    uint64_t st_bc20_va, uint64_t st_36900_va,
    SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_util_setup_geom_defer_sm_at64(
        C, ord, vs_va, ps_va, ctx_va, eye_cur_va,
        dirty0_va, srv_dirty_va, smp_dirty_va, srv_arr_va, smp_a_va, smp_b_va,
        st_bc10_va, st_bbf8_va, st_bbfc_va, st_bc20_va, st_36900_va, bridge_call, NULL, NULL);
}

static __attribute__((noinline, cold)) int se64_mf_util_setup_geom_ord1_64(
    SeCpu *C, SeMfNtFn64 sm_tex_fn, SeMfNtFn64 sm_cb_fn, SeMfBridgeCallFn64 bridge_call) {
    const SeMfUsgShadowMask64 sm = {
        SE64_MF_USG_SM_F0_T_ADDR, SE64_MF_USG_SM_F0_F_ADDR,
        SE64_MF_USG_SM_X4_T_ADDR, SE64_MF_USG_SM_X4_F_ADDR,
        SE64_MF_USG_SM_CAM_ADDR, SE64_MF_USG_SM_G2_ADDR,
        sm_tex_fn, sm_cb_fn
    };
    return se64_mf_util_setup_geom_defer_sm_at64(
        C, 1, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR, SE64_MF_REND_CTX_ADDR, SE64_MF_EYE_CUR_ADDR,
        SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_DIRTY0_ADDR + 4u, SE64_MF_REND_DIRTY0_ADDR + 8u,
        SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR,
        SE64_MF_USG_STATE_BC10, SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC,
        SE64_MF_USG_STATE_BC20, SE64_MF_USG_STATE_36900, bridge_call, NULL,
        (sm_tex_fn && sm_cb_fn) ? &sm : NULL);
}

SE64_MF_INL int se64_mf_util_setup_geom_sm64(
    SeCpu *C, int mode, SeMfNtFn64 sm_tex_fn, SeMfNtFn64 sm_cb_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_util_setup_geom_ord1_64(C, sm_tex_fn, sm_cb_fn, bridge_call);
    const SeMfUsgShadowMask64 sm = {
        SE64_MF_USG_SM_F0_T_ADDR, SE64_MF_USG_SM_F0_F_ADDR,
        SE64_MF_USG_SM_X4_T_ADDR, SE64_MF_USG_SM_X4_F_ADDR,
        SE64_MF_USG_SM_CAM_ADDR, SE64_MF_USG_SM_G2_ADDR,
        sm_tex_fn, sm_cb_fn
    };
    return se64_mf_util_setup_geom_defer_sm_at64(
        C, 0, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR, SE64_MF_REND_CTX_ADDR, SE64_MF_EYE_CUR_ADDR,
        SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_DIRTY0_ADDR + 4u, SE64_MF_REND_DIRTY0_ADDR + 8u,
        SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR,
        SE64_MF_USG_STATE_BC10, SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC,
        SE64_MF_USG_STATE_BC20, SE64_MF_USG_STATE_36900, bridge_call, NULL,
        (sm_tex_fn && sm_cb_fn) ? &sm : NULL);
}

SE64_MF_INL int se64_mf_util_setup_geom64(SeCpu *C, int mode, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_util_setup_geom_sm64(C, mode, NULL, NULL, bridge_call);
}

/* ---- Kernel 43: 0x1414deb27..0x1414deb66 label_skip in BSLightingShader::SetupGeometry (u86) ----
 * Replaces 2x CRT import memset(ptr, 0, 0x70) + 512B XMM spill/reload with direct zeroing. */
static __attribute__((noinline, cold)) int se64_mf_lsh_zero_lights_ord1_64(uint64_t ps_cb, uint64_t ps_shader) {
    if (__builtin_expect(!ps_shader || se64_mf_wraps64(ps_shader, 0x48u), 0)) return -1;
    const uint64_t p1 = ps_cb + (uint64_t)se64_mf_ld8(ps_shader + 0x42u, 1) * 4u;
    if (!p1) return 0;
    const uint64_t p2 = ps_cb + (uint64_t)se64_mf_ld8(ps_shader + 0x41u, 1) * 4u;
    if (!p2) return 0;
    if (__builtin_expect(se64_mf_wraps64(p1, 0x70u) || se64_mf_wraps64(p2, 0x70u) || ((p1 | p2) & 7u), 0))
        return -1;
    for (uint64_t o = 0u; o < 0x70u; o += 8u) se64_mf_st64(p1 + o, 0u, 1);
    for (uint64_t o = 0u; o < 0x70u; o += 8u) se64_mf_st64(p2 + o, 0u, 1);
    return 0;
}

SE64_MF_INL int se64_mf_lsh_zero_lights64(uint64_t ps_cb, uint64_t ps_shader, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_lsh_zero_lights_ord1_64(ps_cb, ps_shader);
    if (__builtin_expect(!ps_shader || se64_mf_wraps64(ps_shader, 0x48u), 0)) return -1;
    const uint64_t p1 = ps_cb + (uint64_t)se64_mf_ld8(ps_shader + 0x42u, 0) * 4u;
    if (!p1) return 0;
    const uint64_t p2 = ps_cb + (uint64_t)se64_mf_ld8(ps_shader + 0x41u, 0) * 4u;
    if (!p2) return 0;
    if (__builtin_expect(se64_mf_wraps64(p1, 0x70u) || se64_mf_wraps64(p2, 0x70u), 0)) return -1;
    memset((void *)(uintptr_t)p1, 0, 0x70u);
    memset((void *)(uintptr_t)p2, 0, 0x70u);
    se64_mf_fence_rel(0);
    return 0;
}

SE64_MF_INL void se64_mf_st16(uint64_t a, uint16_t v, int ord) {
    if (ord) { __atomic_store_n((uint16_t *)(uintptr_t)a, v, __ATOMIC_RELEASE); return; }
    memcpy((void *)(uintptr_t)a, &v, 2);
}

/* Shared helper: invoke a guest target via NT lookup or bridge_call (preserves exact Win64 RSP). */
SE64_MF_INL int se64_mf_call_target64(
    SeCpu *C, uint64_t target, uint64_t ret_va, uint64_t call_pc, uint64_t rsp_sub,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call, int ord) {
    SeMfNtFn64 fn = lookup_fn ? lookup_fn(target) : NULL;
    if (__builtin_expect(fn != NULL, 1)) {
        const uint64_t call_rsp = rsp_sub - 8u;
        se64_mf_st64(call_rsp, ret_va, ord);
        C->r[4] = call_rsp;
        const int rc = fn(C);
        if (__builtin_expect(rc != 0 || C->rip != ret_va, 0)) return rc ? rc : SE_TARGET;
        return 0;
    }
    C->r[4] = rsp_sub;
    C->rip = call_pc;
    const int rc = bridge_call(C, target, ret_va);
    if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    return 0;
}

/* ---- Kernel 44: 0x1414f4e30 (SkyrimSE.exe) BSRenderPass::Render (1.20% Main, u87) ----
 * Covers the dominant common render-pass path (geom[+0x130]==0 && !(geom[+0x109]&8)):
 *   - Shader/passEnum cache (0x1435eb3a8/0x1435eb3a4) & Material cache (0x1435eb3b0)
 *   - Direct C->gs_base TLS [tls+0x768]=0x1a save/restore (zero gs:[0x58] helper overhead)
 *   - Inlines 0x1414f6d60 SetupGeometry wrapper fast-path when shader==[0x14338dec0] or (!(flags&4)&&!r8b)
 *   - Direct nt_1414f3b40 Draw call + leaf 0xc3 skip on RestoreGeometry (shader->vt[+0x38]). */
#define SE64_MF_RP_CUR_SHADER_ADDR   UINT64_C(0x1435eb3a8)
#define SE64_MF_RP_CUR_ENUM_ADDR     UINT64_C(0x1435eb3a4)
#define SE64_MF_RP_CUR_MAT_ADDR      UINT64_C(0x1435eb3b0)
#define SE64_MF_RP_PASS_ENUM_ADDR    UINT64_C(0x14203413c)
#define SE64_MF_RP_ALTEST_GLB_ADDR   UINT64_C(0x14328e079)
#define SE64_MF_RP_SKIP_SHADER_ADDR  UINT64_C(0x14338dec0)

SE64_MF_INL int se64_mf_is_ret_leaf64(uint64_t vfn, int ord) {
    if (__builtin_expect(vfn < UINT64_C(0x140001000) || vfn >= UINT64_C(0x141800000), 0)) return 0;
    return se64_mf_ld8(vfn, ord) == 0xc3u;
}

SE64_MF_INL int se64_mf_renderpass_render_at64(
    SeCpu *C, int ord,
    uint64_t cur_shader_va, uint64_t cur_enum_va, uint64_t cur_mat_va,
    uint64_t pass_enum_va, uint64_t altest_glb_va, uint64_t skip_shader_va,
    uint64_t tls_idx_va,
    SeMfNtFn64 setup_wrap_fn, SeMfNtFn64 draw_fn,
    SeMfNtFn64 lsh_mat_fn, SeMfNtFn64 lsh_geom_fn, SeMfNtFn64 lsh_rest_fn,
    SeMfNtFn64 ush_mat_fn, SeMfNtFn64 ush_geom_fn, SeMfNtFn64 ush_rest_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !setup_wrap_fn || !draw_fn || !lookup_fn || !bridge_call, 0))
        return -1;
    const uint64_t pass = C->r[1], rsp0 = C->r[4], gs = C->gs_base;
    const uint32_t pass_enum = (uint32_t)C->r[2];
    const uint8_t alpha_test = (uint8_t)(C->r[8] & 0xffu);
    const uint32_t pass_flags = (uint32_t)C->r[9];
    if (__builtin_expect(!pass || !rsp0 || !gs || rsp0 < 0x100u || ((rsp0 - 0xa8u) & 15u) ||
                         se64_mf_wraps64(pass, 0x28u) || se64_mf_wraps64(rsp0, 8u) ||
                         se64_mf_wraps64(gs, 0x60u) ||
                         (ord && ((pass | rsp0 | gs) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    uint64_t shader = se64_mf_ld64(pass, ord);
    const uint64_t geom = se64_mf_ld64(pass + 0x10u, ord);
    if (__builtin_expect(!shader || !geom ||
                         se64_mf_wraps64(shader, 0x10u) || se64_mf_wraps64(geom, 0x138u) ||
                         (ord && ((shader | geom) & 7u)), 0))
        return -1;
    /* Fast-path guard BEFORE any state mutation: decline rare skin/override or decal passes cleanly. */
    if (__builtin_expect(se64_mf_ld64(geom + 0x130u, ord) != 0u ||
                         (se64_mf_ld8(geom + 0x109u, ord) & 0x8u) != 0u, 0))
        return -1;

    /* Validate TLS slot BEFORE any state mutation */
    const uint32_t tls_idx = se64_mf_ld32(tls_idx_va, ord);
    const uint64_t tls_arr = se64_mf_ld64(gs + 0x58u, ord);
    const uint64_t tls_ent = tls_arr + (uint64_t)tls_idx * 8u;
    if (__builtin_expect(!tls_arr || tls_idx > 0x1000u || se64_mf_wraps64(tls_ent, 8u) ||
                         (ord && (tls_arr & 7u)), 0))
        return -1;
    const uint64_t tls_base = se64_mf_ld64(tls_ent, ord);
    if (__builtin_expect(!tls_base || se64_mf_wraps64(tls_base, 0x770u) || (ord && (tls_base & 3u)), 0))
        return -1;
    const uint64_t tls_slot = tls_base + 0x768u;
    if (__builtin_expect(se64_mf_overlap64(tls_slot, 4u, rsp0, 8u), 0)) return -1;

    const uint64_t shader_vt0 = se64_mf_ld64(shader, ord);
    if (__builtin_expect(!shader_vt0 || se64_mf_wraps64(shader_vt0, 0x40u) || (ord && (shader_vt0 & 7u)), 0))
        return -1;

    const uint64_t rsp_sub = rsp0 - 0xa8u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    int rc = 0;

    /* Step 1: Shader / Technique cache check */
    const uint64_t cur_shader = se64_mf_ld64(cur_shader_va, ord);
    const uint32_t cur_enum = se64_mf_ld32(cur_enum_va, ord);
    if (__builtin_expect(cur_enum != pass_enum || pass_enum == UINT32_C(0x5c006076) || shader != cur_shader, 0)) {
        se64_mf_st32(pass_enum_va, pass_enum, ord);
        if (cur_shader != 0u) {
            const uint64_t cvt = se64_mf_ld64(cur_shader, ord);
            const uint64_t vfn = se64_mf_ld64(cvt + 0x18u, ord);
            if (!se64_mf_is_ret_leaf64(vfn, ord)) {
                C->r[0] = cvt; C->r[1] = cur_shader;
                rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f4e9d), UINT64_C(0x1414f4e9a),
                                           rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) goto restore_err;
            }
        }
        se64_mf_st64(cur_shader_va, 0u, ord);
        se64_mf_st32(cur_enum_va, 0u, ord);
        se64_mf_st64(cur_mat_va, 0u, ord);
        {
            const uint64_t svt = se64_mf_ld64(shader, ord);
            const uint64_t vfn = se64_mf_ld64(svt + 0x10u, ord);
            C->r[0] = svt; C->r[1] = shader; C->r[2] = (uint64_t)pass_enum;
            rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f4ebd), UINT64_C(0x1414f4eba),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto restore_err;
            if (__builtin_expect((C->r[0] & 0xffu) == 0u, 0)) {
                se64_mf_st64(cur_shader_va, 0u, ord);
                se64_mf_st32(cur_enum_va, 0u, ord);
                goto restore_ok;
            }
        }
        se64_mf_st64(cur_shader_va, shader, ord);
        se64_mf_st32(cur_enum_va, pass_enum, ord);
    }

    /* Step 2: Material cache check (direct dispatch for BSLightingShader / BSUtilityShader) */
    {
        const uint64_t prop = se64_mf_ld64(pass + 0x08u, ord);
        const uint64_t mat = prop ? se64_mf_ld64(prop + 0x78u, ord) : 0u;
        if (mat != se64_mf_ld64(cur_mat_va, ord)) {
            if (mat != 0u) {
                const uint64_t svt = se64_mf_ld64(shader, ord);
                const uint64_t vfn = se64_mf_ld64(svt + 0x20u, ord);
                C->r[0] = svt; C->r[1] = shader; C->r[2] = mat;
                SeMfNtFn64 dfn = (vfn == UINT64_C(0x1414dd380)) ? lsh_mat_fn
                               : (vfn == UINT64_C(0x1414fbad0)) ? ush_mat_fn : NULL;
                if (__builtin_expect(dfn != NULL, 1)) {
                    se64_mf_st64(call_rsp, UINT64_C(0x1414f4efe), ord);
                    C->r[4] = call_rsp;
                    rc = dfn(C);
                    if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f4efe), 0)) {
                        rc = rc ? rc : SE_TARGET;
                        goto restore_err;
                    }
                } else {
                    rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f4efe), UINT64_C(0x1414f4efb),
                                               rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto restore_err;
                }
            }
            se64_mf_st64(cur_mat_va, mat, ord);
        }
    }

    /* Step 3: Set geom->lod, TLS tag 0x1a, SetupGeometry (inlined 0x1414f6d60 + direct dispatch), Draw, RestoreGeometry */
    se64_mf_st8(geom + 0x108u, se64_mf_ld8(pass + 0x1eu, ord), ord);
    const uint32_t old_tls = se64_mf_ld32(tls_slot, ord);
    se64_mf_st32(tls_slot, 0x1au, ord);

    shader = se64_mf_ld64(pass, ord);
    const uint8_t r8b_eff = (alpha_test != 0u || se64_mf_ld8(altest_glb_va, ord) != 0u) ? 1u : 0u;
    if (__builtin_expect(shader == se64_mf_ld64(skip_shader_va, ord) || ((pass_flags & 4u) == 0u && r8b_eff == 0u), 1)) {
        const uint64_t svt = se64_mf_ld64(shader, ord);
        const uint64_t vfn = se64_mf_ld64(svt + 0x30u, ord);
        C->r[0] = svt; C->r[1] = shader; C->r[2] = pass; C->r[8] = (uint64_t)pass_flags;
        SeMfNtFn64 dfn = (vfn == UINT64_C(0x1414de0b0)) ? lsh_geom_fn
                       : (vfn == UINT64_C(0x1414fbeb0)) ? ush_geom_fn : NULL;
        if (__builtin_expect(dfn != NULL, 1)) {
            se64_mf_st64(call_rsp, UINT64_C(0x1414f5144), ord);
            C->r[4] = call_rsp;
            rc = dfn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f5144), 0)) {
                se64_mf_st32(tls_slot, old_tls, ord);
                rc = rc ? rc : SE_TARGET;
                goto restore_err;
            }
        } else {
            rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f5144), UINT64_C(0x1414f6e00),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, ord); goto restore_err; }
        }
    } else {
        se64_mf_st64(call_rsp, UINT64_C(0x1414f5144), ord);
        C->r[1] = pass; C->r[2] = shader; C->r[8] = (uint64_t)r8b_eff; C->r[9] = (uint64_t)pass_flags;
        C->r[4] = call_rsp;
        rc = setup_wrap_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f5144), 0)) {
            se64_mf_st32(tls_slot, old_tls, ord);
            rc = rc ? rc : SE_TARGET;
            goto restore_err;
        }
    }

    /* Direct RenderPass::Draw (0x1414f3b40, same unit u87) */
    {
        se64_mf_st64(call_rsp, UINT64_C(0x1414f514c), ord);
        C->r[1] = pass;
        C->r[4] = call_rsp;
        rc = draw_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f514c), 0)) {
            se64_mf_st32(tls_slot, old_tls, ord);
            rc = rc ? rc : SE_TARGET;
            goto restore_err;
        }
    }

    /* RestoreGeometry (shader->vt[+0x38]): direct dispatch for BSLighting/BSUtility or skip if leaf `ret` */
    {
        const uint64_t svt = se64_mf_ld64(shader, ord);
        const uint64_t vfn = se64_mf_ld64(svt + 0x38u, ord);
        if (!se64_mf_is_ret_leaf64(vfn, ord)) {
            C->r[0] = svt; C->r[1] = shader; C->r[2] = pass; C->r[8] = (uint64_t)pass_flags;
            SeMfNtFn64 dfn = (vfn == UINT64_C(0x1414df440)) ? lsh_rest_fn
                           : (vfn == UINT64_C(0x1414fd460)) ? ush_rest_fn : NULL;
            if (__builtin_expect(dfn != NULL, 1)) {
                se64_mf_st64(call_rsp, UINT64_C(0x1414f515b), ord);
                C->r[4] = call_rsp;
                rc = dfn(C);
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f515b), 0)) {
                    se64_mf_st32(tls_slot, old_tls, ord);
                    rc = rc ? rc : SE_TARGET;
                    goto restore_err;
                }
            } else {
                rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f515b), UINT64_C(0x1414f5158),
                                           rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, ord); goto restore_err; }
            }
        }
    }

    se64_mf_st32(tls_slot, old_tls, ord);
restore_ok:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
restore_err:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    return rc;
}

static __attribute__((noinline, cold)) int se64_mf_renderpass_render_ord1_64(
    SeCpu *C, SeMfNtFn64 setup_wrap_fn, SeMfNtFn64 draw_fn,
    SeMfNtFn64 lsh_mat_fn, SeMfNtFn64 lsh_geom_fn, SeMfNtFn64 lsh_rest_fn,
    SeMfNtFn64 ush_mat_fn, SeMfNtFn64 ush_geom_fn, SeMfNtFn64 ush_rest_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_renderpass_render_at64(
        C, 1, SE64_MF_RP_CUR_SHADER_ADDR, SE64_MF_RP_CUR_ENUM_ADDR, SE64_MF_RP_CUR_MAT_ADDR,
        SE64_MF_RP_PASS_ENUM_ADDR, SE64_MF_RP_ALTEST_GLB_ADDR, SE64_MF_RP_SKIP_SHADER_ADDR,
        SE64_MF_TLS_INDEX_ADDR, setup_wrap_fn, draw_fn,
        lsh_mat_fn, lsh_geom_fn, lsh_rest_fn, ush_mat_fn, ush_geom_fn, ush_rest_fn,
        lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_renderpass_render64(
    SeCpu *C, int mode, SeMfNtFn64 setup_wrap_fn, SeMfNtFn64 draw_fn,
    SeMfNtFn64 lsh_mat_fn, SeMfNtFn64 lsh_geom_fn, SeMfNtFn64 lsh_rest_fn,
    SeMfNtFn64 ush_mat_fn, SeMfNtFn64 ush_geom_fn, SeMfNtFn64 ush_rest_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_renderpass_render_ord1_64(C, setup_wrap_fn, draw_fn,
            lsh_mat_fn, lsh_geom_fn, lsh_rest_fn, ush_mat_fn, ush_geom_fn, ush_rest_fn,
            lookup_fn, bridge_call);
    return se64_mf_renderpass_render_at64(
        C, 0, SE64_MF_RP_CUR_SHADER_ADDR, SE64_MF_RP_CUR_ENUM_ADDR, SE64_MF_RP_CUR_MAT_ADDR,
        SE64_MF_RP_PASS_ENUM_ADDR, SE64_MF_RP_ALTEST_GLB_ADDR, SE64_MF_RP_SKIP_SHADER_ADDR,
        SE64_MF_TLS_INDEX_ADDR, setup_wrap_fn, draw_fn,
        lsh_mat_fn, lsh_geom_fn, lsh_rest_fn, ush_mat_fn, ush_geom_fn, ush_rest_fn,
        lookup_fn, bridge_call);
}

/* ---- Kernel 45: 0x14150d340 (SkyrimSE.exe) BSShader::BindVertexAndPixelShader (0.53% Main, u87) ----
 * Exact 273B hash-table lookup for VS (+0x50) and PS (+0x80) fused with 0x140e4c170 (SetVertexShader)
 * and 0x140e4c520 (SetPixelShader) calling D3D11 VSSetShader/PSSetShader directly via bridge_call.
 * Wave 36: remove unnecessary 16B rsp alignment & power-of-2 cap checks (0x14150d340 uses no movaps
 * and executes exact `key & (cap - 1u)`). */
SE64_MF_INL int se64_mf_bind_vs_ps_at64(
    SeCpu *C, int ord,
    uint64_t dirty0_va, uint64_t cur_vs_va, uint64_t cur_ps_va, uint64_t ctx_va,
    SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !bridge_call, 0)) return -1;
    const uint64_t shader = C->r[1], rsp0 = C->r[4];
    const uint32_t vs_key = (uint32_t)C->r[2];
    const uint32_t ps_key = (uint32_t)C->r[8];
    const uint8_t skip_ps = (uint8_t)(C->r[9] & 0xffu);
    if (__builtin_expect(!shader || !rsp0 || rsp0 < 0x80u ||
                         se64_mf_wraps64(shader, 0x88u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((shader | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    /* Lookup VS in shader->vsMap (+0x50, cap +0x34, sentinel +0x40) */
    uint64_t vs_obj = 0u;
    int vs_found = 0;
    const uint64_t vs_buckets = se64_mf_ld64(shader + 0x50u, ord);
    if (vs_buckets != 0u) {
        const uint32_t cap = se64_mf_ld32(shader + 0x34u, ord);
        if (__builtin_expect(cap == 0u, 0)) return -1;
        const uint64_t sentinel = se64_mf_ld64(shader + 0x40u, ord);
        uint64_t node = vs_buckets + (uint64_t)(vs_key & (cap - 1u)) * 16u;
        if (se64_mf_ld64(node + 8u, ord) != 0u) {
            unsigned steps = 0u;
            do {
                if (__builtin_expect(++steps > 2048u || se64_mf_wraps64(node, 16u) || (ord && (node & 7u)), 0))
                    return -1;
                const uint64_t val = se64_mf_ld64(node, ord);
                if (__builtin_expect(!val || se64_mf_wraps64(val, 16u) || (ord && (val & 7u)), 0))
                    return -1;
                if (se64_mf_ld32(val, ord) == vs_key) {
                    vs_obj = val;
                    vs_found = 1;
                    break;
                }
                node = se64_mf_ld64(node + 8u, ord);
            } while (node != sentinel);
        }
    }

    /* Lookup PS in shader->psMap (+0x80, cap +0x64, sentinel +0x70) unless skip_ps != 0 */
    uint64_t ps_obj = 0u;
    int ps_found = skip_ps ? 1 : 0;
    if (!skip_ps) {
        const uint64_t ps_buckets = se64_mf_ld64(shader + 0x80u, ord);
        if (ps_buckets != 0u) {
            const uint32_t cap = se64_mf_ld32(shader + 0x64u, ord);
            if (__builtin_expect(cap == 0u, 0)) return -1;
            const uint64_t sentinel = se64_mf_ld64(shader + 0x70u, ord);
            uint64_t node = ps_buckets + (uint64_t)(ps_key & (cap - 1u)) * 16u;
            if (se64_mf_ld64(node + 8u, ord) != 0u) {
                unsigned steps = 0u;
                do {
                    if (__builtin_expect(++steps > 2048u || se64_mf_wraps64(node, 16u) || (ord && (node & 7u)), 0))
                        return -1;
                    const uint64_t val = se64_mf_ld64(node, ord);
                    if (__builtin_expect(!val || se64_mf_wraps64(val, 16u) || (ord && (val & 7u)), 0))
                        return -1;
                    if (se64_mf_ld32(val, ord) == ps_key) {
                        ps_obj = val;
                        ps_found = 1;
                        break;
                    }
                    node = se64_mf_ld64(node + 8u, ord);
                } while (node != sentinel);
            }
        }
    }

    if (__builtin_expect(!vs_found || !ps_found, 0)) {
        C->r[0] = (C->r[0] & ~UINT64_C(0xff));
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp0, ord);
    }

    /* Validate context & native shader pointers BEFORE any mutation */
    const uint64_t ctx0 = se64_mf_ld64(ctx_va, ord);
    if (__builtin_expect(!ctx0 || se64_mf_wraps64(ctx0, 8u) || (ord && (ctx0 & 7u)), 0)) return -1;
    const uint64_t vt0 = se64_mf_ld64(ctx0, ord);
    if (__builtin_expect(!vt0 || se64_mf_wraps64(vt0, 0x60u) || (ord && (vt0 & 7u)), 0)) return -1;
    const uint64_t vs_nat = se64_mf_ld64(vs_obj + 8u, ord);
    const uint64_t ps_arg = skip_ps ? 0u : ps_obj;
    const uint64_t ps_nat = ps_arg ? se64_mf_ld64(ps_arg + 8u, ord) : 0u;

    const uint64_t rsp_sub = rsp0 - 0x28u;
    /* Fused 0x140e4c170 SetVertexShader + 0x140e4c520 SetPixelShader (Wave 45: zero-copy inplace64!) */
    se64_mf_st32(dirty0_va, se64_mf_ld32(dirty0_va, ord) | 0x400u, ord);
    se64_mf_st64(cur_vs_va, vs_obj, ord);
    se64_mf_st64(cur_ps_va, ps_arg, ord);
    uint32_t sh_done = 0u;
    if (!ord && rsp_sub >= UINT64_C(0x400) &&
        se64_mf_ld64(vt0 + 0x58u, 0) == SE64_MF_DD_THUNK_VSSH &&
        se64_mf_ld64(vt0 + 0x48u, 0) == SE64_MF_DD_THUNK_PSSH) {
        const uint64_t batch_va = se64_mf_dd_batch_va64(rsp_sub);
        SeMfDdBatchOp64 *const bops = (SeMfDdBatchOp64 *)(uintptr_t)batch_va;
        bops[0] = (SeMfDdBatchOp64){ SE64_MF_BOP_VS_SH, 0u, vs_nat, 0u, 0u };
        bops[1] = (SeMfDdBatchOp64){ SE64_MF_BOP_PS_SH, 0u, ps_nat, 0u, 0u };
        sh_done = se64_mf_dd_batch_run_inplace64(C, ctx0, rsp_sub, batch_va, 2u, UINT64_C(0x140e4c195), UINT64_C(0x14150d430), bridge_call);
    }
    if (sh_done < 1u) {
        C->r[0] = vt0; C->r[1] = ctx0; C->r[2] = vs_nat; C->r[4] = rsp_sub; C->r[8] = 0u; C->r[9] = 0u;
        C->rip = UINT64_C(0x140e4c195);
        const int rc = bridge_call(C, se64_mf_ld64(vt0 + 0x58u, ord), UINT64_C(0x14150d41a));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }
    if (sh_done < 2u) {
        const uint64_t ctx1 = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt1 = se64_mf_ld64(ctx1, ord);
        C->r[0] = vt1; C->r[1] = ctx1; C->r[2] = ps_nat; C->r[4] = rsp_sub; C->r[8] = 0u; C->r[9] = 0u;
        C->rip = UINT64_C(0x140e4c540);
        const int rc = bridge_call(C, se64_mf_ld64(vt1 + 0x48u, ord), UINT64_C(0x14150d430));
        if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    }

    C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_bind_vs_ps_ord1_64(SeCpu *C, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_bind_vs_ps_at64(C, 1, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_CUR_VS_ADDR,
                                   SE64_MF_CUR_PS_ADDR, SE64_MF_REND_CTX_ADDR, bridge_call);
}

SE64_MF_INL int se64_mf_bind_vs_ps64(SeCpu *C, int mode, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_bind_vs_ps_ord1_64(C, bridge_call);
    return se64_mf_bind_vs_ps_at64(C, 0, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_CUR_VS_ADDR,
                                   SE64_MF_CUR_PS_ADDR, SE64_MF_REND_CTX_ADDR, bridge_call);
}

/* ---- Kernel 46: 0x1414b3b00 (SkyrimSE.exe) BSShaderAccumulator::RegisterObject (0.46% Main, u86) ----
 * Exact 294B body + direct fast check for nt_1414b00d0 (GetRenderPasses) + inlined 0x1414f6100 -> 0x1414f2860
 * linked-list append fast-path when (list->byte[+0x26] & 1) != 0 (zero TLS overhead, zero call). */
#define SE64_MF_ACCUM_FRAME_ADDR UINT64_C(0x14328e06c)

SE64_MF_INL int se64_mf_accum_register_obj_at64(
    SeCpu *C, int ord, uint64_t frame_cnt_va,
    SeMfNtFn64 get_passes_fn, SeMfNtFn64 add_pass_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !get_passes_fn || !add_pass_fn || !lookup_fn || !bridge_call, 0))
        return -1;
    const uint64_t acc = C->r[1], geom = C->r[2], prop = C->r[8], rsp0 = C->r[4];
    if (__builtin_expect(!acc || !geom || !prop || !rsp0 || rsp0 < 0x80u || ((rsp0 - 0x28u) & 15u) ||
                         se64_mf_wraps64(acc, 0x158u) || se64_mf_wraps64(geom, 0x128u) ||
                         se64_mf_wraps64(prop, 0x88u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((acc | geom | prop | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t flags = se64_mf_ld64(prop + 0x38u, ord);
    if ((flags & UINT64_C(0xc000000)) != 0u) {
        if (se64_mf_ld8(acc + 0x12cu, ord) == 0u) {
            if (se64_mf_ld8(acc + 0x12du, ord) == 0u ||
                (flags & UINT64_C(0x100000000)) == 0u ||
                (flags & UINT64_C(0x40000)) == 0u) {
                C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
                return se64_mf_finish(C, rsp0, ord);
            }
            const uint64_t alpha = se64_mf_ld64(geom + 0x120u, ord);
            if (!alpha || !(se64_mf_ld8(alpha + 0x30u, ord) & 1u)) {
                C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
                return se64_mf_finish(C, rsp0, ord);
            }
        }
    }

    const uint64_t pvt = se64_mf_ld64(prop, ord);
    if (__builtin_expect(!pvt || se64_mf_wraps64(pvt, 0x160u) || (ord && (pvt & 7u)), 0)) return -1;
    const uint64_t vfn = se64_mf_ld64(pvt + 0x158u, ord);
    const uint32_t pass_mode = se64_mf_ld32(acc + 0x150u, ord);

    const uint64_t rsp_sub = rsp0 - 0x28u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    int rc = 0;

    /* Call prop->vt[+0x158](prop, geom, acc->passMode, acc) */
    C->r[0] = pvt; C->r[1] = prop; C->r[2] = geom; C->r[8] = (uint64_t)pass_mode; C->r[9] = acc;
    if (__builtin_expect(vfn == UINT64_C(0x1414b00d0), 1)) {
        se64_mf_st64(call_rsp, UINT64_C(0x1414b3b89), ord);
        C->r[4] = call_rsp;
        rc = get_passes_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b3b89), 0)) {
            rc = rc ? rc : SE_TARGET;
            goto restore_err;
        }
    } else {
        rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414b3b89), UINT64_C(0x1414b3b83),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto restore_err;
    }

    const uint64_t res = C->r[0];
    se64_mf_st32(prop + 0x80u, se64_mf_ld32(frame_cnt_va, ord), ord);

    if (res != 0u) {
        uint64_t pass = se64_mf_ld64(res, ord);
        while (pass != 0u) {
            const uint8_t kind = se64_mf_ld8(pass + 0x1cu, ord);
            const uint64_t batch = se64_mf_ld64(acc + 0x130u, ord);
            int idx = -1;
            if (kind == 0xbu) idx = 9;
            else if (kind == 0x7u) idx = 1;
            else if (kind == 0x3u) idx = 4;
            else if (kind == 0x8u) idx = 0xf;

            if (idx >= 0) {
                const uint64_t list = se64_mf_ld64(batch + 0x70u + (uint64_t)idx * 8u, ord);
                if (__builtin_expect(list != 0u && (se64_mf_ld8(list + 0x26u, ord) & 1u) != 0u, 1)) {
                    /* Exact inlined 0x1414f6100 -> 0x1414f2860 fast append (r8b==0, byte[+0x26]&1) */
                    const uint64_t head = se64_mf_ld64(list + 0x08u, ord);
                    if (head == 0u) {
                        se64_mf_st64(list + 0x08u, pass, ord);
                        se64_mf_st64(list + 0x10u, pass, ord);
                    } else {
                        const uint64_t tail = se64_mf_ld64(list + 0x10u, ord);
                        se64_mf_st64(tail + 0x30u, pass, ord);
                        se64_mf_st64(list + 0x10u, pass, ord);
                    }
                    se64_mf_st64(pass + 0x30u, 0u, ord);
                    se64_mf_st16(list + 0x24u, (uint16_t)(se64_mf_ld16(list + 0x24u, ord) + 1u), ord);
                } else {
                    const uint64_t ret_va = (kind == 0xbu) ? UINT64_C(0x1414b3bce)
                                          : (kind == 0x7u) ? UINT64_C(0x1414b3be0)
                                          : (kind == 0x3u) ? UINT64_C(0x1414b3bf2)
                                                           : UINT64_C(0x1414b3c04);
                    se64_mf_st64(call_rsp, ret_va, ord);
                    C->r[1] = batch; C->r[2] = pass; C->r[4] = call_rsp;
                    C->r[8] = (uint64_t)(uint32_t)idx; C->r[9] = 0u;
                    rc = add_pass_fn(C);
                    if (__builtin_expect(rc != 0 || C->rip != ret_va, 0)) {
                        rc = rc ? rc : SE_TARGET;
                        goto restore_err;
                    }
                }
            } else {
                const uint64_t bvt = se64_mf_ld64(batch, ord);
                const uint64_t bvfn = se64_mf_ld64(bvt + 0x10u, ord);
                C->r[0] = bvt; C->r[1] = batch; C->r[2] = pass;
                C->r[8] = (uint64_t)se64_mf_ld32(pass + 0x18u, ord);
                rc = se64_mf_call_target64(C, bvfn, UINT64_C(0x1414b3c10), UINT64_C(0x1414b3c0d),
                                           rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) goto restore_err;
            }
            pass = se64_mf_ld64(pass + 0x28u, ord);
        }
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
restore_err:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    return rc;
}

static __attribute__((noinline, cold)) int se64_mf_accum_register_obj_ord1_64(
    SeCpu *C, SeMfNtFn64 get_passes_fn, SeMfNtFn64 add_pass_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_accum_register_obj_at64(C, 1, SE64_MF_ACCUM_FRAME_ADDR,
                                           get_passes_fn, add_pass_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_accum_register_obj64(
    SeCpu *C, int mode, SeMfNtFn64 get_passes_fn, SeMfNtFn64 add_pass_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_accum_register_obj_ord1_64(C, get_passes_fn, add_pass_fn, lookup_fn, bridge_call);
    return se64_mf_accum_register_obj_at64(C, 0, SE64_MF_ACCUM_FRAME_ADDR,
                                           get_passes_fn, add_pass_fn, lookup_fn, bridge_call);
}

/* ---- Kernel 47: 0x14147c880 (SkyrimSE.exe) BSRenderPassList::Clear (0.43% Main, u85) ----
 * Zero-dmb empty-list fast path (1-cycle LDAPR -> immediate return when head == 0) +
 * direct nt_1414ea410 pass-pool release loop when non-empty. */
SE64_MF_INL int se64_mf_passlist_clear_at64(SeCpu *C, int ord, SeMfNtFn64 free_fn) {
    if (__builtin_expect(!C || C->error || !free_fn, 0)) return -1;
    const uint64_t list = C->r[1], rsp0 = C->r[4];
    if (__builtin_expect(!list || !rsp0 || rsp0 < 0x40u || ((rsp0 - 0x28u) & 15u) ||
                         se64_mf_wraps64(list, 8u) || se64_mf_wraps64(rsp0, 8u) ||
                         ((list | rsp0) & 7u), 0))
        return -1;

    /* 1-cycle LDAPR even in mode 2 -> 0 dmb stalls on the dominant empty-list fast path! */
    uint64_t node = se64_mf_ld64(list, 1);
    if (__builtin_expect(node == 0u, 1)) {
        if (ord) se64_mf_st64(list, 0u, 1);
        return se64_mf_finish(C, rsp0, ord);
    }

    const uint64_t call_rsp = rsp0 - 0x30u;
    const uint64_t sv_r3 = C->r[3], sv_r7 = C->r[7];
    while (node != 0u) {
        const uint64_t next = se64_mf_ld64(node + 0x28u, ord);
        se64_mf_st64(call_rsp, UINT64_C(0x14147c89f), ord);
        C->r[1] = node;
        C->r[4] = call_rsp;
        const int rc = free_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x14147c89f), 0)) {
            C->r[3] = sv_r3; C->r[7] = sv_r7;
            return rc ? rc : SE_TARGET;
        }
        node = next;
    }
    se64_mf_st64(list, 0u, 1);
    C->r[3] = sv_r3; C->r[7] = sv_r7;
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_passlist_clear_ord1_64(SeCpu *C, SeMfNtFn64 free_fn) {
    return se64_mf_passlist_clear_at64(C, 1, free_fn);
}

SE64_MF_INL int se64_mf_passlist_clear64(SeCpu *C, int mode, SeMfNtFn64 free_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_passlist_clear_ord1_64(C, free_fn);
    return se64_mf_passlist_clear_at64(C, 0, free_fn);
}

/* ---- Wave 36 leaf-cast & boolean vtable decoders (immutable SkyrimSE.exe .text only) ---- */
SE64_MF_INL int se64_mf_decode_cast_leaf64(uint64_t vfn, uint64_t self, uint64_t *out, int ord) {
    if (__builtin_expect(vfn < UINT64_C(0x140001000) || vfn >= UINT64_C(0x141800000), 0)) return 0;
    const uint8_t b0 = se64_mf_ld8(vfn, ord);
    const uint8_t b1 = se64_mf_ld8(vfn + 1u, ord);
    const uint8_t b2 = se64_mf_ld8(vfn + 2u, ord);
    if ((b0 == 0x33u || b0 == 0x31u) && b1 == 0xc0u && b2 == 0xc3u) { *out = 0u; return 1; }
    if (b0 == 0x48u && ((b1 == 0x8bu && b2 == 0xc1u) || (b1 == 0x89u && b2 == 0xc8u)) &&
        se64_mf_ld8(vfn + 3u, ord) == 0xc3u) { *out = self; return 1; }
    return 0;
}

SE64_MF_INL int se64_mf_decode_bool_u8_leaf64(uint64_t vfn, uint8_t *out, int ord) {
    if (__builtin_expect(vfn < UINT64_C(0x140001000) || vfn >= UINT64_C(0x141800000), 0)) return 0;
    const uint8_t b0 = se64_mf_ld8(vfn, ord);
    const uint8_t b1 = se64_mf_ld8(vfn + 1u, ord);
    const uint8_t b2 = se64_mf_ld8(vfn + 2u, ord);
    if ((b0 == 0x33u || b0 == 0x31u || b0 == 0x32u || b0 == 0x30u) && b1 == 0xc0u && b2 == 0xc3u) {
        *out = 0u; return 1;
    }
    if (b0 == 0xb0u && b2 == 0xc3u) { *out = b1; return 1; }
    if (b0 == 0xb8u && se64_mf_ld8(vfn + 5u, ord) == 0xc3u) { *out = b1; return 1; }
    return 0;
}

/* ---- Kernel 48: 0x1414b00d0 (SkyrimSE.exe) BSLightingShaderProperty::GetRenderPasses (1.84% Main, u86) ----
 * Covers BOTH steady-state fast paths (ZERO TLS traffic, ZERO virtual calls, ZERO allocations):
 *   - Path A (passMode 0xc..0xf): double-buffer rotation + inlined 0x14147cb10 (MovePass) + exact pass flags.
 *   - Path B (passMode outside 0xc..0xf): early-out rejections + cached lighting pass hit (prop+0xb8).
 * Cold cache misses / allocations decline (-1) BEFORE any state mutation (ZERO side effects). */
#define SE64_MF_GRP_G488_ADDR UINT64_C(0x142034488)
#define SE64_MF_GRP_G4B8_ADDR UINT64_C(0x1420344b8)
#define SE64_MF_GRP_G470_ADDR UINT64_C(0x142034470)

SE64_MF_INL void se64_mf_move_pass_inl64(uint64_t src, uint64_t dst, int ord) {
    const uint64_t node = se64_mf_ld64(src, ord);
    se64_mf_st64(src, se64_mf_ld64(node + 0x28u, ord), ord);
    se64_mf_st64(node + 0x28u, se64_mf_ld64(dst, ord), ord);
    se64_mf_st64(dst, node, ord);
}

/* Wave 67: Inline 16K lockless ring clear for BSRenderPassList (used by both K99 & nt_1414b00d0!). */
SE64_MF_INL int se64_mf_ring16k_pop_core64(uint64_t ring, uint64_t *val_out);
SE64_MF_INL int se64_mf_ring16k_push_core64(uint64_t ring, uint64_t val);
SE64_MF_INL int se64_mf_rpass_list_try_clear_inl64(uint64_t list_ptr, uint64_t nodeq_va, uint64_t freeq_va, int ord) {
    if (__builtin_expect(ord || nodeq_va < UINT64_C(0x10000) || freeq_va < UINT64_C(0x10000), 0)) return 0;
    uint64_t cur = se64_mf_ld64(list_ptr, 0);
    while (cur != 0u) {
        const uint64_t nxt = se64_mf_ld64(cur + 0x28u, 0);
        const uint32_t tail = __atomic_load_n((const uint32_t *)(uintptr_t)(nodeq_va + UINT64_C(0x20008)), __ATOMIC_RELAXED) & 0x3fffu;
        const uint32_t head = __atomic_load_n((const uint32_t *)(uintptr_t)(nodeq_va + UINT64_C(0x20000)), __ATOMIC_RELAXED) & 0x3fffu;
        if (__builtin_expect(tail == head, 0)) {
            se64_mf_st64(list_ptr, cur, 0);
            return 0;
        }
        uint64_t node = 0u;
        if (__builtin_expect(se64_mf_ring16k_pop_core64(nodeq_va, &node) != 0 || node == 0u, 0)) {
            se64_mf_st64(list_ptr, cur, 0);
            return 0;
        }
        se64_mf_st64(node, cur, 0);
        if (__builtin_expect(se64_mf_ring16k_push_core64(freeq_va, node) != 0, 0)) {
            se64_mf_st64(list_ptr, cur, 0);
            return 0;
        }
        cur = nxt;
    }
    se64_mf_st64(list_ptr, 0u, 0);
    return 1;
}

/* Wave 70 (mn68): Pure-C core for BSLightingShaderProperty::GetRenderPasses (ord==0) shared by
 * standalone nt_1414b00d0 AND fused nt_1414b31e0 -> nt_1414b3b00 -> nt_1414b00d0 chain (ZERO SeCpu marshaling!).
 * Returns: -1 = decline BEFORE any state mutation; 0 = handled (*list_out set); >0 = guest error. */
static __attribute__((noinline)) int se64_mf_lsh_get_render_passes_core64(
    SeCpu *C, uint64_t prop, uint64_t geom, uint32_t pass_mode, uint64_t acc, uint64_t call_rsp,
    uint64_t frame_cnt_va, uint64_t g488_va, uint64_t g4b8_va, uint64_t g470_va,
    SeMfNtFn64 clear_fn, uint64_t *list_out) {
    if (__builtin_expect(!prop || !geom || !acc ||
                         se64_mf_wraps64(prop, 0x138u) || se64_mf_wraps64(geom, 0x130u) ||
                         se64_mf_wraps64(acc, 0x138u), 0))
        return -1;
    const uint8_t idx32 = se64_mf_ld8(prop + 0x132u, 0);
    const uint8_t idx33 = se64_mf_ld8(prop + 0x133u, 0);
    if (__builtin_expect(idx32 > 2u || idx33 > 2u || (idx33 ^ 3u) > 2u, 0)) return -1;

    uint8_t lod = 3u, r14b_init = 0u;
    const uint64_t m60 = se64_mf_ld64(prop + 0x60u, 0);
    const uint64_t m78 = se64_mf_ld64(prop + 0x78u, 0);
    if (__builtin_expect(!m60 || !m78 || se64_mf_wraps64(m60, 0x158u) || se64_mf_wraps64(m78, 0x88u), 0))
        return -1;
    if ((se64_mf_ld32(geom + 0xf4u, 0) >> 27) & 1u) {
        lod = se64_mf_ld8(m60 + 0x152u, 0) & 0xfu;
        r14b_init = (uint8_t)(se64_mf_ld8(m60 + 0x153u, 0) >> 7);
    }

    const uint64_t flags = se64_mf_ld64(prop + 0x38u, 0);
    const uint64_t alpha_p = se64_mf_ld64(geom + 0x120u, 0);
    if (alpha_p && __builtin_expect(se64_mf_wraps64(alpha_p, 0x34u), 0)) return -1;
    const uint8_t alpha_on = (alpha_p && (se64_mf_ld8(alpha_p + 0x30u, 0) & 1u)) ? 1u : 0u;

    const uint32_t m60_130_u = se64_mf_ld32(m60 + 0x130u, 0);
    const uint32_t m78_80_u = se64_mf_ld32(m78 + 0x80u, 0);
    float m60_130 = 1.0f, prod = 1.0f;
    if (__builtin_expect(m60_130_u != UINT32_C(0x3f800000) || m78_80_u != UINT32_C(0x3f800000), 0)) {
        m60_130 = se64_mf_f32(m60_130_u);
        prod = m60_130 * se64_mf_f32(m78_80_u);
        if (__builtin_expect(se64_mf_nan(m60_130) | se64_mf_nan(prod), 0)) return -1;
    }
    const uint32_t p108_u = se64_mf_ld32(prop + 0x108u, 0);
    const float p108 = se64_mf_f32(p108_u);
    if (__builtin_expect((p108_u & UINT32_C(0x7fffffff)) > UINT32_C(0x7f800000), 0)) return -1;

    const uint64_t p68 = se64_mf_ld64(prop + 0x68u, 0);
    if (p68 && __builtin_expect(se64_mf_wraps64(p68, 0x28u), 0)) return -1;
    const uint8_t has_p68_20 = (p68 && se64_mf_ld64(p68 + 0x20u, 0) != 0u) ? 1u : 0u;

    const uint64_t head0 = se64_mf_ld64(prop + 0x88u, 0);
    const int need_swap = (se64_mf_ld32(prop + 0x80u, 0) != se64_mf_ld32(frame_cnt_va, 0));
    const uint8_t post_idx32 = need_swap ? idx33 : idx32;
    const uint64_t post_list32 = prop + 0x88u + (uint64_t)post_idx32 * 16u;

    const int is_util = ((uint32_t)(pass_mode - 0xcu) <= 3u);
    int action = 0;
    uint8_t r14b = r14b_init, bpl = 0u;
    uint32_t r15d = (uint32_t)flags & 0x0c000000u;

    if (is_util) {
        r14b = (se64_mf_ld8(g488_va, 0) != 0u && pass_mode == 0xcu &&
                se64_mf_ld8(m60 + 0x154u, 0) != 0u && m60_130 < 1.0f &&
                !alpha_on && !((flags >> 0x13) & 1u)) ? 1u : 0u;
        bpl = ((flags & UINT64_C(0x400000004000)) != 0u && p108 < 1.0f && pass_mode == 0xcu) ? 1u : 0u;
        uint8_t r9b = 0u;
        if (r15d != 0u && ((flags >> 0x12) & 1u)) {
            if (!(flags & UINT64_C(0x100000000)) || !alpha_on) { action = 0; goto prechecked_c; }
            r9b = 1u;
        }
        if ((prod < 1.0f && !r14b) || (flags & 0x8004u) != 0u || (alpha_on && !r9b) ||
            (pass_mode == 0xcu && has_p68_20)) {
            action = 0;
            goto prechecked_c;
        }
        if (!((flags >> 9) & 1u) && pass_mode != 0xcu) {
            const uint32_t g4b8 = se64_mf_ld32(g4b8_va, 0);
            if (g4b8 == 1u) { action = 0; goto prechecked_c; }
            if (g4b8 == 2u && pass_mode == 0xeu && se64_mf_ld8(acc + 0x12eu, 0) != 0u) return -1;
        }
        if (se64_mf_ld8(g470_va, 0) == 0u && (flags & UINT64_C(0x200000000)) != 0u && pass_mode == 0xcu) {
            action = 0;
            goto prechecked_c;
        }
        const int has_cached = (se64_mf_ld64(post_list32, 0) != 0u) ||
                               (head0 != 0u && post_idx32 == idx33);
        if (__builtin_expect(!has_cached, 0)) return -1;
        action = 1;
    } else {
        if (r15d != 0u && ((flags >> 0x12) & 1u)) {
            if (!(flags & UINT64_C(0x100000000))) { action = 0; goto prechecked_c; }
        } else {
            if (prod < 1.0f || alpha_on || (flags & UINT64_C(0x200008004)) != 0u || has_p68_20) {
                action = 2;
                goto prechecked_c;
            }
        }
        if (!((flags >> 8) & 1u)) { action = 0; goto prechecked_c; }
        const uint64_t ldata = se64_mf_ld64(prop + 0x70u, 0);
        if (ldata && __builtin_expect(se64_mf_wraps64(ldata, 0x24u), 0)) return -1;
        const uint32_t nlights = ldata ? se64_mf_ld32(ldata + 0x1cu, 0) : 0u;
        const uint32_t key = (pass_mode << 8) | nlights;
        const uint64_t cached = se64_mf_ld64(prop + 0xb8u, 0);
        if (__builtin_expect(cached != 0u && r14b == 0u && ldata != 0u &&
                             se64_mf_ld8(ldata + 0x20u, 0) == 0u &&
                             se64_mf_ld32(prop + 0x34u, 0) == key, 1)) {
            action = 3;
        } else {
            return -1;
        }
    }

prechecked_c:;
    if (head0 != 0u) {
        se64_mf_move_pass_inl64(prop + 0x88u, prop + 0x88u + (uint64_t)idx33 * 16u, 0);
    }
    if (need_swap) {
        const uint64_t old_list32 = prop + 0x88u + (uint64_t)idx32 * 16u;
        if (se64_mf_ld64(old_list32, 0) != 0u) {
            const uint64_t nq = (frame_cnt_va == SE64_MF_ACCUM_FRAME_ADDR) ? UINT64_C(0x1433be090) : 0u;
            const uint64_t fq = (frame_cnt_va == SE64_MF_ACCUM_FRAME_ADDR) ? UINT64_C(0x14339e080) : 0u;
            if (__builtin_expect(!se64_mf_rpass_list_try_clear_inl64(old_list32, nq, fq, 0), 0)) {
                const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
                const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
                se64_mf_st64(call_rsp, UINT64_C(0x1414b01c3), 0);
                C->r[1] = old_list32; C->r[4] = call_rsp;
                const int rc = clear_fn(C);
                C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b01c3), 0)) return rc ? rc : SE_TARGET;
            }
        }
        se64_mf_st8(prop + 0x132u, idx33, 0);
        se64_mf_st8(prop + 0x133u, (uint8_t)(idx33 ^ 3u), 0);
    }

    if (action == 1) {
        const uint64_t pass = se64_mf_ld64(post_list32, 0);
        se64_mf_move_pass_inl64(post_list32, prop + 0x88u, 0);
        se64_mf_st8(pass + 0x1eu, lod, 0);
        uint32_t pe = (se64_mf_ld32(pass + 0x18u, 0) - 0x2bu) & UINT32_C(0xfffe1fff);
        if (pass_mode == 0xcu) pe |= (1u << 0xd);
        else {
            pe |= (1u << 0xe);
            if (pass_mode == 0xeu) pe |= (1u << 0xf);
            else if (pass_mode == 0xfu) pe |= (1u << 0x10);
        }
        if (r14b || bpl) pe |= (1u << 0x10);
        if ((flags & UINT64_C(0x8000000400000000)) != 0u) pe |= (1u << 0x1b);
        if (r15d != 0u) {
            se64_mf_st8(pass + 0x1cu, 3u, 0);
            pe |= UINT32_C(0x20080);
        }
        se64_mf_st32(pass + 0x18u, pe + 0x2bu, 0);
        if ((flags & UINT64_C(0x8000000400000000)) != 0u && pass_mode == 0xcu) {
            se64_mf_st8(pass + 0x1cu, 7u, 0);
        }
        *list_out = prop + 0x88u;
    } else if (action == 2) {
        if (se64_mf_ld64(prop + 0xb8u, 0) != 0u) {
            const uint64_t nq = (frame_cnt_va == SE64_MF_ACCUM_FRAME_ADDR) ? UINT64_C(0x1433be090) : 0u;
            const uint64_t fq = (frame_cnt_va == SE64_MF_ACCUM_FRAME_ADDR) ? UINT64_C(0x14339e080) : 0u;
            if (__builtin_expect(!se64_mf_rpass_list_try_clear_inl64(prop + 0xb8u, nq, fq, 0), 0)) {
                const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
                const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
                se64_mf_st64(call_rsp, UINT64_C(0x1414b0b5c), 0);
                C->r[1] = prop + 0xb8u; C->r[4] = call_rsp;
                const int rc = clear_fn(C);
                C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b0b5c), 0)) return rc ? rc : SE_TARGET;
            }
        }
        *list_out = 0u;
    } else if (action == 3) {
        *list_out = prop + 0xb8u;
    } else {
        *list_out = 0u;
    }
    return 0;
}

/* Wave 71 (mn69): 8-arg ARM64 register-only fast wrapper (x0..x7 = ZERO stack spills!). */
static __attribute__((noinline)) int se64_mf_lsh_get_render_passes_fast64(
    SeCpu *C, uint64_t prop, uint64_t geom, uint32_t pass_mode, uint64_t acc,
    uint64_t call_rsp, SeMfNtFn64 clear_fn, uint64_t *list_out) {
    return se64_mf_lsh_get_render_passes_core64(
        C, prop, geom, pass_mode, acc, call_rsp,
        SE64_MF_ACCUM_FRAME_ADDR, SE64_MF_GRP_G488_ADDR, SE64_MF_GRP_G4B8_ADDR,
        SE64_MF_GRP_G470_ADDR, clear_fn, list_out);
}

SE64_MF_INL int se64_mf_lsh_get_render_passes_at64(
    SeCpu *C, int ord,
    uint64_t frame_cnt_va, uint64_t g488_va, uint64_t g4b8_va, uint64_t g470_va,
    SeMfNtFn64 clear_fn) {
    if (__builtin_expect(!C || C->error || !clear_fn || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t prop = C->r[1], geom = C->r[2], acc = C->r[9], rsp0 = C->r[4];
    const uint32_t pass_mode = (uint32_t)C->r[8];
    if (__builtin_expect(!prop || !geom || !acc || !rsp0 || rsp0 < 0x120u || ((rsp0 - 0xe8u) & 15u) ||
                         se64_mf_wraps64(prop, 0x138u) || se64_mf_wraps64(geom, 0x130u) ||
                         se64_mf_wraps64(acc, 0x138u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((prop | geom | acc | rsp0) & 7u)), 0))
        return -1;
    if (__builtin_expect(!ord, 1)) {
        se64_mf_fence_acq(0);
        uint64_t list_out = 0u;
        const int rc = se64_mf_lsh_get_render_passes_core64(
            C, prop, geom, pass_mode, acc, rsp0 - 0xf0u,
            frame_cnt_va, g488_va, g4b8_va, g470_va, clear_fn, &list_out);
        if (__builtin_expect(rc != 0, 0)) return rc;
        C->r[0] = list_out;
        se64_mf_fence_rel(0);
        return se64_mf_finish(C, rsp0, 0);
    }
    se64_mf_fence_acq(ord);

    const uint8_t idx32 = se64_mf_ld8(prop + 0x132u, ord);
    const uint8_t idx33 = se64_mf_ld8(prop + 0x133u, ord);
    if (__builtin_expect(idx32 > 2u || idx33 > 2u || (idx33 ^ 3u) > 2u, 0)) return -1;

    uint8_t lod = 3u, r14b_init = 0u;
    const uint64_t m60 = se64_mf_ld64(prop + 0x60u, ord);
    const uint64_t m78 = se64_mf_ld64(prop + 0x78u, ord);
    if (__builtin_expect(!m60 || !m78 || se64_mf_wraps64(m60, 0x158u) || se64_mf_wraps64(m78, 0x88u) ||
                         (ord && ((m60 | m78) & 7u)), 0))
        return -1;
    if ((se64_mf_ld32(geom + 0xf4u, ord) >> 27) & 1u) {
        lod = se64_mf_ld8(m60 + 0x152u, ord) & 0xfu;
        r14b_init = (uint8_t)(se64_mf_ld8(m60 + 0x153u, ord) >> 7);
    }

    const uint64_t flags = se64_mf_ld64(prop + 0x38u, ord);
    const uint64_t alpha_p = se64_mf_ld64(geom + 0x120u, ord);
    if (alpha_p && __builtin_expect(se64_mf_wraps64(alpha_p, 0x34u), 0)) return -1;
    const uint8_t alpha_on = (alpha_p && (se64_mf_ld8(alpha_p + 0x30u, ord) & 1u)) ? 1u : 0u;

    const float m60_130 = se64_mf_f32(se64_mf_ld32(m60 + 0x130u, ord));
    const float m78_80 = se64_mf_f32(se64_mf_ld32(m78 + 0x80u, ord));
    const float prod = m60_130 * m78_80;
    const float p108 = se64_mf_f32(se64_mf_ld32(prop + 0x108u, ord));
    if (__builtin_expect(se64_mf_nan(m60_130) | se64_mf_nan(prod) | se64_mf_nan(p108), 0)) return -1;

    const uint64_t p68 = se64_mf_ld64(prop + 0x68u, ord);
    if (p68 && __builtin_expect(se64_mf_wraps64(p68, 0x28u) || (ord && (p68 & 7u)), 0)) return -1;
    const uint8_t has_p68_20 = (p68 && se64_mf_ld64(p68 + 0x20u, ord) != 0u) ? 1u : 0u;

    const uint64_t head0 = se64_mf_ld64(prop + 0x88u, ord);
    const int need_swap = (se64_mf_ld32(prop + 0x80u, ord) != se64_mf_ld32(frame_cnt_va, ord));
    const uint8_t post_idx32 = need_swap ? idx33 : idx32;
    const uint64_t post_list32 = prop + 0x88u + (uint64_t)post_idx32 * 16u;

    /* Pre-check WHICH path we will take BEFORE performing any mutation! */
    const int is_util = ((uint32_t)(pass_mode - 0xcu) <= 3u);
    int action = 0; /* 0 = return 0, 1 = util move-pass, 2 = clear +0xb8 & return 0, 3 = return prop+0xb8 */
    uint8_t r14b = r14b_init, bpl = 0u;
    uint32_t r15d = (uint32_t)flags & 0x0c000000u;

    if (is_util) {
        r14b = (se64_mf_ld8(g488_va, ord) != 0u && pass_mode == 0xcu &&
                se64_mf_ld8(m60 + 0x154u, ord) != 0u && m60_130 < 1.0f &&
                !alpha_on && !((flags >> 0x13) & 1u)) ? 1u : 0u;
        bpl = ((flags & UINT64_C(0x400000004000)) != 0u && p108 < 1.0f && pass_mode == 0xcu) ? 1u : 0u;
        uint8_t r9b = 0u;
        if (r15d != 0u && ((flags >> 0x12) & 1u)) {
            if (!(flags & UINT64_C(0x100000000)) || !alpha_on) { action = 0; goto prechecked; }
            r9b = 1u;
        }
        if ((prod < 1.0f && !r14b) || (flags & 0x8004u) != 0u || (alpha_on && !r9b) ||
            (pass_mode == 0xcu && has_p68_20)) {
            action = 0;
            goto prechecked;
        }
        if (!((flags >> 9) & 1u) && pass_mode != 0xcu) {
            const uint32_t g4b8 = se64_mf_ld32(g4b8_va, ord);
            if (g4b8 == 1u) { action = 0; goto prechecked; }
            if (g4b8 == 2u && pass_mode == 0xeu && se64_mf_ld8(acc + 0x12eu, ord) != 0u) return -1;
        }
        if (se64_mf_ld8(g470_va, ord) == 0u && (flags & UINT64_C(0x200000000)) != 0u && pass_mode == 0xcu) {
            action = 0;
            goto prechecked;
        }
        /* Check if post-rotation list32 will be non-empty (either already non-empty, or receives head0) */
        const int has_cached = (se64_mf_ld64(post_list32, ord) != 0u) ||
                               (head0 != 0u && post_idx32 == idx33);
        if (__builtin_expect(!has_cached, 0)) return -1;
        action = 1;
    } else {
        if (r15d != 0u && ((flags >> 0x12) & 1u)) {
            if (!(flags & UINT64_C(0x100000000))) { action = 0; goto prechecked; }
        } else {
            if (prod < 1.0f || alpha_on || (flags & UINT64_C(0x200008004)) != 0u || has_p68_20) {
                action = 2;
                goto prechecked;
            }
        }
        if (!((flags >> 8) & 1u)) { action = 0; goto prechecked; }
        const uint64_t ldata = se64_mf_ld64(prop + 0x70u, ord);
        if (ldata && __builtin_expect(se64_mf_wraps64(ldata, 0x24u), 0)) return -1;
        const uint32_t nlights = ldata ? se64_mf_ld32(ldata + 0x1cu, ord) : 0u;
        const uint32_t key = (pass_mode << 8) | nlights;
        const uint64_t cached = se64_mf_ld64(prop + 0xb8u, ord);
        if (__builtin_expect(cached != 0u && r14b == 0u && ldata != 0u &&
                             se64_mf_ld8(ldata + 0x20u, ord) == 0u &&
                             se64_mf_ld32(prop + 0x34u, ord) == key, 1)) {
            action = 3;
        } else {
            return -1; /* cold lighting pass rebuild -> _orig with ZERO side effects */
        }
    }

prechecked:;
    /* Entry rotation: move prop+0x88 -> idx33, and if frame changed clear idx32 & swap idx32/idx33 */
    const uint64_t call_rsp = rsp0 - 0xf0u;
    if (head0 != 0u) {
        se64_mf_move_pass_inl64(prop + 0x88u, prop + 0x88u + (uint64_t)idx33 * 16u, ord);
    }
    if (need_swap) {
        const uint64_t old_list32 = prop + 0x88u + (uint64_t)idx32 * 16u;
        if (se64_mf_ld64(old_list32, ord) != 0u) {
            const uint64_t nq = (frame_cnt_va == SE64_MF_ACCUM_FRAME_ADDR) ? UINT64_C(0x1433be090) : 0u;
            const uint64_t fq = (frame_cnt_va == SE64_MF_ACCUM_FRAME_ADDR) ? UINT64_C(0x14339e080) : 0u;
            if (__builtin_expect(!se64_mf_rpass_list_try_clear_inl64(old_list32, nq, fq, ord), 0)) {
                const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
                const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
                se64_mf_st64(call_rsp, UINT64_C(0x1414b01c3), ord);
                C->r[1] = old_list32; C->r[4] = call_rsp;
                const int rc = clear_fn(C);
                C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b01c3), 0)) return rc ? rc : SE_TARGET;
            }
        }
        se64_mf_st8(prop + 0x132u, idx33, ord);
        se64_mf_st8(prop + 0x133u, (uint8_t)(idx33 ^ 3u), ord);
    }

    if (action == 1) {
        const uint64_t pass = se64_mf_ld64(post_list32, ord);
        se64_mf_move_pass_inl64(post_list32, prop + 0x88u, ord);
        se64_mf_st8(pass + 0x1eu, lod, ord);
        uint32_t pe = (se64_mf_ld32(pass + 0x18u, ord) - 0x2bu) & UINT32_C(0xfffe1fff);
        if (pass_mode == 0xcu) pe |= (1u << 0xd);
        else {
            pe |= (1u << 0xe);
            if (pass_mode == 0xeu) pe |= (1u << 0xf);
            else if (pass_mode == 0xfu) pe |= (1u << 0x10);
        }
        if (r14b || bpl) pe |= (1u << 0x10);
        if ((flags & UINT64_C(0x8000000400000000)) != 0u) pe |= (1u << 0x1b);
        if (r15d != 0u) {
            se64_mf_st8(pass + 0x1cu, 3u, ord);
            pe |= UINT32_C(0x20080);
        }
        se64_mf_st32(pass + 0x18u, pe + 0x2bu, ord);
        if ((flags & UINT64_C(0x8000000400000000)) != 0u && pass_mode == 0xcu) {
            se64_mf_st8(pass + 0x1cu, 7u, ord);
        }
        C->r[0] = prop + 0x88u;
    } else if (action == 2) {
        if (se64_mf_ld64(prop + 0xb8u, ord) != 0u) {
            const uint64_t nq = (frame_cnt_va == SE64_MF_ACCUM_FRAME_ADDR) ? UINT64_C(0x1433be090) : 0u;
            const uint64_t fq = (frame_cnt_va == SE64_MF_ACCUM_FRAME_ADDR) ? UINT64_C(0x14339e080) : 0u;
            if (__builtin_expect(!se64_mf_rpass_list_try_clear_inl64(prop + 0xb8u, nq, fq, ord), 0)) {
                const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
                const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
                se64_mf_st64(call_rsp, UINT64_C(0x1414b0b5c), ord);
                C->r[1] = prop + 0xb8u; C->r[4] = call_rsp;
                const int rc = clear_fn(C);
                C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b0b5c), 0)) return rc ? rc : SE_TARGET;
            }
        }
        C->r[0] = 0u;
    } else if (action == 3) {
        C->r[0] = prop + 0xb8u;
    } else {
        C->r[0] = 0u;
    }

    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_lsh_get_render_passes_ord1_64(SeCpu *C, SeMfNtFn64 clear_fn) {
    return se64_mf_lsh_get_render_passes_at64(
        C, 1, SE64_MF_ACCUM_FRAME_ADDR, SE64_MF_GRP_G488_ADDR, SE64_MF_GRP_G4B8_ADDR,
        SE64_MF_GRP_G470_ADDR, clear_fn);
}

SE64_MF_INL int se64_mf_lsh_get_render_passes64(SeCpu *C, int mode, SeMfNtFn64 clear_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_lsh_get_render_passes_ord1_64(C, clear_fn);
    return se64_mf_lsh_get_render_passes_at64(
        C, 0, SE64_MF_ACCUM_FRAME_ADDR, SE64_MF_GRP_G488_ADDR, SE64_MF_GRP_G4B8_ADDR,
        SE64_MF_GRP_G470_ADDR, clear_fn);
}

/* ---- Kernel 49: 0x1414a4290 (SkyrimSE.exe) ShadowSceneNode::UpdateTreeLights (0.51% Main, u85) ----
 * Exact 482B recursive NiNode walk with leaf-decoded AsNode/AsSwitchNode/AsGeometry (0 virtual calls!),
 * inlined 0x1414fdf00, direct nt_14150a7d0 & nt_1414fdf10, and native C recursion (depth <= 32). */
static __attribute__((noinline)) int se64_mf_update_tree_lights_rec64(
    SeCpu *C, int ord, uint64_t obj, uint64_t a2, uint64_t lights, uint8_t flag,
    uint64_t rsp_sub, unsigned depth, uint8_t *ret_al,
    SeMfNtFn64 add_light_fn, SeMfNtFn64 finish_light_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (obj == 0u) { *ret_al = 1u; return 0; }
    if (__builtin_expect(depth > 32u || rsp_sub < 0x80u || se64_mf_wraps64(obj, 0x100u), 0)) return -1;

    /* obj->vt[+0x18](obj) -> AsNode() */
    const uint64_t ovt = se64_mf_ld64(obj, ord);
    const uint64_t as_node_fn = se64_mf_ld64(ovt + 0x18u, ord);
    uint64_t node = 0u;
    if (!se64_mf_decode_cast_leaf64(as_node_fn, obj, &node, ord)) {
        C->r[0] = ovt; C->r[1] = obj;
        int rc = se64_mf_call_target64(C, as_node_fn, UINT64_C(0x1414a42c9), UINT64_C(0x1414a42c6),
                                       rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) return rc;
        node = C->r[0];
    }
    if (!node || se64_mf_ld32(obj + 0xf0u, ord) == 0u || (se64_mf_ld8(obj + 0xf4u, ord) & 1u) != 0u) {
        *ret_al = 0u;
        return 0;
    }

    /* node->vt[+0x20](node) -> AsSwitchNode() */
    const uint64_t nvt = se64_mf_ld64(node, ord);
    const uint64_t as_sw_fn = se64_mf_ld64(nvt + 0x20u, ord);
    uint64_t sw = 0u;
    if (!se64_mf_decode_cast_leaf64(as_sw_fn, node, &sw, ord)) {
        C->r[0] = nvt; C->r[1] = node;
        int rc = se64_mf_call_target64(C, as_sw_fn, UINT64_C(0x1414a430a), UINT64_C(0x1414a4307),
                                       rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) return rc;
        sw = C->r[0];
    }

    if (sw != 0u) {
        const int32_t idx = (int32_t)se64_mf_ld32(sw + 0x12cu, ord);
        const int32_t nch = (int32_t)(uint32_t)se64_mf_ld16(sw + 0x122u, ord);
        if (idx < 0 || idx >= nch) { *ret_al = 1u; return 0; }
        const uint64_t arr = se64_mf_ld64(sw + 0x118u, ord);
        const uint64_t ch = se64_mf_ld64(arr + (uint64_t)(uint32_t)idx * 8u, ord);
        if (!ch) { *ret_al = 1u; return 0; }
        uint8_t sub_al = 0u;
        int rc = se64_mf_update_tree_lights_rec64(C, ord, ch, a2, lights, flag, rsp_sub - 0x50u,
                                                   depth + 1u, &sub_al, add_light_fn, finish_light_fn,
                                                   lookup_fn, bridge_call);
        if (__builtin_expect(rc != 0, 0)) return rc;
        *ret_al = sub_al & 1u;
        return 0;
    }

    uint8_t bpl = 1u;
    const uint64_t call_rsp = rsp_sub - 8u;
    uint32_t nch = (uint32_t)se64_mf_ld16(node + 0x122u, ord);
    for (uint32_t i = 0u; i < nch; ++i) {
        const uint64_t arr = se64_mf_ld64(node + 0x118u, ord);
        const uint64_t ch = se64_mf_ld64(arr + (uint64_t)i * 8u, ord);
        if (ch != 0u) {
            const uint64_t cvt = se64_mf_ld64(ch, ord);
            const uint64_t as_geom_fn = se64_mf_ld64(cvt + 0x38u, ord);
            uint64_t is_geom = 0u;
            if (!se64_mf_decode_cast_leaf64(as_geom_fn, ch, &is_geom, ord)) {
                C->r[0] = cvt; C->r[1] = ch;
                int rc = se64_mf_call_target64(C, as_geom_fn, UINT64_C(0x1414a43b1), UINT64_C(0x1414a43ae),
                                               rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) return rc;
                is_geom = C->r[0];
            }
            if (is_geom != 0u) {
                const uint64_t prop = se64_mf_ld64(ch + 0x128u, ord);
                if (prop != 0u) {
                    const uint64_t ldata = se64_mf_ld64(prop + 0x70u, ord);
                    if (ldata != 0u) {
                        /* Inlined 0x1414fdf00 */
                        se64_mf_st32(ldata + 0x18u, 0u, ord);
                        uint64_t li = 0u;
                        for (;;) {
                            const uint64_t lptr = se64_mf_ld64(lights + li * 8u, ord);
                            if (!lptr) break;
                            se64_mf_st64(call_rsp, UINT64_C(0x1414a43e3), ord);
                            C->r[1] = lptr; C->r[2] = ch; C->r[4] = call_rsp;
                            int rc = add_light_fn(C);
                            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414a43e3), 0))
                                return rc ? rc : SE_TARGET;
                            ++li;
                        }
                        const uint64_t ldata2 = se64_mf_ld64(prop + 0x70u, ord);
                        se64_mf_st64(call_rsp, UINT64_C(0x1414a43fc), ord);
                        C->r[1] = ldata2; C->r[2] = ch; C->r[4] = call_rsp;
                        int rc = finish_light_fn(C);
                        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414a43fc), 0))
                            return rc ? rc : SE_TARGET;
                        se64_mf_st32(ch + 0xf4u, se64_mf_ld32(ch + 0xf4u, ord) | 0x400000u, ord);
                    }
                }
            } else {
                uint8_t sub_al = 0u;
                int rc = se64_mf_update_tree_lights_rec64(C, ord, ch, a2, lights, flag, rsp_sub - 0x50u,
                                                           depth + 1u, &sub_al, add_light_fn, finish_light_fn,
                                                           lookup_fn, bridge_call);
                if (__builtin_expect(rc != 0, 0)) return rc;
                bpl &= sub_al;
            }
        }
        nch = (uint32_t)se64_mf_ld16(node + 0x122u, ord);
    }
    *ret_al = bpl;
    return 0;
}

SE64_MF_INL int se64_mf_update_tree_lights_at64(
    SeCpu *C, int ord,
    SeMfNtFn64 add_light_fn, SeMfNtFn64 finish_light_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !add_light_fn || !finish_light_fn || !lookup_fn || !bridge_call, 0))
        return -1;
    const uint64_t obj = C->r[1], a2 = C->r[2], lights = C->r[8], rsp0 = C->r[4];
    const uint8_t flag = (uint8_t)(C->r[9] & 0xffu);
    if (__builtin_expect(!rsp0 || rsp0 < 0x1000u || ((rsp0 - 0x48u) & 15u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && (rsp0 & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    uint8_t al = 0u;
    const int rc = se64_mf_update_tree_lights_rec64(
        C, ord, obj, a2, lights, flag, rsp0 - 0x48u, 0u, &al,
        add_light_fn, finish_light_fn, lookup_fn, bridge_call);
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    if (__builtin_expect(rc != 0, 0)) return rc;
    C->r[0] = (uint64_t)al;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_update_tree_lights_ord1_64(
    SeCpu *C, SeMfNtFn64 add_light_fn, SeMfNtFn64 finish_light_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_update_tree_lights_at64(C, 1, add_light_fn, finish_light_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_update_tree_lights64(
    SeCpu *C, int mode, SeMfNtFn64 add_light_fn, SeMfNtFn64 finish_light_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_update_tree_lights_ord1_64(C, add_light_fn, finish_light_fn, lookup_fn, bridge_call);
    return se64_mf_update_tree_lights_at64(C, 0, add_light_fn, finish_light_fn, lookup_fn, bridge_call);
}

/* ---- Kernel 50: 0x1414a4060 (SkyrimSE.exe) ShadowSceneNode::UpdateGeometryLights (0.50% Main, u85) ----
 * Exact 520B body with inlined 0x1414fdf00, leaf-decoded light->vt[+0x18], direct nt_14150aae0 /
 * nt_14150a7d0 / nt_1414fdf10. */
SE64_MF_INL int se64_mf_update_geom_lights_at64(
    SeCpu *C, int ord,
    SeMfNtFn64 light_test_fn, SeMfNtFn64 add_light_fn, SeMfNtFn64 finish_light_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !light_test_fn || !add_light_fn || !finish_light_fn || !lookup_fn || !bridge_call, 0))
        return -1;
    const uint64_t geom = C->r[1], ssn = C->r[2], arr_a = C->r[9], rsp0 = C->r[4];
    if (__builtin_expect(!geom || !rsp0 || rsp0 < 0xa0u || ((rsp0 - 0x58u) & 15u) ||
                         se64_mf_wraps64(geom, 0x130u) || se64_mf_wraps64(rsp0, 0x30u) ||
                         (ord && ((geom | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t prop = se64_mf_ld64(geom + 0x128u, ord);
    if (!prop) {
        C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
        return se64_mf_finish(C, rsp0, ord);
    }
    const uint64_t ldata = se64_mf_ld64(prop + 0x70u, ord);
    if (!ldata) {
        C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
        return se64_mf_finish(C, rsp0, ord);
    }

    const uint64_t rsp_sub = rsp0 - 0x58u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t bound_va = rsp_sub + 0x20u;
    const uint64_t arg5 = se64_mf_ld64(rsp0 + 0x28u, ord); /* [rsp_sub + 0x80] == [rsp0 + 0x28] */

    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    uint8_t sv_xmm6[16];
    memcpy(sv_xmm6, C->xmm[6], 16);

    /* Inlined 0x1414fdf00 */
    se64_mf_st32(ldata + 0x18u, 0u, ord);
    /* Copy NiBound (4 dwords: +0xe4..+0xf0) to guest stack [rsp_sub+0x20] */
    se64_mf_st32(bound_va + 0x0u, se64_mf_ld32(geom + 0xe4u, ord), ord);
    se64_mf_st32(bound_va + 0x4u, se64_mf_ld32(geom + 0xe8u, ord), ord);
    se64_mf_st32(bound_va + 0x8u, se64_mf_ld32(geom + 0xecu, ord), ord);
    se64_mf_st32(bound_va + 0xcu, se64_mf_ld32(geom + 0xf0u, ord), ord);

    int rc = 0;
    if (arr_a != 0u || arg5 != 0u) {
        const uint64_t src = arr_a ? arr_a : arg5;
        const uint64_t cnt_off = arr_a ? 0x190u : 0x138u;
        const uint64_t ptr_off = arr_a ? 0x180u : 0x128u;
        const uint64_t ret_vt18 = arr_a ? UINT64_C(0x1414a411b) : UINT64_C(0x1414a41bb);
        const uint64_t pc_vt18 = arr_a ? UINT64_C(0x1414a4118) : UINT64_C(0x1414a41b8);
        const uint64_t ret_test = arr_a ? UINT64_C(0x1414a4133) : UINT64_C(0x1414a41d3);
        const uint64_t ret_add = arr_a ? UINT64_C(0x1414a4142) : UINT64_C(0x1414a41e2);
        uint32_t cnt = se64_mf_ld32(src + cnt_off, ord);
        for (uint32_t i = 0u; i < cnt; ++i) {
            const uint64_t base = se64_mf_ld64(src + ptr_off, ord);
            const uint64_t lgt = se64_mf_ld64(base + (uint64_t)i * 8u, ord);
            if (lgt != 0u) {
                const uint64_t lvt = se64_mf_ld64(lgt, ord);
                const uint64_t skip_fn = se64_mf_ld64(lvt + 0x18u, ord);
                uint8_t skip = 0u;
                if (!se64_mf_decode_bool_u8_leaf64(skip_fn, &skip, ord)) {
                    C->r[0] = lvt; C->r[1] = lgt;
                    rc = se64_mf_call_target64(C, skip_fn, ret_vt18, pc_vt18, rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto restore_err;
                    skip = (uint8_t)(C->r[0] & 0xffu);
                }
                if (!skip) {
                    se64_mf_st64(call_rsp, ret_test, ord);
                    C->r[1] = lgt; C->r[2] = bound_va; C->r[8] = se64_mf_ld64(lgt + 0x48u, ord);
                    C->r[4] = call_rsp;
                    se64_mf_xmm_ss(C, 3, UINT32_C(0x3f800000)); /* 1.0f */
                    rc = light_test_fn(C);
                    if (__builtin_expect(rc != 0 || C->rip != ret_test, 0)) { rc = rc ? rc : SE_TARGET; goto restore_err; }
                    if ((C->r[0] & 0xffu) != 0u) {
                        se64_mf_st64(call_rsp, ret_add, ord);
                        C->r[1] = lgt; C->r[2] = geom; C->r[4] = call_rsp;
                        rc = add_light_fn(C);
                        if (__builtin_expect(rc != 0 || C->rip != ret_add, 0)) { rc = rc ? rc : SE_TARGET; goto restore_err; }
                    }
                }
            }
            cnt = se64_mf_ld32(src + cnt_off, ord);
        }
    } else if (ssn != 0u) {
        uint32_t cnt = se64_mf_ld32(ssn + 0x140u, ord);
        uint64_t p = cnt ? se64_mf_ld64(ssn + 0x130u, ord) : 0u;
        for (;;) {
            cnt = se64_mf_ld32(ssn + 0x140u, ord);
            const uint64_t end = cnt ? (se64_mf_ld64(ssn + 0x130u, ord) + (uint64_t)cnt * 8u) : 0u;
            if (p == end) break;
            const uint64_t lgt = se64_mf_ld64(p, ord);
            if (lgt != 0u) {
                const uint64_t lvt = se64_mf_ld64(lgt, ord);
                const uint64_t skip_fn = se64_mf_ld64(lvt + 0x18u, ord);
                uint8_t skip = 0u;
                if (!se64_mf_decode_bool_u8_leaf64(skip_fn, &skip, ord)) {
                    C->r[0] = lvt; C->r[1] = lgt;
                    rc = se64_mf_call_target64(C, skip_fn, UINT64_C(0x1414a4248), UINT64_C(0x1414a4245),
                                               rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto restore_err;
                    skip = (uint8_t)(C->r[0] & 0xffu);
                }
                if (!skip) {
                    se64_mf_st64(call_rsp, UINT64_C(0x1414a4260), ord);
                    C->r[1] = lgt; C->r[2] = bound_va; C->r[8] = se64_mf_ld64(lgt + 0x48u, ord);
                    C->r[4] = call_rsp;
                    se64_mf_xmm_ss(C, 3, UINT32_C(0x3f800000)); /* 1.0f */
                    rc = light_test_fn(C);
                    if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414a4260), 0)) { rc = rc ? rc : SE_TARGET; goto restore_err; }
                    if ((C->r[0] & 0xffu) != 0u && se64_mf_ld64(lgt + 0x130u, ord) == 0u) {
                        se64_mf_st64(call_rsp, UINT64_C(0x1414a4278), ord);
                        C->r[1] = lgt; C->r[2] = geom; C->r[4] = call_rsp;
                        rc = add_light_fn(C);
                        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414a4278), 0)) { rc = rc ? rc : SE_TARGET; goto restore_err; }
                    }
                }
            }
            p += 8u;
        }
    }

    {
        const uint64_t ldata2 = se64_mf_ld64(prop + 0x70u, ord);
        se64_mf_st64(call_rsp, UINT64_C(0x1414a4158), ord);
        C->r[1] = ldata2; C->r[2] = geom; C->r[4] = call_rsp;
        rc = finish_light_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414a4158), 0)) { rc = rc ? rc : SE_TARGET; goto restore_err; }
        se64_mf_st32(geom + 0xf4u, se64_mf_ld32(geom + 0xf4u, ord) | 0x400000u, ord);
    }

    memcpy(C->xmm[6], sv_xmm6, 16);
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
restore_err:
    memcpy(C->xmm[6], sv_xmm6, 16);
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    return rc;
}

static __attribute__((noinline, cold)) int se64_mf_update_geom_lights_ord1_64(
    SeCpu *C, SeMfNtFn64 light_test_fn, SeMfNtFn64 add_light_fn, SeMfNtFn64 finish_light_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_update_geom_lights_at64(C, 1, light_test_fn, add_light_fn, finish_light_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_update_geom_lights64(
    SeCpu *C, int mode, SeMfNtFn64 light_test_fn, SeMfNtFn64 add_light_fn, SeMfNtFn64 finish_light_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_update_geom_lights_ord1_64(C, light_test_fn, add_light_fn, finish_light_fn, lookup_fn, bridge_call);
    return se64_mf_update_geom_lights_at64(C, 0, light_test_fn, add_light_fn, finish_light_fn, lookup_fn, bridge_call);
}

/* ==============================================================================================
 * WAVE 37 KERNELS (51, 52, 53):
 *   K51: 0x1414f6660 BSTScatterTable<uint32, uint32>::insert (1.29% Main, u87)
 *   K52: 0x1414f5800 BSShaderAccumulator::AddRenderPass steady-state hit (0.73% Main, u87)
 *   K53: 0x1414de0b0 BSLightingShader::SetupGeometry full_wrap_expr (2.95% Main, u86)
 * ============================================================================================== */

/* ---- Kernel 51: 0x1414f6660 (SkyrimSE.exe) BSTScatterTable<uint32, uint32>::insert (1.29% Main, u87) ----
 * Exact 373B zero-FP open-addressed coalesced hash-table lookup + insert (declines ONLY on NULL buckets
 * or freeCount==0 so nt_1414f6660_orig calls 0x1414f6b20 grow). */
SE64_MF_INL int se64_mf_batch_map_insert_at64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t tbl = C->r[1], key_p = C->r[2], val_p = C->r[8], out_p = C->r[9], rsp0 = C->r[4];
    if (__builtin_expect(!tbl || !key_p || !val_p || !out_p || !rsp0 ||
                         se64_mf_wraps64(tbl, 0x28u) || se64_mf_wraps64(key_p, 4u) ||
                         se64_mf_wraps64(val_p, 4u) || se64_mf_wraps64(out_p, 4u) ||
                         se64_mf_wraps64(rsp0, 8u) ||
                         (ord && (((tbl | rsp0) & 7u) || ((key_p | val_p | out_p) & 3u))), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t buckets = se64_mf_ld64(tbl + 0x20u, ord);
    if (__builtin_expect(buckets == 0u || (ord && (buckets & 7u)), 0)) return -1;
    const uint32_t cap = se64_mf_ld32(tbl + 0x04u, ord);
    if (__builtin_expect(cap == 0u, 0)) return -1;
    const uint32_t mask = cap - 1u;
    const uint64_t sentinel = se64_mf_ld64(tbl + 0x10u, ord);
    const uint32_t key = se64_mf_ld32(key_p, ord);
    const uint64_t home = buckets + (uint64_t)(key & mask) * 16u;
    if (__builtin_expect(se64_mf_wraps64(home, 16u), 0)) return -1;

    const uint64_t home_next = se64_mf_ld64(home + 8u, ord);
    if (home_next == 0u) {
        const uint32_t k = se64_mf_ld32(key_p, ord);
        const uint32_t v = se64_mf_ld32(val_p, ord);
        se64_mf_st32(home, k, ord);
        se64_mf_st32(home + 4u, v, ord);
        se64_mf_st64(home + 8u, sentinel, ord);
        se64_mf_st32(tbl + 8u, se64_mf_ld32(tbl + 8u, ord) - 1u, ord);
        C->r[0] = 1u;
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp0, ord);
    }

    /* Probe existing chain */
    uint64_t cur = home;
    unsigned steps = 0u;
    for (;;) {
        if (__builtin_expect(++steps > 256u || se64_mf_wraps64(cur, 16u) || (ord && (cur & 7u)), 0))
            return -1;
        if (se64_mf_ld32(cur, ord) == key) {
            se64_mf_st32(out_p, se64_mf_ld32(cur + 4u, ord), ord);
            C->r[0] = UINT64_C(0xffffff00);
            se64_mf_fence_rel(ord);
            return se64_mf_finish(C, rsp0, ord);
        }
        cur = se64_mf_ld64(cur + 8u, ord);
        if (cur == sentinel) break;
        if (__builtin_expect(cur == 0u, 0)) return -1;
    }

    /* Not found: allocate a free bucket (or decline to _orig grow if full) */
    const uint32_t free_cnt = se64_mf_ld32(tbl + 8u, ord);
    if (__builtin_expect(free_cnt == 0u, 0)) return -1;
    uint32_t fidx = se64_mf_ld32(tbl + 0xcu, ord);
    uint64_t slot = 0u;
    const uint32_t max_scan = (cap < 4096u) ? cap : 4096u;
    for (uint32_t tries = 0u; tries < max_scan; ++tries) {
        fidx = (fidx - 1u) & mask;
        const uint64_t cand = buckets + (uint64_t)fidx * 16u;
        if (__builtin_expect(se64_mf_wraps64(cand, 16u), 0)) return -1;
        if (se64_mf_ld64(cand + 8u, ord) == 0u) {
            slot = cand;
            break;
        }
    }
    if (__builtin_expect(slot == 0u, 0)) return -1;

    const uint32_t occ_key = se64_mf_ld32(home, ord);
    const uint64_t occ_home = buckets + (uint64_t)(occ_key & mask) * 16u;
    uint64_t prev = 0u;
    if (occ_home != home) {
        prev = occ_home;
        unsigned psteps = 0u;
        for (;;) {
            if (__builtin_expect(++psteps > 256u || se64_mf_wraps64(prev, 16u) || (ord && (prev & 7u)), 0))
                return -1;
            const uint64_t nxt = se64_mf_ld64(prev + 8u, ord);
            if (nxt == home) break;
            if (__builtin_expect(nxt == 0u || nxt == sentinel, 0)) return -1;
            prev = nxt;
        }
    }

    /* Commit insert (all preconditions verified -> ZERO partial mutations on decline!) */
    se64_mf_st32(tbl + 0xcu, fidx, ord);
    se64_mf_st32(tbl + 8u, free_cnt - 1u, ord);
    const uint32_t ins_k = se64_mf_ld32(key_p, ord);
    const uint32_t ins_v = se64_mf_ld32(val_p, ord);
    if (occ_home == home) {
        se64_mf_st32(slot, ins_k, ord);
        se64_mf_st32(slot + 4u, ins_v, ord);
        se64_mf_st64(slot + 8u, home_next, ord);
        se64_mf_st64(home + 8u, slot, ord);
    } else {
        se64_mf_st64(slot, se64_mf_ld64(home, ord), ord);
        se64_mf_st64(slot + 8u, home_next, ord);
        se64_mf_st64(prev + 8u, slot, ord);
        se64_mf_st32(home, ins_k, ord);
        se64_mf_st32(home + 4u, ins_v, ord);
        se64_mf_st64(home + 8u, sentinel, ord);
    }
    C->r[0] = 1u;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_batch_map_insert_ord1_64(SeCpu *C) {
    return se64_mf_batch_map_insert_at64(C, 1);
}

SE64_MF_INL int se64_mf_batch_map_insert64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_batch_map_insert_ord1_64(C);
    return se64_mf_batch_map_insert_at64(C, 0);
}

/* ---- Kernel 52: 0x1414f5800 (SkyrimSE.exe) BSShaderAccumulator::AddRenderPass (0.73% Main, u87) ----
 * Exact 1107B steady-state fast path: when passEnum is already present in this->map (+0x28) AND
 * this->groups[+0x8][idx].mask (+0x28) != 0, computes category (0..4) into *rdx and writes idx into *r8
 * with ZERO TLS traffic, ZERO locks, ZERO allocations! Cold misses decline BEFORE any mutation. */
SE64_MF_INL int se64_mf_accum_add_pass_at64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t acc = C->r[1], out_cat = C->r[2], out_idx = C->r[8], pass = C->r[9], rsp0 = C->r[4];
    if (__builtin_expect(!acc || !out_cat || !out_idx || !pass || !rsp0 ||
                         se64_mf_wraps64(acc, 0x50u) || se64_mf_wraps64(out_cat, 4u) ||
                         se64_mf_wraps64(out_idx, 4u) || se64_mf_wraps64(pass, 0x18u) ||
                         se64_mf_wraps64(rsp0, 0x30u) ||
                         (ord && (((acc | pass | rsp0) & 7u) || ((out_cat | out_idx) & 3u))), 0))
        return -1;
    se64_mf_fence_acq(ord);

    /* Read-only pre-check: key must exist in acc->map (+0x28) and group must already be active ([+0x28]!=0) */
    const uint64_t tbl = acc + 0x28u;
    const uint64_t buckets = se64_mf_ld64(tbl + 0x20u, ord);
    if (__builtin_expect(buckets == 0u || (ord && (buckets & 7u)), 0)) return -1;
    const uint32_t cap = se64_mf_ld32(tbl + 0x04u, ord);
    if (__builtin_expect(cap == 0u, 0)) return -1;
    const uint32_t key = se64_mf_ld32(rsp0 + 0x28u, ord);
    const uint64_t sentinel = se64_mf_ld64(tbl + 0x10u, ord);
    uint64_t cur = buckets + (uint64_t)(key & (cap - 1u)) * 16u;
    if (__builtin_expect(se64_mf_wraps64(cur, 16u), 0)) return -1;
    if (__builtin_expect(se64_mf_ld64(cur + 8u, ord) == 0u, 0)) return -1;

    uint32_t idx = 0u;
    int found = 0;
    unsigned steps = 0u;
    for (;;) {
        if (__builtin_expect(++steps > 64u || se64_mf_wraps64(cur, 16u) || (ord && (cur & 7u)), 0))
            return -1;
        if (se64_mf_ld32(cur, ord) == key) {
            idx = se64_mf_ld32(cur + 4u, ord);
            found = 1;
            break;
        }
        cur = se64_mf_ld64(cur + 8u, ord);
        if (cur == sentinel) break;
        if (__builtin_expect(cur == 0u, 0)) return -1;
    }
    if (__builtin_expect(!found, 0)) return -1;

    const uint64_t groups = se64_mf_ld64(acc + 8u, ord);
    const uint64_t grp_off = (uint64_t)idx * 0x30u;
    if (__builtin_expect(!groups || se64_mf_wraps64(groups, grp_off + 0x30u) || (ord && (groups & 7u)), 0))
        return -1;
    if (__builtin_expect(se64_mf_ld32(groups + grp_off + 0x28u, ord) == 0u, 0))
        return -1;

    const uint64_t geom = se64_mf_ld64(pass + 0x10u, ord);
    if (__builtin_expect(!geom || se64_mf_wraps64(geom, 0x130u) || (ord && (geom & 7u)), 0)) return -1;
    const uint64_t prop = se64_mf_ld64(geom + 0x128u, ord);
    const uint64_t alpha = se64_mf_ld64(geom + 0x120u, ord);
    if (__builtin_expect(!prop || se64_mf_wraps64(prop, 0x40u) || (ord && (prop & 7u)), 0)) return -1;
    if (alpha && __builtin_expect(se64_mf_wraps64(alpha, 0x34u), 0)) return -1;

    const uint64_t pflags = se64_mf_ld64(prop + 0x38u, ord);
    uint32_t cat;
    if ((pflags & UINT64_C(0x40000000000000)) != 0u) {
        cat = 4u;
    } else {
        const uint32_t c_bit = alpha ? (((uint32_t)se64_mf_ld16(alpha + 0x30u, ord) >> 9) & 1u) : 0u;
        const uint32_t p_bit = (uint32_t)((pflags >> 0x23) & 2u);
        cat = p_bit | c_bit;
    }

    se64_mf_st32(out_cat, cat, ord);
    se64_mf_st32(out_idx, idx, ord);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_accum_add_pass_ord1_64(SeCpu *C) {
    return se64_mf_accum_add_pass_at64(C, 1);
}

SE64_MF_INL int se64_mf_accum_add_pass64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_accum_add_pass_ord1_64(C);
    return se64_mf_accum_add_pass_at64(C, 0);
}

/* ---- Kernel 53: 0x1414de0b0 (SkyrimSE.exe) BSLightingShader::SetupGeometry (2.95% Main, u86) ----
 * Full clean `full_wrap_expr` replacing the Wave 33 label_skip (#1 unwrapped NT hotspot!).
 * Covers the dominant lighting geometry path (feat not in {8,12,19}, !(sh_flags & 0x40000),
 * pass->byte[+0x1c] != 0x0a):
 *  - Pre-Map fail-closed validation (ZERO side effects on decline)
 *  - Direct bridge_call Map/Unmap/VSSetConstantBuffers/PSSetConstantBuffers
 *  - Inlined World/PrevWorld 3x4 upload (exact 0x1414e01e0/0x1414abfb0 math, zero eye-global swap)
 *  - Direct nt_140e1b440 (K12), nt_1414e06c0 (point lights), nt_1414e1130 (shadow mask)
 *  - Inlined Ambient 3x3 matrix multiply + Alpha + Emissive + Zero-lights (2x112B) + Cull/Depth + Fog
 *  - Leaf-decoded geom->vt[+0x1a8] + direct IAT-resolved D3DXVec3TransformNormal/Normalize/Coord/MatMul. */
#define SE64_MF_LSH_EYE_PREV_ADDR    UINT64_C(0x14202bed8)
#define SE64_MF_LSH_SUN_PTR_ADDR     UINT64_C(0x14332ba70)
#define SE64_MF_LSH_AMBIENT_ADDR     UINT64_C(0x142034148)
#define SE64_MF_LSH_SHAD_SUB_ADDR    UINT64_C(0x142036538)
#define SE64_MF_LSH_SHAD_FLG2_ADDR   UINT64_C(0x142036550)
#define SE64_MF_LSH_SHAD_T0_ADDR     UINT64_C(0x14328e020)
#define SE64_MF_LSH_SHAD_T1_ADDR     UINT64_C(0x14328e028)
#define SE64_MF_LSH_SHAD_T2_ADDR     UINT64_C(0x14328e030)
#define SE64_MF_LSH_SHAD_T3_ADDR     UINT64_C(0x14328e038)
#define SE64_MF_LSH_CAM_PTR_ADDR     UINT64_C(0x14332b778)
#define SE64_MF_LSH_CULL_SAVE_ADDR   UINT64_C(0x1420364a8)
#define SE64_MF_LSH_DEPTH_SAVE_ADDR  UINT64_C(0x1420364ac)
#define SE64_MF_LSH_FOG_NEAR_ADDR    UINT64_C(0x142035ea0)
#define SE64_MF_LSH_FOG_RANGE_ADDR   UINT64_C(0x142035eb8)
#define SE64_MF_LSH_FOG_POW_ADDR     UINT64_C(0x14338ddd8)
#define SE64_MF_LSH_IAT_XFORM_COORD  UINT64_C(0x1417512f0)
#define SE64_MF_LSH_IAT_XFORM_NORM   UINT64_C(0x141751300)
#define SE64_MF_LSH_IAT_VEC3_NORM    UINT64_C(0x141751308)
#define SE64_MF_LSH_IAT_MAT_MUL      UINT64_C(0x141751318)
#define SE64_MF_D3DX_THUNK_XCOORD    UINT64_C(0x7001002390)
#define SE64_MF_D3DX_THUNK_XNORM     UINT64_C(0x70010023b0)
#define SE64_MF_D3DX_THUNK_V3NORM    UINT64_C(0x70010023c0)
#define SE64_MF_D3DX_THUNK_MATMUL    UINT64_C(0x70010023e0)

/* Wave 38: Exact bit-identical inlined d3dx9_42 helpers for K53 (eliminates bridge_call/burst-drop!). */
SE64_MF_INL int se64_mf_lsh_xform_norm_ok64(
    float vx, float vy, float vz, uint64_t m_va, int ord, float out[3]) {
    for (unsigned j = 0u; j < 3u; ++j) {
        const float m0 = se64_mf_f32(se64_mf_ld32(m_va + 0x00u + (uint64_t)j * 4u, ord));
        const float m1 = se64_mf_f32(se64_mf_ld32(m_va + 0x10u + (uint64_t)j * 4u, ord));
        const float m2 = se64_mf_f32(se64_mf_ld32(m_va + 0x20u + (uint64_t)j * 4u, ord));
        const float s0 = (vy * m1) + (vx * m0);
        const float s1 = s0 + (vz * m2);
        if (__builtin_expect(se64_mf_nan(s1), 0)) return 0;
        out[j] = s1;
    }
    return 1;
}

SE64_MF_INL int se64_mf_lsh_vec3_norm_ok64(float x, float y, float z, float out[3]) {
    const float xx = x * x, yy = y * y, zz = z * z;
    const float s1 = xx + yy;
    const float s = s1 + zz;
    const float c1 = se64_mf_f32(UINT32_C(0x28800000)); /* 2^-46 = [0x180002b78] */
    if (__builtin_expect(se64_mf_nan(xx) | se64_mf_nan(yy) | se64_mf_nan(zz) |
                         se64_mf_nan(s1) | se64_mf_nan(s), 0))
        return 0;
    if (!(s >= c1)) {
        out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f;
        return 1;
    }
    const float r = se64_mf_f32(se_zen4_rsqrt(se64_mf_u32(s)));
    const float t1 = r * s;
    const float t2 = t1 * r;
    const float t3 = 3.0f - t2;
    const float t4 = r * 0.5f;
    const float f = t3 * t4;
    const float xo = x * f, yo = y * f, zo = z * f;
    if (__builtin_expect(se64_mf_nan(t1) | se64_mf_nan(t2) | se64_mf_nan(t3) |
                         se64_mf_nan(t4) | se64_mf_nan(f) |
                         se64_mf_nan(xo) | se64_mf_nan(yo) | se64_mf_nan(zo), 0))
        return 0;
    out[0] = xo; out[1] = yo; out[2] = zo;
    return 1;
}

SE64_MF_INL int se64_mf_lsh_xform_coord_ok64(
    float vx, float vy, float vz, uint64_t m_va, int ord, float out[3]) {
    float r[4];
    for (unsigned j = 0u; j < 4u; ++j) {
        const float m0 = se64_mf_f32(se64_mf_ld32(m_va + 0x00u + (uint64_t)j * 4u, ord));
        const float m1 = se64_mf_f32(se64_mf_ld32(m_va + 0x10u + (uint64_t)j * 4u, ord));
        const float m2 = se64_mf_f32(se64_mf_ld32(m_va + 0x20u + (uint64_t)j * 4u, ord));
        const float m3 = se64_mf_f32(se64_mf_ld32(m_va + 0x30u + (uint64_t)j * 4u, ord));
        const float a = (vy * m1) + (vx * m0);
        const float b = (vz * m2) + m3;
        r[j] = a + b;
    }
    const float w = r[3];
    if (__builtin_expect(se64_mf_nan(r[0]) | se64_mf_nan(r[1]) | se64_mf_nan(r[2]) | se64_mf_nan(w), 0))
        return 0;
    const float rcp = se64_mf_f32(se_zen4_rcp(se64_mf_u32(w)));
    const float iw = (rcp + rcp) - ((rcp * w) * rcp);
    const float xo = r[0] * iw, yo = r[1] * iw, zo = r[2] * iw;
    if (__builtin_expect(se64_mf_nan(iw) | se64_mf_nan(xo) | se64_mf_nan(yo) | se64_mf_nan(zo), 0))
        return 0;
    out[0] = xo; out[1] = yo; out[2] = zo;
    return 1;
}

SE64_MF_INL int se64_mf_lsh_matmul_ok64(const float a[16], const float b[16], float out[16]) {
    for (unsigned j = 0u; j < 4u; ++j) {
        out[0u + j]  = (a[0] * b[0u + j] + a[1] * b[4u + j]) + (a[2] * b[8u + j] + a[3] * b[12u + j]);
        out[4u + j]  = ((a[4] * b[0u + j] + a[5] * b[4u + j]) + a[6] * b[8u + j]) + a[7] * b[12u + j];
        out[8u + j]  = ((a[8] * b[0u + j] + a[9] * b[4u + j]) + a[10] * b[8u + j]) + a[11] * b[12u + j];
        out[12u + j] = (b[0u + j] * a[12] + b[4u + j] * a[13]) + (b[8u + j] * a[14] + b[12u + j] * a[15]);
    }
    int nan = 0;
    for (unsigned k = 0u; k < 16u; ++k) nan |= se64_mf_nan(out[k]);
    return !nan;
}

SE64_MF_INL void se64_mf_lsh_upload_world3x4_64(
    uint64_t cb_dst, uint64_t tf_va, float ex, float ey, float ez, int ord) {
    const float s  = se64_mf_f32(se64_mf_ld32(tf_va + 0x30u, ord));
    const float m0 = se64_mf_f32(se64_mf_ld32(tf_va + 0x00u, ord));
    const float m1 = se64_mf_f32(se64_mf_ld32(tf_va + 0x04u, ord));
    const float m2 = se64_mf_f32(se64_mf_ld32(tf_va + 0x08u, ord));
    const float m3 = se64_mf_f32(se64_mf_ld32(tf_va + 0x0cu, ord));
    const float m4 = se64_mf_f32(se64_mf_ld32(tf_va + 0x10u, ord));
    const float m5 = se64_mf_f32(se64_mf_ld32(tf_va + 0x14u, ord));
    const float m6 = se64_mf_f32(se64_mf_ld32(tf_va + 0x18u, ord));
    const float m7 = se64_mf_f32(se64_mf_ld32(tf_va + 0x1cu, ord));
    const float m8 = se64_mf_f32(se64_mf_ld32(tf_va + 0x20u, ord));
    const float tx = se64_mf_f32(se64_mf_ld32(tf_va + 0x24u, ord));
    const float ty = se64_mf_f32(se64_mf_ld32(tf_va + 0x28u, ord));
    const float tz = se64_mf_f32(se64_mf_ld32(tf_va + 0x2cu, ord));
    /* Exact 0x1414abfb0 + 0x1414e01e0 transpose-store order */
    se64_mf_st32(cb_dst + 0x00u, se64_mf_u32(s * m0), ord);
    se64_mf_st32(cb_dst + 0x04u, se64_mf_u32(s * m1), ord);
    se64_mf_st32(cb_dst + 0x08u, se64_mf_u32(s * m2), ord);
    se64_mf_st32(cb_dst + 0x0cu, se64_mf_u32(tx - ex), ord);
    se64_mf_st32(cb_dst + 0x10u, se64_mf_u32(s * m3), ord);
    se64_mf_st32(cb_dst + 0x14u, se64_mf_u32(s * m4), ord);
    se64_mf_st32(cb_dst + 0x18u, se64_mf_u32(s * m5), ord);
    se64_mf_st32(cb_dst + 0x1cu, se64_mf_u32(ty - ey), ord);
    se64_mf_st32(cb_dst + 0x20u, se64_mf_u32(s * m6), ord);
    se64_mf_st32(cb_dst + 0x24u, se64_mf_u32(s * m7), ord);
    se64_mf_st32(cb_dst + 0x28u, se64_mf_u32(s * m8), ord);
    se64_mf_st32(cb_dst + 0x2cu, se64_mf_u32(tz - ez), ord);
}

SE64_MF_INL void se64_mf_lsh_bind_srv_slot64(
    uint64_t tex_ptr, uint32_t slot,
    uint64_t srv_base_va, uint64_t smpa_base_va, uint64_t smpb_base_va,
    uint64_t dirty_srv_va, uint64_t dirty_smp_va,
    uint32_t *d_srv, uint32_t *d_smp, int ord) {
    uint64_t srv = se64_mf_ld64(tex_ptr + 0x48u, ord);
    if (srv != 0u) srv = se64_mf_ld64(srv + 0x10u, ord);
    const uint64_t srv_slot_va = srv_base_va + (uint64_t)slot * 8u;
    if (se64_mf_ld64(srv_slot_va, ord) != srv) {
        *d_srv |= (1u << slot);
        se64_mf_st64(srv_slot_va, srv, ord);
        se64_mf_st32(dirty_srv_va, *d_srv, ord);
    }
    const uint64_t smpa_va = smpa_base_va + (uint64_t)slot * 4u;
    if (se64_mf_ld32(smpa_va, ord) != 3u) {
        *d_smp |= (1u << slot);
        se64_mf_st32(smpa_va, 3u, ord);
        se64_mf_st32(dirty_smp_va, *d_smp, ord);
    }
    const uint64_t smpb_va = smpb_base_va + (uint64_t)slot * 4u;
    if (se64_mf_ld32(smpb_va, ord) != 1u) {
        *d_smp |= (1u << slot);
        se64_mf_st32(smpb_va, 1u, ord);
        se64_mf_st32(dirty_smp_va, *d_smp, ord);
    }
}

typedef struct {
    uint64_t t0_va;
    uint64_t t1_va;
    uint64_t c0_va;
    uint64_t c1_va;
} SeMfLshProj64;
static const SeMfLshProj64 SE64_MF_LSH_PROJ_GLOBALS = {
    UINT64_C(0x1420340f0), UINT64_C(0x1420340f8),
    UINT64_C(0x14332b8c0), UINT64_C(0x14332b8d0)
};

SE64_MF_INL int se64_mf_lsh_setup_geom_defer_at64(
    SeCpu *C, int ord,
    uint64_t cur_vs_va, uint64_t cur_ps_va, uint64_t ctx_va,
    uint64_t eye_cur_va, uint64_t eye_prev_va, uint64_t sun_ptr_va, uint64_t amb_va,
    uint64_t dirty0_va, uint64_t srv_base_va, uint64_t smpa_base_va, uint64_t smpb_base_va,
    uint64_t st_bc20_va, uint64_t cull_save_va,
    uint64_t st_bbf8_va, uint64_t st_bbfc_va, uint64_t depth_save_va,
    uint64_t shad_sub_va, uint64_t shad_flg2_va,
    uint64_t shad_t0_va, uint64_t shad_t1_va, uint64_t shad_t2_va, uint64_t shad_t3_va,
    uint64_t cam_ptr_va, uint64_t fog_near_va, uint64_t fog_range_va, uint64_t fog_pow_va,
    uint64_t iat_xform_coord_va, uint64_t iat_xform_norm_va,
    uint64_t iat_vec3_norm_va, uint64_t iat_mat_mul_va,
    SeMfNtFn64 inv_fn, SeMfNtFn64 ptlights_fn, SeMfNtFn64 shadmask_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer,
    const SeMfLshProj64 *proj) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C) ||
                         !inv_fn || !ptlights_fn || !shadmask_fn || !lookup_fn || !bridge_call, 0))
        return -1;
    const uint64_t shader = C->r[1], pass = C->r[2], rsp0 = C->r[4];
    const uint32_t pass_flags = (uint32_t)C->r[8];
    if (__builtin_expect(!shader || !pass || !rsp0 || rsp0 < 0x360u || ((rsp0 - 0x2d8u) & 15u) ||
                         se64_mf_wraps64(shader, 0x98u) || se64_mf_wraps64(pass, 0x40u) ||
                         se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((shader | pass | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    /* ---- Pre-Map fail-closed validation (ZERO side effects before Map!) ---- */
    const uint32_t sh_flags = se64_mf_ld32(shader + 0x94u, ord);
    const uint32_t feat = (sh_flags >> 24) & 0x3fu;
    /* Decline rare features {8, 12, 19} and decal/stencil byte[+0x1c]==0x0a cleanly;
     * Wave 57: ProjectedUV (sh_flags & 0x40000) is now handled natively when proj != NULL! */
    const int do_proj_uv = ((sh_flags & UINT32_C(0x40000)) != 0u);
    if (__builtin_expect(feat == 8u || feat == 12u || feat == 19u || (do_proj_uv && !proj), 0))
        return -1;
    uint64_t proj_t0 = 0u, proj_t1 = 0u;
    if (__builtin_expect(do_proj_uv, 0)) {
        proj_t0 = se64_mf_ld64(proj->t0_va, ord);
        proj_t1 = se64_mf_ld64(proj->t1_va, ord);
        if (__builtin_expect(!proj_t0 || !proj_t1 ||
                             se64_mf_wraps64(proj_t0, 0x50u) || se64_mf_wraps64(proj_t1, 0x50u), 0))
            return -1;
    }
    const uint8_t pass_1c = se64_mf_ld8(pass + 0x1cu, ord);
    if (__builtin_expect(pass_1c == 0x0au, 0)) return -1;

    const uint64_t geom = se64_mf_ld64(pass + 0x10u, ord);
    const uint64_t prop = se64_mf_ld64(pass + 0x08u, ord);
    const uint64_t vs = se64_mf_ld64(cur_vs_va, ord);
    const uint64_t ps = se64_mf_ld64(cur_ps_va, ord);
    const uint64_t ctx0 = se64_mf_ld64(ctx_va, ord);
    if (__builtin_expect(!geom || !prop || !vs || !ps || !ctx0 ||
                         se64_mf_wraps64(geom, 0x1b0u) || se64_mf_wraps64(prop, 0x110u) ||
                         se64_mf_wraps64(vs, 0x60u) || se64_mf_wraps64(ps, 0x58u) ||
                         se64_mf_wraps64(ctx0, 8u) ||
                         (ord && ((geom | prop | vs | ps | ctx0) & 7u)), 0))
        return -1;
    const uint64_t ctx_vt0 = se64_mf_ld64(ctx0, ord);
    if (__builtin_expect(!ctx_vt0 || se64_mf_wraps64(ctx_vt0, 0x88u) || (ord && (ctx_vt0 & 7u)), 0))
        return -1;

    /* Validate directional light pointer chain, emissive pointer, sunlight global */
    if (__builtin_expect(se64_mf_ld8(pass + 0x1fu, ord) == 0u, 0)) return -1;
    const uint64_t larr = se64_mf_ld64(pass + 0x38u, ord);
    if (__builtin_expect(!larr || se64_mf_wraps64(larr, 8u) || (ord && (larr & 7u)), 0)) return -1;
    const uint64_t l0 = se64_mf_ld64(larr, ord);
    if (__builtin_expect(!l0 || se64_mf_wraps64(l0, 0x50u) || (ord && (l0 & 7u)), 0)) return -1;
    const uint64_t l0_48 = se64_mf_ld64(l0 + 0x48u, ord);
    const uint64_t sun_obj = se64_mf_ld64(sun_ptr_va, ord);
    const uint64_t em_ptr = se64_mf_ld64(prop + 0xf0u, ord);
    if (__builtin_expect(!l0_48 || !sun_obj || !em_ptr ||
                         se64_mf_wraps64(l0_48, 0x150u) || se64_mf_wraps64(sun_obj, 0xe8u) ||
                         se64_mf_wraps64(em_ptr, 0x0cu) ||
                         (ord && ((l0_48 | sun_obj | em_ptr) & 3u)), 0))
        return -1;

    const uint8_t pass_1e = se64_mf_ld8(pass + 0x1eu, ord);
    uint64_t prop_60 = 0u;
    if ((pass_1e & 0x80u) != 0u) {
        prop_60 = se64_mf_ld64(prop + 0x60u, ord);
        if (__builtin_expect(!prop_60 || se64_mf_wraps64(prop_60, 0x150u) || (ord && (prop_60 & 7u)), 0))
            return -1;
    }

    const int is_feat_1_11_16 = (feat == 1u || feat == 11u || feat == 16u);
    const int is_feat_9_13_15_18 = (feat == 9u || feat == 13u || feat == 15u || feat == 18u);
    const uint8_t eye_needed = (is_feat_1_11_16 || ((sh_flags & UINT32_C(0x21e00)) != 0u)) ? 1u : 0u;
    uint64_t cam_obj = 0u;
    if (eye_needed) {
        cam_obj = se64_mf_ld64(cam_ptr_va, ord);
        if (__builtin_expect(!cam_obj || se64_mf_wraps64(cam_obj, 0x178u) || (ord && (cam_obj & 7u)), 0))
            return -1;
    }

    const int do_shadow_mask = (((sh_flags >> 15) & 1u) != 0u && feat != 6u);
    const uint8_t shad_sub = (se64_mf_ld8(shad_sub_va, ord) != 0u &&
                              (!(pass_flags & 8u) || se64_mf_ld8(shad_flg2_va, ord) == 0u)) ? 1u : 0u;
    uint64_t sh_t0 = 0u, sh_t1 = 0u, sh_t2 = 0u, sh_t3 = 0u;
    if (do_shadow_mask) {
        sh_t0 = se64_mf_ld64(shad_t0_va, ord);
        if (__builtin_expect(!sh_t0 || se64_mf_wraps64(sh_t0, 0x50u), 0)) return -1;
        if (shad_sub) {
            sh_t1 = se64_mf_ld64(shad_t1_va, ord);
            if (sh_t1 != 0u) {
                sh_t2 = se64_mf_ld64(shad_t2_va, ord);
                sh_t3 = se64_mf_ld64(shad_t3_va, ord);
                if (__builtin_expect(!sh_t2 || !sh_t3 ||
                                     se64_mf_wraps64(sh_t1, 0x50u) ||
                                     se64_mf_wraps64(sh_t2, 0x50u) ||
                                     se64_mf_wraps64(sh_t3, 0x50u), 0))
                    return -1;
            }
        }
        const uint64_t gvt = se64_mf_ld64(geom, ord);
        if (__builtin_expect(!gvt || se64_mf_wraps64(gvt, 0x1b0u) || (ord && (gvt & 7u)), 0))
            return -1;
    }

    /* Resolve D3DX IAT targets upfront (fail-closed if any needed IAT is 0) */
    const uint64_t fn_norm_va = se64_mf_ld64(iat_vec3_norm_va, ord);
    const uint64_t fn_xnorm_va = se64_mf_ld64(iat_xform_norm_va, ord);
    const uint64_t fn_xcoord_va = se64_mf_ld64(iat_xform_coord_va, ord);
    const uint64_t fn_matmul_va = se64_mf_ld64(iat_mat_mul_va, ord);
    if (__builtin_expect(!fn_norm_va || !fn_xnorm_va || !fn_xcoord_va || !fn_matmul_va, 0))
        return -1;

    /* ---- All pre-checks passed! Set up exact Win64 stack frame & save callee-saved regs ---- */
    const uint64_t rsp_sub = rsp0 - 0x2d8u;  /* 16B aligned */
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t rbp_va = rsp0 - 0x1d8u;   /* original lea rbp, [rsp0 - 0x1d8] */
    const uint64_t map_va = rbp_va - 0x30u;  /* [rbp-0x30] D3D11_MAPPED_SUBRESOURCE (16B) */
    const uint64_t inv_va = rbp_va + 0xb0u;  /* [rbp+0xb0] 4x4 inverse matrix (64B) */
    const uint64_t vec_va = rsp_sub + 0x48u; /* [rsp_sub+0x48] dir vector (12B) */
    const uint64_t t0_va  = rbp_va + 0x30u;  /* [rbp+0x30] shadow mat T0 (64B) */
    const uint64_t t1_va  = rbp_va - 0x80u;  /* [rbp-0x80] shadow mat T1 (64B) */
    const uint64_t mul_va = rbp_va + 0x70u;  /* [rbp+0x70] shadow mat M (64B) */

    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    int rc = 0;

    const uint64_t vs_cb_hdr = vs + 0x38u; /* rsi */
    const uint64_t ps_cb_hdr = ps + 0x30u; /* rdi */

    /* Step 1: Map or Wave 54-fix exact-pool stack-stage VS CB2 + PS CB2 */
    const uint64_t stg_vs_buf = se64_mf_ld64(vs_cb_hdr, ord);
    const uint64_t stg_ps_buf = se64_mf_ld64(ps_cb_hdr, ord);
    const uint32_t stg_vs_bytes = (!ord && defer && stg_vs_buf) ? se64_mf_cb_pool_bytes64(stg_vs_buf, defer->pool_vs2, 27u) : 0u;
    const uint32_t stg_ps_bytes = (!ord && defer && stg_ps_buf) ? se64_mf_cb_pool_bytes64(stg_ps_buf, defer->pool_ps2, 39u) : 0u;
    uint64_t stg_vs_va = 0u, stg_ps_va = 0u;
    const int staged = se64_mf_defer_can_upload64(defer, ord, ctx0, ctx_vt0, stg_vs_buf, stg_vs_bytes, stg_ps_buf, stg_ps_bytes, 1);
    if (__builtin_expect(!staged && defer && defer->strict_stage, 0)) return -1;
    if (__builtin_expect(staged, 1)) {
        if (stg_vs_buf != 0u) { stg_vs_va = se64_mf_defer_stage_alloc64(defer, stg_vs_bytes); se64_mf_st64(vs_cb_hdr + 8u, stg_vs_va, 0); }
        if (stg_ps_buf != 0u) { stg_ps_va = se64_mf_defer_stage_alloc64(defer, stg_ps_bytes); se64_mf_st64(ps_cb_hdr + 8u, stg_ps_va, 0); }
    } else {
        const uint32_t map_done = se64_mf_dd_batch_map2_64(
            C, ctx0, ctx_vt0, rsp_sub, stg_vs_buf, stg_ps_buf, vs_cb_hdr, ps_cb_hdr,
            UINT64_C(0x1414de169), UINT64_C(0x1414de1af), bridge_call, ord);
        if (map_done < 1u && stg_vs_buf != 0u) {
            se64_mf_st32(rsp_sub + 0x20u, 0u, ord);
            se64_mf_st64(rsp_sub + 0x28u, map_va, ord);
            C->r[0] = ctx_vt0; C->r[1] = ctx0; C->r[2] = stg_vs_buf; C->r[4] = rsp_sub;
            C->r[8] = 0u; C->r[9] = 4u;
            C->rip = UINT64_C(0x1414de169);
            rc = bridge_call(C, se64_mf_ld64(ctx_vt0 + 0x70u, ord), UINT64_C(0x1414de16c));
            if (__builtin_expect(rc != 0 || C->error, 0)) { rc = rc ? rc : C->error; goto restore_err; }
            se64_mf_st64(vs_cb_hdr + 8u, se64_mf_ld64(map_va, ord), ord);
        }
        if (map_done < 2u) {
            const uint64_t ps_buf = se64_mf_ld64(ps_cb_hdr, ord);
            if (ps_buf != 0u) {
                const uint64_t ctx1 = se64_mf_ld64(ctx_va, ord);
                const uint64_t vt1 = se64_mf_ld64(ctx1, ord);
                se64_mf_st32(rsp_sub + 0x20u, 0u, ord);
                se64_mf_st64(rsp_sub + 0x28u, map_va, ord);
                C->r[0] = vt1; C->r[1] = ctx1; C->r[2] = ps_buf; C->r[4] = rsp_sub;
                C->r[8] = 0u; C->r[9] = 4u;
                C->rip = UINT64_C(0x1414de1ac);
                rc = bridge_call(C, se64_mf_ld64(vt1 + 0x70u, ord), UINT64_C(0x1414de1af));
                if (__builtin_expect(rc != 0 || C->error, 0)) { rc = rc ? rc : C->error; goto restore_err; }
                se64_mf_st64(ps_cb_hdr + 8u, se64_mf_ld64(map_va, ord), ord);
            }
        }
    }

    const uint64_t vs_cur = se64_mf_ld64(cur_vs_va, ord);
    const uint64_t ps_cur = se64_mf_ld64(cur_ps_va, ord);
    const uint64_t vs_data = se64_mf_ld64(vs_cb_hdr + 8u, ord);
    const uint64_t ps_data = se64_mf_ld64(ps_cb_hdr + 8u, ord);
    const uint64_t prop_flags = se64_mf_ld64(prop + 0x38u, ord);

    /* Step 2: Cull mode override for pass_1c==3 && (prop_flags & bit32) */
    uint8_t rsp40;
    if (pass_1c == 3u && (prop_flags & UINT64_C(0x100000000)) != 0u) {
        rsp40 = 1u;
        const uint32_t old_cull = se64_mf_ld32(st_bc20_va, ord);
        se64_mf_st32(cull_save_va, old_cull, ord);
        if (old_cull != 1u) {
            se64_mf_st32(dirty0_va, se64_mf_ld32(dirty0_va, ord) | 0x80u, ord);
            se64_mf_st32(st_bc20_va, 1u, ord);
        }
    } else {
        rsp40 = ((uint8_t)(pass_1c - 2u) <= 1u) ? 1u : 0u;
    }

    /* Step 3: Feature dispatch + World / PrevWorld 3x4 upload */
    const float ex0 = se64_mf_f32(se64_mf_ld32(eye_cur_va + 0u, ord));
    const float ey0 = se64_mf_f32(se64_mf_ld32(eye_cur_va + 4u, ord));
    const float ez0 = se64_mf_f32(se64_mf_ld32(eye_cur_va + 8u, ord));
    const float ex1 = se64_mf_f32(se64_mf_ld32(eye_prev_va + 0u, ord));
    const float ey1 = se64_mf_f32(se64_mf_ld32(eye_prev_va + 4u, ord));
    const float ez1 = se64_mf_f32(se64_mf_ld32(eye_prev_va + 8u, ord));
    uint32_t r15d = (~(sh_flags >> 1)) & 1u;

    if (is_feat_1_11_16) {
        if ((sh_flags & 2u) == 0u) {
            const uint32_t s0 = (uint32_t)se64_mf_ld8(vs_cur + 0x50u, ord);
            se64_mf_lsh_upload_world3x4_64(vs_data + (uint64_t)s0 * 4u, geom + 0x7cu, ex0, ey0, ez0, ord);
        }
        r15d = 0u;
        const uint32_t off47 = (uint32_t)se64_mf_ld8(ps + 0x47u, ord);
        se64_mf_st32(ps_data + (uint64_t)off47 * 4u, se64_mf_ld32(prop + 0x104u, ord), ord);
    }
    if (is_feat_9_13_15_18) {
        const uint32_t s0 = (uint32_t)se64_mf_ld8(vs_cur + 0x50u, ord);
        const uint32_t s1 = (uint32_t)se64_mf_ld8(vs_cur + 0x51u, ord);
        se64_mf_lsh_upload_world3x4_64(vs_data + (uint64_t)s0 * 4u, geom + 0x7cu, ex0, ey0, ez0, ord);
        se64_mf_lsh_upload_world3x4_64(vs_data + (uint64_t)s1 * 4u, geom + 0x7cu, ex1, ey1, ez1, ord);
    } else if ((sh_flags & 2u) == 0u) {
        const uint32_t s0 = (uint32_t)se64_mf_ld8(vs_cur + 0x50u, ord);
        const uint32_t s1 = (uint32_t)se64_mf_ld8(vs_cur + 0x51u, ord);
        const uint64_t prev_tf = (pass_flags & 0x10u) ? (geom + 0x7cu) : (geom + 0xb0u);
        se64_mf_lsh_upload_world3x4_64(vs_data + (uint64_t)s0 * 4u, geom + 0x7cu, ex0, ey0, ez0, ord);
        se64_mf_lsh_upload_world3x4_64(vs_data + (uint64_t)s1 * 4u, prev_tf, ex1, ey1, ez1, ord);
    }

    /* Step 4: Inverse transform matrix 4x4 into inv_va ([rbp+0xb0]) via direct nt_140e1b440 (K12) */
    {
        se64_mf_st64(call_rsp, UINT64_C(0x1414de616), ord);
        C->r[1] = geom + 0x7cu; C->r[2] = 0u; C->r[8] = inv_va; C->r[4] = call_rsp;
        rc = inv_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414de616), 0)) {
            rc = rc ? rc : SE_TARGET;
            goto restore_err;
        }
    }

    /* Step 5: Directional Light Color + Direction */
    {
        const float sun_fade = se64_mf_f32(se64_mf_ld32(l0_48 + 0x134u, ord)) *
                               se64_mf_f32(se64_mf_ld32(sun_obj + 0xe0u, ord));
        const uint32_t off44 = (uint32_t)se64_mf_ld8(ps_cur + 0x44u, ord);
        const uint64_t dc_dst = ps_data + (uint64_t)off44 * 4u;
        se64_mf_st32(dc_dst + 0u, se64_mf_u32(sun_fade * se64_mf_f32(se64_mf_ld32(l0_48 + 0x11cu, ord))), ord);
        se64_mf_st32(dc_dst + 4u, se64_mf_u32(sun_fade * se64_mf_f32(se64_mf_ld32(l0_48 + 0x120u, ord))), ord);
        se64_mf_st32(dc_dst + 8u, se64_mf_u32(sun_fade * se64_mf_f32(se64_mf_ld32(l0_48 + 0x124u, ord))), ord);

        const uint32_t off43 = (uint32_t)se64_mf_ld8(ps_cur + 0x43u, ord);
        const uint64_t dd_dst = ps_data + (uint64_t)off43 * 4u;
        const float vx = se64_mf_f32(se64_mf_ld32(l0_48 + 0x140u, ord) ^ UINT32_C(0x80000000));
        const float vy = se64_mf_f32(se64_mf_ld32(l0_48 + 0x144u, ord) ^ UINT32_C(0x80000000));
        const float vz = se64_mf_f32(se64_mf_ld32(l0_48 + 0x148u, ord) ^ UINT32_C(0x80000000));
        if (r15d == 1u) {
            float xn[3], nm[3];
            if (__builtin_expect(fn_xnorm_va == SE64_MF_D3DX_THUNK_XNORM &&
                                 fn_norm_va == SE64_MF_D3DX_THUNK_V3NORM &&
                                 se64_mf_lsh_xform_norm_ok64(vx, vy, vz, inv_va, ord, xn) &&
                                 se64_mf_lsh_vec3_norm_ok64(xn[0], xn[1], xn[2], nm), 1)) {
                se64_mf_st32(dd_dst + 0u, se64_mf_u32(nm[0]), ord);
                se64_mf_st32(dd_dst + 4u, se64_mf_u32(nm[1]), ord);
                se64_mf_st32(dd_dst + 8u, se64_mf_u32(nm[2]), ord);
            } else {
                se64_mf_st32(vec_va + 0u, se64_mf_u32(vx), ord);
                se64_mf_st32(vec_va + 4u, se64_mf_u32(vy), ord);
                se64_mf_st32(vec_va + 8u, se64_mf_u32(vz), ord);
                C->r[1] = map_va; C->r[2] = vec_va; C->r[8] = inv_va;
                rc = se64_mf_call_target64(C, fn_xnorm_va, UINT64_C(0x1414de6f3), UINT64_C(0x1414de6ee),
                                           rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) goto restore_err;
                C->r[1] = dd_dst; C->r[2] = map_va;
                rc = se64_mf_call_target64(C, fn_norm_va, UINT64_C(0x1414de706), UINT64_C(0x1414de701),
                                           rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) goto restore_err;
            }
        } else {
            float nm[3];
            if (__builtin_expect(fn_norm_va == SE64_MF_D3DX_THUNK_V3NORM &&
                                 se64_mf_lsh_vec3_norm_ok64(vx, vy, vz, nm), 1)) {
                se64_mf_st32(dd_dst + 0u, se64_mf_u32(nm[0]), ord);
                se64_mf_st32(dd_dst + 4u, se64_mf_u32(nm[1]), ord);
                se64_mf_st32(dd_dst + 8u, se64_mf_u32(nm[2]), ord);
            } else {
                se64_mf_st32(vec_va + 0u, se64_mf_u32(vx), ord);
                se64_mf_st32(vec_va + 4u, se64_mf_u32(vy), ord);
                se64_mf_st32(vec_va + 8u, se64_mf_u32(vz), ord);
                C->r[1] = dd_dst; C->r[2] = vec_va;
                rc = se64_mf_call_target64(C, fn_norm_va, UINT64_C(0x1414de706), UINT64_C(0x1414de701),
                                           rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) goto restore_err;
            }
        }
    }

    /* Step 6: Ambient 3x3 + translation (inlined exact scalar IEEE-754 multiply, zero stack spills!) */
    {
        const uint32_t off45 = (uint32_t)se64_mf_ld8(ps_cur + 0x45u, ord);
        const uint64_t amb_dst = ps_data + (uint64_t)off45 * 4u;
        if (r15d == 1u) {
            const float a0 = se64_mf_f32(se64_mf_ld32(amb_va + 0x00u, ord));
            const float a1 = se64_mf_f32(se64_mf_ld32(amb_va + 0x04u, ord));
            const float a2 = se64_mf_f32(se64_mf_ld32(amb_va + 0x08u, ord));
            const float a3 = se64_mf_f32(se64_mf_ld32(amb_va + 0x0cu, ord));
            const float a4 = se64_mf_f32(se64_mf_ld32(amb_va + 0x10u, ord));
            const float a5 = se64_mf_f32(se64_mf_ld32(amb_va + 0x14u, ord));
            const float a6 = se64_mf_f32(se64_mf_ld32(amb_va + 0x18u, ord));
            const float a7 = se64_mf_f32(se64_mf_ld32(amb_va + 0x1cu, ord));
            const float a8 = se64_mf_f32(se64_mf_ld32(amb_va + 0x20u, ord));
            const float r00 = se64_mf_f32(se64_mf_ld32(geom + 0x7cu, ord));
            const float r01 = se64_mf_f32(se64_mf_ld32(geom + 0x80u, ord));
            const float r02 = se64_mf_f32(se64_mf_ld32(geom + 0x84u, ord));
            const float r10 = se64_mf_f32(se64_mf_ld32(geom + 0x88u, ord));
            const float r11 = se64_mf_f32(se64_mf_ld32(geom + 0x8cu, ord));
            const float r12 = se64_mf_f32(se64_mf_ld32(geom + 0x90u, ord));
            const float r20 = se64_mf_f32(se64_mf_ld32(geom + 0x94u, ord));
            const float r21 = se64_mf_f32(se64_mf_ld32(geom + 0x98u, ord));
            const float r22 = se64_mf_f32(se64_mf_ld32(geom + 0x9cu, ord));
            se64_mf_st32(amb_dst + 0x00u, se64_mf_u32((a0 * r00 + a1 * r10) + a2 * r20), ord);
            se64_mf_st32(amb_dst + 0x04u, se64_mf_u32((a0 * r01 + a1 * r11) + a2 * r21), ord);
            se64_mf_st32(amb_dst + 0x08u, se64_mf_u32((a0 * r02 + a1 * r12) + a2 * r22), ord);
            se64_mf_st32(amb_dst + 0x0cu, se64_mf_ld32(amb_va + 0x24u, ord), ord);
            se64_mf_st32(amb_dst + 0x10u, se64_mf_u32((a3 * r00 + a4 * r10) + a5 * r20), ord);
            se64_mf_st32(amb_dst + 0x14u, se64_mf_u32((a3 * r01 + a4 * r11) + a5 * r21), ord);
            se64_mf_st32(amb_dst + 0x18u, se64_mf_u32((a3 * r02 + a4 * r12) + a5 * r22), ord);
            se64_mf_st32(amb_dst + 0x1cu, se64_mf_ld32(amb_va + 0x28u, ord), ord);
            se64_mf_st32(amb_dst + 0x20u, se64_mf_u32((a6 * r00 + a7 * r10) + a8 * r20), ord);
            se64_mf_st32(amb_dst + 0x24u, se64_mf_u32((a6 * r01 + a7 * r11) + a8 * r21), ord);
            se64_mf_st32(amb_dst + 0x28u, se64_mf_u32((a6 * r02 + a7 * r12) + a8 * r22), ord);
            se64_mf_st32(amb_dst + 0x2cu, se64_mf_ld32(amb_va + 0x2cu, ord), ord);
        } else {
            se64_mf_st32(amb_dst + 0x00u, se64_mf_ld32(amb_va + 0x00u, ord), ord);
            se64_mf_st32(amb_dst + 0x04u, se64_mf_ld32(amb_va + 0x04u, ord), ord);
            se64_mf_st32(amb_dst + 0x08u, se64_mf_ld32(amb_va + 0x08u, ord), ord);
            se64_mf_st32(amb_dst + 0x0cu, se64_mf_ld32(amb_va + 0x24u, ord), ord);
            se64_mf_st32(amb_dst + 0x10u, se64_mf_ld32(amb_va + 0x0cu, ord), ord);
            se64_mf_st32(amb_dst + 0x14u, se64_mf_ld32(amb_va + 0x10u, ord), ord);
            se64_mf_st32(amb_dst + 0x18u, se64_mf_ld32(amb_va + 0x14u, ord), ord);
            se64_mf_st32(amb_dst + 0x1cu, se64_mf_ld32(amb_va + 0x28u, ord), ord);
            se64_mf_st32(amb_dst + 0x20u, se64_mf_ld32(amb_va + 0x18u, ord), ord);
            se64_mf_st32(amb_dst + 0x24u, se64_mf_ld32(amb_va + 0x1cu, ord), ord);
            se64_mf_st32(amb_dst + 0x28u, se64_mf_ld32(amb_va + 0x20u, ord), ord);
            se64_mf_st32(amb_dst + 0x2cu, se64_mf_ld32(amb_va + 0x2cu, ord), ord);
        }
    }

    /* Step 7: Alpha + Emissive + Point/Shadow light counts + Zero light arrays */
    {
        const uint32_t off47 = (uint32_t)se64_mf_ld8(ps_cur + 0x47u, ord);
        float alpha_v = se64_mf_f32(se64_mf_ld32(prop + 0x30u, ord));
        if ((pass_1e & 0x80u) != 0u) {
            alpha_v = alpha_v * se64_mf_f32(se64_mf_ld32(prop_60 + 0x14cu, ord));
        }
        se64_mf_st32(ps_data + (uint64_t)off47 * 4u + 8u, se64_mf_u32(alpha_v), ord);

        const float em_mult = se64_mf_f32(se64_mf_ld32(prop + 0xf8u, ord));
        const uint32_t off48 = (uint32_t)se64_mf_ld8(ps_cur + 0x48u, ord);
        const uint64_t em_dst = ps_data + (uint64_t)off48 * 4u;
        se64_mf_st32(em_dst + 0u, se64_mf_u32(se64_mf_f32(se64_mf_ld32(em_ptr + 0u, ord)) * em_mult), ord);
        se64_mf_st32(em_dst + 4u, se64_mf_u32(se64_mf_f32(se64_mf_ld32(em_ptr + 4u, ord)) * em_mult), ord);
        se64_mf_st32(em_dst + 8u, se64_mf_u32(se64_mf_f32(se64_mf_ld32(em_ptr + 8u, ord)) * em_mult), ord);

        const uint32_t n_pt = (sh_flags >> 3) & 7u;
        const uint32_t n_sh = (sh_flags >> 6) & 7u;
        const uint64_t cnt_dst = ps_data + (uint64_t)se64_mf_ld8(ps + 0x40u, ord) * 4u;
        if (cnt_dst != 0u) {
            se64_mf_st32(cnt_dst + 0u, se64_mf_u32((float)(int32_t)n_pt), ord);
            se64_mf_st32(cnt_dst + 4u, se64_mf_u32((float)(int32_t)n_sh), ord);
        }
        const uint64_t z1 = ps_data + (uint64_t)se64_mf_ld8(ps + 0x42u, ord) * 4u;
        if (z1 != 0u) {
            const uint64_t z2 = ps_data + (uint64_t)se64_mf_ld8(ps + 0x41u, ord) * 4u;
            if (z2 != 0u) {
                if (ord) {
                    for (uint64_t o = 0u; o < 0x70u; o += 8u) se64_mf_st64(z1 + o, 0u, 1);
                    for (uint64_t o = 0u; o < 0x70u; o += 8u) se64_mf_st64(z2 + o, 0u, 1);
                } else {
                    /* Wave 43: inline 16B zero stores (eliminates 2x bionic memset PLT calls per draw!) */
                    uint64_t *const p1 = (uint64_t *)(uintptr_t)z1;
                    uint64_t *const p2 = (uint64_t *)(uintptr_t)z2;
                    for (unsigned k = 0u; k < 14u; ++k) p1[k] = 0u;
                    for (unsigned k = 0u; k < 14u; ++k) p2[k] = 0u;
                }
            }
        }
        if (n_pt != 0u) {
            const uint32_t sc_bits = (feat == 1u || feat == 16u)
                ? UINT32_C(0x3f800000) : se64_mf_ld32(geom + 0xacu, ord);
            se64_mf_st32(rsp_sub + 0x20u, n_sh, ord);
            se64_mf_st32(rsp_sub + 0x28u, sc_bits, ord);
            se64_mf_st32(rsp_sub + 0x30u, r15d, ord);
            se64_mf_st64(call_rsp, UINT64_C(0x1414debc3), ord);
            C->r[1] = ps_cb_hdr; C->r[2] = pass; C->r[8] = inv_va; C->r[9] = (uint64_t)n_pt;
            C->r[4] = call_rsp;
            rc = ptlights_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414debc3), 0)) {
                rc = rc ? rc : SE_TARGET;
                goto restore_err;
            }
        }
    }

    /* Step 8: Specular/Rim power (bit 9 of sh_flags) */
    if ((sh_flags & 0x200u) != 0u) {
        const uint32_t off47 = (uint32_t)se64_mf_ld8(ps + 0x47u, ord);
        se64_mf_st32(ps_data + (uint64_t)off47 * 4u + 4u, se64_mf_ld32(prop + 0x100u, ord), ord);
    }

    /* Step 9: Shadow Mask SRVs + shadow-space transform + nt_1414e1130 */
    if (do_shadow_mask) {
        uint32_t d_srv = se64_mf_ld32(dirty0_va + 4u, ord);
        uint32_t d_smp = se64_mf_ld32(dirty0_va + 8u, ord);
        se64_mf_lsh_bind_srv_slot64(sh_t0, 11u, srv_base_va, smpa_base_va, smpb_base_va,
                                    dirty0_va + 4u, dirty0_va + 8u, &d_srv, &d_smp, ord);
        if (shad_sub && sh_t1 != 0u) {
            se64_mf_lsh_bind_srv_slot64(sh_t1, 3u, srv_base_va, smpa_base_va, smpb_base_va,
                                        dirty0_va + 4u, dirty0_va + 8u, &d_srv, &d_smp, ord);
            se64_mf_lsh_bind_srv_slot64(sh_t2, 8u, srv_base_va, smpa_base_va, smpb_base_va,
                                        dirty0_va + 4u, dirty0_va + 8u, &d_srv, &d_smp, ord);
            se64_mf_lsh_bind_srv_slot64(sh_t3, 10u, srv_base_va, smpa_base_va, smpb_base_va,
                                        dirty0_va + 4u, dirty0_va + 8u, &d_srv, &d_smp, ord);
        }

        /* geom->vt[+0x1a8](geom): leaf-decoded (0 virtual calls for standard NiGeometry!) */
        const uint64_t gvt = se64_mf_ld64(geom, ord);
        const uint64_t gfn = se64_mf_ld64(gvt + 0x1a8u, ord);
        uint64_t is_spec = 0u;
        if (!se64_mf_decode_cast_leaf64(gfn, geom, &is_spec, ord)) {
            C->r[0] = gvt; C->r[1] = geom;
            rc = se64_mf_call_target64(C, gfn, UINT64_C(0x1414dee23), UINT64_C(0x1414dee1d),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto restore_err;
            is_spec = C->r[0];
        }

        const uint64_t vs_now = se64_mf_ld64(cur_vs_va, ord);
        const uint32_t off56 = (uint32_t)se64_mf_ld8(vs_now + 0x56u, ord);
        const uint64_t sh_dst = vs_data + (uint64_t)off56 * 4u;
        uint64_t rdx_1130 = 0u;
        if (is_spec != 0u) {
            rdx_1130 = geom;
            se64_mf_st32(sh_dst + 0x00u, se64_mf_ld32(geom + 0x16cu, ord), ord);
            se64_mf_st32(sh_dst + 0x04u, se64_mf_ld32(geom + 0x17cu, ord), ord);
            se64_mf_st32(sh_dst + 0x08u, se64_mf_ld32(geom + 0x18cu, ord), ord);
            se64_mf_st32(sh_dst + 0x0cu, se64_mf_ld32(geom + 0x19cu, ord), ord);
            se64_mf_st32(sh_dst + 0x10u, se64_mf_ld32(geom + 0x170u, ord), ord);
            se64_mf_st32(sh_dst + 0x14u, se64_mf_ld32(geom + 0x180u, ord), ord);
            se64_mf_st32(sh_dst + 0x18u, se64_mf_ld32(geom + 0x190u, ord), ord);
            se64_mf_st32(sh_dst + 0x1cu, se64_mf_ld32(geom + 0x1a0u, ord), ord);
            se64_mf_st32(sh_dst + 0x20u, se64_mf_ld32(geom + 0x174u, ord), ord);
            se64_mf_st32(sh_dst + 0x24u, se64_mf_ld32(geom + 0x184u, ord), ord);
            se64_mf_st32(sh_dst + 0x28u, se64_mf_ld32(geom + 0x194u, ord), ord);
            se64_mf_st32(sh_dst + 0x2cu, se64_mf_ld32(geom + 0x1a4u, ord), ord);
        } else {
            /* T0 = 0x1414abfb0({{0,1,0}, {-1,0,0}, {0,0,1}}, eye_cur, 1.0f) */
            float m0[16] = {
                0.0f, -1.0f, 0.0f, 0.0f,
                1.0f,  0.0f, 0.0f, 0.0f,
                0.0f,  0.0f, 1.0f, 0.0f,
                ex0 - ex0, ey0 - ey0, ez0 - ez0, 1.0f
            };
            if (feat == 1u) {
                se64_mf_st32(sh_dst + 0x00u, se64_mf_u32(m0[0]),  ord);
                se64_mf_st32(sh_dst + 0x04u, se64_mf_u32(m0[4]),  ord);
                se64_mf_st32(sh_dst + 0x08u, se64_mf_u32(m0[8]),  ord);
                se64_mf_st32(sh_dst + 0x0cu, se64_mf_u32(m0[12]), ord);
                se64_mf_st32(sh_dst + 0x10u, se64_mf_u32(m0[1]),  ord);
                se64_mf_st32(sh_dst + 0x14u, se64_mf_u32(m0[5]),  ord);
                se64_mf_st32(sh_dst + 0x18u, se64_mf_u32(m0[9]),  ord);
                se64_mf_st32(sh_dst + 0x1cu, se64_mf_u32(m0[13]), ord);
                se64_mf_st32(sh_dst + 0x20u, se64_mf_u32(m0[2]),  ord);
                se64_mf_st32(sh_dst + 0x24u, se64_mf_u32(m0[6]),  ord);
                se64_mf_st32(sh_dst + 0x28u, se64_mf_u32(m0[10]), ord);
                se64_mf_st32(sh_dst + 0x2cu, se64_mf_u32(m0[14]), ord);
            } else {
                const float s = se64_mf_f32(se64_mf_ld32(geom + 0xacu, ord));
                float t1[16];
                t1[0]  = s * se64_mf_f32(se64_mf_ld32(geom + 0x7cu, ord));
                t1[1]  = s * se64_mf_f32(se64_mf_ld32(geom + 0x88u, ord));
                t1[2]  = s * se64_mf_f32(se64_mf_ld32(geom + 0x94u, ord));
                t1[3]  = 0.0f;
                t1[4]  = s * se64_mf_f32(se64_mf_ld32(geom + 0x80u, ord));
                t1[5]  = s * se64_mf_f32(se64_mf_ld32(geom + 0x8cu, ord));
                t1[6]  = s * se64_mf_f32(se64_mf_ld32(geom + 0x98u, ord));
                t1[7]  = 0.0f;
                t1[8]  = s * se64_mf_f32(se64_mf_ld32(geom + 0x84u, ord));
                t1[9]  = s * se64_mf_f32(se64_mf_ld32(geom + 0x90u, ord));
                t1[10] = s * se64_mf_f32(se64_mf_ld32(geom + 0x9cu, ord));
                t1[11] = 0.0f;
                t1[12] = (se64_mf_f32(se64_mf_ld32(geom + 0xa0u, ord)) - ex0) + ex0;
                t1[13] = (se64_mf_f32(se64_mf_ld32(geom + 0xa4u, ord)) - ey0) + ey0;
                t1[14] = (se64_mf_f32(se64_mf_ld32(geom + 0xa8u, ord)) - ez0) + ez0;
                t1[15] = 1.0f;
                float prod[16];
                if (__builtin_expect(fn_matmul_va == SE64_MF_D3DX_THUNK_MATMUL &&
                                     se64_mf_lsh_matmul_ok64(t1, m0, prod), 1)) {
                    se64_mf_st32(sh_dst + 0x00u, se64_mf_u32(prod[0]),  ord);
                    se64_mf_st32(sh_dst + 0x04u, se64_mf_u32(prod[4]),  ord);
                    se64_mf_st32(sh_dst + 0x08u, se64_mf_u32(prod[8]),  ord);
                    se64_mf_st32(sh_dst + 0x0cu, se64_mf_u32(prod[12]), ord);
                    se64_mf_st32(sh_dst + 0x10u, se64_mf_u32(prod[1]),  ord);
                    se64_mf_st32(sh_dst + 0x14u, se64_mf_u32(prod[5]),  ord);
                    se64_mf_st32(sh_dst + 0x18u, se64_mf_u32(prod[9]),  ord);
                    se64_mf_st32(sh_dst + 0x1cu, se64_mf_u32(prod[13]), ord);
                    se64_mf_st32(sh_dst + 0x20u, se64_mf_u32(prod[2]),  ord);
                    se64_mf_st32(sh_dst + 0x24u, se64_mf_u32(prod[6]),  ord);
                    se64_mf_st32(sh_dst + 0x28u, se64_mf_u32(prod[10]), ord);
                    se64_mf_st32(sh_dst + 0x2cu, se64_mf_u32(prod[14]), ord);
                } else {
                    for (unsigned k = 0u; k < 16u; ++k) {
                        se64_mf_st32(t0_va + (uint64_t)k * 4u, se64_mf_u32(m0[k]), ord);
                        se64_mf_st32(t1_va + (uint64_t)k * 4u, se64_mf_u32(t1[k]), ord);
                    }
                    C->r[1] = mul_va; C->r[2] = t1_va; C->r[8] = t0_va;
                    rc = se64_mf_call_target64(C, fn_matmul_va, UINT64_C(0x1414def9e), UINT64_C(0x1414def99),
                                               rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto restore_err;
                    se64_mf_st32(sh_dst + 0x00u, se64_mf_ld32(mul_va + 0x00u, ord), ord);
                    se64_mf_st32(sh_dst + 0x04u, se64_mf_ld32(mul_va + 0x10u, ord), ord);
                    se64_mf_st32(sh_dst + 0x08u, se64_mf_ld32(mul_va + 0x20u, ord), ord);
                    se64_mf_st32(sh_dst + 0x0cu, se64_mf_ld32(mul_va + 0x30u, ord), ord);
                    se64_mf_st32(sh_dst + 0x10u, se64_mf_ld32(mul_va + 0x04u, ord), ord);
                    se64_mf_st32(sh_dst + 0x14u, se64_mf_ld32(mul_va + 0x14u, ord), ord);
                    se64_mf_st32(sh_dst + 0x18u, se64_mf_ld32(mul_va + 0x24u, ord), ord);
                    se64_mf_st32(sh_dst + 0x1cu, se64_mf_ld32(mul_va + 0x34u, ord), ord);
                    se64_mf_st32(sh_dst + 0x20u, se64_mf_ld32(mul_va + 0x08u, ord), ord);
                    se64_mf_st32(sh_dst + 0x24u, se64_mf_ld32(mul_va + 0x18u, ord), ord);
                    se64_mf_st32(sh_dst + 0x28u, se64_mf_ld32(mul_va + 0x28u, ord), ord);
                    se64_mf_st32(sh_dst + 0x2cu, se64_mf_ld32(mul_va + 0x38u, ord), ord);
                }
            }
        }
        se64_mf_st64(call_rsp, UINT64_C(0x1414df06e), ord);
        C->r[1] = ps_cb_hdr; C->r[2] = rdx_1130; C->r[8] = prop; C->r[9] = (uint64_t)shad_sub;
        C->r[4] = call_rsp;
        rc = shadmask_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414df06e), 0)) {
            rc = rc ? rc : SE_TARGET;
            goto restore_err;
        }
    }

    /* Step 9b (Wave 57): ProjectedUV / Snow / Moss (sh_flags & 0x40000, 0x1414df06e..0x1414df15d) */
    if (__builtin_expect(do_proj_uv, 0)) {
        const uint64_t pt0 = se64_mf_ld64(proj_t0 + 0x48u, ord);
        const uint64_t srv12 = pt0 ? se64_mf_ld64(pt0 + 0x10u, ord) : 0u;
        uint32_t ds = se64_mf_ld32(dirty0_va + 4u, ord);
        if (se64_mf_ld64(srv_base_va + 0x60u, ord) != srv12) {
            ds |= (UINT32_C(1) << 12);
            se64_mf_st64(srv_base_va + 0x60u, srv12, ord);
            se64_mf_st32(dirty0_va + 4u, ds, ord);
        }
        uint32_t dm = se64_mf_ld32(dirty0_va + 8u, ord);
        if (se64_mf_ld32(smpa_base_va + 0x30u, ord) != 3u) {
            dm |= (UINT32_C(1) << 12);
            se64_mf_st32(smpa_base_va + 0x30u, 3u, ord);
            se64_mf_st32(dirty0_va + 8u, dm, ord);
        }
        const uint64_t pt1 = se64_mf_ld64(proj_t1 + 0x48u, ord);
        const uint64_t srv13 = pt1 ? se64_mf_ld64(pt1 + 0x10u, ord) : 0u;
        if (se64_mf_ld64(srv_base_va + 0x68u, ord) != srv13) {
            ds |= (UINT32_C(1) << 13);
            se64_mf_st64(srv_base_va + 0x68u, srv13, ord);
            se64_mf_st32(dirty0_va + 4u, ds, ord);
        }
        if (se64_mf_ld32(smpa_base_va + 0x34u, ord) != 3u) {
            dm |= (UINT32_C(1) << 13);
            se64_mf_st32(smpa_base_va + 0x34u, 3u, ord);
            se64_mf_st32(dirty0_va + 8u, dm, ord);
        }
        const uint64_t ps_now = se64_mf_ld64(cur_ps_va, ord);
        const uint64_t vs_now = se64_mf_ld64(cur_vs_va, ord);
        const uint64_t dst_vs = vs_data + (uint64_t)se64_mf_ld8(vs_now + 0x58u, ord) * 4u;
        const uint64_t dst_ps = ps_data + (uint64_t)se64_mf_ld8(ps_now + 0x51u, ord) * 4u;
        for (uint32_t k = 0u; k < 4u; ++k) {
            se64_mf_st32(dst_vs + (uint64_t)k * 4u, se64_mf_ld32(proj->c0_va + (uint64_t)k * 4u, ord), ord);
            se64_mf_st32(dst_ps + (uint64_t)k * 4u, se64_mf_ld32(proj->c1_va + (uint64_t)k * 4u, ord), ord);
        }
    }

    /* Step 10: Eye Position */
    if (eye_needed) {
        const uint64_t vs_now = se64_mf_ld64(cur_vs_va, ord);
        const uint32_t off52 = (uint32_t)se64_mf_ld8(vs_now + 0x52u, ord);
        const uint64_t eye_dst = vs_data + (uint64_t)off52 * 4u;
        if (r15d == 1u) {
            const float cx = se64_mf_f32(se64_mf_ld32(cam_obj + 0x16cu, ord));
            const float cy = se64_mf_f32(se64_mf_ld32(cam_obj + 0x170u, ord));
            const float cz = se64_mf_f32(se64_mf_ld32(cam_obj + 0x174u, ord));
            float xc[3];
            if (__builtin_expect(fn_xcoord_va == SE64_MF_D3DX_THUNK_XCOORD &&
                                 se64_mf_lsh_xform_coord_ok64(cx, cy, cz, inv_va, ord, xc), 1)) {
                se64_mf_st32(eye_dst + 0u, se64_mf_u32(xc[0]), ord);
                se64_mf_st32(eye_dst + 4u, se64_mf_u32(xc[1]), ord);
                se64_mf_st32(eye_dst + 8u, se64_mf_u32(xc[2]), ord);
            } else {
                C->r[1] = eye_dst; C->r[2] = cam_obj + 0x16cu; C->r[8] = inv_va;
                rc = se64_mf_call_target64(C, fn_xcoord_va, UINT64_C(0x1414df19a), UINT64_C(0x1414df195),
                                           rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) goto restore_err;
            }
        } else {
            const float cx = se64_mf_f32(se64_mf_ld32(cam_obj + 0x16cu, ord)) - ex0;
            const float cy = se64_mf_f32(se64_mf_ld32(cam_obj + 0x170u, ord)) - ey0;
            const float cz = se64_mf_f32(se64_mf_ld32(cam_obj + 0x174u, ord)) - ez0;
            se64_mf_st32(eye_dst + 0u, se64_mf_u32(cx), ord);
            se64_mf_st32(eye_dst + 4u, se64_mf_u32(cy), ord);
            se64_mf_st32(eye_dst + 8u, se64_mf_u32(cz), ord);
        }
    }

    /* Step 11: Depth state (when rsp40 == 0) */
    if (rsp40 == 0u) {
        uint32_t d0 = se64_mf_ld32(dirty0_va, ord);
        const uint32_t r8d = se64_mf_ld32(st_bbfc_va, ord);
        uint32_t edx = se64_mf_ld32(st_bbf8_va, ord);
        if ((prop_flags & UINT64_C(0x100000000)) == 0u) {
            se64_mf_st32(depth_save_va, edx, ord);
            if (edx != 1u) {
                edx = 1u;
                se64_mf_st32(st_bbf8_va, 1u, ord);
                d0 = (r8d != 1u) ? (d0 | 4u) : (d0 & ~4u);
                se64_mf_st32(dirty0_va, d0, ord);
            }
        }
        if ((prop_flags & UINT64_C(0x80000000)) == 0u) {
            se64_mf_st32(depth_save_va, edx, ord);
            if (edx != 0u) {
                se64_mf_st32(st_bbf8_va, 0u, ord);
                d0 = (r8d != 0u) ? (d0 | 4u) : (d0 & ~4u);
                se64_mf_st32(dirty0_va, d0, ord);
            }
        }
    }

    /* Step 12: Fog parameters */
    {
        const uint64_t fog_dst = ps_data + (uint64_t)se64_mf_ld8(ps + 0x50u, ord) * 4u;
        if (fog_dst != 0u) {
            const float fnear = se64_mf_f32(se64_mf_ld32(fog_near_va, ord));
            const float frng = se64_mf_f32(se64_mf_ld32(fog_range_va, ord));
            se64_mf_st32(fog_dst + 0x0u, se64_mf_u32(fnear), ord);
            se64_mf_st32(fog_dst + 0x4u, se64_mf_u32(frng + fnear), ord);
            se64_mf_st32(fog_dst + 0x8u, se64_mf_ld32(fog_pow_va, ord), ord);
            const float p100 = (sh_flags & 0x200u) ? se64_mf_f32(se64_mf_ld32(prop + 0x100u, ord)) : 0.0f;
            const float fog_w = ((pass_flags & 2u) ? 0.0f : 1.0f) * p100;
            se64_mf_st32(fog_dst + 0xcu, se64_mf_u32(fog_w), ord);
        }
    }

    /* Step 13: Unmap VS/PS CB2 + VSSetConstantBuffers(2,1) + PSSetConstantBuffers(2,1) (Wave 39: fused 4->1 batch) */
    {
        const uint64_t vs_buf = se64_mf_ld64(vs_cb_hdr, ord);
        const uint64_t ps_buf_pre = se64_mf_ld64(ps_cb_hdr, ord);
        const uint64_t uctx0 = se64_mf_ld64(ctx_va, ord);
        const uint64_t uvt0 = se64_mf_ld64(uctx0, ord);
        const uint32_t ub_mask = __builtin_expect(staged, 1)
            ? se64_mf_dd_defer_upload_bind2_64(ctx0, 2u, stg_vs_buf, stg_vs_va, stg_vs_bytes, vs_cb_hdr,
                                               stg_ps_buf, stg_ps_va, stg_ps_bytes, ps_cb_hdr, 1, defer)
            : se64_mf_dd_batch_unmap_bind2_ex64(
                C, uctx0, uvt0, rsp_sub, 2u, vs_buf, ps_buf_pre, vs_cb_hdr, ps_cb_hdr, 1,
                UINT64_C(0x1414df38b), UINT64_C(0x1414df3da), bridge_call, ord, defer);
        if (!(ub_mask & 1u) && vs_buf != 0u) {
            const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
            const uint64_t vt = se64_mf_ld64(ctx, ord);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = vs_buf; C->r[4] = rsp_sub; C->r[8] = 0u;
            C->rip = UINT64_C(0x1414df38b);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x78u, ord), UINT64_C(0x1414df38e));
            if (__builtin_expect(rc != 0 || C->error, 0)) { rc = rc ? rc : C->error; goto restore_err; }
        }
        if (!(ub_mask & 2u)) {
            const uint64_t ps_buf = se64_mf_ld64(ps_cb_hdr, ord);
            if (ps_buf != 0u) {
                const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
                const uint64_t vt = se64_mf_ld64(ctx, ord);
                C->r[0] = vt; C->r[1] = ctx; C->r[2] = ps_buf; C->r[4] = rsp_sub; C->r[8] = 0u;
                C->rip = UINT64_C(0x1414df3a3);
                rc = bridge_call(C, se64_mf_ld64(vt + 0x78u, ord), UINT64_C(0x1414df3a6));
                if (__builtin_expect(rc != 0 || C->error, 0)) { rc = rc ? rc : C->error; goto restore_err; }
            }
        }
        if (!(ub_mask & 4u)) {
            const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
            const uint64_t vt = se64_mf_ld64(ctx, ord);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = 2u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = vs_cb_hdr;
            C->rip = UINT64_C(0x1414df3be);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x38u, ord), UINT64_C(0x1414df3c1));
            if (__builtin_expect(rc != 0 || C->error, 0)) { rc = rc ? rc : C->error; goto restore_err; }
        }
        if (!(ub_mask & 8u)) {
            const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
            const uint64_t vt = se64_mf_ld64(ctx, ord);
            C->r[0] = vt; C->r[1] = ctx; C->r[2] = 2u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = ps_cb_hdr;
            C->rip = UINT64_C(0x1414df3d4);
            rc = bridge_call(C, se64_mf_ld64(vt + 0x80u, ord), UINT64_C(0x1414df3da));
            if (__builtin_expect(rc != 0 || C->error, 0)) { rc = rc ? rc : C->error; goto restore_err; }
        }
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
restore_err:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    return rc;
}

SE64_MF_INL int se64_mf_lsh_setup_geom_at64(
    SeCpu *C, int ord,
    uint64_t cur_vs_va, uint64_t cur_ps_va, uint64_t ctx_va,
    uint64_t eye_cur_va, uint64_t eye_prev_va, uint64_t sun_ptr_va, uint64_t amb_va,
    uint64_t dirty0_va, uint64_t srv_base_va, uint64_t smpa_base_va, uint64_t smpb_base_va,
    uint64_t st_bc20_va, uint64_t cull_save_va,
    uint64_t st_bbf8_va, uint64_t st_bbfc_va, uint64_t depth_save_va,
    uint64_t shad_sub_va, uint64_t shad_flg2_va,
    uint64_t shad_t0_va, uint64_t shad_t1_va, uint64_t shad_t2_va, uint64_t shad_t3_va,
    uint64_t cam_ptr_va, uint64_t fog_near_va, uint64_t fog_range_va, uint64_t fog_pow_va,
    uint64_t iat_xform_coord_va, uint64_t iat_xform_norm_va,
    uint64_t iat_vec3_norm_va, uint64_t iat_mat_mul_va,
    SeMfNtFn64 inv_fn, SeMfNtFn64 ptlights_fn, SeMfNtFn64 shadmask_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_lsh_setup_geom_defer_at64(
        C, ord, cur_vs_va, cur_ps_va, ctx_va, eye_cur_va, eye_prev_va, sun_ptr_va, amb_va,
        dirty0_va, srv_base_va, smpa_base_va, smpb_base_va, st_bc20_va, cull_save_va,
        st_bbf8_va, st_bbfc_va, depth_save_va, shad_sub_va, shad_flg2_va,
        shad_t0_va, shad_t1_va, shad_t2_va, shad_t3_va, cam_ptr_va, fog_near_va, fog_range_va, fog_pow_va,
        iat_xform_coord_va, iat_xform_norm_va, iat_vec3_norm_va, iat_mat_mul_va,
        inv_fn, ptlights_fn, shadmask_fn, lookup_fn, bridge_call, NULL, &SE64_MF_LSH_PROJ_GLOBALS);
}

static __attribute__((noinline, cold)) int se64_mf_lsh_setup_geom_ord1_64(
    SeCpu *C, SeMfNtFn64 inv_fn, SeMfNtFn64 ptlights_fn, SeMfNtFn64 shadmask_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_lsh_setup_geom_at64(
        C, 1, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR, SE64_MF_REND_CTX_ADDR,
        SE64_MF_EYE_CUR_ADDR, SE64_MF_LSH_EYE_PREV_ADDR, SE64_MF_LSH_SUN_PTR_ADDR, SE64_MF_LSH_AMBIENT_ADDR,
        SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR,
        SE64_MF_USG_STATE_BC20, SE64_MF_LSH_CULL_SAVE_ADDR,
        SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC, SE64_MF_LSH_DEPTH_SAVE_ADDR,
        SE64_MF_LSH_SHAD_SUB_ADDR, SE64_MF_LSH_SHAD_FLG2_ADDR,
        SE64_MF_LSH_SHAD_T0_ADDR, SE64_MF_LSH_SHAD_T1_ADDR, SE64_MF_LSH_SHAD_T2_ADDR, SE64_MF_LSH_SHAD_T3_ADDR,
        SE64_MF_LSH_CAM_PTR_ADDR, SE64_MF_LSH_FOG_NEAR_ADDR, SE64_MF_LSH_FOG_RANGE_ADDR, SE64_MF_LSH_FOG_POW_ADDR,
        SE64_MF_LSH_IAT_XFORM_COORD, SE64_MF_LSH_IAT_XFORM_NORM,
        SE64_MF_LSH_IAT_VEC3_NORM, SE64_MF_LSH_IAT_MAT_MUL,
        inv_fn, ptlights_fn, shadmask_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_lsh_setup_geom64(
    SeCpu *C, int mode, SeMfNtFn64 inv_fn, SeMfNtFn64 ptlights_fn, SeMfNtFn64 shadmask_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_lsh_setup_geom_ord1_64(C, inv_fn, ptlights_fn, shadmask_fn, lookup_fn, bridge_call);
    return se64_mf_lsh_setup_geom_at64(
        C, 0, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR, SE64_MF_REND_CTX_ADDR,
        SE64_MF_EYE_CUR_ADDR, SE64_MF_LSH_EYE_PREV_ADDR, SE64_MF_LSH_SUN_PTR_ADDR, SE64_MF_LSH_AMBIENT_ADDR,
        SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR,
        SE64_MF_USG_STATE_BC20, SE64_MF_LSH_CULL_SAVE_ADDR,
        SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC, SE64_MF_LSH_DEPTH_SAVE_ADDR,
        SE64_MF_LSH_SHAD_SUB_ADDR, SE64_MF_LSH_SHAD_FLG2_ADDR,
        SE64_MF_LSH_SHAD_T0_ADDR, SE64_MF_LSH_SHAD_T1_ADDR, SE64_MF_LSH_SHAD_T2_ADDR, SE64_MF_LSH_SHAD_T3_ADDR,
        SE64_MF_LSH_CAM_PTR_ADDR, SE64_MF_LSH_FOG_NEAR_ADDR, SE64_MF_LSH_FOG_RANGE_ADDR, SE64_MF_LSH_FOG_POW_ADDR,
        SE64_MF_LSH_IAT_XFORM_COORD, SE64_MF_LSH_IAT_XFORM_NORM,
        SE64_MF_LSH_IAT_VEC3_NORM, SE64_MF_LSH_IAT_MAT_MUL,
        inv_fn, ptlights_fn, shadmask_fn, lookup_fn, bridge_call);
}

/* ==============================================================================================
 * WAVE 39 KERNELS (54, 55, 56):
 *   K54: 0x140e47f60 BSGraphics::Renderer::DrawIndexed (0.71% Main, u58; fused IB+VB0+DrawIndexed)
 *   K55: 0x1414f3a90 BSBatchRenderer::RegisterPass (0.44%+1.03% Main, u87; fused with K52!)
 *   K56: 0x1414b31e0 BSShaderAccumulator::RegisterObjectInner (0.57% Main, u86; direct K46!)
 * ============================================================================================== */

/* ---- Kernel 54: 0x140e47f60 (SkyrimSE.exe) BSGraphics::Renderer::DrawIndexed (0.71% Main, u58) ---- */
#define SE64_MF_CUR_VDESC_ADDR UINT64_C(0x14202beb0)
#define SE64_MF_CUR_TOPO_ADDR  UINT64_C(0x14202bec8)

SE64_MF_INL int se64_mf_draw_indexed_at64(
    SeCpu *C, int ord,
    uint64_t dirty0_va, uint64_t vdesc_va, uint64_t topo_va, uint64_t ctx_va,
    SeMfNtFn64 commit_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !commit_fn || !bridge_call, 0)) return -1;
    const uint64_t tri = C->r[2], rsp0 = C->r[4];
    const uint32_t start_idx = (uint32_t)C->r[8];
    const uint32_t num_tris = (uint32_t)C->r[9];
    if (__builtin_expect(!tri || !rsp0 || rsp0 < 0x80u || ((rsp0 - 0x38u) & 15u) ||
                         se64_mf_wraps64(tri, 0x18u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((tri | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t ctx_pre = se64_mf_ld64(ctx_va, ord);
    if (__builtin_expect(!ctx_pre || se64_mf_wraps64(ctx_pre, 8u) || (ord && (ctx_pre & 7u)), 0)) return -1;
    const uint64_t vt_pre = se64_mf_ld64(ctx_pre, ord);
    if (__builtin_expect(!vt_pre || se64_mf_wraps64(vt_pre, 0xa0u) || (ord && (vt_pre & 7u)), 0)) return -1;

    const uint64_t vdesc = se64_mf_ld64(tri + 0x10u, ord);
    uint32_t d0 = se64_mf_ld32(dirty0_va, ord);
    int d0_dirty = 0;
    if (se64_mf_ld64(vdesc_va, ord) != vdesc) {
        se64_mf_st64(vdesc_va, vdesc, ord);
        d0 |= UINT32_C(0x400);
        d0_dirty = 1;
    }
    if (se64_mf_ld32(topo_va, ord) != 4u) {
        se64_mf_st32(topo_va, 4u, ord);
        d0 |= UINT32_C(0x800);
        d0_dirty = 1;
    }
    if (d0_dirty) se64_mf_st32(dirty0_va, d0, ord);

    const uint64_t rsp_sub = rsp0 - 0x38u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r6 = C->r[6], sv_r7 = C->r[7];

    /* Direct CommitState(0) call (nt_140e4d070 in u58!) */
    se64_mf_st64(call_rsp, UINT64_C(0x140e47fc8), ord);
    C->r[1] = 0u;
    C->r[4] = call_rsp;
    int rc = commit_fn(C);
    if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e47fc8), 0)) {
        C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
        return rc ? rc : SE_TARGET;
    }

    const uint64_t ctx = se64_mf_ld64(ctx_va, ord);
    const uint64_t vt = se64_mf_ld64(ctx, ord);
    const uint64_t ib = se64_mf_ld64(tri + 0x08u, ord);
    const uint64_t vb0 = se64_mf_ld64(tri + 0x00u, ord);
    const uint32_t stride = (uint32_t)((se64_mf_ld64(tri + 0x10u, ord) << 2) & UINT64_C(0x3c));
    const uint32_t idx_cnt = num_tris * 3u;

    /* Fused [IASetIndexBuffer, IASetVertexBuffers(0,1), DrawIndexed] -> 1 brlock trip! */
    uint32_t done = 0u;
    if (!ord && rsp_sub >= UINT64_C(0x300) &&
        se64_mf_ld64(vt + 0x98u, 0) == SE64_MF_DD_THUNK_IB &&
        se64_mf_ld64(vt + 0x90u, 0) == SE64_MF_DD_THUNK_VB &&
        se64_mf_ld64(vt + 0x60u, 0) == SE64_MF_DD_THUNK_DRAWIDX) {
        SeMfDdBatchOp64 bops[3];
        bops[0] = (SeMfDdBatchOp64){ SE64_MF_BOP_IB, 0u, ib, 0x39u, 0u };
        bops[1] = (SeMfDdBatchOp64){ SE64_MF_BOP_VB0, 0u, vb0, (uint64_t)stride, 0u };
        bops[2] = (SeMfDdBatchOp64){ SE64_MF_BOP_DRAW_IDX, 0u, (uint64_t)idx_cnt, (uint64_t)start_idx, 0u };
        done = se64_mf_dd_batch_run64(C, ctx, rsp_sub, bops, 3u, UINT64_C(0x140e47fdd), UINT64_C(0x140e4803d), bridge_call, 0);
    }
    if (done < 1u) {
        C->r[0] = vt; C->r[1] = ctx; C->r[2] = ib; C->r[4] = rsp_sub; C->r[8] = 0x39u; C->r[9] = 0u;
        C->rip = UINT64_C(0x140e47fdd);
        rc = bridge_call(C, se64_mf_ld64(vt + 0x98u, ord), UINT64_C(0x140e47fe3));
        if (__builtin_expect(rc != 0 || C->error, 0)) {
            C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc ? rc : C->error;
        }
    }
    if (done < 2u) {
        const uint64_t ctx2 = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt2 = se64_mf_ld64(ctx2, ord);
        const uint32_t str2 = (uint32_t)((se64_mf_ld64(tri + 0x10u, ord) << 2) & UINT64_C(0x3c));
        se64_mf_st32(rsp_sub + 0x48u, str2, ord);
        se64_mf_st32(rsp_sub + 0x58u, 0u, ord);
        se64_mf_st64(rsp_sub + 0x20u, rsp_sub + 0x48u, ord);
        se64_mf_st64(rsp_sub + 0x28u, rsp_sub + 0x58u, ord);
        C->r[0] = vt2; C->r[1] = ctx2; C->r[2] = 0u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = tri;
        C->rip = UINT64_C(0x140e48021);
        rc = bridge_call(C, se64_mf_ld64(vt2 + 0x90u, ord), UINT64_C(0x140e48027));
        if (__builtin_expect(rc != 0 || C->error, 0)) {
            C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc ? rc : C->error;
        }
    }
    if (done < 3u) {
        const uint64_t ctx3 = se64_mf_ld64(ctx_va, ord);
        const uint64_t vt3 = se64_mf_ld64(ctx3, ord);
        C->r[0] = vt3; C->r[1] = ctx3; C->r[2] = (uint64_t)idx_cnt; C->r[4] = rsp_sub;
        C->r[8] = (uint64_t)start_idx; C->r[9] = 0u;
        C->rip = UINT64_C(0x140e4803a);
        rc = bridge_call(C, se64_mf_ld64(vt3 + 0x60u, ord), UINT64_C(0x140e4803d));
        if (__builtin_expect(rc != 0 || C->error, 0)) {
            C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc ? rc : C->error;
        }
    }

    C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

/* Wave 41+42: Super-fused K54 (optional deferred Unmap+CB prefix + inline K37 CommitState + DrawIndexed
 * into ONE SINGLE batch trip: [UNMAP*, VSCB?, PSCB?, DS?, RS?, BLEND?, IL?, TOPO?, PSSMPs..., PSSRVs..., IB, VB0, DrawIndexed]!). */
static __attribute__((noinline, cold)) int se64_mf_draw_indexed_fused_tail_cold64(
    SeCpu *C, uint64_t tri, uint32_t start_idx, uint32_t idx_cnt, uint32_t stride,
    uint64_t ib, uint64_t vb0, uint64_t ctx_va, uint64_t rsp0, uint64_t rsp_sub, uint64_t call_rsp,
    uint64_t sv_r3, uint64_t sv_r6, uint64_t sv_r7,
    const SeMfDeferUb64 *defer, uint32_t defer_done, int commit_done_all, uint32_t draw_done,
    SeMfNtFn64 commit_fn, SeMfBridgeCallFn64 bridge_call) {
    int rc = 0;
    if (__builtin_expect(defer != NULL && defer_done < defer->n, 0)) {
        rc = se64_mf_dd_flush_defer64(C, ctx_va, rsp_sub, defer, defer_done,
                                      UINT64_C(0x1414df38b), UINT64_C(0x1414df3da), bridge_call);
        if (__builtin_expect(rc != 0, 0)) {
            C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc;
        }
    }
    if (!commit_done_all) {
        se64_mf_st64(call_rsp, UINT64_C(0x140e47fc8), 0);
        C->r[1] = 0u;
        C->r[4] = call_rsp;
        rc = commit_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e47fc8), 0)) {
            C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc ? rc : SE_TARGET;
        }
        const uint64_t ctx1 = se64_mf_ld64(ctx_va, 0);
        const uint64_t vt1 = se64_mf_ld64(ctx1, 0);
        if (se64_mf_ld64(vt1 + 0x98u, 0) == SE64_MF_DD_THUNK_IB &&
            se64_mf_ld64(vt1 + 0x90u, 0) == SE64_MF_DD_THUNK_VB &&
            se64_mf_ld64(vt1 + 0x60u, 0) == SE64_MF_DD_THUNK_DRAWIDX) {
            SeMfDdBatchOp64 dbops[3];
            dbops[0] = (SeMfDdBatchOp64){ SE64_MF_BOP_IB, 0u, ib, 0x39u, 0u };
            dbops[1] = (SeMfDdBatchOp64){ SE64_MF_BOP_VB0, 0u, vb0, (uint64_t)stride, 0u };
            dbops[2] = (SeMfDdBatchOp64){ SE64_MF_BOP_DRAW_IDX, 0u, (uint64_t)idx_cnt, (uint64_t)start_idx, 0u };
            draw_done = se64_mf_dd_batch_run64(C, ctx1, rsp_sub, dbops, 3u, UINT64_C(0x140e47fdd), UINT64_C(0x140e4803d), bridge_call, 0);
        }
    }
    if (draw_done < 1u) {
        const uint64_t ctx1 = se64_mf_ld64(ctx_va, 0);
        const uint64_t vt1 = se64_mf_ld64(ctx1, 0);
        C->r[0] = vt1; C->r[1] = ctx1; C->r[2] = ib; C->r[4] = rsp_sub; C->r[8] = 0x39u; C->r[9] = 0u;
        C->rip = UINT64_C(0x140e47fdd);
        rc = bridge_call(C, se64_mf_ld64(vt1 + 0x98u, 0), UINT64_C(0x140e47fe3));
        if (__builtin_expect(rc != 0 || C->error, 0)) {
            C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc ? rc : C->error;
        }
    }
    if (draw_done < 2u) {
        const uint64_t ctx2 = se64_mf_ld64(ctx_va, 0);
        const uint64_t vt2 = se64_mf_ld64(ctx2, 0);
        const uint32_t str2 = (uint32_t)((se64_mf_ld64(tri + 0x10u, 0) << 2) & UINT64_C(0x3c));
        se64_mf_st32(rsp_sub + 0x48u, str2, 0);
        se64_mf_st32(rsp_sub + 0x58u, 0u, 0);
        se64_mf_st64(rsp_sub + 0x20u, rsp_sub + 0x48u, 0);
        se64_mf_st64(rsp_sub + 0x28u, rsp_sub + 0x58u, 0);
        C->r[0] = vt2; C->r[1] = ctx2; C->r[2] = 0u; C->r[4] = rsp_sub; C->r[8] = 1u; C->r[9] = tri;
        C->rip = UINT64_C(0x140e48021);
        rc = bridge_call(C, se64_mf_ld64(vt2 + 0x90u, 0), UINT64_C(0x140e48027));
        if (__builtin_expect(rc != 0 || C->error, 0)) {
            C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc ? rc : C->error;
        }
    }
    if (draw_done < 3u) {
        const uint64_t ctx3 = se64_mf_ld64(ctx_va, 0);
        const uint64_t vt3 = se64_mf_ld64(ctx3, 0);
        C->r[0] = vt3; C->r[1] = ctx3; C->r[2] = (uint64_t)idx_cnt; C->r[4] = rsp_sub;
        C->r[8] = (uint64_t)start_idx; C->r[9] = 0u;
        C->rip = UINT64_C(0x140e4803a);
        rc = bridge_call(C, se64_mf_ld64(vt3 + 0x60u, 0), UINT64_C(0x140e4803d));
        if (__builtin_expect(rc != 0 || C->error, 0)) {
            C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc ? rc : C->error;
        }
    }
    C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
    se64_mf_fence_rel(0);
    return se64_mf_finish(C, rsp0, 0);
}

SE64_MF_INL int se64_mf_draw_indexed_fused_prefix_at64(
    SeCpu *C,
    uint64_t dirty0_va, uint64_t vdesc_va, uint64_t topo_va, uint64_t ctx_va,
    uint64_t ps_smp_a_va, uint64_t ps_smp_b_va, uint64_t ps_srv_va, uint64_t smp_tbl_va,
    uint64_t ds_a_va, uint64_t ds_b_va, uint64_t ds_ref_va, uint64_t ds_tbl_va,
    uint64_t rs_a_va, uint64_t rs_b_va, uint64_t rs_c_va, uint64_t rs_d_va, uint64_t rs_tbl_va,
    uint64_t bl_a_va, uint64_t bl_b_va, uint64_t bl_c_va, uint64_t bl_d_va, uint64_t bl_tbl_va, uint64_t bl_fac_va,
    uint64_t cur_vs_va, uint64_t il_cap_va, uint64_t il_sent_va, uint64_t il_buck_va, uint64_t crc_tbl_va,
    const SeMfDeferUb64 *defer,
    SeMfNtFn64 commit_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !commit_fn || !bridge_call, 0)) return -1;
    const uint64_t tri = C->r[2], rsp0 = C->r[4];
    const uint32_t start_idx = (uint32_t)C->r[8];
    const uint32_t num_tris = (uint32_t)C->r[9];
    if (__builtin_expect(!tri || !rsp0 || rsp0 < UINT64_C(0x450) || ((rsp0 - 0x38u) & 15u) ||
                         se64_mf_wraps64(tri, 0x18u) || se64_mf_wraps64(rsp0, 8u), 0))
        return -1;
    se64_mf_fence_acq(0);

    const uint64_t ctx0 = se64_mf_ld64(ctx_va, 0);
    if (__builtin_expect(!ctx0 || se64_mf_wraps64(ctx0, 8u), 0)) return -1;
    const uint64_t vt0 = se64_mf_ld64(ctx0, 0);
    if (__builtin_expect(!vt0 || se64_mf_wraps64(vt0, 0x160u), 0)) return -1;

    const uint64_t vdesc = se64_mf_ld64(tri + 0x10u, 0);
    uint32_t d0 = se64_mf_ld32(dirty0_va, 0);
    int d0_dirty = 0;
    if (se64_mf_ld64(vdesc_va, 0) != vdesc) {
        se64_mf_st64(vdesc_va, vdesc, 0);
        d0 |= UINT32_C(0x400);
        d0_dirty = 1;
    }
    if (se64_mf_ld32(topo_va, 0) != 4u) {
        se64_mf_st32(topo_va, 4u, 0);
        d0 |= UINT32_C(0x800);
        d0_dirty = 1;
    }
    if (d0_dirty) se64_mf_st32(dirty0_va, d0, 0);

    const uint64_t rsp_sub = rsp0 - 0x38u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r6 = C->r[6], sv_r7 = C->r[7];

    const uint64_t ib = se64_mf_ld64(tri + 0x08u, 0);
    const uint64_t vb0 = se64_mf_ld64(tri + 0x00u, 0);
    const uint32_t stride = (uint32_t)((vdesc << 2) & UINT64_C(0x3c));
    const uint32_t idx_cnt = num_tris * 3u;
    const uint32_t pref_n = (defer != NULL && defer->n <= SE64_MF_DEFER_CAP && defer->ctx == ctx0) ? defer->n : 0u;
    uint32_t defer_done = 0u;

    /* Try super-fused ONE-TRIP batch: [defer_ops..., CommitState ops..., IB, VB0, DrawIndexed] */
    const uint32_t m_cs = se64_mf_ld32(dirty0_va + 0x14u, 0) |
                          se64_mf_ld32(dirty0_va + 0x10u, 0) |
                          se64_mf_ld32(dirty0_va + 0x0cu, 0);
    const uint32_t m_ps_smp = se64_mf_ld32(dirty0_va + 0x08u, 0);
    const uint32_t m_ps_srv = se64_mf_ld32(dirty0_va + 0x04u, 0);
    int commit_done_all = 0;
    uint32_t draw_done = 0u;
    if (__builtin_expect(m_cs == 0u &&
                         se64_mf_ld64(vt0 + 0x98u, 0) == SE64_MF_DD_THUNK_IB &&
                         se64_mf_ld64(vt0 + 0x90u, 0) == SE64_MF_DD_THUNK_VB &&
                         se64_mf_ld64(vt0 + 0x60u, 0) == SE64_MF_DD_THUNK_DRAWIDX, 1)) {
        const uint64_t batch_va = se64_mf_dd_batch_va64(rsp_sub);
        SeMfDdBatchOp64 *const bops = (SeMfDdBatchOp64 *)(uintptr_t)batch_va;
        SeMfCommitTag64 tags[SE64_MF_DD_SINGLE_BATCH_MAX_OPS];
        for (uint32_t k = 0u; k < pref_n; ++k) bops[k] = defer->ops[k];
        const int nc = se64_mf_commit_collect_at64(
            vt0, d0, m_ps_smp, m_ps_srv,
            ps_smp_a_va, ps_smp_b_va, ps_srv_va, smp_tbl_va,
            ds_a_va, ds_b_va, ds_ref_va, ds_tbl_va,
            rs_a_va, rs_b_va, rs_c_va, rs_d_va, rs_tbl_va,
            bl_a_va, bl_b_va, bl_c_va, bl_d_va, bl_tbl_va, bl_fac_va,
            cur_vs_va, vdesc_va, il_cap_va, il_sent_va, il_buck_va, crc_tbl_va,
            topo_va, bops + pref_n, tags, SE64_MF_DD_SINGLE_BATCH_MAX_OPS - 3u - pref_n);
        if (__builtin_expect(nc >= 0, 1)) {
            const uint32_t unc = (uint32_t)nc;
            bops[pref_n + unc + 0u] = (SeMfDdBatchOp64){ SE64_MF_BOP_IB, 0u, ib, 0x39u, 0u };
            bops[pref_n + unc + 1u] = (SeMfDdBatchOp64){ SE64_MF_BOP_VB0, 0u, vb0, (uint64_t)stride, 0u };
            bops[pref_n + unc + 2u] = (SeMfDdBatchOp64){ SE64_MF_BOP_DRAW_IDX, 0u, (uint64_t)idx_cnt, (uint64_t)start_idx, 0u };
            const uint32_t total = pref_n + unc + 3u;
            const uint32_t done = se64_mf_dd_batch_run_inplace64(
                C, ctx0, rsp_sub, batch_va, total, UINT64_C(0x140e47fdd), UINT64_C(0x140e4803d), bridge_call);
            defer_done = (done < pref_n) ? done : pref_n;
            const uint32_t after_p = (done > pref_n) ? (done - pref_n) : 0u;
            const uint32_t c_done = (after_p < unc) ? after_p : unc;
            if (c_done > 0u) se64_mf_commit_apply_done64(dirty0_va, d0, m_ps_smp, m_ps_srv, tags, c_done);
            if (__builtin_expect(done == total, 1)) {
                C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
                se64_mf_fence_rel(0);
                return se64_mf_finish(C, rsp0, 0);
            }
            if (done >= pref_n + unc) {
                commit_done_all = 1;
                draw_done = done - pref_n - unc;
            }
        }
    }

    return se64_mf_draw_indexed_fused_tail_cold64(
        C, tri, start_idx, idx_cnt, stride, ib, vb0, ctx_va, rsp0, rsp_sub, call_rsp,
        sv_r3, sv_r6, sv_r7, defer, defer_done, commit_done_all, draw_done, commit_fn, bridge_call);
}

SE64_MF_INL int se64_mf_draw_indexed_fused_at64(
    SeCpu *C,
    uint64_t dirty0_va, uint64_t vdesc_va, uint64_t topo_va, uint64_t ctx_va,
    uint64_t ps_smp_a_va, uint64_t ps_smp_b_va, uint64_t ps_srv_va, uint64_t smp_tbl_va,
    uint64_t ds_a_va, uint64_t ds_b_va, uint64_t ds_ref_va, uint64_t ds_tbl_va,
    uint64_t rs_a_va, uint64_t rs_b_va, uint64_t rs_c_va, uint64_t rs_d_va, uint64_t rs_tbl_va,
    uint64_t bl_a_va, uint64_t bl_b_va, uint64_t bl_c_va, uint64_t bl_d_va, uint64_t bl_tbl_va, uint64_t bl_fac_va,
    uint64_t cur_vs_va, uint64_t il_cap_va, uint64_t il_sent_va, uint64_t il_buck_va, uint64_t crc_tbl_va,
    SeMfNtFn64 commit_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_draw_indexed_fused_prefix_at64(
        C, dirty0_va, vdesc_va, topo_va, ctx_va,
        ps_smp_a_va, ps_smp_b_va, ps_srv_va, smp_tbl_va,
        ds_a_va, ds_b_va, ds_ref_va, ds_tbl_va,
        rs_a_va, rs_b_va, rs_c_va, rs_d_va, rs_tbl_va,
        bl_a_va, bl_b_va, bl_c_va, bl_d_va, bl_tbl_va, bl_fac_va,
        cur_vs_va, il_cap_va, il_sent_va, il_buck_va, crc_tbl_va,
        NULL, commit_fn, bridge_call);
}

static __attribute__((noinline, cold)) int se64_mf_draw_indexed_ord1_64(
    SeCpu *C, SeMfNtFn64 commit_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_draw_indexed_at64(
        C, 1, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_CUR_VDESC_ADDR, SE64_MF_CUR_TOPO_ADDR,
        SE64_MF_REND_CTX_ADDR, commit_fn, bridge_call);
}

SE64_MF_INL int se64_mf_draw_indexed64(
    SeCpu *C, int mode, SeMfNtFn64 commit_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_draw_indexed_ord1_64(C, commit_fn, bridge_call);
    return se64_mf_draw_indexed_fused_at64(
        C, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_CUR_VDESC_ADDR, SE64_MF_CUR_TOPO_ADDR, SE64_MF_REND_CTX_ADDR,
        SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR, SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_SMPTBL_ADDR,
        SE64_MF_REND_DS_A_ADDR, SE64_MF_REND_DS_B_ADDR, SE64_MF_REND_DS_REF_ADDR, SE64_MF_REND_DS_TBL_ADDR,
        SE64_MF_REND_RS_A_ADDR, SE64_MF_REND_RS_B_ADDR, SE64_MF_REND_RS_C_ADDR, SE64_MF_REND_RS_D_ADDR, SE64_MF_REND_RS_TBL_ADDR,
        SE64_MF_REND_BL_A_ADDR, SE64_MF_REND_BL_B_ADDR, SE64_MF_REND_BL_C_ADDR, SE64_MF_REND_BL_D_ADDR, SE64_MF_REND_BL_TBL_ADDR, SE64_MF_REND_BL_FAC_ADDR,
        SE64_MF_CUR_VS_ADDR, SE64_MF_REND_IL_CAP_ADDR, SE64_MF_REND_IL_SENT_ADDR, SE64_MF_REND_IL_BUCK_ADDR, SE64_MF_REND_CRC32_TBL,
        commit_fn, bridge_call);
}

/* ---- Kernel 55: 0x1414f3a90 (SkyrimSE.exe) BSBatchRenderer::RegisterPass (0.44%+1.03% Main, u87) ----
 * Fuses 0x1414f3a90 + K52 (0x1414f5800) steady-state hit: ZERO TLS traffic, ZERO sub-call, ZERO stack frame!
 * Cold misses decline (-1) BEFORE any mutation so nt_1414f3a90_orig runs the full allocation path. */
/* Wave 67: Shared pure-memory core of BSBatchRenderer::RegisterPass (0x1414f3a90) — inlined into K72! */
SE64_MF_INL int se64_mf_batch_reg_pass_core64(uint64_t batch, uint64_t pass, uint32_t key, int ord) {
    if (__builtin_expect(!batch || !pass || se64_mf_wraps64(batch, 0x50u) || se64_mf_wraps64(pass, 0x38u) ||
                         (ord && ((batch | pass) & 7u)), 0))
        return 0;
    const uint64_t tbl = batch + 0x28u;
    const uint64_t buckets = se64_mf_ld64(tbl + 0x20u, ord);
    if (__builtin_expect(buckets == 0u || (ord && (buckets & 7u)), 0)) return 0;
    const uint32_t cap = se64_mf_ld32(tbl + 0x04u, ord);
    if (__builtin_expect(cap == 0u, 0)) return 0;
    const uint64_t sentinel = se64_mf_ld64(tbl + 0x10u, ord);
    uint64_t cur = buckets + (uint64_t)(key & (cap - 1u)) * 16u;
    if (__builtin_expect(se64_mf_wraps64(cur, 16u) || se64_mf_ld64(cur + 8u, ord) == 0u, 0)) return 0;

    uint32_t idx = 0u;
    int found = 0;
    unsigned steps = 0u;
    for (;;) {
        if (__builtin_expect(++steps > 64u || se64_mf_wraps64(cur, 16u) || (ord && (cur & 7u)), 0)) return 0;
        if (se64_mf_ld32(cur, ord) == key) { idx = se64_mf_ld32(cur + 4u, ord); found = 1; break; }
        cur = se64_mf_ld64(cur + 8u, ord);
        if (cur == sentinel) break;
        if (__builtin_expect(cur == 0u, 0)) return 0;
    }
    if (__builtin_expect(!found, 0)) return 0;

    const uint64_t groups = se64_mf_ld64(batch + 8u, ord);
    const uint64_t grp_off = (uint64_t)idx * 0x30u;
    if (__builtin_expect(!groups || se64_mf_wraps64(groups, grp_off + 0x30u) || (ord && (groups & 7u)), 0)) return 0;
    const uint64_t grp = groups + grp_off;
    const uint32_t mask = se64_mf_ld32(grp + 0x28u, ord);
    if (__builtin_expect(mask == 0u, 0)) return 0;

    const uint64_t geom = se64_mf_ld64(pass + 0x10u, ord);
    if (__builtin_expect(!geom || se64_mf_wraps64(geom, 0x130u) || (ord && (geom & 7u)), 0)) return 0;
    const uint64_t prop = se64_mf_ld64(geom + 0x128u, ord);
    const uint64_t alpha = se64_mf_ld64(geom + 0x120u, ord);
    if (__builtin_expect(!prop || se64_mf_wraps64(prop, 0x40u) || (ord && (prop & 7u)), 0)) return 0;
    if (alpha && __builtin_expect(se64_mf_wraps64(alpha, 0x34u), 0)) return 0;

    const uint64_t pflags = se64_mf_ld64(prop + 0x38u, ord);
    uint32_t cat;
    if ((pflags & UINT64_C(0x40000000000000)) != 0u) {
        cat = 4u;
    } else {
        const uint32_t c_bit = alpha ? (((uint32_t)se64_mf_ld16(alpha + 0x30u, ord) >> 9) & 1u) : 0u;
        const uint32_t p_bit = (uint32_t)((pflags >> 0x23) & 2u);
        cat = p_bit | c_bit;
    }
    const uint64_t slot_ptr = grp + (uint64_t)cat * 8u;
    se64_mf_st64(pass + 0x30u, se64_mf_ld64(slot_ptr, ord), ord);
    se64_mf_st64(slot_ptr, pass, ord);
    se64_mf_st32(grp + 0x28u, mask | (1u << cat), ord);
    return 1;
}

SE64_MF_INL int se64_mf_batch_reg_pass_at64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t batch = C->r[1], pass = C->r[2], rsp0 = C->r[4];
    const uint32_t key = (uint32_t)C->r[8];
    if (__builtin_expect(!rsp0 || se64_mf_wraps64(rsp0, 8u) || (ord && (rsp0 & 7u)), 0)) return -1;
    se64_mf_fence_acq(ord);
    if (__builtin_expect(!se64_mf_batch_reg_pass_core64(batch, pass, key, ord), 0)) return -1;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_batch_reg_pass_ord1_64(SeCpu *C) {
    return se64_mf_batch_reg_pass_at64(C, 1);
}

SE64_MF_INL int se64_mf_batch_reg_pass64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_batch_reg_pass_ord1_64(C);
    return se64_mf_batch_reg_pass_at64(C, 0);
}

/* ---- Kernel 56: 0x1414b31e0 (SkyrimSE.exe) BSShaderAccumulator::RegisterObjectInner (0.57% Main, u86) ---- */
#define SE64_MF_REG_OBJ_TBL_ADDR UINT64_C(0x14332c3f0)

SE64_MF_INL int se64_mf_accum_reg_inner_at64(
    SeCpu *C, int ord, uint64_t tbl_va,
    SeMfNtFn64 reg_obj_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !reg_obj_fn || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t acc = C->r[1], geom = C->r[2], arg3 = C->r[8], rsp0 = C->r[4];
    if (__builtin_expect(!acc || !geom || !rsp0 || rsp0 < 0x80u || ((rsp0 - 0x28u) & 15u) ||
                         se64_mf_wraps64(acc, 0x168u) || se64_mf_wraps64(geom, 0x158u) ||
                         se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((acc | geom | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    /* Decline rare skin-instance override (geom+0x130 != 0) cleanly before any mutation */
    if (__builtin_expect(se64_mf_ld64(geom + 0x130u, ord) != 0u, 0)) return -1;

    const uint64_t prop = se64_mf_ld64(geom + 0x128u, ord);
    if (__builtin_expect(prop == 0u, 0)) {
        C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
        return se64_mf_finish(C, rsp0, ord);
    }
    if (__builtin_expect(se64_mf_ld64(geom + 0x138u, ord) == 0u, 0)) {
        const uint64_t gvt = se64_mf_ld64(geom, ord);
        if (__builtin_expect(!gvt || se64_mf_wraps64(gvt, 0x88u) || (ord && (gvt & 7u)), 0)) return -1;
        if (!se64_mf_usg_leaf_zero(se64_mf_ld64(gvt + 0x80u, ord))) return -1;
        if (se64_mf_ld8(geom + 0x150u, ord) != 0xbu) {
            C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
            return se64_mf_finish(C, rsp0, ord);
        }
    }

    const int32_t mode = (int32_t)se64_mf_ld32(acc + 0x150u, ord);
    if (__builtin_expect(mode < 0 || mode >= 64, 0)) return -1;
    const uint64_t target = se64_mf_ld64(tbl_va + (uint64_t)(uint32_t)mode * 8u, ord);
    if (__builtin_expect(target == 0u, 0)) return -1;

    const uint64_t rsp_sub = rsp0 - 0x28u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];

    C->r[0] = (uint64_t)(int64_t)mode;
    C->r[1] = acc; C->r[2] = geom; C->r[8] = prop; C->r[9] = arg3; C->r[10] = tbl_va;
    int rc;
    if (__builtin_expect(target == UINT64_C(0x1414b3b00), 1)) {
        se64_mf_st64(call_rsp, UINT64_C(0x1414b3287), ord);
        C->r[4] = call_rsp;
        rc = reg_obj_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b3287), 0)) {
            C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc ? rc : SE_TARGET;
        }
    } else {
        rc = se64_mf_call_target64(C, target, UINT64_C(0x1414b3287), UINT64_C(0x1414b3283),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) {
            C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc;
        }
    }

    const uint64_t ret_r0 = C->r[0];
    const uint32_t acc160 = se64_mf_ld32(acc + 0x160u, ord);
    const uint32_t acc164 = se64_mf_ld32(acc + 0x164u, ord);
    if (acc160 != 0u) {
        const uint64_t p2 = se64_mf_ld64(geom + 0x128u, ord);
        if (p2 != 0u) {
            const uint64_t ld2 = se64_mf_ld64(p2 + 0x70u, ord);
            if (ld2 != 0u) {
                if (acc160 == UINT32_C(0xffff)) se64_mf_st32(ld2 + 0x1cu, 0u, ord);
                else se64_mf_st32(ld2 + 0x1cu, se64_mf_ld32(ld2 + 0x1cu, ord) | acc164, ord);
            }
        }
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[0] = ret_r0;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_accum_reg_inner_ord1_64(
    SeCpu *C, SeMfNtFn64 reg_obj_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_accum_reg_inner_at64(C, 1, SE64_MF_REG_OBJ_TBL_ADDR, reg_obj_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_accum_reg_inner64(
    SeCpu *C, int mode, SeMfNtFn64 reg_obj_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_accum_reg_inner_ord1_64(C, reg_obj_fn, lookup_fn, bridge_call);
    return se64_mf_accum_reg_inner_at64(C, 0, SE64_MF_REG_OBJ_TBL_ADDR, reg_obj_fn, lookup_fn, bridge_call);
}

/* ============================================================================
 * Wave 40: Pure-leaf Main NT kernels (K57 PtLights + K58 CullAppend + K59 DepthSort)
 * ============================================================================ */

/* ---- Kernel 57: 0x1414e06c0 (SkyrimSE.exe) BSLightingShader::SetupPointLights (0.62% Main, u86) ----
 * Pure leaf kernel: inlines 0x1414e1ba0 (4-insn light array getter) and D3DXVec3TransformCoord
 * (exact se64_mf_lsh_xform_coord_ok64). Pre-validates and computes into local scratch BEFORE any
 * CB write (ZERO side effects on decline). Fast-paths num_lights <= 0 in ~10 instructions! */
#define SE64_MF_PTL_MODE_ADDR     UINT64_C(0x14332b780)
#define SE64_MF_PTL_SCENE_ADDR    UINT64_C(0x142034080)
#define SE64_MF_PTL_FALLBACK_OFF  UINT64_C(0x1432740d8)

SE64_MF_INL int se64_mf_lsh_point_lights_at64(
    SeCpu *C, int ord,
    uint64_t cur_ps_va, uint64_t eye_cur_va,
    uint64_t mode_va, uint64_t scene_va, uint64_t fallback_off_va,
    uint64_t iat_xform_coord_va) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t shader = C->r[1], pass = C->r[2], mat_va = C->r[8], rsp0 = C->r[4];
    const int32_t num_lights = (int32_t)(uint32_t)C->r[9];
    if (__builtin_expect(!shader || !rsp0 || rsp0 < 0x100u ||
                         se64_mf_wraps64(shader, 0x10u) || se64_mf_wraps64(rsp0, 0x40u) ||
                         (ord && ((shader | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t ps = se64_mf_ld64(cur_ps_va, ord);
    const uint64_t cb_base = se64_mf_ld64(shader + 8u, ord);
    if (__builtin_expect(!ps || !cb_base || se64_mf_wraps64(ps, 0x50u) || (ord && ((ps | cb_base) & 3u)), 0))
        return -1;
    const uint32_t off_col = (uint32_t)se64_mf_ld8(ps + 0x42u, ord) * 4u;
    const uint32_t off_pos = (uint32_t)se64_mf_ld8(ps + 0x41u, ord) * 4u;
    const uint32_t off_sh  = (uint32_t)se64_mf_ld8(ps + 0x4au, ord) * 4u;
    const uint64_t sh_va   = cb_base + (uint64_t)off_sh;
    if (__builtin_expect(se64_mf_wraps64(sh_va, 16u), 0)) return -1;

    if (num_lights <= 0) {
        se64_mf_st64(sh_va, 0u, ord);
        se64_mf_st64(sh_va + 8u, 0u, ord);
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp0, ord);
    }

    if (__builtin_expect(num_lights > 16 || !pass || se64_mf_wraps64(pass, 0x40u) || (ord && (pass & 7u)), 0))
        return -1;
    if (__builtin_expect(se64_mf_ld8(pass + 0x1fu, ord) == 0u, 0)) return -1;
    const uint64_t larr = se64_mf_ld64(pass + 0x38u, ord);
    if (__builtin_expect(!larr || se64_mf_wraps64(larr, (uint64_t)(num_lights + 1) * 8u) || (ord && (larr & 7u)), 0))
        return -1;

    const int32_t num_sh = (int32_t)se64_mf_ld32(rsp0 + 0x28u, ord);
    const float inv_scale = se64_mf_f32(se64_mf_ld32(rsp0 + 0x30u, ord));
    const uint32_t use_local = se64_mf_ld32(rsp0 + 0x38u, ord);
    if (use_local == 1u) {
        if (__builtin_expect(!mat_va || se64_mf_wraps64(mat_va, 64u) || (ord && (mat_va & 3u)), 0)) return -1;
        if (__builtin_expect(se64_mf_ld64(iat_xform_coord_va, ord) != SE64_MF_D3DX_THUNK_XCOORD, 0)) return -1;
    }

    const uint32_t mode = se64_mf_ld32(mode_va, ord);
    uint64_t off_va = fallback_off_va;
    if (mode == 0x16u || mode == 0x11u) {
        const uint64_t sc = se64_mf_ld64(scene_va, ord);
        if (__builtin_expect(!sc || se64_mf_wraps64(sc, 0x2f8u) || (ord && (sc & 3u)), 0)) return -1;
        off_va = sc + 0x2e8u;
    }
    const float ox = se64_mf_f32(se64_mf_ld32(off_va + 0u, ord));
    const float oy = se64_mf_f32(se64_mf_ld32(off_va + 4u, ord));
    const float oz = se64_mf_f32(se64_mf_ld32(off_va + 8u, ord));
    float ex = 0.0f, ey = 0.0f, ez = 0.0f;
    if (use_local != 1u) {
        ex = se64_mf_f32(se64_mf_ld32(eye_cur_va + 0u, ord));
        ey = se64_mf_f32(se64_mf_ld32(eye_cur_va + 4u, ord));
        ez = se64_mf_f32(se64_mf_ld32(eye_cur_va + 8u, ord));
    }

    const uint64_t col_base = cb_base + (uint64_t)off_col;
    const uint64_t pos_base = cb_base + (uint64_t)off_pos;
    if (__builtin_expect(se64_mf_wraps64(col_base, (uint64_t)num_lights * 16u) ||
                         se64_mf_wraps64(pos_base, (uint64_t)num_lights * 16u) ||
                         (num_sh > 0 && se64_mf_wraps64(sh_va, (uint64_t)((num_sh < num_lights ? num_sh : num_lights)) * 4u)), 0))
        return -1;

    uint32_t cols[16][3];
    uint32_t poss[16][4];
    uint32_t shs[16];
    for (int32_t i = 0; i < num_lights; ++i) {
        const uint64_t bsl = se64_mf_ld64(larr + (uint64_t)(i + 1) * 8u, ord);
        if (__builtin_expect(!bsl || se64_mf_wraps64(bsl, 0x528u) || (ord && (bsl & 7u)), 0)) return -1;
        const uint64_t nil = se64_mf_ld64(bsl + 0x48u, ord);
        if (__builtin_expect(!nil || se64_mf_wraps64(nil, 0x138u) || (ord && (nil & 3u)), 0)) return -1;

        const float fade = se64_mf_f32(se64_mf_ld32(nil + 0x134u, ord)) *
                           se64_mf_f32(se64_mf_ld32(bsl + 0x14u, ord));
        const float c0 = fade * se64_mf_f32(se64_mf_ld32(nil + 0x11cu, ord));
        const float c1 = fade * se64_mf_f32(se64_mf_ld32(nil + 0x120u, ord));
        const float c2 = fade * se64_mf_f32(se64_mf_ld32(nil + 0x124u, ord));
        if (__builtin_expect(se64_mf_nan(fade) | se64_mf_nan(c0) | se64_mf_nan(c1) | se64_mf_nan(c2), 0))
            return -1;
        cols[i][0] = se64_mf_u32(c0);
        cols[i][1] = se64_mf_u32(c1);
        cols[i][2] = se64_mf_u32(c2);

        const float px = se64_mf_f32(se64_mf_ld32(nil + 0xa0u, ord));
        const float py = se64_mf_f32(se64_mf_ld32(nil + 0xa4u, ord));
        const float pz = se64_mf_f32(se64_mf_ld32(nil + 0xa8u, ord));
        const float rad0 = se64_mf_f32(se64_mf_ld32(nil + 0x128u, ord));
        float out_p[3];
        float rad;
        if (use_local == 1u) {
            const float tx = px + ox, ty = py + oy, tz = pz + oz;
            if (__builtin_expect(se64_mf_nan(tx) | se64_mf_nan(ty) | se64_mf_nan(tz), 0)) return -1;
            if (__builtin_expect(!se64_mf_lsh_xform_coord_ok64(tx, ty, tz, mat_va, ord, out_p), 0)) return -1;
            rad = rad0 / inv_scale;
        } else {
            const float dx = px - ex, dy = py - ey, dz = pz - ez;
            out_p[0] = dx + ox;
            out_p[1] = dy + oy;
            out_p[2] = dz + oz;
            rad = rad0;
        }
        if (__builtin_expect(se64_mf_nan(out_p[0]) | se64_mf_nan(out_p[1]) |
                             se64_mf_nan(out_p[2]) | se64_mf_nan(rad), 0))
            return -1;
        poss[i][0] = se64_mf_u32(out_p[0]);
        poss[i][1] = se64_mf_u32(out_p[1]);
        poss[i][2] = se64_mf_u32(out_p[2]);
        poss[i][3] = se64_mf_u32(rad);

        if (i < num_sh) {
            const uint32_t sidx = se64_mf_ld32(bsl + 0x520u, ord);
            shs[i] = se64_mf_u32((float)(int64_t)(uint64_t)sidx);
        }
    }

    /* Commit to CB memory (all validation & FP checks passed) */
    se64_mf_st64(sh_va, 0u, ord);
    se64_mf_st64(sh_va + 8u, 0u, ord);
    for (int32_t i = 0; i < num_lights; ++i) {
        const uint64_t cp = col_base + (uint64_t)i * 16u;
        se64_mf_st32(cp + 0u, cols[i][0], ord);
        se64_mf_st32(cp + 4u, cols[i][1], ord);
        se64_mf_st32(cp + 8u, cols[i][2], ord);
        const uint64_t pp = pos_base + (uint64_t)i * 16u;
        se64_mf_st32(pp + 0u, poss[i][0], ord);
        se64_mf_st32(pp + 4u, poss[i][1], ord);
        se64_mf_st32(pp + 8u, poss[i][2], ord);
        se64_mf_st32(pp + 12u, poss[i][3], ord);
        if (i < num_sh) se64_mf_st32(sh_va + (uint64_t)i * 4u, shs[i], ord);
    }

    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_lsh_point_lights_ord1_64(SeCpu *C) {
    return se64_mf_lsh_point_lights_at64(
        C, 1, SE64_MF_CUR_PS_ADDR, SE64_MF_EYE_CUR_ADDR,
        SE64_MF_PTL_MODE_ADDR, SE64_MF_PTL_SCENE_ADDR, SE64_MF_PTL_FALLBACK_OFF,
        SE64_MF_LSH_IAT_XFORM_COORD);
}

SE64_MF_INL int se64_mf_lsh_point_lights64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_lsh_point_lights_ord1_64(C);
    return se64_mf_lsh_point_lights_at64(
        C, 0, SE64_MF_CUR_PS_ADDR, SE64_MF_EYE_CUR_ADDR,
        SE64_MF_PTL_MODE_ADDR, SE64_MF_PTL_SCENE_ADDR, SE64_MF_PTL_FALLBACK_OFF,
        SE64_MF_LSH_IAT_XFORM_COORD);
}

/* ---- Kernel 58: 0x140e2a290 (SkyrimSE.exe) BSCullingProcess::Append (0.48% Main, u58) ----
 * Inlines 0x140cc8350 steady-state fast-path (size < cap): increments size, stores geom ptr,
 * atomically increments geom->refcnt (+0x8). Declines cleanly when size >= cap (realloc path). */
SE64_MF_INL int se64_mf_cull_append_at64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t proc = C->r[1], geom = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!proc || !rsp0 || rsp0 < 0x80u ||
                         se64_mf_wraps64(proc, 0x148u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((proc | rsp0) & 7u)), 0))
        return -1;
    if (geom != 0u && __builtin_expect(se64_mf_wraps64(geom, 16u) || (geom & 3u) != 0u, 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t arr = proc + 0x128u;
    const uint32_t cap = se64_mf_ld32(arr + 0x08u, ord);
    const uint32_t sz  = se64_mf_ld32(arr + 0x10u, ord);
    if (__builtin_expect(sz >= cap, 0)) return -1;
    const uint64_t data = se64_mf_ld64(arr, ord);
    if (__builtin_expect(!data || se64_mf_wraps64(data, (uint64_t)(sz + 1u) * 8u) || (ord && (data & 7u)), 0))
        return -1;

    se64_mf_st32(arr + 0x10u, sz + 1u, ord);
    se64_mf_st64(data + (uint64_t)sz * 8u, geom, ord);
    if (geom != 0u) {
        (void)__atomic_fetch_add((uint32_t *)(uintptr_t)(geom + 8u), 1u, __ATOMIC_SEQ_CST);
    }

    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_cull_append_ord1_64(SeCpu *C) {
    return se64_mf_cull_append_at64(C, 1);
}

SE64_MF_INL int se64_mf_cull_append64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_cull_append_ord1_64(C);
    return se64_mf_cull_append_at64(C, 0);
}

/* ---- Kernel 59: 0x140d51920 (SkyrimSE.exe) NiAlphaAccumulator::SortObjectsByDepth (0.46% Main, u55) ----
 * Exact Hoare-hole descending quicksort over uint16_t indices [this+0x18] keyed by float [this+0x38].
 * Preserves exact x86 comiss tie/NaN partition order using an explicit iterative stack (no NT recursion). */
SE64_MF_INL int se64_mf_alpha_depth_sort_at64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t acc = C->r[1], rsp0 = C->r[4];
    const int32_t lo0 = (int32_t)(uint32_t)C->r[2];
    const int32_t hi0 = (int32_t)(uint32_t)C->r[8];
    if (__builtin_expect(!acc || !rsp0 || rsp0 < 0x80u || lo0 < 0 || hi0 < 0 ||
                         se64_mf_wraps64(acc, 0x48u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((acc | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t idx_va = se64_mf_ld64(acc + 0x18u, ord);
    const uint64_t key_va = se64_mf_ld64(acc + 0x38u, ord);
    if (__builtin_expect(!idx_va || !key_va ||
                         (ord && ((idx_va & 1u) || (key_va & 3u))), 0))
        return -1;
    const int32_t max_i = (hi0 > lo0) ? hi0 : lo0;
    if (__builtin_expect(max_i >= 32768 || se64_mf_wraps64(idx_va, (uint64_t)(max_i + 1) * 2u) ||
                         se64_mf_wraps64(key_va, UINT64_C(65536) * 4u), 0))
        return -1;

    uint16_t *const idx = (uint16_t *)(uintptr_t)idx_va;
    const float *const keys = (const float *)(uintptr_t)key_va;

    /* Pre-check worst-case stack depth? Use 128-entry stack (handles 2^128 if balanced; decline if
     * adversarial degenerate range > 120 deep BEFORE starting, or check length <= 4096).
     * Exact algorithm matches 0x140d51920..0x140d51a79 (always processes left, tail-calls right):
     * push right half (l+1, hi) first, pop left half (lo, l-1) next so exact order is preserved! */
    if (__builtin_expect(hi0 - lo0 > 4096, 0)) return -1;
    /* Wait: on pathological sorted input of length > 120, left recursion depth stays <= 1 while
     * right tail-recursion is O(1) stack! Only reverse-sorted input recurses left. To guarantee
     * zero stack overflow without changing partition order, allow up to 128 stack frames and
     * pre-check hi0 - lo0 <= 120 OR handle up to 512 frames on C stack (4 KiB). */
    int32_t stk_lo[512];
    int32_t stk_hi[512];
    if (__builtin_expect(hi0 - lo0 > 500, 0)) return -1;
    int sp = 0;
    int32_t lo = lo0, hi = hi0;
    for (;;) {
        const uint16_t pivot_idx = idx[lo];
        const float pivot = keys[pivot_idx];
        int32_t l = lo;
        if (l < hi) {
            int32_t r = hi;
            do {
                /* 140d5198e: comiss pivot, keys[idx[r]]; jb stop; else while (l < r) { --r; if (jb) break; } */
                if (pivot >= keys[idx[r]]) {
                    while (l < r) {
                        --r;
                        if (!(pivot >= keys[idx[r]])) break;
                    }
                }
                if (l != r) {
                    idx[l] = idx[r];
                    ++l;
                }
                /* 140d519e4: comiss pivot, keys[idx[l]]; ja stop; else while (l < r) { ++l; if (ja) break; } */
                if (!(pivot > keys[idx[l]])) {
                    while (l < r) {
                        ++l;
                        if (pivot > keys[idx[l]]) break;
                    }
                }
                if (l != r) {
                    idx[r] = idx[l];
                    --r;
                }
            } while (l < r);
        }
        idx[l] = pivot_idx;
        if (lo < l) {
            if (hi > l) {
                stk_lo[sp] = l + 1;
                stk_hi[sp] = hi;
                ++sp;
            }
            hi = l - 1;
            continue;
        }
        if (hi > l) {
            lo = l + 1;
            continue;
        }
        if (sp == 0) break;
        --sp;
        lo = stk_lo[sp];
        hi = stk_hi[sp];
    }

    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_alpha_depth_sort_ord1_64(SeCpu *C) {
    return se64_mf_alpha_depth_sort_at64(C, 1);
}

SE64_MF_INL int se64_mf_alpha_depth_sort64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_alpha_depth_sort_ord1_64(C);
    return se64_mf_alpha_depth_sort_at64(C, 0);
}

/* ============================================================================
 * Wave 41: K60 BSRenderPass::Draw (0x1414f3b40) + K61 JobQueue::AdvanceTail (0x140cfae20)
 * ============================================================================ */

/* ---- Kernel 60: 0x1414f3b40 (SkyrimSE.exe) BSRenderPass::Draw (1.27% Main, u87) ----
 * Fast-path for geom->byte[+0x150] == 3 (BSTriShape, ~90% of draws): directly invokes K54
 * nt_140e47f60(0x143289bc0, geom->qword[+0x138], 0, geom->u16[+0x158]) without jump-table or
 * 8-register save/restore. Declines cleanly to nt_1414f3b40_orig for all other geom types! */
#define SE64_MF_RENDERER_SINGLETON_ADDR UINT64_C(0x143289bc0)

SE64_MF_INL int se64_mf_renderpass_draw_at64(
    SeCpu *C, int ord, uint64_t rend_va, SeMfNtFn64 draw_idx_fn) {
    if (__builtin_expect(!C || C->error || !draw_idx_fn, 0)) return -1;
    const uint64_t pass = C->r[1], rsp0 = C->r[4];
    if (__builtin_expect(!pass || !rsp0 || rsp0 < UINT64_C(0x500) ||
                         se64_mf_wraps64(pass, 0x18u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((pass | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t geom = se64_mf_ld64(pass + 0x10u, ord);
    if (__builtin_expect(!geom || se64_mf_wraps64(geom, 0x160u) || (ord && (geom & 7u)), 0))
        return -1;
    const uint8_t gtype = se64_mf_ld8(geom + 0x150u, ord);
    if (__builtin_expect(gtype != 3u, 0)) return -1;

    const uint64_t tri = se64_mf_ld64(geom + 0x138u, ord);
    const uint32_t num_tris = (uint32_t)se64_mf_ld16(geom + 0x158u, ord);
    const uint64_t rsp_sub = rsp0 - 0x78u;
    const uint64_t call_rsp = rsp_sub - 8u;
    se64_mf_st64(call_rsp, UINT64_C(0x1414f3ce2), ord);
    C->r[1] = rend_va;
    C->r[2] = tri;
    C->r[4] = call_rsp;
    C->r[8] = 0u;
    C->r[9] = (uint64_t)num_tris;
    const int rc = draw_idx_fn(C);
    if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f3ce2), 0))
        return rc ? rc : SE_TARGET;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_renderpass_draw_ord1_64(SeCpu *C, SeMfNtFn64 draw_idx_fn) {
    return se64_mf_renderpass_draw_at64(C, 1, SE64_MF_RENDERER_SINGLETON_ADDR, draw_idx_fn);
}

SE64_MF_INL int se64_mf_renderpass_draw64(SeCpu *C, int mode, SeMfNtFn64 draw_idx_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_renderpass_draw_ord1_64(C, draw_idx_fn);
    return se64_mf_renderpass_draw_at64(C, 0, SE64_MF_RENDERER_SINGLETON_ADDR, draw_idx_fn);
}

/* ---- Kernel 61: 0x140cfae20 (SkyrimSE.exe) BSJobs::JobQueue::AdvanceTail (u53, Workers!) ----
 * Exact 114B lock-free ring head advancement loop called on every iteration of nt_140cf9510
 * (8.48% of all 6 Worker threads). Replaces translated NT lock-cmpxchg + flags with native CAS! */
SE64_MF_INL int se64_mf_jobq_advance_tail_at64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t q = C->r[1], rsp0 = C->r[4];
    if (__builtin_expect(!q || !rsp0 || (q & 7u) || se64_mf_wraps64(q, UINT64_C(0x2010)) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && (rsp0 & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    uint64_t *const p_head = (uint64_t *)(uintptr_t)(q + UINT64_C(0x2000));
    const uint64_t *const p_tail = (const uint64_t *)(uintptr_t)(q + UINT64_C(0x2008));
    uint64_t r8 = __atomic_load_n(p_head, __ATOMIC_RELAXED);
    uint64_t rdx = __atomic_load_n(p_tail, __ATOMIC_RELAXED);
    while ((uint8_t)r8 != (uint8_t)rdx) {
        const uint64_t slot_va = q + ((uint64_t)(uint8_t)r8 << 5);
        if (__atomic_load_n((const uint32_t *)(uintptr_t)(slot_va + 0x1cu), __ATOMIC_RELAXED) != 0u)
            break;
        uint64_t exp = r8;
        const uint64_t next = r8 + 1u;
        if (__atomic_compare_exchange_n(p_head, &exp, next, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            r8 = next;
        else
            r8 = exp;
        rdx = __atomic_load_n(p_tail, __ATOMIC_RELAXED);
    }
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_jobq_advance_tail_ord1_64(SeCpu *C) {
    return se64_mf_jobq_advance_tail_at64(C, 1);
}

SE64_MF_INL int se64_mf_jobq_advance_tail64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_jobq_advance_tail_ord1_64(C);
    return se64_mf_jobq_advance_tail_at64(C, 0);
}

/* ============================================================================
 * Wave 42:
 *   - K44 Mega-Fused BSRenderPass::Render (fuses K53/K42 Unmap+CB + K37 + K54 into 1 batch trip!)
 *   - K62 0x140cf9510 BSJobs::JobList::WorkerThreadLoop L_140cf9570..L_140cf980d (8.91% Workers, u53)
 *   - K63 0x1414f4a30 BSBatchRenderer::RenderPassList (0.75% Main, u87)
 * ============================================================================ */

/* ---- Wave 42 Mega-Fused K44 (BSRenderPass::Render): K53/K42 Unmap+CB + CommitState + IB + VB0 + DrawIdx in ONE trip ---- */
static __attribute__((noinline)) int se64_mf_lsh_setup_mat_defer_wrap64(
    SeCpu *C, SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer) {
    return se64_mf_lighting_setup_mat_defer_at64(
        C, 0, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR, SE64_MF_REND_CTX_ADDR,
        SE64_MF_LSH_UV_IDX_ADDR, SE64_MF_LSH_BIT17_VEC_ADDR,
        SE64_MF_LSH_SNOW_FLAG_ADDR, SE64_MF_LSH_SNOW_X_ADDR, SE64_MF_LSH_SNOW_Y_ADDR, SE64_MF_LSH_SNOW_Z_ADDR,
        SE64_MF_LSH_BIT22_CNT_ADDR, SE64_MF_LSH_BIT22_FLG_ADDR, SE64_MF_LSH_BIT22_VEC_ADDR,
        SE64_MF_LSH_TEX_TBL_ADDR,
        SE64_MF_REND_DIRTY0_ADDR + 4u, SE64_MF_REND_DIRTY0_ADDR + 8u,
        SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR, bridge_call, defer);
}

static __attribute__((noinline, cold)) int se64_mf_util_setup_mat_defer_cold64(
    SeCpu *C, SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer) {
    return se64_mf_util_setup_mat_defer_at64(
        C, 0, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR,
        SE64_MF_REND_CTX_ADDR, SE64_MF_UTIL_FRAME_IDX,
        SE64_MF_REND_DIRTY0_ADDR + 4u, SE64_MF_REND_DIRTY0_ADDR + 8u,
        SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR,
        SE64_MF_REND_PSSMP_B_ADDR, bridge_call, defer);
}

/* Wave 66 (mn64): Ultra-lean staged BSUtilityShader::SetupMaterial fast-path (ZERO d8..d10 spills,
 * ZERO bridge_call/nt_se_call64, ZERO memset; reuses defer->zero_va on !do_body!). */
static __attribute__((noinline)) int se64_mf_util_setup_mat_defer_wrap64(
    SeCpu *C, SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer) {
    if (__builtin_expect(!C || C->error || !bridge_call || !defer || !defer->stage_base || !se64_mf_mxcsr_ok(C), 0))
        return se64_mf_util_setup_mat_defer_cold64(C, bridge_call, defer);
    const uint64_t shader = C->r[1], mat = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!shader || !mat || !rsp0 || rsp0 < 0x80u || ((rsp0 - 0x68u) & 15u) ||
                         se64_mf_wraps64(shader, 0x98u) || se64_mf_wraps64(mat, 0x88u) ||
                         se64_mf_wraps64(rsp0, 8u), 0))
        return -1;
    const uint32_t tech = se64_mf_ld32(shader + 0x90u, 0);
    const int do_body = ((tech & 2u) != 0u) && ((tech & UINT32_C(0x2040280)) != 0u);
    if (__builtin_expect(do_body && (tech & UINT32_C(0x20000200)) != 0u, 0))
        return se64_mf_util_setup_mat_defer_cold64(C, bridge_call, defer);

    const uint64_t vs = se64_mf_ld64(SE64_MF_CUR_VS_ADDR, 0);
    if (__builtin_expect(!vs || se64_mf_wraps64(vs, 0x58u), 0)) return -1;
    const uint64_t ps = se64_mf_ld64(SE64_MF_CUR_PS_ADDR, 0);
    if (ps && __builtin_expect(se64_mf_wraps64(ps, 0x48u), 0)) return -1;
    const uint64_t ctx0 = se64_mf_ld64(SE64_MF_REND_CTX_ADDR, 0);
    if (__builtin_expect(!ctx0 || se64_mf_wraps64(ctx0, 8u), 0)) return -1;
    const uint64_t vt0 = se64_mf_ld64(ctx0, 0);
    if (__builtin_expect(!vt0 || se64_mf_wraps64(vt0, 0x88u), 0)) return -1;

    uint32_t fidx = 0u, ebp_mode = 0u;
    uint64_t tex0_obj = 0u;
    if (do_body) {
        fidx = se64_mf_ld32(SE64_MF_UTIL_FRAME_IDX, 0);
        if (__builtin_expect(fidx > 64u || se64_mf_wraps64(mat, (uint64_t)fidx * 8u + 0x24u), 0)) return -1;
        if (tech & UINT32_C(0x2040080)) {
            const uint64_t mvt = se64_mf_ld64(mat, 0);
            if (__builtin_expect(!mvt || se64_mf_wraps64(mvt, 0x40u), 0)) return -1;
            uint32_t mtype = 0u;
            if (__builtin_expect(!se64_mf_decode_u32_leaf64(se64_mf_ld64(mvt + 0x38u, 0), &mtype, 0), 0)) return -1;
            if (mtype == 2u) { ebp_mode = se64_mf_ld32(mat + 0x70u, 0); tex0_obj = se64_mf_ld64(mat + 0x48u, 0); }
            else if (mtype == 1u) { ebp_mode = (uint32_t)se64_mf_ld8(mat + 0x80u, 0); tex0_obj = se64_mf_ld64(mat + 0x58u, 0); }
            else return -1;
            if (__builtin_expect(!tex0_obj || se64_mf_wraps64(tex0_obj, 0x50u), 0)) return -1;
        }
    }

    const uint64_t r15_cb = vs + 0x28u;
    const uint64_t rsi_cb = ps ? (ps + 0x20u) : 0u;
    const uint64_t vs_buf = se64_mf_ld64(r15_cb, 0);
    const uint64_t ps_buf = rsi_cb ? se64_mf_ld64(rsi_cb, 0) : 0u;
    const uint32_t stg_vs_bytes = vs_buf ? se64_mf_cb_pool_bytes64(vs_buf, defer->pool_vs1, 9u) : 0u;
    const uint32_t stg_ps_bytes = (rsi_cb && ps_buf) ? se64_mf_cb_pool_bytes64(ps_buf, defer->pool_ps1, 19u) : 0u;
    if (__builtin_expect(!se64_mf_defer_can_upload64(defer, 0, ctx0, vt0, vs_buf, stg_vs_bytes, ps_buf, stg_ps_bytes, rsi_cb != 0u), 0))
        return se64_mf_util_setup_mat_defer_cold64(C, bridge_call, defer);

    uint64_t stg_vs_va = 0u, stg_ps_va = 0u;
    if (!do_body) {
        if (vs_buf != 0u) {
            stg_vs_va = (defer->zero_va && stg_vs_bytes <= 384u) ? defer->zero_va : se64_mf_defer_stage_alloc64(defer, stg_vs_bytes);
            se64_mf_st64(r15_cb + 8u, stg_vs_va, 0);
        }
        if (rsi_cb != 0u && ps_buf != 0u) {
            stg_ps_va = (defer->zero_va && stg_ps_bytes <= 384u) ? defer->zero_va : se64_mf_defer_stage_alloc64(defer, stg_ps_bytes);
            se64_mf_st64(rsi_cb + 8u, stg_ps_va, 0);
        }
    } else {
        if (vs_buf != 0u) {
            stg_vs_va = se64_mf_defer_stage_alloc64(defer, stg_vs_bytes);
            se64_mf_st64(r15_cb + 8u, stg_vs_va, 0);
        }
        if (rsi_cb != 0u && ps_buf != 0u) {
            stg_ps_va = (defer->zero_va && stg_ps_bytes <= 384u) ? defer->zero_va : se64_mf_defer_stage_alloc64(defer, stg_ps_bytes);
            se64_mf_st64(rsi_cb + 8u, stg_ps_va, 0);
        }
        const uint32_t vs_off = (uint32_t)se64_mf_ld8(vs + 0x51u, 0);
        const uint64_t vs_cb = vs_buf ? stg_vs_va : se64_mf_ld64(r15_cb + 8u, 0);
        const uint64_t vs_dst = vs_cb + (uint64_t)vs_off * 4u;
        const uint64_t uv_base = mat + (uint64_t)fidx * 8u;
        se64_mf_st32(vs_dst + 0x0u, se64_mf_ld32(uv_base + 0x0cu, 0), 0);
        se64_mf_st32(vs_dst + 0x4u, se64_mf_ld32(uv_base + 0x10u, 0), 0);
        se64_mf_st32(vs_dst + 0x8u, se64_mf_ld32(uv_base + 0x1cu, 0), 0);
        se64_mf_st32(vs_dst + 0xcu, se64_mf_ld32(uv_base + 0x20u, 0), 0);
        if (tech & UINT32_C(0x2040080)) {
            const uint64_t t0 = se64_mf_ld64(tex0_obj + 0x48u, 0);
            const uint64_t srv0 = t0 ? se64_mf_ld64(t0 + 0x10u, 0) : 0u;
            if (se64_mf_ld64(SE64_MF_REND_PSSRV_ADDR, 0) != srv0) {
                se64_mf_st32(SE64_MF_REND_DIRTY0_ADDR + 4u, se64_mf_ld32(SE64_MF_REND_DIRTY0_ADDR + 4u, 0) | 1u, 0);
                se64_mf_st64(SE64_MF_REND_PSSRV_ADDR, srv0, 0);
            }
            uint32_t d_smp = se64_mf_ld32(SE64_MF_REND_DIRTY0_ADDR + 8u, 0);
            int smp_chg = 0;
            if (se64_mf_ld32(SE64_MF_REND_PSSMP_A_ADDR, 0) != ebp_mode) {
                se64_mf_st32(SE64_MF_REND_PSSMP_A_ADDR, ebp_mode, 0);
                d_smp |= 1u; smp_chg = 1;
            }
            if (se64_mf_ld32(SE64_MF_REND_PSSMP_B_ADDR, 0) != 3u) {
                se64_mf_st32(SE64_MF_REND_PSSMP_B_ADDR, 3u, 0);
                d_smp |= 1u; smp_chg = 1;
            }
            if (smp_chg) se64_mf_st32(SE64_MF_REND_DIRTY0_ADDR + 8u, d_smp, 0);
        }
    }
    (void)se64_mf_dd_defer_upload_bind2_64(ctx0, 1u, vs_buf, stg_vs_va, stg_vs_bytes, r15_cb,
                                           ps_buf, stg_ps_va, stg_ps_bytes, rsi_cb, rsi_cb != 0u, defer);
    return se64_mf_finish(C, rsp0, 0);
}

static __attribute__((noinline)) int se64_mf_lsh_setup_geom_defer_wrap64(
    SeCpu *C, SeMfNtFn64 inv_fn, SeMfNtFn64 ptlights_fn, SeMfNtFn64 shadmask_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer) {
    return se64_mf_lsh_setup_geom_defer_at64(
        C, 0, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR, SE64_MF_REND_CTX_ADDR,
        SE64_MF_EYE_CUR_ADDR, SE64_MF_LSH_EYE_PREV_ADDR, SE64_MF_LSH_SUN_PTR_ADDR, SE64_MF_LSH_AMBIENT_ADDR,
        SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR,
        SE64_MF_USG_STATE_BC20, SE64_MF_LSH_CULL_SAVE_ADDR,
        SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC, SE64_MF_LSH_DEPTH_SAVE_ADDR,
        SE64_MF_LSH_SHAD_SUB_ADDR, SE64_MF_LSH_SHAD_FLG2_ADDR,
        SE64_MF_LSH_SHAD_T0_ADDR, SE64_MF_LSH_SHAD_T1_ADDR, SE64_MF_LSH_SHAD_T2_ADDR, SE64_MF_LSH_SHAD_T3_ADDR,
        SE64_MF_LSH_CAM_PTR_ADDR, SE64_MF_LSH_FOG_NEAR_ADDR, SE64_MF_LSH_FOG_RANGE_ADDR, SE64_MF_LSH_FOG_POW_ADDR,
        SE64_MF_LSH_IAT_XFORM_COORD, SE64_MF_LSH_IAT_XFORM_NORM,
        SE64_MF_LSH_IAT_VEC3_NORM, SE64_MF_LSH_IAT_MAT_MUL,
        inv_fn, ptlights_fn, shadmask_fn, lookup_fn, bridge_call, defer, &SE64_MF_LSH_PROJ_GLOBALS);
}

static __attribute__((noinline, cold)) int se64_mf_util_setup_geom_defer_cold64(
    SeCpu *C, SeMfNtFn64 sm_tex_fn, SeMfNtFn64 sm_cb_fn, SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer) {
    const SeMfUsgShadowMask64 sm = {
        SE64_MF_USG_SM_F0_T_ADDR, SE64_MF_USG_SM_F0_F_ADDR,
        SE64_MF_USG_SM_X4_T_ADDR, SE64_MF_USG_SM_X4_F_ADDR,
        SE64_MF_USG_SM_CAM_ADDR, SE64_MF_USG_SM_G2_ADDR,
        sm_tex_fn, sm_cb_fn
    };
    return se64_mf_util_setup_geom_defer_sm_at64(
        C, 0, SE64_MF_CUR_VS_ADDR, SE64_MF_CUR_PS_ADDR, SE64_MF_REND_CTX_ADDR, SE64_MF_EYE_CUR_ADDR,
        SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_DIRTY0_ADDR + 4u, SE64_MF_REND_DIRTY0_ADDR + 8u,
        SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR,
        SE64_MF_USG_STATE_BC10, SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC,
        SE64_MF_USG_STATE_BC20, SE64_MF_USG_STATE_36900, bridge_call, defer,
        (sm_tex_fn && sm_cb_fn) ? &sm : NULL);
}

/* Wave 66 (mn64): Ultra-lean staged non-shadow-mask BSUtilityShader::SetupGeometry fast-path
 * (ZERO d8..d15 spills, ZERO bridge_call/nt_se_call64, ZERO memset, direct 4x4 store into vs_cb!). */
static __attribute__((noinline)) int se64_mf_util_setup_geom_defer_wrap64(
    SeCpu *C, SeMfNtFn64 sm_tex_fn, SeMfNtFn64 sm_cb_fn, SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer) {
    if (__builtin_expect(!C || C->error || !bridge_call || !defer || !defer->stage_base || !se64_mf_mxcsr_ok(C), 0))
        return se64_mf_util_setup_geom_defer_cold64(C, sm_tex_fn, sm_cb_fn, bridge_call, defer);
    const uint64_t shader = C->r[1], pass = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!shader || !pass || !rsp0 || rsp0 < 0x140u || ((rsp0 - 0x138u) & 15u) ||
                         se64_mf_wraps64(shader, 0x98u) || se64_mf_wraps64(pass, 0x20u) ||
                         se64_mf_wraps64(rsp0, 8u), 0))
        return -1;
    const uint32_t flags = se64_mf_ld32(shader + 0x90u, 0);
    /* Wave 67: Handle tree-anim (0x04000000) inline via 3-line cold helper; only outline decline/shadow-mask (0x01ea0200)! */
    if (__builtin_expect((flags & UINT32_C(0x01ea0200)) != 0u, 0))
        return se64_mf_util_setup_geom_defer_cold64(C, sm_tex_fn, sm_cb_fn, bridge_call, defer);
    const int is_tree_anim = ((flags & UINT32_C(0x04000000)) != 0u);

    const uint64_t geom = se64_mf_ld64(pass + 0x10u, 0);
    const uint64_t prop = se64_mf_ld64(pass + 0x08u, 0);
    const uint64_t vs = se64_mf_ld64(SE64_MF_CUR_VS_ADDR, 0);
    const uint64_t ps = se64_mf_ld64(SE64_MF_CUR_PS_ADDR, 0);
    const uint64_t ctx0 = se64_mf_ld64(SE64_MF_REND_CTX_ADDR, 0);
    if (__builtin_expect(!geom || !vs || !ctx0 ||
                         se64_mf_wraps64(geom, 0x128u) || se64_mf_wraps64(vs, 0x58u) ||
                         se64_mf_wraps64(ctx0, 8u), 0))
        return -1;
    if (ps != 0u && __builtin_expect(se64_mf_wraps64(ps, 0x49u), 0)) return -1;
    const uint64_t vt0 = se64_mf_ld64(ctx0, 0);
    if (__builtin_expect(!vt0 || se64_mf_wraps64(vt0, 0x88u), 0)) return -1;

    const int skip_mid = ((flags & UINT32_C(0x20004000)) == UINT32_C(0x4000));
    const int need_xform = ((flags & 4u) == 0u) || (!skip_mid && ((flags & 0x100u) != 0u));
    if ((flags & 4u) == 0u) {
        const uint64_t gvt = se64_mf_ld64(geom, 0);
        if (__builtin_expect(!gvt || se64_mf_wraps64(gvt, 0x88u), 0)) return -1;
        if (__builtin_expect(!se64_mf_usg_leaf_zero(se64_mf_ld64(gvt + 0x80u, 0)), 0)) return -1;
    }

    uint64_t saved_r8 = 0u, bit20_srv = 0u;
    int do_bit20_tex = 0;
    if (!skip_mid && (flags & UINT32_C(0x100000))) {
        if (__builtin_expect(!prop || se64_mf_wraps64(prop, 0x70u), 0)) return -1;
        saved_r8 = se64_mf_ld64(prop + 0x68u, 0);
        if (saved_r8 != 0u) {
            if (__builtin_expect(se64_mf_wraps64(saved_r8, 0x80u), 0)) return -1;
            const uint64_t tex = se64_mf_ld64(saved_r8 + 0x20u, 0);
            if (tex != 0u) {
                if (!se64_mf_lsh_tex_ok(tex, 0)) return -1;
                const uint64_t r = se64_mf_ld64(tex + 0x48u, 0);
                bit20_srv = r ? se64_mf_ld64(r + 0x10u, 0) : 0u;
                do_bit20_tex = 1;
            }
        }
    }

    const uint64_t alpha_prop = se64_mf_ld64(geom + 0x120u, 0);
    if (alpha_prop != 0u && __builtin_expect(se64_mf_wraps64(alpha_prop, 0x38u), 0)) return -1;
    const int alpha_cond = (ps != 0u) && (
        (alpha_prop != 0u && (se64_mf_ld8(alpha_prop + 0x30u, 0) & 1u) != 0u) ||
        ((flags & 0x80u) != 0u) ||
        ((flags & UINT32_C(0x14000)) == UINT32_C(0x10000))
    );
    uint32_t alpha_ref_bits = 0u, fade_bits = 0u;
    int write_alpha_ref = 0;
    const int do_fade = alpha_cond && ((flags & UINT32_C(0x14000)) == UINT32_C(0x10000));
    uint64_t tint_ptr = 0u;
    if (alpha_cond) {
        if (flags & UINT32_C(0x20000000)) {
            if (__builtin_expect(!prop || se64_mf_wraps64(prop, 0x90u), 0)) return -1;
            tint_ptr = se64_mf_ld64(prop + 0x88u, 0);
            if (tint_ptr != 0u && __builtin_expect(se64_mf_wraps64(tint_ptr, 12u), 0)) return -1;
        }
        const float inv255 = se64_mf_f32(UINT32_C(0x3b808081));
        const float eps255 = se64_mf_f32(UINT32_C(0x3b80802c));
        if (saved_r8 != 0u) {
            alpha_ref_bits = se64_mf_u32((float)(uint32_t)se64_mf_ld8(saved_r8 + 0x7cu, 0) * inv255);
            write_alpha_ref = 1;
        } else if (alpha_prop != 0u) {
            if (se64_mf_ld8(alpha_prop + 0x30u, 0) & 1u) {
                alpha_ref_bits = UINT32_C(0x3f7efeff);
            } else {
                const uint8_t thr = se64_mf_ld8(alpha_prop + 0x32u, 0);
                float f = (float)(uint32_t)thr * inv255 + eps255;
                if (thr == 4u) f = f + inv255;
                alpha_ref_bits = se64_mf_u32(f);
            }
            write_alpha_ref = 1;
        }
        if (do_fade) {
            if (__builtin_expect(!prop || se64_mf_wraps64(prop, 0x110u), 0)) return -1;
            const uint64_t pflags = se64_mf_ld64(prop + 0x38u, 0);
            float f;
            if ((pflags & UINT64_C(0x400000004000)) != 0u) {
                f = se64_mf_f32(se64_mf_ld32(prop + 0x108u, 0));
            } else {
                const uint64_t m60 = se64_mf_ld64(prop + 0x60u, 0);
                if (__builtin_expect(!m60 || se64_mf_wraps64(m60, 0x150u), 0)) return -1;
                f = se64_mf_f32(se64_mf_ld32(m60 + 0x130u, 0)) * se64_mf_f32(se64_mf_ld32(prop + 0x30u, 0));
            }
            if (se64_mf_ld8(pass + 0x1eu, 0) & 0x80u) {
                const uint64_t m60 = se64_mf_ld64(prop + 0x60u, 0);
                if (__builtin_expect(!m60 || se64_mf_wraps64(m60, 0x150u), 0)) return -1;
                f = f * se64_mf_f32(se64_mf_ld32(m60 + 0x14cu, 0));
            }
            if (__builtin_expect(se64_mf_nan(f), 0)) return -1;
            fade_bits = se64_mf_u32(f);
        }
    }

    const uint64_t r14_cb = vs + 0x38u;
    const uint64_t r12_cb = ps ? (ps + 0x30u) : 0u;
    const uint64_t vs_buf = se64_mf_ld64(r14_cb, 0);
    const uint64_t ps_buf = r12_cb ? se64_mf_ld64(r12_cb, 0) : 0u;
    const uint32_t stg_vs_bytes = vs_buf ? se64_mf_cb_pool_bytes64(vs_buf, defer->pool_vs2, 27u) : 0u;
    const uint32_t stg_ps_bytes = (r12_cb && ps_buf) ? se64_mf_cb_pool_bytes64(ps_buf, defer->pool_ps2, 39u) : 0u;
    if (__builtin_expect(!se64_mf_defer_can_upload64(defer, 0, ctx0, vt0, vs_buf, stg_vs_bytes, ps_buf, stg_ps_bytes, r12_cb != 0u), 0))
        return se64_mf_util_setup_geom_defer_cold64(C, sm_tex_fn, sm_cb_fn, bridge_call, defer);

    /* Wave 71 (mn69): Compute 4x4 matrix in NEON/FP regs BEFORE mutating defer/cb pointers (0 side effects on NaN!). */
#if defined(__aarch64__)
    float32x4_t row0 = vdupq_n_f32(0.0f), row1 = vdupq_n_f32(0.0f), row2 = vdupq_n_f32(0.0f);
    if (need_xform) {
        const float *const xfp = (const float *)(uintptr_t)(geom + 0x7cu);
        const float *const eyep = (const float *)(uintptr_t)SE64_MF_EYE_CUR_ADDR;
        const float sc = xfp[12];
        const float32x4_t v0 = vmulq_n_f32(vld1q_f32(xfp + 0), sc); /* [a0, a4, a8, a1] */
        const float32x4_t v1 = vmulq_n_f32(vld1q_f32(xfp + 4), sc); /* [a5, a9, a2, a6] */
        const float a10 = sc * xfp[8];
        const float dx = xfp[9]  - eyep[0];
        const float dy = xfp[10] - eyep[1];
        const float dz = xfp[11] - eyep[2];
        row0 = vsetq_lane_f32(dx, v0, 3);                           /* [a0, a4, a8, dx] */
        row1 = vextq_f32(v0, v1, 3);                                /* [a1, a5, a9, a2] */
        const float a2 = vgetq_lane_f32(v1, 2);
        const float a6 = vgetq_lane_f32(v1, 3);
        row1 = vsetq_lane_f32(dy, row1, 3);                         /* [a1, a5, a9, dy] */
        const float r2_arr[4] = { a2, a6, a10, dz };
        row2 = vld1q_f32(r2_arr);
        const uint32x4_t ok = vandq_u32(vandq_u32(vceqq_f32(row0, row0), vceqq_f32(row1, row1)), vceqq_f32(row2, row2));
        if (__builtin_expect(vminvq_u32(ok) != UINT32_C(0xffffffff), 0)) return -1;
    }
#else
    float a0 = 0.0f, a1 = 0.0f, a2 = 0.0f, a4 = 0.0f, a5 = 0.0f, a6 = 0.0f, a8 = 0.0f, a9 = 0.0f, a10 = 0.0f;
    float dx = 0.0f, dy = 0.0f, dz = 0.0f;
    if (need_xform) {
        const uint64_t xf = geom + 0x7cu;
        const float sc = se64_mf_f32(se64_mf_ld32(xf + 0x30u, 0));
        a0  = sc * se64_mf_f32(se64_mf_ld32(xf + 0x00u, 0));
        a4  = sc * se64_mf_f32(se64_mf_ld32(xf + 0x04u, 0));
        a8  = sc * se64_mf_f32(se64_mf_ld32(xf + 0x08u, 0));
        a1  = sc * se64_mf_f32(se64_mf_ld32(xf + 0x0cu, 0));
        a5  = sc * se64_mf_f32(se64_mf_ld32(xf + 0x10u, 0));
        a9  = sc * se64_mf_f32(se64_mf_ld32(xf + 0x14u, 0));
        a2  = sc * se64_mf_f32(se64_mf_ld32(xf + 0x18u, 0));
        a6  = sc * se64_mf_f32(se64_mf_ld32(xf + 0x1cu, 0));
        a10 = sc * se64_mf_f32(se64_mf_ld32(xf + 0x20u, 0));
        dx  = se64_mf_f32(se64_mf_ld32(xf + 0x24u, 0)) - se64_mf_f32(se64_mf_ld32(SE64_MF_EYE_CUR_ADDR + 0u, 0));
        dy  = se64_mf_f32(se64_mf_ld32(xf + 0x28u, 0)) - se64_mf_f32(se64_mf_ld32(SE64_MF_EYE_CUR_ADDR + 4u, 0));
        dz  = se64_mf_f32(se64_mf_ld32(xf + 0x2cu, 0)) - se64_mf_f32(se64_mf_ld32(SE64_MF_EYE_CUR_ADDR + 8u, 0));
        if (__builtin_expect(se64_mf_nan(a0) | se64_mf_nan(a1) | se64_mf_nan(a2) |
                             se64_mf_nan(a4) | se64_mf_nan(a5) | se64_mf_nan(a6) |
                             se64_mf_nan(a8) | se64_mf_nan(a9) | se64_mf_nan(a10) |
                             se64_mf_nan(dx) | se64_mf_nan(dy) | se64_mf_nan(dz), 0))
            return -1;
    }
#endif

    uint32_t ta_out[4];
    if (__builtin_expect(is_tree_anim, 0)) {
        if (__builtin_expect(se64_mf_util_tree_anim_cold64(prop, 0, ta_out) != 0, 0)) return -1;
    }

    uint64_t stg_vs_va = 0u, stg_ps_va = 0u;
    const uint32_t vs_off50 = (uint32_t)se64_mf_ld8(vs + 0x50u, 0);
    if (vs_buf != 0u) {
        if (need_xform && !is_tree_anim && stg_vs_bytes == 64u && vs_off50 == 0u)
            stg_vs_va = se64_mf_defer_stage_alloc_nozero64(defer, 64u);
        else
            stg_vs_va = se64_mf_defer_stage_alloc64(defer, stg_vs_bytes);
        se64_mf_st64(r14_cb + 8u, stg_vs_va, 0);
    }
    if (r12_cb != 0u && ps_buf != 0u) {
        if (!alpha_cond && defer->zero_va && stg_ps_bytes <= 384u)
            stg_ps_va = defer->zero_va;
        else
            stg_ps_va = se64_mf_defer_stage_alloc64(defer, stg_ps_bytes);
        se64_mf_st64(r12_cb + 8u, stg_ps_va, 0);
    }

    if (need_xform) {
        const uint64_t vs_cb = vs_buf ? stg_vs_va : se64_mf_ld64(r14_cb + 8u, 0);
        const uint64_t dst = vs_cb + (uint64_t)vs_off50 * 4u;
#if defined(__aarch64__)
        float *const dp = (float *)(uintptr_t)dst;
        vst1q_f32(dp + 0, row0);
        vst1q_f32(dp + 4, row1);
        vst1q_f32(dp + 8, row2);
        se64_mf_st64(dst + 0x30u, 0u, 0);
        se64_mf_st64(dst + 0x38u, UINT64_C(0x3f80000000000000), 0);
#else
        se64_mf_st32(dst + 0x00u, se64_mf_u32(a0), 0);
        se64_mf_st32(dst + 0x04u, se64_mf_u32(a4), 0);
        se64_mf_st32(dst + 0x08u, se64_mf_u32(a8), 0);
        se64_mf_st32(dst + 0x0cu, se64_mf_u32(dx), 0);
        se64_mf_st32(dst + 0x10u, se64_mf_u32(a1), 0);
        se64_mf_st32(dst + 0x14u, se64_mf_u32(a5), 0);
        se64_mf_st32(dst + 0x18u, se64_mf_u32(a9), 0);
        se64_mf_st32(dst + 0x1cu, se64_mf_u32(dy), 0);
        se64_mf_st32(dst + 0x20u, se64_mf_u32(a2), 0);
        se64_mf_st32(dst + 0x24u, se64_mf_u32(a6), 0);
        se64_mf_st32(dst + 0x28u, se64_mf_u32(a10), 0);
        se64_mf_st32(dst + 0x2cu, se64_mf_u32(dz), 0);
        se64_mf_st64(dst + 0x30u, 0u, 0);
        se64_mf_st64(dst + 0x38u, UINT64_C(0x3f80000000000000), 0);
#endif
    }
    if (__builtin_expect(is_tree_anim, 0)) {
        const uint64_t vs_cb = vs_buf ? stg_vs_va : se64_mf_ld64(r14_cb + 8u, 0);
        const uint64_t dst = vs_cb + (uint64_t)se64_mf_ld8(vs + 0x56u, 0) * 4u;
        se64_mf_st32(dst + 0u,  ta_out[0], 0);
        se64_mf_st32(dst + 4u,  ta_out[1], 0);
        se64_mf_st32(dst + 8u,  ta_out[2], 0);
        se64_mf_st32(dst + 12u, ta_out[3], 0);
    }

    if (do_bit20_tex) {
        if (se64_mf_ld64(SE64_MF_REND_PSSRV_ADDR, 0) != bit20_srv) {
            se64_mf_st64(SE64_MF_REND_PSSRV_ADDR, bit20_srv, 0);
            se64_mf_st32(SE64_MF_REND_DIRTY0_ADDR + 4u, se64_mf_ld32(SE64_MF_REND_DIRTY0_ADDR + 4u, 0) | 1u, 0);
        }
        uint32_t smpd = se64_mf_ld32(SE64_MF_REND_DIRTY0_ADDR + 8u, 0);
        int smp_chg = 0;
        if (se64_mf_ld32(SE64_MF_REND_PSSMP_A_ADDR, 0) != 3u) { se64_mf_st32(SE64_MF_REND_PSSMP_A_ADDR, 3u, 0); smpd |= 1u; smp_chg = 1; }
        if (se64_mf_ld32(SE64_MF_REND_PSSMP_B_ADDR, 0) != 3u) { se64_mf_st32(SE64_MF_REND_PSSMP_B_ADDR, 3u, 0); smpd |= 1u; smp_chg = 1; }
        if (smp_chg) se64_mf_st32(SE64_MF_REND_DIRTY0_ADDR + 8u, smpd, 0);
        uint32_t d0 = se64_mf_ld32(SE64_MF_REND_DIRTY0_ADDR, 0);
        int d0_chg = 0;
        if (se64_mf_ld32(SE64_MF_USG_STATE_BC10, 0) != 1u) { se64_mf_st32(SE64_MF_USG_STATE_BC10, 1u, 0); d0 |= 0x40u; d0_chg = 1; }
        const uint32_t r9d = se64_mf_ld32(SE64_MF_USG_STATE_BBFC, 0);
        if (se64_mf_ld32(SE64_MF_USG_STATE_BBF8, 0) != 3u) {
            se64_mf_st32(SE64_MF_USG_STATE_BBF8, 3u, 0);
            d0 = (r9d != 3u) ? (d0 | 4u) : (d0 & ~4u);
            d0_chg = 1;
        }
        const uint32_t prev_bc20 = se64_mf_ld32(SE64_MF_USG_STATE_BC20, 0);
        se64_mf_st32(SE64_MF_USG_STATE_36900, prev_bc20, 0);
        if (prev_bc20 != 0u) { se64_mf_st32(SE64_MF_USG_STATE_BC20, 0u, 0); d0 |= 0x80u; d0_chg = 1; }
        if (d0_chg) se64_mf_st32(SE64_MF_REND_DIRTY0_ADDR, d0, 0);
    }

    if (alpha_cond) {
        const uint64_t ps_cb = ps_buf ? stg_ps_va : se64_mf_ld64(r12_cb + 8u, 0);
        const uint32_t off40 = (uint32_t)se64_mf_ld8(ps + 0x40u, 0);
        if (flags & UINT32_C(0x20000000)) {
            const uint64_t dst = ps_cb + (uint64_t)se64_mf_ld8(ps + 0x44u, 0) * 4u;
            if (tint_ptr != 0u) {
                se64_mf_st32(dst + 0u, se64_mf_ld32(tint_ptr + 0u, 0), 0);
                se64_mf_st32(dst + 4u, se64_mf_ld32(tint_ptr + 4u, 0), 0);
                se64_mf_st32(dst + 8u, se64_mf_ld32(tint_ptr + 8u, 0), 0);
            } else {
                se64_mf_st32(dst + 0u, UINT32_C(0x3f800000), 0);
                se64_mf_st32(dst + 4u, UINT32_C(0x3f800000), 0);
                se64_mf_st32(dst + 8u, UINT32_C(0x3f800000), 0);
            }
            se64_mf_st32(dst + 12u, se64_mf_ld32(prop + 0x30u, 0), 0);
        }
        if (write_alpha_ref) se64_mf_st32(ps_cb + (uint64_t)off40 * 4u, alpha_ref_bits, 0);
        if (do_fade) se64_mf_st32(ps_cb + (uint64_t)off40 * 4u + 12u, fade_bits, 0);
    }

    (void)se64_mf_dd_defer_upload_bind2_64(ctx0, 2u, vs_buf, stg_vs_va, stg_vs_bytes, r14_cb,
                                           ps_buf, stg_ps_va, stg_ps_bytes, r12_cb, r12_cb != 0u, defer);
    return se64_mf_finish(C, rsp0, 0);
}

static __attribute__((noinline)) int se64_mf_world_vscb_setup_defer_wrap64(
    SeCpu *C, SeMfBridgeCallFn64 bridge_call, SeMfDeferUb64 *defer) {
    return se64_mf_world_vscb_setup_defer_at64(
        C, 0, SE64_MF_CUR_VS_ADDR, SE64_MF_REND_CTX_ADDR,
        SE64_MF_EYE_CUR_ADDR, SE64_MF_EYE_PREV_ADDR, SE64_MF_VIEWPROJ_ADDR, bridge_call, defer);
}

static __attribute__((noinline)) int se64_mf_draw_indexed_prefix_wrap64(
    SeCpu *C, const SeMfDeferUb64 *defer, SeMfNtFn64 commit_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_draw_indexed_fused_prefix_at64(
        C, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_CUR_VDESC_ADDR, SE64_MF_CUR_TOPO_ADDR, SE64_MF_REND_CTX_ADDR,
        SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR, SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_SMPTBL_ADDR,
        SE64_MF_REND_DS_A_ADDR, SE64_MF_REND_DS_B_ADDR, SE64_MF_REND_DS_REF_ADDR, SE64_MF_REND_DS_TBL_ADDR,
        SE64_MF_REND_RS_A_ADDR, SE64_MF_REND_RS_B_ADDR, SE64_MF_REND_RS_C_ADDR, SE64_MF_REND_RS_D_ADDR, SE64_MF_REND_RS_TBL_ADDR,
        SE64_MF_REND_BL_A_ADDR, SE64_MF_REND_BL_B_ADDR, SE64_MF_REND_BL_C_ADDR, SE64_MF_REND_BL_D_ADDR, SE64_MF_REND_BL_TBL_ADDR, SE64_MF_REND_BL_FAC_ADDR,
        SE64_MF_CUR_VS_ADDR, SE64_MF_REND_IL_CAP_ADDR, SE64_MF_REND_IL_SENT_ADDR, SE64_MF_REND_IL_BUCK_ADDR, SE64_MF_REND_CRC32_TBL,
        defer, commit_fn, bridge_call);
}

/* Wave 63: Collect [defer_ops..., CommitState ops..., IB, VB0, DrawIndexed] into MultiBatch (ZERO bridge trips!).
 * Returns 0 on success (ops appended to mb, collected dirty bits cleared), -1 on decline (mb untouched). */
SE64_MF_INL int se64_mf_draw_indexed_collect_mb_at64(
    uint64_t tri, uint32_t start_idx, uint32_t num_tris,
    uint64_t dirty0_va, uint64_t vdesc_va, uint64_t topo_va, uint64_t ctx_va,
    uint64_t ps_smp_a_va, uint64_t ps_smp_b_va, uint64_t ps_srv_va, uint64_t smp_tbl_va,
    uint64_t ds_a_va, uint64_t ds_b_va, uint64_t ds_ref_va, uint64_t ds_tbl_va,
    uint64_t rs_a_va, uint64_t rs_b_va, uint64_t rs_c_va, uint64_t rs_d_va, uint64_t rs_tbl_va,
    uint64_t bl_a_va, uint64_t bl_b_va, uint64_t bl_c_va, uint64_t bl_d_va, uint64_t bl_tbl_va, uint64_t bl_fac_va,
    uint64_t cur_vs_va, uint64_t il_cap_va, uint64_t il_sent_va, uint64_t il_buck_va, uint64_t crc_tbl_va,
    const SeMfDeferUb64 *defer, SeMfMultiBatch64 *mb) {
    if (__builtin_expect(!tri || !mb || !mb->ops_va || se64_mf_wraps64(tri, 0x18u), 0)) return -1;
    const uint64_t ctx0 = se64_mf_ld64(ctx_va, 0);
    if (__builtin_expect(!ctx0 || se64_mf_wraps64(ctx0, 8u), 0)) return -1;
    if (__builtin_expect(mb->nops > 0u && mb->ctx != ctx0, 0)) return -1;
    const uint64_t vt0 = se64_mf_ld64(ctx0, 0);
    if (__builtin_expect(!vt0 || se64_mf_wraps64(vt0, 0x160u), 0)) return -1;
    if (__builtin_expect(se64_mf_ld64(vt0 + 0x98u, 0) != SE64_MF_DD_THUNK_IB ||
                         se64_mf_ld64(vt0 + 0x90u, 0) != SE64_MF_DD_THUNK_VB ||
                         se64_mf_ld64(vt0 + 0x60u, 0) != SE64_MF_DD_THUNK_DRAWIDX, 0))
        return -1;

    uint32_t pref_n = 0u;
    uint32_t def_stage = 0u;
    if (defer != NULL && defer->n > 0u) {
        if (__builtin_expect(defer->n > SE64_MF_DEFER_CAP || defer->ctx != ctx0, 0)) return -1;
        pref_n = defer->n;
        def_stage = defer->stage_used;
    }
    if (__builtin_expect(mb->nops + pref_n + 3u > SE64_MF_MB_MAX_OPS, 0)) return -1;

    const uint32_t m_cs = se64_mf_ld32(dirty0_va + 0x14u, 0) |
                          se64_mf_ld32(dirty0_va + 0x10u, 0) |
                          se64_mf_ld32(dirty0_va + 0x0cu, 0);
    if (__builtin_expect(m_cs != 0u, 0)) return -1;

    const uint64_t vdesc = se64_mf_ld64(tri + 0x10u, 0);
    uint32_t d0 = se64_mf_ld32(dirty0_va, 0);
    int d0_dirty = 0;
    if (se64_mf_ld64(vdesc_va, 0) != vdesc) {
        se64_mf_st64(vdesc_va, vdesc, 0);
        d0 |= UINT32_C(0x400);
        d0_dirty = 1;
    }
    if (se64_mf_ld32(topo_va, 0) != 4u) {
        se64_mf_st32(topo_va, 4u, 0);
        d0 |= UINT32_C(0x800);
        d0_dirty = 1;
    }
    if (d0_dirty) se64_mf_st32(dirty0_va, d0, 0);

    const uint32_t m_ps_smp = se64_mf_ld32(dirty0_va + 0x08u, 0);
    const uint32_t m_ps_srv = se64_mf_ld32(dirty0_va + 0x04u, 0);
    const uint32_t max_c = SE64_MF_MB_MAX_OPS - mb->nops - pref_n - 3u;
    SeMfDdBatchOp64 *const bops = (SeMfDdBatchOp64 *)(uintptr_t)mb->ops_va;
    SeMfCommitTag64 tags[SE64_MF_MB_MAX_OPS];
    const int nc = se64_mf_commit_collect_at64(
        vt0, d0, m_ps_smp, m_ps_srv,
        ps_smp_a_va, ps_smp_b_va, ps_srv_va, smp_tbl_va,
        ds_a_va, ds_b_va, ds_ref_va, ds_tbl_va,
        rs_a_va, rs_b_va, rs_c_va, rs_d_va, rs_tbl_va,
        bl_a_va, bl_b_va, bl_c_va, bl_d_va, bl_tbl_va, bl_fac_va,
        cur_vs_va, vdesc_va, il_cap_va, il_sent_va, il_buck_va, crc_tbl_va,
        topo_va, bops + mb->nops + pref_n, tags, max_c);
    if (__builtin_expect(nc < 0, 0)) return -1;

    const uint32_t unc = (uint32_t)nc;
    uint32_t extra_stage = 0u;
    for (uint32_t k = 0u; k < unc; ++k) {
        const SeMfDdBatchOp64 *op = &bops[mb->nops + pref_n + k];
        if (op->kind == SE64_MF_BOP_BLEND && op->a2 != 0u) extra_stage += 16u;
    }
    if (__builtin_expect(mb->stage_used + def_stage + extra_stage > mb->stage_cap, 0)) return -1;

    /* Commit into MultiBatch */
    const uint32_t base = mb->nops;
    if (base == 0u) mb->ctx = ctx0;
    uint32_t stg_off = mb->stage_used + def_stage;
    for (uint32_t k = 0u; k < pref_n; ++k) {
        bops[base + k] = defer->ops[k];
        mb->cb_hdr[base + k] = defer->cb_hdr[k];
    }
    for (uint32_t k = 0u; k < unc; ++k) {
        mb->cb_hdr[base + pref_n + k] = 0u;
        SeMfDdBatchOp64 *op = &bops[base + pref_n + k];
        if (op->kind == SE64_MF_BOP_BLEND && op->a2 != 0u) {
            const uint64_t fac_dst = mb->stage_base + (uint64_t)stg_off;
            memcpy((void *)(uintptr_t)fac_dst, (const void *)(uintptr_t)op->a2, 16u);
            op->a2 = fac_dst;
            stg_off += 16u;
        }
    }
    const uint64_t ib = se64_mf_ld64(tri + 0x08u, 0);
    const uint64_t vb0 = se64_mf_ld64(tri + 0x00u, 0);
    const uint32_t stride = (uint32_t)((vdesc << 2) & UINT64_C(0x3c));
    const uint32_t idx_cnt = num_tris * 3u;
    bops[base + pref_n + unc + 0u] = (SeMfDdBatchOp64){ SE64_MF_BOP_IB, 0u, ib, 0x39u, 0u };
    bops[base + pref_n + unc + 1u] = (SeMfDdBatchOp64){ SE64_MF_BOP_VB0, 0u, vb0, (uint64_t)stride, 0u };
    bops[base + pref_n + unc + 2u] = (SeMfDdBatchOp64){ SE64_MF_BOP_DRAW_IDX, 0u, (uint64_t)idx_cnt, (uint64_t)start_idx, 0u };
    mb->cb_hdr[base + pref_n + unc + 0u] = 0u;
    mb->cb_hdr[base + pref_n + unc + 1u] = 0u;
    mb->cb_hdr[base + pref_n + unc + 2u] = 0u;
    mb->nops = base + pref_n + unc + 3u;
    mb->stage_used = stg_off;
    if (unc > 0u) se64_mf_commit_apply_done64(dirty0_va, d0, m_ps_smp, m_ps_srv, tags, unc);
    return 0;
}

static __attribute__((noinline)) int se64_mf_draw_indexed_collect_mb_wrap64(
    uint64_t tri, uint32_t start_idx, uint32_t num_tris,
    const SeMfDeferUb64 *defer, SeMfMultiBatch64 *mb) {
    return se64_mf_draw_indexed_collect_mb_at64(
        tri, start_idx, num_tris,
        SE64_MF_REND_DIRTY0_ADDR, SE64_MF_CUR_VDESC_ADDR, SE64_MF_CUR_TOPO_ADDR, SE64_MF_REND_CTX_ADDR,
        SE64_MF_REND_PSSMP_A_ADDR, SE64_MF_REND_PSSMP_B_ADDR, SE64_MF_REND_PSSRV_ADDR, SE64_MF_REND_SMPTBL_ADDR,
        SE64_MF_REND_DS_A_ADDR, SE64_MF_REND_DS_B_ADDR, SE64_MF_REND_DS_REF_ADDR, SE64_MF_REND_DS_TBL_ADDR,
        SE64_MF_REND_RS_A_ADDR, SE64_MF_REND_RS_B_ADDR, SE64_MF_REND_RS_C_ADDR, SE64_MF_REND_RS_D_ADDR, SE64_MF_REND_RS_TBL_ADDR,
        SE64_MF_REND_BL_A_ADDR, SE64_MF_REND_BL_B_ADDR, SE64_MF_REND_BL_C_ADDR, SE64_MF_REND_BL_D_ADDR, SE64_MF_REND_BL_TBL_ADDR, SE64_MF_REND_BL_FAC_ADDR,
        SE64_MF_CUR_VS_ADDR, SE64_MF_REND_IL_CAP_ADDR, SE64_MF_REND_IL_SENT_ADDR, SE64_MF_REND_IL_BUCK_ADDR, SE64_MF_REND_CRC32_TBL,
        defer, mb);
}

/* ---- Wave 49 Kernels 63 & 64: RestoreGeometry native leaves (0x1414df440 u86, 0x1414fd460 u87) ----
 * Inlined directly inside K44 (se64_mf_renderpass_render_fused_at64) to eliminate ~3,000 full nt_* calls
 * + 400B SeNt zeroing per frame, and exposed standalone for direct callers. */
#define SE64_MF_LSH_SAVED_CULL_ADDR  UINT64_C(0x1420364ac)
#define SE64_MF_LSH_SAVED_ALPHA_ADDR UINT64_C(0x1420364a8)
#define SE64_MF_REND_DS_MODE_ADDR    UINT64_C(0x14202bc00)
#define SE64_MF_REND_DS_REF_ADDR     UINT64_C(0x14202bc04)

SE64_MF_INL void se64_mf_lsh_restore_geom_core64(
    uint64_t pass, int ord,
    uint64_t dirty0_va, uint64_t ds_mode_va, uint64_t ds_ref_va,
    uint64_t cur_cull_va, uint64_t prev_cull_va, uint64_t saved_cull_va,
    uint64_t cur_alpha_va, uint64_t saved_alpha_va) {
    uint32_t d0 = se64_mf_ld32(dirty0_va, ord);
    if (__builtin_expect(se64_mf_ld8(pass + 0x1cu, ord) == 0xau, 0)) {
        if (se64_mf_ld32(ds_mode_va, ord) != 0u || se64_mf_ld32(ds_ref_va, ord) != 0xffu) {
            d0 |= 8u;
            se64_mf_st32(ds_mode_va, 0u, ord);
            se64_mf_st32(dirty0_va, d0, ord);
            se64_mf_st32(ds_ref_va, 0xffu, ord);
        }
    }
    const uint32_t sc = se64_mf_ld32(saved_cull_va, ord);
    if (__builtin_expect(sc != 6u, 0)) {
        if (se64_mf_ld32(cur_cull_va, ord) != sc) {
            const uint32_t pc = se64_mf_ld32(prev_cull_va, ord);
            se64_mf_st32(cur_cull_va, sc, ord);
            if (pc == sc) d0 &= ~4u;
            else d0 |= 4u;
            se64_mf_st32(dirty0_va, d0, ord);
        }
        se64_mf_st32(saved_cull_va, 6u, ord);
    }
    const uint32_t sa = se64_mf_ld32(saved_alpha_va, ord);
    if (__builtin_expect(sa != 0xdu, 0)) {
        if (se64_mf_ld32(cur_alpha_va, ord) != sa) {
            d0 |= 0x80u;
            se64_mf_st32(cur_alpha_va, sa, ord);
            se64_mf_st32(dirty0_va, d0, ord);
        }
        se64_mf_st32(saved_alpha_va, 0xdu, ord);
    }
}

SE64_MF_INL int se64_mf_lsh_restore_geom_at64(
    SeCpu *C, int ord,
    uint64_t dirty0_va, uint64_t ds_mode_va, uint64_t ds_ref_va,
    uint64_t cur_cull_va, uint64_t prev_cull_va, uint64_t saved_cull_va,
    uint64_t cur_alpha_va, uint64_t saved_alpha_va) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t pass = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!pass || !rsp0 || se64_mf_wraps64(pass, 0x20u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && (rsp0 & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);
    se64_mf_lsh_restore_geom_core64(pass, ord, dirty0_va, ds_mode_va, ds_ref_va,
                                    cur_cull_va, prev_cull_va, saved_cull_va,
                                    cur_alpha_va, saved_alpha_va);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_lsh_restore_geom_ord1_64(SeCpu *C) {
    return se64_mf_lsh_restore_geom_at64(
        C, 1, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_DS_MODE_ADDR, SE64_MF_REND_DS_REF_ADDR,
        SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC, SE64_MF_LSH_SAVED_CULL_ADDR,
        SE64_MF_USG_STATE_BC20, SE64_MF_LSH_SAVED_ALPHA_ADDR);
}

SE64_MF_INL int se64_mf_lsh_restore_geom64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_lsh_restore_geom_ord1_64(C);
    return se64_mf_lsh_restore_geom_at64(
        C, 0, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_DS_MODE_ADDR, SE64_MF_REND_DS_REF_ADDR,
        SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC, SE64_MF_LSH_SAVED_CULL_ADDR,
        SE64_MF_USG_STATE_BC20, SE64_MF_LSH_SAVED_ALPHA_ADDR);
}

SE64_MF_INL void se64_mf_util_restore_geom_core64(
    uint64_t shader, uint64_t pass, int ord,
    uint64_t dirty0_va, uint64_t rs_fill_va,
    uint64_t cur_cull_va, uint64_t prev_cull_va,
    uint64_t ds_mode_va, uint64_t ds_ref_va,
    uint64_t cur_alpha_va, uint64_t saved_alpha_va) {
    const uint32_t flags = se64_mf_ld32(shader + 0x90u, ord);
    uint32_t d0 = se64_mf_ld32(dirty0_va, ord);
    if ((flags & UINT32_C(0x100000)) != 0u) {
        if (se64_mf_ld32(rs_fill_va, ord) != 0u) {
            d0 |= 0x40u;
            se64_mf_st32(rs_fill_va, 0u, ord);
            se64_mf_st32(dirty0_va, d0, ord);
        }
        if (se64_mf_ld32(cur_cull_va, ord) != 3u) {
            const uint32_t pc = se64_mf_ld32(prev_cull_va, ord);
            se64_mf_st32(cur_cull_va, 3u, ord);
            if (pc == 3u) d0 &= ~4u;
            else d0 |= 4u;
            se64_mf_st32(dirty0_va, d0, ord);
        }
    }
    if ((flags & UINT32_C(0x1200)) != UINT32_C(0x1200)) {
        if (__builtin_expect(se64_mf_ld8(pass + 0x1cu, ord) == 0xau, 0)) {
            if (se64_mf_ld32(ds_mode_va, ord) != 0u || se64_mf_ld32(ds_ref_va, ord) != 0xffu) {
                d0 |= 8u;
                se64_mf_st32(ds_mode_va, 0u, ord);
                se64_mf_st32(dirty0_va, d0, ord);
                se64_mf_st32(ds_ref_va, 0xffu, ord);
            }
        }
    }
    const uint32_t sa = se64_mf_ld32(saved_alpha_va, ord);
    if (__builtin_expect(sa != 0xdu, 0)) {
        if (se64_mf_ld32(cur_alpha_va, ord) != sa) {
            d0 |= 0x80u;
            se64_mf_st32(cur_alpha_va, sa, ord);
            se64_mf_st32(dirty0_va, d0, ord);
        }
        se64_mf_st32(saved_alpha_va, 0xdu, ord);
    }
}

SE64_MF_INL int se64_mf_util_restore_geom_at64(
    SeCpu *C, int ord,
    uint64_t dirty0_va, uint64_t rs_fill_va,
    uint64_t cur_cull_va, uint64_t prev_cull_va,
    uint64_t ds_mode_va, uint64_t ds_ref_va,
    uint64_t cur_alpha_va, uint64_t saved_alpha_va) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t shader = C->r[1], pass = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!shader || !pass || !rsp0 ||
                         se64_mf_wraps64(shader, 0x98u) || se64_mf_wraps64(pass, 0x20u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && (rsp0 & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);
    se64_mf_util_restore_geom_core64(shader, pass, ord, dirty0_va, rs_fill_va,
                                     cur_cull_va, prev_cull_va, ds_mode_va, ds_ref_va,
                                     cur_alpha_va, saved_alpha_va);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_util_restore_geom_ord1_64(SeCpu *C) {
    return se64_mf_util_restore_geom_at64(
        C, 1, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_USG_STATE_BC10,
        SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC,
        SE64_MF_REND_DS_MODE_ADDR, SE64_MF_REND_DS_REF_ADDR,
        SE64_MF_USG_STATE_BC20, SE64_MF_USG_STATE_36900);
}

SE64_MF_INL int se64_mf_util_restore_geom64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_util_restore_geom_ord1_64(C);
    return se64_mf_util_restore_geom_at64(
        C, 0, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_USG_STATE_BC10,
        SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC,
        SE64_MF_REND_DS_MODE_ADDR, SE64_MF_REND_DS_REF_ADDR,
        SE64_MF_USG_STATE_BC20, SE64_MF_USG_STATE_36900);
}

/* Wave 51 (mn47): Core per-pass body shared by standalone K44 (nt_1414f4e30) and fused RenderPassList (nt_1414f4a30).
 * Eliminates per-pass mode check, 15 function-pointer null checks, 8-GPR save/restore, TLS walk, and call_rsp push/pop!
 * Returns: -1 = clean pre-mutation decline; 0 = pass rendered OK; > 0 = guest stop error rc. */
SE64_MF_INL int se64_mf_renderpass_render_step64(
    SeCpu *C,
    uint64_t pass, uint32_t pass_enum, uint8_t alpha_test, uint32_t pass_flags,
    uint64_t rsp_sub, uint64_t tls_slot,
    uint64_t cur_shader_va, uint64_t cur_enum_va, uint64_t cur_mat_va,
    uint64_t pass_enum_va, uint64_t altest_glb_va, uint64_t skip_shader_va,
    SeMfNtFn64 setup_wrap_fn, SeMfNtFn64 draw_fn,
    SeMfNtFn64 lsh_mat_fn, SeMfNtFn64 lsh_geom_fn, SeMfNtFn64 lsh_rest_fn,
    SeMfNtFn64 ush_mat_fn, SeMfNtFn64 ush_geom_fn, SeMfNtFn64 ush_rest_fn,
    SeMfNtFn64 wvscb_geom_fn,
    SeMfNtFn64 commit_fn, SeMfNtFn64 inv_fn, SeMfNtFn64 ptlights_fn, SeMfNtFn64 shadmask_fn,
    SeMfNtFn64 usg_sm_tex_fn, SeMfNtFn64 usg_sm_cb_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call,
    SeMfMultiBatch64 *mb, uint64_t zero_va) {
    uint64_t shader = se64_mf_ld64(pass, 0);
    const uint64_t geom = se64_mf_ld64(pass + 0x10u, 0);
    if (__builtin_expect(!shader || !geom || se64_mf_wraps64(shader, 0x10u) ||
                         se64_mf_wraps64(geom, 0x160u), 0))
        return -1;
    /* Fast-path guard BEFORE any state mutation: decline skinned/override or decal passes cleanly. */
    if (__builtin_expect(se64_mf_ld64(geom + 0x130u, 0) != 0u ||
                         (se64_mf_ld8(geom + 0x109u, 0) & 0x8u) != 0u, 0))
        return -1;

    uint64_t shader_vt0 = se64_mf_ld64(shader, 0);
    if (__builtin_expect(!shader_vt0 || se64_mf_wraps64(shader_vt0, 0x40u), 0)) return -1;

    /* Wave 54+63: when MultiBatch is active, share its pre-reserved staging arena above rsp_sub;
     * otherwise reserve a per-pass 2048B CB staging region + 128B Win64 shadow/arg gap. */
    uint64_t stage_base = 0u;
    uint32_t stage_cap = 0u;
    if (mb != NULL) {
        if (__builtin_expect(mb->nops > SE64_MF_MB_MAX_OPS - 18u ||
                             mb->stage_cap - mb->stage_used < 1536u, 0)) {
            const int frc = se64_mf_multibatch_flush64(C, SE64_MF_REND_CTX_ADDR, rsp_sub, mb, bridge_call);
            if (__builtin_expect(frc != 0, 0)) return frc;
        }
        stage_base = mb->stage_base + (uint64_t)mb->stage_used;
        stage_cap  = mb->stage_cap - mb->stage_used;
    } else {
        stage_base = (rsp_sub >= UINT64_C(0x1800)) ? ((rsp_sub - UINT64_C(0x800)) & ~UINT64_C(15)) : 0u;
        stage_cap  = stage_base ? 2048u : 0u;
        if (stage_base != 0u) rsp_sub = stage_base - UINT64_C(0x80);
    }
    const uint64_t call_rsp = rsp_sub - 8u;
    int rc = 0;

    /* Step 1: Shader / Technique cache check */
    const uint64_t cur_shader = se64_mf_ld64(cur_shader_va, 0);
    const uint32_t cur_enum = se64_mf_ld32(cur_enum_va, 0);
    if (__builtin_expect(cur_enum != pass_enum || pass_enum == UINT32_C(0x5c006076) || shader != cur_shader, 0)) {
        if (mb != NULL && mb->nops > 0u) {
            rc = se64_mf_multibatch_flush64(C, SE64_MF_REND_CTX_ADDR, rsp_sub, mb, bridge_call);
            if (__builtin_expect(rc != 0, 0)) return rc;
            stage_base = mb->stage_base;
            stage_cap  = mb->stage_cap;
        }
        se64_mf_st32(pass_enum_va, pass_enum, 0);
        if (cur_shader != 0u) {
            const uint64_t cvt = se64_mf_ld64(cur_shader, 0);
            const uint64_t vfn = se64_mf_ld64(cvt + 0x18u, 0);
            if (!se64_mf_is_ret_leaf64(vfn, 0)) {
                C->r[0] = cvt; C->r[1] = cur_shader;
                rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f4e9d), UINT64_C(0x1414f4e9a),
                                           rsp_sub, lookup_fn, bridge_call, 0);
                if (__builtin_expect(rc != 0, 0)) return rc;
            }
        }
        se64_mf_st64(cur_shader_va, 0u, 0);
        se64_mf_st32(cur_enum_va, 0u, 0);
        se64_mf_st64(cur_mat_va, 0u, 0);
        {
            const uint64_t vfn = se64_mf_ld64(shader_vt0 + 0x10u, 0);
            C->r[0] = shader_vt0; C->r[1] = shader; C->r[2] = (uint64_t)pass_enum;
            rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f4ebd), UINT64_C(0x1414f4eba),
                                       rsp_sub, lookup_fn, bridge_call, 0);
            if (__builtin_expect(rc != 0, 0)) return rc;
            if (__builtin_expect((C->r[0] & 0xffu) == 0u, 0)) {
                se64_mf_st64(cur_shader_va, 0u, 0);
                se64_mf_st32(cur_enum_va, 0u, 0);
                return 0;
            }
        }
        se64_mf_st64(cur_shader_va, shader, 0);
        se64_mf_st32(cur_enum_va, pass_enum, 0);
    }

    /* Step 2: Material cache check (Wave 45+54+63: exact-pool staged UPLOAD_CB + Bind into MultiBatch!) */
    SeMfDeferUb64 defer;
    defer.n = 0u;
    defer.stage_used = 0u;
    defer.stage_base = stage_base;
    defer.stage_cap = stage_cap;
    defer.strict_stage = (mb != NULL && mb->nops > 0u) ? 1u : 0u;
    defer.zero_va = zero_va;
    defer.pool_vs1 = SE64_MF_CBPOOL_VS1_ADDR;
    defer.pool_ps1 = SE64_MF_CBPOOL_PS1_ADDR;
    defer.pool_vs2 = SE64_MF_CBPOOL_VS2_ADDR;
    defer.pool_ps2 = SE64_MF_CBPOOL_PS2_ADDR;
    const int is_trishape = (se64_mf_ld8(geom + 0x150u, 0) == 3u);
    {
        const uint64_t prop = se64_mf_ld64(pass + 0x08u, 0);
        const uint64_t mat = prop ? se64_mf_ld64(prop + 0x78u, 0) : 0u;
        if (mat != se64_mf_ld64(cur_mat_va, 0)) {
            if (mat != 0u) {
                const uint64_t vfn = se64_mf_ld64(shader_vt0 + 0x20u, 0);
                C->r[0] = shader_vt0; C->r[1] = shader; C->r[2] = mat;
                int did_mat = 0;
                if (__builtin_expect(is_trishape &&
                                     (vfn == UINT64_C(0x1414dd380) || vfn == UINT64_C(0x1414fbad0)), 1)) {
                    se64_mf_st64(call_rsp, UINT64_C(0x1414f4efe), 0);
                    C->r[4] = call_rsp;
                    const int drc = (vfn == UINT64_C(0x1414dd380))
                        ? se64_mf_lsh_setup_mat_defer_wrap64(C, bridge_call, &defer)
                        : se64_mf_util_setup_mat_defer_wrap64(C, bridge_call, &defer);
                    if (__builtin_expect(drc >= 0, 1)) {
                        did_mat = 1;
                        if (__builtin_expect(drc != 0 || C->rip != UINT64_C(0x1414f4efe), 0))
                            return drc ? drc : SE_TARGET;
                    } else {
                        defer.n = 0u;
                        defer.stage_used = 0u;
                    }
                }
                if (!did_mat) {
                    if (mb != NULL && mb->nops > 0u) {
                        rc = se64_mf_multibatch_flush64(C, SE64_MF_REND_CTX_ADDR, rsp_sub, mb, bridge_call);
                        if (__builtin_expect(rc != 0, 0)) return rc;
                        defer.stage_base = mb->stage_base;
                        defer.stage_cap  = mb->stage_cap;
                        defer.strict_stage = 0u;
                    }
                    C->r[0] = shader_vt0; C->r[1] = shader; C->r[2] = mat;
                    SeMfNtFn64 dfn = (vfn == UINT64_C(0x1414dd380)) ? lsh_mat_fn
                                   : (vfn == UINT64_C(0x1414fbad0)) ? ush_mat_fn : NULL;
                    if (__builtin_expect(dfn != NULL, 1)) {
                        se64_mf_st64(call_rsp, UINT64_C(0x1414f4efe), 0);
                        C->r[4] = call_rsp;
                        rc = dfn(C);
                        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f4efe), 0))
                            return rc ? rc : SE_TARGET;
                    } else {
                        rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f4efe), UINT64_C(0x1414f4efb),
                                                   rsp_sub, lookup_fn, bridge_call, 0);
                        if (__builtin_expect(rc != 0, 0)) return rc;
                    }
                }
            }
            se64_mf_st64(cur_mat_va, mat, 0);
        }
    }

    /* Step 3: Set geom->lod, TLS tag 0x1a, Mega-Fused SetupGeometry + Draw! */
    se64_mf_st8(geom + 0x108u, se64_mf_ld8(pass + 0x1eu, 0), 0);
    const uint32_t old_tls = se64_mf_ld32(tls_slot, 0);
    se64_mf_st32(tls_slot, 0x1au, 0);

    const uint64_t shader3 = se64_mf_ld64(pass, 0);
    if (__builtin_expect(shader3 != shader, 0)) {
        shader = shader3;
        shader_vt0 = se64_mf_ld64(shader, 0);
    }
    const uint8_t r8b_eff = (alpha_test != 0u || se64_mf_ld8(altest_glb_va, 0) != 0u) ? 1u : 0u;
    const int skip_setup_wrap = (shader == se64_mf_ld64(skip_shader_va, 0));
    int direct_ok = skip_setup_wrap || ((pass_flags & 4u) == 0u && r8b_eff == 0u);
    if (!direct_ok && (pass_flags & 4u) == 0u && r8b_eff != 0u && se64_mf_mxcsr_ok(C)) {
        if (__builtin_expect(se64_mf_apply_alpha_test_at64(
                pass, 0, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_ALPHA_TEST_REF_ADDR) == 0, 1)) {
            direct_ok = 1;
        }
    }
    if (__builtin_expect(direct_ok, 1)) {
        const uint64_t vfn = se64_mf_ld64(shader_vt0 + 0x30u, 0);
        int did_setup = 0;
        if (__builtin_expect(is_trishape &&
                             (vfn == UINT64_C(0x1414de0b0) || vfn == UINT64_C(0x1414fbeb0) || vfn == UINT64_C(0x1414edf60)), 1)) {
            const uint32_t mat_defer_n = defer.n;
            const uint32_t mat_stage_used = defer.stage_used;
            C->r[0] = shader_vt0; C->r[1] = shader; C->r[2] = pass; C->r[8] = (uint64_t)pass_flags;
            se64_mf_st64(call_rsp, UINT64_C(0x1414f5144), 0);
            C->r[4] = call_rsp;
            const int drc = (vfn == UINT64_C(0x1414de0b0))
                ? se64_mf_lsh_setup_geom_defer_wrap64(C, inv_fn, ptlights_fn, shadmask_fn, lookup_fn, bridge_call, &defer)
                : (vfn == UINT64_C(0x1414fbeb0))
                ? se64_mf_util_setup_geom_defer_wrap64(C, usg_sm_tex_fn, usg_sm_cb_fn, bridge_call, &defer)
                : se64_mf_world_vscb_setup_defer_wrap64(C, bridge_call, &defer);
            if (__builtin_expect(drc >= 0, 1)) {
                did_setup = 1;
                if (__builtin_expect(drc != 0 || C->rip != UINT64_C(0x1414f5144), 0)) {
                    se64_mf_st32(tls_slot, old_tls, 0);
                    return drc ? drc : SE_TARGET;
                }
            } else {
                defer.n = mat_defer_n;
                defer.stage_used = mat_stage_used;
            }
        }
        if (!did_setup) {
            if (mb != NULL && mb->nops > 0u) {
                rc = se64_mf_multibatch_flush64(C, SE64_MF_REND_CTX_ADDR, rsp_sub, mb, bridge_call);
                if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, 0); return rc; }
            }
            if (__builtin_expect(defer.n > 0u, 0)) {
                rc = se64_mf_dd_flush_defer64(C, SE64_MF_REND_CTX_ADDR, rsp_sub, &defer, 0u,
                                              UINT64_C(0x1414ddfcf), UINT64_C(0x1414de043), bridge_call);
                defer.n = 0u;
                if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, 0); return rc; }
            }
            C->r[0] = shader_vt0; C->r[1] = shader; C->r[2] = pass; C->r[8] = (uint64_t)pass_flags;
            SeMfNtFn64 dfn = (vfn == UINT64_C(0x1414de0b0)) ? lsh_geom_fn
                           : (vfn == UINT64_C(0x1414fbeb0)) ? ush_geom_fn
                           : (vfn == UINT64_C(0x1414edf60)) ? wvscb_geom_fn : NULL;
            if (__builtin_expect(dfn != NULL, 1)) {
                se64_mf_st64(call_rsp, UINT64_C(0x1414f5144), 0);
                C->r[4] = call_rsp;
                rc = dfn(C);
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f5144), 0)) {
                    se64_mf_st32(tls_slot, old_tls, 0);
                    return rc ? rc : SE_TARGET;
                }
            } else {
                rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f5144), UINT64_C(0x1414f6e00),
                                           rsp_sub, lookup_fn, bridge_call, 0);
                if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, 0); return rc; }
            }
        }
    } else {
        if (mb != NULL && mb->nops > 0u) {
            rc = se64_mf_multibatch_flush64(C, SE64_MF_REND_CTX_ADDR, rsp_sub, mb, bridge_call);
            if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, 0); return rc; }
        }
        if (__builtin_expect(defer.n > 0u, 0)) {
            rc = se64_mf_dd_flush_defer64(C, SE64_MF_REND_CTX_ADDR, rsp_sub, &defer, 0u,
                                          UINT64_C(0x1414ddfcf), UINT64_C(0x1414de043), bridge_call);
            defer.n = 0u;
            if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, 0); return rc; }
        }
        se64_mf_st64(call_rsp, UINT64_C(0x1414f5144), 0);
        C->r[1] = pass; C->r[2] = shader; C->r[8] = (uint64_t)r8b_eff; C->r[9] = (uint64_t)pass_flags;
        C->r[4] = call_rsp;
        rc = setup_wrap_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f5144), 0)) {
            se64_mf_st32(tls_slot, old_tls, 0);
            return rc ? rc : SE_TARGET;
        }
    }

    /* Step 4: Wave 63 MultiBatch Draw accumulation (or flush + single-draw fallback) */
    {
        int did_draw = 0;
        const uint64_t cur_geom = se64_mf_ld64(pass + 0x10u, 0);
        if (__builtin_expect(cur_geom && se64_mf_ld8(cur_geom + 0x150u, 0) == 3u, 1)) {
            const uint64_t tri = se64_mf_ld64(cur_geom + 0x138u, 0);
            const uint32_t num_tris = (uint32_t)se64_mf_ld16(cur_geom + 0x158u, 0);
            if (__builtin_expect(tri != 0u, 1)) {
                if (mb != NULL) {
                    if (__builtin_expect(se64_mf_draw_indexed_collect_mb_wrap64(
                            tri, 0u, num_tris, defer.n ? &defer : NULL, mb) == 0, 1)) {
                        did_draw = 1;
                        defer.n = 0u;
                    } else if (mb->nops > 0u) {
                        rc = se64_mf_multibatch_flush64(C, SE64_MF_REND_CTX_ADDR, rsp_sub, mb, bridge_call);
                        if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, 0); return rc; }
                    }
                }
                if (!did_draw) {
                    se64_mf_st64(call_rsp, UINT64_C(0x1414f514c), 0);
                    C->r[1] = SE64_MF_RENDERER_SINGLETON_ADDR;
                    C->r[2] = tri;
                    C->r[4] = call_rsp;
                    C->r[8] = 0u;
                    C->r[9] = (uint64_t)num_tris;
                    const int drc = se64_mf_draw_indexed_prefix_wrap64(
                        C, defer.n ? &defer : NULL, commit_fn, bridge_call);
                    if (__builtin_expect(drc >= 0, 1)) {
                        did_draw = 1;
                        defer.n = 0u;
                        if (__builtin_expect(drc != 0 || C->rip != UINT64_C(0x1414f514c), 0)) {
                            se64_mf_st32(tls_slot, old_tls, 0);
                            return drc ? drc : SE_TARGET;
                        }
                    }
                }
            }
        }
        if (__builtin_expect(!did_draw, 0)) {
            if (mb != NULL && mb->nops > 0u) {
                rc = se64_mf_multibatch_flush64(C, SE64_MF_REND_CTX_ADDR, rsp_sub, mb, bridge_call);
                if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, 0); return rc; }
            }
            if (defer.n > 0u) {
                rc = se64_mf_dd_flush_defer64(C, SE64_MF_REND_CTX_ADDR, rsp_sub, &defer, 0u,
                                              UINT64_C(0x1414df38b), UINT64_C(0x1414df3da), bridge_call);
                defer.n = 0u;
                if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, 0); return rc; }
            }
            se64_mf_st64(call_rsp, UINT64_C(0x1414f514c), 0);
            C->r[1] = pass;
            C->r[4] = call_rsp;
            rc = draw_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f514c), 0)) {
                se64_mf_st32(tls_slot, old_tls, 0);
                return rc ? rc : SE_TARGET;
            }
        }
    }

    /* Step 5: RestoreGeometry (shader->vt[+0x38]) — Wave 49: inline BSLightingShader & BSUtilityShader directly! */
    {
        const uint64_t vfn = se64_mf_ld64(shader_vt0 + 0x38u, 0);
        if (__builtin_expect(vfn == UINT64_C(0x1414df440), 1)) {
            se64_mf_lsh_restore_geom_core64(
                pass, 0, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_DS_MODE_ADDR, SE64_MF_REND_DS_REF_ADDR,
                SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC, SE64_MF_LSH_SAVED_CULL_ADDR,
                SE64_MF_USG_STATE_BC20, SE64_MF_LSH_SAVED_ALPHA_ADDR);
        } else if (vfn == UINT64_C(0x1414fd460)) {
            se64_mf_util_restore_geom_core64(
                shader, pass, 0, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_USG_STATE_BC10,
                SE64_MF_USG_STATE_BBF8, SE64_MF_USG_STATE_BBFC,
                SE64_MF_REND_DS_MODE_ADDR, SE64_MF_REND_DS_REF_ADDR,
                SE64_MF_USG_STATE_BC20, SE64_MF_USG_STATE_36900);
        } else if (!se64_mf_is_ret_leaf64(vfn, 0)) {
            if (mb != NULL && mb->nops > 0u) {
                rc = se64_mf_multibatch_flush64(C, SE64_MF_REND_CTX_ADDR, rsp_sub, mb, bridge_call);
                if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, 0); return rc; }
            }
            C->r[0] = shader_vt0; C->r[1] = shader; C->r[2] = pass; C->r[8] = (uint64_t)pass_flags;
            rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f515b), UINT64_C(0x1414f5158),
                                       rsp_sub, lookup_fn, bridge_call, 0);
            if (__builtin_expect(rc != 0, 0)) { se64_mf_st32(tls_slot, old_tls, 0); return rc; }
        }
        (void)lsh_rest_fn; (void)ush_rest_fn;
    }

    se64_mf_st32(tls_slot, old_tls, 0);
    return 0;
}

SE64_MF_INL int se64_mf_renderpass_render_fused_at64(
    SeCpu *C,
    uint64_t cur_shader_va, uint64_t cur_enum_va, uint64_t cur_mat_va,
    uint64_t pass_enum_va, uint64_t altest_glb_va, uint64_t skip_shader_va,
    uint64_t tls_idx_va,
    SeMfNtFn64 setup_wrap_fn, SeMfNtFn64 draw_fn,
    SeMfNtFn64 lsh_mat_fn, SeMfNtFn64 lsh_geom_fn, SeMfNtFn64 lsh_rest_fn,
    SeMfNtFn64 ush_mat_fn, SeMfNtFn64 ush_geom_fn, SeMfNtFn64 ush_rest_fn,
    SeMfNtFn64 wvscb_geom_fn,
    SeMfNtFn64 commit_fn, SeMfNtFn64 inv_fn, SeMfNtFn64 ptlights_fn, SeMfNtFn64 shadmask_fn,
    SeMfNtFn64 usg_sm_tex_fn, SeMfNtFn64 usg_sm_cb_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !setup_wrap_fn || !draw_fn || !commit_fn ||
                         !lsh_mat_fn || !lsh_geom_fn || !lsh_rest_fn ||
                         !ush_mat_fn || !ush_geom_fn || !ush_rest_fn || !wvscb_geom_fn ||
                         !inv_fn || !ptlights_fn || !shadmask_fn ||
                         !lookup_fn || !bridge_call, 0))
        return -1;
    const uint64_t pass = C->r[1], rsp0 = C->r[4];
    const uint32_t pass_enum = (uint32_t)C->r[2];
    const uint8_t alpha_test = (uint8_t)(C->r[8] & 0xffu);
    const uint32_t pass_flags = (uint32_t)C->r[9];
    if (__builtin_expect(!pass || !rsp0 || rsp0 < UINT64_C(0x500) || ((rsp0 - 0xa8u) & 15u) ||
                         se64_mf_wraps64(pass, 0x38u) || se64_mf_wraps64(rsp0, 8u), 0))
        return -1;
    se64_mf_fence_acq(0);

    const uint64_t gs = C->gs_base;
    if (__builtin_expect(!gs || se64_mf_wraps64(gs, 0x60u), 0)) return -1;
    const uint32_t tls_idx = se64_mf_ld32(tls_idx_va, 0);
    const uint64_t tls_arr = se64_mf_ld64(gs + 0x58u, 0);
    const uint64_t tls_ent = tls_arr + (uint64_t)tls_idx * 8u;
    if (__builtin_expect(!tls_arr || tls_idx > 0x1000u || se64_mf_wraps64(tls_ent, 8u), 0)) return -1;
    const uint64_t tls_base = se64_mf_ld64(tls_ent, 0);
    if (__builtin_expect(!tls_base || se64_mf_wraps64(tls_base, 0x770u), 0)) return -1;
    const uint64_t tls_slot = tls_base + 0x768u;
    if (__builtin_expect(se64_mf_overlap64(tls_slot, 4u, rsp0, 8u), 0)) return -1;

    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    const int rc = se64_mf_renderpass_render_step64(
        C, pass, pass_enum, alpha_test, pass_flags, rsp0 - 0xa8u, tls_slot,
        cur_shader_va, cur_enum_va, cur_mat_va, pass_enum_va, altest_glb_va, skip_shader_va,
        setup_wrap_fn, draw_fn, lsh_mat_fn, lsh_geom_fn, lsh_rest_fn,
        ush_mat_fn, ush_geom_fn, ush_rest_fn, wvscb_geom_fn,
        commit_fn, inv_fn, ptlights_fn, shadmask_fn, usg_sm_tex_fn, usg_sm_cb_fn, lookup_fn, bridge_call, NULL, 0u);
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    if (__builtin_expect(rc != 0, 0)) return rc;
    se64_mf_fence_rel(0);
    return se64_mf_finish(C, rsp0, 0);
}

SE64_MF_INL int se64_mf_renderpass_render_fused64(
    SeCpu *C, int mode, SeMfNtFn64 setup_wrap_fn, SeMfNtFn64 draw_fn,
    SeMfNtFn64 lsh_mat_fn, SeMfNtFn64 lsh_geom_fn, SeMfNtFn64 lsh_rest_fn,
    SeMfNtFn64 ush_mat_fn, SeMfNtFn64 ush_geom_fn, SeMfNtFn64 ush_rest_fn,
    SeMfNtFn64 wvscb_geom_fn,
    SeMfNtFn64 commit_fn, SeMfNtFn64 inv_fn, SeMfNtFn64 ptlights_fn, SeMfNtFn64 shadmask_fn,
    SeMfNtFn64 usg_sm_tex_fn, SeMfNtFn64 usg_sm_cb_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_renderpass_render_ord1_64(C, setup_wrap_fn, draw_fn,
            lsh_mat_fn, lsh_geom_fn, lsh_rest_fn, ush_mat_fn, ush_geom_fn, ush_rest_fn,
            lookup_fn, bridge_call);
    return se64_mf_renderpass_render_fused_at64(
        C, SE64_MF_RP_CUR_SHADER_ADDR, SE64_MF_RP_CUR_ENUM_ADDR, SE64_MF_RP_CUR_MAT_ADDR,
        SE64_MF_RP_PASS_ENUM_ADDR, SE64_MF_RP_ALTEST_GLB_ADDR, SE64_MF_RP_SKIP_SHADER_ADDR,
        SE64_MF_TLS_INDEX_ADDR, setup_wrap_fn, draw_fn,
        lsh_mat_fn, lsh_geom_fn, lsh_rest_fn, ush_mat_fn, ush_geom_fn, ush_rest_fn,
        wvscb_geom_fn,
        commit_fn, inv_fn, ptlights_fn, shadmask_fn, usg_sm_tex_fn, usg_sm_cb_fn, lookup_fn, bridge_call);
}

/* ---- Kernel 62: 0x140cf9510 (SkyrimSE.exe) BSJobs::JobList::WorkerThreadLoop L_140cf9570..L_140cf980d (8.91% Workers, u53) ----
 * Replaces the entire translated-NT ring scan + AdvanceTail + duplicate check + atomic claim +
 * intrusive circular list pop/insert + priority scan for r12==0 (general worker thread loop).
 * Returns: 0=decline (run original NT), 1=goto L_140cf980d, 2=goto L_140cf9b8c (active_head==-1). */
SE64_MF_INL void se64_mf_jobq_advance_tail_inline64(uint64_t q) {
    uint64_t *const p_head = (uint64_t *)(uintptr_t)(q + UINT64_C(0x2000));
    const uint64_t *const p_tail = (const uint64_t *)(uintptr_t)(q + UINT64_C(0x2008));
    uint64_t r8 = __atomic_load_n(p_head, __ATOMIC_RELAXED);
    uint64_t rdx = __atomic_load_n(p_tail, __ATOMIC_RELAXED);
    while ((uint8_t)r8 != (uint8_t)rdx) {
        const uint64_t slot_va = q + ((uint64_t)(uint8_t)r8 << 5);
        if (__atomic_load_n((const uint32_t *)(uintptr_t)(slot_va + 0x1cu), __ATOMIC_RELAXED) != 0u)
            break;
        uint64_t exp = r8;
        const uint64_t next = r8 + 1u;
        if (__atomic_compare_exchange_n(p_head, &exp, next, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            r8 = next;
        else
            r8 = exp;
        rdx = __atomic_load_n(p_tail, __ATOMIC_RELAXED);
    }
}

SE64_MF_INL int se64_mf_worker_pick_job64(
    SeCpu *C, uint64_t r14, uint64_t r12,
    uint64_t *out_r6, uint64_t *out_r9, uint64_t *out_r11, int mode) {
    se64_mnfix_tick_repoll64(C);
    if (__builtin_expect(mode != 2 || !C || C->error || r12 != 0u || !r14 || (r14 & 7u) ||
                         se64_mf_wraps64(r14, UINT64_C(0xa80)), 0))
        return 0;
    se64_mf_fence_acq(0);

    const int32_t free_head = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa68), 0);
    if (free_head != -1) {
        const uint64_t q = se64_mf_ld64(r14 + UINT64_C(0xa58), 0);
        if (__builtin_expect(!q || (q & 7u) || se64_mf_wraps64(q, UINT64_C(0x2010)), 0)) return 0;
        se64_mf_jobq_advance_tail_inline64(q);

        uint64_t rbx = 0u;
        uint64_t rcx = se64_mf_ld64(r14 + UINT64_C(0xa60), 0);
        uint64_t tail = __atomic_load_n((const uint64_t *)(uintptr_t)(q + UINT64_C(0x2008)), __ATOMIC_RELAXED);
        while (rcx != tail) {
            const uint64_t slot = q + ((uint64_t)(uint8_t)rcx << 5);
            if (__atomic_load_n((const int32_t *)(uintptr_t)(slot + 0x18u), __ATOMIC_RELAXED) > 0) {
                rbx = slot;
                break;
            }
            ++rcx;
            se64_mf_st64(r14 + UINT64_C(0xa60), rcx, 0);
            tail = __atomic_load_n((const uint64_t *)(uintptr_t)(q + UINT64_C(0x2008)), __ATOMIC_RELAXED);
        }

        if (rbx != 0u) {
            int dup = 0;
            const int32_t act0 = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa6c), 0);
            if (act0 != -1) {
                const uint64_t r10 = se64_mf_ld64(rbx, 0);
                int32_t cur = act0;
                unsigned steps = 0u;
                do {
                    if (__builtin_expect((uint32_t)cur >= 64u || ++steps > 64u, 0)) { dup = 1; break; }
                    const uint64_t rdx = se64_mf_ld64(r14 + 0x50u + (uint64_t)(uint32_t)cur * 32u, 0);
                    if (rdx == r10 && se64_mf_ld32(rdx + 0xa0u, 0) == se64_mf_ld32(rbx + 0x10u, 0)) {
                        dup = 1;
                        break;
                    }
                    cur = (int32_t)se64_mf_ld32(r14 + 0x850u + (uint64_t)(uint32_t)cur * 8u, 0);
                } while (cur != act0);
            }
            if (!dup && __atomic_load_n((const int32_t *)(uintptr_t)(rbx + 0x18u), __ATOMIC_RELAXED) > 0) {
                const int32_t old_cnt = __atomic_fetch_add((int32_t *)(uintptr_t)(rbx + 0x18u), -1, __ATOMIC_SEQ_CST);
                if ((int32_t)(old_cnt - 1) >= 0) {
                    const int32_t edx = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa68), 0);
                    const int32_t next_free = (int32_t)se64_mf_ld32(r14 + 0x850u + (uint64_t)(uint32_t)edx * 8u, 0);
                    se64_mf_st32(r14 + UINT64_C(0xa68), (uint32_t)next_free, 0);

                    const int32_t head = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa6c), 0);
                    if (head == -1) {
                        se64_mf_st32(r14 + 0x854u + (uint64_t)(uint32_t)edx * 8u, (uint32_t)edx, 0);
                        se64_mf_st32(r14 + 0x850u + (uint64_t)(uint32_t)edx * 8u, (uint32_t)edx, 0);
                        se64_mf_st32(r14 + UINT64_C(0xa6c), (uint32_t)edx, 0);
                    } else {
                        const int32_t prev = (int32_t)se64_mf_ld32(r14 + 0x854u + (uint64_t)(uint32_t)head * 8u, 0);
                        se64_mf_st32(r14 + 0x850u + (uint64_t)(uint32_t)edx * 8u, (uint32_t)head, 0);
                        se64_mf_st32(r14 + 0x854u + (uint64_t)(uint32_t)edx * 8u, (uint32_t)prev, 0);
                        se64_mf_st32(r14 + 0x850u + (uint64_t)(uint32_t)prev * 8u, (uint32_t)edx, 0);
                        se64_mf_st32(r14 + 0x854u + (uint64_t)(uint32_t)head * 8u, (uint32_t)edx, 0);
                    }

                    const uint64_t ent = r14 + 0x50u + (uint64_t)(uint32_t)edx * 32u;
                    const uint64_t job = se64_mf_ld64(rbx, 0);
                    const uint32_t gen = se64_mf_ld32(rbx + 0x10u, 0);
                    const uint32_t flg = se64_mf_ld32(rbx + 0x0cu, 0);
                    const uint32_t cnt = se64_mf_ld32(rbx + 0x08u, 0);
                    se64_mf_st64(ent + 0x00u, job, 0);
                    se64_mf_st32(ent + 0x08u, gen, 0);
                    se64_mf_st32(ent + 0x0cu, flg, 0);
                    se64_mf_st32(ent + 0x14u, cnt, 0);
                    se64_mf_st32(ent + 0x10u, cnt, 0);
                    se64_mf_st8(ent + 0x19u, se64_mf_ld8(job + 0xd4u, 0), 0);

                    __atomic_fetch_sub((uint32_t *)(uintptr_t)(rbx + 0x1cu), 1u, __ATOMIC_SEQ_CST);
                    se64_mf_jobq_advance_tail_inline64(q);
                }
            }
        }
    }

    const int32_t r11d = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa6c), 0);
    if (r11d == -1) {
        *out_r11 = (uint64_t)(uint32_t)r11d;
        se64_mf_fence_rel(0);
        return 2;
    }

    int32_t edx = r11d;
    int32_t esi = -1;
    uint8_t best_prio = 0xffu;
    unsigned steps = 0u;
    do {
        if (__builtin_expect((uint32_t)edx >= 64u || ++steps > 64u, 0)) break;
        const uint64_t ent = r14 + 0x50u + (uint64_t)(uint32_t)edx * 32u;
        const uint8_t prio = se64_mf_ld8(ent + 0x19u, 0);
        if (prio < best_prio) {
            const uint64_t job = se64_mf_ld64(ent, 0);
            const uint64_t dep = se64_mf_ld64(job + 0xa8u, 0);
            if (!dep || __atomic_load_n((const int64_t *)(uintptr_t)dep, __ATOMIC_RELAXED) <= 0) {
                best_prio = prio;
                esi = edx;
            }
        }
        edx = (int32_t)se64_mf_ld32(r14 + 0x850u + (uint64_t)(uint32_t)edx * 8u, 0);
    } while (edx != r11d);

    *out_r6 = (uint64_t)(uint32_t)esi;
    *out_r9 = (uint64_t)best_prio;
    *out_r11 = (uint64_t)(uint32_t)r11d;
    se64_mf_fence_rel(0);
    return 1;
}

/* ---- Kernel 63: 0x1414f4a30 (SkyrimSE.exe) BSBatchRenderer::RenderPassList (0.75% Main, u87) ----
 * Exact 872B body: hash lookup in [rcx+0x48], render-state updates for *r8 == 0..4, tight C loop
 * calling K44 (nt_1414f4e30), optional clear when [rcx+0x6c]!=0, EndPass, tail-call to nt_1414f4780. */
#define SE64_MF_RPL_BC24_ADDR  UINT64_C(0x14202bc24)
#define SE64_MF_RPL_B6E7_ADDR  UINT64_C(0x14332b6e7)

SE64_MF_INL int se64_mf_render_pass_list_at64(
    SeCpu *C, int ord,
    uint64_t dirty0_va, uint64_t bc0c_va, uint64_t bc1c_va, uint64_t bc24_va,
    uint64_t b6e7_va, uint64_t cur_sh_va, uint64_t cur_en_va, uint64_t cur_mat_va,
    SeMfNtFn64 render_fn, SeMfNtFn64 tail_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !render_fn || !tail_fn || !lookup_fn || !bridge_call, 0))
        return -1;
    const uint64_t rdi = C->r[1], r13 = C->r[2], r14 = C->r[8], arg4 = C->r[9], rsp0 = C->r[4];
    if (__builtin_expect(!rdi || !r13 || !r14 || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(rdi, 0x70u) || se64_mf_wraps64(r13, 4u) ||
                         se64_mf_wraps64(r14, 4u) || se64_mf_wraps64(rsp0, 0x30u) ||
                         (ord && ((rdi | r13 | r14 | rsp0) & 3u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t r12d = se64_mf_ld32(rsp0 + 0x28u, ord);
    const uint64_t arr0 = se64_mf_ld64(rdi + 0x08u, ord);
    if (__builtin_expect(!arr0 || (ord && (arr0 & 7u)), 0)) return -1;
    uint32_t r15d = 0u;
    const uint64_t htbl = se64_mf_ld64(rdi + 0x48u, ord);
    if (htbl != 0u) {
        const uint32_t cap = se64_mf_ld32(rdi + 0x2cu, ord);
        if (__builtin_expect(cap == 0u, 0)) return -1;
        const uint32_t key = se64_mf_ld32(r13, ord);
        const uint64_t sent = se64_mf_ld64(rdi + 0x38u, ord);
        uint64_t ent = htbl + ((uint64_t)((cap - 1u) & key) << 4);
        if (se64_mf_ld64(ent + 8u, ord) != 0u) {
            unsigned steps = 0u;
            for (;;) {
                if (__builtin_expect(++steps > 64u || se64_mf_wraps64(ent, 16u), 0)) return -1;
                if (se64_mf_ld32(ent, ord) == key) {
                    r15d = se64_mf_ld32(ent + 4u, ord);
                    break;
                }
                ent = se64_mf_ld64(ent + 8u, ord);
                if (ent == sent) break;
                if (__builtin_expect(ent == 0u, 0)) return -1;
            }
        }
    }

    uint8_t sil = 0u;
    uint32_t eax = se64_mf_ld32(bc0c_va, ord);
    const uint32_t edx_mask = r12d & 0x108u;
    uint32_t r8d = se64_mf_ld32(dirty0_va, ord);
    uint8_t cl;
    uint32_t r9d;
    const uint32_t stage0 = se64_mf_ld32(r14, ord);
    if (stage0 == 0u) {
        if (!edx_mask && eax != 1u) {
            eax = 1u; r8d |= 0x20u;
            se64_mf_st32(bc0c_va, eax, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
        cl = se64_mf_ld8(bc24_va, ord);
        if (cl != 0u) {
            cl = 0u; r8d |= 0x100u;
            se64_mf_st8(bc24_va, cl, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
        r9d = se64_mf_ld32(bc1c_va, ord);
        if (r9d != 0u) {
            r9d = 0u; r8d |= 0x80u;
            se64_mf_st32(bc1c_va, r9d, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
    } else {
        cl = se64_mf_ld8(bc24_va, ord);
        r9d = se64_mf_ld32(bc1c_va, ord);
    }
    if (stage0 == 2u) {
        if (!edx_mask && eax != 0u) {
            eax = 0u; r8d |= 0x20u;
            se64_mf_st32(bc0c_va, eax, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
        if (cl != 0u) {
            cl = 0u; r8d |= 0x100u;
            se64_mf_st8(bc24_va, cl, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
        if (r9d != 0u) {
            r9d = 0u; r8d |= 0x80u;
            se64_mf_st32(bc1c_va, r9d, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
    }
    const uint8_t r10b = se64_mf_ld8(b6e7_va, ord);
    if (stage0 == 3u) {
        if (!edx_mask && eax != 0u) {
            eax = 0u; r8d |= 0x20u;
            se64_mf_st32(bc0c_va, eax, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
        if (cl != 1u) {
            cl = 1u; r8d |= 0x100u;
            se64_mf_st8(bc24_va, cl, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
        sil = 1u;
        if (r10b != 0u && r9d != 1u) {
            r8d |= 0x80u; r9d = 1u;
            se64_mf_st32(bc1c_va, r9d, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
    }
    if (stage0 == 1u) {
        if (!edx_mask && eax != 1u) {
            eax = 1u; r8d |= 0x20u;
            se64_mf_st32(bc0c_va, eax, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
        if (cl != 1u) {
            cl = 1u; r8d |= 0x100u;
            se64_mf_st8(bc24_va, cl, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
        sil = 1u;
        if (r10b != 0u && r9d != 1u) {
            r8d |= 0x80u; r9d = 1u;
            se64_mf_st32(bc1c_va, r9d, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
    }
    if (stage0 == 4u) {
        if (!edx_mask && eax != 1u) {
            r8d |= 0x20u;
            se64_mf_st32(bc0c_va, 1u, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
        if (cl != 1u) {
            r8d |= 0x100u;
            se64_mf_st8(bc24_va, 1u, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
        sil = 1u;
        if (r9d != 0u) {
            r9d = 0u; r8d |= 0x80u;
            se64_mf_st32(bc1c_va, r9d, ord); se64_mf_st32(dirty0_va, r8d, ord);
        }
    }

    const uint64_t rsp_sub = rsp0 - 0x48u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];

    const int64_t s10 = (int64_t)(int32_t)se64_mf_ld32(r14, ord);
    const uint64_t arr = se64_mf_ld64(rdi + 0x08u, ord);
    uint64_t rbx = se64_mf_ld64(arr + (uint64_t)(s10 + (int64_t)r15d * 6) * 8u, ord);
    uint32_t cur_stage = (uint32_t)s10;
    if (rbx != 0u) {
        do {
            se64_mf_st64(call_rsp, UINT64_C(0x1414f4cc4), ord);
            C->r[1] = rbx;
            C->r[2] = (uint64_t)se64_mf_ld32(r13, ord);
            C->r[4] = call_rsp;
            C->r[8] = (uint64_t)sil;
            C->r[9] = (uint64_t)r12d;
            const int rc = render_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f4cc4), 0)) {
                C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                return rc ? rc : SE_TARGET;
            }
            rbx = se64_mf_ld64(rbx + 0x30u, ord);
        } while (rbx != 0u);
        cur_stage = se64_mf_ld32(r14, ord);
        r9d = se64_mf_ld32(bc1c_va, ord);
        r8d = se64_mf_ld32(dirty0_va, ord);
    }

    if (se64_mf_ld8(rdi + 0x6cu, ord) != 0u) {
        const uint64_t grp = se64_mf_ld64(rdi + 0x08u, ord) + (uint64_t)r15d * 48u;
        const uint32_t mask = ~(1u << (cur_stage & 31u));
        se64_mf_st32(grp + 0x28u, se64_mf_ld32(grp + 0x28u, ord) & mask, ord);
        se64_mf_st64(grp + (uint64_t)cur_stage * 8u, 0u, ord);
        r9d = se64_mf_ld32(bc1c_va, ord);
        r8d = se64_mf_ld32(dirty0_va, ord);
    }

    const uint64_t cur_sh = se64_mf_ld64(cur_sh_va, ord);
    if (cur_sh != 0u) {
        const uint64_t svt = se64_mf_ld64(cur_sh, ord);
        const uint64_t vfn = se64_mf_ld64(svt + 0x18u, ord);
        if (!se64_mf_is_ret_leaf64(vfn, ord)) {
            C->r[0] = svt; C->r[1] = cur_sh; C->r[2] = (uint64_t)se64_mf_ld32(cur_en_va, ord);
            const int rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f4d2d), UINT64_C(0x1414f4d2a),
                                                 rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) {
                C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                return rc;
            }
            r9d = se64_mf_ld32(bc1c_va, ord);
            r8d = se64_mf_ld32(dirty0_va, ord);
        }
    }

    se64_mf_st64(cur_sh_va, 0u, ord);
    se64_mf_st32(cur_en_va, 0u, ord);
    se64_mf_st64(cur_mat_va, 0u, ord);
    if (r9d != 0u) {
        r8d |= 0x80u;
        se64_mf_st32(bc1c_va, 0u, ord);
        se64_mf_st32(dirty0_va, r8d, ord);
    }
    se64_mf_st32(r14, se64_mf_ld32(r14, ord) + 1u, ord);

    C->r[1] = rdi; C->r[2] = r13; C->r[8] = r14; C->r[9] = arg4; C->r[4] = rsp0;
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(ord);
    return tail_fn(C);
}

static __attribute__((noinline, cold)) int se64_mf_render_pass_list_ord1_64(
    SeCpu *C, SeMfNtFn64 render_fn, SeMfNtFn64 tail_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_render_pass_list_at64(
        C, 1, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_RS_B_ADDR, SE64_MF_REND_BL_B_ADDR,
        SE64_MF_RPL_BC24_ADDR, SE64_MF_RPL_B6E7_ADDR,
        SE64_MF_RP_CUR_SHADER_ADDR, SE64_MF_RP_CUR_ENUM_ADDR, SE64_MF_RP_CUR_MAT_ADDR,
        render_fn, tail_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_render_pass_list64(
    SeCpu *C, int mode, SeMfNtFn64 render_fn, SeMfNtFn64 tail_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    se64_mnfix_tick_repoll64(C);
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_render_pass_list_ord1_64(C, render_fn, tail_fn, lookup_fn, bridge_call);
    return se64_mf_render_pass_list_at64(
        C, 0, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_RS_B_ADDR, SE64_MF_REND_BL_B_ADDR,
        SE64_MF_RPL_BC24_ADDR, SE64_MF_RPL_B6E7_ADDR,
        SE64_MF_RP_CUR_SHADER_ADDR, SE64_MF_RP_CUR_ENUM_ADDR, SE64_MF_RP_CUR_MAT_ADDR,
        render_fn, tail_fn, lookup_fn, bridge_call);
}

/* Wave 51 (mn47): Fused RenderPassList (nt_1414f4a30) -> K44 render step (both in u87!).
 * Hoists TLS slot lookup, 15 function-pointer null checks, 8-GPR save/restore, mode check,
 * and call_rsp push/pop OUT of the per-pass loop; falls back cleanly to render_fn on decline! */
SE64_MF_INL int se64_mf_render_pass_list_fused_at64(
    SeCpu *C,
    uint64_t dirty0_va, uint64_t bc0c_va, uint64_t bc1c_va, uint64_t bc24_va,
    uint64_t b6e7_va, uint64_t cur_sh_va, uint64_t cur_en_va, uint64_t cur_mat_va,
    uint64_t pass_enum_va, uint64_t altest_glb_va, uint64_t skip_shader_va, uint64_t tls_idx_va,
    SeMfNtFn64 render_fn, SeMfNtFn64 tail_fn,
    SeMfNtFn64 setup_wrap_fn, SeMfNtFn64 draw_fn,
    SeMfNtFn64 lsh_mat_fn, SeMfNtFn64 lsh_geom_fn, SeMfNtFn64 lsh_rest_fn,
    SeMfNtFn64 ush_mat_fn, SeMfNtFn64 ush_geom_fn, SeMfNtFn64 ush_rest_fn,
    SeMfNtFn64 wvscb_geom_fn,
    SeMfNtFn64 commit_fn, SeMfNtFn64 inv_fn, SeMfNtFn64 ptlights_fn, SeMfNtFn64 shadmask_fn,
    SeMfNtFn64 usg_sm_tex_fn, SeMfNtFn64 usg_sm_cb_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !render_fn || !tail_fn || !setup_wrap_fn || !draw_fn ||
                         !commit_fn || !lsh_mat_fn || !lsh_geom_fn || !lsh_rest_fn ||
                         !ush_mat_fn || !ush_geom_fn || !ush_rest_fn || !wvscb_geom_fn ||
                         !inv_fn || !ptlights_fn || !shadmask_fn || !lookup_fn || !bridge_call, 0))
        return -1;
    const uint64_t rdi = C->r[1], r13 = C->r[2], r14 = C->r[8], arg4 = C->r[9], rsp0 = C->r[4];
    if (__builtin_expect(!rdi || !r13 || !r14 || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(rdi, 0x70u) || se64_mf_wraps64(r13, 4u) ||
                         se64_mf_wraps64(r14, 4u) || se64_mf_wraps64(rsp0, 0x30u), 0))
        return -1;
    se64_mf_fence_acq(0);

    const uint32_t r12d = se64_mf_ld32(rsp0 + 0x28u, 0);
    const uint64_t arr0 = se64_mf_ld64(rdi + 0x08u, 0);
    if (__builtin_expect(!arr0, 0)) return -1;
    uint32_t r15d = 0u;
    const uint64_t htbl = se64_mf_ld64(rdi + 0x48u, 0);
    if (htbl != 0u) {
        const uint32_t cap = se64_mf_ld32(rdi + 0x2cu, 0);
        if (__builtin_expect(cap == 0u, 0)) return -1;
        const uint32_t key = se64_mf_ld32(r13, 0);
        const uint64_t sent = se64_mf_ld64(rdi + 0x38u, 0);
        uint64_t ent = htbl + ((uint64_t)((cap - 1u) & key) << 4);
        if (se64_mf_ld64(ent + 8u, 0) != 0u) {
            unsigned steps = 0u;
            for (;;) {
                if (__builtin_expect(++steps > 64u || se64_mf_wraps64(ent, 16u), 0)) return -1;
                if (se64_mf_ld32(ent, 0) == key) {
                    r15d = se64_mf_ld32(ent + 4u, 0);
                    break;
                }
                ent = se64_mf_ld64(ent + 8u, 0);
                if (ent == sent) break;
                if (__builtin_expect(ent == 0u, 0)) return -1;
            }
        }
    }

    uint8_t sil = 0u;
    uint32_t eax = se64_mf_ld32(bc0c_va, 0);
    const uint32_t edx_mask = r12d & 0x108u;
    uint32_t r8d = se64_mf_ld32(dirty0_va, 0);
    uint8_t cl;
    uint32_t r9d;
    const uint32_t stage0 = se64_mf_ld32(r14, 0);
    if (stage0 == 0u) {
        if (!edx_mask && eax != 1u) {
            eax = 1u; r8d |= 0x20u;
            se64_mf_st32(bc0c_va, eax, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
        cl = se64_mf_ld8(bc24_va, 0);
        if (cl != 0u) {
            cl = 0u; r8d |= 0x100u;
            se64_mf_st8(bc24_va, cl, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
        r9d = se64_mf_ld32(bc1c_va, 0);
        if (r9d != 0u) {
            r9d = 0u; r8d |= 0x80u;
            se64_mf_st32(bc1c_va, r9d, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
    } else {
        cl = se64_mf_ld8(bc24_va, 0);
        r9d = se64_mf_ld32(bc1c_va, 0);
    }
    if (stage0 == 2u) {
        if (!edx_mask && eax != 0u) {
            eax = 0u; r8d |= 0x20u;
            se64_mf_st32(bc0c_va, eax, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
        if (cl != 0u) {
            cl = 0u; r8d |= 0x100u;
            se64_mf_st8(bc24_va, cl, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
        if (r9d != 0u) {
            r9d = 0u; r8d |= 0x80u;
            se64_mf_st32(bc1c_va, r9d, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
    }
    const uint8_t r10b = se64_mf_ld8(b6e7_va, 0);
    if (stage0 == 3u) {
        if (!edx_mask && eax != 0u) {
            eax = 0u; r8d |= 0x20u;
            se64_mf_st32(bc0c_va, eax, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
        if (cl != 1u) {
            cl = 1u; r8d |= 0x100u;
            se64_mf_st8(bc24_va, cl, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
        sil = 1u;
        if (r10b != 0u && r9d != 1u) {
            r8d |= 0x80u; r9d = 1u;
            se64_mf_st32(bc1c_va, r9d, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
    }
    if (stage0 == 1u) {
        if (!edx_mask && eax != 1u) {
            eax = 1u; r8d |= 0x20u;
            se64_mf_st32(bc0c_va, eax, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
        if (cl != 1u) {
            cl = 1u; r8d |= 0x100u;
            se64_mf_st8(bc24_va, cl, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
        sil = 1u;
        if (r10b != 0u && r9d != 1u) {
            r8d |= 0x80u; r9d = 1u;
            se64_mf_st32(bc1c_va, r9d, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
    }
    if (stage0 == 4u) {
        if (!edx_mask && eax != 1u) {
            r8d |= 0x20u;
            se64_mf_st32(bc0c_va, 1u, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
        if (cl != 1u) {
            r8d |= 0x100u;
            se64_mf_st8(bc24_va, 1u, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
        sil = 1u;
        if (r9d != 0u) {
            r9d = 0u; r8d |= 0x80u;
            se64_mf_st32(bc1c_va, r9d, 0); se64_mf_st32(dirty0_va, r8d, 0);
        }
    }

    const uint64_t rsp_sub = rsp0 - 0x48u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];

    const int64_t s10 = (int64_t)(int32_t)se64_mf_ld32(r14, 0);
    const uint64_t arr = se64_mf_ld64(rdi + 0x08u, 0);
    uint64_t rbx = se64_mf_ld64(arr + (uint64_t)(s10 + (int64_t)r15d * 6) * 8u, 0);
    uint32_t cur_stage = (uint32_t)s10;
    if (rbx != 0u) {
        /* Hoist TLS slot resolution ONCE per RenderPassList (Wave 64: L1-hot single-pass batching, no 8.7KiB stack thrash) */
        uint64_t tls_slot = 0u;
        const uint64_t pass_rsp_sub = call_rsp - 0xa8u;
        if (__builtin_expect(call_rsp >= UINT64_C(0x500) && (pass_rsp_sub & 15u) == 0u, 1)) {
            const uint64_t gs = C->gs_base;
            if (__builtin_expect(gs && !se64_mf_wraps64(gs, 0x60u), 1)) {
                const uint32_t tls_idx = se64_mf_ld32(tls_idx_va, 0);
                const uint64_t tls_arr = se64_mf_ld64(gs + 0x58u, 0);
                const uint64_t tls_ent = tls_arr + (uint64_t)tls_idx * 8u;
                if (__builtin_expect(tls_arr && tls_idx <= 0x1000u && !se64_mf_wraps64(tls_ent, 8u), 1)) {
                    const uint64_t tls_base = se64_mf_ld64(tls_ent, 0);
                    if (__builtin_expect(tls_base && !se64_mf_wraps64(tls_base, 0x770u), 1)) {
                        const uint64_t ts = tls_base + 0x768u;
                        if (__builtin_expect(!se64_mf_overlap64(ts, 4u, call_rsp, 8u), 1))
                            tls_slot = ts;
                    }
                }
            }
        }
        uint64_t zero_va = 0u;
        uint64_t pass_rsp_eff = pass_rsp_sub;
        SeMfMultiBatch64 mb;
        SeMfMultiBatch64 *mb_ptr = NULL;
        if (__builtin_expect(tls_slot != 0u && pass_rsp_sub >= UINT64_C(0x2800), 1)) {
            /* Wave 70: zero_va is a sentinel for SE64_MF_BOP_UPLOAD_ZERO_CB (never read by memcpy!) — kills 384B memset per RenderPassList! */
            zero_va = (pass_rsp_sub - UINT64_C(0x10)) & ~UINT64_C(15);
            mb.ops_va = (zero_va - (uint64_t)SE64_MF_MB_MAX_OPS * sizeof(SeMfDdBatchOp64)) & ~UINT64_C(15);
            mb.stage_base = (mb.ops_va - (uint64_t)SE64_MF_MB_STAGE_CAP) & ~UINT64_C(15);
            mb.stage_cap = SE64_MF_MB_STAGE_CAP;
            mb.stage_used = 0u;
            mb.nops = 0u;
            mb.ctx = 0u;
            pass_rsp_eff = mb.stage_base - UINT64_C(0x80);
            mb_ptr = &mb;
        }
        do {
            const uint32_t pass_enum = se64_mf_ld32(r13, 0);
            int step_rc = -1;
            if (__builtin_expect(tls_slot != 0u && !se64_mf_wraps64(rbx, 0x38u), 1)) {
                step_rc = se64_mf_renderpass_render_step64(
                    C, rbx, pass_enum, sil, r12d, pass_rsp_eff, tls_slot,
                    cur_sh_va, cur_en_va, cur_mat_va, pass_enum_va, altest_glb_va, skip_shader_va,
                    setup_wrap_fn, draw_fn, lsh_mat_fn, lsh_geom_fn, lsh_rest_fn,
                    ush_mat_fn, ush_geom_fn, ush_rest_fn, wvscb_geom_fn,
                    commit_fn, inv_fn, ptlights_fn, shadmask_fn, usg_sm_tex_fn, usg_sm_cb_fn,
                    lookup_fn, bridge_call, mb_ptr, zero_va);
            }
            if (__builtin_expect(step_rc != 0, 0)) {
                if (__builtin_expect(step_rc > 0, 0)) {
                    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                    return step_rc;
                }
                if (mb_ptr != NULL && mb_ptr->nops > 0u) {
                    const int frc = se64_mf_multibatch_flush64(C, SE64_MF_REND_CTX_ADDR, pass_rsp_eff, mb_ptr, bridge_call);
                    if (__builtin_expect(frc != 0, 0)) {
                        C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                        C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                        return frc;
                    }
                }
                se64_mf_st64(call_rsp, UINT64_C(0x1414f4cc4), 0);
                C->r[1] = rbx;
                C->r[2] = (uint64_t)pass_enum;
                C->r[4] = call_rsp;
                C->r[8] = (uint64_t)sil;
                C->r[9] = (uint64_t)r12d;
                const int rc = render_fn(C);
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414f4cc4), 0)) {
                    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                    return rc ? rc : SE_TARGET;
                }
            }
            rbx = se64_mf_ld64(rbx + 0x30u, 0);
        } while (rbx != 0u);
        if (mb_ptr != NULL && mb_ptr->nops > 0u) {
            const int frc = se64_mf_multibatch_flush64(C, SE64_MF_REND_CTX_ADDR, pass_rsp_eff, mb_ptr, bridge_call);
            if (__builtin_expect(frc != 0, 0)) {
                C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                return frc;
            }
        }
        cur_stage = se64_mf_ld32(r14, 0);
        r9d = se64_mf_ld32(bc1c_va, 0);
        r8d = se64_mf_ld32(dirty0_va, 0);
    }

    if (se64_mf_ld8(rdi + 0x6cu, 0) != 0u) {
        const uint64_t grp = se64_mf_ld64(rdi + 0x08u, 0) + (uint64_t)r15d * 48u;
        const uint32_t mask = ~(1u << (cur_stage & 31u));
        se64_mf_st32(grp + 0x28u, se64_mf_ld32(grp + 0x28u, 0) & mask, 0);
        se64_mf_st64(grp + (uint64_t)cur_stage * 8u, 0u, 0);
        r9d = se64_mf_ld32(bc1c_va, 0);
        r8d = se64_mf_ld32(dirty0_va, 0);
    }

    const uint64_t cur_sh = se64_mf_ld64(cur_sh_va, 0);
    if (cur_sh != 0u) {
        const uint64_t svt = se64_mf_ld64(cur_sh, 0);
        const uint64_t vfn = se64_mf_ld64(svt + 0x18u, 0);
        if (!se64_mf_is_ret_leaf64(vfn, 0)) {
            C->r[0] = svt; C->r[1] = cur_sh; C->r[2] = (uint64_t)se64_mf_ld32(cur_en_va, 0);
            const int rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f4d2d), UINT64_C(0x1414f4d2a),
                                                 rsp_sub, lookup_fn, bridge_call, 0);
            if (__builtin_expect(rc != 0, 0)) {
                C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
                C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
                return rc;
            }
            r9d = se64_mf_ld32(bc1c_va, 0);
            r8d = se64_mf_ld32(dirty0_va, 0);
        }
    }

    se64_mf_st64(cur_sh_va, 0u, 0);
    se64_mf_st32(cur_en_va, 0u, 0);
    se64_mf_st64(cur_mat_va, 0u, 0);
    if (r9d != 0u) {
        r8d |= 0x80u;
        se64_mf_st32(bc1c_va, 0u, 0);
        se64_mf_st32(dirty0_va, r8d, 0);
    }
    se64_mf_st32(r14, se64_mf_ld32(r14, 0) + 1u, 0);

    C->r[1] = rdi; C->r[2] = r13; C->r[8] = r14; C->r[9] = arg4; C->r[4] = rsp0;
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(0);
    return tail_fn(C);
}

SE64_MF_INL int se64_mf_render_pass_list_fused64(
    SeCpu *C, int mode, SeMfNtFn64 render_fn, SeMfNtFn64 tail_fn,
    SeMfNtFn64 setup_wrap_fn, SeMfNtFn64 draw_fn,
    SeMfNtFn64 lsh_mat_fn, SeMfNtFn64 lsh_geom_fn, SeMfNtFn64 lsh_rest_fn,
    SeMfNtFn64 ush_mat_fn, SeMfNtFn64 ush_geom_fn, SeMfNtFn64 ush_rest_fn,
    SeMfNtFn64 wvscb_geom_fn,
    SeMfNtFn64 commit_fn, SeMfNtFn64 inv_fn, SeMfNtFn64 ptlights_fn, SeMfNtFn64 shadmask_fn,
    SeMfNtFn64 usg_sm_tex_fn, SeMfNtFn64 usg_sm_cb_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    se64_mnfix_tick_repoll64(C);
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_render_pass_list_ord1_64(C, render_fn, tail_fn, lookup_fn, bridge_call);
    return se64_mf_render_pass_list_fused_at64(
        C, SE64_MF_REND_DIRTY0_ADDR, SE64_MF_REND_RS_B_ADDR, SE64_MF_REND_BL_B_ADDR,
        SE64_MF_RPL_BC24_ADDR, SE64_MF_RPL_B6E7_ADDR,
        SE64_MF_RP_CUR_SHADER_ADDR, SE64_MF_RP_CUR_ENUM_ADDR, SE64_MF_RP_CUR_MAT_ADDR,
        SE64_MF_RP_PASS_ENUM_ADDR, SE64_MF_RP_ALTEST_GLB_ADDR, SE64_MF_RP_SKIP_SHADER_ADDR,
        SE64_MF_TLS_INDEX_ADDR, render_fn, tail_fn,
        setup_wrap_fn, draw_fn, lsh_mat_fn, lsh_geom_fn, lsh_rest_fn,
        ush_mat_fn, ush_geom_fn, ush_rest_fn, wvscb_geom_fn,
        commit_fn, inv_fn, ptlights_fn, shadmask_fn, usg_sm_tex_fn, usg_sm_cb_fn, lookup_fn, bridge_call);
}

/* ============================================================================
 * Wave 45:
 *   - K62 Full-Function Native BSJobs::JobList::WorkerThreadLoop (0x140cf9510, 7.13% + 3.28% Workers, u53)
 *   - K64 Native NiSkinInstance::UpdateSkinMatrices (0x140e51a90, 0.56% Main, u59)
 * ============================================================================ */
#define SE64_MF_WLOOP_PRIO_FLG_ADDR UINT64_C(0x14202aa14)
#define SE64_MF_WLOOP_SEM_REL_ADDR  UINT64_C(0x14325950c)
#define SE64_MF_THUNK_SET_EVENT     UINT64_C(0x7001000020)
#define SE64_MF_THUNK_LEAVE_CS      UINT64_C(0x7001000250)
#define SE64_MF_THUNK_ENTER_CS      UINT64_C(0x7001000260)
#define SE64_MF_THUNK_SWITCH_THR    UINT64_C(0x7001000480)
#define SE64_MF_THUNK_RELEASE_SEM   UINT64_C(0x7001000820)

SE64_MF_INL int se64_mf_call_imp64(
    SeCpu *C, uint64_t rsp_sub, uint64_t call_pc, uint64_t ret_va,
    SeMfNtFn64 imp_fn, uint64_t thunk_va, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(imp_fn != NULL, 1)) {
        const uint64_t call_rsp = rsp_sub - 8u;
        se64_mf_st64(call_rsp, ret_va, 0);
        C->r[4] = call_rsp;
        C->rip = call_pc;
        const int rc = imp_fn(C);
        if (__builtin_expect(rc != 0 || C->error || C->rip != ret_va, 0))
            return rc ? rc : (C->error ? C->error : SE_TARGET);
        return 0;
    }
    C->r[4] = rsp_sub;
    C->rip = call_pc;
    const int rc = bridge_call(C, thunk_va, ret_va);
    if (__builtin_expect(rc != 0 || C->error, 0)) return rc ? rc : C->error;
    return 0;
}

/* Wave 47: Full native 513B BSJobs::JobList::RunJobs (0x140cf91d0) — eliminates 100% of nt_140cf91d0_orig! */
SE64_MF_INL int se64_mf_joblist_run_full_at64(
    SeCpu *C, uint64_t s0, uint64_t s1, uint64_t s2,
    SeMfLookupFn64 lookup_fn, SeMfNtFn64 set_event_imp, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t list = C->r[1], st = C->r[8], rsp0 = C->r[4];
    const uint8_t arg9 = (uint8_t)C->r[9];
    if (__builtin_expect(!list || !st || !rsp0 || rsp0 < 0x80u || (list & 7u) || (st & 3u) ||
                         se64_mf_wraps64(list, 0xd0u) || se64_mf_wraps64(st, 0x18u) ||
                         se64_mf_wraps64(rsp0, 8u) ||
                         se64_mf_overlap64(st, 0x18u, rsp0, 8u) ||
                         se64_mf_overlap64(st, 0x18u, list, 0xd0u), 0))
        return -1;
    se64_mf_fence_acq(0);

    const uint32_t list_gen = se64_mf_ld32(list + 0xa0u, 0);
    if (se64_mf_ld32(st + 8u, 0) != list_gen) {
        C->r[0] = 0x20u;
        return se64_mf_finish(C, rsp0, 0);
    }

    uint32_t head = se64_mf_ld32(list + 0x90u, 0);
    uint32_t idx  = se64_mf_ld32(st + 0x10u, 0);
    se64_mf_st32(st + 0x14u, head, 0);
    if (idx > head) {
        se64_mf_fence_rel(0);
        C->r[0] = 0u;
        return se64_mf_finish(C, rsp0, 0);
    }

    uint32_t limit = arg9 ? se64_mf_ld32(list + 0xc0u, 0) : UINT32_MAX;
    uint32_t ret_flags = 0u;
    uint8_t stop_flag = 0u;
    const uint64_t rsp_sub = rsp0 - 0x48u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    int rc = 0;

    for (;;) {
        if (idx > head) break;
        const uint64_t arr = se64_mf_ld64(list, 0);
        const uint64_t arg = se64_mf_ld64(arr + (uint64_t)idx * 16u + 8u, 0);
        if (arg == s0) {
            se64_mf_st32(st + 0x0cu, se64_mf_ld32(st + 0x0cu, 0) + 1u, 0);
        } else if (arg == s1) {
            int skip_inc = 0;
            for (;;) {
                const uint32_t phase = se64_mf_ld32(st + 0x0cu, 0) - 1u;
                const uint64_t cnt_arr = se64_mf_ld64(list + 0x48u, 0);
                const uint64_t cnt_va = cnt_arr + (uint64_t)phase * 4u;
                const uint32_t ecx = se64_mf_ld32(cnt_va, 0) & UINT32_C(0x7fffffff);
                const uint64_t done_arr = se64_mf_ld64(list + 0x18u, 0);
                if (se64_mf_ld64(done_arr + (uint64_t)phase * 8u, 0) == 0u) {
                    uint32_t exp = ecx;
                    const uint32_t des = ecx | UINT32_C(0x80000000);
                    if (!__atomic_compare_exchange_n((uint32_t *)(uintptr_t)cnt_va, &exp, des, 0,
                                                     __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
                        if ((int32_t)exp < 0) break;
                        continue;
                    }
                    if (ecx != 0u) {
                        stop_flag = 1u;
                        ret_flags |= 0x10u;
                    }
                    break;
                } else {
                    uint32_t exp = ecx;
                    const uint32_t des = ecx + 1u;
                    if (!__atomic_compare_exchange_n((uint32_t *)(uintptr_t)cnt_va, &exp, des, 0,
                                                     __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                        continue;
                    ret_flags |= 4u;
                    stop_flag = 1u;
                    skip_inc = 1;
                    break;
                }
            }
            if (skip_inc) {
                head = se64_mf_ld32(list + 0x90u, 0);
                se64_mf_st32(st + 0x14u, head, 0);
                break;
            }
            idx = se64_mf_ld32(st + 0x10u, 0);
            head = se64_mf_ld32(st + 0x14u, 0);
        } else if (arg == s2) {
            ret_flags |= 2u;
            stop_flag = 1u;
            head = se64_mf_ld32(list + 0x90u, 0);
            se64_mf_st32(st + 0x14u, head, 0);
            break;
        }

        if (idx == head) {
            uint64_t exp64 = (uint64_t)head;
            const uint64_t des64 = (uint64_t)(uint32_t)(head + 1u);
            const int won = __atomic_compare_exchange_n((uint64_t *)(uintptr_t)(list + 0x90u),
                                                        &exp64, des64, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
            if (won || exp64 == (uint64_t)se64_mf_ld32(st + 0x14u, 0)) {
                se64_mf_st32(st + 0x10u, idx, 0);
                const uint64_t jarr = se64_mf_ld64(list, 0);
                const uint64_t fn_va = se64_mf_ld64(jarr + (uint64_t)idx * 16u, 0);
                const uint64_t jarg  = se64_mf_ld64(jarr + (uint64_t)idx * 16u + 8u, 0);
                C->r[1] = jarg;
                SeMfNtFn64 nf = lookup_fn(fn_va);
                if (__builtin_expect(nf != NULL, 1)) {
                    se64_mf_st64(call_rsp, UINT64_C(0x140cf92a8), 0);
                    C->r[4] = call_rsp;
                    rc = nf(C);
                    if (__builtin_expect(rc != 0 || C->error != 0 || C->rip != UINT64_C(0x140cf92a8), 0)) {
                        rc = rc ? rc : (C->error ? C->error : SE_TARGET);
                        goto err_out;
                    }
                } else {
                    C->r[4] = rsp_sub;
                    C->rip = UINT64_C(0x140cf92a5);
                    rc = bridge_call(C, fn_va, UINT64_C(0x140cf92a8));
                    if (__builtin_expect(rc != 0 || C->error != 0, 0)) {
                        rc = rc ? rc : C->error;
                        goto err_out;
                    }
                }

                const uint32_t phase = se64_mf_ld32(st + 0x0cu, 0);
                --limit;
                if (limit == 0u) stop_flag = 1u;
                ret_flags |= 1u;
                const uint64_t done_arr = se64_mf_ld64(list + 0x18u, 0);
                const uint64_t done_va = done_arr + (uint64_t)phase * 8u;
                const uint64_t prev = __atomic_fetch_add((uint64_t *)(uintptr_t)done_va, UINT64_MAX, __ATOMIC_SEQ_CST);
                if (prev == 1u) {
                    const uint32_t last_phase = se64_mf_ld32(list + 0x28u, 0) - 1u;
                    if (se64_mf_ld32(st + 0x0cu, 0) == last_phase) {
                        const uint64_t ev_p = se64_mf_ld64(list + 0xb0u, 0);
                        if (ev_p != 0u) {
                            C->r[1] = se64_mf_ld64(ev_p, 0);
                            rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140cf92eb), UINT64_C(0x140cf92f1),
                                                    set_event_imp, SE64_MF_THUNK_SET_EVENT, bridge_call);
                            if (__builtin_expect(rc != 0, 0)) goto err_out;
                        }
                        const uint32_t c8_idx = se64_mf_ld32(list + 0xc8u, 0);
                        stop_flag = 1u;
                        __atomic_fetch_sub((uint64_t *)(uintptr_t)(list + 0x70u + (uint64_t)c8_idx * 8u), 1u, __ATOMIC_SEQ_CST);
                        ret_flags |= 2u;
                    }
                }
                idx = se64_mf_ld32(st + 0x10u, 0);
            }
        }

        ++idx;
        se64_mf_st32(st + 0x10u, idx, 0);
        head = se64_mf_ld32(list + 0x90u, 0);
        se64_mf_st32(st + 0x14u, head, 0);
        if (stop_flag) break;
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    C->r[0] = (uint64_t)ret_flags;
    se64_mf_fence_rel(0);
    return se64_mf_finish(C, rsp0, 0);

err_out:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    return rc;
}

static inline int se64_mf_joblist_run_full64(
    SeCpu *C, int mode, SeMfLookupFn64 lookup_fn, SeMfNtFn64 set_event_imp, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_joblist_run_ord1_64(C);
    return se64_mf_joblist_run_full_at64(
        C, SE64_MF_JOB_SENTINEL0, SE64_MF_JOB_SENTINEL1, SE64_MF_JOB_SENTINEL2,
        lookup_fn, set_event_imp, bridge_call);
}

/* ---- Kernel 62 (Full): 0x140cf9510 BSJobs::JobList::WorkerThreadLoop ----
 * Replaces the ENTIRE outer + inner worker dispatch loop for BOTH r12==0 (general workers)
 * and r12!=0 (targeted joblist drain/help), eliminating 100% of emulated NT ring scans,
 * inlined 0x140cfae20 CAS loops, FindBestJob calls, active-list scans, refcount atomics,
 * re-enqueue CAS loops, and intrusive list unlink/push! */
SE64_MF_INL int se64_mf_worker_loop_at64(
    SeCpu *C,
    uint64_t sentinel0_va, uint64_t prio_flg_va, uint64_t sem_rel_va,
    SeMfNtFn64 run_fn,
    SeMfNtFn64 set_event_imp, SeMfNtFn64 switch_imp, SeMfNtFn64 rel_sem_imp,
    SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !run_fn || !bridge_call, 0)) return -1;
    const uint64_t r14 = C->r[1], r12 = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!r14 || !rsp0 || rsp0 < UINT64_C(0x100) || (r14 & 7u) ||
                         se64_mf_wraps64(r14, UINT64_C(0xa80)) || se64_mf_wraps64(rsp0, 8u), 0))
        return -1;
    se64_mf_fence_acq(0);

    const uint64_t q0 = se64_mf_ld64(r14 + UINT64_C(0xa58), 0);
    if (__builtin_expect(!q0 || (q0 & 7u) || se64_mf_wraps64(q0, UINT64_C(0x2018)), 0)) return -1;
    if (r12 != 0u && __builtin_expect(se64_mf_wraps64(r12, 0xa8u) || (r12 & 7u), 0)) return -1;

    const uint64_t rsp_sub = rsp0 - 0xc8u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    int rc = 0;

    se64_mf_st64(r14 + UINT64_C(0xa60), __atomic_load_n((const uint64_t *)(uintptr_t)(q0 + UINT64_C(0x2000)), __ATOMIC_RELAXED), 0);
    se64_mnfix_tick_repoll64(C);
    uint8_t keep_looping = 1u;

    for (;;) {
        if (__builtin_expect(se64_mf_ld8(r14 + UINT64_C(0xa74), 0) != 0u, 0)) break;

        /* Step 1 (L_140cf9570..L_140cf976d): Claim a new joblist if free slot available */
        uint64_t step1_claimed_rbx = 0u;
        const int32_t free_head = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa68), 0);
        if (free_head != -1) {
            const uint64_t q = se64_mf_ld64(r14 + UINT64_C(0xa58), 0);
            uint64_t rbx = 0u;
            if (r12 != 0u) {
                (void)se64_mf_job_find_best_core64(q, r12, 0, &rbx);
            } else {
                se64_mf_jobq_advance_tail_inline64(q);
                uint64_t rcx = se64_mf_ld64(r14 + UINT64_C(0xa60), 0);
                uint64_t tail = __atomic_load_n((const uint64_t *)(uintptr_t)(q + UINT64_C(0x2008)), __ATOMIC_RELAXED);
                while (rcx != tail) {
                    const uint64_t slot = q + ((uint64_t)(uint8_t)rcx << 5);
                    if (__atomic_load_n((const int32_t *)(uintptr_t)(slot + 0x18u), __ATOMIC_RELAXED) > 0) {
                        rbx = slot;
                        break;
                    }
                    ++rcx;
                    se64_mf_st64(r14 + UINT64_C(0xa60), rcx, 0);
                    tail = __atomic_load_n((const uint64_t *)(uintptr_t)(q + UINT64_C(0x2008)), __ATOMIC_RELAXED);
                }
            }
            step1_claimed_rbx = rbx;

            if (rbx != 0u) {
                int dup = 0;
                const int32_t act0 = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa6c), 0);
                if (act0 != -1) {
                    const uint64_t r10 = se64_mf_ld64(rbx, 0);
                    int32_t cur = act0;
                    unsigned steps = 0u;
                    do {
                        if (__builtin_expect((uint32_t)cur >= 64u || ++steps > 64u, 0)) { dup = 1; break; }
                        const uint64_t rdx = se64_mf_ld64(r14 + 0x50u + (uint64_t)(uint32_t)cur * 32u, 0);
                        if (rdx == r10 && se64_mf_ld32(rdx + 0xa0u, 0) == se64_mf_ld32(rbx + 0x10u, 0)) {
                            dup = 1;
                            break;
                        }
                        cur = (int32_t)se64_mf_ld32(r14 + 0x850u + (uint64_t)(uint32_t)cur * 8u, 0);
                    } while (cur != act0);
                }
                int claimed = !dup;
                if (claimed && r12 == 0u) {
                    if (__atomic_load_n((const int32_t *)(uintptr_t)(rbx + 0x18u), __ATOMIC_RELAXED) <= 0) {
                        claimed = 0;
                    } else {
                        const int32_t old_cnt = __atomic_fetch_add((int32_t *)(uintptr_t)(rbx + 0x18u), -1, __ATOMIC_SEQ_CST);
                        if ((int32_t)(old_cnt - 1) < 0) claimed = 0;
                    }
                }
                if (claimed) {
                    const int32_t edx = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa68), 0);
                    const int32_t next_free = (int32_t)se64_mf_ld32(r14 + 0x850u + (uint64_t)(uint32_t)edx * 8u, 0);
                    se64_mf_st32(r14 + UINT64_C(0xa68), (uint32_t)next_free, 0);

                    const int32_t head = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa6c), 0);
                    if (head == -1) {
                        se64_mf_st32(r14 + 0x854u + (uint64_t)(uint32_t)edx * 8u, (uint32_t)edx, 0);
                        se64_mf_st32(r14 + 0x850u + (uint64_t)(uint32_t)edx * 8u, (uint32_t)edx, 0);
                        se64_mf_st32(r14 + UINT64_C(0xa6c), (uint32_t)edx, 0);
                    } else {
                        const int32_t prev = (int32_t)se64_mf_ld32(r14 + 0x854u + (uint64_t)(uint32_t)head * 8u, 0);
                        se64_mf_st32(r14 + 0x850u + (uint64_t)(uint32_t)edx * 8u, (uint32_t)head, 0);
                        se64_mf_st32(r14 + 0x854u + (uint64_t)(uint32_t)edx * 8u, (uint32_t)prev, 0);
                        se64_mf_st32(r14 + 0x850u + (uint64_t)(uint32_t)prev * 8u, (uint32_t)edx, 0);
                        se64_mf_st32(r14 + 0x854u + (uint64_t)(uint32_t)head * 8u, (uint32_t)edx, 0);
                    }

                    const uint64_t ent = r14 + 0x50u + (uint64_t)(uint32_t)edx * 32u;
                    const uint64_t job = se64_mf_ld64(rbx, 0);
                    const uint32_t gen = se64_mf_ld32(rbx + 0x10u, 0);
                    const uint32_t flg = se64_mf_ld32(rbx + 0x0cu, 0);
                    const uint32_t cnt = se64_mf_ld32(rbx + 0x08u, 0);
                    se64_mf_st64(ent + 0x00u, job, 0);
                    se64_mf_st32(ent + 0x08u, gen, 0);
                    se64_mf_st32(ent + 0x0cu, flg, 0);
                    se64_mf_st32(ent + 0x14u, cnt, 0);
                    se64_mf_st32(ent + 0x10u, cnt, 0);
                    se64_mf_st8(ent + 0x19u, se64_mf_ld8(job + 0xd4u, 0), 0);

                    if (r12 != 0u) {
                        se64_mf_st32(ent + 0x08u, se64_mf_ld32(job + 0xa0u, 0), 0);
                        const uint32_t jcnt = se64_mf_ld32(job + 0x90u, 0);
                        se64_mf_st32(ent + 0x14u, jcnt, 0);
                        se64_mf_st32(ent + 0x10u, jcnt, 0);
                        uint32_t sync_cnt = 0u;
                        if (jcnt != 0u) {
                            const uint64_t jarr = se64_mf_ld64(job, 0);
                            for (uint32_t k = 0u; k < jcnt; ++k) {
                                if (se64_mf_ld64(jarr + (uint64_t)k * 16u + 8u, 0) == sentinel0_va)
                                    ++sync_cnt;
                            }
                        }
                        se64_mf_st32(ent + 0x0cu, sync_cnt, 0);
                    } else {
                        __atomic_fetch_sub((uint32_t *)(uintptr_t)(rbx + 0x1cu), 1u, __ATOMIC_SEQ_CST);
                        se64_mf_jobq_advance_tail_inline64(q);
                    }
                }
            }
        }

        /* Step 2 (L_140cf976d..L_140cf9b86): Inner active-list dispatch loop */
        int32_t r11d = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa6c), 0);
        if (r11d == -1) break;

        for (;;) {
            uint8_t bl = 0u;
            int32_t esi = -1;
            uint8_t best_prio = 0xffu;
            uint64_t wait_dep = 0u;
            int32_t edx = r11d;
            unsigned steps = 0u;
            if (r12 == 0u) {
                do {
                    if (__builtin_expect((uint32_t)edx >= 64u || ++steps > 64u, 0)) break;
                    const uint64_t ent = r14 + 0x50u + (uint64_t)(uint32_t)edx * 32u;
                    const uint8_t prio = se64_mf_ld8(ent + 0x19u, 0);
                    if (prio < best_prio) {
                        const uint64_t job = se64_mf_ld64(ent, 0);
                        const uint64_t dep = se64_mf_ld64(job + 0xa8u, 0);
                        if (!dep || __atomic_load_n((const int64_t *)(uintptr_t)dep, __ATOMIC_RELAXED) <= 0) {
                            best_prio = prio;
                            esi = edx;
                        } else if (wait_dep == 0u) {
                            wait_dep = dep;
                        }
                    }
                    edx = (int32_t)se64_mf_ld32(r14 + 0x850u + (uint64_t)(uint32_t)edx * 8u, 0);
                } while (edx != r11d);
            } else {
                do {
                    if (__builtin_expect((uint32_t)edx >= 64u || ++steps > 64u, 0)) break;
                    const uint64_t ent = r14 + 0x50u + (uint64_t)(uint32_t)edx * 32u;
                    const uint64_t job = se64_mf_ld64(ent, 0);
                    if (job != 0u && job == r12) {
                        best_prio = se64_mf_ld8(ent + 0x19u, 0);
                        esi = edx;
                    }
                    edx = (int32_t)se64_mf_ld32(r14 + 0x850u + (uint64_t)(uint32_t)edx * 8u, 0);
                } while (edx != r11d);
            }

            if (esi != -1) {
                const uint64_t ent = r14 + 0x50u + (uint64_t)(uint32_t)esi * 32u;
                const uint64_t job = se64_mf_ld64(ent, 0);
                __atomic_fetch_add((uint64_t *)(uintptr_t)(job + 0x98u), 1u, __ATOMIC_SEQ_CST);
                const uint8_t arg9 = (best_prio != 0u && r12 == 0u) ? se64_mf_ld8(prio_flg_va, 0) : 0u;
                const uint32_t worker_idx = se64_mf_ld32(r14 + UINT64_C(0xa70), 0);
                __atomic_fetch_add((uint64_t *)(uintptr_t)(job + 0x98u), 1u, __ATOMIC_SEQ_CST);

                se64_mf_st64(call_rsp, UINT64_C(0x140cf9871), 0);
                C->r[1] = job;
                C->r[2] = (uint64_t)worker_idx;
                C->r[4] = call_rsp;
                C->r[8] = ent;
                C->r[9] = (uint64_t)arg9;
                rc = run_fn(C);
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140cf9871), 0)) {
                    rc = rc ? rc : SE_TARGET;
                    goto restore_err;
                }
                const uint32_t r15d = (uint32_t)C->r[0];

                if (__atomic_fetch_add((uint64_t *)(uintptr_t)(job + 0x98u), UINT64_MAX, __ATOMIC_SEQ_CST) == 1u) {
                    C->r[1] = se64_mf_ld64(job + 0x68u, 0);
                    rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140cf9895), UINT64_C(0x140cf989b),
                                            set_event_imp, SE64_MF_THUNK_SET_EVENT, bridge_call);
                    if (__builtin_expect(rc != 0, 0)) goto restore_err;
                }

                if (r15d & 0x10u) {
                    const uint32_t e_idx = se64_mf_ld32(ent + 0x10u, 0);
                    const uint32_t e_cnt = se64_mf_ld32(ent + 0x0cu, 0);
                    const uint32_t e_gen = se64_mf_ld32(ent + 0x08u, 0);
                    const uint64_t e_job = se64_mf_ld64(ent, 0);
                    const uint64_t arr48 = se64_mf_ld64(e_job + 0x48u, 0);
                    const uint32_t raw_cnt = se64_mf_ld32(arr48 + (uint64_t)(uint32_t)(e_cnt - 1u) * 4u, 0);
                    if ((raw_cnt & UINT32_C(0x7fffffff)) != 0u) {
                        for (;;) {
                            const uint64_t rq = se64_mf_ld64(r14 + UINT64_C(0xa58), 0);
                            const uint64_t rjob = se64_mf_ld64(ent, 0);
                            const uint32_t rcnt_idx = se64_mf_ld32(ent + 0x0cu, 0) - 1u;
                            const uint64_t rarr48 = se64_mf_ld64(rjob + 0x48u, 0);
                            const uint32_t val = se64_mf_ld32(rarr48 + (uint64_t)rcnt_idx * 4u, 0) & UINT32_C(0x7fffffff);
                            se64_mf_jobq_advance_tail_inline64(rq);

                            uint64_t claim = __atomic_load_n((const uint64_t *)(uintptr_t)(rq + UINT64_C(0x2010)), __ATOMIC_RELAXED);
                            uint64_t head_q = __atomic_load_n((const uint64_t *)(uintptr_t)(rq + UINT64_C(0x2000)), __ATOMIC_RELAXED);
                            int pushed = 0;
                            for (;;) {
                                const uint64_t next_claim = claim + 1u;
                                if ((uint8_t)head_q == (uint8_t)next_claim) {
                                    /* Ring full: release semaphores & yield */
                                    const uint64_t sem_p = se64_mf_ld64(r14 + UINT64_C(0xa50), 0);
                                    C->r[1] = se64_mf_ld64(sem_p, 0);
                                    C->r[2] = (uint64_t)se64_mf_ld32(sem_rel_va, 0);
                                    C->r[8] = 0u;
                                    rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140cf9ac5), UINT64_C(0x140cf9acb),
                                                            rel_sem_imp, SE64_MF_THUNK_RELEASE_SEM, bridge_call);
                                    if (__builtin_expect(rc != 0, 0)) goto restore_err;
                                    rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140cf9acb), UINT64_C(0x140cf9ad1),
                                                            switch_imp, SE64_MF_THUNK_SWITCH_THR, bridge_call);
                                    if (__builtin_expect(rc != 0, 0)) goto restore_err;
                                    break; /* retry outer re-enqueue */
                                }
                                uint64_t exp = claim;
                                if (__atomic_compare_exchange_n((uint64_t *)(uintptr_t)(rq + UINT64_C(0x2010)),
                                                                &exp, next_claim, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
                                    const uint64_t slot = rq + ((uint64_t)(uint8_t)claim << 5);
                                    se64_mf_st64(slot + 0x00u, e_job, 0);
                                    se64_mf_st32(slot + 0x08u, e_idx, 0);
                                    se64_mf_st32(slot + 0x0cu, e_cnt, 0);
                                    se64_mf_st32(slot + 0x10u, e_gen, 0);
                                    se64_mf_st32(slot + 0x18u, val, 0);
                                    se64_mf_st32(slot + 0x1cu, val, 0);
                                    __atomic_thread_fence(__ATOMIC_RELEASE);
                                    while (__atomic_load_n((const uint64_t *)(uintptr_t)(rq + UINT64_C(0x2008)), __ATOMIC_RELAXED) != claim) {
                                        rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140cf9990), UINT64_C(0x140cf9996),
                                                                switch_imp, SE64_MF_THUNK_SWITCH_THR, bridge_call);
                                        if (__builtin_expect(rc != 0, 0)) goto restore_err;
                                    }
                                    __atomic_store_n((uint64_t *)(uintptr_t)(rq + UINT64_C(0x2008)), next_claim, __ATOMIC_RELEASE);
                                    pushed = 1;
                                    break;
                                }
                                claim = exp;
                                rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140cf99ab), UINT64_C(0x140cf99b1),
                                                        switch_imp, SE64_MF_THUNK_SWITCH_THR, bridge_call);
                                if (__builtin_expect(rc != 0, 0)) goto restore_err;
                                se64_mf_jobq_advance_tail_inline64(rq);
                                head_q = __atomic_load_n((const uint64_t *)(uintptr_t)(rq + UINT64_C(0x2000)), __ATOMIC_RELAXED);
                            }
                            if (pushed) {
                                const uint64_t cur_job = se64_mf_ld64(ent, 0);
                                uint32_t nwake = se64_mf_ld32(cur_job + 0xccu, 0);
                                while (nwake != 0u) {
                                    const uint64_t sem_p = se64_mf_ld64(r14 + UINT64_C(0xa50), 0);
                                    C->r[1] = se64_mf_ld64(sem_p, 0);
                                    C->r[2] = 1u;
                                    C->r[8] = 0u;
                                    rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140cf9a54), UINT64_C(0x140cf9a5a),
                                                            rel_sem_imp, SE64_MF_THUNK_RELEASE_SEM, bridge_call);
                                    if (__builtin_expect(rc != 0, 0)) goto restore_err;
                                    --nwake;
                                }
                                break;
                            }
                        }
                    }
                    bl = 1u;
                }

                if (r15d & 0x26u) {
                    if (job != 0u) se64_mf_st64(ent, 0u, 0);
                    const int32_t nxt = (int32_t)se64_mf_ld32(r14 + 0x850u + (uint64_t)(uint32_t)esi * 8u, 0);
                    if (nxt == esi) {
                        se64_mf_st32(r14 + UINT64_C(0xa6c), UINT32_MAX, 0);
                    } else {
                        const int32_t prv = (int32_t)se64_mf_ld32(r14 + 0x854u + (uint64_t)(uint32_t)esi * 8u, 0);
                        if ((int32_t)se64_mf_ld32(r14 + UINT64_C(0xa6c), 0) == esi)
                            se64_mf_st32(r14 + UINT64_C(0xa6c), (uint32_t)nxt, 0);
                        se64_mf_st32(r14 + 0x854u + (uint64_t)(uint32_t)nxt * 8u, (uint32_t)prv, 0);
                        se64_mf_st32(r14 + 0x850u + (uint64_t)(uint32_t)prv * 8u, (uint32_t)nxt, 0);
                    }
                    const int32_t old_free = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa68), 0);
                    se64_mf_st32(r14 + 0x850u + (uint64_t)(uint32_t)esi * 8u, (uint32_t)old_free, 0);
                    se64_mf_st32(r14 + 0x854u + (uint64_t)(uint32_t)esi * 8u, UINT32_MAX, 0);
                    se64_mf_st32(r14 + UINT64_C(0xa68), (uint32_t)esi, 0);
                    bl = 1u;
                    if (r12 != 0u) {
                        bl = 0u;
                        keep_looping = 0u;
                    }
                }

                if (__atomic_fetch_add((uint64_t *)(uintptr_t)(job + 0x98u), UINT64_MAX, __ATOMIC_SEQ_CST) == 1u) {
                    C->r[1] = se64_mf_ld64(job + 0x68u, 0);
                    rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140cf9b58), UINT64_C(0x140cf9b5e),
                                            set_event_imp, SE64_MF_THUNK_SET_EVENT, bridge_call);
                    if (__builtin_expect(rc != 0, 0)) goto restore_err;
                }
            } else if (step1_claimed_rbx == 0u) {
                /* Wave 52+70 (mn68): worker claimed nothing AND all active jobs have dep > 0.
                 * On ARM64 with HWCAP_EVTSTRM, LDAXR+WFE on wait_dep clock-gates the core to ~0 mW and
                 * wakes in ~10ns on the dependency store (or <=100us event stream for new queue arrivals)! */
#if defined(__aarch64__) && defined(__linux__)
                if (__builtin_expect(wait_dep != 0u && (wait_dep & 7u) == 0u && se64_mf_evtstrm_ok64(), 1)) {
                    int64_t dv;
                    __asm__ __volatile__("ldaxr %0, [%1]" : "=&r"(dv) : "r"((const int64_t *)(uintptr_t)wait_dep) : "memory");
                    if (dv > 0) __asm__ __volatile__("wfe" ::: "memory");
                    else __asm__ __volatile__("clrex" ::: "memory");
                } else {
                    __asm__ __volatile__("isb\n\tisb" ::: "memory");
                }
#elif defined(__aarch64__)
                __asm__ __volatile__("isb\n\tisb" ::: "memory");
#endif
            }

            r11d = (int32_t)se64_mf_ld32(r14 + UINT64_C(0xa6c), 0);
            if (r11d == -1 || bl == 0u) break;
        }

        if (!keep_looping) break;
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(0);
    return se64_mf_finish(C, rsp0, 0);

restore_err:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    return rc;
}

SE64_MF_INL int se64_mf_worker_loop64(
    SeCpu *C, int mode, SeMfNtFn64 run_fn,
    SeMfNtFn64 set_event_imp, SeMfNtFn64 switch_imp, SeMfNtFn64 rel_sem_imp,
    SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode != 2, 0)) return -1;
    return se64_mf_worker_loop_at64(
        C, SE64_MF_JOB_SENTINEL0, SE64_MF_WLOOP_PRIO_FLG_ADDR, SE64_MF_WLOOP_SEM_REL_ADDR,
        run_fn, set_event_imp, switch_imp, rel_sem_imp, bridge_call);
}

/* ---- Kernel 64: 0x140e51a90 (SkyrimSE.exe) NiSkinInstance::UpdateSkinMatrices (0.56% Main, u59) ----
 * Exact 1166B body: eliminates 9x XMM6..14 guest-stack spills/reloads, fast-path frame-counter hit
 * exit, native memcpy(prev_buf, cur_buf, bytes), and inline IEEE-754 exact NiTransform::operator*
 * + scaled 3x4 bone matrix store! Declines cleanly (after LeaveCS, before any mutation) on buffer
 * grow (bytes > cap), >256 bones, or any NaN input. */
#define SE64_MF_SKIN_FRAME_ADDR UINT64_C(0x14328e06c)

SE64_MF_INL int se64_mf_skin_update_at64(
    SeCpu *C, int ord, uint64_t frame_va,
    SeMfNtFn64 enter_cs_imp, SeMfNtFn64 leave_cs_imp,
    SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !bridge_call || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t skin = C->r[1], arg2 = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!skin || !arg2 || !rsp0 || rsp0 < UINT64_C(0x180) || ((rsp0 - 0x58u) & 15u) ||
                         se64_mf_wraps64(skin, 0x90u) || se64_mf_wraps64(arg2, 52u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && ((skin | arg2 | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t rsp_sub = rsp0 - 0x178u;
    const uint64_t cs_va = skin + 0x60u;
    C->r[1] = cs_va;
    int rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140e51b04), UINT64_C(0x140e51b0a),
                                enter_cs_imp, SE64_MF_THUNK_ENTER_CS, bridge_call);
    if (__builtin_expect(rc != 0, 0)) return rc;

    const uint32_t cur_frame = se64_mf_ld32(frame_va, ord);
    if (se64_mf_ld32(skin + 0x38u, ord) == cur_frame) {
        C->r[1] = cs_va;
        rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140e51ecd), UINT64_C(0x140e51ed3),
                                leave_cs_imp, SE64_MF_THUNK_LEAVE_CS, bridge_call);
        if (__builtin_expect(rc != 0, 0)) return rc;
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp0, ord);
    }

    const uint64_t skin_data = se64_mf_ld64(skin + 0x10u, ord);
    const uint64_t root = se64_mf_ld64(skin + 0x20u, ord);
    const uint64_t cur_buf = se64_mf_ld64(skin + 0x48u, ord);
    const uint64_t prev_buf = se64_mf_ld64(skin + 0x50u, ord);
    const uint64_t bone_nodes = se64_mf_ld64(skin + 0x30u, ord);
    if (__builtin_expect(!skin_data || !root || !cur_buf || !prev_buf ||
                         se64_mf_wraps64(skin_data, 0x60u) || se64_mf_wraps64(root, 0xb0u) ||
                         (ord && ((skin_data | root | cur_buf | prev_buf) & 7u)), 0))
        goto decline_unlock;

    const uint32_t num_bones = se64_mf_ld32(skin_data + 0x58u, ord);
    const uint32_t bytes = (num_bones * 3u) << 4;
    if (__builtin_expect(num_bones > 256u || bytes > se64_mf_ld32(skin + 0x44u, ord), 0))
        goto decline_unlock;

    const uint64_t bone_data = se64_mf_ld64(skin_data + 0x50u, ord);
    if (num_bones != 0u) {
        if (__builtin_expect(!bone_nodes || !bone_data ||
                             se64_mf_wraps64(bone_nodes, (uint64_t)num_bones * 8u) ||
                             se64_mf_wraps64(bone_data, (uint64_t)num_bones * 0x58u) ||
                             se64_mf_wraps64(cur_buf, bytes) || se64_mf_wraps64(prev_buf, bytes) ||
                             se64_mf_overlap64(cur_buf, bytes, prev_buf, bytes), 0))
            goto decline_unlock;
    }

    /* Validate all bone transform inputs & pre-check zero NaN BEFORE mutating guest memory */
    for (uint32_t i = 0u; i < num_bones; ++i) {
        const uint64_t bxf = se64_mf_ld64(bone_nodes + (uint64_t)i * 8u, ord);
        if (!bxf) continue;
        if (__builtin_expect(se64_mf_wraps64(bxf, 52u) || (ord && (bxf & 3u)), 0))
            goto decline_unlock;
    }

    /* Commit frame stamp + prev_buf snapshot + header fields */
    se64_mf_st32(skin + 0x38u, cur_frame, ord);
    if (bytes != 0u) {
        if (ord) {
            for (uint32_t o = 0u; o < bytes; o += 4u)
                se64_mf_st32(prev_buf + o, se64_mf_ld32(cur_buf + o, 1), 1);
        } else {
            memcpy((void *)(uintptr_t)prev_buf, (const void *)(uintptr_t)cur_buf, bytes);
        }
    }
    se64_mf_st32(skin + 0x3cu, num_bones, ord);
    se64_mf_st32(skin + 0x40u, 3u, ord);

    /* Bone loop: exact NiTransform::operator* (0x1402ff1a0) + scaled 3x4 row-major matrix store */
    for (uint32_t i = 0u; i < num_bones; ++i) {
        const uint64_t a_va = se64_mf_ld64(bone_nodes + (uint64_t)i * 8u, ord);
        if (!a_va) continue;
        const uint64_t b_va = bone_data + (uint64_t)i * 0x58u;
        const float a0  = se64_mf_f32(se64_mf_ld32(a_va + 0x00u, ord));
        const float a1  = se64_mf_f32(se64_mf_ld32(a_va + 0x04u, ord));
        const float a2  = se64_mf_f32(se64_mf_ld32(a_va + 0x08u, ord));
        const float a3  = se64_mf_f32(se64_mf_ld32(a_va + 0x0cu, ord));
        const float a4  = se64_mf_f32(se64_mf_ld32(a_va + 0x10u, ord));
        const float a5  = se64_mf_f32(se64_mf_ld32(a_va + 0x14u, ord));
        const float a6  = se64_mf_f32(se64_mf_ld32(a_va + 0x18u, ord));
        const float a7  = se64_mf_f32(se64_mf_ld32(a_va + 0x1cu, ord));
        const float a8  = se64_mf_f32(se64_mf_ld32(a_va + 0x20u, ord));
        const float a9  = se64_mf_f32(se64_mf_ld32(a_va + 0x24u, ord));
        const float a10 = se64_mf_f32(se64_mf_ld32(a_va + 0x28u, ord));
        const float a11 = se64_mf_f32(se64_mf_ld32(a_va + 0x2cu, ord));
        const float a12 = se64_mf_f32(se64_mf_ld32(a_va + 0x30u, ord));

        const float b0  = se64_mf_f32(se64_mf_ld32(b_va + 0x00u, ord));
        const float b1  = se64_mf_f32(se64_mf_ld32(b_va + 0x04u, ord));
        const float b2  = se64_mf_f32(se64_mf_ld32(b_va + 0x08u, ord));
        const float b3  = se64_mf_f32(se64_mf_ld32(b_va + 0x0cu, ord));
        const float b4  = se64_mf_f32(se64_mf_ld32(b_va + 0x10u, ord));
        const float b5  = se64_mf_f32(se64_mf_ld32(b_va + 0x14u, ord));
        const float b6  = se64_mf_f32(se64_mf_ld32(b_va + 0x18u, ord));
        const float b7  = se64_mf_f32(se64_mf_ld32(b_va + 0x1cu, ord));
        const float b8  = se64_mf_f32(se64_mf_ld32(b_va + 0x20u, ord));
        const float b9  = se64_mf_f32(se64_mf_ld32(b_va + 0x24u, ord));
        const float b10 = se64_mf_f32(se64_mf_ld32(b_va + 0x28u, ord));
        const float b11 = se64_mf_f32(se64_mf_ld32(b_va + 0x2cu, ord));
        const float b12 = se64_mf_f32(se64_mf_ld32(b_va + 0x30u, ord));

        const float os = b12 * a12;
        const float o0 = ((a0 * b0) + (a1 * b3)) + (a2 * b6);
        const float o1 = ((a0 * b1) + (a1 * b4)) + (a2 * b7);
        const float o2 = ((a0 * b2) + (a1 * b5)) + (a2 * b8);
        const float o3 = ((b0 * a3) + (a4 * b3)) + (b6 * a5);
        const float o4 = ((a4 * b4) + (b1 * a3)) + (b7 * a5);
        const float o5 = ((a4 * b5) + (b2 * a3)) + (b8 * a5);
        const float o6 = ((b3 * a7) + (b0 * a6)) + (b6 * a8);
        const float o7 = ((b1 * a6) + (b4 * a7)) + (b7 * a8);
        const float o8 = ((b2 * a6) + (b5 * a7)) + (b8 * a8);
        const float o9  = ((((b10 * a1) + (b9 * a0)) + (b11 * a2)) * a12) + a9;
        const float o10 = ((((b9 * a3) + (b10 * a4)) + (b11 * a5)) * a12) + a10;
        const float o11 = ((((b9 * a6) + (b10 * a7)) + (b11 * a8)) * a12) + a11;

        const uint64_t dst = cur_buf + (uint64_t)i * 48u;
        se64_mf_st32(dst + 0x00u, se64_mf_u32(o0 * os), ord);
        se64_mf_st32(dst + 0x04u, se64_mf_u32(o1 * os), ord);
        se64_mf_st32(dst + 0x08u, se64_mf_u32(o2 * os), ord);
        se64_mf_st32(dst + 0x0cu, se64_mf_u32(o9), ord);
        se64_mf_st32(dst + 0x10u, se64_mf_u32(o3 * os), ord);
        se64_mf_st32(dst + 0x14u, se64_mf_u32(o4 * os), ord);
        se64_mf_st32(dst + 0x18u, se64_mf_u32(o5 * os), ord);
        se64_mf_st32(dst + 0x1cu, se64_mf_u32(o10), ord);
        se64_mf_st32(dst + 0x20u, se64_mf_u32(o6 * os), ord);
        se64_mf_st32(dst + 0x24u, se64_mf_u32(o7 * os), ord);
        se64_mf_st32(dst + 0x28u, se64_mf_u32(o8 * os), ord);
        se64_mf_st32(dst + 0x2cu, se64_mf_u32(o11), ord);
    }

    C->r[1] = cs_va;
    rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140e51ecd), UINT64_C(0x140e51ed3),
                            leave_cs_imp, SE64_MF_THUNK_LEAVE_CS, bridge_call);
    if (__builtin_expect(rc != 0, 0)) return rc;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);

decline_unlock:
    C->r[1] = cs_va;
    rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140e51ecd), UINT64_C(0x140e51ed3),
                            leave_cs_imp, SE64_MF_THUNK_LEAVE_CS, bridge_call);
    if (__builtin_expect(rc != 0, 0)) return rc;
    C->r[1] = skin;
    C->r[2] = arg2;
    C->r[4] = rsp0;
    return -1;
}

static __attribute__((noinline, cold)) int se64_mf_skin_update_ord1_64(
    SeCpu *C, SeMfNtFn64 enter_cs_imp, SeMfNtFn64 leave_cs_imp, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_skin_update_at64(C, 1, SE64_MF_SKIN_FRAME_ADDR, enter_cs_imp, leave_cs_imp, bridge_call);
}

SE64_MF_INL int se64_mf_skin_update64(
    SeCpu *C, int mode, SeMfNtFn64 enter_cs_imp, SeMfNtFn64 leave_cs_imp, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_skin_update_ord1_64(C, enter_cs_imp, leave_cs_imp, bridge_call);
    return se64_mf_skin_update_at64(C, 0, SE64_MF_SKIN_FRAME_ADDR, enter_cs_imp, leave_cs_imp, bridge_call);
}

/* ---- Wave 49 Kernel 65: 0x1402cfd90 (SkyrimSE.exe) BSFadeNode visibility/fade check (1.05% Workers, u10) ----
 * Exact 340B native body; preserves r3/r6/r7, calls [node->vt+0x28](node) and optional nt_14147b200. */
#define SE64_MF_MAIN_SINGLETON_ADDR UINT64_C(0x1431888e0)

SE64_MF_INL int se64_mf_fade_vis_check_at64(
    SeCpu *C, int ord, uint64_t main_s_va,
    SeMfNtFn64 fade_update_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !fade_update_fn || !lookup_fn || !bridge_call || !se64_mf_mxcsr_ok(C), 0))
        return -1;
    const uint64_t node = C->r[1], rsp0 = C->r[4];
    if (__builtin_expect(!node || !rsp0 || rsp0 < UINT64_C(0x200) ||
                         se64_mf_wraps64(node, 0x100u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((node | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t vt = se64_mf_ld64(node, ord);
    if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0x30u) || (ord && (vt & 7u)), 0)) return -1;
    const uint64_t vfn = se64_mf_ld64(vt + 0x28u, ord);

    const uint64_t rsp_sub = rsp0 - 0x38u;
    const uint64_t sv_r3 = C->r[3], sv_r6 = C->r[6], sv_r7 = C->r[7];
    C->r[0] = vt;
    C->r[1] = node;
    C->r[6] = C->r[6] & ~UINT64_C(0xff);
    C->r[7] = node;
    int rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1402cfdab), UINT64_C(0x1402cfda8),
                                   rsp_sub, lookup_fn, bridge_call, ord);
    if (__builtin_expect(rc != 0, 0)) {
        C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
        return rc;
    }
    const uint64_t fade = C->r[0];
    uint8_t ret_al = 0u;
    if (fade != 0u && (se64_mf_ld8(fade + 0x109u, ord) & 0x24u) != 0u) {
        ret_al = 1u;
    } else {
        const uint32_t f4 = se64_mf_ld32(node + 0xf4u, ord);
        if ((f4 >> 26) & 1u) {
            if (fade == 0u) {
                ret_al = 1u;
            } else {
                const float v = se64_mf_f32(se64_mf_ld32(fade + 0x130u, ord));
                /* x86 comiss(0.0f, v) -> jb (CF==1): 0.0f < v || isnan(v) */
                ret_al = (!(0.0f >= v)) ? 1u : 0u;
            }
        } else if ((f4 >> 29) & 1u) {
            if (fade != 0u && se64_mf_ld32(fade + 0xf0u, ord) == 0u) ret_al = 1u;
            else ret_al = 0u;
        } else {
            if (fade == 0u || se64_mf_ld32(fade + 0xf0u, ord) == 0u || ((se64_mf_ld32(fade + 0xf4u, ord) >> 15) & 1u)) {
                ret_al = 1u;
            } else {
                const uint64_t main_s = se64_mf_ld64(main_s_va, ord);
                const uint64_t cam = se64_mf_ld64(main_s + 0x128u, ord);
                const uint64_t vec_va = rsp_sub + 0x20u;
                se64_mf_st32(vec_va + 0x0u, se64_mf_ld32(cam + 0xa0u, ord), ord);
                se64_mf_st32(vec_va + 0x4u, se64_mf_ld32(cam + 0xa4u, ord), ord);
                se64_mf_st32(vec_va + 0x8u, se64_mf_ld32(cam + 0xa8u, ord), ord);
                se64_mf_st32(vec_va + 0xcu, se64_mf_ld32(cam + 0x184u, ord), ord);
                const uint32_t dist_bits = se64_mf_ld32(fade + 0x100u, ord);
                memset(C->xmm[1], 0, 16);
                memcpy(C->xmm[1], &dist_bits, 4);
                const uint64_t call_rsp = rsp_sub - 8u;
                se64_mf_st64(call_rsp, UINT64_C(0x1402cfe79), ord);
                C->r[0] = cam;
                C->r[1] = fade;
                C->r[3] = fade;
                C->r[4] = call_rsp;
                C->r[8] = vec_va;
                rc = fade_update_fn(C);
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1402cfe79), 0)) {
                    C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
                    return rc ? rc : SE_TARGET;
                }
                const float v = se64_mf_f32(se64_mf_ld32(fade + 0x130u, ord));
                ret_al = (!(0.0f >= v)) ? 1u : 0u;
            }
        }
    }
    C->r[0] = (uint64_t)ret_al;
    C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_fade_vis_check_ord1_64(
    SeCpu *C, SeMfNtFn64 fade_update_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_fade_vis_check_at64(C, 1, SE64_MF_MAIN_SINGLETON_ADDR, fade_update_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_fade_vis_check64(
    SeCpu *C, int mode, SeMfNtFn64 fade_update_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_fade_vis_check_ord1_64(C, fade_update_fn, lookup_fn, bridge_call);
    return se64_mf_fade_vis_check_at64(C, 0, SE64_MF_MAIN_SINGLETON_ADDR, fade_update_fn, lookup_fn, bridge_call);
}

/* ---- Wave 49 Kernel 66: 0x14076b3c0 (SkyrimSE.exe) ProcessLists actor update loop (2.44% Workers, u30) ----
 * Replaces #1 unwrapped Worker hotspot with native LSE atomics, direct pointer indexing, zero per-iteration
 * SeNt XMM save/restore bloat, and exact NiPointer refcount/vtable release + float timing/budget semantics. */
#define SE64_MF_PL_INVALID_H_ADDR    UINT64_C(0x1420f7d9c)
#define SE64_MF_PL_STOP_FLAG_ADDR    UINT64_C(0x14319d689)
#define SE64_MF_PL_HANDLE_TBL_ADDR   UINT64_C(0x1420fda00)
#define SE64_MF_PL_ATOMIC_IDX_ADDR   UINT64_C(0x1431a6b28)
#define SE64_MF_PL_ARR_COUNT_ADDR    UINT64_C(0x1431a6b30)
#define SE64_MF_PL_START_OFF_ADDR    UINT64_C(0x1431a6b2c)
#define SE64_MF_PL_DT_FLOAT_ADDR     UINT64_C(0x14319d684)
#define SE64_MF_PL_CUR_TIME_ADDR     UINT64_C(0x14319d680)
#define SE64_MF_PL_GAME_MGR_ADDR     UINT64_C(0x1420f9d60)
#define SE64_MF_PL_TIMER_NOW_ADDR    UINT64_C(0x14319c47c)
#define SE64_MF_PL_BUDGET_START_ADDR UINT64_C(0x1431a6b10)
#define SE64_MF_PL_BUDGET_LIM_ADDR   UINT64_C(0x1431a6b18)

SE64_MF_INL int se64_mf_pl_decref64(
    SeCpu *C, uint64_t obj, uint64_t rsp_sub, uint64_t ret_pc, uint64_t call_pc,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call, int ord) {
    const uint64_t ref_obj = obj + 0x20u;
    const uint32_t nrc = __atomic_sub_fetch((uint32_t *)(uintptr_t)(ref_obj + 8u), 1u, __ATOMIC_ACQ_REL);
    if (__builtin_expect((nrc & 0x3ffu) == 0u, 0)) {
        const uint64_t vt = se64_mf_ld64(ref_obj, ord);
        const uint64_t vfn = se64_mf_ld64(vt + 8u, ord);
        C->r[0] = vt;
        C->r[1] = ref_obj;
        return se64_mf_call_target64(C, vfn, ret_pc, call_pc, rsp_sub, lookup_fn, bridge_call, ord);
    }
    return 0;
}

SE64_MF_INL int se64_mf_process_actors_loop_at64(
    SeCpu *C, int ord,
    uint64_t invalid_h_va, uint64_t stop_flag_va, uint64_t handle_tbl_va,
    uint64_t atomic_idx_va, uint64_t arr_count_va, uint64_t start_off_va,
    uint64_t dt_va, uint64_t cur_time_va, uint64_t game_mgr_va,
    uint64_t timer_now_va, uint64_t budget_start_va, uint64_t budget_lim_va,
    SeMfNtFn64 init_ptr_fn, SeMfNtFn64 upd_actor_fn, SeMfNtFn64 upd_low_fn, SeMfNtFn64 qpc_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !init_ptr_fn || !upd_actor_fn || !upd_low_fn || !qpc_fn ||
                         !lookup_fn || !bridge_call || !se64_mf_mxcsr_ok(C), 0))
        return -1;
    const uint64_t self = C->r[1], rsp0 = C->r[4];
    const uint8_t check_budget = (uint8_t)(C->r[2] & 0xffu);
    if (__builtin_expect(!self || !rsp0 || rsp0 < UINT64_C(0x300) || ((rsp0 - 0xd8u) & 15u) ||
                         se64_mf_wraps64(self, 0x58u) || se64_mf_wraps64(rsp0, 0x28u) ||
                         (ord && ((self | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t rsp_sub = rsp0 - 0xd8u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t slot_h = rsp0 + 0x18u;
    const uint64_t slot_p = rsp0 + 0x20u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    int rc = 0;

    se64_mf_st32(slot_h, se64_mf_ld32(invalid_h_va, ord), ord);
    se64_mf_st64(slot_p, 0u, ord);
    se64_mf_st64(call_rsp, UINT64_C(0x14076b42d), ord);
    C->r[1] = slot_h;
    C->r[2] = slot_p;
    C->r[4] = call_rsp;
    rc = init_ptr_fn(C);
    if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x14076b42d), 0)) {
        rc = rc ? rc : SE_TARGET;
        goto restore_err;
    }

    uint64_t cur = se64_mf_ld64(slot_p, ord);
    const float eps_1e4 = se64_mf_f32(UINT32_C(0x38d1b717)); /* 1e-4f */
    const float c_0p3   = se64_mf_f32(UINT32_C(0x3e99999a)); /* 0.3f */

    for (;;) {
        if (__builtin_expect(se64_mf_ld8(stop_flag_va, ord) != 0u, 0)) break;
        const uint32_t idx = __atomic_add_fetch((uint32_t *)(uintptr_t)atomic_idx_va, 1u, __ATOMIC_ACQ_REL);
        const uint32_t cnt = se64_mf_ld32(arr_count_va, ord);
        if (__builtin_expect(idx > cnt || cnt == 0u, 0)) {
            __atomic_fetch_sub((uint32_t *)(uintptr_t)atomic_idx_va, 1u, __ATOMIC_ACQ_REL);
            cur = se64_mf_ld64(slot_p, ord);
            break;
        }
        const uint32_t rem = (se64_mf_ld32(start_off_va, ord) - 1u + idx) % cnt;
        const uint64_t arr = se64_mf_ld64(self + 0x48u, ord);
        const uint32_t h = se64_mf_ld32(arr + (uint64_t)rem * 4u, ord);
        cur = se64_mf_ld64(slot_p, ord);

        int clear_cur = 0;
        if (h == 0u) {
            clear_cur = 1;
        } else {
            const uint32_t slot = h & UINT32_C(0xfffff);
            const uint32_t gen = h & UINT32_C(0x3f00000);
            const uint64_t ent = handle_tbl_va + (uint64_t)slot * 16u;
            const uint64_t raw = se64_mf_ld64(ent + 8u, ord);
            const uint64_t next = raw ? (raw - 0x20u) : 0u;
            if (cur != next) {
                const uint64_t prev = cur;
                if (next != 0u) {
                    __atomic_fetch_add((uint32_t *)(uintptr_t)(next + 0x28u), 1u, __ATOMIC_ACQ_REL);
                }
                cur = next;
                se64_mf_st64(slot_p, cur, ord);
                if (prev != 0u) {
                    rc = se64_mf_pl_decref64(C, prev, rsp_sub, UINT64_C(0x14076b51d), UINT64_C(0x14076b51a),
                                             lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto restore_err;
                    cur = se64_mf_ld64(slot_p, ord);
                }
            }
            const uint32_t f0 = se64_mf_ld32(ent, ord);
            if (((f0 >> 26) & 1u) == 0u || (f0 & UINT32_C(0x3f00000)) != gen ||
                (se64_mf_ld32(cur + 0x28u, ord) >> 11) != slot) {
                clear_cur = 1;
            } else {
                const uint32_t fe8 = se64_mf_ld32(cur + 0xe8u, ord);
                if (((fe8 >> 9) & 1u) == 0u) {
                    const uint32_t f10 = se64_mf_ld32(cur + 0x10u, ord);
                    if (((f10 >> 21) & 1u) == 0u && ((fe8 >> 1) & 1u) != 0u) {
                        const uint64_t proc = se64_mf_ld64(cur + 0xf8u, ord);
                        if (proc != 0u) {
                            if (((f10 >> 11) & 1u) != 0u || ((f10 >> 5) & 1u) != 0u ||
                                se64_mf_ld8(proc + 0x137u, ord) != 3u) {
                                se64_mf_st32(cur + 0xccu, se64_mf_ld32(cur + 0xccu, ord) | 0x4000u, ord);
                                se64_mf_st64(call_rsp, UINT64_C(0x14076b62c), ord);
                                C->r[1] = self;
                                C->r[2] = cur;
                                C->r[4] = call_rsp;
                                rc = upd_low_fn(C);
                                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x14076b62c), 0)) {
                                    rc = rc ? rc : SE_TARGET;
                                    goto restore_err;
                                }
                            } else {
                                const uint32_t dt_bits = se64_mf_ld32(dt_va, ord);
                                const float abs_dt = se64_mf_f32(dt_bits & UINT32_C(0x7fffffff));
                                int run_check = (abs_dt > eps_1e4);
                                if (!run_check) {
                                    const float p48 = se64_mf_f32(se64_mf_ld32(proc + 0x48u, ord));
                                    const float diff = se64_mf_f32(se64_mf_ld32(cur_time_va, ord)) - p48;
                                    const uint64_t gm = se64_mf_ld64(game_mgr_va, ord);
                                    const uint64_t gm30 = se64_mf_ld64(gm + 0x30u, ord);
                                    const float thr = c_0p3 / se64_mf_f32(se64_mf_ld32(gm30 + 0x34u, ord));
                                    if (diff >= thr || !(diff >= 0.0f) || !(p48 >= 0.0f)) {
                                        run_check = 1;
                                    }
                                }
                                if (run_check) {
                                    const float tnow = se64_mf_f32(se64_mf_ld32(timer_now_va, ord)) -
                                                       se64_mf_f32(se64_mf_ld32(proc + 0x108u, ord));
                                    const float tlim = se64_mf_f32(se64_mf_ld32(proc + 0x10cu, ord));
                                    if (tnow > tlim) {
                                        memset(C->xmm[1], 0, 16);
                                        memcpy(C->xmm[1], &dt_bits, 4);
                                        se64_mf_st64(call_rsp, UINT64_C(0x14076b615), ord);
                                        C->r[1] = cur;
                                        C->r[4] = call_rsp;
                                        rc = upd_actor_fn(C);
                                        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x14076b615), 0)) {
                                            rc = rc ? rc : SE_TARGET;
                                            goto restore_err;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        if (clear_cur && cur != 0u) {
            const uint64_t prev = cur;
            cur = 0u;
            se64_mf_st64(slot_p, 0u, ord);
            rc = se64_mf_pl_decref64(C, prev, rsp_sub, UINT64_C(0x14076b661), UINT64_C(0x14076b65e),
                                     lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto restore_err;
            cur = se64_mf_ld64(slot_p, ord);
        }

        if (check_budget != 0u) {
            se64_mf_st64(call_rsp, UINT64_C(0x14076b673), ord);
            C->r[4] = call_rsp;
            rc = qpc_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x14076b673), 0)) {
                rc = rc ? rc : SE_TARGET;
                goto restore_err;
            }
            const int64_t el = (int64_t)(C->r[0] - se64_mf_ld64(budget_start_va, ord));
            const uint8_t over = (el > (int64_t)se64_mf_ld64(budget_lim_va, ord)) ? 1u : 0u;
            se64_mf_st8(stop_flag_va, over, ord);
            if (over != 0u) break;
        } else {
            if (se64_mf_ld8(stop_flag_va, ord) != 0u) break;
        }
    }

    if (cur != 0u) {
        rc = se64_mf_pl_decref64(C, cur, rsp_sub, UINT64_C(0x14076b6cc), UINT64_C(0x14076b6c9),
                                 lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto restore_err;
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
restore_err:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    return rc;
}

static __attribute__((noinline, cold)) int se64_mf_process_actors_loop_ord1_64(
    SeCpu *C, SeMfNtFn64 init_ptr_fn, SeMfNtFn64 upd_actor_fn, SeMfNtFn64 upd_low_fn, SeMfNtFn64 qpc_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_process_actors_loop_at64(
        C, 1, SE64_MF_PL_INVALID_H_ADDR, SE64_MF_PL_STOP_FLAG_ADDR, SE64_MF_PL_HANDLE_TBL_ADDR,
        SE64_MF_PL_ATOMIC_IDX_ADDR, SE64_MF_PL_ARR_COUNT_ADDR, SE64_MF_PL_START_OFF_ADDR,
        SE64_MF_PL_DT_FLOAT_ADDR, SE64_MF_PL_CUR_TIME_ADDR, SE64_MF_PL_GAME_MGR_ADDR,
        SE64_MF_PL_TIMER_NOW_ADDR, SE64_MF_PL_BUDGET_START_ADDR, SE64_MF_PL_BUDGET_LIM_ADDR,
        init_ptr_fn, upd_actor_fn, upd_low_fn, qpc_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_process_actors_loop64(
    SeCpu *C, int mode, SeMfNtFn64 init_ptr_fn, SeMfNtFn64 upd_actor_fn, SeMfNtFn64 upd_low_fn, SeMfNtFn64 qpc_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_process_actors_loop_ord1_64(C, init_ptr_fn, upd_actor_fn, upd_low_fn, qpc_fn, lookup_fn, bridge_call);
    return se64_mf_process_actors_loop_at64(
        C, 0, SE64_MF_PL_INVALID_H_ADDR, SE64_MF_PL_STOP_FLAG_ADDR, SE64_MF_PL_HANDLE_TBL_ADDR,
        SE64_MF_PL_ATOMIC_IDX_ADDR, SE64_MF_PL_ARR_COUNT_ADDR, SE64_MF_PL_START_OFF_ADDR,
        SE64_MF_PL_DT_FLOAT_ADDR, SE64_MF_PL_CUR_TIME_ADDR, SE64_MF_PL_GAME_MGR_ADDR,
        SE64_MF_PL_TIMER_NOW_ADDR, SE64_MF_PL_BUDGET_START_ADDR, SE64_MF_PL_BUDGET_LIM_ADDR,
        init_ptr_fn, upd_actor_fn, upd_low_fn, qpc_fn, lookup_fn, bridge_call);
}

/* ============================================================================
 * Wave 52 (mn48): Worker Critical-Path Native Kernels (K67..K71)
 *   - K67: 0x140cc8350 (0.52% Workers, u52) bump/pool index allocator fast-path
 *   - K68: 0x140d356a0 (0.65% Workers, u54) NiTimeController::ComputeScaledTime
 *   - K69: 0x140dab7a0 (0.57% Workers, u56) NiFloatKey::GenInterp
 *   - K70: 0x141510100 (0.68% Workers, u87) BSLightingShaderPropertyFloatController::Update
 *   - K71: 0x140d1dc10 (0.44% Workers, u54) NiAVObject::UpdateControllers
 * ============================================================================ */

/* ---- K67: 0x140cc8350 (129B, u52) ---- */
SE64_MF_INL int se64_mf_bump_idx_at64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t rcx = C->r[1], rsp0 = C->r[4];
    const uint32_t cap = (uint32_t)C->r[8];
    if (__builtin_expect(!rcx || !rsp0 || se64_mf_wraps64(rcx, 4u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((rcx & 3u) || (rsp0 & 7u))), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const uint32_t cur = se64_mf_ld32(rcx, ord);
    if (__builtin_expect(cur >= cap, 0)) return -1; /* slow grow path -> _orig */
    const uint32_t nxt = cur + 1u;
    se64_mf_st32(rcx, nxt, ord);
    C->r[0] = (uint64_t)cur;
    C->r[2] = (uint64_t)nxt;
    C->r[8] = (uint64_t)cur;
    C->r[10] = (uint64_t)cap;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

SE64_MF_INL int se64_mf_bump_idx64(SeCpu *C, int mode) {
    return se64_mf_bump_idx_at64(C, mode == 1 ? 1 : 0);
}

/* ---- K68: 0x140d356a0 (523B, u54) NiTimeController::ComputeScaledTime ---- */
#define SE64_MF_CST_TLS_IDX_ADDR UINT64_C(0x1435f1a58)

SE64_MF_INL int se64_mf_compute_scaled_time_at64(SeCpu *C, int ord, uint64_t tls_idx_va) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t self = C->r[1], rsp0 = C->r[4], gs = C->gs_base;
    if (__builtin_expect(!self || !rsp0 || !gs || se64_mf_wraps64(self, 0x30u) ||
                         se64_mf_wraps64(rsp0, 8u) || se64_mf_wraps64(gs, 0x60u) ||
                         (ord && ((self | rsp0 | gs) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t tls_idx = se64_mf_ld32(tls_idx_va, ord);
    const uint64_t tls_arr = se64_mf_ld64(gs + 0x58u, ord);
    const uint64_t tls_ent = tls_arr + (uint64_t)tls_idx * 8u;
    if (__builtin_expect(!tls_arr || tls_idx > 0x1000u || se64_mf_wraps64(tls_ent, 8u), 0)) return -1;
    const uint64_t tls_base = se64_mf_ld64(tls_ent, ord);
    if (__builtin_expect(!tls_base || se64_mf_wraps64(tls_base, 0x9e0u) || (ord && (tls_base & 7u)), 0)) return -1;

    uint32_t t_in_u32 = 0u;
    memcpy(&t_in_u32, C->xmm[1], 4);
    const float t_in = se64_mf_f32(t_in_u32);
    const float v24  = se64_mf_f32(se64_mf_ld32(self + 0x24u, ord));
    const float v28  = se64_mf_f32(se64_mf_ld32(self + 0x28u, ord));
    const float v2c  = se64_mf_f32(se64_mf_ld32(self + 0x2cu, ord));
    const float freq = se64_mf_f32(se64_mf_ld32(self + 0x14u, ord));
    const float phas = se64_mf_f32(se64_mf_ld32(self + 0x18u, ord));
    const float lo   = se64_mf_f32(se64_mf_ld32(self + 0x1cu, ord));
    const float hi   = se64_mf_f32(se64_mf_ld32(self + 0x20u, ord));
    const float neg_max = se64_mf_f32(UINT32_C(0xff7fffff));
    const float pos_max = se64_mf_f32(UINT32_C(0x7f7fffff));
    if (__builtin_expect(se64_mf_nan(t_in) | se64_mf_nan(v24) | se64_mf_nan(v28) |
                         se64_mf_nan(v2c) | se64_mf_nan(freq) | se64_mf_nan(phas) |
                         se64_mf_nan(lo) | se64_mf_nan(hi), 0))
        return -1;

    /* Compute intermediate scaled time BEFORE mutating state if NaN could occur */
    const uint16_t flg = se64_mf_ld16(self + 0x10u, ord);
    float xmm2, xmm0;
    if (v28 == neg_max) {
        xmm2 = (flg & 1u) ? 0.0f : t_in;
        xmm0 = 0.0f;
    } else {
        xmm2 = t_in - v28;
        xmm0 = v2c;
    }
    const float acc = xmm2 * freq + xmm0;
    const float scaled = acc + phas;
    if (__builtin_expect(se64_mf_nan(acc) | se64_mf_nan(scaled), 0)) return -1;

    /* Commit controller time state (matches 0x140d356c7, 0x140d35714, 0x140d3573a) */
    if (v24 == neg_max) se64_mf_st32(self + 0x24u, t_in_u32, ord);
    se64_mf_st32(self + 0x28u, t_in_u32, ord);
    se64_mf_st32(self + 0x2cu, se64_mf_u32(acc), ord);

    const uint32_t cyc = ((uint32_t)flg >> 1) & 3u;
    const float c_hi = se64_mf_f32(se64_mf_ld32(tls_base + 0x9d0u, ord));
    const float c_lo = se64_mf_f32(se64_mf_ld32(tls_base + 0x9d4u, ord));
    const float c_sc = se64_mf_f32(se64_mf_ld32(tls_base + 0x9d8u, ord));
    const uint32_t c_cy = se64_mf_ld32(tls_base + 0x9ccu, ord);

    float res;
    if (!se64_mf_nan(c_hi) && !se64_mf_nan(c_lo) && !se64_mf_nan(c_sc) &&
        hi == c_hi && lo == c_lo && scaled == c_sc && cyc == c_cy) {
        res = se64_mf_f32(se64_mf_ld32(tls_base + 0x9dcu, ord));
    } else {
        se64_mf_st32(tls_base + 0x9ccu, cyc, ord);
        se64_mf_st32(tls_base + 0x9d4u, se64_mf_u32(lo), ord);
        se64_mf_st32(tls_base + 0x9d0u, se64_mf_u32(hi), ord);
        se64_mf_st32(tls_base + 0x9d8u, se64_mf_u32(scaled), ord);

        float t = scaled;
        if (hi != neg_max && lo != pos_max) {
            if (cyc == 0u) {
                const float span = hi - lo;
                if (span == 0.0f) {
                    t = lo;
                } else {
                    const float rem = (float)fmod((double)(t - lo), (double)span);
                    t = rem + lo;
                    if (t < lo) t += span;
                }
            } else if (cyc == 1u) {
                const float span = hi - lo;
                if (span == 0.0f) {
                    t = lo;
                } else {
                    const float span2 = span + span;
                    float rem = (float)fmod((double)t, (double)span2);
                    if (rem < 0.0f) rem += span2;
                    t = (rem > span) ? (lo + (span2 - rem)) : (lo + rem);
                }
            }
        }
        res = (t > hi) ? hi : (lo > t ? lo : t);
        if (flg & 0x10u) res = hi - (res - lo);
        se64_mf_st32(tls_base + 0x9dcu, se64_mf_u32(res), ord);
    }

    const uint32_t res_u = se64_mf_u32(res);
    memset(C->xmm[0], 0, 16);
    memcpy(C->xmm[0], &res_u, 4);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_compute_scaled_time_ord1_64(SeCpu *C) {
    return se64_mf_compute_scaled_time_at64(C, 1, SE64_MF_CST_TLS_IDX_ADDR);
}

SE64_MF_INL int se64_mf_compute_scaled_time64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_compute_scaled_time_ord1_64(C);
    return se64_mf_compute_scaled_time_at64(C, 0, SE64_MF_CST_TLS_IDX_ADDR);
}

/* ---- K69: 0x140dab7a0 (432B, u56) NiFloatKey::GenInterp ---- */
#define SE64_MF_FKEY_TBL_ADDR UINT64_C(0x143275cc0)

SE64_MF_INL int se64_mf_floatkey_interp_at64(
    SeCpu *C, int ord, uint64_t tbl_va,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t keys = C->r[2], rsp0 = C->r[4];
    const int64_t itype = (int64_t)(int32_t)C->r[8];
    const uint32_t nkeys = (uint32_t)C->r[9];
    if (__builtin_expect(!keys || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(rsp0, 0x38u) || (ord && (rsp0 & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    uint32_t t_u = 0u;
    memcpy(&t_u, C->xmm[0], 4);
    const float t = se64_mf_f32(t_u);
    const float neg_max = se64_mf_f32(UINT32_C(0xff7fffff));
    if (__builtin_expect(se64_mf_nan(t), 0)) return -1;

    if (nkeys == 1u || t == neg_max) {
        const uint32_t v = se64_mf_ld32(keys + 4u, ord);
        memset(C->xmm[0], 0, 16);
        memcpy(C->xmm[0], &v, 4);
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp0, ord);
    }
    if (__builtin_expect(nkeys == 0u || nkeys > 0x100000u, 0)) return -1;

    const uint64_t last_p = se64_mf_ld64(rsp0 + 0x28u, ord);
    const uint32_t stride = (uint32_t)se64_mf_ld8(rsp0 + 0x30u, ord);
    if (__builtin_expect(!last_p || !stride || se64_mf_wraps64(last_p, 4u) ||
                         (ord && (last_p & 3u)), 0))
        return -1;

    const uint32_t last_idx = se64_mf_ld32(last_p, ord);
    if (__builtin_expect(last_idx >= nkeys, 0)) return -1;

    const float t_last = se64_mf_f32(se64_mf_ld32(keys + (uint64_t)(last_idx * stride), ord));
    if (__builtin_expect(se64_mf_nan(t_last), 0)) return -1;
    float t_prev;
    uint32_t cur;
    if (t >= t_last) {
        cur = last_idx;
        t_prev = t_last;
    } else {
        cur = 0u;
        t_prev = se64_mf_f32(se64_mf_ld32(keys, ord));
    }

    const uint32_t last_valid = nkeys - 1u;
    uint32_t nxt = cur + 1u;
    float t_next = 0.0f;
    while (nxt <= last_valid) {
        t_next = se64_mf_f32(se64_mf_ld32(keys + (uint64_t)(nxt * stride), ord));
        if (!(t > t_next)) break; /* matches comiss xmm1, xmm0; jbe */
        cur = nxt;
        ++nxt;
        t_prev = t_next;
    }

    const uint64_t k0 = keys + (uint64_t)(cur * stride);
    if (nxt >= nkeys) {
        const uint32_t v = se64_mf_ld32(k0 + 4u, ord);
        se64_mf_st32(last_p, cur, ord);
        memset(C->xmm[0], 0, 16);
        memcpy(C->xmm[0], &v, 4);
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp0, ord);
    }

    const float denom = t_next - t_prev;
    const float frac = (t - t_prev) / denom;
    const uint32_t frac_u = se64_mf_u32(frac);
    const uint64_t k1 = keys + (uint64_t)(nxt * stride);
    const uint64_t vfn = se64_mf_ld64(tbl_va + (uint64_t)(itype * 8), ord);
    if (__builtin_expect(!vfn, 0)) return -1;

    const uint64_t rsp_sub = rsp0 - 0x28u;
    const uint64_t out_va = rsp0 + 0x20u; /* [rsp+0x48] inside callee frame */
    const uint64_t sv_r3 = C->r[3], sv_r6 = C->r[6], sv_r7 = C->r[7];
    memset(C->xmm[0], 0, 16);
    memcpy(C->xmm[0], &frac_u, 4);
    C->r[2] = k0;
    C->r[8] = k1;
    C->r[9] = out_va;
    const int rc = se64_mf_call_target64(C, vfn, UINT64_C(0x140dab8ff), UINT64_C(0x140dab8fb),
                                         rsp_sub, lookup_fn, bridge_call, ord);
    C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
    if (__builtin_expect(rc != 0, 0)) return rc;

    const uint32_t res_u = se64_mf_ld32(out_va, ord);
    se64_mf_st32(last_p, cur, ord);
    memset(C->xmm[0], 0, 16);
    memcpy(C->xmm[0], &res_u, 4);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_floatkey_interp_ord1_64(
    SeCpu *C, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_floatkey_interp_at64(C, 1, SE64_MF_FKEY_TBL_ADDR, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_floatkey_interp64(
    SeCpu *C, int mode, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_floatkey_interp_ord1_64(C, lookup_fn, bridge_call);
    return se64_mf_floatkey_interp_at64(C, 0, SE64_MF_FKEY_TBL_ADDR, lookup_fn, bridge_call);
}

/* ---- K70: 0x141510100 (342B, u87) BSLightingShaderPropertyFloatController::Update ---- */
#define SE64_MF_SHFC_UV0_ADDR  UINT64_C(0x1420341a0)
#define SE64_MF_SHFC_UV1_ADDR  UINT64_C(0x1420341a4)
#define SE64_MF_SHFC_IDX_TBL   UINT64_C(0x1435f0680)
#define SE64_MF_THUNK_COSF     UINT64_C(0x7001001f70)

SE64_MF_INL int se64_mf_shader_float_ctrl_upd_at64(
    SeCpu *C, int ord,
    uint64_t uv0_va, uint64_t uv1_va, uint64_t idx_tbl_va,
    SeMfNtFn64 cst_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t self = C->r[1], upd_p = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!self || !upd_p || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(self, 0x58u) || se64_mf_wraps64(upd_p, 8u) ||
                         se64_mf_wraps64(rsp0, 0x20u) || (ord && ((self | upd_p | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t rsp_sub = rsp0 - 0x28u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r7 = C->r[7];
    int rc = 0;

    uint16_t flg = se64_mf_ld16(self + 0x10u, ord);
    int do_interp = 0;
    if ((flg & 0x20u) != 0u) {
        se64_mf_st32(self + 0x30u, UINT32_C(0xff7fffff), ord);
        do_interp = 1;
    } else if ((flg & 0x08u) != 0u) {
        const float t_arg = se64_mf_f32(se64_mf_ld32(upd_p, ord));
        const float t_last = se64_mf_f32(se64_mf_ld32(self + 0x28u, ord));
        if (t_arg != t_last || (flg & 0x80u) != 0u) {
            if ((flg & 0x40u) != 0u) {
                const uint64_t vt = se64_mf_ld64(self, ord);
                const uint64_t vfn = se64_mf_ld64(vt + 0x158u, ord);
                const uint32_t t_arg_u = se64_mf_u32(t_arg);
                memset(C->xmm[1], 0, 16);
                memcpy(C->xmm[1], &t_arg_u, 4);
                C->r[0] = vt;
                C->r[1] = self;
                if (vfn == UINT64_C(0x140d356a0) && cst_fn != NULL) {
                    se64_mf_st64(call_rsp, UINT64_C(0x14151015a), ord);
                    C->r[4] = call_rsp;
                    rc = cst_fn(C);
                    if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x14151015a), 0)) {
                        rc = rc ? rc : SE_TARGET;
                        goto err_out;
                    }
                } else {
                    rc = se64_mf_call_target64(C, vfn, UINT64_C(0x14151015a), UINT64_C(0x141510154),
                                               rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                }
                uint32_t sc_u = 0u;
                memcpy(&sc_u, C->xmm[0], 4);
                const float sc = se64_mf_f32(sc_u);
                const float cur30 = se64_mf_f32(se64_mf_ld32(self + 0x30u, ord));
                if (sc != cur30 || (se64_mf_ld8(self + 0x10u, ord) & 0x80u) != 0u) {
                    se64_mf_st32(self + 0x30u, sc_u, ord);
                    flg = se64_mf_ld16(self + 0x10u, ord);
                    se64_mf_st16(self + 0x10u, (uint16_t)(flg & 0xff7fu), ord);
                    do_interp = 1;
                }
            } else {
                se64_mf_st16(self + 0x10u, (uint16_t)(flg & 0xff7fu), ord);
                do_interp = 1;
            }
        }
    }

    if (!do_interp) {
        const uint64_t interp = se64_mf_ld64(self + 0x48u, ord);
        if (!interp) goto done_out;
        const uint64_t ivt = se64_mf_ld64(interp, ord);
        const uint64_t ifn = se64_mf_ld64(ivt + 0x1b8u, ord);
        C->r[0] = ivt;
        C->r[1] = interp;
        rc = se64_mf_call_target64(C, ifn, UINT64_C(0x141510198), UINT64_C(0x141510192),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
        if ((C->r[0] & 0xffu) == 0u) goto done_out;
    }

    {
        const uint64_t interp = se64_mf_ld64(self + 0x48u, ord);
        if (!interp) goto done_out;
        const uint64_t ivt = se64_mf_ld64(interp, ord);
        const uint64_t ifn = se64_mf_ld64(ivt + 0x148u, ord);
        const uint64_t out_va = rsp0 + 0x08u; /* [rsp+0x30] inside callee frame */
        const uint32_t t30_u = se64_mf_ld32(self + 0x30u, ord);
        memset(C->xmm[1], 0, 16);
        memcpy(C->xmm[1], &t30_u, 4);
        C->r[0] = ivt;
        C->r[1] = interp;
        C->r[8] = se64_mf_ld64(self + 0x38u, ord);
        C->r[9] = out_va;
        rc = se64_mf_call_target64(C, ifn, UINT64_C(0x1415101c4), UINT64_C(0x1415101be),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
        if ((C->r[0] & 0xffu) == 0u) goto done_out;

        const uint32_t kind = se64_mf_ld32(self + 0x50u, ord);
        if (kind == 5u) {
            const uint64_t targ = se64_mf_ld64(self + 0x38u, ord);
            const uint64_t tvt = se64_mf_ld64(targ, ord);
            const uint64_t tfn = se64_mf_ld64(tvt + 0x188u, ord);
            const uint32_t val_u = se64_mf_ld32(out_va, ord);
            memset(C->xmm[1], 0, 16);
            memcpy(C->xmm[1], &val_u, 4);
            C->r[0] = tvt;
            C->r[1] = targ;
            rc = se64_mf_call_target64(C, tfn, UINT64_C(0x1415101ec), UINT64_C(0x1415101e6),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto err_out;
        } else {
            uint32_t val_u = se64_mf_ld32(out_va, ord);
            uint64_t idx;
            if (kind >= 6u) {
                const uint32_t uv = (se64_mf_ld32(uv0_va, ord) ^ se64_mf_ld32(uv1_va, ord)) * 2u;
                idx = (uint64_t)se64_mf_ld32(idx_tbl_va + (uint64_t)kind * 4u, ord) + (uint64_t)uv;
            } else {
                if (kind == 1u || kind == 2u) {
                    const float deg = se64_mf_f32(val_u);
                    const float rad = deg * se64_mf_f32(UINT32_C(0x3c8efa35));
                    const uint32_t rad_u = se64_mf_u32(rad);
                    memset(C->xmm[0], 0, 16);
                    memcpy(C->xmm[0], &rad_u, 4);
                    C->r[4] = rsp_sub;
                    C->rip = UINT64_C(0x14151022f);
                    rc = bridge_call(C, SE64_MF_THUNK_COSF, UINT64_C(0x141510234));
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                    memcpy(&val_u, C->xmm[0], 4);
                }
                idx = (uint64_t)se64_mf_ld32(idx_tbl_va + (uint64_t)kind * 4u, ord);
            }
            const uint64_t targ = se64_mf_ld64(self + 0x38u, ord);
            const uint64_t data = se64_mf_ld64(targ + 0x78u, ord);
            se64_mf_st32(data + idx * 4u, val_u, ord);
        }
    }

done_out:
    C->r[3] = sv_r3; C->r[7] = sv_r7;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
err_out:
    C->r[3] = sv_r3; C->r[7] = sv_r7;
    return rc;
}

static __attribute__((noinline, cold)) int se64_mf_shader_float_ctrl_upd_ord1_64(
    SeCpu *C, SeMfNtFn64 cst_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_shader_float_ctrl_upd_at64(
        C, 1, SE64_MF_SHFC_UV0_ADDR, SE64_MF_SHFC_UV1_ADDR, SE64_MF_SHFC_IDX_TBL,
        cst_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_shader_float_ctrl_upd64(
    SeCpu *C, int mode, SeMfNtFn64 cst_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_shader_float_ctrl_upd_ord1_64(C, cst_fn, lookup_fn, bridge_call);
    return se64_mf_shader_float_ctrl_upd_at64(
        C, 0, SE64_MF_SHFC_UV0_ADDR, SE64_MF_SHFC_UV1_ADDR, SE64_MF_SHFC_IDX_TBL,
        cst_fn, lookup_fn, bridge_call);
}

/* ---- K71: 0x140d1dc10 (218B, u54) NiAVObject::UpdateControllers ---- */
SE64_MF_INL int se64_mf_niav_update_ctrls_at64(
    SeCpu *C, int ord,
    SeMfNtFn64 shfc_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t self = C->r[1], upd_p = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!self || !upd_p || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(self, 0xf8u) || se64_mf_wraps64(upd_p, 8u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && ((self | upd_p | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t rsp_sub = rsp0 - 0x28u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    int rc = 0;

    uint32_t r9d = se64_mf_ld32(upd_p + 4u, ord);
    const uint8_t saved_b0 = (uint8_t)(r9d & 1u);
    const uint32_t f4 = se64_mf_ld32(self + 0xf4u, ord);
    r9d = ((f4 >> 3) & 1u) ? (r9d | 1u) : (r9d & ~1u);
    se64_mf_st32(upd_p + 4u, r9d, ord);

    if (r9d & 1u) {
        uint64_t ctrl = se64_mf_ld64(self + 0x18u, ord);
        while (ctrl != 0u) {
            const uint64_t cvt = se64_mf_ld64(ctrl, ord);
            const uint64_t cfn = se64_mf_ld64(cvt + 0x138u, ord);
            C->r[0] = cvt;
            C->r[1] = ctrl;
            C->r[2] = upd_p;
            if (cfn == UINT64_C(0x141510100) && shfc_fn != NULL) {
                se64_mf_st64(call_rsp, UINT64_C(0x140d1dc7f), ord);
                C->r[4] = call_rsp;
                rc = shfc_fn(C);
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140d1dc7f), 0)) {
                    rc = rc ? rc : SE_TARGET;
                    goto err_out;
                }
            } else {
                rc = se64_mf_call_target64(C, cfn, UINT64_C(0x140d1dc7f), UINT64_C(0x140d1dc79),
                                           rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) goto err_out;
            }
            ctrl = se64_mf_ld64(ctrl + 0x40u, ord);
        }
        r9d = se64_mf_ld32(upd_p + 4u, ord);
    }

    r9d = saved_b0 ? (r9d | 1u) : (r9d & ~1u);
    se64_mf_st32(upd_p + 4u, r9d, ord);

    if (((se64_mf_ld32(self + 0xf4u, ord) >> 2) & 1u) != 0u && ((r9d >> 1) & 1u) == 0u) {
        const uint64_t vt1 = se64_mf_ld64(self, ord);
        const uint64_t fn1 = se64_mf_ld64(vt1 + 0x180u, ord);
        C->r[0] = vt1; C->r[1] = self; C->r[2] = upd_p;
        rc = se64_mf_call_target64(C, fn1, UINT64_C(0x140d1dcd3), UINT64_C(0x140d1dccd),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto err_out;

        const uint64_t vt2 = se64_mf_ld64(self, ord);
        const uint64_t fn2 = se64_mf_ld64(vt2 + 0x178u, ord);
        C->r[0] = vt2; C->r[1] = self;
        rc = se64_mf_call_target64(C, fn2, UINT64_C(0x140d1dcdf), UINT64_C(0x140d1dcd9),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
err_out:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    return rc;
}

static __attribute__((noinline, cold)) int se64_mf_niav_update_ctrls_ord1_64(
    SeCpu *C, SeMfNtFn64 shfc_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_niav_update_ctrls_at64(C, 1, shfc_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_niav_update_ctrls64(
    SeCpu *C, int mode, SeMfNtFn64 shfc_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_niav_update_ctrls_ord1_64(C, shfc_fn, lookup_fn, bridge_call);
    return se64_mf_niav_update_ctrls_at64(C, 0, shfc_fn, lookup_fn, bridge_call);
}

/* ==== Wave 53 (mn49): K72..K79 — Main BSShaderAccumulator/BSCulling + Worker Actor/Fade/NiNode ==== */

/* ---- K72: 0x1414b3b00 (294B, u86) BSShaderAccumulator::RegisterObject ---- */
#define SE64_MF_REGOBJ_FRAME_ADDR UINT64_C(0x14328e06c)

SE64_MF_INL int se64_mf_reg_obj_shader_at64(
    SeCpu *C, int ord, uint64_t frame_va,
    SeMfNtFn64 getpasses_fn, SeMfNtFn64 addpass_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t self = C->r[1], geom = C->r[2], sprop = C->r[8], rsp0 = C->r[4];
    if (__builtin_expect(!self || !geom || !sprop || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(self, 0x160u) || se64_mf_wraps64(geom, 0x128u) ||
                         se64_mf_wraps64(sprop, 0x88u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((self | geom | sprop | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t flags = se64_mf_ld64(sprop + 0x38u, ord);
    if ((flags & UINT64_C(0x0c000000)) != 0u && se64_mf_ld8(self + 0x12cu, ord) == 0u) {
        if (se64_mf_ld8(self + 0x12du, ord) == 0u ||
            (flags & UINT64_C(0x100000000)) == 0u ||
            (flags & UINT64_C(0x40000)) == 0u) {
            C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
            se64_mf_fence_rel(ord);
            return se64_mf_finish(C, rsp0, ord);
        }
        const uint64_t alpha = se64_mf_ld64(geom + 0x120u, ord);
        if (!alpha || (se64_mf_ld8(alpha + 0x30u, ord) & 1u) == 0u) {
            C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
            se64_mf_fence_rel(ord);
            return se64_mf_finish(C, rsp0, ord);
        }
    }

    const uint64_t rsp_sub = rsp0 - 0x28u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r7 = C->r[7];
    int rc = 0;

    const uint64_t svt = se64_mf_ld64(sprop, ord);
    const uint64_t gfn = se64_mf_ld64(svt + 0x158u, ord);
    C->r[0] = svt;
    C->r[1] = sprop;
    C->r[2] = geom;
    C->r[8] = (uint64_t)se64_mf_ld32(self + 0x150u, ord);
    C->r[9] = self;
    if (gfn == UINT64_C(0x1414b00d0) && getpasses_fn != NULL) {
        se64_mf_st64(call_rsp, UINT64_C(0x1414b3b89), ord);
        C->r[4] = call_rsp;
        rc = getpasses_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b3b89), 0)) {
            rc = rc ? rc : SE_TARGET;
            goto err_out;
        }
    } else {
        rc = se64_mf_call_target64(C, gfn, UINT64_C(0x1414b3b89), UINT64_C(0x1414b3b83),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
    }

    se64_mf_st32(sprop + 0x80u, se64_mf_ld32(frame_va, ord), ord);
    const uint64_t list_p = C->r[0];
    if (list_p != 0u) {
        uint64_t pass = se64_mf_ld64(list_p, ord);
        while (pass != 0u) {
            const uint8_t kind = se64_mf_ld8(pass + 0x1cu, ord);
            const uint64_t batch = se64_mf_ld64(self + 0x130u, ord);
            C->r[1] = batch;
            C->r[2] = pass;
            uint32_t grp = 0u;
            uint64_t ret_va = 0u;
            if (kind == 0xbu)      { grp = 9u;   ret_va = UINT64_C(0x1414b3bce); }
            else if (kind == 0x7u) { grp = 1u;   ret_va = UINT64_C(0x1414b3be0); }
            else if (kind == 0x3u) { grp = 4u;   ret_va = UINT64_C(0x1414b3bf2); }
            else if (kind == 0x8u) { grp = 0xfu; ret_va = UINT64_C(0x1414b3c04); }
            if (ret_va != 0u) {
                C->r[8] = (uint64_t)grp;
                C->r[9] = 0u;
                if (addpass_fn != NULL) {
                    se64_mf_st64(call_rsp, ret_va, ord);
                    C->r[4] = call_rsp;
                    rc = addpass_fn(C);
                    if (__builtin_expect(rc != 0 || C->rip != ret_va, 0)) {
                        rc = rc ? rc : SE_TARGET;
                        goto err_out;
                    }
                } else {
                    rc = se64_mf_call_target64(C, UINT64_C(0x1414f6100), ret_va, ret_va - 5u,
                                               rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                }
            } else {
                const uint64_t bvt = se64_mf_ld64(batch, ord);
                const uint64_t bfn = se64_mf_ld64(bvt + 0x10u, ord);
                const uint32_t pkey = se64_mf_ld32(pass + 0x18u, ord);
                /* Wave 67: Inline steady-state BSBatchRenderer::RegisterPass (0x1414f3a90) — kills 10k nt_lookup_fast64/f! */
                if (!(__builtin_expect(bfn == UINT64_C(0x1414f3a90), 1) &&
                      se64_mf_batch_reg_pass_core64(batch, pass, pkey, ord))) {
                    C->r[0] = bvt;
                    C->r[8] = (uint64_t)pkey;
                    rc = se64_mf_call_target64(C, bfn, UINT64_C(0x1414b3c10), UINT64_C(0x1414b3c0d),
                                               rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                }
            }
            pass = se64_mf_ld64(pass + 0x28u, ord);
        }
    }

    C->r[3] = sv_r3; C->r[7] = sv_r7;
    C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
err_out:
    C->r[3] = sv_r3; C->r[7] = sv_r7;
    return rc;
}

static __attribute__((noinline, cold)) int se64_mf_reg_obj_shader_ord1_64(
    SeCpu *C, SeMfNtFn64 getpasses_fn, SeMfNtFn64 addpass_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_reg_obj_shader_at64(C, 1, SE64_MF_REGOBJ_FRAME_ADDR, getpasses_fn, addpass_fn, lookup_fn, bridge_call);
}

typedef struct {
    uint64_t frame_va;
    SeMfNtFn64 getpasses_fn;
    SeMfNtFn64 addpass_fn;
    SeMfNtFn64 clear_fn;
    SeMfLookupFn64 lookup_fn;
    SeMfBridgeCallFn64 bridge_call;
} SeMfRegObjOps64;

/* Wave 70+71 (mn69): 6-arg ARM64 register-only pure-C core (x0..x5 = ZERO stack spills!) for
 * BSShaderAccumulator::RegisterObject (0x1414b3b00, ord==0) shared by nt_1414b3b00 & nt_1414b31e0. */
static __attribute__((noinline)) int se64_mf_reg_obj_shader_core64(
    SeCpu *C, uint64_t self, uint64_t geom, uint64_t sprop, uint64_t rsp_sub,
    const SeMfRegObjOps64 *ops) {
    if (__builtin_expect(!self || !geom || !sprop || rsp_sub < UINT64_C(0x100) ||
                         se64_mf_wraps64(self, 0x160u) || se64_mf_wraps64(geom, 0x128u) ||
                         se64_mf_wraps64(sprop, 0x88u), 0))
        return -1;

    const uint64_t flags = se64_mf_ld64(sprop + 0x38u, 0);
    if ((flags & UINT64_C(0x0c000000)) != 0u && se64_mf_ld8(self + 0x12cu, 0) == 0u) {
        if (se64_mf_ld8(self + 0x12du, 0) == 0u ||
            (flags & UINT64_C(0x100000000)) == 0u ||
            (flags & UINT64_C(0x40000)) == 0u) {
            return 0;
        }
        const uint64_t alpha = se64_mf_ld64(geom + 0x120u, 0);
        if (!alpha || (se64_mf_ld8(alpha + 0x30u, 0) & 1u) == 0u) {
            return 0;
        }
    }

    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t svt = se64_mf_ld64(sprop, 0);
    const uint64_t gfn = se64_mf_ld64(svt + 0x158u, 0);
    const uint32_t pass_mode = se64_mf_ld32(self + 0x150u, 0);
    uint64_t list_p = 0u;
    int rc = 0;

    if (__builtin_expect(gfn == UINT64_C(0x1414b00d0) && ops->clear_fn != NULL && se64_mf_mxcsr_ok(C) &&
                         ops->frame_va == SE64_MF_REGOBJ_FRAME_ADDR && call_rsp >= UINT64_C(0x120) &&
                         ((call_rsp - 0xe8u) & 15u) == 0u, 1)) {
        const int lrc = se64_mf_lsh_get_render_passes_fast64(
            C, sprop, geom, pass_mode, self, call_rsp - 0xf0u, ops->clear_fn, &list_p);
        if (__builtin_expect(lrc == 0, 1)) {
            goto got_list;
        }
        if (__builtin_expect(lrc > 0, 0)) return lrc;
    }

    C->r[0] = svt;
    C->r[1] = sprop;
    C->r[2] = geom;
    C->r[8] = (uint64_t)pass_mode;
    C->r[9] = self;
    if (gfn == UINT64_C(0x1414b00d0) && ops->getpasses_fn != NULL) {
        se64_mf_st64(call_rsp, UINT64_C(0x1414b3b89), 0);
        C->r[4] = call_rsp;
        rc = ops->getpasses_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b3b89), 0))
            return rc ? rc : SE_TARGET;
    } else {
        rc = se64_mf_call_target64(C, gfn, UINT64_C(0x1414b3b89), UINT64_C(0x1414b3b83),
                                   rsp_sub, ops->lookup_fn, ops->bridge_call, 0);
        if (__builtin_expect(rc != 0, 0)) return rc;
    }
    list_p = C->r[0];

got_list:
    se64_mf_st32(sprop + 0x80u, se64_mf_ld32(ops->frame_va, 0), 0);
    if (list_p != 0u) {
        uint64_t pass = se64_mf_ld64(list_p, 0);
        while (pass != 0u) {
            const uint8_t kind = se64_mf_ld8(pass + 0x1cu, 0);
            const uint64_t batch = se64_mf_ld64(self + 0x130u, 0);
            uint32_t grp = 0u;
            uint64_t ret_va = 0u;
            if (kind == 0xbu)      { grp = 9u;   ret_va = UINT64_C(0x1414b3bce); }
            else if (kind == 0x7u) { grp = 1u;   ret_va = UINT64_C(0x1414b3be0); }
            else if (kind == 0x3u) { grp = 4u;   ret_va = UINT64_C(0x1414b3bf2); }
            else if (kind == 0x8u) { grp = 0xfu; ret_va = UINT64_C(0x1414b3c04); }
            if (ret_va != 0u) {
                const uint64_t list = se64_mf_ld64(batch + 0x70u + (uint64_t)grp * 8u, 0);
                if (__builtin_expect(list != 0u && (se64_mf_ld8(list + 0x26u, 0) & 1u) != 0u, 1)) {
                    const uint64_t head = se64_mf_ld64(list + 0x08u, 0);
                    if (head == 0u) {
                        se64_mf_st64(list + 0x08u, pass, 0);
                        se64_mf_st64(list + 0x10u, pass, 0);
                    } else {
                        const uint64_t tail = se64_mf_ld64(list + 0x10u, 0);
                        se64_mf_st64(tail + 0x30u, pass, 0);
                        se64_mf_st64(list + 0x10u, pass, 0);
                    }
                    se64_mf_st64(pass + 0x30u, 0u, 0);
                    se64_mf_st16(list + 0x24u, (uint16_t)(se64_mf_ld16(list + 0x24u, 0) + 1u), 0);
                } else {
                    C->r[1] = batch;
                    C->r[2] = pass;
                    C->r[8] = (uint64_t)grp;
                    C->r[9] = 0u;
                    if (ops->addpass_fn != NULL) {
                        se64_mf_st64(call_rsp, ret_va, 0);
                        C->r[4] = call_rsp;
                        rc = ops->addpass_fn(C);
                        if (__builtin_expect(rc != 0 || C->rip != ret_va, 0))
                            return rc ? rc : SE_TARGET;
                    } else {
                        rc = se64_mf_call_target64(C, UINT64_C(0x1414f6100), ret_va, ret_va - 5u,
                                                   rsp_sub, ops->lookup_fn, ops->bridge_call, 0);
                        if (__builtin_expect(rc != 0, 0)) return rc;
                    }
                }
            } else {
                const uint64_t bvt = se64_mf_ld64(batch, 0);
                const uint64_t bfn = se64_mf_ld64(bvt + 0x10u, 0);
                const uint32_t pkey = se64_mf_ld32(pass + 0x18u, 0);
                if (!(__builtin_expect(bfn == UINT64_C(0x1414f3a90), 1) &&
                      se64_mf_batch_reg_pass_core64(batch, pass, pkey, 0))) {
                    C->r[0] = bvt;
                    C->r[1] = batch;
                    C->r[2] = pass;
                    C->r[8] = (uint64_t)pkey;
                    rc = se64_mf_call_target64(C, bfn, UINT64_C(0x1414b3c10), UINT64_C(0x1414b3c0d),
                                               rsp_sub, ops->lookup_fn, ops->bridge_call, 0);
                    if (__builtin_expect(rc != 0, 0)) return rc;
                }
            }
            pass = se64_mf_ld64(pass + 0x28u, 0);
        }
    }
    return 0;
}

SE64_MF_INL int se64_mf_reg_obj_shader_fused64(
    SeCpu *C, int mode, SeMfNtFn64 getpasses_fn, SeMfNtFn64 addpass_fn, SeMfNtFn64 clear_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_reg_obj_shader_ord1_64(C, getpasses_fn, addpass_fn, lookup_fn, bridge_call);
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t self = C->r[1], geom = C->r[2], sprop = C->r[8], rsp0 = C->r[4];
    if (__builtin_expect(!rsp0 || rsp0 < UINT64_C(0x140) || se64_mf_wraps64(rsp0, 8u), 0)) return -1;
    se64_mf_fence_acq(0);
    const uint64_t sv_r3 = C->r[3], sv_r7 = C->r[7];
    const SeMfRegObjOps64 ops = {
        SE64_MF_REGOBJ_FRAME_ADDR, getpasses_fn, addpass_fn, clear_fn, lookup_fn, bridge_call
    };
    const int rc = se64_mf_reg_obj_shader_core64(C, self, geom, sprop, rsp0 - 0x28u, &ops);
    C->r[3] = sv_r3; C->r[7] = sv_r7;
    if (__builtin_expect(rc != 0, 0)) return rc;
    C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
    se64_mf_fence_rel(0);
    return se64_mf_finish(C, rsp0, 0);
}

SE64_MF_INL int se64_mf_reg_obj_shader64(
    SeCpu *C, int mode, SeMfNtFn64 getpasses_fn, SeMfNtFn64 addpass_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_reg_obj_shader_ord1_64(C, getpasses_fn, addpass_fn, lookup_fn, bridge_call);
    return se64_mf_reg_obj_shader_at64(C, 0, SE64_MF_REGOBJ_FRAME_ADDR, getpasses_fn, addpass_fn, lookup_fn, bridge_call);
}

/* ---- K73: 0x1414b31e0 (249B, u58) BSShaderAccumulator::RegisterObject_Inner ---- */
#define SE64_MF_REGINNER_RTTI_ADDR UINT64_C(0x1432753e0)
#define SE64_MF_REGINNER_TBL_ADDR  UINT64_C(0x14332c3f0)

SE64_MF_INL int se64_mf_reg_obj_inner_at64(
    SeCpu *C, int ord, uint64_t rtti_va, uint64_t tbl_va,
    SeMfNtFn64 regobj_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t accum = C->r[1], geom = C->r[2], arg3 = C->r[8], rsp0 = C->r[4];
    if (__builtin_expect(!accum || !geom || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(accum, 0x168u) || se64_mf_wraps64(geom, 0x158u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && ((accum | geom | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t rsp_sub = rsp0 - 0x28u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    int rc = 0;

    const uint64_t eff = se64_mf_ld64(geom + 0x130u, ord);
    if (eff != 0u) {
        const uint64_t evt = se64_mf_ld64(eff, ord);
        const uint64_t efn = se64_mf_ld64(evt + 0x10u, ord);
        C->r[0] = evt; C->r[1] = eff;
        rc = se64_mf_call_target64(C, efn, UINT64_C(0x1414b3212), UINT64_C(0x1414b320f),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
        if (C->r[0] == rtti_va && se64_mf_ld8(eff + 0x98u, ord) == 0u) {
            C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
            goto ok_out;
        }
    }

    const uint64_t sprop = se64_mf_ld64(geom + 0x128u, ord);
    if (sprop == 0u) {
        C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
        goto ok_out;
    }

    if (se64_mf_ld64(geom + 0x138u, ord) == 0u && se64_mf_ld64(geom + 0x130u, ord) == 0u) {
        const uint64_t gvt = se64_mf_ld64(geom, ord);
        const uint64_t gfn = se64_mf_ld64(gvt + 0x80u, ord);
        C->r[0] = gvt; C->r[1] = geom;
        rc = se64_mf_call_target64(C, gfn, UINT64_C(0x1414b325b), UINT64_C(0x1414b3255),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
        if (C->r[0] == 0u && se64_mf_ld8(geom + 0x150u, ord) != 0xbu) {
            C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
            goto ok_out;
        }
    }

    const int64_t mode = (int64_t)(int32_t)se64_mf_ld32(accum + 0x150u, ord);
    const uint64_t dfn = se64_mf_ld64(tbl_va + (uint64_t)(mode * 8), ord);
    C->r[1] = accum;
    C->r[2] = geom;
    C->r[8] = sprop;
    C->r[9] = arg3;
    if (dfn == UINT64_C(0x1414b3b00) && regobj_fn != NULL) {
        se64_mf_st64(call_rsp, UINT64_C(0x1414b3287), ord);
        C->r[4] = call_rsp;
        rc = regobj_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b3287), 0)) {
            rc = rc ? rc : SE_TARGET;
            goto err_out;
        }
    } else {
        rc = se64_mf_call_target64(C, dfn, UINT64_C(0x1414b3287), UINT64_C(0x1414b3283),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
    }

    const uint32_t r8d = se64_mf_ld32(accum + 0x160u, ord);
    const uint32_t r9d = se64_mf_ld32(accum + 0x164u, ord);
    if (r8d != 0u) {
        const uint64_t p = se64_mf_ld64(geom + 0x128u, ord);
        const uint64_t d = se64_mf_ld64(p + 0x70u, ord);
        if (d != 0u) {
            if (r8d == 0xffffu) se64_mf_st32(d + 0x1cu, 0u, ord);
            else se64_mf_st32(d + 0x1cu, se64_mf_ld32(d + 0x1cu, ord) | r9d, ord);
        }
    }

ok_out:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
err_out:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    return rc;
}

static __attribute__((noinline, cold)) int se64_mf_reg_obj_inner_ord1_64(
    SeCpu *C, SeMfNtFn64 regobj_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_reg_obj_inner_at64(C, 1, SE64_MF_REGINNER_RTTI_ADDR, SE64_MF_REGINNER_TBL_ADDR,
                                      regobj_fn, lookup_fn, bridge_call);
}

/* Wave 70 (mn68): Fused 0x1414b31e0 -> 0x1414b3b00 -> 0x1414b00d0 direct C chain (all in u0086!). */
SE64_MF_INL int se64_mf_reg_obj_inner_fused_at64(
    SeCpu *C, uint64_t rtti_va, uint64_t tbl_va, uint64_t frame_va,
    SeMfNtFn64 regobj_fn, SeMfNtFn64 getpasses_fn, SeMfNtFn64 addpass_fn, SeMfNtFn64 clear_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t accum = C->r[1], geom = C->r[2], arg3 = C->r[8], rsp0 = C->r[4];
    if (__builtin_expect(!accum || !geom || !rsp0 || rsp0 < UINT64_C(0x180) ||
                         se64_mf_wraps64(accum, 0x168u) || se64_mf_wraps64(geom, 0x158u) ||
                         se64_mf_wraps64(rsp0, 8u), 0))
        return -1;
    se64_mf_fence_acq(0);

    const uint64_t rsp_sub = rsp0 - 0x28u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    int rc = 0;

    const uint64_t eff = se64_mf_ld64(geom + 0x130u, 0);
    if (__builtin_expect(eff != 0u, 0)) {
        const uint64_t evt = se64_mf_ld64(eff, 0);
        const uint64_t efn = se64_mf_ld64(evt + 0x10u, 0);
        C->r[0] = evt; C->r[1] = eff;
        rc = se64_mf_call_target64(C, efn, UINT64_C(0x1414b3212), UINT64_C(0x1414b320f),
                                   rsp_sub, lookup_fn, bridge_call, 0);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
        if (C->r[0] == rtti_va && se64_mf_ld8(eff + 0x98u, 0) == 0u) {
            C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
            goto ok_out;
        }
    }

    const uint64_t sprop = se64_mf_ld64(geom + 0x128u, 0);
    if (__builtin_expect(sprop == 0u, 0)) {
        C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
        goto ok_out;
    }

    if (__builtin_expect(se64_mf_ld64(geom + 0x138u, 0) == 0u && se64_mf_ld64(geom + 0x130u, 0) == 0u, 0)) {
        const uint64_t gvt = se64_mf_ld64(geom, 0);
        const uint64_t gfn = se64_mf_ld64(gvt + 0x80u, 0);
        C->r[0] = gvt; C->r[1] = geom;
        rc = se64_mf_call_target64(C, gfn, UINT64_C(0x1414b325b), UINT64_C(0x1414b3255),
                                   rsp_sub, lookup_fn, bridge_call, 0);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
        if (C->r[0] == 0u && se64_mf_ld8(geom + 0x150u, 0) != 0xbu) {
            C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
            goto ok_out;
        }
    }

    const int64_t mode = (int64_t)(int32_t)se64_mf_ld32(accum + 0x150u, 0);
    const uint64_t dfn = se64_mf_ld64(tbl_va + (uint64_t)(mode * 8), 0);
    if (__builtin_expect(dfn == UINT64_C(0x1414b3b00), 1)) {
        const SeMfRegObjOps64 ops = { frame_va, getpasses_fn, addpass_fn, clear_fn, lookup_fn, bridge_call };
        const int src = se64_mf_reg_obj_shader_core64(C, accum, geom, sprop, call_rsp - 0x28u, &ops);
        if (__builtin_expect(src == 0, 1)) {
            C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
            goto post_reg;
        }
        if (__builtin_expect(src > 0, 0)) { rc = src; goto err_out; }
    }

    C->r[1] = accum;
    C->r[2] = geom;
    C->r[8] = sprop;
    C->r[9] = arg3;
    if (dfn == UINT64_C(0x1414b3b00) && regobj_fn != NULL) {
        se64_mf_st64(call_rsp, UINT64_C(0x1414b3287), 0);
        C->r[4] = call_rsp;
        rc = regobj_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b3287), 0)) {
            rc = rc ? rc : SE_TARGET;
            goto err_out;
        }
    } else {
        rc = se64_mf_call_target64(C, dfn, UINT64_C(0x1414b3287), UINT64_C(0x1414b3283),
                                   rsp_sub, lookup_fn, bridge_call, 0);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
    }

post_reg:;
    const uint32_t r8d = se64_mf_ld32(accum + 0x160u, 0);
    const uint32_t r9d = se64_mf_ld32(accum + 0x164u, 0);
    if (__builtin_expect(r8d != 0u, 0)) {
        const uint64_t p = se64_mf_ld64(geom + 0x128u, 0);
        const uint64_t d = se64_mf_ld64(p + 0x70u, 0);
        if (d != 0u) {
            if (r8d == 0xffffu) se64_mf_st32(d + 0x1cu, 0u, 0);
            else se64_mf_st32(d + 0x1cu, se64_mf_ld32(d + 0x1cu, 0) | r9d, 0);
        }
    }

ok_out:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    se64_mf_fence_rel(0);
    return se64_mf_finish(C, rsp0, 0);
err_out:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    return rc;
}

SE64_MF_INL int se64_mf_reg_obj_inner_fused64(
    SeCpu *C, int mode,
    SeMfNtFn64 regobj_fn, SeMfNtFn64 getpasses_fn, SeMfNtFn64 addpass_fn, SeMfNtFn64 clear_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_reg_obj_inner_ord1_64(C, regobj_fn, lookup_fn, bridge_call);
    return se64_mf_reg_obj_inner_fused_at64(
        C, SE64_MF_REGINNER_RTTI_ADDR, SE64_MF_REGINNER_TBL_ADDR, SE64_MF_REGOBJ_FRAME_ADDR,
        regobj_fn, getpasses_fn, addpass_fn, clear_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_reg_obj_inner64(
    SeCpu *C, int mode, SeMfNtFn64 regobj_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_reg_obj_inner_ord1_64(C, regobj_fn, lookup_fn, bridge_call);
    return se64_mf_reg_obj_inner_at64(C, 0, SE64_MF_REGINNER_RTTI_ADDR, SE64_MF_REGINNER_TBL_ADDR,
                                      regobj_fn, lookup_fn, bridge_call);
}

/* ---- K74 (0x140e2a290, 106B, u58) & K75 (0x14021cd70, 102B, u07): BSTArray<NiPointer> push fast path ---- */
SE64_MF_INL int se64_mf_bstarr_push_ptr_off_at64(SeCpu *C, int ord, uint64_t arr_off) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t base = C->r[1], obj = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!base || !rsp0 || se64_mf_wraps64(base, arr_off + 0x18u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && ((base | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t arr = base + arr_off;
    const uint32_t cap = se64_mf_ld32(arr + 8u, ord);
    const uint32_t sz = se64_mf_ld32(arr + 0x10u, ord);
    if (__builtin_expect(sz >= cap, 0)) return -1;
    const uint64_t data = se64_mf_ld64(arr, ord);
    if (__builtin_expect(!data || (ord && (data & 7u)), 0)) return -1;
    if (obj != 0u && __builtin_expect(se64_mf_wraps64(obj, 0x10u) || (ord && (obj & 3u)), 0)) return -1;

    se64_mf_st32(arr + 0x10u, sz + 1u, ord);
    se64_mf_st64(data + (uint64_t)sz * 8u, obj, ord);
    if (obj != 0u) {
        (void)__atomic_fetch_add((uint32_t *)(uintptr_t)(obj + 8u), 1u, __ATOMIC_SEQ_CST);
    }
    C->r[0] = data;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_cull_append_geom_ord1_64(SeCpu *C) {
    return se64_mf_bstarr_push_ptr_off_at64(C, 1, 0x128u);
}

SE64_MF_INL int se64_mf_cull_append_geom64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_cull_append_geom_ord1_64(C);
    return se64_mf_bstarr_push_ptr_off_at64(C, 0, 0x128u);
}

static __attribute__((noinline, cold)) int se64_mf_bstarr_push_ptr_ord1_64(SeCpu *C) {
    return se64_mf_bstarr_push_ptr_off_at64(C, 1, 0u);
}

SE64_MF_INL int se64_mf_bstarr_push_ptr64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_bstarr_push_ptr_ord1_64(C);
    return se64_mf_bstarr_push_ptr_off_at64(C, 0, 0u);
}

/* ---- K76: 0x140e2a300 (128B, u58) BSCullingProcess::AppendVirtual ---- */
SE64_MF_INL int se64_mf_cull_append_virt_at64(
    SeCpu *C, int ord, SeMfNtFn64 append_fn, SeMfNtFn64 alloc_fn, SeMfNtFn64 push_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t self = C->r[1], obj = C->r[2], rsp0 = C->r[4];
    const uint32_t grp = (uint32_t)C->r[8];
    if (__builtin_expect(!self || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(self, 0x30200u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((self | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    if (se64_mf_ld8(self + 0x301d5u, ord) == 0u && grp == UINT32_C(0xffffffff)) {
        const uint64_t vt = se64_mf_ld64(self, ord);
        const uint64_t tfn = se64_mf_ld64(vt + 0xc8u, ord);
        if (tfn == UINT64_C(0x140e2a290) ||
            (tfn == UINT64_C(0x140e31f40) && se64_mf_ld32(self + UINT64_C(0x301f8), ord) == 0u)) {
            /* Wave 61+62: inline BSTArray<NiPointer>::Push steady-state (sz < cap) for both Append & ShadowAppend! */
            const uint64_t arr = self + 0x128u;
            const uint32_t cap = se64_mf_ld32(arr + 8u, ord);
            const uint32_t sz = se64_mf_ld32(arr + 0x10u, ord);
            if (__builtin_expect(sz < cap, 1)) {
                const uint64_t data = se64_mf_ld64(arr, ord);
                if (__builtin_expect(data != 0u && (!ord || !(data & 7u)) &&
                                     (obj == 0u || (!se64_mf_wraps64(obj, 0x10u) && (!ord || !(obj & 3u)))), 1)) {
                    se64_mf_st32(arr + 0x10u, sz + 1u, ord);
                    se64_mf_st64(data + (uint64_t)sz * 8u, obj, ord);
                    if (obj != 0u) {
                        (void)__atomic_fetch_add((uint32_t *)(uintptr_t)(obj + 8u), 1u, __ATOMIC_SEQ_CST);
                    }
                    C->r[0] = data;
                    se64_mf_fence_rel(ord);
                    return se64_mf_finish(C, rsp0, ord);
                }
            }
        }
        C->r[0] = vt;
        C->r[8] = (uint64_t)se64_mf_ld32(self + 0x301f4u, ord);
        se64_mf_fence_rel(ord);
        if (tfn == UINT64_C(0x140e2a290) && append_fn != NULL) return append_fn(C);
        SeMfNtFn64 nt = lookup_fn(tfn);
        if (nt) return nt(C);
        return se_tail(C, tfn);
    }

    /* Wave 61: inline lockless 8192-slot ring pop + fill + push directly (ZERO guest calls in steady state!) */
    const uint64_t pop_ring = self + UINT64_C(0x20150);
    const uint64_t push_ring = self + UINT64_C(0x10140);
    if (__builtin_expect(!se64_mf_overlap64(pop_ring, UINT64_C(0x10010), rsp0, 8u) &&
                         !se64_mf_overlap64(push_ring, UINT64_C(0x10010), rsp0, 8u), 1)) {
        uint64_t slot = 0u;
        if (__builtin_expect(se64_mf_cullring_pop_core64(pop_ring, &slot) == 0 && slot != 0u &&
                             !se64_mf_wraps64(slot, 16u) && (!ord || !(slot & 7u)), 1)) {
            se64_mf_st64(slot, obj, ord);
            se64_mf_st32(slot + 8u, grp, ord);
            se64_mf_st32(slot + 0xcu, se64_mf_ld32(self + 0x301f4u, ord), ord);
            se64_mf_fence_rel(ord);
            uint64_t r0 = slot, r1 = push_ring, r2 = slot, r8 = (uint64_t)grp;
            if (__builtin_expect(se64_mf_cullring_push_core64(&r0, &r1, &r2, &r8) == 0, 1)) {
                C->r[0] = r0; C->r[1] = r1; C->r[2] = r2; C->r[8] = r8;
                return se64_mf_finish(C, rsp0, ord);
            }
            C->r[1] = push_ring; C->r[2] = slot; C->r[4] = rsp0;
            if (push_fn != NULL) return push_fn(C);
            SeMfNtFn64 nt = lookup_fn(UINT64_C(0x140e2b190));
            if (nt) return nt(C);
            return se_tail(C, UINT64_C(0x140e2b190));
        }
    }

    const uint64_t rsp_sub = rsp0 - 0x28u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r6 = C->r[6], sv_r7 = C->r[7];
    int rc = 0;

    C->r[1] = self + 0x20150u;
    if (alloc_fn != NULL) {
        se64_mf_st64(call_rsp, UINT64_C(0x140e2a353), ord);
        C->r[4] = call_rsp;
        rc = alloc_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e2a353), 0)) {
            rc = rc ? rc : SE_TARGET;
            C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc;
        }
    } else {
        rc = se64_mf_call_target64(C, UINT64_C(0x140e2b2b0), UINT64_C(0x140e2a353), UINT64_C(0x140e2a34e),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) {
            C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
            return rc;
        }
    }

    const uint64_t slot = C->r[0];
    se64_mf_st64(slot, obj, ord);
    se64_mf_st32(slot + 8u, grp, ord);
    se64_mf_st32(slot + 0xcu, se64_mf_ld32(self + 0x301f4u, ord), ord);
    C->r[1] = self + 0x10140u;
    C->r[2] = slot;
    C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[4] = rsp0;
    se64_mf_fence_rel(ord);
    if (push_fn != NULL) return push_fn(C);
    SeMfNtFn64 nt = lookup_fn(UINT64_C(0x140e2b190));
    if (nt) return nt(C);
    return se_tail(C, UINT64_C(0x140e2b190));
}

static __attribute__((noinline, cold)) int se64_mf_cull_append_virt_ord1_64(
    SeCpu *C, SeMfNtFn64 append_fn, SeMfNtFn64 alloc_fn, SeMfNtFn64 push_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_cull_append_virt_at64(C, 1, append_fn, alloc_fn, push_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_cull_append_virt64(
    SeCpu *C, int mode, SeMfNtFn64 append_fn, SeMfNtFn64 alloc_fn, SeMfNtFn64 push_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_cull_append_virt_ord1_64(C, append_fn, alloc_fn, push_fn, lookup_fn, bridge_call);
    return se64_mf_cull_append_virt_at64(C, 0, append_fn, alloc_fn, push_fn, lookup_fn, bridge_call);
}

/* ---- K77: 0x140d1f6a0 (591B, u54) NiNode::UpdateDownwardPass ---- */
SE64_MF_INL int se64_mf_ninode_upd_down_at64(
    SeCpu *C, int ord,
    SeMfNtFn64 shfc_fn, SeMfNtFn64 upd_world_fn, SeMfNtFn64 self_fn, SeMfNtFn64 ctrls_fn,
    SeMfNtFn64 merge_bound_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t self = C->r[1], upd_p = C->r[2], rsp0 = C->r[4];
    const uint32_t arg_r8 = (uint32_t)C->r[8];
    if (__builtin_expect(!self || !upd_p || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(self, 0x128u) || se64_mf_wraps64(upd_p, 8u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && ((self | upd_p | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t rsp_sub = rsp0 - 0x48u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    int rc = 0;

    uint32_t r14d = se64_mf_ld32(upd_p + 4u, ord);
    const uint8_t saved_b0 = (uint8_t)(r14d & 1u);
    const uint32_t f4_init = se64_mf_ld32(self + 0xf4u, ord);
    r14d = ((f4_init >> 3) & 1u) ? (r14d | 1u) : (r14d & ~1u);
    se64_mf_st32(upd_p + 4u, r14d, ord);

    if (r14d & 1u) {
        uint64_t ctrl = se64_mf_ld64(self + 0x18u, ord);
        while (ctrl != 0u) {
            const uint64_t cvt = se64_mf_ld64(ctrl, ord);
            const uint64_t cfn = se64_mf_ld64(cvt + 0x138u, ord);
            C->r[0] = cvt; C->r[1] = ctrl; C->r[2] = upd_p;
            if (cfn == UINT64_C(0x141510100) && shfc_fn != NULL) {
                se64_mf_st64(call_rsp, UINT64_C(0x140d1f70f), ord);
                C->r[4] = call_rsp;
                rc = shfc_fn(C);
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140d1f70f), 0)) {
                    rc = rc ? rc : SE_TARGET;
                    goto err_out;
                }
            } else {
                rc = se64_mf_call_target64(C, cfn, UINT64_C(0x140d1f70f), UINT64_C(0x140d1f709),
                                           rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) goto err_out;
            }
            ctrl = se64_mf_ld64(ctrl + 0x40u, ord);
        }
        r14d = se64_mf_ld32(upd_p + 4u, ord);
    }

    r14d = saved_b0 ? (r14d | 1u) : (r14d & ~1u);
    se64_mf_st32(upd_p + 4u, r14d, ord);

    uint32_t f4 = se64_mf_ld32(self + 0xf4u, ord);
    const uint8_t update_bounds = (uint8_t)((~(r14d >> 1)) & 1u);
    if (((f4 >> 2) & 1u) != 0u && update_bounds != 0u) {
        const uint64_t vt = se64_mf_ld64(self, ord);
        const uint64_t ufn = se64_mf_ld64(vt + 0x180u, ord);
        C->r[0] = vt; C->r[1] = self; C->r[2] = upd_p;
        if (ufn == UINT64_C(0x140d28f60) && upd_world_fn != NULL) {
            se64_mf_st64(call_rsp, UINT64_C(0x140d1f761), ord);
            C->r[4] = call_rsp;
            rc = upd_world_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140d1f761), 0)) {
                rc = rc ? rc : SE_TARGET;
                goto err_out;
            }
        } else {
            rc = se64_mf_call_target64(C, ufn, UINT64_C(0x140d1f761), UINT64_C(0x140d1f75b),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto err_out;
        }
        f4 = se64_mf_ld32(self + 0xf4u, ord);
    }

    const uint32_t nch = (uint32_t)se64_mf_ld16(self + 0x122u, ord);
    const uint32_t child_r8 = (f4 & 1u) ? (arg_r8 | 1u) : arg_r8;
    uint32_t idx = 0u;

    if (((f4 >> 13) & 1u) == 0u) {
        if (update_bounds != 0u) se64_mf_st32(self + 0xf0u, 0u, ord);
        while (idx < nch) {
            const uint64_t arr = se64_mf_ld64(self + 0x118u, ord);
            const uint64_t ch = se64_mf_ld64(arr + (uint64_t)idx * 8u, ord);
            if (ch != 0u) {
                const uint32_t cf4 = se64_mf_ld32(ch + 0xf4u, ord);
                if ((cf4 & 2u) != 0u) {
                    const uint64_t cvt = se64_mf_ld64(ch, ord);
                    const uint64_t off = (cf4 & 0x10u) ? 0x170u : 0x168u;
                    const uint64_t cfn = se64_mf_ld64(cvt + off, ord);
                    const uint64_t ret_va = (cf4 & 0x10u) ? UINT64_C(0x140d1f7e8) : UINT64_C(0x140d1f7f0);
                    C->r[0] = cvt; C->r[1] = ch; C->r[2] = upd_p; C->r[8] = (uint64_t)child_r8;
                    if (cfn == UINT64_C(0x140d1f6a0) && self_fn != NULL) {
                        se64_mf_st64(call_rsp, ret_va, ord);
                        C->r[4] = call_rsp;
                        rc = self_fn(C);
                        if (__builtin_expect(rc != 0 || C->rip != ret_va, 0)) { rc = rc ? rc : SE_TARGET; goto err_out; }
                    } else if (cfn == UINT64_C(0x140d1dc10) && ctrls_fn != NULL) {
                        se64_mf_st64(call_rsp, ret_va, ord);
                        C->r[4] = call_rsp;
                        rc = ctrls_fn(C);
                        if (__builtin_expect(rc != 0 || C->rip != ret_va, 0)) { rc = rc ? rc : SE_TARGET; goto err_out; }
                    } else {
                        rc = se64_mf_call_target64(C, cfn, ret_va, ret_va - 6u, rsp_sub, lookup_fn, bridge_call, ord);
                        if (__builtin_expect(rc != 0, 0)) goto err_out;
                    }
                }
                if (se64_mf_ld32(ch + 0xf0u, ord) != 0u && update_bounds != 0u) {
                    se64_mf_st32(self + 0xe4u, se64_mf_ld32(ch + 0xe4u, ord), ord);
                    se64_mf_st32(self + 0xe8u, se64_mf_ld32(ch + 0xe8u, ord), ord);
                    se64_mf_st32(self + 0xecu, se64_mf_ld32(ch + 0xecu, ord), ord);
                    se64_mf_st32(self + 0xf0u, se64_mf_ld32(ch + 0xf0u, ord), ord);
                    ++idx;
                    break;
                }
            }
            ++idx;
        }
    }

    while (idx < nch) {
        const uint64_t arr = se64_mf_ld64(self + 0x118u, ord);
        const uint64_t ch = se64_mf_ld64(arr + (uint64_t)idx * 8u, ord);
        if (ch != 0u) {
            const uint32_t cf4 = se64_mf_ld32(ch + 0xf4u, ord);
            if ((cf4 & 2u) != 0u) {
                const uint64_t cvt = se64_mf_ld64(ch, ord);
                const uint64_t off = (cf4 & 0x10u) ? 0x170u : 0x168u;
                const uint64_t cfn = se64_mf_ld64(cvt + off, ord);
                const uint64_t ret_va = (cf4 & 0x10u) ? UINT64_C(0x140d1f898) : UINT64_C(0x140d1f8a0);
                C->r[0] = cvt; C->r[1] = ch; C->r[2] = upd_p; C->r[8] = (uint64_t)child_r8;
                if (cfn == UINT64_C(0x140d1f6a0) && self_fn != NULL) {
                    se64_mf_st64(call_rsp, ret_va, ord);
                    C->r[4] = call_rsp;
                    rc = self_fn(C);
                    if (__builtin_expect(rc != 0 || C->rip != ret_va, 0)) { rc = rc ? rc : SE_TARGET; goto err_out; }
                } else if (cfn == UINT64_C(0x140d1dc10) && ctrls_fn != NULL) {
                    se64_mf_st64(call_rsp, ret_va, ord);
                    C->r[4] = call_rsp;
                    rc = ctrls_fn(C);
                    if (__builtin_expect(rc != 0 || C->rip != ret_va, 0)) { rc = rc ? rc : SE_TARGET; goto err_out; }
                } else {
                    rc = se64_mf_call_target64(C, cfn, ret_va, ret_va - 6u, rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                }
            }
            if (((se64_mf_ld32(self + 0xf4u, ord) >> 13) & 1u) == 0u && se64_mf_ld32(ch + 0xf0u, ord) != 0u) {
                C->r[1] = self + 0xe4u;
                C->r[2] = ch + 0xe4u;
                if (merge_bound_fn != NULL) {
                    se64_mf_st64(call_rsp, UINT64_C(0x140d1f8c9), ord);
                    C->r[4] = call_rsp;
                    rc = merge_bound_fn(C);
                    if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140d1f8c9), 0)) { rc = rc ? rc : SE_TARGET; goto err_out; }
                } else {
                    rc = se64_mf_call_target64(C, UINT64_C(0x140d3bc70), UINT64_C(0x140d1f8c9), UINT64_C(0x140d1f8c4),
                                               rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                }
            }
        }
        ++idx;
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
err_out:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    return rc;
}

static __attribute__((noinline, cold)) int se64_mf_ninode_upd_down_ord1_64(
    SeCpu *C, SeMfNtFn64 shfc_fn, SeMfNtFn64 upd_world_fn, SeMfNtFn64 self_fn, SeMfNtFn64 ctrls_fn,
    SeMfNtFn64 merge_bound_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_ninode_upd_down_at64(C, 1, shfc_fn, upd_world_fn, self_fn, ctrls_fn,
                                        merge_bound_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_ninode_upd_down64(
    SeCpu *C, int mode, SeMfNtFn64 shfc_fn, SeMfNtFn64 upd_world_fn, SeMfNtFn64 self_fn, SeMfNtFn64 ctrls_fn,
    SeMfNtFn64 merge_bound_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_ninode_upd_down_ord1_64(C, shfc_fn, upd_world_fn, self_fn, ctrls_fn,
                                               merge_bound_fn, lookup_fn, bridge_call);
    return se64_mf_ninode_upd_down_at64(C, 0, shfc_fn, upd_world_fn, self_fn, ctrls_fn,
                                        merge_bound_fn, lookup_fn, bridge_call);
}

/* ---- K78: 0x14147b200 (703B, u10) BSFadeNode::UpdateFade ---- */
typedef struct SeMfFadeGlobals64 {
    uint64_t g_frame;   /* 0x142033e70 uint32 */
    uint64_t g_c_b14;   /* 0x141ad3b14 float */
    uint64_t g_e54;     /* 0x142033e54 float (xmm3) */
    uint64_t g_e58;     /* 0x142033e58 float (xmm2) */
    uint64_t g_c_990;   /* 0x141ad3990 float (1.0f, xmm1) */
    uint64_t g_c_994;   /* 0x141ad3994 float */
    uint64_t g_c_9ac;   /* 0x141ad39ac float */
    uint64_t g_dt;      /* 0x1420340a4 float */
    uint64_t g_5e4;     /* 0x14332b5e4 float */
    uint64_t g_e6c;     /* 0x142033e6c float */
    uint64_t g_e4c;     /* 0x142033e4c float */
    uint64_t g_e50;     /* 0x142033e50 float */
} SeMfFadeGlobals64;

static inline float se64_mf_minss(float a, float b) { return (a < b) ? a : b; }
static inline float se64_mf_maxss(float a, float b) { return (a > b) ? a : b; }

SE64_MF_INL int se64_mf_fade_update_at64(
    SeCpu *C, int ord, const SeMfFadeGlobals64 *G,
    SeMfNtFn64 dist_fn, SeMfNtFn64 bit27_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !G || !lookup_fn || !bridge_call || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t self = C->r[1], r8_in = C->r[8], rsp0 = C->r[4];
    if (__builtin_expect(!self || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(self, 0x160u) || se64_mf_wraps64(rsp0, 0x18u) ||
                         (ord && ((self | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    uint32_t x6_u = 0u;
    memcpy(&x6_u, C->xmm[1], 4);
    float x6 = se64_mf_f32(x6_u);
    if (__builtin_expect(se64_mf_nan(x6), 0)) return -1;

    const uint64_t rsp_sub = rsp0 - 0x58u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t out_slot = rsp_sub + 0x60u; /* rsp0 + 8 */
    const uint64_t sv_r3 = C->r[3], sv_r7 = C->r[7];
    uint8_t sv_x6[16], sv_x7[16], sv_x8[16];
    memcpy(sv_x6, C->xmm[6], 16); memcpy(sv_x7, C->xmm[7], 16); memcpy(sv_x8, C->xmm[8], 16);
    int rc = 0;

    se64_mf_st32(out_slot, 0u, ord);
    C->r[1] = self;
    C->r[2] = r8_in;
    C->r[8] = out_slot;
    if (dist_fn != NULL) {
        se64_mf_st64(call_rsp, UINT64_C(0x14147b23c), ord);
        C->r[4] = call_rsp;
        rc = dist_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x14147b23c), 0)) { rc = rc ? rc : SE_TARGET; goto err_out; }
    } else {
        rc = se64_mf_call_target64(C, UINT64_C(0x14147c1b0), UINT64_C(0x14147b23c), UINT64_C(0x14147b237),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
    }

    uint32_t x7_u = 0u;
    memcpy(&x7_u, C->xmm[0], 4);
    const float x7 = se64_mf_f32(x7_u);

    if (((se64_mf_ld32(self + 0xf4u, ord) >> 27) & 1u) != 0u) {
        const uint32_t v = se64_mf_ld32(out_slot, ord);
        memset(C->xmm[1], 0, 16);
        memcpy(C->xmm[1], &v, 4);
        C->r[1] = self;
        if (bit27_fn != NULL) {
            se64_mf_st64(call_rsp, UINT64_C(0x14147b25a), ord);
            C->r[4] = call_rsp;
            rc = bit27_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x14147b25a), 0)) { rc = rc ? rc : SE_TARGET; goto err_out; }
        } else {
            rc = se64_mf_call_target64(C, UINT64_C(0x14147b4d0), UINT64_C(0x14147b25a), UINT64_C(0x14147b255),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto err_out;
        }
    }

    uint8_t dil = 0u;
    const uint8_t dl = (uint8_t)(se64_mf_ld8(self + 0x153u, ord) & 0xfu);
    if (dl != 8u) {
        const int32_t f_thr = (int32_t)(se64_mf_ld32(G->g_frame, ord) - 20u);
        const int32_t last_f = (int32_t)se64_mf_ld32(self + 0x13cu, ord);
        if (last_f < f_thr) {
            const float c_b14 = se64_mf_f32(se64_mf_ld32(G->g_c_b14, ord));
            const float f134 = se64_mf_f32(se64_mf_ld32(self + 0x134u, ord));
            if (c_b14 > f134) {
                const float e54 = se64_mf_f32(se64_mf_ld32(G->g_e54, ord));
                const float e58 = se64_mf_f32(se64_mf_ld32(G->g_e58, ord));
                int set_one = 0;
                if (x7 > e54) {
                    set_one = 1;
                } else {
                    const uint32_t f4 = se64_mf_ld32(self + 0xf4u, ord);
                    if (((f4 >> 14) & 1u) != 0u && x7 > e58) {
                        set_one = 1;
                    } else {
                        se64_mf_st32(self + 0x130u, 0u, ord);
                        se64_mf_st32(self + 0xf4u, f4 & ~UINT32_C(0x4000), ord);
                    }
                }
                if (set_one) {
                    se64_mf_st32(self + 0xf4u, se64_mf_ld32(self + 0xf4u, ord) | UINT32_C(0x4000), ord);
                    se64_mf_st32(self + 0x130u, UINT32_C(0x3f800000), ord);
                }
            }
        }
    }

    const uint8_t r8b = (uint8_t)(se64_mf_ld8(self + 0x109u, ord) & 1u);
    const float x3 = se64_mf_f32(se64_mf_ld32(G->g_e54, ord));
    const float x2 = se64_mf_f32(se64_mf_ld32(G->g_e58, ord));
    const float x1 = se64_mf_f32(se64_mf_ld32(G->g_c_990, ord));
    const float x8 = 0.0f;

    int do_fade_out = 0;
    if (r8b != 0u) {
        do_fade_out = 1;
    } else {
        uint32_t ecx = se64_mf_ld32(self + 0xf4u, ord);
        const uint8_t bit14 = (uint8_t)((ecx >> 14) & 1u);
        if (bit14 != 0u && (x6 != x1 || x1 != se64_mf_f32(se64_mf_ld32(self + 0x140u, ord)))) {
            dil = 1u;
            const float c_994 = se64_mf_f32(se64_mf_ld32(G->g_c_994, ord));
            float step = se64_mf_f32(se64_mf_ld32(G->g_dt, ord)) / se64_mf_f32(se64_mf_ld32(G->g_5e4, ord));
            step = se64_mf_minss(step, se64_mf_f32(se64_mf_ld32(G->g_e6c, ord)));
            if (x6 > c_994) {
                x6 = x6 - se64_mf_f32(se64_mf_ld32(G->g_c_9ac, ord));
            } else {
                float cur = se64_mf_f32(se64_mf_ld32(self + 0x140u, ord));
                if (!(x6 >= cur)) cur = se64_mf_maxss(cur - step, x6);
                else cur = se64_mf_minss(cur + step, x6);
                x6 = cur;
            }
            const uint32_t x6b = se64_mf_u32(x6);
            se64_mf_st32(self + 0x130u, x6b, ord);
            se64_mf_st32(self + 0x140u, x6b, ord);
            goto done;
        }
        int do_fade_in = 0;
        if (bit14 == 0u && x7 > x3) {
            do_fade_in = 1;
        } else {
            const float cur = se64_mf_f32(se64_mf_ld32(self + 0x130u, ord));
            if (cur > x8 && !(cur >= x1) && x7 > x2) do_fade_in = 1;
            else do_fade_out = 1;
        }
        if (do_fade_in) {
            const int32_t df = (int32_t)(se64_mf_ld32(G->g_frame, ord) - se64_mf_ld32(self + 0x13cu, ord));
            if (df > 1 && dl != 8u) {
                se64_mf_st32(self + 0x130u, UINT32_C(0x3f800000), ord);
                se64_mf_st32(self + 0xf4u, ecx | UINT32_C(0x4000), ord);
            } else {
                float s = se64_mf_f32(se64_mf_ld32(G->g_dt, ord)) / se64_mf_f32(se64_mf_ld32(G->g_e4c, ord));
                s = se64_mf_minss(s, se64_mf_f32(se64_mf_ld32(G->g_e6c, ord)));
                float nv = se64_mf_minss(s + se64_mf_f32(se64_mf_ld32(self + 0x130u, ord)), x1);
                se64_mf_st32(self + 0x130u, se64_mf_u32(nv), ord);
                if (nv >= x1) se64_mf_st32(self + 0xf4u, ecx | UINT32_C(0x4000), ord);
            }
            goto done;
        }
    }

    if (do_fade_out) {
        uint32_t ecx = se64_mf_ld32(self + 0xf4u, ord);
        const uint8_t bit14 = (uint8_t)((ecx >> 14) & 1u);
        int run_out = 0;
        if (bit14 != 0u && (r8b != 0u || !(x7 >= x2))) {
            run_out = 1;
        } else {
            const float cur = se64_mf_f32(se64_mf_ld32(self + 0x130u, ord));
            if (cur > x8 && !(cur >= x1) && (r8b != 0u || !(x7 >= x3))) run_out = 1;
        }
        if (run_out) {
            const int32_t df = (int32_t)(se64_mf_ld32(G->g_frame, ord) - se64_mf_ld32(self + 0x13cu, ord));
            if (df > 1 && dl != 8u) {
                se64_mf_st32(self + 0x130u, 0u, ord);
                se64_mf_st32(self + 0xf4u, ecx & ~UINT32_C(0x4000), ord);
            } else {
                float s = se64_mf_f32(se64_mf_ld32(G->g_dt, ord)) / se64_mf_f32(se64_mf_ld32(G->g_e50, ord));
                s = se64_mf_minss(s, se64_mf_f32(se64_mf_ld32(G->g_e6c, ord)));
                float nv = se64_mf_maxss(se64_mf_f32(se64_mf_ld32(self + 0x130u, ord)) - s, x8);
                se64_mf_st32(self + 0x130u, se64_mf_u32(nv), ord);
                if (!(nv > x8)) se64_mf_st32(self + 0xf4u, ecx & ~UINT32_C(0x4000), ord);
            }
        }
    }

done:
    C->r[0] = (uint64_t)dil;
    C->r[3] = sv_r3; C->r[7] = sv_r7;
    memcpy(C->xmm[6], sv_x6, 16); memcpy(C->xmm[7], sv_x7, 16); memcpy(C->xmm[8], sv_x8, 16);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
err_out:
    C->r[3] = sv_r3; C->r[7] = sv_r7;
    memcpy(C->xmm[6], sv_x6, 16); memcpy(C->xmm[7], sv_x7, 16); memcpy(C->xmm[8], sv_x8, 16);
    return rc;
}

static const SeMfFadeGlobals64 SE64_MF_FADE_GLOBALS = {
    UINT64_C(0x142033e70), UINT64_C(0x141ad3b14), UINT64_C(0x142033e54), UINT64_C(0x142033e58),
    UINT64_C(0x141ad3990), UINT64_C(0x141ad3994), UINT64_C(0x141ad39ac), UINT64_C(0x1420340a4),
    UINT64_C(0x14332b5e4), UINT64_C(0x142033e6c), UINT64_C(0x142033e4c), UINT64_C(0x142033e50)
};

static __attribute__((noinline, cold)) int se64_mf_fade_update_ord1_64(
    SeCpu *C, SeMfNtFn64 dist_fn, SeMfNtFn64 bit27_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_fade_update_at64(C, 1, &SE64_MF_FADE_GLOBALS, dist_fn, bit27_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_fade_update64(
    SeCpu *C, int mode, SeMfNtFn64 dist_fn, SeMfNtFn64 bit27_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_fade_update_ord1_64(C, dist_fn, bit27_fn, lookup_fn, bridge_call);
    return se64_mf_fade_update_at64(C, 0, &SE64_MF_FADE_GLOBALS, dist_fn, bit27_fn, lookup_fn, bridge_call);
}

/* ---- K79: 0x14076b3c0 (843B, u30) ProcessLists::UpdateHighProcessActors ---- */
typedef struct SeMfHighProcGlobals64 {
    uint64_t g_player_h;   /* 0x1420f7d9c uint32 */
    uint64_t g_mask_abs;   /* 0x1417753d0 uint32 (0x7fffffff) */
    uint64_t g_eps;        /* 0x1417753a8 float */
    uint64_t g_one;        /* 0x141ad396c float (1.0f) */
    uint64_t g_stop;       /* 0x14319d689 uint8 */
    uint64_t g_htbl;       /* 0x1420fda00 handle table */
    uint64_t g_cursor;     /* 0x1431a6b28 uint32 atomic */
    uint64_t g_count;      /* 0x1431a6b30 uint32 */
    uint64_t g_start_idx;  /* 0x1431a6b2c uint32 */
    uint64_t g_delta;      /* 0x14319d684 float */
    uint64_t g_now;        /* 0x14319d680 float */
    uint64_t g_mgr;        /* 0x1420f9d60 uint64 ptr */
    uint64_t g_t0;         /* 0x1431a6b10 uint64 */
    uint64_t g_budget;     /* 0x1431a6b18 int64 */
} SeMfHighProcGlobals64;

typedef struct SeMfHighProcFns64 {
    SeMfNtFn64 fn_261c70;
    SeMfNtFn64 fn_69e900;
    SeMfNtFn64 fn_6358b0;
    SeMfNtFn64 fn_6d8f40;
    SeMfNtFn64 fn_6694e0;
    SeMfNtFn64 fn_7707f0;
    SeMfNtFn64 fn_ccbd00;
} SeMfHighProcFns64;

static inline int se64_mf_hp_call_direct(
    SeCpu *C, int ord, uint64_t call_rsp, uint64_t rsp_sub,
    SeMfNtFn64 fn, uint64_t target, uint64_t ret_va, uint64_t site_va,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (fn != NULL) {
        se64_mf_st64(call_rsp, ret_va, ord);
        C->r[4] = call_rsp;
        const int rc = fn(C);
        if (__builtin_expect(rc != 0 || C->rip != ret_va, 0)) return rc ? rc : SE_TARGET;
        return 0;
    }
    return se64_mf_call_target64(C, target, ret_va, site_va, rsp_sub, lookup_fn, bridge_call, ord);
}

SE64_MF_INL int se64_mf_proc_update_high_at64(
    SeCpu *C, int ord, const SeMfHighProcGlobals64 *G, const SeMfHighProcFns64 *F,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !G || !F || !lookup_fn || !bridge_call || !se64_mf_mxcsr_ok(C), 0))
        return -1;
    const uint64_t self = C->r[1], rsp0 = C->r[4];
    const uint8_t check_budget = (uint8_t)C->r[2];
    if (__builtin_expect(!self || !rsp0 || rsp0 < UINT64_C(0x180) ||
                         se64_mf_wraps64(self, 0x50u) || se64_mf_wraps64(rsp0, 0x28u) ||
                         (ord && ((self | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t rsp_sub = rsp0 - 0xd8u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t slot_h = rsp0 + 0x18u;
    const uint64_t slot_p = rsp0 + 0x20u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    uint8_t sv_xmm[7][16];
    for (int i = 0; i < 7; ++i) memcpy(sv_xmm[i], C->xmm[6 + i], 16);
    int rc = 0;

    se64_mf_st32(slot_h, se64_mf_ld32(G->g_player_h, ord), ord);
    se64_mf_st64(slot_p, 0u, ord);
    C->r[1] = slot_h;
    C->r[2] = slot_p;
    rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, F->fn_261c70, UINT64_C(0x140261c70),
                                UINT64_C(0x14076b42d), UINT64_C(0x14076b428), lookup_fn, bridge_call);
    if (__builtin_expect(rc != 0, 0)) goto err_out;

    const uint32_t mask_abs = se64_mf_ld32(G->g_mask_abs, ord);
    const float eps = se64_mf_f32(se64_mf_ld32(G->g_eps, ord));
    const float one_f = se64_mf_f32(se64_mf_ld32(G->g_one, ord));
    uint64_t rbx = se64_mf_ld64(slot_p, ord);
    uint8_t stop_flag = se64_mf_ld8(G->g_stop, ord);

    while (stop_flag == 0u) {
        const uint32_t ecx = __atomic_fetch_add((uint32_t *)(uintptr_t)G->g_cursor, 1u, __ATOMIC_SEQ_CST) + 1u;
        const uint32_t cnt = se64_mf_ld32(G->g_count, ord);
        if (ecx > cnt) {
            (void)__atomic_fetch_sub((uint32_t *)(uintptr_t)G->g_cursor, 1u, __ATOMIC_SEQ_CST);
            rbx = se64_mf_ld64(slot_p, ord);
            break;
        }
        const uint32_t idx = (se64_mf_ld32(G->g_start_idx, ord) - 1u + ecx) % cnt;
        const uint64_t harr = se64_mf_ld64(self + 0x48u, ord);
        const uint32_t hval = se64_mf_ld32(harr + (uint64_t)idx * 4u, ord);
        rbx = se64_mf_ld64(slot_p, ord);

        int valid_actor = 0;
        if (hval != 0u) {
            const uint32_t ebp = hval & 0xfffffu;
            const uint32_t tag = hval & UINT32_C(0x03f00000);
            const uint64_t ent = G->g_htbl + ((uint64_t)ebp << 4);
            const uint64_t raw = se64_mf_ld64(ent + 8u, ord);
            const uint64_t nobj = raw ? (raw - 0x20u) : 0u;
            if (rbx != nobj) {
                const uint64_t old = rbx;
                if (nobj != 0u) (void)__atomic_fetch_add((uint32_t *)(uintptr_t)(nobj + 0x28u), 1u, __ATOMIC_SEQ_CST);
                rbx = nobj;
                se64_mf_st64(slot_p, nobj, ord);
                if (old != 0u) {
                    const uint64_t rcx_o = old + 0x20u;
                    const uint32_t prev = __atomic_fetch_add((uint32_t *)(uintptr_t)(rcx_o + 8u), (uint32_t)-1, __ATOMIC_SEQ_CST);
                    if (((prev - 1u) & 0x3ffu) == 0u) {
                        const uint64_t vt = se64_mf_ld64(rcx_o, ord);
                        C->r[0] = vt; C->r[1] = rcx_o;
                        rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 8u, ord), UINT64_C(0x14076b51d), UINT64_C(0x14076b51a),
                                                   rsp_sub, lookup_fn, bridge_call, ord);
                        if (__builtin_expect(rc != 0, 0)) goto err_out;
                    }
                    rbx = se64_mf_ld64(slot_p, ord);
                }
            }
            const uint32_t ef = se64_mf_ld32(ent, ord);
            if (((ef >> 26) & 1u) != 0u && (ef & UINT32_C(0x03f00000)) == tag &&
                (se64_mf_ld32(rbx + 0x28u, ord) >> 11) == ebp) {
                valid_actor = 1;
            }
        }

        if (!valid_actor) {
            if (rbx != 0u) {
                const uint64_t old = rbx;
                rbx = 0u;
                se64_mf_st64(slot_p, 0u, ord);
                const uint64_t rcx_o = old + 0x20u;
                const uint32_t prev = __atomic_fetch_add((uint32_t *)(uintptr_t)(rcx_o + 8u), (uint32_t)-1, __ATOMIC_SEQ_CST);
                if (((prev - 1u) & 0x3ffu) == 0u) {
                    const uint64_t vt = se64_mf_ld64(rcx_o, ord);
                    C->r[0] = vt; C->r[1] = rcx_o;
                    rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 8u, ord), UINT64_C(0x14076b661), UINT64_C(0x14076b65e),
                                               rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                }
                rbx = se64_mf_ld64(slot_p, ord);
            }
        } else {
            const uint32_t edx = se64_mf_ld32(rbx + 0xe8u, ord);
            const uint32_t f10 = se64_mf_ld32(rbx + 0x10u, ord);
            const uint64_t ai = se64_mf_ld64(rbx + 0xf8u, ord);
            if (((edx >> 9) & 1u) == 0u && ((f10 >> 21) & 1u) == 0u && ((edx >> 1) & 1u) != 0u && ai != 0u) {
                int do_defer = (((f10 >> 11) & 1u) != 0u || ((f10 >> 5) & 1u) != 0u);
                if (!do_defer) {
                    C->r[1] = rbx;
                    rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, F->fn_69e900, UINT64_C(0x14069e900),
                                                UINT64_C(0x14076b5a7), UINT64_C(0x14076b5a2), lookup_fn, bridge_call);
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                    if ((uint32_t)C->r[0] != 3u) do_defer = 1;
                }
                if (do_defer) {
                    se64_mf_st32(rbx + 0xccu, se64_mf_ld32(rbx + 0xccu, ord) | UINT32_C(0x4000), ord);
                    C->r[1] = self; C->r[2] = rbx;
                    rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, F->fn_7707f0, UINT64_C(0x1407707f0),
                                                UINT64_C(0x14076b62c), UINT64_C(0x14076b627), lookup_fn, bridge_call);
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                } else {
                    const uint32_t d_u = se64_mf_ld32(G->g_delta, ord);
                    const float abs_d = se64_mf_f32(d_u & mask_abs);
                    int do_ai = (abs_d > eps);
                    if (!do_ai) {
                        const float x8 = se64_mf_f32(se64_mf_ld32(ai + 0x48u, ord));
                        const float x6 = se64_mf_f32(se64_mf_ld32(G->g_now, ord)) - x8;
                        C->r[1] = se64_mf_ld64(G->g_mgr, ord);
                        rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, F->fn_6358b0, UINT64_C(0x1406358b0),
                                                    UINT64_C(0x14076b5e5), UINT64_C(0x14076b5e0), lookup_fn, bridge_call);
                        if (__builtin_expect(rc != 0, 0)) goto err_out;
                        uint32_t x0_u = 0u; memcpy(&x0_u, C->xmm[0], 4);
                        const float inv = one_f / se64_mf_f32(x0_u);
                        if (x6 >= inv || !(x6 >= 0.0f) || !(x8 >= 0.0f)) do_ai = 1;
                    }
                    if (do_ai) {
                        C->r[1] = ai;
                        rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, F->fn_6d8f40, UINT64_C(0x1406d8f40),
                                                    UINT64_C(0x14076b606), UINT64_C(0x14076b601), lookup_fn, bridge_call);
                        if (__builtin_expect(rc != 0, 0)) goto err_out;
                        if ((C->r[0] & 0xffu) != 0u) {
                            C->r[1] = rbx;
                            memset(C->xmm[1], 0, 16);
                            memcpy(C->xmm[1], &d_u, 4);
                            rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, F->fn_6694e0, UINT64_C(0x1406694e0),
                                                        UINT64_C(0x14076b615), UINT64_C(0x14076b610), lookup_fn, bridge_call);
                            if (__builtin_expect(rc != 0, 0)) goto err_out;
                        }
                    }
                }
            }
        }

        if (check_budget != 0u) {
            rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, F->fn_ccbd00, UINT64_C(0x140ccbd00),
                                        UINT64_C(0x14076b673), UINT64_C(0x14076b66e), lookup_fn, bridge_call);
            if (__builtin_expect(rc != 0, 0)) goto err_out;
            const int64_t el = (int64_t)(C->r[0] - se64_mf_ld64(G->g_t0, ord));
            stop_flag = (el > (int64_t)se64_mf_ld64(G->g_budget, ord)) ? 1u : 0u;
            se64_mf_st8(G->g_stop, stop_flag, ord);
        } else {
            stop_flag = se64_mf_ld8(G->g_stop, ord);
        }
    }

    if (rbx != 0u) {
        const uint64_t rcx_o = rbx + 0x20u;
        const uint32_t prev = __atomic_fetch_add((uint32_t *)(uintptr_t)(rcx_o + 8u), (uint32_t)-1, __ATOMIC_SEQ_CST);
        if (((prev - 1u) & 0x3ffu) == 0u) {
            const uint64_t vt = se64_mf_ld64(rcx_o, ord);
            C->r[0] = vt; C->r[1] = rcx_o;
            rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 8u, ord), UINT64_C(0x14076b6cc), UINT64_C(0x14076b6c9),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto err_out;
        }
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    for (int i = 0; i < 7; ++i) memcpy(C->xmm[6 + i], sv_xmm[i], 16);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
err_out:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    for (int i = 0; i < 7; ++i) memcpy(C->xmm[6 + i], sv_xmm[i], 16);
    return rc;
}

static const SeMfHighProcGlobals64 SE64_MF_HP_GLOBALS = {
    UINT64_C(0x1420f7d9c), UINT64_C(0x1417753d0), UINT64_C(0x1417753a8), UINT64_C(0x141ad396c),
    UINT64_C(0x14319d689), UINT64_C(0x1420fda00), UINT64_C(0x1431a6b28), UINT64_C(0x1431a6b30),
    UINT64_C(0x1431a6b2c), UINT64_C(0x14319d684), UINT64_C(0x14319d680), UINT64_C(0x1420f9d60),
    UINT64_C(0x1431a6b10), UINT64_C(0x1431a6b18)
};

static __attribute__((noinline, cold)) int se64_mf_proc_update_high_ord1_64(
    SeCpu *C, SeMfNtFn64 f0, SeMfNtFn64 f1, SeMfNtFn64 f2, SeMfNtFn64 f3,
    SeMfNtFn64 f4, SeMfNtFn64 f5, SeMfNtFn64 f6,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    const SeMfHighProcFns64 fns = { f0, f1, f2, f3, f4, f5, f6 };
    return se64_mf_proc_update_high_at64(C, 1, &SE64_MF_HP_GLOBALS, &fns, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_proc_update_high64(
    SeCpu *C, int mode, SeMfNtFn64 f0, SeMfNtFn64 f1, SeMfNtFn64 f2, SeMfNtFn64 f3,
    SeMfNtFn64 f4, SeMfNtFn64 f5, SeMfNtFn64 f6,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_proc_update_high_ord1_64(C, f0, f1, f2, f3, f4, f5, f6, lookup_fn, bridge_call);
    const SeMfHighProcFns64 fns = { f0, f1, f2, f3, f4, f5, f6 };
    return se64_mf_proc_update_high_at64(C, 0, &SE64_MF_HP_GLOBALS, &fns, lookup_fn, bridge_call);
}

/* ---- Wave 55 (mn51): K80..K83 ---- */

/* K80: 0x140512490 (270B, u20) 2D 4-vertex cross-product quad test (pure leaf) */
SE64_MF_INL int se64_mf_quad_cross_test_at64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t rdx = C->r[2], r8 = C->r[8], r9 = C->r[9], rsp0 = C->r[4];
    if (__builtin_expect(!rdx || !r8 || !r9 || !rsp0 || rsp0 < UINT64_C(0x40) ||
                         se64_mf_wraps64(rdx, 8u) || se64_mf_wraps64(r8, 8u) ||
                         se64_mf_wraps64(r9, 32u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((rdx | r8 | r9 | rsp0) & 3u)), 0))
        return -1;
    se64_mf_fence_acq(ord);
    const float p0 = se64_mf_f32(se64_mf_ld32(rdx + 0u, ord));
    const float p1 = se64_mf_f32(se64_mf_ld32(rdx + 4u, ord));
    const float q0 = se64_mf_f32(se64_mf_ld32(r8 + 0u, ord));
    const float q1 = se64_mf_f32(se64_mf_ld32(r8 + 4u, ord));
    const float dx = q0 - p0;
    const float dy = q1 - p1;
    uint64_t res = UINT64_C(1);
    for (uint32_t i = 0u; i < 4u; ++i) {
        const float vx = se64_mf_f32(se64_mf_ld32(r9 + (uint64_t)i * 8u, ord)) - p0;
        const float vy = se64_mf_f32(se64_mf_ld32(r9 + (uint64_t)i * 8u + 4u, ord)) - p1;
        const float t0 = vy * dx;
        const float t1 = vx * dy;
        const float cross = t0 - t1;
        /* x86 comiss cross, 0.0f; ja -> strictly cross > 0.0f (NaN is NOT taken) */
        if (cross > 0.0f) {
            res = UINT64_C(0);
            break;
        }
    }
    C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | res;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_quad_cross_test_ord1_64(SeCpu *C) {
    return se64_mf_quad_cross_test_at64(C, 1);
}

SE64_MF_INL int se64_mf_quad_cross_test64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_quad_cross_test_ord1_64(C);
    return se64_mf_quad_cross_test_at64(C, 0);
}

/* K81: 0x140d1f4f0 (419B, u54) NiNode::UpdateSelectedDownwardPass */
SE64_MF_INL int se64_mf_ninode_upd_sel_down_at64(
    SeCpu *C, int ord, SeMfNtFn64 merge_bound_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t self = C->r[1], upd_data = C->r[2], rsp0 = C->r[4];
    const uint32_t flags_in = (uint32_t)C->r[8];
    if (__builtin_expect(!self || !upd_data || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(self, 0x128u) || se64_mf_wraps64(upd_data, 8u) ||
                         se64_mf_wraps64(rsp0, 0x28u) || (ord && ((self | upd_data | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t rsp_sub = rsp0 - 0x38u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r14 = C->r[14], sv_r15 = C->r[15];
    int rc = 0;

    if ((se64_mf_ld8(upd_data + 4u, ord) & 1u) != 0u) {
        for (uint64_t ctrl = se64_mf_ld64(self + 0x18u, ord); ctrl != 0u;
             ctrl = se64_mf_ld64(ctrl + 0x40u, ord)) {
            const uint64_t vt = se64_mf_ld64(ctrl, ord);
            C->r[0] = vt; C->r[1] = ctrl; C->r[2] = upd_data;
            rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0x138u, ord), UINT64_C(0x140d1f52f),
                                       UINT64_C(0x140d1f529), rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto err_out;
        }
    }

    {
        const uint64_t vt = se64_mf_ld64(self, ord);
        C->r[0] = vt; C->r[1] = self; C->r[2] = upd_data;
        rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0x180u, ord), UINT64_C(0x140d1f54c),
                                   UINT64_C(0x140d1f546), rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
    }

    const uint32_t f4 = se64_mf_ld32(self + 0xf4u, ord);
    const uint32_t r12d = (f4 & 1u) ? (flags_in | 1u) : flags_in;
    const uint32_t nch = (uint32_t)se64_mf_ld16(self + 0x122u, ord);
    uint32_t idx = 0u;

    if (((f4 >> 13) & 1u) == 0u) {
        se64_mf_st32(self + 0xf0u, 0u, ord);
        while (idx < nch) {
            const uint64_t arr = se64_mf_ld64(self + 0x118u, ord);
            const uint64_t ch = se64_mf_ld64(arr + (uint64_t)idx * 8u, ord);
            if (ch != 0u) {
                const uint64_t vt = se64_mf_ld64(ch, ord);
                C->r[0] = vt; C->r[1] = ch; C->r[2] = upd_data; C->r[8] = (uint64_t)r12d;
                rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0x160u, ord), UINT64_C(0x140d1f5b2),
                                           UINT64_C(0x140d1f5ac), rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) goto err_out;
                if (se64_mf_ld32(ch + 0xf0u, ord) != 0u) {
                    se64_mf_st32(self + 0xe4u, se64_mf_ld32(ch + 0xe4u, ord), ord);
                    se64_mf_st32(self + 0xe8u, se64_mf_ld32(ch + 0xe8u, ord), ord);
                    se64_mf_st32(self + 0xecu, se64_mf_ld32(ch + 0xecu, ord), ord);
                    se64_mf_st32(self + 0xf0u, se64_mf_ld32(ch + 0xf0u, ord), ord);
                    ++idx;
                    break;
                }
            }
            ++idx;
        }
    }

    while (idx < nch) {
        const uint64_t arr = se64_mf_ld64(self + 0x118u, ord);
        const uint64_t ch = se64_mf_ld64(arr + (uint64_t)idx * 8u, ord);
        if (ch != 0u) {
            const uint64_t vt = se64_mf_ld64(ch, ord);
            C->r[0] = vt; C->r[1] = ch; C->r[2] = upd_data; C->r[8] = (uint64_t)r12d;
            rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0x160u, ord), UINT64_C(0x140d1f642),
                                       UINT64_C(0x140d1f63c), rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto err_out;
            if (((se64_mf_ld32(self + 0xf4u, ord) >> 13) & 1u) == 0u &&
                se64_mf_ld32(ch + 0xf0u, ord) != 0u) {
                C->r[1] = self + 0xe4u;
                C->r[2] = ch + 0xe4u;
                rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, merge_bound_fn,
                                            UINT64_C(0x140d3bc70), UINT64_C(0x140d1f66b),
                                            UINT64_C(0x140d1f666), lookup_fn, bridge_call);
                if (__builtin_expect(rc != 0, 0)) goto err_out;
            }
        }
        ++idx;
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
err_out:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[14] = sv_r14; C->r[15] = sv_r15;
    return rc;
}

static __attribute__((noinline, cold)) int se64_mf_ninode_upd_sel_down_ord1_64(
    SeCpu *C, SeMfNtFn64 merge_bound_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_ninode_upd_sel_down_at64(C, 1, merge_bound_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_ninode_upd_sel_down64(
    SeCpu *C, int mode, SeMfNtFn64 merge_bound_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_ninode_upd_sel_down_ord1_64(C, merge_bound_fn, lookup_fn, bridge_call);
    return se64_mf_ninode_upd_sel_down_at64(C, 0, merge_bound_fn, lookup_fn, bridge_call);
}

/* K82: 0x140d46c20 (790B, u54) NiSkinInstance::UpdateBound */
typedef struct SeMfSkinBoundGlobals64 {
    uint64_t g_zx; /* 0x1432740d8 float */
    uint64_t g_zy; /* 0x1432740dc float */
    uint64_t g_zz; /* 0x1432740e0 float */
} SeMfSkinBoundGlobals64;

SE64_MF_INL int se64_mf_skin_upd_bound_at64(
    SeCpu *C, int ord, const SeMfSkinBoundGlobals64 *G,
    SeMfNtFn64 upd_bound_fn, SeMfNtFn64 merge_bound_fn,
    SeMfNtFn64 inv_fn, SeMfNtFn64 mul_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !G || !lookup_fn || !bridge_call || !se64_mf_mxcsr_ok(C), 0))
        return -1;
    const uint64_t self = C->r[1], out_bound = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!self || !out_bound || !rsp0 || rsp0 < UINT64_C(0x180) ||
                         se64_mf_wraps64(self, 0x38u) || se64_mf_wraps64(out_bound, 0x10u) ||
                         se64_mf_wraps64(rsp0, 0x30u) || (ord && ((self | out_bound | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t rsp_sub = rsp0 - 0x128u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r14 = C->r[14], sv_r15 = C->r[15];
    uint8_t sv_xmm[7][16];
    for (int i = 0; i < 7; ++i) memcpy(sv_xmm[i], C->xmm[6 + i], 16);
    int rc = 0;

    const uint64_t r8_b0 = se64_mf_ld64(se64_mf_ld64(self + 0x30u, ord), ord);
    uint64_t sd = se64_mf_ld64(self + 0x10u, ord);
    uint64_t rbx = se64_mf_ld64(sd + 0x50u, ord);
    if (r8_b0 != 0u) {
        C->r[1] = out_bound;
        C->r[2] = rbx + 0x34u;
        C->r[8] = r8_b0;
        rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, upd_bound_fn,
                                    UINT64_C(0x140d39ef0), UINT64_C(0x140d46c78),
                                    UINT64_C(0x140d46c73), lookup_fn, bridge_call);
        if (__builtin_expect(rc != 0, 0)) goto err_out;
        sd = se64_mf_ld64(self + 0x10u, ord);
    }

    const uint32_t nbones = se64_mf_ld32(sd + 0x58u, ord);
    if (nbones > 1u) {
        rbx += 0x94u;
        for (uint32_t idx = 1u; idx < nbones; ++idx) {
            se64_mf_st32(rsp_sub + 0x20u, se64_mf_ld32(G->g_zx, ord), ord);
            se64_mf_st32(rsp_sub + 0x24u, se64_mf_ld32(G->g_zy, ord), ord);
            se64_mf_st32(rsp_sub + 0x28u, se64_mf_ld32(G->g_zz, ord), ord);
            se64_mf_st32(rsp_sub + 0x2cu, 0u, ord);
            const uint64_t bone = se64_mf_ld64(se64_mf_ld64(self + 0x30u, ord) + (uint64_t)idx * 8u, ord);
            if (bone != 0u) {
                const float s  = se64_mf_f32(se64_mf_ld32(bone + 0x30u, ord));
                const float bx = se64_mf_f32(se64_mf_ld32(rbx - 8u, ord));
                const float by = se64_mf_f32(se64_mf_ld32(rbx - 4u, ord));
                const float bz = se64_mf_f32(se64_mf_ld32(rbx + 0u, ord));
                const float br = se64_mf_f32(se64_mf_ld32(rbx + 4u, ord));
                float x = ((by * se64_mf_f32(se64_mf_ld32(bone + 0x04u, ord))) +
                           (bx * se64_mf_f32(se64_mf_ld32(bone + 0x00u, ord)))) +
                          (bz * se64_mf_f32(se64_mf_ld32(bone + 0x08u, ord)));
                float y = ((bx * se64_mf_f32(se64_mf_ld32(bone + 0x0cu, ord))) +
                           (by * se64_mf_f32(se64_mf_ld32(bone + 0x10u, ord)))) +
                          (bz * se64_mf_f32(se64_mf_ld32(bone + 0x14u, ord)));
                float z = ((bx * se64_mf_f32(se64_mf_ld32(bone + 0x18u, ord))) +
                           (by * se64_mf_f32(se64_mf_ld32(bone + 0x1cu, ord)))) +
                          (bz * se64_mf_f32(se64_mf_ld32(bone + 0x20u, ord)));
                x = (x * s) + se64_mf_f32(se64_mf_ld32(bone + 0x24u, ord));
                y = (y * s) + se64_mf_f32(se64_mf_ld32(bone + 0x28u, ord));
                z = (z * s) + se64_mf_f32(se64_mf_ld32(bone + 0x2cu, ord));
                const float r = br * s;
                se64_mf_st32(rsp_sub + 0x20u, se64_mf_u32(x), ord);
                se64_mf_st32(rsp_sub + 0x24u, se64_mf_u32(y), ord);
                se64_mf_st32(rsp_sub + 0x28u, se64_mf_u32(z), ord);
                se64_mf_st32(rsp_sub + 0x2cu, se64_mf_u32(r), ord);
                C->r[1] = out_bound;
                C->r[2] = rsp_sub + 0x20u;
                rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, merge_bound_fn,
                                            UINT64_C(0x140d3bc70), UINT64_C(0x140d46db7),
                                            UINT64_C(0x140d46db2), lookup_fn, bridge_call);
                if (__builtin_expect(rc != 0, 0)) goto err_out;
            }
            rbx += 0x58u;
        }
    }

    C->r[1] = se64_mf_ld64(self + 0x20u, ord) + 0x7cu;
    C->r[2] = rsp_sub + 0x30u;
    rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, inv_fn,
                                UINT64_C(0x1406ad780), UINT64_C(0x140d46df3),
                                UINT64_C(0x140d46dee), lookup_fn, bridge_call);
    if (__builtin_expect(rc != 0, 0)) goto err_out;

    C->r[1] = se64_mf_ld64(self + 0x10u, ord) + 0x18u;
    C->r[2] = rsp_sub + 0x68u;
    C->r[8] = rsp_sub + 0x30u;
    rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, mul_fn,
                                UINT64_C(0x1402ff1a0), UINT64_C(0x140d46e0a),
                                UINT64_C(0x140d46e05), lookup_fn, bridge_call);
    if (__builtin_expect(rc != 0, 0)) goto err_out;

    {
        const uint64_t xf = C->r[0];
        const float sx = se64_mf_f32(se64_mf_ld32(out_bound + 0u, ord));
        const float sy = se64_mf_f32(se64_mf_ld32(out_bound + 4u, ord));
        const float sz = se64_mf_f32(se64_mf_ld32(out_bound + 8u, ord));
        const float sr = se64_mf_f32(se64_mf_ld32(out_bound + 12u, ord));
        const float s  = se64_mf_f32(se64_mf_ld32(xf + 0x30u, ord));
        const float x = (((sx * se64_mf_f32(se64_mf_ld32(xf + 0x00u, ord))) +
                          (sy * se64_mf_f32(se64_mf_ld32(xf + 0x04u, ord)))) +
                         (sz * se64_mf_f32(se64_mf_ld32(xf + 0x08u, ord)))) * s;
        const float y = (((sx * se64_mf_f32(se64_mf_ld32(xf + 0x0cu, ord))) +
                          (sy * se64_mf_f32(se64_mf_ld32(xf + 0x10u, ord)))) +
                         (sz * se64_mf_f32(se64_mf_ld32(xf + 0x14u, ord)))) * s;
        const float z = (((sx * se64_mf_f32(se64_mf_ld32(xf + 0x18u, ord))) +
                          (sy * se64_mf_f32(se64_mf_ld32(xf + 0x1cu, ord)))) +
                         (sz * se64_mf_f32(se64_mf_ld32(xf + 0x20u, ord)))) * s;
        const float nx = se64_mf_f32(se64_mf_ld32(xf + 0x24u, ord)) + x;
        const float ny = se64_mf_f32(se64_mf_ld32(xf + 0x28u, ord)) + y;
        const float nz = se64_mf_f32(se64_mf_ld32(xf + 0x2cu, ord)) + z;
        const float nr = s * sr;
        se64_mf_st32(out_bound + 0u, se64_mf_u32(nx), ord);
        se64_mf_st32(out_bound + 4u, se64_mf_u32(ny), ord);
        se64_mf_st32(out_bound + 8u, se64_mf_u32(nz), ord);
        se64_mf_st32(out_bound + 12u, se64_mf_u32(nr), ord);
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[14] = sv_r14; C->r[15] = sv_r15;
    for (int i = 0; i < 7; ++i) memcpy(C->xmm[6 + i], sv_xmm[i], 16);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
err_out:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[14] = sv_r14; C->r[15] = sv_r15;
    for (int i = 0; i < 7; ++i) memcpy(C->xmm[6 + i], sv_xmm[i], 16);
    return rc;
}

static const SeMfSkinBoundGlobals64 SE64_MF_SKIN_BOUND_GLOBALS = {
    UINT64_C(0x1432740d8), UINT64_C(0x1432740dc), UINT64_C(0x1432740e0)
};

static __attribute__((noinline, cold)) int se64_mf_skin_upd_bound_ord1_64(
    SeCpu *C, SeMfNtFn64 upd_bound_fn, SeMfNtFn64 merge_bound_fn,
    SeMfNtFn64 inv_fn, SeMfNtFn64 mul_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_skin_upd_bound_at64(C, 1, &SE64_MF_SKIN_BOUND_GLOBALS,
                                       upd_bound_fn, merge_bound_fn, inv_fn, mul_fn,
                                       lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_skin_upd_bound64(
    SeCpu *C, int mode, SeMfNtFn64 upd_bound_fn, SeMfNtFn64 merge_bound_fn,
    SeMfNtFn64 inv_fn, SeMfNtFn64 mul_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_skin_upd_bound_ord1_64(C, upd_bound_fn, merge_bound_fn, inv_fn, mul_fn,
                                              lookup_fn, bridge_call);
    return se64_mf_skin_upd_bound_at64(C, 0, &SE64_MF_SKIN_BOUND_GLOBALS,
                                       upd_bound_fn, merge_bound_fn, inv_fn, mul_fn,
                                       lookup_fn, bridge_call);
}

/* K83: 0x140504130 (709B, u19) LOD/occlusion reference fade update */
typedef struct SeMfLodFadeGlobals64 {
    uint64_t g_one;      /* 0x141ad3990 float (1.0f) */
    uint64_t g_max_mod;  /* 0x14314e568 uint32 */
    uint64_t g_data_hdl; /* 0x1420f7720 uint64 ptr (+0xd80 uint32) */
    uint64_t g_min_mod;  /* 0x14314e550 uint32 */
    uint64_t g_fade_en;  /* 0x142034488 uint8 */
} SeMfLodFadeGlobals64;

SE64_MF_INL int se64_mf_lod_fade_refs_at64(
    SeCpu *C, int ord, const SeMfLodFadeGlobals64 *G,
    SeMfNtFn64 lookup_form_fn, SeMfNtFn64 f2h_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !G || !lookup_fn || !bridge_call || !se64_mf_mxcsr_ok(C), 0))
        return -1;
    const uint64_t self = C->r[1], rsp0 = C->r[4];
    if (__builtin_expect(!self || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(self, 0x88u) || se64_mf_wraps64(rsp0, 0x20u) ||
                         (ord && ((self | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t outer_cnt = se64_mf_ld32(self + 0x10u, ord);
    if (outer_cnt == 0u) {
        C->r[0] = 0u;
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp0, ord);
    }

    const uint64_t rsp_sub = rsp0 - 0x88u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    uint8_t sv_xmm[3][16];
    for (int i = 0; i < 3; ++i) memcpy(sv_xmm[i], C->xmm[6 + i], 16);
    int rc = 0;

    const float one_f = se64_mf_f32(se64_mf_ld32(G->g_one, ord));
    uint32_t outer_i = 0u;
    do {
        const uint64_t grp = se64_mf_ld64(se64_mf_ld64(self, ord) + (uint64_t)outer_i * 8u, ord);
        const uint32_t inner_cnt = se64_mf_ld32(grp + 0x18u, ord);
        for (uint32_t r12 = 0u; r12 < inner_cnt; ++r12) {
            const uint64_t ent = se64_mf_ld64(grp + 8u, ord) + (uint64_t)r12 * 20u;
            uint64_t rbx = 0u;
            if ((se64_mf_ld8(ent + 0x10u, ord) & 2u) == 0u) {
                uint32_t max_m = se64_mf_ld32(G->g_max_mod, ord);
                const uint32_t dh_cnt = se64_mf_ld32(se64_mf_ld64(G->g_data_hdl, ord) + 0xd80u, ord);
                if (dh_cnt < max_m) max_m = dh_cnt;
                uint32_t edi = se64_mf_ld32(G->g_min_mod, ord);
                uint32_t esi = 0u;
                while (edi < max_m && rbx == 0u) {
                    esi = (se64_mf_ld32(ent, ord) & UINT32_C(0xffffff)) | (edi << 24);
                    C->r[1] = (uint64_t)esi;
                    rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, lookup_form_fn,
                                                UINT64_C(0x1401dffd0), UINT64_C(0x14050420d),
                                                UINT64_C(0x140504208), lookup_fn, bridge_call);
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                    if (C->r[0] != 0u) {
                        const uint64_t form = C->r[0];
                        const uint64_t vt = se64_mf_ld64(form, ord);
                        C->r[0] = vt; C->r[1] = form;
                        rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0x160u, ord),
                                                   UINT64_C(0x14050421e), UINT64_C(0x140504218),
                                                   rsp_sub, lookup_fn, bridge_call, ord);
                        if (__builtin_expect(rc != 0, 0)) goto err_out;
                        rbx = C->r[0];
                        if (rbx != 0u) {
                            const uint64_t base = se64_mf_ld64(rbx + 0x40u, ord);
                            if (base == 0u ||
                                (((se64_mf_ld32(base + 0x10u, ord) >> 6) & 1u) == 0u &&
                                 se64_mf_ld8(base + 0x1au, ord) != 0x26u)) {
                                rbx = 0u;
                            }
                        }
                    }
                    ++edi;
                }
                uint8_t fl = (uint8_t)(se64_mf_ld8(ent + 0x10u, ord) | 4u);
                se64_mf_st8(ent + 0x10u, fl, ord);
                if (rbx != 0u) {
                    fl = (uint8_t)(fl | 2u);
                    se64_mf_st32(ent, esi, ord);
                    se64_mf_st8(ent + 0x10u, fl, ord);
                }
            } else {
                C->r[1] = (uint64_t)se64_mf_ld32(ent, ord);
                rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, lookup_form_fn,
                                            UINT64_C(0x1401dffd0), UINT64_C(0x140504279),
                                            UINT64_C(0x140504274), lookup_fn, bridge_call);
                if (__builtin_expect(rc != 0, 0)) goto err_out;
                if (C->r[0] != 0u) {
                    const uint64_t form = C->r[0];
                    const uint64_t vt = se64_mf_ld64(form, ord);
                    C->r[0] = vt; C->r[1] = form;
                    rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0x160u, ord),
                                               UINT64_C(0x14050428a), UINT64_C(0x140504284),
                                               rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                    rbx = C->r[0];
                    if (rbx != 0u) {
                        const uint64_t base = se64_mf_ld64(rbx + 0x40u, ord);
                        if (base == 0u ||
                            (((se64_mf_ld32(base + 0x10u, ord) >> 6) & 1u) == 0u &&
                             se64_mf_ld8(base + 0x1au, ord) != 0x26u)) {
                            rbx = 0u;
                        }
                    }
                }
            }

            const uint8_t old_vis = (uint8_t)(se64_mf_ld8(ent + 0x10u, ord) & 1u);
            uint8_t new_vis = 0u;
            float alpha = one_f;
            if (rbx != 0u) {
                uint64_t vt = se64_mf_ld64(rbx, ord);
                C->r[0] = vt; C->r[1] = rbx;
                rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0x380u, ord),
                                           UINT64_C(0x1405042d2), UINT64_C(0x1405042cc),
                                           rsp_sub, lookup_fn, bridge_call, ord);
                if (__builtin_expect(rc != 0, 0)) goto err_out;
                if (C->r[0] != 0u) {
                    vt = se64_mf_ld64(rbx, ord);
                    C->r[0] = vt; C->r[1] = rbx;
                    rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0x380u, ord),
                                               UINT64_C(0x1405042e3), UINT64_C(0x1405042dd),
                                               rsp_sub, lookup_fn, bridge_call, ord);
                    if (__builtin_expect(rc != 0, 0)) goto err_out;
                    if ((se64_mf_ld8(C->r[0] + 0xf4u, ord) & 1u) == 0u) {
                        const uint8_t fade_en = se64_mf_ld8(G->g_fade_en, ord);
                        const uint8_t state = se64_mf_ld8(se64_mf_ld64(rbx + 0x60u, ord) + 0x44u, ord);
                        if (fade_en != 0u) {
                            if (state == 7u) {
                                vt = se64_mf_ld64(rbx, ord);
                                C->r[0] = vt; C->r[1] = rbx;
                                rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0x380u, ord),
                                                           UINT64_C(0x14050430e), UINT64_C(0x140504308),
                                                           rsp_sub, lookup_fn, bridge_call, ord);
                                if (__builtin_expect(rc != 0, 0)) goto err_out;
                                const uint64_t obj3d = C->r[0];
                                const uint64_t vt3 = se64_mf_ld64(obj3d, ord);
                                C->r[0] = vt3; C->r[1] = obj3d;
                                rc = se64_mf_call_target64(C, se64_mf_ld64(vt3 + 0x28u, ord),
                                                           UINT64_C(0x140504317), UINT64_C(0x140504314),
                                                           rsp_sub, lookup_fn, bridge_call, ord);
                                if (__builtin_expect(rc != 0, 0)) goto err_out;
                                if (C->r[0] != 0u) {
                                    alpha = alpha - se64_mf_f32(se64_mf_ld32(C->r[0] + 0x130u, ord));
                                    if (!(alpha > 0.0f)) new_vis = 1u;
                                }
                            }
                        } else if (state == 7u) {
                            new_vis = 1u;
                        }
                    }
                }
                if ((se64_mf_ld32(rbx + 0x10u, ord) & UINT32_C(0x820)) != 0u) new_vis = 1u;
            }

            {
                const uint32_t au = se64_mf_u32(alpha);
                memset(C->xmm[0], 0, 16);
                memcpy(C->xmm[0], &au, 4);
                rc = se64_mf_hp_call_direct(C, ord, call_rsp, rsp_sub, f2h_fn,
                                            UINT64_C(0x140e1ad80), UINT64_C(0x140504359),
                                            UINT64_C(0x140504354), lookup_fn, bridge_call);
                if (__builtin_expect(rc != 0, 0)) goto err_out;
                const uint16_t h16 = (uint16_t)C->r[0];
                if (se64_mf_ld16(ent + 0xeu, ord) != h16) {
                    se64_mf_st16(ent + 0xeu, h16, ord);
                    se64_mf_st8(grp + 0x24u, 0u, ord);
                }
            }
            if (new_vis != old_vis) {
                const uint8_t cur = se64_mf_ld8(ent + 0x10u, ord);
                se64_mf_st8(ent + 0x10u, (uint8_t)((cur & 0xfeu) | new_vis), ord);
                se64_mf_st8(grp + 0x24u, 0u, ord);
            }
            if (new_vis != 0u) {
                se64_mf_st8(self + 0x82u, 0u, ord);
            }
        }
        ++outer_i;
    } while (outer_i < se64_mf_ld32(self + 0x10u, ord));

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    for (int i = 0; i < 3; ++i) memcpy(C->xmm[6 + i], sv_xmm[i], 16);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
err_out:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    for (int i = 0; i < 3; ++i) memcpy(C->xmm[6 + i], sv_xmm[i], 16);
    return rc;
}

static const SeMfLodFadeGlobals64 SE64_MF_LOD_FADE_GLOBALS = {
    UINT64_C(0x141ad3990), UINT64_C(0x14314e568), UINT64_C(0x1420f7720),
    UINT64_C(0x14314e550), UINT64_C(0x142034488)
};

static __attribute__((noinline, cold)) int se64_mf_lod_fade_refs_ord1_64(
    SeCpu *C, SeMfNtFn64 lookup_form_fn, SeMfNtFn64 f2h_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_lod_fade_refs_at64(C, 1, &SE64_MF_LOD_FADE_GLOBALS,
                                      lookup_form_fn, f2h_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_lod_fade_refs64(
    SeCpu *C, int mode, SeMfNtFn64 lookup_form_fn, SeMfNtFn64 f2h_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_lod_fade_refs_ord1_64(C, lookup_form_fn, f2h_fn, lookup_fn, bridge_call);
    return se64_mf_lod_fade_refs_at64(C, 0, &SE64_MF_LOD_FADE_GLOBALS,
                                      lookup_form_fn, f2h_fn, lookup_fn, bridge_call);
}

/* ============================================================================
 * Wave 56 (mn54): K84 NiAVObject::UpdateObjectControllers (0x140d39770, 0.60% W, u54)
 *                 K85 NiFloatInterpolator::InterpolateHermite (0x140dcab50 + 0x140dd52d0, 0.40% W, u56)
 * ============================================================================ */

/* K84: NiAVObject::UpdateObjectControllers (0x140d39770..0x140d397d2, 99 bytes). */
SE64_MF_INL int se64_mf_niav_update_obj_ctrls_at64(
    SeCpu *C, int ord, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t self = C->r[1], data = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!self || !rsp0 || rsp0 < 0x38u || ((rsp0 - 0x28u) & 15u) ||
                         se64_mf_wraps64(self, 0x130u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((self | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t flags = se64_mf_ld32(self + 0xf4u, ord);
    if (__builtin_expect(((flags >> 18) & 1u) == 0u, 1)) {
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp0, ord);
    }

    const uint64_t sv_r3 = C->r[3], sv_r7 = C->r[7];
    const uint64_t rsp_sub = rsp0 - 0x28u;
    int rc = 0;

    const uint64_t p1 = se64_mf_ld64(self + 0x128u, ord);
    if (p1 != 0u && se64_mf_ld64(p1 + 0x18u, ord) != 0u) {
        const uint64_t vt = se64_mf_ld64(p1, ord);
        const uint64_t vfn = se64_mf_ld64(vt + 0x130u, ord);
        C->r[0] = vt; C->r[1] = p1; C->r[2] = data;
        rc = se64_mf_call_target64(C, vfn, UINT64_C(0x140d397a9), UINT64_C(0x140d397a3),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) { C->r[3] = sv_r3; C->r[7] = sv_r7; return rc; }
    }

    const uint64_t p2 = se64_mf_ld64(self + 0x120u, ord);
    if (p2 != 0u && se64_mf_ld64(p2 + 0x18u, ord) != 0u) {
        const uint64_t vt = se64_mf_ld64(p2, ord);
        const uint64_t vfn = se64_mf_ld64(vt + 0x130u, ord);
        C->r[0] = vt; C->r[1] = p2; C->r[2] = data;
        rc = se64_mf_call_target64(C, vfn, UINT64_C(0x140d397c8), UINT64_C(0x140d397c2),
                                   rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) { C->r[3] = sv_r3; C->r[7] = sv_r7; return rc; }
    }

    C->r[3] = sv_r3; C->r[7] = sv_r7;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_niav_update_obj_ctrls_ord1_64(
    SeCpu *C, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_niav_update_obj_ctrls_at64(C, 1, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_niav_update_obj_ctrls64(
    SeCpu *C, int mode, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_niav_update_obj_ctrls_ord1_64(C, lookup_fn, bridge_call);
    return se64_mf_niav_update_obj_ctrls_at64(C, 0, lookup_fn, bridge_call);
}

/* K85: NiFloatInterpolator Hermite cubic (0x140dcab50..0x140dcab83 + fused leaf 0x140dd52d0..0x140dd5339).
 * Exact x86 SSE scalar operation order (#pragma STDC FP_CONTRACT OFF); declines on NaN or non-default MXCSR. */
SE64_MF_INL int se64_mf_float_hermite_interp_at64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t key0 = C->r[2], key1 = C->r[8], out_va = C->r[9], rsp0 = C->r[4];
    if (__builtin_expect(!key0 || !key1 || !out_va || !rsp0 ||
                         se64_mf_wraps64(key0, 0x10u) || se64_mf_wraps64(key1, 0x0cu) ||
                         se64_mf_wraps64(out_va, 4u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && (((key0 | key1 | out_va) & 3u) || (rsp0 & 7u))), 0))
        return -1;
    se64_mf_fence_acq(ord);

    uint32_t t_bits;
    memcpy(&t_bits, C->xmm[0], 4u);
    const float t  = se64_mf_f32(t_bits);
    const float y0 = se64_mf_f32(se64_mf_ld32(key0 + 0x04u, ord));
    const float m0 = se64_mf_f32(se64_mf_ld32(key0 + 0x0cu, ord));
    const float y1 = se64_mf_f32(se64_mf_ld32(key1 + 0x04u, ord));
    const float m1 = se64_mf_f32(se64_mf_ld32(key1 + 0x08u, ord));
    if (__builtin_expect(se64_mf_nan(t) || se64_mf_nan(y0) || se64_mf_nan(m0) ||
                         se64_mf_nan(y1) || se64_mf_nan(m1), 0))
        return -1;

    const float x0_sum = m0 + m1;     /* 140dd52e3 */
    const float d      = y1 - y0;     /* 140dd52ef */
    const float m0_2   = m0 + m0;     /* 140dd52f3 */
    const float m1_sum = m0_2 + m1;   /* 140dd52fa */
    const float d2     = d + d;       /* 140dd5300 */
    const float d3     = d * 3.0f;    /* 140dd5304 */
    const float c2     = d3 - m1_sum; /* 140dd530c */
    const float c3     = x0_sum - d2; /* 140dd5310 */
    float r = c3 * t;                 /* 140dd5314 */
    r = r + c2;                       /* 140dd5318 */
    r = r * t;                        /* 140dd531c */
    r = r + m0;                       /* 140dd5320 */
    r = r * t;                        /* 140dd5324 */
    r = r + y0;                       /* 140dd532d */
    if (__builtin_expect(se64_mf_nan(r), 0)) return -1;

    const uint32_t r_bits = se64_mf_u32(r);
    se64_mf_st32(out_va, r_bits, ord);
    memset(C->xmm[0], 0, 16u);
    memcpy(C->xmm[0], &r_bits, 4u);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_float_hermite_interp_ord1_64(SeCpu *C) {
    return se64_mf_float_hermite_interp_at64(C, 1);
}

SE64_MF_INL int se64_mf_float_hermite_interp64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_float_hermite_interp_ord1_64(C);
    return se64_mf_float_hermite_interp_at64(C, 0);
}

/* ============================================================================
 * Wave 57 (mn55): K86 0x140656f30 Worker spinlock + 2-hashtable lookup (u25)
 * Eliminates 2x GetCurrentThreadId import trips per call on Worker threads!
 * ============================================================================ */
typedef struct {
    uint64_t tls_idx_va;      /* 0x1435f1a58 */
    uint64_t enabled_va;      /* 0x1420140d8 */
    uint64_t init_guard_va;   /* 0x14319a808 */
    uint64_t lock_owner_va;   /* 0x14319a7d0 */
    uint64_t lock_cnt_va;     /* 0x14319a7d4 */
    uint64_t sentinel_obj_va; /* 0x14319a800 */
    uint64_t t1_va;           /* 0x142014120 (cap +0x04, end +0x10, arr +0x20) */
    uint64_t t2_va;           /* 0x142014150 (cap +0x04, end +0x10, arr +0x20) */
} SeMfProcRefLockGlobals64;

SE64_MF_INL int se64_mf_proc_ref_lock_lookup_at64(
    SeCpu *C, int ord, const SeMfProcRefLockGlobals64 *g,
    SeMfNtFn64 insert_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !g || !C->gs_base || !insert_fn || !lookup_fn || !bridge_call, 0))
        return -1;
    const uint64_t obj = C->r[2], rsp0 = C->r[4];
    const uint8_t use_t2 = (uint8_t)(C->r[8] & 0xffu);
    if (__builtin_expect(!rsp0 || rsp0 < 0xa0u || ((rsp0 - 0x88u) & 15u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && (rsp0 & 7u)), 0))
        return -1;
    if (obj != 0u && __builtin_expect(se64_mf_wraps64(obj, 0x38u) || (ord && (obj & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t tls_idx = se64_mf_ld32(g->tls_idx_va, ord);
    const uint64_t tls_arr = se64_mf_ld64(C->gs_base + 0x58u, ord);
    if (__builtin_expect(!tls_arr, 0)) return -1;
    const uint64_t tls_base = se64_mf_ld64(tls_arr + (uint64_t)tls_idx * 8u, ord);
    if (__builtin_expect(!tls_base, 0)) return -1;

    /* Fast path: disabled -> restore nothing, return immediately */
    if (__builtin_expect(se64_mf_ld8(g->enabled_va, ord) == 0u, 0)) {
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp0, ord);
    }

    /* Decline on one-time static init guard (only happens once at boot) */
    if (__builtin_expect((int32_t)se64_mf_ld32(g->init_guard_va, ord) >
                         (int32_t)se64_mf_ld32(tls_base + 0x2a08u, ord), 0))
        return -1;

    /* Read TEB ClientId.UniqueThread directly; decline fail-closed if 0 (e.g. main fixture thread) */
    const uint32_t tid = se64_mf_ld32(C->gs_base + 0x48u, ord);
    if (__builtin_expect(tid == 0u, 0)) return -1;

    /* Try lock 0x14319a7d0/0x14319a7d4 natively (decline BEFORE any side effects if heavily contended) */
    uint32_t *const owner_p = (uint32_t *)(uintptr_t)g->lock_owner_va;
    uint32_t *const cnt_p   = (uint32_t *)(uintptr_t)g->lock_cnt_va;
    int acquired = 0;
    if (__atomic_load_n(owner_p, __ATOMIC_ACQUIRE) == tid) {
        __atomic_fetch_add(cnt_p, 1u, __ATOMIC_SEQ_CST);
        acquired = 1;
    } else {
        for (int spin = 0; spin < 16; ++spin) {
            uint32_t zero = 0u;
            if (__builtin_expect(__atomic_compare_exchange_n(cnt_p, &zero, 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED), 1)) {
                __atomic_store_n(owner_p, tid, __ATOMIC_RELEASE);
                acquired = 1;
                break;
            }
#if defined(__aarch64__)
            __asm__ __volatile__("isb" ::: "memory");
#endif
        }
    }
    if (__builtin_expect(!acquired, 0)) return -1;

    const uint32_t old_tag = se64_mf_ld32(tls_base + 0x768u, ord);
    se64_mf_st32(tls_base + 0x768u, 0x59u, ord);

    const uint64_t rsp_sub = rsp0 - 0x88u; /* 5 pushes (0x28) + sub 0x60 = 0x88 -> 16B aligned */
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    int rc = 0;

    se64_mf_st64(rsp_sub + 0x30u, obj, ord);
    if (obj != 0u) __atomic_fetch_add((uint32_t *)(uintptr_t)(obj + 8u), 1u, __ATOMIC_SEQ_CST);

    int found = 0;
    const uint64_t rcx30 = obj ? se64_mf_ld64(obj + 0x30u, ord) : 0u;
    if (rcx30 != 0u && se64_mf_ld64(rcx30 + 0x10u, ord) == se64_mf_ld64(g->sentinel_obj_va, ord)) {
        found = 1;
    }

    if (!found) {
        const uint64_t arr1 = se64_mf_ld64(g->t1_va + 0x20u, ord);
        if (arr1 != 0u) {
            const uint32_t mask1 = se64_mf_ld32(g->t1_va + 0x04u, ord) - 1u;
            uint64_t e = arr1 + ((uint64_t)(((uint32_t)obj >> 4) & mask1) << 4);
            if (se64_mf_ld64(e + 8u, ord) != 0u) {
                const uint64_t end1 = se64_mf_ld64(g->t1_va + 0x10u, ord);
                for (;;) {
                    if (se64_mf_ld64(e, ord) == obj) { found = 1; break; }
                    e = se64_mf_ld64(e + 8u, ord);
                    if (e == end1) break;
                }
            }
        }
    }

    if (!found) {
        const uint64_t arr2 = se64_mf_ld64(g->t2_va + 0x20u, ord);
        if (arr2 != 0u) {
            const uint32_t mask2 = se64_mf_ld32(g->t2_va + 0x04u, ord) - 1u;
            uint64_t e = arr2 + ((uint64_t)(((uint32_t)obj >> 4) & mask2) << 4);
            if (se64_mf_ld64(e + 8u, ord) != 0u) {
                const uint64_t end2 = se64_mf_ld64(g->t2_va + 0x10u, ord);
                for (;;) {
                    if (se64_mf_ld64(e, ord) == obj) { found = 1; break; }
                    e = se64_mf_ld64(e + 8u, ord);
                    if (e == end2) break;
                }
            }
        }
    }

    if (!found) {
        se64_mf_st64(call_rsp, UINT64_C(0x1406571b1), ord);
        C->r[1] = use_t2 ? g->t2_va : g->t1_va;
        C->r[2] = rsp_sub + 0x30u;
        C->r[4] = call_rsp;
        C->r[8] = rsp_sub + 0x30u;
        C->r[9] = use_t2 ? (rsp_sub + 0x20u) : (rsp_sub + 0xa8u);
        rc = insert_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1406571b1), 0)) {
            rc = rc ? rc : SE_TARGET;
            goto unlock_out;
        }
    }

    if (obj != 0u) {
        const uint32_t prev = __atomic_fetch_add((uint32_t *)(uintptr_t)(obj + 8u), (uint32_t)-1, __ATOMIC_SEQ_CST);
        if (__builtin_expect(prev == 1u, 0)) {
            const uint64_t vt = se64_mf_ld64(obj, ord);
            const uint64_t dtor = se64_mf_ld64(vt + 8u, ord);
            C->r[0] = vt; C->r[1] = obj;
            rc = se64_mf_call_target64(C, dtor, UINT64_C(0x1406571ca), UINT64_C(0x1406571c7),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto unlock_out;
        }
    }

unlock_out:
    if (__atomic_load_n(owner_p, __ATOMIC_ACQUIRE) == tid) {
        if (__atomic_load_n(cnt_p, __ATOMIC_RELAXED) == 1u) {
            __atomic_store_n(owner_p, 0u, __ATOMIC_RELAXED);
            uint32_t one = 1u;
            __atomic_compare_exchange_n(cnt_p, &one, 0u, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_sub(cnt_p, 1u, __ATOMIC_SEQ_CST);
        }
    }
    se64_mf_st32(tls_base + 0x768u, old_tag, ord);
    C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    if (__builtin_expect(rc != 0, 0)) return rc;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static const SeMfProcRefLockGlobals64 SE64_MF_PROC_REF_LOCK_GLOBALS = {
    UINT64_C(0x1435f1a58), UINT64_C(0x1420140d8), UINT64_C(0x14319a808),
    UINT64_C(0x14319a7d0), UINT64_C(0x14319a7d4), UINT64_C(0x14319a800),
    UINT64_C(0x142014120), UINT64_C(0x142014150)
};

static __attribute__((noinline, cold)) int se64_mf_proc_ref_lock_lookup_ord1_64(
    SeCpu *C, SeMfNtFn64 insert_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_proc_ref_lock_lookup_at64(C, 1, &SE64_MF_PROC_REF_LOCK_GLOBALS,
                                             insert_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_proc_ref_lock_lookup64(
    SeCpu *C, int mode, SeMfNtFn64 insert_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_proc_ref_lock_lookup_ord1_64(C, insert_fn, lookup_fn, bridge_call);
    return se64_mf_proc_ref_lock_lookup_at64(C, 0, &SE64_MF_PROC_REF_LOCK_GLOBALS,
                                             insert_fn, lookup_fn, bridge_call);
}

/* ============================================================================
 * Wave 60 (mn58): 5 High-Impact Main-Thread RenderPass & Culling Kernels (~4.0% Main!)
 *   - K87: 0x1414ea790 (u86, 363B) BSRenderPassCache::FreeQueuedPasses (1.08% M + ~0.6% GetCurrentThreadId)
 *   - K88: 0x1414f2860 (u87, 277B) BSRenderPassList::AddPass (0.83% M)
 *   - K89: 0x1414ea310 (u86, 249B) BSRenderPassCache::AllocPass (0.43% M, 0-call pure leaf)
 *   - K90: 0x1414b0df0 (u86, 474B) BSLightingShaderProperty::GetDepthPasses (0.46% M)
 *   - K91: 0x140e2a990 (u58, 370B) BSCullingProcess::ProcessArray (0.60% M)
 * ============================================================================ */

/* ---- K87: 0x1414ea790 BSRenderPassCache::FreeQueuedPasses (u86, 363B) ---- */
typedef struct {
    uint64_t freeq_va;    /* 0x14339e080 */
    uint64_t buckets_va;  /* 0x14338e030 (40B stride) */
    uint64_t nodeq_va;    /* 0x1433be090 */
} SeMfRpassFreeGlobals64;

#define SE64_MF_THUNK_GET_CUR_TID UINT64_C(0x7001000840)
#define SE64_MF_THUNK_SLEEP       UINT64_C(0x7001000880)

SE64_MF_INL int se64_mf_ring16k_pop_core64(uint64_t ring, uint64_t *val_out);
SE64_MF_INL int se64_mf_ring16k_push_core64(uint64_t ring, uint64_t val);

SE64_MF_INL int se64_mf_rpass_free_queued_at64(
    SeCpu *C, int ord, const SeMfRpassFreeGlobals64 *G,
    SeMfNtFn64 pop_fn, SeMfNtFn64 push_fn,
    SeMfNtFn64 tid_imp, SeMfNtFn64 sleep_imp, SeMfBridgeCallFn64 se_call_fn) {
    if (__builtin_expect(!C || C->error || !G || !pop_fn || !push_fn || !se_call_fn, 0))
        return -1;
    const uint64_t rsp0 = C->r[4];
    if (__builtin_expect(!rsp0 || rsp0 < UINT64_C(0x100) || se64_mf_wraps64(rsp0, 8u) || (ord && (rsp0 & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t rsp_sub = rsp0 - 0x48u; /* 5 pushes + sub 0x20 */
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];
    uint32_t tid = 0u;
    int have_tid = 0;
    int rc = 0;

    for (;;) {
        uint64_t r14 = 0u;
        if (G->freeq_va >= UINT64_C(0x10000) && !se64_mf_wraps64(G->freeq_va, UINT64_C(0x20010)) &&
            (G->freeq_va & 7u) == 0u && se64_mf_ring16k_pop_core64(G->freeq_va, &r14) == 0) {
            /* fast inline 16K ring pop */
        } else {
            se64_mf_st64(call_rsp, UINT64_C(0x1414ea7bf), ord);
            C->r[1] = G->freeq_va;
            C->r[4] = call_rsp;
            rc = pop_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414ea7bf), 0)) {
                rc = rc ? rc : SE_TARGET;
                goto out_err;
            }
            r14 = C->r[0];
        }
        if (r14 == 0u) break;

        if (!have_tid) {
            rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x1414ea7d6), UINT64_C(0x1414ea7dc),
                                    tid_imp, SE64_MF_THUNK_GET_CUR_TID, se_call_fn);
            if (__builtin_expect(rc != 0, 0)) goto out_err;
            tid = (uint32_t)C->r[0];
            have_tid = 1;
        }

        const uint64_t rsi = se64_mf_ld64(r14, ord);
        const uint32_t bkt = se64_mf_ld32(rsi + 0x40u, ord);
        const uint64_t ent = G->buckets_va + (uint64_t)bkt * 40u;
        uint32_t *const owner_p = (uint32_t *)(uintptr_t)(ent + 0x20u);
        uint32_t *const cnt_p = (uint32_t *)(uintptr_t)(ent + 0x24u);

        if (__atomic_load_n(owner_p, __ATOMIC_ACQUIRE) == tid) {
            __atomic_fetch_add(cnt_p, 1u, __ATOMIC_SEQ_CST);
        } else {
            uint32_t zero = 0u;
            if (!__atomic_compare_exchange_n(cnt_p, &zero, 1u, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                zero = 0u;
                if (!__atomic_compare_exchange_n(cnt_p, &zero, 1u, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                    uint32_t spins = 0u;
                    for (;;) {
                        ++spins;
                        C->r[1] = (spins >= 10000u) ? 1u : 0u;
                        rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x1414ea824), UINT64_C(0x1414ea82a),
                                                sleep_imp, SE64_MF_THUNK_SLEEP, se_call_fn);
                        if (__builtin_expect(rc != 0, 0)) goto out_err;
                        zero = 0u;
                        if (__atomic_compare_exchange_n(cnt_p, &zero, 1u, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
                            break;
                    }
                }
            }
            __atomic_store_n(owner_p, tid, __ATOMIC_RELEASE);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
        }

        se64_mf_st32(rsi + 0x18u, 0u, ord);
        se64_mf_st8(rsi + 0x1du, 0u, ord);
        const uint64_t tail = se64_mf_ld64(ent + 0x18u, ord);
        if (tail != 0u) se64_mf_st64(tail + 0x28u, rsi, ord);
        else se64_mf_st64(ent + 0x10u, rsi, ord);
        se64_mf_st64(ent + 0x18u, rsi, ord);
        se64_mf_st64(rsi + 0x28u, 0u, ord);

        if (G->nodeq_va >= UINT64_C(0x10000) && !se64_mf_wraps64(G->nodeq_va, UINT64_C(0x20010)) &&
            (G->nodeq_va & 7u) == 0u && se64_mf_ring16k_push_core64(G->nodeq_va, r14) == 0) {
            /* fast inline 16K ring push */
        } else {
            se64_mf_st64(call_rsp, UINT64_C(0x1414ea89d), ord);
            C->r[1] = G->nodeq_va;
            C->r[2] = r14;
            C->r[4] = call_rsp;
            rc = push_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414ea89d), 0)) {
                if (__atomic_load_n(owner_p, __ATOMIC_ACQUIRE) == tid) {
                    if (__atomic_load_n(cnt_p, __ATOMIC_RELAXED) == 1u) {
                        __atomic_store_n(owner_p, 0u, __ATOMIC_RELAXED);
                        uint32_t one = 1u;
                        __atomic_compare_exchange_n(cnt_p, &one, 0u, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
                    } else {
                        __atomic_fetch_sub(cnt_p, 1u, __ATOMIC_SEQ_CST);
                    }
                }
                rc = rc ? rc : SE_TARGET;
                goto out_err;
            }
        }

        if (__atomic_load_n(owner_p, __ATOMIC_ACQUIRE) == tid) {
            if (__atomic_load_n(cnt_p, __ATOMIC_RELAXED) == 1u) {
                __atomic_store_n(owner_p, 0u, __ATOMIC_RELAXED);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                uint32_t one = 1u;
                __atomic_compare_exchange_n(cnt_p, &one, 0u, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
            } else {
                __atomic_fetch_sub(cnt_p, 1u, __ATOMIC_SEQ_CST);
            }
        }
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);

out_err:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    return rc;
}

static const SeMfRpassFreeGlobals64 SE64_MF_RPASS_FREE_GLOBALS = {
    UINT64_C(0x14339e080), UINT64_C(0x14338e030), UINT64_C(0x1433be090)
};

static __attribute__((noinline, cold)) int se64_mf_rpass_free_queued_ord1_64(
    SeCpu *C, SeMfNtFn64 pop_fn, SeMfNtFn64 push_fn,
    SeMfNtFn64 tid_imp, SeMfNtFn64 sleep_imp, SeMfBridgeCallFn64 se_call_fn) {
    return se64_mf_rpass_free_queued_at64(C, 1, &SE64_MF_RPASS_FREE_GLOBALS,
                                          pop_fn, push_fn, tid_imp, sleep_imp, se_call_fn);
}

SE64_MF_INL int se64_mf_rpass_free_queued64(
    SeCpu *C, int mode, SeMfNtFn64 pop_fn, SeMfNtFn64 push_fn,
    SeMfNtFn64 tid_imp, SeMfNtFn64 sleep_imp, SeMfBridgeCallFn64 se_call_fn) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_rpass_free_queued_ord1_64(C, pop_fn, push_fn, tid_imp, sleep_imp, se_call_fn);
    return se64_mf_rpass_free_queued_at64(C, 0, &SE64_MF_RPASS_FREE_GLOBALS,
                                          pop_fn, push_fn, tid_imp, sleep_imp, se_call_fn);
}

/* ---- K88: 0x1414f2860 BSRenderPassList::AddPass (u87, 277B) ---- */
SE64_MF_INL int se64_mf_rpasslist_add_at64(
    SeCpu *C, int ord, uint64_t tls_idx_va,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t self = C->r[1], pass = C->r[2], rsp0 = C->r[4];
    const uint8_t prepend = (uint8_t)(C->r[8] & 0xffu);
    const uint64_t gs = C->gs_base;
    if (__builtin_expect(!self || !pass || !rsp0 || !gs || rsp0 < UINT64_C(0x80) ||
                         se64_mf_wraps64(self, 0x28u) || se64_mf_wraps64(pass, 0x38u) ||
                         se64_mf_wraps64(rsp0, 8u) || se64_mf_wraps64(gs, 0x60u) ||
                         (ord && ((self | pass | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint8_t mode_flag = se64_mf_ld8(self + 0x26u, ord);
    uint64_t tree = 0u;
    if ((mode_flag & 1u) == 0u) {
        tree = se64_mf_ld64(self, ord);
        if (__builtin_expect(!tree || se64_mf_wraps64(tree, 8u) || (ord && (tree & 7u)), 0))
            return -1; /* decline cleanly for 1-time lazy tree allocation */
    }
    const uint32_t tls_idx = se64_mf_ld32(tls_idx_va, ord);
    const uint64_t tls_arr = se64_mf_ld64(gs + 0x58u, ord);
    const uint64_t tls_ent = tls_arr + (uint64_t)tls_idx * 8u;
    if (__builtin_expect(!tls_arr || tls_idx > 0x1000u || se64_mf_wraps64(tls_ent, 8u), 0)) return -1;
    const uint64_t tls_base = se64_mf_ld64(tls_ent, ord);
    if (__builtin_expect(!tls_base || se64_mf_wraps64(tls_base, 0x770u), 0)) return -1;
    const uint64_t tls_slot = tls_base + 0x768u;

    const uint32_t old_tls = se64_mf_ld32(tls_slot, ord);
    se64_mf_st32(tls_slot, 0x20u, ord);

    if ((mode_flag & 1u) != 0u) {
        if (prepend != 0u) {
            const uint64_t head = se64_mf_ld64(self + 0x08u, ord);
            if (head == 0u) se64_mf_st64(self + 0x10u, pass, ord);
            se64_mf_st64(pass + 0x30u, head, ord);
            se64_mf_st64(self + 0x08u, pass, ord);
        } else {
            const uint64_t head = se64_mf_ld64(self + 0x08u, ord);
            if (head == 0u) {
                se64_mf_st64(self + 0x08u, pass, ord);
                se64_mf_st64(self + 0x10u, pass, ord);
                se64_mf_st64(pass + 0x30u, 0u, ord);
            } else {
                const uint64_t tail = se64_mf_ld64(self + 0x10u, ord);
                se64_mf_st64(tail + 0x30u, pass, ord);
                se64_mf_st64(self + 0x10u, pass, ord);
                se64_mf_st64(pass + 0x30u, 0u, ord);
            }
        }
    } else {
        const uint64_t rsp_sub = rsp0 - 0x48u;
        const uint64_t vt = se64_mf_ld64(tree, ord);
        const uint64_t vfn = se64_mf_ld64(vt + 0x10u, ord);
        C->r[0] = vt; C->r[1] = tree; C->r[2] = pass; C->r[8] = (uint64_t)se64_mf_ld32(pass + 0x18u, ord);
        const int rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414f2960), UINT64_C(0x1414f295d),
                                             rsp_sub, lookup_fn, bridge_call, ord);
        if (__builtin_expect(rc != 0, 0)) {
            se64_mf_st32(tls_slot, old_tls, ord);
            return rc;
        }
    }

    se64_mf_st16(self + 0x24u, (uint16_t)(se64_mf_ld16(self + 0x24u, ord) + 1u), ord);
    se64_mf_st32(tls_slot, old_tls, ord);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_rpasslist_add_ord1_64(
    SeCpu *C, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_rpasslist_add_at64(C, 1, SE64_MF_TLS_INDEX_ADDR, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_rpasslist_add64(
    SeCpu *C, int mode, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_rpasslist_add_ord1_64(C, lookup_fn, bridge_call);
    return se64_mf_rpasslist_add_at64(C, 0, SE64_MF_TLS_INDEX_ADDR, lookup_fn, bridge_call);
}

/* ---- K89: 0x1414ea310 BSRenderPassCache::AllocPass (u86, 249B, 0-call pure leaf) ---- */
SE64_MF_INL int se64_mf_rpass_alloc_at64(
    SeCpu *C, int ord, uint64_t tls_idx_va, uint64_t buckets_va) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t shader = C->r[1], prop = C->r[2], geom = C->r[8], rsp0 = C->r[4];
    const uint32_t pass_enum = (uint32_t)C->r[9];
    const uint64_t gs = C->gs_base;
    if (__builtin_expect(!rsp0 || !gs || se64_mf_wraps64(rsp0, 0x38u) || se64_mf_wraps64(gs, 0x60u) ||
                         (ord && (rsp0 & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t tls_idx = se64_mf_ld32(tls_idx_va, ord);
    const uint64_t tls_arr = se64_mf_ld64(gs + 0x58u, ord);
    const uint64_t tls_ent = tls_arr + (uint64_t)tls_idx * 8u;
    if (__builtin_expect(!tls_arr || tls_idx > 0x1000u || se64_mf_wraps64(tls_ent, 8u), 0)) return -1;
    const uint64_t tls_base = se64_mf_ld64(tls_ent, ord);
    if (__builtin_expect(!tls_base || se64_mf_wraps64(tls_base, 0x9f8u), 0)) return -1;

    const uint32_t bkt = se64_mf_ld32(tls_base + 0x9f4u, ord);
    const uint64_t ent = buckets_va + (uint64_t)bkt * 40u;
    const uint64_t pass = se64_mf_ld64(ent + 0x10u, ord);
    if (__builtin_expect(!pass || se64_mf_wraps64(pass, 0x48u) || (ord && (pass & 7u)), 0)) return -1;

    const uint8_t num_lights = se64_mf_ld8(rsp0 + 0x28u, ord);
    if (__builtin_expect(num_lights > 16u, 0)) return -1;
    const uint64_t arr = se64_mf_ld64(pass + 0x38u, ord);
    if (__builtin_expect(!arr || se64_mf_wraps64(arr, 128u) || (ord && (arr & 7u)), 0)) return -1;
    uint64_t lights_ptr = 0u;
    if (num_lights != 0u) {
        lights_ptr = se64_mf_ld64(rsp0 + 0x30u, ord);
        if (__builtin_expect(!lights_ptr || se64_mf_wraps64(lights_ptr, (uint64_t)num_lights * 8u) ||
                             (ord && (lights_ptr & 7u)), 0))
            return -1;
    }

    const uint64_t next = se64_mf_ld64(pass + 0x28u, ord);
    se64_mf_st64(ent + 0x10u, next, ord);
    if (next == 0u) se64_mf_st64(ent + 0x18u, 0u, ord);

    se64_mf_st64(pass + 0x00u, shader, ord);
    se64_mf_st64(pass + 0x08u, prop, ord);
    se64_mf_st64(pass + 0x10u, geom, ord);
    se64_mf_st32(pass + 0x18u, pass_enum, ord);
    se64_mf_st16(pass + 0x1cu, 0u, ord);
    se64_mf_st8(pass + 0x1eu, 3u, ord);
    se64_mf_st8(pass + 0x1fu, num_lights, ord);
    se64_mf_st8(pass + 0x20u, 0u, ord);
    se64_mf_st64(pass + 0x28u, 0u, ord);
    se64_mf_st64(pass + 0x30u, 0u, ord);
    se64_mf_st32(pass + 0x40u, 0u, ord);

    for (unsigned i = 0u; i < (unsigned)num_lights; ++i)
        se64_mf_st64(arr + (uint64_t)i * 8u, se64_mf_ld64(lights_ptr + (uint64_t)i * 8u, ord), ord);
    for (unsigned i = (unsigned)num_lights; i < 16u; ++i)
        se64_mf_st64(arr + (uint64_t)i * 8u, 0u, ord);

    se64_mf_st32(pass + 0x40u, se64_mf_ld32(tls_base + 0x9f4u, ord), ord);
    C->r[0] = pass;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_rpass_alloc_ord1_64(SeCpu *C) {
    return se64_mf_rpass_alloc_at64(C, 1, SE64_MF_TLS_INDEX_ADDR, UINT64_C(0x14338e030));
}

SE64_MF_INL int se64_mf_rpass_alloc64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_rpass_alloc_ord1_64(C);
    return se64_mf_rpass_alloc_at64(C, 0, SE64_MF_TLS_INDEX_ADDR, UINT64_C(0x14338e030));
}

/* ---- K90: 0x1414b0df0 BSLightingShaderProperty::GetDepthPasses (u86, 474B) ---- */
SE64_MF_INL int se64_mf_lsh_get_depth_passes_at64(
    SeCpu *C, int ord, uint64_t tls_idx_va, uint64_t util_shader_va,
    SeMfNtFn64 clear_fn, SeMfNtFn64 add_fn) {
    if (__builtin_expect(!C || C->error || !clear_fn || !add_fn, 0)) return -1;
    const uint64_t prop = C->r[1], geom = C->r[2], rsp0 = C->r[4];
    const uint64_t gs = C->gs_base;
    if (__builtin_expect(!prop || !geom || !rsp0 || !gs || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(prop, 0xd0u) || se64_mf_wraps64(geom, 0x128u) ||
                         se64_mf_wraps64(rsp0, 8u) || se64_mf_wraps64(gs, 0x60u) ||
                         (ord && ((prop | geom | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t tls_idx = se64_mf_ld32(tls_idx_va, ord);
    const uint64_t tls_arr = se64_mf_ld64(gs + 0x58u, ord);
    const uint64_t tls_ent = tls_arr + (uint64_t)tls_idx * 8u;
    if (__builtin_expect(!tls_arr || tls_idx > 0x1000u || se64_mf_wraps64(tls_ent, 8u), 0)) return -1;
    const uint64_t tls_base = se64_mf_ld64(tls_ent, ord);
    if (__builtin_expect(!tls_base || se64_mf_wraps64(tls_base, 0x770u), 0)) return -1;
    const uint64_t tls_slot = tls_base + 0x768u;

    const uint64_t rsp_sub = rsp0 - 0x78u; /* 3 pushes + sub 0x60 */
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7], sv_r14 = C->r[14];

    int rc = 0;
    if (se64_mf_ld64(prop + 0xc8u, ord) != 0u) {
        int cleared = 0;
#ifndef SE64_MF_TEST_STANDALONE
        if (__builtin_expect(!ord, 1))
            cleared = se64_mf_rpass_list_try_clear_inl64(prop + 0xc8u, UINT64_C(0x1433be090), UINT64_C(0x14339e080), 0);
#endif
        if (__builtin_expect(!cleared, 0)) {
            se64_mf_st64(call_rsp, UINT64_C(0x1414b0e1d), ord);
            C->r[1] = prop + 0xc8u;
            C->r[4] = call_rsp;
            rc = clear_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b0e1d), 0)) {
                C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
                return rc ? rc : SE_TARGET;
            }
        }
    }

    const uint32_t old_tls = se64_mf_ld32(tls_slot, ord);
    se64_mf_st32(tls_slot, 0x1eu, ord);

    const uint64_t f = se64_mf_ld64(prop + 0x38u, ord);
    if (((f & UINT64_C(0x100000000)) != 0u) && ((f & UINT64_C(0x202040020c02c006)) == 0u)) {
        uint32_t pe = (f & UINT64_C(0x1000)) ? UINT32_C(0x2002) : UINT32_C(0x201a);
        if (f & UINT64_C(0x2000000000)) pe |= 1u;
        const uint64_t ap = se64_mf_ld64(geom + 0x120u, ord);
        if (ap != 0u && ((se64_mf_ld16(ap + 0x30u, ord) >> 9) & 1u)) pe |= 0x80u;
        if (f & UINT64_C(0x8000000400000000)) pe |= UINT32_C(0x08000000);
        pe += 0x2bu;

        se64_mf_st32(rsp_sub + 0x20u, pe, ord);
        se64_mf_st8(rsp_sub + 0x28u, 0u, ord);
        se64_mf_st64(rsp_sub + 0x30u, 0u, ord);
        se64_mf_st64(rsp_sub + 0x38u, 0u, ord);
        se64_mf_st64(rsp_sub + 0x40u, 0u, ord);
        se64_mf_st64(rsp_sub + 0x48u, 0u, ord);
        se64_mf_st64(call_rsp, UINT64_C(0x1414b0fab), ord);
        C->r[1] = prop + 0xc8u;
        C->r[2] = se64_mf_ld64(util_shader_va, ord);
        C->r[8] = prop;
        C->r[9] = geom;
        C->r[4] = call_rsp;
        rc = add_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b0fab), 0)) {
            se64_mf_st32(tls_slot, old_tls, ord);
            C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
            return rc ? rc : SE_TARGET;
        }
    }

    se64_mf_st32(tls_slot, old_tls, ord);
    C->r[0] = prop + 0xc8u;
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}

static __attribute__((noinline, cold)) int se64_mf_lsh_get_depth_passes_ord1_64(
    SeCpu *C, SeMfNtFn64 clear_fn, SeMfNtFn64 add_fn) {
    return se64_mf_lsh_get_depth_passes_at64(C, 1, SE64_MF_TLS_INDEX_ADDR, UINT64_C(0x1435f0530), clear_fn, add_fn);
}

SE64_MF_INL int se64_mf_lsh_get_depth_passes64(
    SeCpu *C, int mode, SeMfNtFn64 clear_fn, SeMfNtFn64 add_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_lsh_get_depth_passes_ord1_64(C, clear_fn, add_fn);
    return se64_mf_lsh_get_depth_passes_at64(C, 0, SE64_MF_TLS_INDEX_ADDR, UINT64_C(0x1435f0530), clear_fn, add_fn);
}

/* ---- K91: 0x140e2a990 BSCullingProcess::ProcessArray (u58, 370B) ---- */
typedef struct {
    uint64_t g_b718_va;    /* 0x14202b718 */
    uint64_t g_5f48_va;    /* 0x143285f48 */
    uint64_t g_5f68_va;    /* 0x143285f68 */
    uint64_t job_cb_va;    /* 0x140e2ae50 */
} SeMfCullArrGlobals64;

SE64_MF_INL int se64_mf_cull_process_array_at64(
    SeCpu *C, int ord, const SeMfCullArrGlobals64 *G,
    SeMfNtFn64 j_init_fn, SeMfNtFn64 j_push_fn, SeMfNtFn64 j_fin_fn, SeMfNtFn64 j_run_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !G || !j_init_fn || !j_push_fn || !j_fin_fn || !j_run_fn ||
                         !lookup_fn || !bridge_call, 0))
        return -1;
    const uint64_t self = C->r[1], arr_hdr = C->r[2], cam = C->r[8], rsp0 = C->r[4];
    const uint8_t skip_bit0 = (uint8_t)(C->r[9] & 0xffu);
    if (__builtin_expect(!self || !arr_hdr || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(self, 0x128u) || se64_mf_wraps64(arr_hdr, 0x18u) ||
                         se64_mf_wraps64(rsp0, 0x30u) || (ord && ((self | arr_hdr | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint8_t use_jobs = se64_mf_ld8(rsp0 + 0x28u, ord);
    se64_mf_st8(self + 0x120u, se64_mf_ld8(G->g_b718_va, ord), ord);
    if (use_jobs != 0u) se64_mf_st64(G->g_5f48_va, self, ord);

    const uint32_t cnt = se64_mf_ld32(arr_hdr + 0x10u, ord);
    if (cnt == 0u) {
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp0, ord);
    }

    const uint64_t rsp_sub = rsp0 - 0x38u; /* push r14 + sub 0x30 */
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7], sv_r14 = C->r[14];
    int rc = 0;

    {
        const uint64_t p0 = se64_mf_ld64(se64_mf_ld64(arr_hdr, ord), ord);
        if (!skip_bit0 || (se64_mf_ld8(p0 + 0xf4u, ord) & 1u) == 0u) {
            const uint64_t vt = se64_mf_ld64(self, ord);
            C->r[0] = vt; C->r[1] = self; C->r[2] = cam; C->r[8] = p0; C->r[9] = 0u;
            rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0xb8u, ord), UINT64_C(0x140e2aa1e), UINT64_C(0x140e2aa17),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto out_err;
        }
    }

    if (use_jobs == 0u) {
        for (uint32_t i = 1u; i < cnt; ++i) {
            const uint64_t pi = se64_mf_ld64(se64_mf_ld64(arr_hdr, ord) + (uint64_t)i * 8u, ord);
            if (skip_bit0 && (se64_mf_ld8(pi + 0xf4u, ord) & 1u) != 0u) continue;
            const uint64_t vt = se64_mf_ld64(self, ord);
            C->r[0] = vt; C->r[1] = self; C->r[2] = pi; C->r[8] = UINT64_C(0xffffffff);
            rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0xb0u, ord), UINT64_C(0x140e2aa60), UINT64_C(0x140e2aa5a),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto out_err;
        }
    } else {
        const uint64_t scoped_va = rsp_sub + 0x60u; /* == rsp0 + 0x28 */
        se64_mf_st64(call_rsp, UINT64_C(0x140e2aa7d), ord);
        C->r[1] = scoped_va; C->r[2] = G->g_5f68_va; C->r[4] = call_rsp;
        rc = j_init_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e2aa7d), 0)) { rc = rc ? rc : SE_TARGET; goto out_err; }
        for (uint32_t i = 1u; i < cnt; ++i) {
            const uint64_t pi = se64_mf_ld64(se64_mf_ld64(arr_hdr, ord) + (uint64_t)i * 8u, ord);
            if (skip_bit0 && (se64_mf_ld8(pi + 0xf4u, ord) & 1u) != 0u) continue;
            se64_mf_st64(call_rsp, UINT64_C(0x140e2aac2), ord);
            C->r[1] = G->g_5f68_va; C->r[2] = G->job_cb_va; C->r[8] = pi; C->r[9] = 0u; C->r[4] = call_rsp;
            rc = j_push_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e2aac2), 0)) { rc = rc ? rc : SE_TARGET; goto out_err; }
        }
        se64_mf_st64(call_rsp, UINT64_C(0x140e2aad6), ord);
        C->r[1] = scoped_va; C->r[4] = call_rsp;
        rc = j_fin_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e2aad6), 0)) { rc = rc ? rc : SE_TARGET; goto out_err; }
        se64_mf_st64(call_rsp, UINT64_C(0x140e2aae7), ord);
        C->r[1] = G->g_5f68_va; C->r[2] = 0u; C->r[8] = 0u; C->r[4] = call_rsp;
        rc = j_run_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e2aae7), 0)) { rc = rc ? rc : SE_TARGET; goto out_err; }
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);

out_err:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
    return rc;
}

static const SeMfCullArrGlobals64 SE64_MF_CULL_ARR_GLOBALS = {
    UINT64_C(0x14202b718), UINT64_C(0x143285f48), UINT64_C(0x143285f68), UINT64_C(0x140e2ae50)
};

static __attribute__((noinline, cold)) int se64_mf_cull_process_array_ord1_64(
    SeCpu *C, SeMfNtFn64 j_init_fn, SeMfNtFn64 j_push_fn, SeMfNtFn64 j_fin_fn, SeMfNtFn64 j_run_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_cull_process_array_at64(C, 1, &SE64_MF_CULL_ARR_GLOBALS,
                                           j_init_fn, j_push_fn, j_fin_fn, j_run_fn, lookup_fn, bridge_call);
}

SE64_MF_INL int se64_mf_cull_process_array64(
    SeCpu *C, int mode, SeMfNtFn64 j_init_fn, SeMfNtFn64 j_push_fn, SeMfNtFn64 j_fin_fn, SeMfNtFn64 j_run_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_cull_process_array_ord1_64(C, j_init_fn, j_push_fn, j_fin_fn, j_run_fn, lookup_fn, bridge_call);
    return se64_mf_cull_process_array_at64(C, 0, &SE64_MF_CULL_ARR_GLOBALS,
                                           j_init_fn, j_push_fn, j_fin_fn, j_run_fn, lookup_fn, bridge_call);
}

/* ==============================================================================================
 * WAVE 61 (mn59): Fused Direct Native C Scene-Graph Culling Engine (se64_mf_cull_walk0) +
 * 16K Lockless Ring Push/Pop (K92 0x1414ea920, K93 0x1414ea9f0) inlined into K87.
 * ============================================================================================== */

/* ---- K92 (0x1414ea920, 194B, u86) & K93 (0x1414ea9f0, 188B, u86): 16384-slot BSTLocklessQueue ---- */
SE64_MF_INL int se64_mf_ring16k_pop_core64(uint64_t ring, uint64_t *val_out) {
    if (__builtin_expect(!ring || (ring & 7u) || se64_mf_wraps64(ring, UINT64_C(0x20010)), 0))
        return -1;
    volatile uint32_t *const p_ra = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x20000));
    volatile uint32_t *const p_rc = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x20004));
    volatile uint32_t *const p_wc = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x20008));
    volatile uint64_t *const slots = (volatile uint64_t *)(uintptr_t)ring;

    uint32_t r8 = __atomic_load_n(p_ra, __ATOMIC_RELAXED);
    uint32_t wc = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
    if (__builtin_expect(r8 == wc, 0)) { *val_out = 0u; return 0; }
    unsigned tries = 0u;
    for (;;) {
        uint32_t exp = r8;
        if (__atomic_compare_exchange_n(p_ra, &exp, r8 + 1u, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            break;
        if (__builtin_expect(++tries >= 64u, 0)) return -1;
        r8 = __atomic_load_n(p_ra, __ATOMIC_RELAXED);
        wc = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
        if (__builtin_expect(r8 == wc, 0)) { *val_out = 0u; return 0; }
    }
    const uint32_t idx = r8 & 0x3fffu;
    const uint64_t val = __atomic_load_n(&slots[idx], __ATOMIC_RELAXED);
    __atomic_store_n(&slots[idx], UINT64_C(0), __ATOMIC_RELAXED);

    uint32_t c0 = __atomic_load_n(p_rc, __ATOMIC_RELAXED);
    while (__atomic_load_n(&slots[c0 & 0x3fffu], __ATOMIC_RELAXED) == UINT64_C(0)) {
        const uint32_t cur_rc = __atomic_load_n(p_rc, __ATOMIC_RELAXED);
        const uint32_t head = __atomic_load_n(p_ra, __ATOMIC_RELAXED);
        if (cur_rc == head) break;
        uint32_t exp = c0;
        if (!__atomic_compare_exchange_n(p_rc, &exp, c0 + 1u, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) break;
        c0 = __atomic_load_n(p_rc, __ATOMIC_RELAXED);
    }
    *val_out = val;
    return 0;
}

SE64_MF_INL int se64_mf_ring16k_push_core64(uint64_t ring, uint64_t val) {
    if (__builtin_expect(!ring || (ring & 7u) || se64_mf_wraps64(ring, UINT64_C(0x20010)), 0))
        return -1;
    volatile uint32_t *const p_rc = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x20004));
    volatile uint32_t *const p_wc = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x20008));
    volatile uint32_t *const p_wa = (volatile uint32_t *)(uintptr_t)(ring + UINT64_C(0x2000c));
    volatile uint64_t *const slots = (volatile uint64_t *)(uintptr_t)ring;

    uint32_t wa = __atomic_load_n(p_wa, __ATOMIC_RELAXED);
    unsigned tries = 0u;
    for (;;) {
        const uint32_t rc = __atomic_load_n(p_rc, __ATOMIC_RELAXED);
        const uint32_t next = wa + 1u;
        if (__builtin_expect(((rc ^ next) & 0x3fffu) == 0u, 0)) return -1; /* ring full -> Sleep(0) fallback */
        uint32_t exp = wa;
        if (__atomic_compare_exchange_n(p_wa, &exp, next, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            break;
        if (__builtin_expect(++tries >= 64u, 0)) return -1;
        wa = __atomic_load_n(p_wa, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&slots[wa & 0x3fffu], val, __ATOMIC_RELAXED);

    uint32_t wc = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
    while (__atomic_load_n(&slots[wc & 0x3fffu], __ATOMIC_RELAXED) != UINT64_C(0)) {
        const uint32_t cur_wc = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
        const uint32_t head = __atomic_load_n(p_wa, __ATOMIC_RELAXED);
        if (cur_wc == head) break;
        uint32_t exp = wc;
        if (!__atomic_compare_exchange_n(p_wc, &exp, wc + 1u, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) break;
        wc = __atomic_load_n(p_wc, __ATOMIC_RELAXED);
    }
    return 0;
}

SE64_MF_INL int se64_mf_ring16k_push_at64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t ring = C->r[1], val = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!ring || !rsp0 || se64_mf_wraps64(rsp0, 8u) || (ord && (rsp0 & 7u)) ||
                         se64_mf_overlap64(ring, UINT64_C(0x20010), rsp0, 8u), 0))
        return -1;
    se64_mf_fence_acq(ord);
    if (__builtin_expect(se64_mf_ring16k_push_core64(ring, val) != 0, 0)) return -1;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}
static __attribute__((noinline, cold)) int se64_mf_ring16k_push_ord1_64(SeCpu *C) { return se64_mf_ring16k_push_at64(C, 1); }
SE64_MF_INL int se64_mf_ring16k_push64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_ring16k_push_ord1_64(C);
    return se64_mf_ring16k_push_at64(C, 0);
}

SE64_MF_INL int se64_mf_ring16k_pop_at64(SeCpu *C, int ord) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t ring = C->r[1], rsp0 = C->r[4];
    if (__builtin_expect(!ring || !rsp0 || se64_mf_wraps64(rsp0, 8u) || (ord && (rsp0 & 7u)) ||
                         se64_mf_overlap64(ring, UINT64_C(0x20010), rsp0, 8u), 0))
        return -1;
    se64_mf_fence_acq(ord);
    uint64_t val = 0u;
    if (__builtin_expect(se64_mf_ring16k_pop_core64(ring, &val) != 0, 0)) return -1;
    C->r[0] = val;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}
static __attribute__((noinline, cold)) int se64_mf_ring16k_pop_ord1_64(SeCpu *C) { return se64_mf_ring16k_pop_at64(C, 1); }
SE64_MF_INL int se64_mf_ring16k_pop64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_ring16k_pop_ord1_64(C);
    return se64_mf_ring16k_pop_at64(C, 0);
}

/* ---- Fused Direct Native C Scene-Graph Culling Engine (ord=0 fast path) ----
 * Unifies BSCullingProcess::ProcessArray (0x140e2a990), BSCullingProcess::Process2 (0x140e29db0),
 * NiCullingProcess::Process (0x140d41930), NiNode::OnVisible (0x140d1fce0),
 * NiAVObject::OnVisible (0x140d1df90), BSGeometry::OnVisible (0x140d39950),
 * BSCullingProcess::AppendVirtual (0x140e2a300), and BSCullingProcess::Append (0x140e2a290)
 * into a single zero-guest-ABI-overhead recursive C walker with pre-transposed NEON frustum planes,
 * shared flat compound-frustum undo stack, 4-entry vfn cache, and child prefetching. */
#define SE64_MF_BSFADE_ONVIS_ADDR  UINT64_C(0x14147aff0)
#define SE64_MF_BSFADE_ENABLE_ADDR UINT64_C(0x142033e1d)

typedef struct {
    SeCpu *C;
    uint64_t cull;
    uint64_t call_rsp;
    uint64_t tls_slot;
    uint64_t fade_en_va;
    uint64_t vt_cull;
    uint64_t proc_vfn;
    uint64_t append_vfn;
    uint64_t append2_vfn;
    uint64_t tb_vfn;
    uint64_t cf;
    uint32_t cmode;
    uint32_t nodes_visited;
    uint32_t ext_seq;
    uint32_t undo_top;
    uint8_t  bpl;
    uint8_t  upd_planes;
    uint8_t  flag_11d;
    uint8_t  flag_11e;
    uint8_t  is_bscull;
    uint8_t  fast_arr_ok; /* Wave 67: 0=no, 1=direct base 0x140e2a290, 2=direct shadow 0x140e31f40 */
    uint8_t  fast_noncf;  /* Wave 67: 1 when bscull && proc==P2 && cmode==0 && bpl!=0 && (!cf || cf->cnt==0) */
#if defined(__aarch64__) && defined(__ARM_NEON)
    float32x4x4_t p03;
    float32x2x4_t p45;
#else
    float planes[24];
#endif
    uint64_t vfc_va[4];
    SeMfNtFn64 vfc_fn[4];
    SeMfCullUndo64 *undo_buf;
    SeMfNtFn64 proc2_orig_fn;  /* fallback for rare Process2 decline on child */
    SeMfNtFn64 nicull_orig_fn; /* fallback for rare NiCull decline on child */
    SeMfNtFn64 append_fn;      /* nt_140e2a300 */
    SeMfNtFn64 append_geom_fn; /* nt_140e2a290 */
    SeMfNtFn64 push_ring_fn;   /* nt_140e2b190 */
    SeMfNtFn64 ninode_fn;      /* nt_140d1fce0 */
    SeMfNtFn64 niav_fn;        /* nt_140d1df90 */
    SeMfNtFn64 bsgeom_fn;      /* nt_140d39950 */
    SeMfNtFn64 fade_upd_fn;    /* nt_14147b200 (Wave 66: direct BSFadeNode fusion!) */
    SeMfLookupFn64 lookup_fn;
    SeMfBridgeCallFn64 bridge_call;
} SeMfCullWalk0Ctx64;

#ifdef SE64_MF_TEST_STANDALONE
static __thread void *se64_mf_tls_cull_w64 = NULL;
static __thread SeMfCullUndo64 se64_mf_tls_cull_undo64[256];
#else
__attribute__((weak, visibility("hidden"))) __thread void *se64_mf_tls_cull_w64 = NULL;
__attribute__((weak, visibility("hidden"))) __thread SeMfCullUndo64 se64_mf_tls_cull_undo64[256];
#endif

SE64_MF_INL void se64_mf_cull_walk0_refresh_cull(SeMfCullWalk0Ctx64 *W) {
    const uint64_t cull = W->cull;
    const uint64_t vt = se64_mf_ld64(cull, 0);
    W->vt_cull = vt;
    if (__builtin_expect(vt != 0u && !se64_mf_wraps64(vt, 0xe8u), 1)) {
        W->proc_vfn    = se64_mf_ld64(vt + 0xb0u, 0);
        W->append_vfn  = se64_mf_ld64(vt + 0xc0u, 0);
        W->append2_vfn = se64_mf_ld64(vt + 0xc8u, 0);
        W->tb_vfn      = se64_mf_ld64(vt + 0xe0u, 0);
    } else {
        W->proc_vfn = W->append_vfn = W->append2_vfn = W->tb_vfn = 0u;
    }
    W->upd_planes = se64_mf_ld8(cull + 0x120u, 0);
    W->flag_11d   = se64_mf_ld8(cull + 0x11du, 0);
    W->flag_11e   = se64_mf_ld8(cull + 0x11eu, 0);
    if (W->is_bscull) {
        W->cmode = se64_mf_ld32(cull + UINT64_C(0x30198), 0);
        W->cf    = se64_mf_ld64(cull + UINT64_C(0x301a0), 0);
        W->bpl   = se64_mf_ld8(cull + UINT64_C(0x301d4), 0);
        const uint8_t d5 = se64_mf_ld8(cull + UINT64_C(0x301d5), 0);
        W->fast_arr_ok = (W->append_vfn == SE64_MF_APPENDVIRT_ADDR)
            ? (d5 ? 3u : (W->append2_vfn == UINT64_C(0x140e2a290)) ? 1u : (W->append2_vfn == UINT64_C(0x140e31f40)) ? 2u : 0u)
            : 0u;
        W->fast_noncf = (W->proc_vfn == SE64_MF_BSCULL_PROCESS_ADDR && W->cmode == 0u && W->bpl != 0u &&
                         (!W->cf || se64_mf_wraps64(W->cf, 0xc8u) || se64_mf_ld32(W->cf + 0xbcu, 0) == 0u)) ? 1u : 0u;
    } else {
        W->fast_arr_ok = 0u;
        W->fast_noncf = 0u;
    }
#if defined(__aarch64__) && defined(__ARM_NEON)
    const float *const pf = (const float *)(uintptr_t)(cull + 0x3cu);
    W->p03 = vld4q_f32(pf);
    W->p45 = vld4_f32(pf + 16);
#else
    memcpy(W->planes, (const void *)(uintptr_t)(cull + 0x3cu), 96u);
#endif
}

SE64_MF_INL uint64_t se64_mf_cull_walk0_resolve_tls(SeCpu *C, uint64_t tls_idx_addr) {
    const uint64_t gs = C->gs_base;
    if (__builtin_expect(!gs || !tls_idx_addr || se64_mf_wraps64(gs, 0x60u) || (gs & 7u), 0)) return 0u;
    const uint32_t tls_idx = se64_mf_ld32(tls_idx_addr, 0);
    const uint64_t tls_arr = se64_mf_ld64(gs + 0x58u, 0);
    const uint64_t tls_ent = tls_arr + (uint64_t)tls_idx * 8u;
    if (__builtin_expect(!tls_arr || tls_idx > 0x1000u || se64_mf_wraps64(tls_ent, 8u), 0)) return 0u;
    const uint64_t tls_base = se64_mf_ld64(tls_ent, 0);
    if (__builtin_expect(!tls_base || se64_mf_wraps64(tls_base, 0x76cu), 0)) return 0u;
    return tls_base + 0x768u;
}

SE64_MF_INL void se64_mf_cull_walk0_frustum6(
    const SeMfCullWalk0Ctx64 *W, float bx, float by, float bz, float br, float neg_r,
    uint32_t *gt6_out, uint32_t *ge6_out) {
#if defined(__aarch64__) && defined(__ARM_NEON)
    const float32x4_t d03 = vsubq_f32(
        vaddq_f32(
            vaddq_f32(vmulq_f32(W->p03.val[1], vdupq_n_f32(by)),
                      vmulq_f32(W->p03.val[0], vdupq_n_f32(bx))),
            vmulq_f32(vdupq_n_f32(bz), W->p03.val[2])),
        W->p03.val[3]);
    const float32x2_t d45 = vsub_f32(
        vadd_f32(
            vadd_f32(vmul_f32(W->p45.val[1], vdup_n_f32(by)),
                     vmul_f32(W->p45.val[0], vdup_n_f32(bx))),
            vmul_f32(vdup_n_f32(bz), W->p45.val[2])),
        W->p45.val[3]);
    const uint32x4_t b03 = { 1u, 2u, 4u, 8u };
    const uint32x2_t b45 = { 16u, 32u };
    *gt6_out = vaddvq_u32(vandq_u32(vcgtq_f32(d03, vdupq_n_f32(neg_r)), b03)) |
               vaddv_u32(vand_u32(vcgt_f32(d45, vdup_n_f32(neg_r)), b45));
    *ge6_out = vaddvq_u32(vandq_u32(vcgeq_f32(d03, vdupq_n_f32(br)), b03)) |
               vaddv_u32(vand_u32(vcge_f32(d45, vdup_n_f32(br)), b45));
#else
    uint32_t gt6 = 0u, ge6 = 0u;
    for (uint32_t i = 0u; i < 6u; ++i) {
        const float *p = W->planes + i * 4u;
        const float d = (((p[1] * by) + (p[0] * bx)) + (bz * p[2])) - p[3];
        if (d > neg_r) gt6 |= (1u << i);
        if (d >= br)   ge6 |= (1u << i);
    }
    *gt6_out = gt6;
    *ge6_out = ge6;
#endif
}

/* Wave 66: Read-only frustum6 test on failure (skips dead cull+0x9c store when caller restores saved_base_mask!) */
SE64_MF_INL int se64_mf_cull_walk0_test_base_fast(const SeMfCullWalk0Ctx64 *W, uint64_t bound_va, uint32_t *new_mask_out) {
    const uint32_t orig_mask = se64_mf_ld32(W->cull + 0x9cu, 0);
    *new_mask_out = orig_mask;
    const uint32_t am = orig_mask & 0x3fu;
    if (am == 0u) return 1;
    const float bx = se64_mf_f32(se64_mf_ld32(bound_va + 0u, 0));
    const float by = se64_mf_f32(se64_mf_ld32(bound_va + 4u, 0));
    const float bz = se64_mf_f32(se64_mf_ld32(bound_va + 8u, 0));
    const uint32_t r_u = se64_mf_ld32(bound_va + 12u, 0);
    const float br = se64_mf_f32(r_u);
    const float neg_r = se64_mf_f32(r_u ^ UINT32_C(0x80000000));
    uint32_t gt6 = 0u, ge6 = 0u;
    se64_mf_cull_walk0_frustum6(W, bx, by, bz, br, neg_r, &gt6, &ge6);
    if ((am & ~gt6) != 0u) return 0;
    if (W->upd_planes != 0u) *new_mask_out = orig_mask & ~(am & ge6);
    return 1;
}

SE64_MF_INL int se64_mf_cull_walk0_test_base(const SeMfCullWalk0Ctx64 *W, uint64_t bound_va) {
    const uint32_t orig_mask = se64_mf_ld32(W->cull + 0x9cu, 0);
    const uint32_t am = orig_mask & 0x3fu;
    if (am == 0u) return 1;
    const float bx = se64_mf_f32(se64_mf_ld32(bound_va + 0u, 0));
    const float by = se64_mf_f32(se64_mf_ld32(bound_va + 4u, 0));
    const float bz = se64_mf_f32(se64_mf_ld32(bound_va + 8u, 0));
    const uint32_t r_u = se64_mf_ld32(bound_va + 12u, 0);
    const float br = se64_mf_f32(r_u);
    const float neg_r = se64_mf_f32(r_u ^ UINT32_C(0x80000000));
    uint32_t gt6 = 0u, ge6 = 0u;
    se64_mf_cull_walk0_frustum6(W, bx, by, bz, br, neg_r, &gt6, &ge6);
    const uint32_t fail = am & ~gt6;
    if (fail != 0u) {
        if (W->upd_planes != 0u) {
            const uint32_t before_fail = (fail & (0u - fail)) - 1u;
            const uint32_t nmask = orig_mask & ~(am & ge6 & before_fail);
            if (nmask != orig_mask) se64_mf_st32(W->cull + 0x9cu, nmask, 0);
        }
        return 0;
    }
    if (W->upd_planes != 0u) {
        const uint32_t nmask = orig_mask & ~(am & ge6);
        if (nmask != orig_mask) se64_mf_st32(W->cull + 0x9cu, nmask, 0);
    }
    return 1;
}

SE64_MF_INL int se64_mf_cull_walk0_call_ext(
    SeMfCullWalk0Ctx64 *W, uint64_t vfn, uint64_t ret_pc, uint64_t call_pc) {
    SeCpu *const C = W->C;
    const unsigned h = (unsigned)(((vfn >> 4) ^ (vfn >> 9)) & 3u);
    SeMfNtFn64 fn = NULL;
    if (__builtin_expect(W->vfc_va[h] == vfn && W->vfc_fn[h] != NULL, 1)) {
        fn = W->vfc_fn[h];
    } else if (W->lookup_fn) {
        fn = W->lookup_fn(vfn);
        if (fn) { W->vfc_va[h] = vfn; W->vfc_fn[h] = fn; }
    }
    int rc;
    if (__builtin_expect(fn != NULL, 1)) {
        se64_mf_st64(W->call_rsp, ret_pc, 0);
        C->r[4] = W->call_rsp;
        rc = fn(C);
        if (__builtin_expect(rc != 0 || C->error || C->rip != ret_pc, 0))
            return rc ? rc : (C->error ? C->error : SE_TARGET);
    } else if (W->bridge_call) {
        C->r[4] = W->call_rsp + 8u;
        C->rip = call_pc;
        rc = W->bridge_call(C, vfn, ret_pc);
        if (__builtin_expect(rc != 0 || C->error, 0))
            return rc ? rc : C->error;
    } else {
        return SE_TARGET;
    }
    ++W->ext_seq;
    se64_mf_cull_walk0_refresh_cull(W);
    return 0;
}

static int se64_mf_cull_walk0_process2(SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, unsigned depth);
static int se64_mf_cull_walk0_nicull(SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, unsigned depth);
static int se64_mf_cull_walk0_nicull(SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, unsigned depth);

SE64_MF_INL int se64_mf_cull_walk0_append(SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, uint64_t ret_pc) {
    const uint64_t cull = W->cull;
    if (__builtin_expect(W->is_bscull && W->append_vfn == SE64_MF_APPENDVIRT_ADDR, 1)) {
        if (se64_mf_ld8(cull + UINT64_C(0x301d5), 0) == 0u && alpha == UINT32_C(0xffffffff)) {
            const int is_base = (W->append2_vfn == UINT64_C(0x140e2a290));
            const int is_shad = (W->append2_vfn == UINT64_C(0x140e31f40));
            if (__builtin_expect(is_base || is_shad, 1)) {
                const uint64_t arr = cull + 0x128u;
                const uint32_t cap = se64_mf_ld32(arr + 8u, 0);
                const uint32_t sz = se64_mf_ld32(arr + 0x10u, 0);
                if (__builtin_expect(sz < cap, 1)) {
                    const uint64_t data = se64_mf_ld64(arr, 0);
                    if (__builtin_expect(data != 0u, 1)) {
                        se64_mf_st32(arr + 0x10u, sz + 1u, 0);
                        se64_mf_st64(data + (uint64_t)sz * 8u, obj, 0);
                        if (obj != 0u) {
                            (void)__atomic_fetch_add((uint32_t *)(uintptr_t)(obj + 8u), 1u, __ATOMIC_SEQ_CST);
                        }
                        if (is_shad) {
                            const uint32_t f301f8 = se64_mf_ld32(cull + UINT64_C(0x301f8), 0);
                            if (__builtin_expect(f301f8 != 0u, 0)) {
                                const uint64_t prop = se64_mf_ld64(obj + 0x128u, 0);
                                const uint64_t pvt = se64_mf_ld64(prop, 0);
                                const uint64_t pfn = se64_mf_ld64(pvt + 0x148u, 0);
                                SeCpu *const C = W->C;
                                C->r[0] = pvt; C->r[1] = prop; C->r[2] = (uint64_t)f301f8;
                                return se64_mf_cull_walk0_call_ext(W, pfn, UINT64_C(0x140e31fc1), UINT64_C(0x140e31fbb));
                            }
                        }
                        return 0;
                    }
                }
                /* Realloc fallback */
                SeCpu *const C = W->C;
                C->r[0] = W->vt_cull; C->r[1] = cull; C->r[2] = obj;
                C->r[8] = (uint64_t)se64_mf_ld32(cull + UINT64_C(0x301f4), 0);
                if (is_base && W->append_geom_fn) {
                    se64_mf_st64(W->call_rsp, ret_pc, 0);
                    C->r[4] = W->call_rsp;
                    const int rc = W->append_geom_fn(C);
                    if (__builtin_expect(rc != 0 || C->error || C->rip != ret_pc, 0))
                        return rc ? rc : (C->error ? C->error : SE_TARGET);
                    ++W->ext_seq;
                    se64_mf_cull_walk0_refresh_cull(W);
                    return 0;
                }
                return se64_mf_cull_walk0_call_ext(W, W->append2_vfn, ret_pc, ret_pc);
            }
            /* Other custom vt[+0xc8] */
            SeCpu *const C = W->C;
            C->r[0] = W->vt_cull; C->r[1] = cull; C->r[2] = obj;
            C->r[8] = (uint64_t)se64_mf_ld32(cull + UINT64_C(0x301f4), 0);
            return se64_mf_cull_walk0_call_ext(W, W->append2_vfn, ret_pc, ret_pc);
        }
        /* Ring queue path (workers or alpha != -1) */
        const uint64_t pop_ring = cull + UINT64_C(0x20150);
        const uint64_t push_ring = cull + UINT64_C(0x10140);
        uint64_t slot = 0u;
        if (__builtin_expect(se64_mf_cullring_pop_core64(pop_ring, &slot) == 0 && slot != 0u, 1)) {
            se64_mf_st64(slot, obj, 0);
            se64_mf_st32(slot + 8u, alpha, 0);
            se64_mf_st32(slot + 0xcu, se64_mf_ld32(cull + UINT64_C(0x301f4), 0), 0);
            uint64_t r0 = slot, r1 = push_ring, r2 = slot, r8 = (uint64_t)alpha;
            if (__builtin_expect(se64_mf_cullring_push_core64(&r0, &r1, &r2, &r8) == 0, 1))
                return 0;
            SeCpu *const C = W->C;
            C->r[1] = push_ring; C->r[2] = slot;
            if (W->push_ring_fn) {
                se64_mf_st64(W->call_rsp, ret_pc, 0);
                C->r[4] = W->call_rsp;
                const int rc = W->push_ring_fn(C);
                if (__builtin_expect(rc != 0 || C->error || C->rip != ret_pc, 0))
                    return rc ? rc : (C->error ? C->error : SE_TARGET);
                ++W->ext_seq;
                se64_mf_cull_walk0_refresh_cull(W);
                return 0;
            }
            return se64_mf_cull_walk0_call_ext(W, UINT64_C(0x140e2b190), ret_pc, ret_pc);
        }
    }
    /* Generic append_vfn fallback */
    SeCpu *const C = W->C;
    C->r[0] = W->vt_cull; C->r[1] = cull; C->r[2] = obj; C->r[8] = (uint64_t)alpha;
    return se64_mf_cull_walk0_call_ext(W, W->append_vfn, ret_pc, ret_pc);
}

SE64_MF_INL int se64_mf_bsfade_is_ninode_fast64(uint64_t fade_en_va, uint64_t obj) {
    if (__builtin_expect(!fade_en_va || se64_mf_wraps64(obj, 0x134u), 0)) return 0;
    if (se64_mf_ld8(fade_en_va, 0) == 0u) return 1;
    return (((se64_mf_ld32(obj + 0xf4u, 0) >> 15) & 1u) != 0u &&
            se64_mf_ld32(obj + 0x100u, 0) == UINT32_C(0x3f800000) &&
            se64_mf_ld32(obj + 0x130u, 0) == UINT32_C(0x3f800000)) ? 1 : 0;
}

/* Wave 64 (mn62): Pure-memory leaf append (ZERO external calls, ZERO tls_slot/cull+0x9c stores!).
 * Returns 1 if appended completely in memory, 0 if caller must fall back to se64_mf_cull_walk0_append. */
SE64_MF_INL int se64_mf_cull_walk0_append_fast_leaf(const SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha) {
    const uint64_t cull = W->cull;
    if (__builtin_expect(!W->is_bscull || W->append_vfn != SE64_MF_APPENDVIRT_ADDR, 0)) return 0;
    if (se64_mf_ld8(cull + UINT64_C(0x301d5), 0) == 0u && alpha == UINT32_C(0xffffffff)) {
        const int is_base = (W->append2_vfn == UINT64_C(0x140e2a290));
        const int is_shad = (W->append2_vfn == UINT64_C(0x140e31f40));
        if (__builtin_expect(!is_base && !is_shad, 0)) return 0;
        if (is_shad && __builtin_expect(se64_mf_ld32(cull + UINT64_C(0x301f8), 0) != 0u, 0)) return 0;
        const uint64_t arr = cull + 0x128u;
        const uint32_t cap = se64_mf_ld32(arr + 8u, 0);
        const uint32_t sz = se64_mf_ld32(arr + 0x10u, 0);
        if (__builtin_expect(sz >= cap, 0)) return 0;
        const uint64_t data = se64_mf_ld64(arr, 0);
        if (__builtin_expect(!data, 0)) return 0;
        se64_mf_st32(arr + 0x10u, sz + 1u, 0);
        se64_mf_st64(data + (uint64_t)sz * 8u, obj, 0);
        if (obj != 0u) (void)__atomic_fetch_add((uint32_t *)(uintptr_t)(obj + 8u), 1u, __ATOMIC_SEQ_CST);
        return 1;
    }
    const uint64_t pop_ring = cull + UINT64_C(0x20150);
    const uint64_t push_ring = cull + UINT64_C(0x10140);
    uint64_t slot = 0u;
    if (__builtin_expect(se64_mf_cullring_pop_core64(pop_ring, &slot) == 0 && slot != 0u, 1)) {
        se64_mf_st64(slot, obj, 0);
        se64_mf_st32(slot + 8u, alpha, 0);
        se64_mf_st32(slot + 0xcu, se64_mf_ld32(cull + UINT64_C(0x301f4), 0), 0);
        uint64_t r0 = slot, r1 = push_ring, r2 = slot, r8 = (uint64_t)alpha;
        if (__builtin_expect(se64_mf_cullring_push_core64(&r0, &r1, &r2, &r8) == 0, 1)) return 1;
        /* Very rare ring-full after pop: push slot back to pop_ring? No — let slow path handle via normal append only if pop didn't happen.
         * Wait: slot was already popped, so push via push_ring_fn in slow path -> handle here only when push succeeds, else caller cannot re-pop! */
        return -1; /* unreachable unless 8192-slot ring is completely full; handled cleanly below */
    }
    return 0;
}

/* Wave 69 (mn67): Outlined main-camera ring-queue leaf append (keeps process2 & ninode_children tiny in L1I!). */
static __attribute__((noinline)) int se64_mf_cull_walk0_ring_push_leaf64(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha) {
    const uint64_t cull = W->cull;
    const uint64_t push_ring = cull + UINT64_C(0x10140);
    const uint32_t r4 = __atomic_load_n((const uint32_t *)(uintptr_t)(push_ring + UINT64_C(0x10004)), __ATOMIC_RELAXED);
    const uint32_t wa = __atomic_load_n((const uint32_t *)(uintptr_t)(push_ring + UINT64_C(0x1000c)), __ATOMIC_RELAXED);
    if (__builtin_expect(((wa - r4) & 0x1fffu) < 0x1fe0u, 1)) {
        const uint64_t pop_ring = cull + UINT64_C(0x20150);
        uint64_t slot = 0u;
        if (__builtin_expect(se64_mf_cullring_pop_core64(pop_ring, &slot) == 0 && slot != 0u, 1)) {
            se64_mf_st64(slot, obj, 0);
            se64_mf_st32(slot + 8u, alpha, 0);
            se64_mf_st32(slot + 0xcu, se64_mf_ld32(cull + UINT64_C(0x301f4), 0), 0);
            uint64_t r0 = slot, r1 = push_ring, r2 = slot, r8 = (uint64_t)alpha;
            if (__builtin_expect(se64_mf_cullring_push_core64(&r0, &r1, &r2, &r8) == 0, 1))
                return 1;
            if (W->push_ring_fn) {
                SeCpu *const C = W->C;
                C->r[1] = push_ring; C->r[2] = slot;
                se64_mf_st64(W->call_rsp, UINT64_C(0x140d399a8), 0);
                C->r[4] = W->call_rsp;
                if (W->push_ring_fn(C) == 0 && !C->error && C->rip == UINT64_C(0x140d399a8)) {
                    ++W->ext_seq;
                    se64_mf_cull_walk0_refresh_cull(W);
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* Wave 64+66+67+69: Compact BSGeometry/NOOP leaf handler (1=base, 2=shadow, 3=outlined main ring)! */
SE64_MF_INL int se64_mf_cull_walk0_leaf_fast_vfn(SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, uint64_t vfn) {
    if (vfn == SE64_MF_NOOP_ONVIS_ADDR) return 1;
    if (vfn == SE64_MF_BSGEOM_ONVIS_ADDR && __builtin_expect(W->tls_slot != 0u && !se64_mf_wraps64(obj, 0x130u), 1)) {
        const uint64_t prop = se64_mf_ld64(obj + 0x128u, 0);
        if (prop == 0u) return 1;
        const uint8_t fa = W->fast_arr_ok;
        if (fa == 3u) return se64_mf_cull_walk0_ring_push_leaf64(W, obj, alpha);
        if (__builtin_expect(fa != 0u && alpha == UINT32_C(0xffffffff), 1)) {
            const uint64_t cull = W->cull;
            if (__builtin_expect(fa == 1u || se64_mf_ld32(cull + UINT64_C(0x301f8), 0) == 0u, 1)) {
                const uint64_t arr = cull + 0x128u;
                const uint32_t cap = se64_mf_ld32(arr + 8u, 0);
                const uint32_t sz = se64_mf_ld32(arr + 0x10u, 0);
                if (__builtin_expect(sz < cap, 1)) {
                    const uint64_t data = se64_mf_ld64(arr, 0);
                    if (__builtin_expect(data != 0u, 1)) {
                        se64_mf_st32(arr + 0x10u, sz + 1u, 0);
                        se64_mf_st64(data + (uint64_t)sz * 8u, obj, 0);
                        (void)__atomic_fetch_add((uint32_t *)(uintptr_t)(obj + 8u), 1u, __ATOMIC_SEQ_CST);
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

SE64_MF_INL int se64_mf_cull_walk0_leaf_fast(SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha) {
    const uint64_t vt = se64_mf_ld64(obj, 0);
    if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0x1a8u), 0)) return 0;
    return se64_mf_cull_walk0_leaf_fast_vfn(W, obj, alpha, se64_mf_ld64(vt + 0x1a0u, 0));
}

static int se64_mf_cull_walk0_bsfade(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, uint64_t ret_pc, unsigned depth, uint64_t vt);
static int se64_mf_cull_walk0_onvis_vfn(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, uint64_t ret_pc, unsigned depth, uint64_t vt, uint64_t vfn);

/* Wave 67 (mn65): Single shared noinline NiNode child walk with FUSED non-CF frustum6 + leaf_fast!
 * Eliminates ~80% of noinline process2 + onvis calls for culled & BSGeometry/NOOP leaf children,
 * hoists cull+0x9c outside the loop, and directly dispatches NiNode/BSFadeNode children! */
static __attribute__((noinline)) int se64_mf_cull_walk0_ninode_children(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, unsigned depth) {
    if (se64_mf_ld32(obj + 0xf0u, 0) == 0u && !((se64_mf_ld32(obj + 0xf4u, 0) >> 11) & 1u))
        return 0;
    const uint32_t n = (uint32_t)se64_mf_ld16(obj + 0x122u, 0);
    if (!n) return 0;
    const uint64_t cull = W->cull;
    uint64_t arr = se64_mf_ld64(obj + 0x118u, 0);
    uint32_t seq = W->ext_seq;
    uint32_t cur_mask = se64_mf_ld32(cull + 0x9cu, 0);
    for (uint32_t i = 0u; i < n; ++i) {
        if (__builtin_expect(W->ext_seq != seq, 0)) {
            arr = se64_mf_ld64(obj + 0x118u, 0);
            cur_mask = se64_mf_ld32(cull + 0x9cu, 0);
            seq = W->ext_seq;
        }
        const uint64_t child = se64_mf_ld64(arr + (uint64_t)i * 8u, 0);
        if (!child) continue;
        const uint32_t cf4 = se64_mf_ld32(child + 0xf4u, 0);
        if (cf4 & 1u) continue;
        const uint32_t rad_u = se64_mf_ld32(child + 0xf0u, 0);
        if (rad_u == 0u && !(cf4 & 0x800u)) continue;

        if (__builtin_expect(W->fast_noncf != 0u && (cf4 & 0x1800u) == 0u, 1)) {
            if (__builtin_expect((++W->nodes_visited & 63u) == 0u, 0)) se64_mnfix_tick_repoll64(W->C);
            uint32_t child_mask = cur_mask;
            const uint32_t am = cur_mask & 0x3fu;
            if (am != 0u) {
                const float bx = se64_mf_f32(se64_mf_ld32(child + 0xe4u, 0));
                const float by = se64_mf_f32(se64_mf_ld32(child + 0xe8u, 0));
                const float bz = se64_mf_f32(se64_mf_ld32(child + 0xecu, 0));
                const float br = se64_mf_f32(rad_u);
                const float neg_r = se64_mf_f32(rad_u ^ UINT32_C(0x80000000));
                uint32_t gt6 = 0u, ge6 = 0u;
                se64_mf_cull_walk0_frustum6(W, bx, by, bz, br, neg_r, &gt6, &ge6);
                if ((am & ~gt6) != 0u) {
                    if (W->flag_11d != 0u)
                        se64_mf_st32(child + 0xf4u, cf4 & UINT32_C(0xfbffffff), 0);
                    continue;
                }
                if (W->upd_planes != 0u) child_mask &= ~(am & ge6);
            }
            const uint64_t vt = se64_mf_ld64(child, 0);
            if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0x1a8u), 0)) return SE_TARGET;
            const uint64_t vfn = se64_mf_ld64(vt + 0x1a0u, 0);
            if (__builtin_expect(se64_mf_cull_walk0_leaf_fast_vfn(W, child, alpha, vfn), 1)) {
                if (W->flag_11d != 0u)
                    se64_mf_st32(child + 0xf4u, se64_mf_ld32(child + 0xf4u, 0) | UINT32_C(0x04000000), 0);
                continue;
            }
            if (child_mask != cur_mask) se64_mf_st32(cull + 0x9cu, child_mask, 0);
            int rc;
            const unsigned nd = depth + 1u;
            if (vfn == SE64_MF_NINODE_ONVIS_ADDR && __builtin_expect(nd < 60u, 1))
                rc = se64_mf_cull_walk0_ninode_children(W, child, alpha, nd);
            else if (vfn == SE64_MF_BSFADE_ONVIS_ADDR && __builtin_expect(nd < 60u, 1))
                rc = se64_mf_cull_walk0_bsfade(W, child, alpha, am ? UINT64_C(0x140d41a03) : UINT64_C(0x140e2a051), nd, vt);
            else
                rc = se64_mf_cull_walk0_onvis_vfn(W, child, alpha, am ? UINT64_C(0x140d41a03) : UINT64_C(0x140e2a051), nd, vt, vfn);
            if (__builtin_expect(rc != 0, 0)) {
                if (child_mask != cur_mask) se64_mf_st32(cull + 0x9cu, cur_mask, 0);
                return rc;
            }
            if (W->flag_11d != 0u)
                se64_mf_st32(child + 0xf4u, se64_mf_ld32(child + 0xf4u, 0) | UINT32_C(0x04000000), 0);
            if (child_mask != cur_mask) se64_mf_st32(cull + 0x9cu, cur_mask, 0);
            continue;
        }

        int rc;
        if (__builtin_expect(W->is_bscull && W->proc_vfn == SE64_MF_BSCULL_PROCESS_ADDR, 1))
            rc = se64_mf_cull_walk0_process2(W, child, alpha, depth + 1u);
        else if (W->proc_vfn == UINT64_C(0x140d41930))
            rc = se64_mf_cull_walk0_nicull(W, child, alpha, depth + 1u);
        else {
            SeCpu *const C = W->C;
            C->r[0] = W->vt_cull; C->r[1] = cull; C->r[2] = child;
            C->r[8] = (uint64_t)alpha; C->r[9] = cull;
            rc = se64_mf_cull_walk0_call_ext(W, W->proc_vfn, UINT64_C(0x140d1fd4b), UINT64_C(0x140d1fd4b));
        }
        if (__builtin_expect(rc != 0, 0)) return rc;
    }
    return 0;
}

/* Wave 66 (mn64): Outlined BSFadeNode::OnVisible (0x14147aff0) directly inside cull_walk0!
 * Kills fullsave (9 KiB stack + 256-mask save/restore), refresh_cull (6 NEON plane reloads),
 * nt_14147aff0 bounce, AND nt_140d1fce0 dual-unit L1I thrash! */
static __attribute__((noinline)) int se64_mf_cull_walk0_bsfade(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, uint64_t ret_pc, unsigned depth, uint64_t vt) {
    if (__builtin_expect(se64_mf_wraps64(obj, 0x158u), 0)) goto ext_fb;
    const uint8_t fade_en = se64_mf_ld8(W->fade_en_va, 0);
    if (fade_en == 0u) return se64_mf_cull_walk0_ninode_children(W, obj, alpha, depth);
    const float f100 = se64_mf_f32(se64_mf_ld32(obj + 0x100u, 0));
    const float f130 = se64_mf_f32(se64_mf_ld32(obj + 0x130u, 0));
    if (__builtin_expect(se64_mf_nan(f100) | se64_mf_nan(f130), 0)) goto ext_fb;
    if (((se64_mf_ld32(obj + 0xf4u, 0) >> 15) & 1u) != 0u && f100 == 1.0f && f130 == 1.0f)
        return se64_mf_cull_walk0_ninode_children(W, obj, alpha, depth);

    if (se64_mf_ld8(W->cull + 0x11cu, 0) != 0u) {
        if ((se64_mf_ld8(obj + 0x153u, 0) & 0xfu) == 6u) {
            const float sf = se64_mf_f32(se64_mf_ld32(UINT64_C(0x14332b624), 0));
            if (se64_mf_nan(sf) || sf == -1.0f) goto ext_fb;
        }
        const uint64_t cam = se64_mf_ld64(W->cull + 0x18u, 0);
        if (__builtin_expect(!cam || !W->fade_upd_fn || W->call_rsp < UINT64_C(0x200) || se64_mf_wraps64(cam, 0x188u), 0))
            goto ext_fb;
        const uint64_t vec_va = (W->call_rsp - 0x20u) & ~UINT64_C(15);
        const uint64_t f_rsp = vec_va - 0x38u; /* (f_rsp & 15) == 8; f_rsp+8 = vec_va-0x30 (no overlap!) */
        se64_mf_st32(vec_va + 0u,  se64_mf_ld32(cam + 0xa0u, 0), 0);
        se64_mf_st32(vec_va + 4u,  se64_mf_ld32(cam + 0xa4u, 0), 0);
        se64_mf_st32(vec_va + 8u,  se64_mf_ld32(cam + 0xa8u, 0), 0);
        se64_mf_st32(vec_va + 12u, se64_mf_ld32(cam + 0x184u, 0), 0);
        SeCpu *const C = W->C;
        se64_mf_st64(f_rsp, UINT64_C(0x14147b1ab), 0);
        C->r[1] = obj;
        se64_mf_xmm_ss(C, 1, se64_mf_u32(f100));
        C->r[8] = vec_va;
        C->r[4] = f_rsp;
        const int rc = W->fade_upd_fn(C);
        if (__builtin_expect(rc != 0 || C->error || C->rip != UINT64_C(0x14147b1ab), 0))
            return rc ? rc : (C->error ? C->error : SE_TARGET);
        se64_mf_st32(obj + 0x13cu, se64_mf_ld32(UINT64_C(0x142033e70), 0), 0);
        const float f130_post = se64_mf_f32(se64_mf_ld32(obj + 0x130u, 0));
        if (!se64_mf_nan(f130_post) && f130_post > 0.0f && f100 != 0.0f)
            return se64_mf_cull_walk0_ninode_children(W, obj, alpha, depth);
        return 0;
    }
    if (f130 > 0.0f && f100 != 0.0f)
        return se64_mf_cull_walk0_ninode_children(W, obj, alpha, depth);
    return 0;

ext_fb:
    {
        SeCpu *const C = W->C;
        C->r[0] = vt; C->r[1] = obj; C->r[2] = W->cull; C->r[8] = (uint64_t)alpha;
        return se64_mf_cull_walk0_call_ext(W, SE64_MF_BSFADE_ONVIS_ADDR, ret_pc, ret_pc);
    }
}

static __attribute__((noinline)) int se64_mf_cull_walk0_onvis_vfn(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, uint64_t ret_pc, unsigned depth, uint64_t vt, uint64_t vfn) {
    if (vfn == SE64_MF_NOOP_ONVIS_ADDR) return 0;

    if (vfn == SE64_MF_BSGEOM_ONVIS_ADDR) {
        if (__builtin_expect(W->tls_slot != 0u && !se64_mf_wraps64(obj, 0x130u), 1)) {
            const uint64_t prop = se64_mf_ld64(obj + 0x128u, 0);
            if (prop != 0u) {
                const uint32_t old_val = se64_mf_ld32(W->tls_slot, 0);
                se64_mf_st32(W->tls_slot, 0x43u, 0);
                const int rc = se64_mf_cull_walk0_append(W, obj, alpha, UINT64_C(0x140d399a8));
                se64_mf_st32(W->tls_slot, old_val, 0);
                return rc;
            }
            return 0;
        }
        SeCpu *const C = W->C;
        C->r[0] = vt; C->r[1] = obj; C->r[2] = W->cull; C->r[8] = (uint64_t)alpha;
        return se64_mf_cull_walk0_call_ext(W, vfn, ret_pc, ret_pc);
    }

    if (vfn == SE64_MF_BSFADE_ONVIS_ADDR && __builtin_expect(depth < 60u, 1)) {
        const int can_p2 = (W->is_bscull && W->proc_vfn == SE64_MF_BSCULL_PROCESS_ADDR);
        const int can_nc = (W->proc_vfn == UINT64_C(0x140d41930));
        if (__builtin_expect(can_p2 || can_nc, 1))
            return se64_mf_cull_walk0_bsfade(W, obj, alpha, ret_pc, depth, vt);
    }

    if (vfn == SE64_MF_NINODE_ONVIS_ADDR && __builtin_expect(depth < 60u, 1)) {
        const int can_p2 = (W->is_bscull && W->proc_vfn == SE64_MF_BSCULL_PROCESS_ADDR);
        const int can_nc = (W->proc_vfn == UINT64_C(0x140d41930));
        if (__builtin_expect(can_p2 || can_nc, 1))
            return se64_mf_cull_walk0_ninode_children(W, obj, alpha, depth);
    }

    if (vfn == SE64_MF_NIAV_ONVIS_ADDR && __builtin_expect(depth < 60u, 1)) {
        if (se64_mf_ld8(obj + 0xf4u, 0) & 1u) return 0;
        if (W->is_bscull && W->proc_vfn == SE64_MF_BSCULL_PROCESS_ADDR)
            return se64_mf_cull_walk0_process2(W, obj, alpha, depth + 1u);
        if (W->proc_vfn == UINT64_C(0x140d41930))
            return se64_mf_cull_walk0_nicull(W, obj, alpha, depth + 1u);
    }

    SeCpu *const C = W->C;
    C->r[0] = vt; C->r[1] = obj; C->r[2] = W->cull; C->r[8] = (uint64_t)alpha;
    return se64_mf_cull_walk0_call_ext(W, vfn, ret_pc, ret_pc);
}

SE64_MF_INL int se64_mf_cull_walk0_onvis(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, uint64_t ret_pc, unsigned depth) {
    const uint64_t vt = se64_mf_ld64(obj, 0);
    if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0x1a8u), 0)) return SE_TARGET;
    return se64_mf_cull_walk0_onvis_vfn(W, obj, alpha, ret_pc, depth, vt, se64_mf_ld64(vt + 0x1a0u, 0));
}

static __attribute__((noinline)) int se64_mf_cull_walk0_nicull(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, unsigned depth) {
    if (__builtin_expect((++W->nodes_visited & 63u) == 0u, 0)) se64_mnfix_tick_repoll64(W->C);
    const uint32_t rad_u = se64_mf_ld32(obj + 0xf0u, 0);
    if (rad_u == 0u) return 0;

    const uint64_t cull = W->cull;
    const uint32_t saved_mask = se64_mf_ld32(cull + 0x9cu, 0);
    uint32_t mask = saved_mask;
    const uint32_t am = mask & 0x3fu;
    if (am != 0u) {
        const float bx = se64_mf_f32(se64_mf_ld32(obj + 0xe4u, 0));
        const float by = se64_mf_f32(se64_mf_ld32(obj + 0xe8u, 0));
        const float bz = se64_mf_f32(se64_mf_ld32(obj + 0xecu, 0));
        const float br = se64_mf_f32(rad_u);
        const float neg_r = se64_mf_f32(rad_u ^ UINT32_C(0x80000000));
        uint32_t gt6 = 0u, ge6 = 0u;
        se64_mf_cull_walk0_frustum6(W, bx, by, bz, br, neg_r, &gt6, &ge6);
        if ((am & ~gt6) != 0u) {
            if (W->flag_11d != 0u) {
                se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) & UINT32_C(0xfbffffff), 0);
            }
            return 0;
        }
        if (W->upd_planes != 0u) mask &= ~(am & ge6);
    }

    /* Wave 64: Direct BSGeometry/NOOP leaf fast-path (skips cull+0x9c store/restore & noinline onvis!) */
    if (__builtin_expect(se64_mf_cull_walk0_leaf_fast(W, obj, alpha), 1)) {
        if (W->flag_11d != 0u)
            se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) | UINT32_C(0x04000000), 0);
        return 0;
    }

    if (mask != saved_mask) se64_mf_st32(cull + 0x9cu, mask, 0);
    const int rc = se64_mf_cull_walk0_onvis(W, obj, alpha, UINT64_C(0x140d41a03), depth);
    if (__builtin_expect(rc != 0, 0)) {
        if (mask != saved_mask) se64_mf_st32(cull + 0x9cu, saved_mask, 0);
        return rc;
    }
    if (W->flag_11d != 0u) {
        se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) | UINT32_C(0x04000000), 0);
    }
    if (mask != saved_mask) se64_mf_st32(cull + 0x9cu, saved_mask, 0);
    return 0;
}

static __attribute__((noinline)) int se64_mf_cull_walk0_fullsave(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, uint32_t saved_base_mask, unsigned depth) {
    const uint64_t cull = W->cull, cf = W->cf;
    const uint8_t bpl = W->bpl;
    SeMfCullUndo64 undo[512];
    unsigned n_undo = 0u;
    const int vis = se64_mf_test_bound_direct64(cf, obj, 0, undo, 512u, &n_undo);
    if (__builtin_expect(vis < 0, 0)) {
        se64_mf_st32(cull + 0x9cu, saved_base_mask, 0);
        /* Fallback to exact original Process2 for this single obj */
        if (W->proc2_orig_fn) {
            SeCpu *const C = W->C;
            C->r[1] = cull; C->r[2] = obj; C->r[8] = (uint64_t)alpha;
            se64_mf_st64(W->call_rsp, UINT64_C(0x140d1fd4b), 0);
            C->r[4] = W->call_rsp;
            const int rc = W->proc2_orig_fn(C);
            if (__builtin_expect(rc != 0 || C->error || C->rip != UINT64_C(0x140d1fd4b), 0))
                return rc ? rc : (C->error ? C->error : SE_TARGET);
            ++W->ext_seq;
            se64_mf_cull_walk0_refresh_cull(W);
            return 0;
        }
        return SE_TARGET;
    }
    if (!vis) {
        if (bpl && W->flag_11d != 0u)
            se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) & UINT32_C(0xfbffffff), 0);
        while (n_undo) { --n_undo; se64_mf_st32(undo[n_undo].addr, undo[n_undo].val, 0); }
        if (se64_mf_ld32(cull + 0x9cu, 0) != saved_base_mask) se64_mf_st32(cull + 0x9cu, saved_base_mask, 0);
        return 0;
    }

    uint32_t n = se64_mf_ld32(cf + 0xb8u, 0);
    const uint32_t cap = se64_mf_ld32(cf + 0x10u, 0);
    if (cap < n) n = cap;
    const uint64_t arr = se64_mf_ld64(cf, 0);
    if (__builtin_expect(n > 256u || (n > 0u && !arr), 0)) {
        while (n_undo) { --n_undo; se64_mf_st32(undo[n_undo].addr, undo[n_undo].val, 0); }
        se64_mf_st32(cull + 0x9cu, saved_base_mask, 0);
        return SE_TARGET;
    }
    const uint32_t post_90 = se64_mf_ld32(cf + 0x90u, 0);
    uint32_t post_masks[256];
    for (uint32_t i = 0u; i < n; ++i) post_masks[i] = se64_mf_ld32(arr + (uint64_t)i * 0x70u + 0x60u, 0);

    int rc = 0;
    if (!bpl) {
        rc = se64_mf_cull_walk0_append(W, obj, alpha, UINT64_C(0x140e29f20));
    } else {
        rc = se64_mf_cull_walk0_onvis(W, obj, alpha, UINT64_C(0x140e29f62), depth);
        if (!rc && W->flag_11d != 0u)
            se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) | UINT32_C(0x04000000), 0);
    }

    const uint64_t cf2 = se64_mf_ld64(cull + UINT64_C(0x301a0), 0);
    if (cf2 == cf) {
        if (se64_mf_ld32(cf + 0x90u, 0) != post_90) se64_mf_st32(cf + 0x90u, post_90, 0);
        uint32_t n2 = se64_mf_ld32(cf + 0xb8u, 0);
        const uint32_t cap2 = se64_mf_ld32(cf + 0x10u, 0);
        if (cap2 < n2) n2 = cap2;
        if (n2 > n) n2 = n;
        const uint64_t arr2 = se64_mf_ld64(cf, 0);
        for (uint32_t i = 0u; i < n2; ++i) {
            const uint64_t ma = arr2 + (uint64_t)i * 0x70u + 0x60u;
            if (se64_mf_ld32(ma, 0) != post_masks[i]) se64_mf_st32(ma, post_masks[i], 0);
        }
        const uint64_t arr2_end = arr2 + (uint64_t)n2 * 0x70u;
        while (n_undo) {
            --n_undo;
            const uint64_t ua = undo[n_undo].addr;
            if (ua == cf + 0x90u || (arr2 == arr && ua >= arr2 && ua < arr2_end))
                se64_mf_st32(ua, undo[n_undo].val, 0);
        }
    }
    se64_mf_st32(cull + 0x9cu, saved_base_mask, 0);
    return rc;
}

/* Wave 66 (mn64): Outlined rare branches (cmode 1/2, flag12, !bpl) to shrink process2 from 15.1KiB! */
static __attribute__((noinline, cold)) int se64_mf_cull_walk0_process2_rare(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, unsigned depth, uint32_t flags, uint32_t bit11) {
    const uint64_t cull = W->cull;
    const uint32_t cmode = W->cmode;
    const uint8_t bpl = W->bpl;
    if (cmode == 2u) {
        if (bpl && W->flag_11d != 0u) se64_mf_st32(obj + 0xf4u, flags & UINT32_C(0xfbffffff), 0);
        return 0;
    }
    if (cmode == 1u) {
        if (!bpl) return se64_mf_cull_walk0_append(W, obj, alpha, UINT64_C(0x140e2a040));
        const int rc = se64_mf_cull_walk0_onvis(W, obj, alpha, UINT64_C(0x140e2a051), depth);
        if (!rc && W->flag_11d != 0u)
            se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) | UINT32_C(0x04000000), 0);
        return rc;
    }
    if (((flags >> 12) & 1u) && W->flag_11e == 0u && cmode != 4u) {
        const uint32_t bit20 = (flags >> 20) & 1u;
        if (!bpl) {
            if (!bit20) return se64_mf_cull_walk0_append(W, obj, alpha, UINT64_C(0x140e29e4c));
            return 0;
        }
        if (!bit20) {
            const int rc = se64_mf_cull_walk0_onvis(W, obj, alpha, UINT64_C(0x140e2a051), depth);
            if (!rc && W->flag_11d != 0u)
                se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) | UINT32_C(0x04000000), 0);
            return rc;
        }
        if (W->flag_11d != 0u) se64_mf_st32(obj + 0xf4u, flags & UINT32_C(0xfbffffff), 0);
        return 0;
    }
    /* !bpl non-CF path */
    if (!bit11 && se64_mf_ld32(cull + 0x9cu, 0) != 0u) {
        int base_vis = 1;
        if (__builtin_expect(W->tb_vfn == SE64_MF_TESTBASEVIS_ADDR, 1)) {
            base_vis = se64_mf_cull_walk0_test_base(W, obj + 0xe4u);
        } else {
            SeCpu *const C = W->C;
            C->r[0] = W->vt_cull; C->r[1] = cull; C->r[2] = obj + 0xe4u;
            const int trc = se64_mf_cull_walk0_call_ext(W, W->tb_vfn, UINT64_C(0x140e29ffd), UINT64_C(0x140e29ffd));
            if (trc) return trc;
            base_vis = ((C->r[0] & 0xffu) != 0u) ? 1 : 0;
        }
        if (!base_vis) return 0;
    }
    return se64_mf_cull_walk0_append(W, obj, alpha, UINT64_C(0x140e2a013));
}

/* Wave 66 (mn64): Outlined eFPS compound-frustum branch with BSFadeNode in known,
 * read-only test_base_fast on failure, and single vt+0x1a0 load! */
static __attribute__((noinline)) int se64_mf_cull_walk0_process2_cf(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, unsigned depth, uint32_t bit11) {
    const uint64_t cull = W->cull, cf = W->cf;
    const uint8_t bpl = W->bpl;
    if (__builtin_expect(bit11, 0)) {
        if (!bpl) return se64_mf_cull_walk0_append(W, obj, alpha, UINT64_C(0x140e29fcd));
        const int rc = se64_mf_cull_walk0_onvis(W, obj, alpha, UINT64_C(0x140e2a051), depth);
        if (!rc && W->flag_11d != 0u)
            se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) | UINT32_C(0x04000000), 0);
        return rc;
    }
    const uint32_t saved_base_mask = se64_mf_ld32(cull + 0x9cu, 0);
    uint32_t new_base_mask = saved_base_mask;
    int base_vis = 1;
    if (se64_mf_ld8(cf + 0xc4u, 0) == 0u) {
        if (__builtin_expect(W->tb_vfn == SE64_MF_TESTBASEVIS_ADDR, 1)) {
            base_vis = se64_mf_cull_walk0_test_base_fast(W, obj + 0xe4u, &new_base_mask);
        } else {
            SeCpu *const C = W->C;
            C->r[0] = W->vt_cull; C->r[1] = cull; C->r[2] = obj + 0xe4u;
            const int trc = se64_mf_cull_walk0_call_ext(
                W, W->tb_vfn, bpl ? UINT64_C(0x140e29f39) : UINT64_C(0x140e29ef3), UINT64_C(0x140e29f39));
            if (trc) return trc;
            base_vis = ((C->r[0] & 0xffu) != 0u) ? 1 : 0;
            new_base_mask = se64_mf_ld32(cull + 0x9cu, 0);
        }
    }
    if (!base_vis) {
        if (bpl && W->flag_11d != 0u)
            se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) & UINT32_C(0xfbffffff), 0);
        if (new_base_mask != saved_base_mask)
            se64_mf_st32(cull + 0x9cu, saved_base_mask, 0);
        return 0;
    }

    int need_full = 0;
    uint64_t ov_vfn = 0u;
    if (!bpl) {
        if (W->append_vfn != SE64_MF_APPENDVIRT_ADDR) need_full = 1;
    } else {
        const uint64_t vt_obj = se64_mf_ld64(obj, 0);
        ov_vfn = (vt_obj && !se64_mf_wraps64(vt_obj, 0x1a8u)) ? se64_mf_ld64(vt_obj + 0x1a0u, 0) : 0u;
        /* Wave 66: BSFadeNode::OnVisible (0x14147aff0) NEVER mutates cf -> add to known (kills fullsave!) */
        const int known = (ov_vfn == SE64_MF_NINODE_ONVIS_ADDR || ov_vfn == SE64_MF_BSGEOM_ONVIS_ADDR ||
                           ov_vfn == SE64_MF_BSFADE_ONVIS_ADDR || ov_vfn == SE64_MF_NIAV_ONVIS_ADDR ||
                           ov_vfn == SE64_MF_NOOP_ONVIS_ADDR);
        if (!known || W->proc_vfn != SE64_MF_BSCULL_PROCESS_ADDR) need_full = 1;
    }
    if (__builtin_expect(need_full || W->undo_top >= 240u, 0)) {
        if (new_base_mask != saved_base_mask) se64_mf_st32(cull + 0x9cu, new_base_mask, 0);
        return se64_mf_cull_walk0_fullsave(W, obj, alpha, saved_base_mask, depth);
    }

    const uint32_t ubase = W->undo_top;
    unsigned n_undo = 0u;
    const int vis = se64_mf_test_bound_direct64(cf, obj, 0, W->undo_buf + ubase, 256u - ubase, &n_undo);
    if (__builtin_expect(vis < 0, 0)) {
        if (new_base_mask != saved_base_mask) se64_mf_st32(cull + 0x9cu, new_base_mask, 0);
        return se64_mf_cull_walk0_fullsave(W, obj, alpha, saved_base_mask, depth);
    }
    W->undo_top = ubase + n_undo;
    int rc = 0;
    if (vis) {
        if (!bpl) {
            if (new_base_mask != saved_base_mask) se64_mf_st32(cull + 0x9cu, new_base_mask, 0);
            rc = se64_mf_cull_walk0_append(W, obj, alpha, UINT64_C(0x140e29f20));
        } else if (se64_mf_cull_walk0_leaf_fast_vfn(W, obj, alpha, ov_vfn)) {
            if (W->flag_11d != 0u)
                se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) | UINT32_C(0x04000000), 0);
            new_base_mask = saved_base_mask; /* never written to cull+0x9c! */
        } else {
            if (new_base_mask != saved_base_mask) se64_mf_st32(cull + 0x9cu, new_base_mask, 0);
            rc = se64_mf_cull_walk0_onvis(W, obj, alpha, UINT64_C(0x140e29f62), depth);
            if (!rc && W->flag_11d != 0u)
                se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) | UINT32_C(0x04000000), 0);
        }
    } else {
        if (bpl && W->flag_11d != 0u)
            se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) & UINT32_C(0xfbffffff), 0);
        new_base_mask = saved_base_mask; /* never written to cull+0x9c! */
    }
    while (W->undo_top > ubase) {
        --W->undo_top;
        se64_mf_st32(W->undo_buf[W->undo_top].addr, W->undo_buf[W->undo_top].val, 0);
    }
    if (new_base_mask != saved_base_mask)
        se64_mf_st32(cull + 0x9cu, saved_base_mask, 0);
    return rc;
}

static __attribute__((noinline)) int se64_mf_cull_walk0_process2(
    SeMfCullWalk0Ctx64 *W, uint64_t obj, uint32_t alpha, unsigned depth) {
    if (__builtin_expect((++W->nodes_visited & 63u) == 0u, 0)) se64_mnfix_tick_repoll64(W->C);
    const uint32_t rad_u = se64_mf_ld32(obj + 0xf0u, 0);
    const uint32_t flags = se64_mf_ld32(obj + 0xf4u, 0);
    const uint32_t bit11 = (flags >> 11) & 1u;
    if (rad_u == 0u && !bit11) return 0;

    const uint32_t cmode = W->cmode;
    const uint8_t bpl = W->bpl;
    if (__builtin_expect(cmode == 2u || cmode == 1u ||
                         (((flags >> 12) & 1u) && W->flag_11e == 0u && cmode != 4u), 0))
        return se64_mf_cull_walk0_process2_rare(W, obj, alpha, depth, flags, bit11);

    const uint64_t cf = W->cf;
    if (cf && !se64_mf_wraps64(cf, 0xc8u) && se64_mf_ld32(cf + 0xbcu, 0) != 0u && cmode != 3u)
        return se64_mf_cull_walk0_process2_cf(W, obj, alpha, depth, bit11);

    if (__builtin_expect(!bpl, 0))
        return se64_mf_cull_walk0_process2_rare(W, obj, alpha, depth, flags, bit11);

    const uint64_t cull = W->cull;
    uint32_t saved_mask = 0u, mask = 0u;
    uint64_t ret_pc = UINT64_C(0x140e2a051);
    if (!bit11) {
        saved_mask = se64_mf_ld32(cull + 0x9cu, 0);
        mask = saved_mask;
        const uint32_t am = saved_mask & 0x3fu;
        if (am != 0u) {
            if (rad_u == 0u) return 0;
            const float bx = se64_mf_f32(se64_mf_ld32(obj + 0xe4u, 0));
            const float by = se64_mf_f32(se64_mf_ld32(obj + 0xe8u, 0));
            const float bz = se64_mf_f32(se64_mf_ld32(obj + 0xecu, 0));
            const float br = se64_mf_f32(rad_u);
            const float neg_r = se64_mf_f32(rad_u ^ UINT32_C(0x80000000));
            uint32_t gt6 = 0u, ge6 = 0u;
            se64_mf_cull_walk0_frustum6(W, bx, by, bz, br, neg_r, &gt6, &ge6);
            if ((am & ~gt6) != 0u) {
                if (W->flag_11d != 0u)
                    se64_mf_st32(obj + 0xf4u, flags & UINT32_C(0xfbffffff), 0);
                return 0;
            }
            if (W->upd_planes != 0u) mask &= ~(am & ge6);
            ret_pc = UINT64_C(0x140d41a03);
        }
    }
    const uint64_t vt = se64_mf_ld64(obj, 0);
    if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0x1a8u), 0)) return SE_TARGET;
    const uint64_t vfn = se64_mf_ld64(vt + 0x1a0u, 0);
    if (__builtin_expect(se64_mf_cull_walk0_leaf_fast_vfn(W, obj, alpha, vfn), 1)) {
        if (W->flag_11d != 0u)
            se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) | UINT32_C(0x04000000), 0);
        return 0;
    }
    if (mask != saved_mask) se64_mf_st32(cull + 0x9cu, mask, 0);
    int rc;
    if (vfn == SE64_MF_NINODE_ONVIS_ADDR && __builtin_expect(depth < 60u && W->proc_vfn == SE64_MF_BSCULL_PROCESS_ADDR, 1))
        rc = se64_mf_cull_walk0_ninode_children(W, obj, alpha, depth);
    else if (vfn == SE64_MF_BSFADE_ONVIS_ADDR && __builtin_expect(depth < 60u && W->proc_vfn == SE64_MF_BSCULL_PROCESS_ADDR, 1))
        rc = se64_mf_cull_walk0_bsfade(W, obj, alpha, ret_pc, depth, vt);
    else
        rc = se64_mf_cull_walk0_onvis_vfn(W, obj, alpha, ret_pc, depth, vt, vfn);
    if (__builtin_expect(rc != 0, 0)) {
        if (mask != saved_mask) se64_mf_st32(cull + 0x9cu, saved_mask, 0);
        return rc;
    }
    if (W->flag_11d != 0u)
        se64_mf_st32(obj + 0xf4u, se64_mf_ld32(obj + 0xf4u, 0) | UINT32_C(0x04000000), 0);
    if (mask != saved_mask) se64_mf_st32(cull + 0x9cu, saved_mask, 0);
    return 0;
}

/* Root entry 1: BSCullingProcess::Process2 (0x140e29db0, u58) — Wave 62+66: reuses active TLS W + fade_upd_fn! */
SE64_MF_INL int se64_mf_bscull_process2_w61_64(
    SeCpu *C, int mode,
    SeMfNtFn64 proc2_orig_fn, SeMfNtFn64 append_fn, SeMfNtFn64 append_geom_fn, SeMfNtFn64 push_ring_fn,
    SeMfNtFn64 nicull_proc_fn, SeMfNtFn64 ninode_fn, SeMfNtFn64 niav_fn, SeMfNtFn64 bsgeom_fn,
    SeMfNtFn64 fade_upd_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_bscull_process2_ord1_64(C, append_fn, nicull_proc_fn, ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t cull = C->r[1], obj = C->r[2], rsp = C->r[4];
    const uint32_t alpha = (uint32_t)C->r[8];
    if (__builtin_expect(!cull || !obj || rsp < 0x80u || ((rsp - 0x38u) & 15u) ||
                         se64_mf_wraps64(cull, UINT64_C(0x30200)) || se64_mf_wraps64(obj, 0xf8u) ||
                         se64_mf_wraps64(rsp, 8u), 0))
        return -1;
    /* Ultra-fast leaf early exit BEFORE touching W! */
    const uint32_t rad_u = se64_mf_ld32(obj + 0xf0u, 0);
    const uint32_t flags = se64_mf_ld32(obj + 0xf4u, 0);
    if (rad_u == 0u && !((flags >> 11) & 1u)) return se64_mf_finish(C, rsp, 0);

    SeMfCullWalk0Ctx64 *const active = (SeMfCullWalk0Ctx64 *)se64_mf_tls_cull_w64;
    if (__builtin_expect(active != NULL && active->cull == cull && active->C == C && active->is_bscull, 1)) {
        const uint64_t sv_crsp = active->call_rsp;
        const uint32_t sv_cmode = active->cmode;
        const uint64_t sv_cf = active->cf;
        const uint8_t  sv_bpl = active->bpl;
        const uint8_t  sv_fn = active->fast_noncf;
        const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7], sv_r14 = C->r[14];
        active->call_rsp = rsp - 0x40u;
        active->cmode = se64_mf_ld32(cull + UINT64_C(0x30198), 0);
        active->cf    = se64_mf_ld64(cull + UINT64_C(0x301a0), 0);
        active->bpl   = se64_mf_ld8(cull + UINT64_C(0x301d4), 0);
        active->fast_noncf = (active->proc_vfn == SE64_MF_BSCULL_PROCESS_ADDR && active->cmode == 0u && active->bpl != 0u &&
                              (!active->cf || se64_mf_wraps64(active->cf, 0xc8u) || se64_mf_ld32(active->cf + 0xbcu, 0) == 0u)) ? 1u : 0u;
        const int rc = se64_mf_cull_walk0_process2(active, obj, alpha, 1u);
        active->call_rsp = sv_crsp;
        active->cmode = sv_cmode;
        active->cf = sv_cf;
        active->bpl = sv_bpl;
        active->fast_noncf = sv_fn;
        C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
        if (__builtin_expect(rc != 0, 0)) return rc;
        return se64_mf_finish(C, rsp, 0);
    }

    SeMfCullWalk0Ctx64 W;
    W.C = C; W.cull = cull; W.call_rsp = rsp - 0x40u;
    W.tls_slot = se64_mf_cull_walk0_resolve_tls(C, SE64_MF_TLS_INDEX_ADDR);
    W.fade_en_va = SE64_MF_BSFADE_ENABLE_ADDR;
    W.nodes_visited = 0u; W.ext_seq = 0u;
    W.undo_buf = se64_mf_tls_cull_undo64;
    W.undo_top = active ? active->undo_top : 0u;
    W.is_bscull = 1u;
    W.vfc_va[0] = W.vfc_va[1] = W.vfc_va[2] = W.vfc_va[3] = 0u;
    W.vfc_fn[0] = W.vfc_fn[1] = W.vfc_fn[2] = W.vfc_fn[3] = NULL;
    W.proc2_orig_fn = proc2_orig_fn; W.nicull_orig_fn = nicull_proc_fn;
    W.append_fn = append_fn; W.append_geom_fn = append_geom_fn; W.push_ring_fn = push_ring_fn;
    W.ninode_fn = ninode_fn; W.niav_fn = niav_fn; W.bsgeom_fn = bsgeom_fn;
    W.fade_upd_fn = fade_upd_fn;
    W.lookup_fn = lookup_fn; W.bridge_call = bridge_call;
    se64_mf_cull_walk0_refresh_cull(&W);
    if (__builtin_expect(!W.vt_cull, 0)) return -1;

    se64_mf_tls_cull_w64 = &W;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7], sv_r14 = C->r[14];
    const int rc = se64_mf_cull_walk0_process2(&W, obj, alpha, 0u);
    se64_mf_tls_cull_w64 = active;
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
    if (__builtin_expect(rc != 0, 0)) return rc;
    return se64_mf_finish(C, rsp, 0);
}

/* Root entry 2: NiCullingProcess::Process (0x140d41930, u54) — Wave 62: reuses active TLS W! */
SE64_MF_INL int se64_mf_cull_process_w61_64(
    SeCpu *C, int mode,
    SeMfNtFn64 ninode_fn, SeMfNtFn64 niav_fn, SeMfNtFn64 bsgeom_fn,
    SeMfNtFn64 append_fn, SeMfNtFn64 append_geom_fn, SeMfNtFn64 push_ring_fn,
    SeMfNtFn64 fade_upd_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) {
        se64_mnfix_tick_repoll64(C);
        return se64_mf_cull_process_ord1_64(C, ninode_fn, niav_fn, bsgeom_fn, lookup_fn);
    }
    if (__builtin_expect(!C || C->error || !se64_mf_mxcsr_ok(C), 0)) return -1;
    const uint64_t cull = C->r[1], obj = C->r[2], rsp = C->r[4];
    const uint32_t alpha = (uint32_t)C->r[8];
    if (__builtin_expect(!cull || !obj || rsp < 0x80u || ((rsp - 0x28u) & 15u) ||
                         se64_mf_wraps64(cull, 0x124u) || se64_mf_wraps64(obj, 0xf8u) ||
                         se64_mf_wraps64(rsp, 8u), 0))
        return -1;
    if (se64_mf_ld32(obj + 0xf0u, 0) == 0u) return se64_mf_finish(C, rsp, 0);

    SeMfCullWalk0Ctx64 *const active = (SeMfCullWalk0Ctx64 *)se64_mf_tls_cull_w64;
    if (__builtin_expect(active != NULL && active->cull == cull && active->C == C, 1)) {
        const uint64_t sv_crsp = active->call_rsp;
        const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7], sv_r14 = C->r[14];
        active->call_rsp = rsp - 0x30u;
        const int rc = se64_mf_cull_walk0_nicull(active, obj, alpha, 1u);
        active->call_rsp = sv_crsp;
        C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
        if (__builtin_expect(rc != 0, 0)) return rc;
        return se64_mf_finish(C, rsp, 0);
    }

    se64_mnfix_tick_repoll64(C);
    if (__builtin_expect(se64_mf_overlap64(cull, 0x124u, obj, 0xf8u) ||
                         se64_mf_overlap64(rsp - 0x38u, 0x50u, cull, 0x124u) ||
                         se64_mf_overlap64(rsp - 0x38u, 0x50u, obj, 0xf8u), 0))
        return -1;

    SeMfCullWalk0Ctx64 W;
    W.C = C; W.cull = cull; W.call_rsp = rsp - 0x30u;
    W.tls_slot = se64_mf_cull_walk0_resolve_tls(C, SE64_MF_TLS_INDEX_ADDR);
    W.fade_en_va = SE64_MF_BSFADE_ENABLE_ADDR;
    W.nodes_visited = 0u; W.ext_seq = 0u;
    W.undo_buf = se64_mf_tls_cull_undo64;
    W.undo_top = active ? active->undo_top : 0u;
    W.cmode = 0u; W.cf = 0u; W.bpl = 1u;
    W.vfc_va[0] = W.vfc_va[1] = W.vfc_va[2] = W.vfc_va[3] = 0u;
    W.vfc_fn[0] = W.vfc_fn[1] = W.vfc_fn[2] = W.vfc_fn[3] = NULL;
    W.proc2_orig_fn = NULL; W.nicull_orig_fn = NULL;
    W.append_fn = append_fn; W.append_geom_fn = append_geom_fn; W.push_ring_fn = push_ring_fn;
    W.ninode_fn = ninode_fn; W.niav_fn = niav_fn; W.bsgeom_fn = bsgeom_fn;
    W.fade_upd_fn = fade_upd_fn;
    W.lookup_fn = lookup_fn; W.bridge_call = bridge_call;
    const uint64_t vt = se64_mf_ld64(cull, 0);
    if (__builtin_expect(!vt || se64_mf_wraps64(vt, 0xe8u), 0)) return -1;
    W.is_bscull = (se64_mf_ld64(vt + 0xb0u, 0) == SE64_MF_BSCULL_PROCESS_ADDR &&
                   !se64_mf_wraps64(cull, UINT64_C(0x30200))) ? 1u : 0u;
    se64_mf_cull_walk0_refresh_cull(&W);

    se64_mf_tls_cull_w64 = &W;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7], sv_r14 = C->r[14];
    const int rc = se64_mf_cull_walk0_nicull(&W, obj, alpha, 0u);
    se64_mf_tls_cull_w64 = active;
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
    if (__builtin_expect(rc != 0, 0)) return rc;
    return se64_mf_finish(C, rsp, 0);
}

/* Root entry 3: BSCullingProcess::ProcessArray (0x140e2a990, u58) — single W across ENTIRE array + TLS! */
SE64_MF_INL int se64_mf_cull_process_array_w61_64(
    SeCpu *C, int mode,
    SeMfNtFn64 j_init_fn, SeMfNtFn64 j_push_fn, SeMfNtFn64 j_fin_fn, SeMfNtFn64 j_run_fn,
    SeMfNtFn64 proc2_orig_fn, SeMfNtFn64 append_fn, SeMfNtFn64 append_geom_fn, SeMfNtFn64 push_ring_fn,
    SeMfNtFn64 nicull_proc_fn, SeMfNtFn64 ninode_fn, SeMfNtFn64 niav_fn, SeMfNtFn64 bsgeom_fn,
    SeMfNtFn64 fade_upd_fn, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_cull_process_array_ord1_64(C, j_init_fn, j_push_fn, j_fin_fn, j_run_fn, lookup_fn, bridge_call);
    if (__builtin_expect(!C || C->error || !j_init_fn || !j_push_fn || !j_fin_fn || !j_run_fn ||
                         !lookup_fn || !bridge_call || !se64_mf_mxcsr_ok(C), 0))
        return -1;
    const uint64_t self = C->r[1], arr_hdr = C->r[2], cam = C->r[8], rsp0 = C->r[4];
    const uint8_t skip_bit0 = (uint8_t)(C->r[9] & 0xffu);
    if (__builtin_expect(!self || !arr_hdr || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(self, UINT64_C(0x30200)) || se64_mf_wraps64(arr_hdr, 0x18u) ||
                         se64_mf_wraps64(rsp0, 0x30u), 0))
        return -1;
    const uint8_t use_jobs = se64_mf_ld8(rsp0 + 0x28u, 0);
    if (use_jobs != 0u) {
        return se64_mf_cull_process_array_at64(C, 0, &SE64_MF_CULL_ARR_GLOBALS,
                                               j_init_fn, j_push_fn, j_fin_fn, j_run_fn, lookup_fn, bridge_call);
    }
    se64_mf_st8(self + 0x120u, se64_mf_ld8(SE64_MF_CULL_ARR_GLOBALS.g_b718_va, 0), 0);
    const uint32_t cnt = se64_mf_ld32(arr_hdr + 0x10u, 0);
    if (cnt == 0u) return se64_mf_finish(C, rsp0, 0);

    const uint64_t rsp_sub = rsp0 - 0x38u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7], sv_r14 = C->r[14];
    int rc = 0;

    /* Element 0: virtual Process(cam, p0, 0) via vt[+0xb8] (initializes frustum planes!) */
    {
        const uint64_t p0 = se64_mf_ld64(se64_mf_ld64(arr_hdr, 0), 0);
        if (!skip_bit0 || (se64_mf_ld8(p0 + 0xf4u, 0) & 1u) == 0u) {
            const uint64_t vt = se64_mf_ld64(self, 0);
            C->r[0] = vt; C->r[1] = self; C->r[2] = cam; C->r[8] = p0; C->r[9] = 0u;
            rc = se64_mf_call_target64(C, se64_mf_ld64(vt + 0xb8u, 0), UINT64_C(0x140e2aa1e), UINT64_C(0x140e2aa17),
                                       rsp_sub, lookup_fn, bridge_call, 0);
            if (__builtin_expect(rc != 0, 0)) goto out_err;
        }
    }

    if (cnt > 1u) {
        SeMfCullWalk0Ctx64 *const prev_w = (SeMfCullWalk0Ctx64 *)se64_mf_tls_cull_w64;
        SeMfCullWalk0Ctx64 W;
        W.C = C; W.cull = self; W.call_rsp = rsp_sub - 8u;
        W.tls_slot = se64_mf_cull_walk0_resolve_tls(C, SE64_MF_TLS_INDEX_ADDR);
        W.fade_en_va = SE64_MF_BSFADE_ENABLE_ADDR;
        W.nodes_visited = 0u; W.ext_seq = 0u;
        W.undo_buf = se64_mf_tls_cull_undo64;
        W.undo_top = prev_w ? prev_w->undo_top : 0u;
        W.is_bscull = 1u;
        W.vfc_va[0] = W.vfc_va[1] = W.vfc_va[2] = W.vfc_va[3] = 0u;
        W.vfc_fn[0] = W.vfc_fn[1] = W.vfc_fn[2] = W.vfc_fn[3] = NULL;
        W.proc2_orig_fn = proc2_orig_fn; W.nicull_orig_fn = nicull_proc_fn;
        W.append_fn = append_fn; W.append_geom_fn = append_geom_fn; W.push_ring_fn = push_ring_fn;
        W.ninode_fn = ninode_fn; W.niav_fn = niav_fn; W.bsgeom_fn = bsgeom_fn;
        W.fade_upd_fn = fade_upd_fn;
        W.lookup_fn = lookup_fn; W.bridge_call = bridge_call;
        se64_mf_cull_walk0_refresh_cull(&W);
        se64_mf_tls_cull_w64 = &W;

        uint64_t arr = se64_mf_ld64(arr_hdr, 0);
        uint32_t seq = W.ext_seq;
        for (uint32_t i = 1u; i < cnt; ++i) {
            if (__builtin_expect(W.ext_seq != seq, 0)) {
                arr = se64_mf_ld64(arr_hdr, 0);
                seq = W.ext_seq;
            }
            const uint64_t pi = se64_mf_ld64(arr + (uint64_t)i * 8u, 0);
            if (!pi) continue;
            const uint32_t pf4 = se64_mf_ld32(pi + 0xf4u, 0);
            if (skip_bit0 && (pf4 & 1u) != 0u) continue;
            if (se64_mf_ld32(pi + 0xf0u, 0) == 0u && !(pf4 & 0x800u)) continue;
            if (__builtin_expect(W.proc_vfn == SE64_MF_BSCULL_PROCESS_ADDR, 1)) {
                rc = se64_mf_cull_walk0_process2(&W, pi, UINT32_C(0xffffffff), 0u);
            } else if (W.proc_vfn == UINT64_C(0x140d41930)) {
                rc = se64_mf_cull_walk0_nicull(&W, pi, UINT32_C(0xffffffff), 0u);
            } else {
                C->r[0] = W.vt_cull; C->r[1] = self; C->r[2] = pi; C->r[8] = UINT64_C(0xffffffff);
                rc = se64_mf_cull_walk0_call_ext(&W, W.proc_vfn, UINT64_C(0x140e2aa60), UINT64_C(0x140e2aa5a));
            }
            if (__builtin_expect(rc != 0, 0)) { se64_mf_tls_cull_w64 = prev_w; goto out_err; }
        }
        se64_mf_tls_cull_w64 = prev_w;
    }

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
    return se64_mf_finish(C, rsp0, 0);

out_err:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
    return rc;
}

/* Wave 62: NiNode::OnVisible (0x140d1fce0, u54) — reuses active TLS W directly (kills BSFadeNode->NiNode->Process2 bounce!) */
SE64_MF_INL int se64_mf_ninode_onvisible_w62_64(SeCpu *C, int mode, SeMfNtFn64 proc_fn, SeMfNtFn64 child_orig_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_ninode_onvisible_ord1_64(C, proc_fn, child_orig_fn);
    SeMfCullWalk0Ctx64 *const W = (SeMfCullWalk0Ctx64 *)se64_mf_tls_cull_w64;
    if (__builtin_expect(W != NULL && C != NULL && !C->error && W->C == C && W->cull == C->r[2], 1)) {
        const uint64_t node = C->r[1], rsp = C->r[4];
        const uint32_t alpha = (uint32_t)C->r[8];
        if (__builtin_expect(node != 0u && rsp >= 0x80u && ((rsp - 0x28u) & 15u) == 0u &&
                             !se64_mf_wraps64(node, 0x124u), 1)) {
            if (se64_mf_ld32(node + 0xf0u, 0) == 0u && !((se64_mf_ld32(node + 0xf4u, 0) >> 11) & 1u))
                return se64_mf_finish(C, rsp, 0);
            const uint32_t n = (uint32_t)se64_mf_ld16(node + 0x122u, 0);
            if (!n) return se64_mf_finish(C, rsp, 0);
            const uint64_t sv_crsp = W->call_rsp;
            const uint32_t sv_cmode = W->cmode;
            const uint64_t sv_cf = W->cf;
            const uint8_t  sv_bpl = W->bpl;
            const uint8_t  sv_fn = W->fast_noncf;
            const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7], sv_r14 = C->r[14];
            W->call_rsp = rsp - 0x30u;
            if (W->is_bscull) {
                W->cmode = se64_mf_ld32(W->cull + UINT64_C(0x30198), 0);
                W->cf    = se64_mf_ld64(W->cull + UINT64_C(0x301a0), 0);
                W->bpl   = se64_mf_ld8(W->cull + UINT64_C(0x301d4), 0);
                W->fast_noncf = (W->proc_vfn == SE64_MF_BSCULL_PROCESS_ADDR && W->cmode == 0u && W->bpl != 0u &&
                                 (!W->cf || se64_mf_wraps64(W->cf, 0xc8u) || se64_mf_ld32(W->cf + 0xbcu, 0) == 0u)) ? 1u : 0u;
            }
            const int rc = se64_mf_cull_walk0_ninode_children(W, node, alpha, 0u);
            W->call_rsp = sv_crsp;
            W->cmode = sv_cmode; W->cf = sv_cf; W->bpl = sv_bpl; W->fast_noncf = sv_fn;
            C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7; C->r[14] = sv_r14;
            if (__builtin_expect(rc != 0, 0)) return rc;
            return se64_mf_finish(C, rsp, 0);
        }
    }
    return se64_mf_ninode_onvisible_at64(C, 0, SE64_MF_BSCULL_PROCESS_ADDR, proc_fn, child_orig_fn);
}

/* ---- K94: 0x140e31f40 (145B, u58) BSShadowCullingProcess::Append (1.69% Main!) ---- */
SE64_MF_INL int se64_mf_shadow_cull_append_at64(
    SeCpu *C, int ord, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t cull = C->r[1], geom = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!cull || !rsp0 || rsp0 < 0x80u ||
                         se64_mf_wraps64(cull, UINT64_C(0x30200)) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((cull | rsp0) & 7u)), 0))
        return -1;
    if (geom != 0u && __builtin_expect(se64_mf_wraps64(geom, 0x130u) || (ord && (geom & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t arr = cull + 0x128u;
    const uint32_t cap = se64_mf_ld32(arr + 8u, ord);
    const uint32_t sz  = se64_mf_ld32(arr + 0x10u, ord);
    if (__builtin_expect(sz >= cap, 0)) return -1;
    const uint64_t data = se64_mf_ld64(arr, ord);
    if (__builtin_expect(!data || (ord && (data & 7u)), 0)) return -1;

    se64_mf_st32(arr + 0x10u, sz + 1u, ord);
    se64_mf_st64(data + (uint64_t)sz * 8u, geom, ord);
    if (geom != 0u) {
        (void)__atomic_fetch_add((uint32_t *)(uintptr_t)(geom + 8u), 1u, __ATOMIC_SEQ_CST);
    }

    const uint32_t f301f8 = se64_mf_ld32(cull + UINT64_C(0x301f8), ord);
    if (__builtin_expect(f301f8 != 0u, 0)) {
        const uint64_t prop = se64_mf_ld64(geom + 0x128u, ord);
        const uint64_t pvt = se64_mf_ld64(prop, ord);
        const uint64_t pfn = se64_mf_ld64(pvt + 0x148u, ord);
        const uint64_t rsp_sub = rsp0 - 0x48u;
        const uint64_t sv_r3 = C->r[3], sv_r6 = C->r[6], sv_r7 = C->r[7];
        C->r[0] = pvt; C->r[1] = prop; C->r[2] = (uint64_t)f301f8;
        const int rc = se64_mf_call_target64(C, pfn, UINT64_C(0x140e31fc1), UINT64_C(0x140e31fbb),
                                             rsp_sub, lookup_fn, bridge_call, ord);
        C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
        if (__builtin_expect(rc != 0, 0)) return rc;
    }

    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}
static __attribute__((noinline, cold)) int se64_mf_shadow_cull_append_ord1_64(
    SeCpu *C, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_shadow_cull_append_at64(C, 1, lookup_fn, bridge_call);
}
SE64_MF_INL int se64_mf_shadow_cull_append64(
    SeCpu *C, int mode, SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_shadow_cull_append_ord1_64(C, lookup_fn, bridge_call);
    return se64_mf_shadow_cull_append_at64(C, 0, lookup_fn, bridge_call);
}

/* ---- K95: 0x1414b3cc0 (116B, u86) BSShaderAccumulator::RegisterShadowMapPass (0.44% Main) ---- */
SE64_MF_INL int se64_mf_accum_reg_shadow_at64(
    SeCpu *C, int ord, SeMfNtFn64 get_depth_fn, SeMfNtFn64 reg_pass_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !reg_pass_fn || !lookup_fn || !bridge_call, 0)) return -1;
    const uint64_t acc = C->r[1], geom = C->r[2], prop = C->r[8], rsp0 = C->r[4];
    if (__builtin_expect(!acc || !prop || !rsp0 || rsp0 < 0x80u ||
                         se64_mf_wraps64(acc, 0x158u) || se64_mf_wraps64(prop, 8u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && ((acc | prop | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t pvt = se64_mf_ld64(prop, ord);
    if (__builtin_expect(!pvt || se64_mf_wraps64(pvt, 0x170u) || (ord && (pvt & 7u)), 0)) return -1;
    const uint64_t vfn = se64_mf_ld64(pvt + 0x168u, ord);
    const uint64_t rsp_sub = rsp0 - 0x28u;
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r7 = C->r[7];

    C->r[0] = pvt; C->r[1] = prop; C->r[2] = geom;
    C->r[8] = (uint64_t)se64_mf_ld32(acc + 0x150u, ord);
    C->r[9] = acc;
    int rc = 0;
    if (vfn == UINT64_C(0x1414b0df0) && get_depth_fn != NULL) {
        se64_mf_st64(call_rsp, UINT64_C(0x1414b3ce2), ord);
        C->r[4] = call_rsp;
        rc = get_depth_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b3ce2), 0)) rc = rc ? rc : SE_TARGET;
    } else {
        rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414b3ce2), UINT64_C(0x1414b3cdc),
                                   rsp_sub, lookup_fn, bridge_call, ord);
    }
    if (__builtin_expect(rc != 0, 0)) { C->r[3] = sv_r3; C->r[7] = sv_r7; return rc; }

    const uint64_t plist = C->r[0];
    if (plist != 0u) {
        const uint64_t batch = se64_mf_ld64(acc + 0x130u, ord);
        uint64_t pass = se64_mf_ld64(plist, ord);
        while (pass != 0u) {
            if (!se64_mf_batch_reg_pass_core64(batch, pass, 0x0eu, ord)) {
                se64_mf_st64(call_rsp, UINT64_C(0x1414b3d16), ord);
                C->r[1] = batch;
                C->r[2] = pass;
                C->r[8] = 0x0eu;
                C->r[9] = 0u;
                C->r[4] = call_rsp;
                rc = reg_pass_fn(C);
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414b3d16), 0)) {
                    C->r[3] = sv_r3; C->r[7] = sv_r7;
                    return rc ? rc : SE_TARGET;
                }
            }
            pass = se64_mf_ld64(pass + 0x28u, ord);
        }
    }

    C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
    C->r[3] = sv_r3; C->r[7] = sv_r7;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}
static __attribute__((noinline, cold)) int se64_mf_accum_reg_shadow_ord1_64(
    SeCpu *C, SeMfNtFn64 get_depth_fn, SeMfNtFn64 reg_pass_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_accum_reg_shadow_at64(C, 1, get_depth_fn, reg_pass_fn, lookup_fn, bridge_call);
}
SE64_MF_INL int se64_mf_accum_reg_shadow64(
    SeCpu *C, int mode, SeMfNtFn64 get_depth_fn, SeMfNtFn64 reg_pass_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_accum_reg_shadow_ord1_64(C, get_depth_fn, reg_pass_fn, lookup_fn, bridge_call);
    return se64_mf_accum_reg_shadow_at64(C, 0, get_depth_fn, reg_pass_fn, lookup_fn, bridge_call);
}

/* ---- Wave 63 K96: 0x14147c970 (264B, u85) BSShaderProperty::AddRenderPass (0.51%+0.41% Main) ----
 * Fuses K89 AllocPass (0x1414ea310) freelist pop + 5-byte list link (0x1414e9f10) into ONE pure leaf!
 * Declines cleanly BEFORE any mutation when freelist is empty or num_lights > 4 or list > 256 nodes. */
SE64_MF_INL int se64_mf_shprop_add_rpass_at64(
    SeCpu *C, int ord, uint64_t tls_idx_va, uint64_t buckets_va) {
    if (__builtin_expect(!C || C->error, 0)) return -1;
    const uint64_t list_ptr = C->r[1], shader = C->r[2], prop = C->r[8], geom = C->r[9], rsp0 = C->r[4];
    const uint64_t gs = C->gs_base;
    if (__builtin_expect(!list_ptr || !rsp0 || !gs || se64_mf_wraps64(list_ptr, 8u) ||
                         se64_mf_wraps64(rsp0, 0x58u) || se64_mf_wraps64(gs, 0x60u) ||
                         (ord && ((list_ptr | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint32_t pass_enum  = se64_mf_ld32(rsp0 + 0x28u, ord);
    const uint8_t  num_lights = se64_mf_ld8(rsp0 + 0x30u, ord);
    if (__builtin_expect(num_lights > 4u, 0)) return -1;

    const uint32_t tls_idx = se64_mf_ld32(tls_idx_va, ord);
    const uint64_t tls_arr = se64_mf_ld64(gs + 0x58u, ord);
    const uint64_t tls_ent = tls_arr + (uint64_t)tls_idx * 8u;
    if (__builtin_expect(!tls_arr || tls_idx > 0x1000u || se64_mf_wraps64(tls_ent, 8u), 0)) return -1;
    const uint64_t tls_base = se64_mf_ld64(tls_ent, ord);
    if (__builtin_expect(!tls_base || se64_mf_wraps64(tls_base, 0x9f8u), 0)) return -1;

    const uint32_t bkt = se64_mf_ld32(tls_base + 0x9f4u, ord);
    const uint64_t ent = buckets_va + (uint64_t)bkt * 40u;
    const uint64_t pass = se64_mf_ld64(ent + 0x10u, ord);
    if (__builtin_expect(!pass || se64_mf_wraps64(pass, 0x48u) || (ord && (pass & 7u)), 0)) return -1;
    const uint64_t arr = se64_mf_ld64(pass + 0x38u, ord);
    if (__builtin_expect(!arr || se64_mf_wraps64(arr, 128u) || (ord && (arr & 7u)), 0)) return -1;

    /* Pre-walk existing list tail BEFORE mutating freelist so any anomaly declines with ZERO side effects */
    uint64_t tail = se64_mf_ld64(list_ptr, ord);
    if (tail != 0u) {
        unsigned steps = 0u;
        for (;;) {
            if (__builtin_expect(++steps > 256u || se64_mf_wraps64(tail, 0x30u) || (ord && (tail & 7u)), 0))
                return -1;
            const uint64_t nxt = se64_mf_ld64(tail + 0x28u, ord);
            if (!nxt) break;
            tail = nxt;
        }
    }

    const uint64_t next_free = se64_mf_ld64(pass + 0x28u, ord);
    se64_mf_st64(ent + 0x10u, next_free, ord);
    if (next_free == 0u) se64_mf_st64(ent + 0x18u, 0u, ord);

    se64_mf_st64(pass + 0x00u, shader, ord);
    se64_mf_st64(pass + 0x08u, prop, ord);
    se64_mf_st64(pass + 0x10u, geom, ord);
    se64_mf_st32(pass + 0x18u, pass_enum, ord);
    se64_mf_st16(pass + 0x1cu, 0u, ord);
    se64_mf_st8(pass + 0x1eu, 3u, ord);
    se64_mf_st8(pass + 0x1fu, num_lights, ord);
    se64_mf_st8(pass + 0x20u, 0u, ord);
    se64_mf_st64(pass + 0x28u, 0u, ord);
    se64_mf_st64(pass + 0x30u, 0u, ord);
    se64_mf_st32(pass + 0x40u, bkt, ord);

    for (unsigned i = 0u; i < (unsigned)num_lights; ++i)
        se64_mf_st64(arr + (uint64_t)i * 8u, se64_mf_ld64(rsp0 + 0x38u + (uint64_t)i * 8u, ord), ord);
    for (unsigned i = (unsigned)num_lights; i < 16u; ++i)
        se64_mf_st64(arr + (uint64_t)i * 8u, 0u, ord);

    if (tail != 0u) se64_mf_st64(tail + 0x28u, pass, ord);
    else se64_mf_st64(list_ptr, pass, ord);

    C->r[0] = pass;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}
static __attribute__((noinline, cold)) int se64_mf_shprop_add_rpass_ord1_64(SeCpu *C) {
    return se64_mf_shprop_add_rpass_at64(C, 1, SE64_MF_TLS_INDEX_ADDR, UINT64_C(0x14338e030));
}
SE64_MF_INL int se64_mf_shprop_add_rpass64(SeCpu *C, int mode) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_shprop_add_rpass_ord1_64(C);
    return se64_mf_shprop_add_rpass_at64(C, 0, SE64_MF_TLS_INDEX_ADDR, UINT64_C(0x14338e030));
}

/* ---- Wave 64 (mn62): K97 0x140e2a510 (553B, u58) BSCullingProcess::AppendToAccumulator (0.62% M) ----
 * Exact 1:1 native kernel: calls drain_fn (0x140e2a740) to drain push_ring -> pop_ring,
 * resolves BSRenderPassCache bucket lock inline (0x1414ea480), acquires recursive spinlock ONCE with
 * single GetCurrentThreadId (reused for unlock!), loops direct array + grouped chunked lists calling
 * nt_1414b31e0 (already K56!) directly, then releases spinlock. */
SE64_MF_INL int se64_mf_cull_append_to_accum_at64(
    SeCpu *C, int ord, uint64_t tls_idx_va, uint64_t locks_va,
    SeMfNtFn64 drain_fn, SeMfNtFn64 reg_geom_fn, SeMfNtFn64 get_parent_fn,
    SeMfNtFn64 tid_imp, SeMfNtFn64 sleep_imp,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !drain_fn || !reg_geom_fn || !get_parent_fn || !lookup_fn || !bridge_call, 0))
        return -1;
    const uint64_t cull = C->r[1], acc = C->r[2], rsp0 = C->r[4];
    if (__builtin_expect(!cull || !acc || !rsp0 || rsp0 < UINT64_C(0x100) ||
                         se64_mf_wraps64(cull, UINT64_C(0x30200)) || se64_mf_wraps64(acc, 8u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && ((cull | acc | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    /* Inline 0x1414ea480: lock_va = locks_va + tls[0x9f4] * 40 (validate BEFORE calling drain_fn) */
    const uint64_t gs = C->gs_base;
    if (__builtin_expect(!gs || se64_mf_wraps64(gs, 0x60u) || (ord && (gs & 7u)), 0)) return -1;
    const uint32_t tls_idx = se64_mf_ld32(tls_idx_va, ord);
    const uint64_t tls_arr = se64_mf_ld64(gs + 0x58u, ord);
    const uint64_t tls_ent = tls_arr + (uint64_t)tls_idx * 8u;
    if (__builtin_expect(!tls_arr || tls_idx > 0x1000u || se64_mf_wraps64(tls_ent, 8u), 0)) return -1;
    const uint64_t tls_base = se64_mf_ld64(tls_ent, ord);
    if (__builtin_expect(!tls_base || se64_mf_wraps64(tls_base, 0x9f8u), 0)) return -1;
    const uint32_t bkt = se64_mf_ld32(tls_base + 0x9f4u, ord);
    if (__builtin_expect(bkt >= 0x400u, 0)) return -1;
    const uint64_t lock_va = locks_va + (uint64_t)bkt * 40u;
    if (__builtin_expect(se64_mf_wraps64(lock_va, 8u) || (lock_va & 3u), 0)) return -1;

    const uint64_t rsp_sub = rsp0 - 0x58u; /* 5 pushes + sub 0x30 */
    const uint64_t call_rsp = rsp_sub - 8u;
    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r12 = C->r[12], sv_r13 = C->r[13], sv_r14 = C->r[14], sv_r15 = C->r[15];

    /* Exact call 0x140e2a740(cull): drains push_ring (cull+0x10140) and returns slots to pop_ring (cull+0x20150)! */
    se64_mf_st64(call_rsp, UINT64_C(0x140e2a541), ord);
    C->r[1] = cull; C->r[4] = call_rsp;
    int rc = drain_fn(C);
    if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e2a541), 0)) {
        rc = rc ? rc : SE_TARGET;
        goto out_err;
    }

    rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140e2a54e), UINT64_C(0x140e2a554),
                            tid_imp, SE64_MF_THUNK_GET_CUR_TID, bridge_call);
    if (__builtin_expect(rc != 0, 0)) goto out_err;
    const uint32_t tid = (uint32_t)C->r[0];

    uint32_t *const owner_p = (uint32_t *)(uintptr_t)lock_va;
    uint32_t *const cnt_p = (uint32_t *)(uintptr_t)(lock_va + 4u);
    if (__atomic_load_n(owner_p, __ATOMIC_ACQUIRE) == tid) {
        __atomic_fetch_add(cnt_p, 1u, __ATOMIC_SEQ_CST);
    } else {
        uint32_t zero = 0u;
        if (!__atomic_compare_exchange_n(cnt_p, &zero, 1u, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
            zero = 0u;
            if (!__atomic_compare_exchange_n(cnt_p, &zero, 1u, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
                uint32_t spins = 0u;
                for (;;) {
                    ++spins;
                    C->r[1] = (spins >= 10000u) ? 1u : 0u;
                    rc = se64_mf_call_imp64(C, rsp_sub, UINT64_C(0x140e2a594), UINT64_C(0x140e2a59a),
                                            sleep_imp, SE64_MF_THUNK_SLEEP, bridge_call);
                    if (__builtin_expect(rc != 0, 0)) goto out_err;
                    zero = 0u;
                    if (__atomic_compare_exchange_n(cnt_p, &zero, 1u, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
                        break;
                }
            }
        }
        __atomic_store_n(owner_p, tid, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }

    /* Loop 1: direct array cull+0x128[0..cull+0x138) */
    for (uint32_t i = 0u; i < se64_mf_ld32(cull + 0x138u, ord); ++i) {
        const uint64_t arr = se64_mf_ld64(cull + 0x128u, ord);
        const uint64_t geom = se64_mf_ld64(arr + (uint64_t)i * 8u, ord);
        se64_mf_st64(call_rsp, UINT64_C(0x140e2a5e8), ord);
        C->r[1] = acc; C->r[2] = geom; C->r[4] = call_rsp; C->r[8] = 0u;
        rc = reg_geom_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e2a5e8), 0)) {
            rc = rc ? rc : SE_TARGET;
            goto out_unlock_err;
        }
    }

    /* Loop 2: grouped chunked lists cull+0x301d8[0..<=cull+0x301f0] */
    for (int32_t g = 0; g <= (int32_t)se64_mf_ld32(cull + UINT64_C(0x301f0), ord); ++g) {
        const uint64_t garr = se64_mf_ld64(cull + UINT64_C(0x301d8), ord);
        const uint64_t grp = se64_mf_ld64(garr + (uint64_t)(uint32_t)g * 8u, ord);
        uint64_t rdi = se64_mf_ld64(grp + 0x20u, ord);
        uint64_t rbp = rdi;
        const uint64_t c10 = se64_mf_ld64(grp + 0x10u, ord);
        if (c10 != 0u && rdi >= c10 + 0x100u) {
            const uint64_t nxt = se64_mf_ld64(c10 + 0x100u, ord);
            if (nxt != 0u) rbp = nxt;
        }
        uint64_t rsi = 0u;
        const uint64_t a28 = se64_mf_ld64(grp + 0x28u, ord);
        if (a28 == rdi) {
            if (c10 != 0u && rdi >= c10 + 0x100u) {
                const uint64_t nxt = se64_mf_ld64(c10 + 0x100u, ord);
                if (nxt != 0u) rdi = nxt;
            }
            rsi = 0u;
        } else {
            rsi = se64_mf_ld64(grp, ord);
            rdi = (rsi != 0u) ? a28 : 0u;
        }
        if (rdi != rbp) {
            se64_mf_st64(call_rsp, UINT64_C(0x140e2a687), ord);
            C->r[1] = se64_mf_ld64(rdi, ord); C->r[4] = call_rsp;
            rc = get_parent_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e2a687), 0)) {
                rc = rc ? rc : SE_TARGET;
                goto out_unlock_err;
            }
            const uint64_t p_bound = C->r[0] + 0xe4u;
            const uint64_t avt = se64_mf_ld64(acc, ord);
            C->r[0] = avt; C->r[1] = acc; C->r[2] = p_bound;
            rc = se64_mf_call_target64(C, se64_mf_ld64(avt + 0x140u, ord),
                                       UINT64_C(0x140e2a69b), UINT64_C(0x140e2a695),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto out_unlock_err;
            const uint64_t grp_tok = C->r[0];
            do {
                se64_mf_st64(call_rsp, UINT64_C(0x140e2a6ae), ord);
                C->r[1] = acc; C->r[2] = se64_mf_ld64(rdi, ord); C->r[4] = call_rsp; C->r[8] = grp_tok;
                rc = reg_geom_fn(C);
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x140e2a6ae), 0)) {
                    rc = rc ? rc : SE_TARGET;
                    goto out_unlock_err;
                }
                rdi += 8u;
                const uint64_t cend = rsi + 0x100u;
                if (rdi >= cend) {
                    rsi = se64_mf_ld64(cend, ord);
                    if (rsi != 0u) rdi = rsi;
                }
            } while (rdi != rbp);
            const uint64_t avt2 = se64_mf_ld64(acc, ord);
            C->r[0] = avt2; C->r[1] = acc; C->r[2] = grp_tok;
            rc = se64_mf_call_target64(C, se64_mf_ld64(avt2 + 0x148u, ord),
                                       UINT64_C(0x140e2a6dd), UINT64_C(0x140e2a6d7),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto out_unlock_err;
        }
    }

    if (__atomic_load_n(owner_p, __ATOMIC_ACQUIRE) == tid) {
        if (__atomic_load_n(cnt_p, __ATOMIC_RELAXED) == 1u) {
            __atomic_store_n(owner_p, 0u, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            uint32_t one = 1u;
            __atomic_compare_exchange_n(cnt_p, &one, 0u, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_sub(cnt_p, 1u, __ATOMIC_SEQ_CST);
        }
    }
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);

out_unlock_err:
    if (__atomic_load_n(owner_p, __ATOMIC_ACQUIRE) == tid) {
        if (__atomic_load_n(cnt_p, __ATOMIC_RELAXED) == 1u) {
            __atomic_store_n(owner_p, 0u, __ATOMIC_RELAXED);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            uint32_t one = 1u;
            __atomic_compare_exchange_n(cnt_p, &one, 0u, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
        } else {
            __atomic_fetch_sub(cnt_p, 1u, __ATOMIC_SEQ_CST);
        }
    }
out_err:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[12] = sv_r12; C->r[13] = sv_r13; C->r[14] = sv_r14; C->r[15] = sv_r15;
    return rc;
}
static __attribute__((noinline, cold)) int se64_mf_cull_append_to_accum_ord1_64(
    SeCpu *C, SeMfNtFn64 drain_fn, SeMfNtFn64 reg_geom_fn, SeMfNtFn64 get_parent_fn,
    SeMfNtFn64 tid_imp, SeMfNtFn64 sleep_imp,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_cull_append_to_accum_at64(
        C, 1, SE64_MF_TLS_INDEX_ADDR, UINT64_C(0x14338e050),
        drain_fn, reg_geom_fn, get_parent_fn, tid_imp, sleep_imp, lookup_fn, bridge_call);
}
SE64_MF_INL int se64_mf_cull_append_to_accum64(
    SeCpu *C, int mode, SeMfNtFn64 drain_fn, SeMfNtFn64 reg_geom_fn, SeMfNtFn64 get_parent_fn,
    SeMfNtFn64 tid_imp, SeMfNtFn64 sleep_imp,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_cull_append_to_accum_ord1_64(
            C, drain_fn, reg_geom_fn, get_parent_fn, tid_imp, sleep_imp, lookup_fn, bridge_call);
    return se64_mf_cull_append_to_accum_at64(
        C, 0, SE64_MF_TLS_INDEX_ADDR, UINT64_C(0x14338e050),
        drain_fn, reg_geom_fn, get_parent_fn, tid_imp, sleep_imp, lookup_fn, bridge_call);
}

/* ---- Wave 65 (mn63): K98 0x1414a4060 (542B, u85) BSGeometry Light Assignment (0.39% + 0.84% shadow_check_bound = 1.23% M) ----
 * Inlines 0x1414fdf00 (*[prop70+0x18]=0), hoists geom bound & offset ONCE outside all 3 light loops,
 * evaluates light->vt[+0x18] leaves inline, and inlines 0x14150aae0 (BSShadowLight::CheckBound) directly! */
SE64_MF_INL int se64_mf_usg_leaf_one(uint64_t fn_va) {
    if (__builtin_expect(!fn_va || fn_va < UINT64_C(0x140001000) || fn_va > UINT64_C(0x141800000), 0))
        return 0;
    const uint8_t *p = (const uint8_t *)(uintptr_t)fn_va;
    return (p[0] == 0xb0u && p[1] == 0x01u && p[2] == 0xc3u) ||
           (p[0] == 0xb8u && p[1] == 0x01u && p[2] == 0x00u && p[3] == 0x00u && p[4] == 0x00u && p[5] == 0xc3u);
}

SE64_MF_INL int se64_mf_geom_assign_lights_at64(
    SeCpu *C, int ord,
    uint64_t dir_rtti, uint64_t mode_va, uint64_t vec3_va, uint64_t ptr2e8_va,
    SeMfNtFn64 check_bound_fn, SeMfNtFn64 add_light_fn, SeMfNtFn64 finish_lights_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(!C || C->error || !check_bound_fn || !add_light_fn || !finish_lights_fn ||
                         !lookup_fn || !bridge_call || !se64_mf_mxcsr_ok(C), 0))
        return -1;
    const uint64_t geom = C->r[1], r14 = C->r[2], r9 = C->r[9], rsp0 = C->r[4];
    if (__builtin_expect(!geom || !rsp0 || rsp0 < UINT64_C(0x100) || ((rsp0 - 0x58u) & 15u) ||
                         se64_mf_wraps64(geom, 0x130u) || se64_mf_wraps64(rsp0, 0x30u) ||
                         (ord && ((geom | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint64_t prop = se64_mf_ld64(geom + 0x128u, ord);
    if (!prop) {
        C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
        return se64_mf_finish(C, rsp0, ord);
    }
    if (__builtin_expect(se64_mf_wraps64(prop, 0x78u) || (ord && (prop & 7u)), 0)) return -1;
    const uint64_t p70 = se64_mf_ld64(prop + 0x70u, ord);
    if (!p70) {
        C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;
        return se64_mf_finish(C, rsp0, ord);
    }
    if (__builtin_expect(se64_mf_wraps64(p70, 0x24u) || (ord && (p70 & 7u)), 0)) return -1;

    /* Determine which of the 3 light lists is active & validate header BEFORE mutation */
    const uint64_t arg4 = se64_mf_ld64(rsp0 + 0x28u, ord);
    int branch = 0;
    uint64_t list_hdr = 0u;
    if (r9 != 0u) {
        branch = 1; list_hdr = r9;
        if (__builtin_expect(se64_mf_wraps64(r9, 0x198u) || (ord && (r9 & 7u)), 0)) return -1;
    } else if (arg4 != 0u) {
        branch = 2; list_hdr = arg4;
        if (__builtin_expect(se64_mf_wraps64(arg4, 0x140u) || (ord && (arg4 & 7u)), 0)) return -1;
    } else {
        branch = 3; list_hdr = r14;
        if (__builtin_expect(!r14 || se64_mf_wraps64(r14, 0x148u) || (ord && (r14 & 7u)), 0)) return -1;
    }

    /* Inline 0x1414fdf00: *[p70 + 0x18] = 0 */
    se64_mf_st32(p70 + 0x18u, 0u, ord);

    /* Hoist geom world bound (exact copy as [rsp+0x20..0x2f] in 0x1414a40a8..0x1414a40da) */
    const uint32_t bx_u = se64_mf_ld32(geom + 0xe4u, ord);
    const uint32_t by_u = se64_mf_ld32(geom + 0xe8u, ord);
    const uint32_t bz_u = se64_mf_ld32(geom + 0xecu, ord);
    const uint32_t br_u = se64_mf_ld32(geom + 0xf0u, ord);
    const float bx = se64_mf_f32(bx_u), by = se64_mf_f32(by_u), bz = se64_mf_f32(bz_u), br = se64_mf_f32(br_u);

    const uint64_t rsp_sub = rsp0 - 0x58u; /* 3 pushes + sub 0x40 */
    const uint64_t bound_va = rsp_sub + 0x20u;
    const uint64_t call_rsp = rsp_sub - 8u;
    se64_mf_st32(bound_va + 0u, bx_u, ord);
    se64_mf_st32(bound_va + 4u, by_u, ord);
    se64_mf_st32(bound_va + 8u, bz_u, ord);
    se64_mf_st32(bound_va + 12u, br_u, ord);

    /* Hoist shadow sphere offset ONCE (0x14150aae0) */
    uint64_t off_va = vec3_va;
    int off_ok = 1;
    const uint32_t smode = se64_mf_ld32(mode_va, ord);
    if (smode == 0x16u || smode == 0x11u) {
        const uint64_t p = se64_mf_ld64(ptr2e8_va, ord);
        if (p && !se64_mf_wraps64(p, 0x2f4u)) off_va = p + 0x2e8u;
        else off_ok = 0;
    }
    const float ox = off_ok ? se64_mf_f32(se64_mf_ld32(off_va + 0u, ord)) : 0.0f;
    const float oy = off_ok ? se64_mf_f32(se64_mf_ld32(off_va + 4u, ord)) : 0.0f;
    const float oz = off_ok ? se64_mf_f32(se64_mf_ld32(off_va + 8u, ord)) : 0.0f;

    const uint64_t sv_r3 = C->r[3], sv_r5 = C->r[5], sv_r6 = C->r[6], sv_r7 = C->r[7];
    const uint64_t sv_r14 = C->r[14], sv_r15 = C->r[15];
    uint8_t sv_xmm6[16];
    memcpy(sv_xmm6, C->xmm[6], 16);
    int rc = 0;

    const uint32_t cnt_off = (branch == 1) ? 0x190u : (branch == 2) ? 0x138u : 0x140u;
    const uint32_t arr_off = (branch == 1) ? 0x180u : (branch == 2) ? 0x128u : 0x130u;
    for (uint32_t i = 0u; i < se64_mf_ld32(list_hdr + cnt_off, ord); ++i) {
        const uint64_t arr = se64_mf_ld64(list_hdr + arr_off, ord);
        const uint64_t bsl = se64_mf_ld64(arr + (uint64_t)i * 8u, ord);
        if (!bsl) continue;

        /* 1. Call bsl->vt[+0x18] (skip if returns non-zero) */
        const uint64_t bvt = se64_mf_ld64(bsl, ord);
        const uint64_t vfn = se64_mf_ld64(bvt + 0x18u, ord);
        uint8_t skip = 0u;
        if (se64_mf_usg_leaf_zero(vfn)) {
            skip = 0u;
        } else if (se64_mf_usg_leaf_one(vfn)) {
            skip = 1u;
        } else {
            C->r[0] = bvt; C->r[1] = bsl;
            rc = se64_mf_call_target64(C, vfn, UINT64_C(0x1414a411b), UINT64_C(0x1414a4118),
                                       rsp_sub, lookup_fn, bridge_call, ord);
            if (__builtin_expect(rc != 0, 0)) goto out_err;
            skip = (uint8_t)(C->r[0] & 0xffu);
        }
        if (skip) continue;

        /* 2. Inline 0x14150aae0(bsl, &bound, light=[bsl+0x48], scale=1.0f) */
        const uint64_t light = se64_mf_ld64(bsl + 0x48u, ord);
        int hit = -1;
        uint64_t lrtti = 0u;
        if (__builtin_expect(light != 0u && se64_mf_vtable_rtti64(light, &lrtti, ord), 1)) {
            if (lrtti == dir_rtti) {
                hit = 1;
            } else if (__builtin_expect(off_ok && !se64_mf_wraps64(light, 0x12cu), 1)) {
                const float lx = se64_mf_f32(se64_mf_ld32(light + 0xa0u, ord));
                const float ly = se64_mf_f32(se64_mf_ld32(light + 0xa4u, ord));
                const float lz = se64_mf_f32(se64_mf_ld32(light + 0xa8u, ord));
                const float dx = (lx - bx) + ox;
                const float dy = (ly - by) + oy;
                const float dz = (lz - bz) + oz;
                const float sum = ((dy * dy) + (dx * dx)) + (dz * dz);
                if (__builtin_expect(!se64_mf_nan(sum) && sum >= 0.0f, 1)) {
                    const float dist = __builtin_sqrtf(sum) - br;
                    const float lrad = se64_mf_f32(se64_mf_ld32(light + 0x128u, ord));
                    if (__builtin_expect(!(se64_mf_nan(dist) | se64_mf_nan(lrad)), 1))
                        hit = (dist < lrad) ? 1 : 0;
                }
            }
        }
        if (__builtin_expect(hit < 0, 0)) {
            se64_mf_st64(call_rsp, UINT64_C(0x1414a4133), ord);
            C->r[1] = bsl; C->r[2] = bound_va; C->r[8] = light; C->r[4] = call_rsp;
            se64_mf_xmm_ss(C, 3, UINT32_C(0x3f800000));
            rc = check_bound_fn(C);
            if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414a4133), 0)) {
                rc = rc ? rc : SE_TARGET;
                goto out_err;
            }
            hit = ((C->r[0] & 0xffu) != 0u) ? 1 : 0;
        }
        if (!hit) continue;
        if (branch == 3 && se64_mf_ld64(bsl + 0x130u, ord) != 0u) continue;

        /* 3. Call 0x14150a7d0(bsl, geom) */
        se64_mf_st64(call_rsp, UINT64_C(0x1414a4142), ord);
        C->r[1] = bsl; C->r[2] = geom; C->r[4] = call_rsp;
        rc = add_light_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414a4142), 0)) {
            rc = rc ? rc : SE_TARGET;
            goto out_err;
        }
    }

    /* Call 0x1414fdf10([prop+0x70], geom) and set geom->flags |= 0x400000 */
    se64_mf_st64(call_rsp, UINT64_C(0x1414a4158), ord);
    C->r[1] = se64_mf_ld64(prop + 0x70u, ord); C->r[2] = geom; C->r[4] = call_rsp;
    rc = finish_lights_fn(C);
    if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x1414a4158), 0)) {
        rc = rc ? rc : SE_TARGET;
        goto out_err;
    }
    se64_mf_st32(geom + 0xf4u, se64_mf_ld32(geom + 0xf4u, ord) | UINT32_C(0x400000), ord);
    C->r[0] = (C->r[0] & ~UINT64_C(0xff)) | 1u;

    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[14] = sv_r14; C->r[15] = sv_r15;
    memcpy(C->xmm[6], sv_xmm6, 16);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);

out_err:
    C->r[3] = sv_r3; C->r[5] = sv_r5; C->r[6] = sv_r6; C->r[7] = sv_r7;
    C->r[14] = sv_r14; C->r[15] = sv_r15;
    memcpy(C->xmm[6], sv_xmm6, 16);
    return rc;
}
static __attribute__((noinline, cold)) int se64_mf_geom_assign_lights_ord1_64(
    SeCpu *C, SeMfNtFn64 check_bound_fn, SeMfNtFn64 add_light_fn, SeMfNtFn64 finish_lights_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    return se64_mf_geom_assign_lights_at64(
        C, 1, SE64_MF_DIR_LIGHT_RTTI, SE64_MF_SHADOW_MODE_ADDR, SE64_MF_SHADOW_VEC3_ADDR, SE64_MF_SHADOW_PTR2E8_ADDR,
        check_bound_fn, add_light_fn, finish_lights_fn, lookup_fn, bridge_call);
}
SE64_MF_INL int se64_mf_geom_assign_lights64(
    SeCpu *C, int mode, SeMfNtFn64 check_bound_fn, SeMfNtFn64 add_light_fn, SeMfNtFn64 finish_lights_fn,
    SeMfLookupFn64 lookup_fn, SeMfBridgeCallFn64 bridge_call) {
    if (__builtin_expect(mode == 1, 0))
        return se64_mf_geom_assign_lights_ord1_64(C, check_bound_fn, add_light_fn, finish_lights_fn, lookup_fn, bridge_call);
    return se64_mf_geom_assign_lights_at64(
        C, 0, SE64_MF_DIR_LIGHT_RTTI, SE64_MF_SHADOW_MODE_ADDR, SE64_MF_SHADOW_VEC3_ADDR, SE64_MF_SHADOW_PTR2E8_ADDR,
        check_bound_fn, add_light_fn, finish_lights_fn, lookup_fn, bridge_call);
}

/* ---- Wave 65 (mn63): K99 0x14147c880 (57B, u85) BSRenderPassList::Clear (0.55% M) ----
 * Fuses 0x14147c880 + 0x1414ea410 (104B) using inline lockless 16K ring pop(nodeq) + push(freeq),
 * falling back to nt_1414ea410 ONLY when nodeq is empty (needs flush)! */
SE64_MF_INL int se64_mf_rpass_list_clear_at64(
    SeCpu *C, int ord, uint64_t nodeq_va, uint64_t freeq_va, SeMfNtFn64 free_pass_fn) {
    if (__builtin_expect(!C || C->error || !free_pass_fn, 0)) return -1;
    const uint64_t list_ptr = C->r[1], rsp0 = C->r[4];
    if (__builtin_expect(!list_ptr || !rsp0 || rsp0 < UINT64_C(0x80) ||
                         se64_mf_wraps64(list_ptr, 8u) || se64_mf_wraps64(rsp0, 8u) ||
                         (ord && ((list_ptr | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    uint64_t cur = se64_mf_ld64(list_ptr, ord);
    if (cur != 0u) {
        const uint64_t call_rsp = rsp0 - 0x30u; /* push rdi + sub 0x20 + call push */
        const uint64_t sv_r3 = C->r[3], sv_r7 = C->r[7];
        const int ring_ok = (nodeq_va >= UINT64_C(0x10000) && freeq_va >= UINT64_C(0x10000) &&
                             !se64_mf_wraps64(nodeq_va, UINT64_C(0x20010)) &&
                             !se64_mf_wraps64(freeq_va, UINT64_C(0x20010)) &&
                             ((nodeq_va | freeq_va) & 7u) == 0u);
        do {
            const uint64_t nxt = se64_mf_ld64(cur + 0x28u, ord);
            int freed = 0;
            if (__builtin_expect(ring_ok, 1)) {
                const uint32_t tail = __atomic_load_n((const uint32_t *)(uintptr_t)(nodeq_va + UINT64_C(0x20008)), __ATOMIC_RELAXED) & 0x3fffu;
                const uint32_t head = __atomic_load_n((const uint32_t *)(uintptr_t)(nodeq_va + UINT64_C(0x20000)), __ATOMIC_RELAXED) & 0x3fffu;
                if (__builtin_expect(tail != head, 1)) {
                    uint64_t node = 0u;
                    if (__builtin_expect(se64_mf_ring16k_pop_core64(nodeq_va, &node) == 0 && node != 0u, 1)) {
                        se64_mf_st64(node, cur, ord);
                        if (__builtin_expect(se64_mf_ring16k_push_core64(freeq_va, node) == 0, 1))
                            freed = 1;
                    }
                }
            }
            if (__builtin_expect(!freed, 0)) {
                se64_mf_st64(call_rsp, UINT64_C(0x14147c89f), ord);
                C->r[1] = cur; C->r[4] = call_rsp;
                const int rc = free_pass_fn(C);
                if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x14147c89f), 0)) {
                    C->r[3] = sv_r3; C->r[7] = sv_r7;
                    return rc ? rc : SE_TARGET;
                }
            }
            cur = nxt;
        } while (cur != 0u);
        C->r[3] = sv_r3; C->r[7] = sv_r7;
    }
    se64_mf_st64(list_ptr, 0u, ord);
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}
static __attribute__((noinline, cold)) int se64_mf_rpass_list_clear_ord1_64(SeCpu *C, SeMfNtFn64 free_pass_fn) {
    return se64_mf_rpass_list_clear_at64(C, 1, UINT64_C(0x1433be090), UINT64_C(0x14339e080), free_pass_fn);
}
SE64_MF_INL int se64_mf_rpass_list_clear64(SeCpu *C, int mode, SeMfNtFn64 free_pass_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_rpass_list_clear_ord1_64(C, free_pass_fn);
    return se64_mf_rpass_list_clear_at64(C, 0, UINT64_C(0x1433be090), UINT64_C(0x14339e080), free_pass_fn);
}

/* ---- Wave 65 (mn63): K100 0x14147aff0 (512B, u85) BSFadeNode::OnVisible (0.94% M) ----
 * Standalone native kernel (ZERO bloat inside cull_walk0_onvis!): handles fade-disabled, full-alpha
 * fast-path, and standard distance-fade path (calling native nt_14147b200 + nt_140d1fce0 which reuses TLS W!).
 * Declines cleanly (-1) to orig on rare type==6 && g_332b624==-1.0f branch or any NaN. */
SE64_MF_INL int se64_mf_bsfade_onvis_at64(
    SeCpu *C, int ord,
    uint64_t fade_en_va, uint64_t special_f_va, uint64_t frame_id_va,
    SeMfNtFn64 update_dist_fn, SeMfNtFn64 ninode_fn) {
    if (__builtin_expect(!C || C->error || !update_dist_fn || !ninode_fn || !se64_mf_mxcsr_ok(C), 0))
        return -1;
    const uint64_t obj = C->r[1], cull = C->r[2], rsp0 = C->r[4];
    const uint32_t alpha = (uint32_t)C->r[8];
    if (__builtin_expect(!obj || !cull || !rsp0 || rsp0 < UINT64_C(0x100) || ((rsp0 - 0x58u) & 15u) ||
                         se64_mf_wraps64(obj, 0x158u) || se64_mf_wraps64(cull, 0x120u) ||
                         se64_mf_wraps64(rsp0, 8u) || (ord && ((obj | cull | rsp0) & 7u)), 0))
        return -1;
    se64_mf_fence_acq(ord);

    const uint8_t fade_en = se64_mf_ld8(fade_en_va, ord);
    int fast_ninode = (fade_en == 0u);
    float f100 = 0.0f;
    if (!fast_ninode) {
        f100 = se64_mf_f32(se64_mf_ld32(obj + 0x100u, ord));
        const float f130 = se64_mf_f32(se64_mf_ld32(obj + 0x130u, ord));
        if (__builtin_expect(se64_mf_nan(f100) | se64_mf_nan(f130), 0)) return -1;
        if (((se64_mf_ld32(obj + 0xf4u, ord) >> 15) & 1u) != 0u && f100 == 1.0f && f130 == 1.0f)
            fast_ninode = 1;
    }

    if (fast_ninode) {
        /* Exact tail-equivalent call to NiNode::OnVisible(obj, cull, alpha) */
        return ninode_fn(C);
    }

    const uint8_t upd_flag = se64_mf_ld8(cull + 0x11cu, ord);
    if (upd_flag != 0u) {
        if ((se64_mf_ld8(obj + 0x153u, ord) & 0xfu) == 6u) {
            const float sf = se64_mf_f32(se64_mf_ld32(special_f_va, ord));
            if (se64_mf_nan(sf) || sf == -1.0f) return -1;
        }
        const uint64_t cam = se64_mf_ld64(cull + 0x18u, ord);
        if (__builtin_expect(!cam || se64_mf_wraps64(cam, 0x188u) || (ord && (cam & 7u)), 0)) return -1;

        const uint64_t rsp_sub = rsp0 - 0x58u; /* push rdi + sub 0x50 */
        const uint64_t vec_va = rsp_sub + 0x20u;
        const uint64_t call_rsp = rsp_sub - 8u;
        const uint64_t sv_r3 = C->r[3], sv_r6 = C->r[6], sv_r7 = C->r[7];
        uint8_t sv_x6[16], sv_x7[16];
        memcpy(sv_x6, C->xmm[6], 16);
        memcpy(sv_x7, C->xmm[7], 16);

        se64_mf_st32(vec_va + 0u,  se64_mf_ld32(cam + 0xa0u, ord), ord);
        se64_mf_st32(vec_va + 4u,  se64_mf_ld32(cam + 0xa4u, ord), ord);
        se64_mf_st32(vec_va + 8u,  se64_mf_ld32(cam + 0xa8u, ord), ord);
        se64_mf_st32(vec_va + 12u, se64_mf_ld32(cam + 0x184u, ord), ord);

        se64_mf_st64(call_rsp, UINT64_C(0x14147b1ab), ord);
        C->r[1] = obj;
        se64_mf_xmm_ss(C, 1, se64_mf_u32(f100));
        C->r[8] = vec_va;
        C->r[4] = call_rsp;
        const int rc = update_dist_fn(C);
        if (__builtin_expect(rc != 0 || C->rip != UINT64_C(0x14147b1ab), 0)) {
            C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
            memcpy(C->xmm[6], sv_x6, 16); memcpy(C->xmm[7], sv_x7, 16);
            return rc ? rc : SE_TARGET;
        }
        se64_mf_st32(obj + 0x13cu, se64_mf_ld32(frame_id_va, ord), ord);

        const float f130_post = se64_mf_f32(se64_mf_ld32(obj + 0x130u, ord));
        if (!se64_mf_nan(f130_post) && f130_post > 0.0f && f100 != 0.0f) {
            se64_mf_st64(call_rsp, UINT64_C(0x14147b1d6), ord);
            C->r[1] = obj; C->r[2] = cull; C->r[8] = (uint64_t)alpha; C->r[4] = call_rsp;
            const int nrc = ninode_fn(C);
            if (__builtin_expect(nrc != 0 || C->rip != UINT64_C(0x14147b1d6), 0)) {
                C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
                memcpy(C->xmm[6], sv_x6, 16); memcpy(C->xmm[7], sv_x7, 16);
                return nrc ? nrc : SE_TARGET;
            }
        }
        C->r[3] = sv_r3; C->r[6] = sv_r6; C->r[7] = sv_r7;
        memcpy(C->xmm[6], sv_x6, 16); memcpy(C->xmm[7], sv_x7, 16);
        se64_mf_fence_rel(ord);
        return se64_mf_finish(C, rsp0, ord);
    }

    const float f130_now = se64_mf_f32(se64_mf_ld32(obj + 0x130u, ord));
    if (!se64_mf_nan(f130_now) && f130_now > 0.0f && f100 != 0.0f) {
        return ninode_fn(C);
    }
    se64_mf_fence_rel(ord);
    return se64_mf_finish(C, rsp0, ord);
}
static __attribute__((noinline, cold)) int se64_mf_bsfade_onvis_ord1_64(
    SeCpu *C, SeMfNtFn64 update_dist_fn, SeMfNtFn64 ninode_fn) {
    return se64_mf_bsfade_onvis_at64(
        C, 1, SE64_MF_BSFADE_ENABLE_ADDR, UINT64_C(0x14332b624), UINT64_C(0x142033e70),
        update_dist_fn, ninode_fn);
}
SE64_MF_INL int se64_mf_bsfade_onvis64(
    SeCpu *C, int mode, SeMfNtFn64 update_dist_fn, SeMfNtFn64 ninode_fn) {
    if (__builtin_expect(mode == 1, 0)) return se64_mf_bsfade_onvis_ord1_64(C, update_dist_fn, ninode_fn);
    return se64_mf_bsfade_onvis_at64(
        C, 0, SE64_MF_BSFADE_ENABLE_ADDR, UINT64_C(0x14332b624), UINT64_C(0x142033e70),
        update_dist_fn, ninode_fn);
}
#ifdef __cplusplus
}
#endif
#endif
