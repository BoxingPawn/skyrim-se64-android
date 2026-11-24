/* arm_tso64.h — x86-TSO memory ordering for lifted SE64 guest code on ARM64.
 *
 * PROPOSAL for the fastmem/runtime owner (Codex se64-cx-fastmem / root): this
 * header does NOT touch runtime.h. The SE_LD/SE_ST below are drop-in
 * candidates for the fast-mode lifter once identity memory (region.data ==
 * base) lands; then `se_ld/se_st(n,addr[,v])` below are what lift.py emits for
 * plain (unlocked) guest loads/stores, and the se_tso_lock_* family is what it
 * emits for LOCK-prefixed RMWs and XCHG. Guest memory is host memory, so the
 * address is used directly (identity mapping); nothing here needs SeCpu.
 *
 * Problem: guest x86 code is TSO (loads not reordered, stores not reordered
 * with each other, only store->load reordering, LOCK ops are full fences).
 * ARM64 is weakly ordered; plain ldr/str is NOT TSO. Mappings evaluated here:
 *
 *   SE_TSO_MAP_PLAIN        (a) plain ldr/str everywhere. NOT TSO on ARM64.
 *                           Measured only; also correct on an x86-64 HOST.
 *   SE_TSO_MAP_LDAR_STLR    (b) all shared plain accesses ldar/stlr (RCsc).
 *                           Sound x86-TSO mapping on other-multi-copy-atomic
 *                           ARMv8 hardware (Flur/Pulte/Gray/.../Deacon/Sewell,
 *                           PLDI 2017). Stricter than TSO on SB: the
 *                           store-buffering outcome TSO allows (both loads
 *                           see 0) is suppressed - sound, benign for guest
 *                           code that does not rely on racing handshakes.
 *                           RECOMMENDED (see RESULT.md).
 *   SE_TSO_MAP_LDAPR_STLR   (b2) ldapr (RCpc, ARMv8.3 +rcpc) instead of ldar.
 *                           Permits the x86 StoreLoad relaxation on SB.
 *                           On other-multi-copy-atomic ARMv8, LDAPR acquire
 *                           still orders LoadLoad: weak IRIW is forbidden.
 *                           RCpc does not remove the architecture's MCA.
 *                           See docs/SE64-TSOORDER-20261106.md and the bounded
 *                           independent model check. Requires FEAT_LRCPC.
 *   SE_TSO_MAP_LOCKBARRIER  (c) plain ldr/str + full dmb ish ONLY at LOCK ops,
 *                           XCHG and import boundaries. Sound ONLY if every
 *                           guest inter-thread communication goes through a
 *                           LOCK-prefixed op or our imports; a guest spin on
 *                           a plain flag (no LOCK) breaks. Measured to price
 *                           the alternative.
 *
 * Widths 1/2/4/8 only (x86 guests have no other plain widths worth this path).
 * Alignment: x86 plain accesses may be misaligned; ldar/ldapr/stlr require
 * natural alignment (misaligned -> SIGBUS). se_ld/se_st therefore check
 * alignment: aligned -> ordered access, misaligned -> plain access with a full
 * barrier on both sides (sound, rare, slow). LOCK-prefixed ops require
 * natural alignment on x86 too, so a misaligned lock op reports failure and
 * the caller raises SE_ALIGNMENT (runtime.h); it never silently downgrades.
 *
 * LOCK ops (XCHG, LOCK add/and/or/xor, LOCK cmpxchg) are full x86 fences in
 * every mapping: dmb-ish + seq_cst atomic + dmb-ish. They are rare in guest
 * code; strict x86 semantics over micro-optimizing them.
 *
 * Import boundaries: host code (imports, region bookkeeping, body loader)
 * observes guest memory written by lifted code; se_import_fence() orders the
 * handover. Checked-mode oracle untouched: on x86-64 HOST every mapping routes
 * to plain accesses + native seq_cst atomics (x86 is already TSO).
 *
 * Explicit stops: none of these helpers invent success; the only failure mode
 * is alignment on the lock family (returns -1; caller raises SE_ALIGNMENT).
 */
#ifndef SE_ARM_TSO64_H
#define SE_ARM_TSO64_H

#include <stdint.h>
#include <stddef.h>

/* Mapping constants first, then the selection. */
#ifndef SE_TSO_MAP_LDAR_STLR
#define SE_TSO_MAP_LDAR_STLR  1
#define SE_TSO_MAP_LDAPR_STLR 2
#define SE_TSO_MAP_LOCKBARRIER 3
#define SE_TSO_MAP_PLAIN       4
#endif
#ifndef SE_TSO_MAP
#define SE_TSO_MAP SE_TSO_MAP_LDAR_STLR /* default: sound TSO mapping */
#endif

