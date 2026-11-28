/* Wave 8 + Wave 12: per-thread 16-window identity cache for hot driver imports
 * (CRT memset/memcpy/memmove/return, Win32 SetLastError, TlsGetValue, GetCurrentThreadId).
 * Exact same soundness law as dd_driver64.h: active only when c->region_gate is the armed
 * shared gate or a registered per-CPU gate slot (every region-table mutation bumps
 * se_region_gates64.writes under the write lock), no shadow observer/trace, and every
 * learned window is proven identity (data == base) with no overlapping non-identity region. */
#ifndef SE64_CRT_WIN64_H
#define SE64_CRT_WIN64_H
#include "abi.h"

#ifdef SE64_REGION_GATES64_H
#define SE64_CRT_FAST_MEM64 1
#define SE_CRT_WIN_MAX64 16u

#if defined(__x86_64__)
#define SE_CRT_WIN_LOAD_ORDER64 __ATOMIC_RELAXED
#define SE_CRT_WIN_STORE_ORDER64 __ATOMIC_RELAXED
#elif defined(__aarch64__) && defined(SE64_TSO_RCPC64)
#define SE_CRT_WIN_LOAD_ORDER64 __ATOMIC_ACQUIRE
#define SE_CRT_WIN_STORE_ORDER64 __ATOMIC_RELEASE
#else
#define SE_CRT_WIN_LOAD_ORDER64 __ATOMIC_ACQUIRE
#define SE_CRT_WIN_STORE_ORDER64 __ATOMIC_RELEASE
#endif

typedef struct {
    SeCpu *c;
    pthread_rwlock_t *gate;
    unsigned long long ep;
    unsigned n, next;
    uint32_t rw_mask;
    uint64_t lo[SE_CRT_WIN_MAX64], size[SE_CRT_WIN_MAX64];
} SeCrtWin64;

#if defined(__aarch64__) && !defined(SE64_NO_LOCAL_EXEC_TLS)
static __thread SeCrtWin64 se_crt_win64 __attribute__((tls_model("local-exec")));
#else
static __thread SeCrtWin64 se_crt_win64;
#endif

static inline int se_crt_gate_ok64(pthread_rwlock_t *g) {
    if (!g) return 0;
    pthread_rwlock_t *const shared = __atomic_load_n(&se_region_gates64.shared, __ATOMIC_ACQUIRE);
    if (!shared) return 0;
    if (g == shared) return 1;
    const uintptr_t p = (uintptr_t)g, lo = (uintptr_t)&se_region_gates64.slot[0].lock;
    const unsigned cnt = __atomic_load_n(&se_region_gates64.count, __ATOMIC_ACQUIRE);
    if (p < lo) return 0;
    const uintptr_t off = p - lo;
    const uintptr_t stride = sizeof(SeRegionGateSlot64);
    if (off % stride != 0) return 0;
    return (off / stride) < cnt;
}

static inline __attribute__((always_inline)) int se_crt_win_covers64(SeCrtWin64 *w, uint64_t addr, uint64_t len, int want_rw) {
    const unsigned n = w->n;
    for (unsigned i = 0u; i < n; ++i) {
        const uint64_t lo = w->lo[i], sz = w->size[i];
        if (addr >= lo && len <= sz && addr - lo <= sz - len) {
            if (!want_rw || ((w->rw_mask >> i) & 1u)) {
                /* Wave 56 (dd24): MRU promote to slot 0 so stack/TEB hit on iteration 0! */
                if (__builtin_expect(i > 1u, 0)) {
                    const uint64_t tlo = w->lo[0], tsz = w->size[0];
                    w->lo[0] = lo; w->size[0] = sz;
                    w->lo[i] = tlo; w->size[i] = tsz;
                    const uint32_t b0 = w->rw_mask & 1u, bi = (w->rw_mask >> i) & 1u;
                    if (b0 != bi) w->rw_mask ^= (1u | (1u << i));
                }
                return 1;
            }
        }
    }
    return 0;
}

