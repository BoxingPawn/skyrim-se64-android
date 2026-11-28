/* R21 se64-bridgediet5 "brpush": direct identity push of the guest return address in the NT bridge-bank
 * CALL entry (se64_ntbridge_call64, routefast path).
 *
 * Problem (Odin 3 main-thread profile, nt88t2): every one of the ~48k D3D11 bridge calls per frame pushes the
 * guest return address with se_store(c,rsp-8,resume,8): a full driver se_ptr (~75 instructions: call frame,
 * region-gate owner section = STLR rd=1 -> LDAR wr store-buffer drain, hint/index lookup, observer checks,
 * STLR rd=0) in front of the one STLR that is the push. ~25 % of all driver se_ptr calls on main come from here.
 * The NT code that made the call writes the same stack with plain identity stores (sn_store), and the TAIL form
 * of this entry already reads the slot directly (*(uint64_t*)rsp0).
 *
 * Fast path (all must hold; anything else runs the unchanged se_store):
 *   - switch on (default ON; run-dir file se64.brpushoff or env SE64_BRIDGE_PUSH_CHECKED=1 = old path, re-polled
 *     every 2^18 pushes per thread);
 *   - a per-thread cache entry for THIS SeCpu built by se64_brpush_fill64 right after an exact se_store succeeded:
 *     [lo,hi) is a WRITABLE region of c's view with data == base (identity) that contains the pushed slot, and NO
 *     region of the view that overlaps [lo,hi) is non-identity, read under c->region_gate (read section);
 *   - the slot [a,a+8) lies inside [lo,hi) and is 8-aligned;
 *   - the registry write epoch (se_region_gates64.writes, bumped by EVERY full write section of the per-CPU gate set
 *     while all reader slots are excluded) is unchanged since the fill - any VirtualFree/decommit/compaction/table
 *     swap invalidates the entry; the fill refuses unless the gate set is armed for this CPU's gate;
 *   - NT still armed (an identity violation blocks NT and clears se64_nt_armed64);
 *   - no shadow memory observer/trace for c (diagnostic tools keep se_store's se_memory_observe64 call).
 * Then se_ptr(c,a,8,1) would return (uint8_t*)a (the cached region covers the slot with write permission, and every
 * region it could pick instead is identity), so se_store is exactly ONE store of the same width and memory order to
 * that address - which is what the fast path executes. Guest-visible state (memory, c->error, rsp, prediction
 * stack) is identical; only the per-thread region hint/index caches of se_ptr are not refreshed (performance hints).
 * Concurrency: the old code also stores AFTER releasing its read section (se_ptr unlocks before se_store's STLR),
 * so a writer revoking the stack region of a RUNNING thread races identically in both forms.
 * Requires (driver text): region_gates64.h (se_region_gates64, slot_of), nt_driver64.h (se64_nt_armed64),
 * runtime.h (se_store, se_shadow_platform64). */
#ifndef SE64_BRPUSH64_H
#define SE64_BRPUSH64_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__x86_64__)
#define SE_BRPUSH_STORE_ORDER64 __ATOMIC_RELAXED
#elif defined(__aarch64__) && defined(SE64_TSO_RCPC64)
#define SE_BRPUSH_STORE_ORDER64 __ATOMIC_RELEASE
#else
#define SE_BRPUSH_STORE_ORDER64 __ATOMIC_SEQ_CST
#endif /* = runtime.h SE_GUEST_STORE_ORDER (runtime.h #undefs its macros) */

static int se64_brpush_state64 = -1;           /* -1 unknown, 0 checked (old), 1 direct; relaxed */
/* one per-thread block: a single TLS base materialization on the fast path */
typedef struct SeBrPushTls64 {
    SeCpu *c;                    /* cache owner; NULL = no entry */
    uint64_t lo, span;           /* slot a is covered iff a-lo <= span (= size-8) */
    unsigned long long ep;       /* se_region_gates64.writes at the last validation */
    size_t idx;                  /* descriptor index of [lo,hi) at the last validation */
    unsigned poll, backoff;      /* switch re-poll counter; pushes left before the next fill after a refusal */
} SeBrPushTls64;
#if defined(__aarch64__) && !defined(SE64_NO_LOCAL_EXEC_TLS)
static __thread SeBrPushTls64 se64_brpush_tls64 __attribute__((tls_model("local-exec")));
#else
static __thread SeBrPushTls64 se64_brpush_tls64;
#endif
#define se64_brpush_poll64 (se64_brpush_tls64.poll)
#define se64_brpush_c64 (se64_brpush_tls64.c)
#define se64_brpush_lo64 (se64_brpush_tls64.lo)
#define se64_brpush_span64 (se64_brpush_tls64.span)
#define se64_brpush_ep64 (se64_brpush_tls64.ep)
#define se64_brpush_idx64 (se64_brpush_tls64.idx)
#define se64_brpush_backoff64 (se64_brpush_tls64.backoff)
static unsigned long long se64_brpush_fills64, se64_brpush_revals64, se64_brpush_refused64; /* diagnostics */