#if defined(__aarch64__) && (SE_TSO_MAP == SE_TSO_MAP_LDAR_STLR)
#define SE_TSO_LD_ORDER __ATOMIC_SEQ_CST   /* -> ldar */
#define SE_TSO_ST_ORDER __ATOMIC_SEQ_CST   /* -> stlr */
#define SE_TSO_ORDERED_LD_ST 1
#elif defined(__aarch64__) && (SE_TSO_MAP == SE_TSO_MAP_LDAPR_STLR)
#define SE_TSO_LD_ORDER __ATOMIC_ACQUIRE   /* -> ldapr with -march=armv8.2-a+rcpc */
#define SE_TSO_ST_ORDER __ATOMIC_RELEASE   /* -> stlr */
#define SE_TSO_ORDERED_LD_ST 1
#else
/* x86-64 HOST (any mapping) and ARM mapping (a)/(c): plain accesses. On x86
 * plain accesses are already TSO, so the HOST oracle is unchanged; on ARM
 * mappings (a)/(c) this is the deliberately weak/cheap variant being priced. */
#define SE_TSO_ORDERED_LD_ST 0
#endif

/* Full barrier (dmb ish on aarch64). x86 LOCK ops and import handovers. */
static inline void se_tso_full_barrier(void) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
/* Fence at import call/return boundaries (guest memory <-> host code). */
static inline void se_import_fence(void) {
#if defined(__aarch64__) && (SE_TSO_MAP == SE_TSO_MAP_LOCKBARRIER)
    se_tso_full_barrier();
#else
    /* ldar/stlr mappings already order guest accesses; still fence so host
     * compiler keeps its own loads/stores ordered across the boundary. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

/* ---- plain guest loads/stores (no LOCK prefix) ------------------------- */
/* n in {1,2,4,8}; addr is the guest == host address after identity mapping. */
static inline uint64_t se_ld(unsigned n, uint64_t addr) {
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;
    if (n == 8) {
        if ((addr & 7) == 0) {
#if SE_TSO_ORDERED_LD_ST
            return __atomic_load_n((volatile uint64_t *)p, SE_TSO_LD_ORDER);
#else
            return *(volatile uint64_t *)p;
#endif
        }
    } else if (n == 4) {
        if ((addr & 3) == 0) {
#if SE_TSO_ORDERED_LD_ST
            return __atomic_load_n((volatile uint32_t *)p, SE_TSO_LD_ORDER);
#else
            return *(volatile uint32_t *)p;
#endif
        }
    } else if (n == 2) {
        if ((addr & 1) == 0) {
#if SE_TSO_ORDERED_LD_ST
            return __atomic_load_n((volatile uint16_t *)p, SE_TSO_LD_ORDER);
#else
            return *(volatile uint16_t *)p;
#endif
        }
    } else if (n == 1) {
#if SE_TSO_ORDERED_LD_ST
        return __atomic_load_n(p, SE_TSO_LD_ORDER);
#else
        return *p;
#endif
    }
    /* Misaligned (only possible for n>1): sound fallback = plain access
     * bracketed by full barriers. ldar/stlr would fault here on aarch64. */
    se_tso_full_barrier();
    uint64_t v = 0;
    for (unsigned i = 0; i < n; ++i) v |= (uint64_t)p[i] << (i * 8);
    se_tso_full_barrier();
    return v;
}

static inline void se_st(unsigned n, uint64_t addr, uint64_t v) {
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;
    if (n == 8) {
        if ((addr & 7) == 0) {
#if SE_TSO_ORDERED_LD_ST
            __atomic_store_n((volatile uint64_t *)p, v, SE_TSO_ST_ORDER);
#else
            *(volatile uint64_t *)p = v;
#endif
            return;
        }
    } else if (n == 4) {
        if ((addr & 3) == 0) {
#if SE_TSO_ORDERED_LD_ST
            __atomic_store_n((volatile uint32_t *)p, (uint32_t)v, SE_TSO_ST_ORDER);
#else
            *(volatile uint32_t *)p = (uint32_t)v;
#endif
            return;
        }
    } else if (n == 2) {
        if ((addr & 1) == 0) {
#if SE_TSO_ORDERED_LD_ST
            __atomic_store_n((volatile uint16_t *)p, (uint16_t)v, SE_TSO_ST_ORDER);
#else
            *(volatile uint16_t *)p = (uint16_t)v;
#endif
            return;
        }
    } else if (n == 1) {
#if SE_TSO_ORDERED_LD_ST
        __atomic_store_n(p, (uint8_t)v, SE_TSO_ST_ORDER);
#else
        *p = (uint8_t)v;
#endif
        return;
    }
    se_tso_full_barrier();
    for (unsigned i = 0; i < n; ++i) p[i] = (uint8_t)(v >> (i * 8));
    se_tso_full_barrier();
}

/* ---- LOCK-prefixed RMW + XCHG: full x86 fences in every mapping --------- */
/* All return 0 on success, -1 on misaligned address (caller raises
 * SE_ALIGNMENT; x86 would #GP). `old` receives the value the guest saw. */
static inline int se_tso_xchg(unsigned n, uint64_t addr, uint64_t v, uint64_t *old) {
    if (addr & (n - 1)) return -1;
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;
    se_tso_full_barrier();
    if (n == 8)      *old = __atomic_exchange_n((volatile uint64_t *)p, v, __ATOMIC_SEQ_CST);
    else if (n == 4) *old = __atomic_exchange_n((volatile uint32_t *)p, (uint32_t)v, __ATOMIC_SEQ_CST);
    else if (n == 2) *old = __atomic_exchange_n((volatile uint16_t *)p, (uint16_t)v, __ATOMIC_SEQ_CST);
    else             *old = __atomic_exchange_n(p, (uint8_t)v, __ATOMIC_SEQ_CST);
    se_tso_full_barrier();
    return 0;
}

static inline int se_tso_lock_fetch_add(unsigned n, uint64_t addr, uint64_t v, uint64_t *old) {
    if (addr & (n - 1)) return -1;
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;
    se_tso_full_barrier();
    if (n == 8)      *old = __atomic_fetch_add((volatile uint64_t *)p, v, __ATOMIC_SEQ_CST);
    else if (n == 4) *old = __atomic_fetch_add((volatile uint32_t *)p, (uint32_t)v, __ATOMIC_SEQ_CST);
    else if (n == 2) *old = __atomic_fetch_add((volatile uint16_t *)p, (uint16_t)v, __ATOMIC_SEQ_CST);
    else             *old = __atomic_fetch_add(p, (uint8_t)v, __ATOMIC_SEQ_CST);
    se_tso_full_barrier();
    return 0;
}

static inline int se_tso_lock_bitop(unsigned n, uint64_t addr, uint64_t mask,
                                    int set /* 1=or, 0=and-not x86 style: and ~mask */, uint64_t *old) {
    if (addr & (n - 1)) return -1;
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;
    se_tso_full_barrier();
    if (n == 8) {
        if (set) *old = __atomic_fetch_or((volatile uint64_t *)p, mask, __ATOMIC_SEQ_CST);
        else     *old = __atomic_fetch_and((volatile uint64_t *)p, ~mask, __ATOMIC_SEQ_CST);
    } else if (n == 4) {
        if (set) *old = __atomic_fetch_or((volatile uint32_t *)p, (uint32_t)mask, __ATOMIC_SEQ_CST);
        else     *old = __atomic_fetch_and((volatile uint32_t *)p, (uint32_t)~mask, __ATOMIC_SEQ_CST);
    } else if (n == 2) {
        if (set) *old = __atomic_fetch_or((volatile uint16_t *)p, (uint16_t)mask, __ATOMIC_SEQ_CST);
        else     *old = __atomic_fetch_and((volatile uint16_t *)p, (uint16_t)~mask, __ATOMIC_SEQ_CST);
    } else {
        if (set) *old = __atomic_fetch_or(p, (uint8_t)mask, __ATOMIC_SEQ_CST);
        else     *old = __atomic_fetch_and(p, (uint8_t)~mask, __ATOMIC_SEQ_CST);
    }
    se_tso_full_barrier();
    return 0;
}

/* x86 LOCK CMPXCHG: on success dst=desired, on failure dst keeps its value
 * and the guest sees the old dst in the destination operand. Returns 0/1
 * success flag; `seen` = value actually observed at addr. */
static inline int se_tso_cmpxchg(unsigned n, uint64_t addr, uint64_t expected,
                                 uint64_t desired, uint64_t *seen) {
    if (addr & (n - 1)) return -1;
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;
    se_tso_full_barrier();
    int ok = 0;
    if (n == 8) {
        uint64_t e = expected;
        ok = __atomic_compare_exchange_n((volatile uint64_t *)p, &e, desired, 0,
                                         __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        *seen = e;
    } else if (n == 4) {
        uint32_t e = (uint32_t)expected;
        ok = __atomic_compare_exchange_n((volatile uint32_t *)p, &e, (uint32_t)desired, 0,
                                         __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        *seen = e;
    } else if (n == 2) {
        uint16_t e = (uint16_t)expected;
        ok = __atomic_compare_exchange_n((volatile uint16_t *)p, &e, (uint16_t)desired, 0,
                                         __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        *seen = e;
    } else {
        uint8_t e = (uint8_t)expected;
        ok = __atomic_compare_exchange_n(p, &e, (uint8_t)desired, 0,
                                         __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        *seen = e;
    }
    se_tso_full_barrier();
    return ok;
}

/* Branch-free read of a memory cell the lifter knows is not shared across
 * threads (thread-local guest stack/TEB cells): plain access even in ordered
 * mappings. Using this requires proof the cell is never cross-thread. */
static inline uint64_t se_ld_local(unsigned n, uint64_t addr) {
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;
    uint64_t v = 0;
    for (unsigned i = 0; i < n; ++i) v |= (uint64_t)p[i] << (i * 8);
    return v;
}
static inline void se_st_local(unsigned n, uint64_t addr, uint64_t v) {
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;
    for (unsigned i = 0; i < n; ++i) p[i] = (uint8_t)(v >> (i * 8));
}

#endif /* SE_ARM_TSO64_H */