__attribute__((noinline, cold)) static void se_crt_win_learn_one64(SeCpu *c, uint64_t addr, uint64_t len, int want_rw) {
    if (!len || !c || c->error || se_shadow_platform64(c)) return;
    pthread_rwlock_t *const g = c->region_gate;
    if (!se_crt_gate_ok64(g)) return;
    pthread_rwlock_rdlock(g);
    const unsigned long long ep = __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED);
    const size_t count = c->region_count_shared ? *c->region_count_shared : c->region_count;
    const SeRegion *const regions = c->regions;
    size_t hit = count;
    for (size_t i = 0; i < count; ++i) {
        const SeRegion *r = &regions[i];
        if (addr >= r->base && len <= r->size && addr - r->base <= r->size - len &&
            r->data == (uint8_t *)(uintptr_t)r->base && (!want_rw || r->writable)) {
            hit = i;
            break;
        }
    }
    int ok = 0;
    uint64_t lo = 0, sz = 0;
    int is_rw = 0;
    if (hit < count) {
        lo = regions[hit].base;
        sz = regions[hit].size;
        is_rw = regions[hit].writable != 0;
        if (sz && lo + sz > lo) {
            ok = 1;
            const uint64_t hi = lo + sz;
            for (size_t i = 0; i < count; ++i) {
                const SeRegion *r = &regions[i];
                if (r->size && r->base < hi && lo < r->base + r->size &&
                    r->data != (uint8_t *)(uintptr_t)r->base) { ok = 0; break; }
            }
        }
    }
    pthread_rwlock_unlock(g);
    if (!ok) return;
    SeCrtWin64 *const w = &se_crt_win64;
    if (w->c != c || w->gate != g || w->ep != ep) {
        w->c = c; w->gate = g; w->ep = ep; w->n = 0u; w->next = 0u; w->rw_mask = 0u;
    }
    for (unsigned k = 0u; k < w->n; ++k) {
        if (w->lo[k] == lo && w->size[k] == sz) {
            if (is_rw) w->rw_mask |= (1u << k); else w->rw_mask &= ~(1u << k);
            return;
        }
    }
    const unsigned k = w->n < SE_CRT_WIN_MAX64 ? w->n++ : (w->next++ % SE_CRT_WIN_MAX64);
    w->lo[k] = lo; w->size[k] = sz;
    if (is_rw) w->rw_mask |= (1u << k); else w->rw_mask &= ~(1u << k);
}

static inline __attribute__((always_inline)) int se_crt_fast_ready_any64(SeCpu *c, SeCrtWin64 **wp) {
    if (__builtin_expect(c->error != 0 || c->platform_context != NULL || se_shadow_active64 != NULL, 0))
        return 0;
    SeCrtWin64 *const w = &se_crt_win64;
    if (__builtin_expect(w->c != c || !w->gate || w->gate != c->region_gate ||
                         w->ep != __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED), 0))
        return 0;
    *wp = w;
    return 1;
}

static inline __attribute__((always_inline)) uint8_t *se_crt_ptr_fast64(SeCpu *c, uint64_t addr, size_t n, int write) {
    SeCrtWin64 *w = NULL;
    if (__builtin_expect(n != 0 && se_crt_fast_ready_any64(c, &w) &&
                         se_crt_win_covers64(w, addr, (uint64_t)n, write), 1)) {
        return (uint8_t *)(uintptr_t)addr;
    }
    uint8_t *p = se_ptr(c, addr, n, write);
    if (p && n) se_crt_win_learn_one64(c, addr, (uint64_t)n, write);
    return p;
}

static inline __attribute__((always_inline)) int se_crt_fast_ready64(SeCpu *c, SeCrtWin64 **wp) {
    if (__builtin_expect((c->r[4] & 7u) != 0u, 0)) return 0;
    return se_crt_fast_ready_any64(c, wp);
}

static inline __attribute__((always_inline)) uint64_t se_crt_load8_fast64(SeCpu *c, uint64_t addr) {
    SeCrtWin64 *w = NULL;
    if (__builtin_expect((addr & 7u) == 0u && se_crt_fast_ready_any64(c, &w) &&
                         se_crt_win_covers64(w, addr, 8u, 0), 1)) {
        return __atomic_load_n((const uint64_t *)(uintptr_t)addr, __ATOMIC_RELAXED);
    }
    const uint64_t v = se_load(c, addr, 8);
    if (!c->error) se_crt_win_learn_one64(c, addr, 8u, 0);
    return v;
}

static inline __attribute__((always_inline)) void se_crt_store4_fast64(SeCpu *c, uint64_t addr, uint32_t val) {
    SeCrtWin64 *w = NULL;
    if (__builtin_expect((addr & 3u) == 0u && se_crt_fast_ready_any64(c, &w) &&
                         se_crt_win_covers64(w, addr, 4u, 1), 1)) {
        /* Wave 56 (dd24): skip redundant stlr when TEB LastError is already == val (e.g. TlsGetValue -> 0)! */
        if (__builtin_expect(__atomic_load_n((const uint32_t *)(uintptr_t)addr, __ATOMIC_RELAXED) == val, 1))
            return;
        __atomic_store_n((uint32_t *)(uintptr_t)addr, val, SE_CRT_WIN_STORE_ORDER64);
        return;
    }
    se_store(c, addr, val, 4);
    if (!c->error) se_crt_win_learn_one64(c, addr, 4u, 1);
}
#else
static inline uint64_t se_crt_load8_fast64(SeCpu *c, uint64_t addr) { return se_load(c, addr, 8); }
static inline void se_crt_store4_fast64(SeCpu *c, uint64_t addr, uint32_t val) { se_store(c, addr, val, 4); }
static inline uint8_t *se_crt_ptr_fast64(SeCpu *c, uint64_t addr, size_t n, int write) { return se_ptr(c, addr, n, write); }
#endif
#endif