static int se64_brpush_probe64(void) {
    const char *e = getenv("SE64_BRIDGE_PUSH_CHECKED");
    if (e && e[0] == '1' && !e[1]) return 0;
    static const char *const names[2] = {"SE64_LIVECTL_FILE", "SE64_LIVECTL_FILE_ALT"};
    for (unsigned i = 0; i < 2; ++i) {
        const char *p = getenv(names[i]); size_t n = p ? strlen(p) : 0;
        if (n < 8 || n > 480 || strcmp(p + n - 8, "se64.ctl")) continue;
        char path[512]; memcpy(path, p, n - 8); memcpy(path + n - 8, "se64.brpushoff", 15);
        if (!access(path, R_OK)) return 0;
    }
    return 1;
}
__attribute__((noinline, cold)) static int se64_brpush_poll_slow64(int v) {
    const int n = se64_brpush_probe64();
    if (n != v) {
        __atomic_store_n(&se64_brpush_state64, n, __ATOMIC_RELAXED);
        fprintf(stderr, "nt64 control brpush=%d (1 direct identity push, 0 checked se_store)\n", n);
    }
    return n;
}
static inline __attribute__((always_inline)) int se64_brpush_on64(void) {
    int v = __atomic_load_n(&se64_brpush_state64, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0 || !(++se64_brpush_poll64 & ((1u << 18) - 1u)), 0)) return se64_brpush_poll_slow64(v);
    return v;
}
static inline __attribute__((always_inline)) int se64_brpush_observed64(SeCpu *c) {
    SeShadowPlatform64 *s = se_shadow_platform64(c);
    return s && (s->observer || s->trace);
}
/* The gate configuration the epoch is valid for: c's gate is the armed shared registry gate or one of its
 * registered per-CPU slots (every registry writer then runs the FULL write section, which bumps writes). */
static inline int se64_brpush_gate_ok64(const SeCpu *c) {
    pthread_rwlock_t *g = c->region_gate;
    pthread_rwlock_t *shared = __atomic_load_n(&se_region_gates64.shared, __ATOMIC_ACQUIRE);
    return g && shared && (g == shared || se_region_gate_slot_of64(g));
}
static inline int se64_brpush_identity_rw64(const SeRegion *r) {
    return r->writable && r->size >= 8 && r->base + r->size > r->base && r->data == (uint8_t *)(uintptr_t)r->base;
}
/* Called only right after an exact se_store(c,a,..,8) succeeded. Builds (or drops) this thread's entry. */
__attribute__((noinline, cold)) static void se64_brpush_fill64(SeCpu *c, uint64_t a) {
    if (a & 7) return; /* a misaligned slot is never served directly: keep the entry for the aligned pushes */
    se64_brpush_c64 = NULL;
    if (se64_brpush_backoff64) { --se64_brpush_backoff64; return; }
    if (!se64_brpush_gate_ok64(c) || !__atomic_load_n(&se64_nt_armed64, __ATOMIC_RELAXED) || se64_brpush_observed64(c)) {
        __atomic_add_fetch(&se64_brpush_refused64, 1, __ATOMIC_RELAXED); se64_brpush_backoff64 = 4096; return;
    }
    pthread_rwlock_t *g = c->region_gate;
    pthread_rwlock_rdlock(g); /* driver TU: the redirected per-CPU gate reader */
    const unsigned long long ep = __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED); /* stable: no writer while we read */
    const size_t count = c->region_count_shared ? *c->region_count_shared : c->region_count;
    const SeRegion *regions = c->regions;
    size_t hit = count;
    for (size_t i = 0; i < count; ++i) {
        const SeRegion *r = &regions[i];
        if (a >= r->base && 8 <= r->size && a - r->base <= r->size - 8 && se64_brpush_identity_rw64(r)) { hit = i; break; }
    }
    int ok = hit < count;
    uint64_t lo = 0, hi = 0;
    if (ok) {
        lo = regions[hit].base; hi = lo + regions[hit].size;
        for (size_t i = 0; i < count && ok; ++i) { /* every region se_ptr could choose for a covered slot is identity */
            const SeRegion *r = &regions[i];
            if (r->size && r->base < hi && lo < r->base + r->size && r->data != (uint8_t *)(uintptr_t)r->base) ok = 0;
        }
    }
    pthread_rwlock_unlock(g);
    if (!ok) { __atomic_add_fetch(&se64_brpush_refused64, 1, __ATOMIC_RELAXED); se64_brpush_backoff64 = 4096; return; }
    se64_brpush_lo64 = lo; se64_brpush_span64 = hi - lo - 8; se64_brpush_ep64 = ep; se64_brpush_idx64 = hit; se64_brpush_c64 = c;
    const unsigned long long n = __atomic_add_fetch(&se64_brpush_fills64, 1, __ATOMIC_RELAXED);
    if (n <= 8 || !(n & (n - 1)))
        fprintf(stderr, "nt64 brpush fill#%llu lo=0x%llx hi=0x%llx epoch=%llu revals=%llu refused=%llu\n", n, (unsigned long long)lo,
                (unsigned long long)hi, ep, (unsigned long long)__atomic_load_n(&se64_brpush_revals64, __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&se64_brpush_refused64, __ATOMIC_RELAXED));
}
/* Epoch moved (some registry write section ran since the last validation). Re-check THIS entry's descriptor under
 * the read section, O(1): same index, same bounds, still writable identity. NT armed means every region published
 * since is identity (a non-identity publication blocks NT), so the overlap property of the fill still holds.
 * 1 = valid again (epoch refreshed; the slot is covered NOW, exactly what se_ptr decides under the same section). */
__attribute__((noinline)) static int se64_brpush_revalidate64(SeCpu *c) {
    if (!se64_brpush_gate_ok64(c)) return 0;
    pthread_rwlock_t *g = c->region_gate;
    pthread_rwlock_rdlock(g);
    const unsigned long long ep = __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED);
    const size_t count = c->region_count_shared ? *c->region_count_shared : c->region_count;
    const size_t h = se64_brpush_idx64;
    int ok = h < count;
    if (ok) {
        const SeRegion *r = &c->regions[h];
        ok = r->base == se64_brpush_lo64 && r->size == se64_brpush_span64 + 8 && se64_brpush_identity_rw64(r);
    }
    pthread_rwlock_unlock(g);
    if (!ok) { se64_brpush_c64 = NULL; return 0; }
    se64_brpush_ep64 = ep;
    __atomic_add_fetch(&se64_brpush_revals64, 1, __ATOMIC_RELAXED);
    return 1;
}
__attribute__((noinline)) static void se64_brpush_slow64(SeCpu *c, uint64_t a, uint64_t v) {
    if (se64_brpush_c64 == c && a - se64_brpush_lo64 <= se64_brpush_span64 && !(a & 7) && se64_brpush_on64() > 0 &&
        __atomic_load_n(&se64_nt_armed64, __ATOMIC_RELAXED) && !se64_brpush_observed64(c) && se64_brpush_revalidate64(c)) {
        __atomic_store_n((uint64_t *)(uintptr_t)a, v, SE_BRPUSH_STORE_ORDER64); /* se_ptr's pointer, stored after its section */
        return;
    }
    se_store(c, a, v, 8);                       /* the exact old push */
    if (!c->error && se64_brpush_on64() > 0) se64_brpush_fill64(c, a);
}
/* Drop-in for se_store(c,a,v,8) at the bridge push site. */
static inline __attribute__((always_inline)) void se64_brpush_store64(SeCpu *c, uint64_t a, uint64_t v) {
    SeBrPushTls64 *const t = &se64_brpush_tls64;
    if (__builtin_expect(t->c == c && a - t->lo <= t->span && !(a & 7), 1) &&
        __builtin_expect(se64_brpush_on64() > 0, 1) &&
        __builtin_expect(__atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED) == t->ep, 1) &&
        __builtin_expect(__atomic_load_n(&se64_nt_armed64, __ATOMIC_RELAXED) != 0, 1) &&
        __builtin_expect(!se64_brpush_observed64(c), 1)) {
        __atomic_store_n((uint64_t *)(uintptr_t)a, v, SE_BRPUSH_STORE_ORDER64);
        return;
    }
    se64_brpush_slow64(c, a, v);
}
#endif
