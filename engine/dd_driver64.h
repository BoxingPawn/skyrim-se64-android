/* R21 se64-d3ddirect (dd) + se64-d3ddirect2 (dd2) + se64-ddcls3 (dd3): DRIVER LANE of the direct D3D11 call path
 * (bridge side: d3d11/dd64.h + dd64.hpp). Included by the derived driver text (d3ddirect/dd_driver_patch64.py)
 * right after se64_ntbridge_call64; se64_nt_bridge_entry64's CALL form asks this lane first.
 *
 * dd3 extensions over dd2:
 *   - Resolves se_d3d11_dd_serve2_64 (fail-closed against older bridges with the 4-window SeDdWin64 layout).
 *   - 8 identity windows (1 stack RW + 7 learned), with per-window rw_mask maintained on fill, learn, and
 *     epoch-bump revalidation (a learned window that becomes read-only loses its rw_mask bit immediately).
 *   - Covers cls-3 Map (14) and Unmap (15) in addition to 38 cls-1 slots (setters, draws, OM, RS viewports/scissors):
 *       * Unmap (SE64_DD_OK_UNMAP): checks child_observed_find_tf64 under bridge_lock, updates unmap_fast++.
 *       * Map fast (SE64_DD_OK_MAP): updates map_fast++.
 *       * Map parked (SE64_DD_PARK): cold se64_dd_park_complete64 re-takes turn if burst, calls
 *         se_d3d11_tf_map_complete64 under bridge_lock, updates map_slow++, learns newly published chunk.
 *   - Opt-out of cls-3 only via env SE64_DD_CLS3=0 or run-dir file se64.ddcls3off (for same-session live A/B
 *     between dd2 cls-1-only and dd3 cls-1+cls-3). Switch se64.d3ddirect remains default OFF. */
#ifndef SE64_DD_DRIVER64_H
#define SE64_DD_DRIVER64_H
#include <dlfcn.h>
#include "d3d11/dd64.h"
typedef int (*SeDdServeFn64)(SeCpu *, SeD3D11GuestProvider *, uint64_t, SeDdWin64 *);
typedef int (*SeDdServeFn3_64)(SeD3D11GuestProvider *, SeCpu *, unsigned, SeDdWin64 *);
typedef int (*SeDdServeBatchFn64)(SeD3D11GuestProvider *, SeCpu *, SeDdWin64 *);
static SeDdServeFn64 se64_dd_fn64 __attribute__((aligned(64)));     /* legacy bridge lane (dlsym once), NULL = bridge without it -> lane off */
static SeDdServeFn3_64 se64_dd_fn3_64; /* Wave 11 direct pre-decoded slot lane (tail calls + fallback) */
static SeDdServeFn3_64 se64_dd_fn4_64; /* Wave 20 zero-ret-slot CALL-form lane (0 [rsp-8] push/span/pop) */
static SeDdServeBatchFn64 se64_dd_fnb_64; /* Wave 51 dedicated zero-wrapper direct batch lane */
static int se64_dd_state64 = -1;     /* -1 unknown, 0 off, 1 on (relaxed: a stale value only delays the toggle) */
static int se64_dd_cls3_on64 = 1;    /* 1 = cls-3 Map/Unmap enabled inside dd, 0 = cls-1 only (se64.ddcls3off) */
static int se64_dd_resolved64;
#define SE64_DD_LEARNED64 7u
_Static_assert(SE64_DD_LEARNED64 + 1 <= SE64_DD_WINDOWS64, "stack window + learned windows fit the lane's window set");
/* why the lane ran the old bracket (one counter per early-fallback condition, first failing one wins) */
enum {
    SE64_DD_W_ERROR, SE64_DD_W_DISPATCH, SE64_DD_W_DEPTH, SE64_DD_W_OVERFLOW, SE64_DD_W_CAP, SE64_DD_W_NOTURN,
    SE64_DD_W_TFOFF, SE64_DD_W_ROUTEFAST, SE64_DD_W_NEST, SE64_DD_W_UNHELD, SE64_DD_W_NTACTIVE, SE64_DD_W_IMPORT,
    SE64_DD_W_NTDIAG, SE64_DD_W_HOOKS, SE64_DD_W_FN, SE64_DD_W_ALIGN, SE64_DD_W_ARMED, SE64_DD_W_OBSERVED,
    SE64_DD_W_BPOFF, SE64_DD_W_GATE, SE64_DD_W_BACKOFF, SE64_DD_W_FILL, SE64_DD_W_WAITERS, SE64_DD_W_OTHER,
    SE64_DD_WHY64
};
static const char se64_dd_why_name64[SE64_DD_WHY64][8] = {
    "err", "disp", "depth", "ovf", "cap", "noturn", "tfoff", "rf", "nest", "unheld", "ntact", "import",
    "ntdiag", "hooks", "fn", "align", "armed", "obs", "bpoff", "gate", "backoff", "fill", "waiters", "other"};
typedef struct SeDdTls64 {
    SeCpu *c; unsigned long long ep;  /* every window below is valid for c at registry write epoch ep (c NULL = none) */
    uint64_t slo, sspan;              /* stack window: push slot a covered iff a - slo <= sspan (= w.size[0] - 8) */
    unsigned nl, next, backoff, lbackoff, poll; /* backoff: stack fills, lbackoff: learns (after a refusal) */
    SeDdWin64 w;                      /* [0] = stack window (rw), [1..nl] learned (w.n = 1 + nl per call) */
    size_t idx[SE64_DD_WINDOWS64];    /* descriptor index of each window at its last validation */
    unsigned long long served, held, declines, misses, fills, refused, revals, sfills, polls;
    unsigned long long maps, unmaps, parks;
    unsigned long long why[SE64_DD_WHY64];
    unsigned long long tails, batches, batch_ops;
} SeDdTls64;
/* Wave 51 (dd22): 2-instruction fast path when c->platform_context==NULL && se_shadow_active64==NULL
 * (fixes Wave 48 bug where d->plat!=NULL was always false on Android when c->platform_context==NULL!). */
static inline __attribute__((always_inline)) int se64_dd_obs_fast64(SeCpu *c) {
    if (__builtin_expect(c->platform_context == NULL && se_shadow_active64 == NULL, 1)) return 0;
    return se64_brpush_observed64(c);
}
/* local-exec: the driver is linked -pie (its TLS accesses are already relaxed to LE by the linker); this only
 * drops the two relaxation nops of the TLSDESC sequence for the lane's own block */
static __thread SeDdTls64 se64_dd_tls64 __attribute__((tls_model("local-exec")));
static unsigned long long se64_dd_g_served64, se64_dd_g_held64, se64_dd_g_declines64, se64_dd_g_misses64, se64_dd_g_fills64,
    se64_dd_g_refused64, se64_dd_g_revals64, se64_dd_g_sfills64, se64_dd_g_maps64, se64_dd_g_unmaps64, se64_dd_g_parks64,
    se64_dd_g_tails64, se64_dd_g_batches64, se64_dd_g_batch_ops64, se64_dd_g_why64[SE64_DD_WHY64];
static int se64_dd_switch_file64(const char *leaf) {
    static const char *const names[2] = {"SE64_LIVECTL_FILE", "SE64_LIVECTL_FILE_ALT"};
    const size_t ln = strlen(leaf);
    if (ln > 31) return 0;
    for (unsigned i = 0; i < 2; ++i) {
        const char *p = getenv(names[i]); size_t n = p ? strlen(p) : 0;
        if (n < 8 || n > 480 || strcmp(p + n - 8, "se64.ctl")) continue;
        char path[512]; memcpy(path, p, n - 8); memcpy(path + n - 8, leaf, ln + 1);
        if (!access(path, R_OK)) return 1;
    }
    return 0;
}
static int se64_dd_probe64(void) {
    const char *e = getenv("SE64_D3DDIRECT");
    if (e && e[0] == '1' && !e[1]) return 1;
    if (e && e[0] == '0' && !e[1]) return 0;
    return se64_dd_switch_file64("se64.d3ddirect");
}
static int se64_dd_probe_cls3_64(void) {
    const char *e = getenv("SE64_DD_CLS3");
    if (e && e[0] == '0' && !e[1]) return 0;
    if (e && e[0] == '1' && !e[1]) return 1;
    return se64_dd_switch_file64("se64.ddcls3off") ? 0 : 1;
}
__attribute__((noinline, cold)) static void se64_dd_fold64(SeDdTls64 *d) {
    __atomic_fetch_add(&se64_dd_g_served64, d->served, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_held64, d->held, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_declines64, d->declines, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_misses64, d->misses, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_fills64, d->fills, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_refused64, d->refused, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_revals64, d->revals, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_sfills64, d->sfills, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_maps64, d->maps, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_unmaps64, d->unmaps, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_parks64, d->parks, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_tails64, d->tails, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_batches64, d->batches, __ATOMIC_RELAXED);
    __atomic_fetch_add(&se64_dd_g_batch_ops64, d->batch_ops, __ATOMIC_RELAXED);
    for (unsigned i = 0; i < SE64_DD_WHY64; ++i)
        if (d->why[i]) { __atomic_fetch_add(&se64_dd_g_why64[i], d->why[i], __ATOMIC_RELAXED); d->why[i] = 0; }
    d->served = d->held = d->declines = d->misses = d->fills = d->refused = d->revals = d->sfills = 0;
    d->maps = d->unmaps = d->parks = d->tails = d->batches = d->batch_ops = 0;
}
__attribute__((noinline, cold)) static void se64_dd_status64(void) {
    char line[1024]; int n = snprintf(line, sizeof line,
        "nt64 d3ddirect served=%llu tails=%llu batches=%llu batch_ops=%llu declines=%llu misses=%llu fills=%llu refused=%llu held=%llu revals=%llu sfills=%llu maps=%llu unmaps=%llu parks=%llu why:",
        (unsigned long long)__atomic_load_n(&se64_dd_g_served64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_tails64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_batches64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_batch_ops64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_declines64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_misses64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_fills64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_refused64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_held64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_revals64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_sfills64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_maps64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_unmaps64, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&se64_dd_g_parks64, __ATOMIC_RELAXED));
    for (unsigned i = 0; i < SE64_DD_WHY64 && n > 0 && (size_t)n < sizeof line - 32; ++i)
        n += snprintf(line + n, sizeof line - (size_t)n, " %s=%llu", se64_dd_why_name64[i],
                      (unsigned long long)__atomic_load_n(&se64_dd_g_why64[i], __ATOMIC_RELAXED));
    fprintf(stderr, "%s\n", line);
}
__attribute__((noinline, cold)) static int se64_dd_poll_slow64(int v) {
    SeDdTls64 *d = &se64_dd_tls64;
    int n = se64_dd_probe64();
    int c3 = se64_dd_probe_cls3_64();
    if (n > 0 && !__atomic_load_n(&se64_dd_resolved64, __ATOMIC_ACQUIRE)) {
        void *f = dlsym(RTLD_DEFAULT, "se_d3d11_dd_serve2_64");
        void *f3 = dlsym(RTLD_DEFAULT, "se_d3d11_dd_serve3_64");
        void *f4 = dlsym(RTLD_DEFAULT, "se_d3d11_dd_serve4_64");
        void *fb = dlsym(RTLD_DEFAULT, "se_d3d11_dd_serve_batch_64");
        if (!f || !f3 || !f4 || !fb) {
            void *h = dlopen("libse64_d3d11_guest_bridge.so", RTLD_NOW | RTLD_NOLOAD);
            if (h) {
                if (!f) f = dlsym(h, "se_d3d11_dd_serve2_64");
                if (!f3) f3 = dlsym(h, "se_d3d11_dd_serve3_64");
                if (!f4) f4 = dlsym(h, "se_d3d11_dd_serve4_64");
                if (!fb) fb = dlsym(h, "se_d3d11_dd_serve_batch_64");
                dlclose(h);
            }
        }
        __atomic_store_n(&se64_dd_fn64, (SeDdServeFn64)f, __ATOMIC_RELAXED);
        __atomic_store_n(&se64_dd_fn3_64, (SeDdServeFn3_64)f3, __ATOMIC_RELAXED);
        __atomic_store_n(&se64_dd_fn4_64, (SeDdServeFn3_64)f4, __ATOMIC_RELAXED);
        __atomic_store_n(&se64_dd_fnb_64, (SeDdServeBatchFn64)fb, __ATOMIC_RELAXED);
        __atomic_store_n(&se64_dd_resolved64, 1, __ATOMIC_RELEASE);
        fprintf(stderr, "nt64 d3ddirect bridge_lane2=%p bridge_lane3=%p bridge_lane4=%p bridge_batch=%p\n", f, f3, f4, fb);
    }
    if (n > 0 && !__atomic_load_n(&se64_dd_fn64, __ATOMIC_RELAXED)) n = 0; /* bridge without dd3 lane: stay off */
    (void)se64_brpush_on64(); /* keep se64_brpush_state64 fresh on the same 2^18 poll cadence (no per-call RMW) */
    se64_dd_fold64(d);
    if (c3 != __atomic_load_n(&se64_dd_cls3_on64, __ATOMIC_RELAXED)) {
        __atomic_store_n(&se64_dd_cls3_on64, c3, __ATOMIC_RELAXED);
        fprintf(stderr, "nt64 control d3ddirect_cls3=%d\n", c3);
    }
    if (n != v) {
        __atomic_store_n(&se64_dd_state64, n, __ATOMIC_RELAXED);
        fprintf(stderr, "nt64 control d3ddirect=%d cls3=%d (1 direct D3D11 lane, 0 old bracket)\n", n, c3);
    }
    if (n > 0 && !(++d->polls & 31u)) se64_dd_status64();
    return n;
}
static inline __attribute__((always_inline)) int se64_dd_on64(void) {
    int v = __atomic_load_n(&se64_dd_state64, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0 || !(++se64_dd_tls64.poll & ((1u << 18) - 1u)), 0)) return se64_dd_poll_slow64(v);
    return v;
}
/* covered kind-1 slot (the immediate-context bank [0x7005001000,0x7005002000), 16-byte thunks) */
static inline __attribute__((always_inline)) int se64_dd_covered64(uint64_t target) {
    const uint64_t off = target - UINT64_C(0x7005001000);
    if (off >= UINT64_C(0x1000) || (off & 15u)) return 0;
    const unsigned slot = (unsigned)(off >> 4);
    if (!se64_dd_slot_covered64(slot)) return 0;
    if (se64_dd_slot_is_cls3_64(slot) && !__atomic_load_n(&se64_dd_cls3_on64, __ATOMIC_RELAXED)) return 0;
    return 1;
}
/* The reader gate under which c's region view reads consistently AND the registry write epoch law holds
 * (see the header). *snap = 1: the snapshot view, take it with a TRY read lock. NULL = no such gate. */
static pthread_rwlock_t *se64_dd_gate64(SeCpu *c, int *snap) {
    pthread_rwlock_t *const shared = __atomic_load_n(&se_region_gates64.shared, __ATOMIC_ACQUIRE);
    if (!shared) return NULL;
    if (c->region_gate) { *snap = 0; return se64_brpush_gate_ok64(c) ? c->region_gate : NULL; }
    if (c->region_count_shared) return NULL;
    const SeExecutionTurn *const t = (const SeExecutionTurn *)c->execution_context;
    if (!t || !t->space || c->regions != t->space->regions || &t->space->regions_gate != shared) return NULL;
    *snap = 1;
    return shared;
}
static inline int se64_dd_rd_identity64(const SeRegion *r) {
    return r->size && r->base + r->size > r->base && r->data == (uint8_t *)(uintptr_t)r->base;
}
/* no region of the view that overlaps [lo,hi) is non-identity (the brpush64.h fill law) */
static int se64_dd_no_overlap64(const SeRegion *regions, size_t count, uint64_t lo, uint64_t hi) {
    for (size_t i = 0; i < count; ++i) {
        const SeRegion *r = &regions[i];
        if (r->size && r->base < hi && lo < r->base + r->size && r->data != (uint8_t *)(uintptr_t)r->base) return 0;
    }
    return 1;
}
/* Take the view's reader gate (0 ok, else the refusal reason; *backoff set after a refusal). */
static unsigned se64_dd_rdlock64(SeCpu *c, pthread_rwlock_t **gp, unsigned *backoff, int *snapp) {
    SeDdTls64 *const d = &se64_dd_tls64;
    if (*backoff) { --*backoff; return SE64_DD_W_BACKOFF; }
    int snap = 0;
    pthread_rwlock_t *const g = se64_dd_gate64(c, &snap);
    if (!g) { ++d->refused; *backoff = 4096; return SE64_DD_W_GATE; }
    if (snap) { if ((pthread_rwlock_tryrdlock)(g)) { ++d->refused; *backoff = 64; return SE64_DD_W_GATE; } }
    else pthread_rwlock_rdlock(g); /* driver TU: the redirected per-CPU gate reader */
    *gp = g; *snapp = snap;
    return 0;
}
/* Under the gate (epoch ep stable): revalidate this owner's learned windows by descriptor index and rebuild rw_mask. */
static void se64_dd_reval_learned64(SeCpu *c, const SeRegion *regions, size_t count) {
    SeDdTls64 *const d = &se64_dd_tls64;
    unsigned k2 = 0;
    uint32_t rwm = d->w.rw_mask & 1u;
    for (unsigned k = 0; k < d->nl; ++k) {
        const size_t i = d->idx[1 + k];
        if (i < count && regions[i].base == d->w.lo[1 + k] && regions[i].size == d->w.size[1 + k] && se64_dd_rd_identity64(&regions[i])) {
            d->w.lo[1 + k2] = d->w.lo[1 + k]; d->w.size[1 + k2] = d->w.size[1 + k]; d->idx[1 + k2] = i;
            if (regions[i].writable) rwm |= (1u << (1u + k2));
            ++k2;
        }
    }
    (void)c;
    d->w.rw_mask = rwm;
    d->nl = k2; d->next = 0;
}
/* Stack window miss (owner, epoch or span): (re)build every window for (c, current epoch) and cover slot a.
 * 0 = covered now; else the reason (the caller runs the old bracket). */
__attribute__((noinline, cold)) static unsigned se64_dd_fix64(SeCpu *c, uint64_t a) {
    SeDdTls64 *const d = &se64_dd_tls64;
    if (!__atomic_load_n(&se64_dd_fn64, __ATOMIC_RELAXED) || !child_d3d11) return SE64_DD_W_FN;
    if (a & 7) return SE64_DD_W_ALIGN;
    if (!__atomic_load_n(&se64_nt_armed64, __ATOMIC_RELAXED)) return SE64_DD_W_ARMED;
    if (se64_brpush_observed64(c)) return SE64_DD_W_OBSERVED;
    if (se64_brpush_on64() <= 0) return SE64_DD_W_BPOFF;
    if (d->c == c && d->ep == __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED) && a - d->slo <= d->sspan) return 0;
    pthread_rwlock_t *g = NULL; int snap = 0;
    const unsigned w = se64_dd_rdlock64(c, &g, &d->backoff, &snap);
    if (w) return w;
    const unsigned long long ep = __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED); /* stable under the gate */
    const size_t count = c->region_count_shared ? *c->region_count_shared : c->region_count;
    const SeRegion *const regions = c->regions;
    if (d->c != c) { d->nl = 0; d->next = 0; d->w.rw_mask = 0; }
    else if (d->ep != ep) se64_dd_reval_learned64(c, regions, count);
    size_t hit = count; int reval = 0;
    if (d->c == c) { /* O(1): the cached stack descriptor still covers a (brpush revalidate law) */
        const size_t h = d->idx[0];
        if (h < count && regions[h].base == d->slo && regions[h].size == d->sspan + 8 && se64_brpush_identity_rw64(&regions[h]) &&
            a - d->slo <= d->sspan) { hit = h; reval = 1; }
    }
    if (hit == count) {
        for (size_t i = 0; i < count; ++i) {
            const SeRegion *r = &regions[i];
            if (a >= r->base && 8 <= r->size && a - r->base <= r->size - 8 && se64_brpush_identity_rw64(r)) { hit = i; break; }
        }
        if (hit < count && !se64_dd_no_overlap64(regions, count, regions[hit].base, regions[hit].base + regions[hit].size)) hit = count;
    }
    if (hit < count) { d->slo = regions[hit].base; d->sspan = regions[hit].size - 8; d->idx[0] = hit; }
    pthread_rwlock_unlock(g);
    if (hit == count) { d->c = NULL; d->nl = 0; d->w.rw_mask = 0; ++d->refused; d->backoff = 4096; return SE64_DD_W_FILL; }
    d->w.lo[0] = d->slo; d->w.size[0] = d->sspan + 8;
    d->w.rw_mask |= 1u;
    d->w.n = 1u + d->nl;
    d->c = c; d->ep = ep;
    se_crash_note_cpu64(c);
    if (reval) ++d->revals; else ++d->fills;
    if (snap) ++d->sfills;
    return 0;
}
/* MISS: learn the identity region that contains [a,a+n) (read or writable access) for (c, epoch) under the
 * view's gate: identity (data == base) and no overlapping non-identity region -> se_ptr(c,x,m,want_rw)
 * returns (uint8_t*)x for every [x,x+m) inside it while the epoch is unchanged. */
__attribute__((noinline, cold)) static void se64_dd_learn64(SeCpu *c, uint64_t a, uint64_t n, uint32_t want_rw) {
    SeDdTls64 *d = &se64_dd_tls64;
    ++d->misses;
    if (!n || n > UINT64_C(0x10000000) || a + n < a) return;
    if (!__atomic_load_n(&se64_nt_armed64, __ATOMIC_RELAXED) || se64_brpush_observed64(c)) { ++d->refused; d->lbackoff = 4096; return; }
    pthread_rwlock_t *g = NULL; int snap = 0;
    if (se64_dd_rdlock64(c, &g, &d->lbackoff, &snap)) return;
    const unsigned long long ep = __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED);
    const size_t count = c->region_count_shared ? *c->region_count_shared : c->region_count;
    const SeRegion *regions = c->regions;
    if (d->c != c || d->ep != ep) { pthread_rwlock_unlock(g); return; } /* the stack window is stale: rebuilt by the next call */
    size_t hit = count;
    for (size_t i = 0; i < count; ++i) {
        const SeRegion *r = &regions[i];
        if (a >= r->base && n <= r->size && a - r->base <= r->size - n &&
            (want_rw ? se64_brpush_identity_rw64(r) : se64_dd_rd_identity64(r))) { hit = i; break; }
    }
    int ok = hit < count && se64_dd_no_overlap64(regions, count, regions[hit].base, regions[hit].base + regions[hit].size);
    uint64_t lo = 0, sz = 0; int is_rw = 0;
    if (ok) { lo = regions[hit].base; sz = regions[hit].size; is_rw = regions[hit].writable != 0; }
    pthread_rwlock_unlock(g);
    if (!ok) { ++d->refused; d->lbackoff = 4096; return; }
    /* avoid duplicate learned slots for the same region (e.g. upgrading RO -> RW after an epoch change) */
    for (unsigned k = 0; k < d->nl; ++k) {
        if (d->w.lo[1 + k] == lo && d->w.size[1 + k] == sz) {
            d->idx[1 + k] = hit;
            if (is_rw) d->w.rw_mask |= (1u << (1u + k)); else d->w.rw_mask &= ~(1u << (1u + k));
            return;
        }
    }
    const unsigned k = d->nl < SE64_DD_LEARNED64 ? d->nl++ : (d->next++ % SE64_DD_LEARNED64);
    d->w.lo[1 + k] = lo; d->w.size[1 + k] = sz; d->idx[1 + k] = hit;
    d->w.n = 1u + d->nl;
    if (is_rw) d->w.rw_mask |= (1u << (1u + k)); else d->w.rw_mask &= ~(1u << (1u + k));
    ++d->fills;
    if (snap) ++d->sfills;
}
/* the old CALL bracket, out of line (the lane's fallback; polls se64_dd_on64 when state <= 0 so live 0->1 works) */
__attribute__((noinline)) static int se64_dd_old_call64(SeCpu *c, uint64_t target, uint64_t resume) {
    if (__builtin_expect(__atomic_load_n(&se64_dd_state64, __ATOMIC_RELAXED) <= 0, 0)) (void)se64_dd_on64();
    return se64_ntbridge_call64(c, target, resume);
}
__attribute__((noinline, cold)) static int se64_dd_fall64(SeCpu *c, uint64_t target, uint64_t resume, unsigned why) {
    ++se64_dd_tls64.why[why];
    return se64_dd_old_call64(c, target, resume);
}
/* reason of a failed state precondition (re-evaluated cold, same order as the hot tests) */
__attribute__((noinline, cold)) static int se64_dd_why_call64(SeCpu *c, uint64_t target, uint64_t resume) {
    const SeExecutionTurn *const t = (const SeExecutionTurn *)c->execution_context;
    unsigned w = SE64_DD_W_OTHER;
    if (c->error) w = SE64_DD_W_ERROR;
    else if (!c->dispatch) w = SE64_DD_W_DISPATCH;
    else if (c->call_depth >= c->call_limit) w = SE64_DD_W_DEPTH;
    else if (c->return_prediction_overflow) w = SE64_DD_W_OVERFLOW;
    else if (c->return_prediction_depth >= SE_RETURN_PREDICTION_CAP64) w = SE64_DD_W_CAP;
    else if (!t || !t->process) w = SE64_DD_W_NOTURN;
    else if (!__atomic_load_n(&se64_bridge_tf_enabled64, __ATOMIC_RELAXED)) w = SE64_DD_W_TFOFF;
    else if (__atomic_load_n(&se64_routefast_state64, __ATOMIC_RELAXED) <= 0) w = SE64_DD_W_ROUTEFAST;
    else if (se64_nt_callout_nest64 + 1u == 0u) w = SE64_DD_W_NEST;
    else if (!se64_bridge_burst64) {
        if (!t->held) w = SE64_DD_W_UNHELD;
        else if (!se64_nt_active64) w = SE64_DD_W_NTACTIVE;
        else if (t->import_depth) w = SE64_DD_W_IMPORT;
        else if (se_ntdiag_on()) w = SE64_DD_W_NTDIAG;
        else w = SE64_DD_W_HOOKS;
    }
    return se64_dd_fall64(c, target, resume, w);
}
__attribute__((noinline, cold)) static int se64_dd_mismatch64(SeCpu *c, uint64_t target, uint64_t resume, uint64_t rsp) {
    /* = the old bracket after a served call whose pop did not land on (resume, rsp): prediction finish
     * mismatch -> clear + miss; rip != resume -> SE_TARGET (+ the ntbridge_call log). Unreachable unless
     * another thread rewrote this thread's return slot between the push and the pop. */
    const uint64_t misses = c->return_prediction_misses;
    const unsigned depth = c->return_prediction_depth;
    if (c->r[4] != rsp) { se_return_prediction_clear64(c); ++c->return_prediction_misses; }
    int rc = SE_OK;
    if (c->rip != resume) { c->error = SE_TARGET; rc = SE_TARGET; }
    if (rc) se64_ntbridge_call_log64(c, target, resume, rc, rsp, depth, misses);
    return rc;
}
/* Cold observed-mapping clear on Unmap (only called when child_observed_live64 != 0; keeps 64-entry scan & bfe poll out of hot dd_call64). */
__attribute__((noinline, cold)) static void se64_dd_unmap_obs_slow64(uint64_t tf_res) {
    const int om = child_observed_find_tf64(tf_res);
    if (__builtin_expect(om >= 0, 0)) {
        child_observed_clear_bf64(om);
        child_observed_mappings[om].guest = 0;
        child_observed_mappings[om].bytes = 0;
    }
}
/* Cold negative-rc handler (SE64_DD_MISS / SE64_DD_DECLINE) for CALL form; rsp already restored by caller. */
__attribute__((noinline, cold)) static int se64_dd_rc_neg_call64(SeCpu *c, uint64_t target, uint64_t resume, SeDdTls64 *d, int rc) {
    if (rc == SE64_DD_MISS) se64_dd_learn64(c, d->w.miss_addr, d->w.miss_n, d->w.miss_rw);
    else ++d->declines;
    return se64_dd_old_call64(c, target, resume);
}
/* Cold completion of a parked Map (SE64_DD_PARK): native Map already ran and filled d->w.carry[10].
 * Mirrors se64_bridge_tf_route_cls3_64's outcome==1 tail verbatim under the re-taken turn. */
__attribute__((noinline, cold)) static int se64_dd_park_complete64(SeCpu *c, uint64_t target, uint64_t resume,
                                                                   uint64_t rsp, int burst, unsigned bl) {
    SeDdTls64 *const d = &se64_dd_tls64;
    const unsigned nest = se64_nt_callout_nest64;
    const uint64_t misses = c->return_prediction_misses;
    const unsigned depth = c->return_prediction_depth;
    if (burst) se64_bridge_tf_batch64.enter_skips++;
    else { se64_bridge_tf_burst_len64 = bl; se64_bridge_tf_batch64.drop_keep++; ++d->held; }
    se64_nt_callout_nest64 = nest + 1u;
    ++c->call_depth;
    int rc = SE_OK;
    if (burst && se64_bridge_tf_burst_retake64(c)) {
        rc = c->error ? c->error : (c->error = SE_TARGET);
    } else {
        se64_bridge_tf_batch64.map_slow++;
        pthread_mutex_lock(&bridge_lock);
        rc = se_d3d11_tf_map_complete64(c, child_d3d11, d->w.carry);
        pthread_mutex_unlock(&bridge_lock);
        if (rc == SE_TARGET) c->rip = target;
        if (__builtin_expect(++se64_bridge_tf_batch64.calls >= 1024, 0)) se64_bridge_tf_fold64();
    }
    --c->call_depth;
    se64_nt_callout_nest64 = nest;
    se_ntdiag_callout_done64();
    if (__builtin_expect(!nest && __atomic_load_n(&se64_nt_eager64, __ATOMIC_RELAXED), 0)) (void)se64_nt_callout_leave_eager64(c);
    ++d->parks;
    ++d->served;
    if (!rc && d->w.miss_n) {
        /* Learn the newly published chunk/slice window so future Maps hit fast. */
        const uint64_t ma = d->w.miss_addr; const uint32_t mn = d->w.miss_n; const uint32_t mrw = d->w.miss_rw;
        d->w.miss_n = 0;
        if (d->c == c && d->ep == __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED))
            se64_dd_learn64(c, ma, mn, mrw);
    }
    if (!rc) {
        if (__builtin_expect(c->rip != resume || c->r[4] != rsp, 0)) return se64_dd_mismatch64(c, target, resume, rsp);
        return SE_OK;
    }
    if (c->r[4] != rsp) { se_return_prediction_clear64(c); ++c->return_prediction_misses; }
    se64_ntbridge_call_log64(c, target, resume, rc, rsp, depth, misses);
    return rc;
}
/* Wave 22: cold legacy CALL-form bridge invocation (fn3/fn when bridge lacks se_d3d11_dd_serve4_64). */
__attribute__((noinline, cold))
static int se64_dd_invoke_legacy64(SeCpu *c, SeD3D11GuestProvider *p, uint64_t target,
                                   uint64_t resume, uint64_t a, SeDdTls64 *d) {
    const SeDdServeFn3_64 fn3 = __atomic_load_n(&se64_dd_fn3_64, __ATOMIC_RELAXED);
    const SeDdServeFn64 fn = fn3 ? NULL : __atomic_load_n(&se64_dd_fn64, __ATOMIC_RELAXED);
    if (!fn3 && !fn) return SE64_DD_DECLINE;
    d->w.n = 1u + d->nl;
    __atomic_store_n((uint64_t *)(uintptr_t)a, resume, __ATOMIC_RELAXED);
    c->r[4] = a;
    return fn3 ? fn3(p, c, (unsigned)((target >> 4) & 255u), &d->w)
               : fn(c, p, target, &d->w);
}
__attribute__((noinline, cold)) static void se64_dd_post_slow64(SeCpu *c, unsigned cur_nest) {
    if (__builtin_expect(se64_bridge_tf_batch64.calls >= 1024, 0)) se64_bridge_tf_fold64();
#ifdef SE64_NT_DIAG64_H
    if (__builtin_expect(__atomic_load_n(&se_ntdiag_epoch64, __ATOMIC_RELAXED) != 0u, 0)) se_ntdiag_callout_done64();
#else
    se_ntdiag_callout_done64();
#endif
    if (__builtin_expect(__atomic_load_n(&se64_nt_eager64, __ATOMIC_RELAXED) && !cur_nest, 0))
        (void)se64_nt_callout_leave_eager64(c);
}
__attribute__((noinline, cold)) static int se64_dd_call_legacy_full64(
    SeCpu *c, uint64_t target, uint64_t resume, SeExecutionTurn *t, int burst, unsigned bl) {
    SeD3D11GuestProvider *const p = child_d3d11;
    const uint64_t rsp = c->r[4];
    SeDdTls64 *const d = &se64_dd_tls64;
    if (__builtin_expect(!(++d->poll & ((1u << 18) - 1u)), 0)) {
        if (se64_dd_poll_slow64(1) <= 0) return se64_dd_old_call64(c, target, resume);
    }
    {
        const uint64_t a = rsp - 8;
        if (__builtin_expect(d->c != c || d->ep != __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED) ||
                             a - d->slo > d->sspan || (a & 7) ||
                             (!__atomic_load_n(&se64_dd_fn3_64, __ATOMIC_RELAXED) && !__atomic_load_n(&se64_dd_fn64, __ATOMIC_RELAXED)) ||
                             !p || !__atomic_load_n(&se64_nt_armed64, __ATOMIC_RELAXED) ||
                             __atomic_load_n(&se64_brpush_state64, __ATOMIC_RELAXED) <= 0 || se64_dd_obs_fast64(c), 0)) {
            const unsigned w = se64_dd_fix64(c, a);
            if (w) return se64_dd_fall64(c, target, resume, w);
        }
    }
    se_crash_note_cpu64(c);
    if (!burst && bl >= 2u && __builtin_expect(__atomic_load_n(&t->process->waiters, __ATOMIC_RELAXED) != 0, 0))
        return se64_dd_fall64(c, target, resume, SE64_DD_W_WAITERS);
#ifdef SE64_BRLOCK64_H
    const int br_fast = se64_brlock_lock_fast_flag64(&se64_brlock64, &bridge_lock);
#else
    pthread_mutex_lock(&bridge_lock);
#endif
    const int rc = se64_dd_invoke_legacy64(c, p, target, resume, rsp - 8, d);
    if (__builtin_expect(__atomic_load_n(&child_observed_live64, __ATOMIC_RELAXED) != 0u && rc == SE64_DD_OK_UNMAP, 0)) {
        const uint64_t tf_res = c->r[2];
        if (tf_res) se64_dd_unmap_obs_slow64(tf_res);
    }
#ifdef SE64_BRLOCK64_H
    se64_brlock_unlock_fast_flag64(&se64_brlock64, &bridge_lock, br_fast);
#else
    pthread_mutex_unlock(&bridge_lock);
#endif
    if (__builtin_expect(rc != 0, 0)) {
        if (__builtin_expect(rc < 0, 0)) {
            c->r[4] = rsp;
            return se64_dd_rc_neg_call64(c, target, resume, d, rc);
        }
        if (__builtin_expect(rc == SE64_DD_PARK, 0))
            return se64_dd_park_complete64(c, target, resume, rsp, burst, bl);
        if (rc == SE64_DD_OK_UNMAP) { se64_bridge_tf_batch64.unmap_fast++; ++d->unmaps; }
        else if (rc == SE64_DD_OK_MAP) { se64_bridge_tf_batch64.map_fast++; ++d->maps; }
    }
    if (burst) se64_bridge_tf_batch64.enter_skips++;
    else { se64_bridge_tf_burst_len64 = bl; se64_bridge_tf_batch64.drop_keep++; ++d->held; }
    if (__builtin_expect(++se64_bridge_tf_batch64.calls >= 1024, 0)) se64_bridge_tf_fold64();
#ifdef SE64_NT_DIAG64_H
    if (__builtin_expect(__atomic_load_n(&se_ntdiag_epoch64, __ATOMIC_RELAXED) != 0u, 0)) se_ntdiag_callout_done64();
#else
    se_ntdiag_callout_done64();
#endif
    if (__builtin_expect(__atomic_load_n(&se64_nt_eager64, __ATOMIC_RELAXED) && !se64_nt_callout_nest64, 0)) (void)se64_nt_callout_leave_eager64(c);
    ++d->served;
    if (__builtin_expect(c->rip != resume || c->r[4] != rsp, 0)) return se64_dd_mismatch64(c, target, resume, rsp);
    return SE_OK;
}
__attribute__((noinline)) static int se64_dd_call64(SeCpu *c, uint64_t target, uint64_t resume) {
    SeExecutionTurn *const t = (SeExecutionTurn *)c->execution_context;
    const uint32_t bad_cpu = (uint32_t)(c->error != 0) | (uint32_t)(c->dispatch == NULL) |
                             (uint32_t)(c->call_depth >= c->call_limit) |
                             (uint32_t)(c->return_prediction_overflow != 0) |
                             (uint32_t)(c->return_prediction_depth >= SE_RETURN_PREDICTION_CAP64) |
                             (uint32_t)(t == NULL);
    const int burst = se64_bridge_burst64;
    const unsigned nest = se64_nt_callout_nest64;
    if (__builtin_expect(bad_cpu != 0u || !t->process ||
                         !__atomic_load_n(&se64_bridge_tf_enabled64, __ATOMIC_RELAXED) ||
                         __atomic_load_n(&se64_routefast_state64, __ATOMIC_RELAXED) <= 0 || nest + 1u == 0u, 0))
        return se64_dd_why_call64(c, target, resume);
    const unsigned slot = (unsigned)((target >> 4) & 255u);
    const int is_cls3 = ((slot & ~1u) == 14u);
    if (__builtin_expect(is_cls3 && (se_d3d11_pw_enabled64() || se_d3d11_lane_active64), 0))
        return se64_dd_fall64(c, target, resume, SE64_DD_W_OTHER);
    unsigned bl = 0;
    if (!burst) { /* HELD: the old enter_slow / serve tests that decide "no effect, served turn-held" */
        if (__builtin_expect(!t->held || !se64_nt_active64 || t->import_depth || se_ntdiag_on() ||
                             se64_nt_turn_acquire_fn64 != se64_nt_turn_enter_impl64 ||
                             (se64_nt_tf_held64 && se64_nt_tf_held64 != se64_nt_turn_held_impl64), 0))
            return se64_dd_why_call64(c, target, resume);
        bl = se64_bridge_tf_burst_len64 + 1u;
        if (bl >= 2u && __builtin_expect(__atomic_load_n(&t->process->waiters, __ATOMIC_RELAXED) != 0, 0))
            return se64_dd_fall64(c, target, resume, SE64_DD_W_WAITERS);
    }
    const SeDdServeFn3_64 fn4 = __atomic_load_n(&se64_dd_fn4_64, __ATOMIC_RELAXED);
    if (__builtin_expect(!fn4, 0))
        return se64_dd_call_legacy_full64(c, target, resume, t, burst, bl);
    SeD3D11GuestProvider *const p = child_d3d11;
    const uint64_t rsp = c->r[4];
    SeDdTls64 *const d = &se64_dd_tls64;
    if (__builtin_expect(!(++d->poll & ((1u << 18) - 1u)), 0)) {
        if (se64_dd_poll_slow64(1) <= 0) return se64_dd_old_call64(c, target, resume);
    }
    {
        const uint64_t a = rsp - 8;
        if (__builtin_expect(d->c != c || d->ep != __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED) ||
                             a - d->slo > d->sspan || (a & 7) || !p ||
                             !__atomic_load_n(&se64_nt_armed64, __ATOMIC_RELAXED) ||
                             __atomic_load_n(&se64_brpush_state64, __ATOMIC_RELAXED) <= 0 || se64_dd_obs_fast64(c), 0)) {
            const unsigned w = se64_dd_fix64(c, a);
            if (w) return se64_dd_fall64(c, target, resume, w);
        }
    }
#ifdef SE64_BRLOCK64_H
    const int br_fast = se64_brlock_lock_fast_flag64(&se64_brlock64, &bridge_lock);
#else
    pthread_mutex_lock(&bridge_lock);
#endif
    const int rc = fn4(p, c, slot, &d->w);
    if (__builtin_expect(__atomic_load_n(&child_observed_live64, __ATOMIC_RELAXED) != 0u && rc == SE64_DD_OK_UNMAP, 0)) {
        const uint64_t tf_res = c->r[2];
        if (tf_res) se64_dd_unmap_obs_slow64(tf_res);
    }
#ifdef SE64_BRLOCK64_H
    se64_brlock_unlock_fast_flag64(&se64_brlock64, &bridge_lock, br_fast);
#else
    pthread_mutex_unlock(&bridge_lock);
#endif
    if (__builtin_expect(rc != 0, 0)) {
        if (__builtin_expect(rc < 0, 0)) {
            c->r[4] = rsp;
            return se64_dd_rc_neg_call64(c, UINT64_C(0x7005001000) | ((uint64_t)slot << 4), resume, d, rc);
        }
        if (__builtin_expect(rc == SE64_DD_PARK, 0)) {
            const uint64_t a_park = rsp - 8;
            __atomic_store_n((uint64_t *)(uintptr_t)a_park, resume, __ATOMIC_RELAXED);
            c->r[4] = a_park;
            return se64_dd_park_complete64(c, UINT64_C(0x7005001000) | ((uint64_t)slot << 4), resume, rsp, burst, bl);
        }
        if (rc == SE64_DD_OK_UNMAP) { se64_bridge_tf_batch64.unmap_fast++; ++d->unmaps; }
        else if (rc == SE64_DD_OK_MAP) { se64_bridge_tf_batch64.map_fast++; ++d->maps; }
    }
    if (burst) se64_bridge_tf_batch64.enter_skips++;
    else { se64_bridge_tf_burst_len64 = bl; se64_bridge_tf_batch64.drop_keep++; ++d->held; }
    ++se64_bridge_tf_batch64.calls;
    ++d->served;
    if (__builtin_expect(se64_bridge_tf_batch64.calls >= 1024 ||
#ifdef SE64_NT_DIAG64_H
                         __atomic_load_n(&se_ntdiag_epoch64, __ATOMIC_RELAXED) != 0u ||
#else
                         1 ||
#endif
                         __atomic_load_n(&se64_nt_eager64, __ATOMIC_RELAXED) != 0, 0)) {
        se64_dd_post_slow64(c, se64_nt_callout_nest64);
    }
    c->rip = resume;
    return SE_OK;
}
#ifdef SE64_DD_HAVE_TAIL64
__attribute__((noinline)) static int se64_dd_old_tail64(SeCpu *c, uint64_t target, uint64_t rsp0) {
    if (__builtin_expect(__atomic_load_n(&se64_dd_state64, __ATOMIC_RELAXED) <= 0, 0)) (void)se64_dd_on64();
    return se64_ntbridge_tail64(c, target, rsp0);
}
__attribute__((noinline, cold)) static int se64_dd_fall_tail64(SeCpu *c, uint64_t target, uint64_t rsp0, unsigned why) {
    ++se64_dd_tls64.why[why];
    return se64_dd_old_tail64(c, target, rsp0);
}
__attribute__((noinline, cold)) static int se64_dd_rc_neg_tail64(SeCpu *c, uint64_t target, uint64_t rsp0, SeDdTls64 *d, int rc) {
    if (rc == SE64_DD_MISS) se64_dd_learn64(c, d->w.miss_addr, d->w.miss_n, d->w.miss_rw);
    else ++d->declines;
    return se64_dd_old_tail64(c, target, rsp0);
}
__attribute__((noinline, cold)) static int se64_dd_park_tail_complete64(SeCpu *c, uint64_t target, uint64_t ra,
                                                                        uint64_t rsp0, int burst, unsigned bl) {
    SeDdTls64 *const d = &se64_dd_tls64;
    const unsigned nest = se64_nt_callout_nest64;
    const uint64_t misses = c->return_prediction_misses;
    if (burst) se64_bridge_tf_batch64.enter_skips++;
    else { se64_bridge_tf_burst_len64 = bl; se64_bridge_tf_batch64.drop_keep++; ++d->held; }
    se64_nt_callout_nest64 = nest + 1u;
    int rc = SE_OK;
    if (burst && se64_bridge_tf_burst_retake64(c)) {
        rc = c->error ? c->error : (c->error = SE_TARGET);
    } else {
        se64_bridge_tf_batch64.map_slow++;
        pthread_mutex_lock(&bridge_lock);
        rc = se_d3d11_tf_map_complete64(c, child_d3d11, d->w.carry);
        pthread_mutex_unlock(&bridge_lock);
        if (rc == SE_TARGET) c->rip = target;
        if (__builtin_expect(++se64_bridge_tf_batch64.calls >= 1024, 0)) se64_bridge_tf_fold64();
    }
    se64_nt_callout_nest64 = nest;
    se_ntdiag_callout_done64();
    if (__builtin_expect(!nest && __atomic_load_n(&se64_nt_eager64, __ATOMIC_RELAXED), 0)) (void)se64_nt_callout_leave_eager64(c);
    ++d->parks;
    ++d->served;
    ++d->tails;
    if (!rc && d->w.miss_n) {
        const uint64_t ma = d->w.miss_addr; const uint32_t mn = d->w.miss_n; const uint32_t mrw = d->w.miss_rw;
        d->w.miss_n = 0;
        if (d->c == c && d->ep == __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED))
            se64_dd_learn64(c, ma, mn, mrw);
    }
    if (c->r[4] != rsp0 + 8u) { se_return_prediction_clear64(c); ++c->return_prediction_misses; }
    if (__builtin_expect(rc != 0, 0)) {
        se64_ntbridge_tail_log64(c, target, ra, rsp0, rc, misses);
        c->error = rc;
        return rc;
    }
    return SE_OK;
}
/* Wave 22: cold legacy TAIL-form bridge invocation (fn when bridge lacks se_d3d11_dd_serve3_64). */
__attribute__((noinline, cold))
static int se64_dd_invoke_tail_legacy64(SeCpu *c, SeD3D11GuestProvider *p, uint64_t target, SeDdTls64 *d) {
    const SeDdServeFn64 fn = __atomic_load_n(&se64_dd_fn64, __ATOMIC_RELAXED);
    if (!fn) return SE64_DD_DECLINE;
    d->w.n = 1u + d->nl;
    return fn(c, p, target, &d->w);
}
/* Tail-call form (resume == 0): return address ra is already at [rsp0] == [c->r[4]]. */
__attribute__((noinline)) static int se64_dd_tail64(SeCpu *c, uint64_t target, uint64_t rsp0) {
    SeExecutionTurn *const t = (SeExecutionTurn *)c->execution_context;
    const int burst = se64_bridge_burst64;
    const unsigned nest = se64_nt_callout_nest64;
    if (__builtin_expect(c->error || !c->dispatch || c->r[4] != rsp0 || c->return_prediction_overflow ||
                         c->return_prediction_depth >= SE_RETURN_PREDICTION_CAP64 || !t || !t->process ||
                         !__atomic_load_n(&se64_bridge_tf_enabled64, __ATOMIC_RELAXED) ||
                         __atomic_load_n(&se64_routefast_state64, __ATOMIC_RELAXED) <= 0 || nest + 1u == 0u, 0))
        return se64_dd_fall_tail64(c, target, rsp0, SE64_DD_W_OTHER);
    const unsigned slot = (unsigned)((target >> 4) & 255u);
    const int is_cls3 = ((slot & ~1u) == 14u);
    if (__builtin_expect(is_cls3 && (se_d3d11_pw_enabled64() || se_d3d11_lane_active64), 0))
        return se64_dd_fall_tail64(c, target, rsp0, SE64_DD_W_OTHER);
    unsigned bl = 0;
    if (!burst) {
        if (__builtin_expect(!t->held || !se64_nt_active64 || t->import_depth || se_ntdiag_on() ||
                             se64_nt_turn_acquire_fn64 != se64_nt_turn_enter_impl64 ||
                             (se64_nt_tf_held64 && se64_nt_tf_held64 != se64_nt_turn_held_impl64), 0))
            return se64_dd_fall_tail64(c, target, rsp0, SE64_DD_W_OTHER);
        bl = se64_bridge_tf_burst_len64 + 1u;
    }
    const SeDdServeFn3_64 fn3 = __atomic_load_n(&se64_dd_fn3_64, __ATOMIC_RELAXED);
    SeD3D11GuestProvider *const p = child_d3d11;
    SeDdTls64 *const d = &se64_dd_tls64;
    if (__builtin_expect(!(++d->poll & ((1u << 18) - 1u)), 0)) {
        if (se64_dd_poll_slow64(1) <= 0) return se64_dd_old_tail64(c, target, rsp0);
    }
    if (__builtin_expect(d->c != c || d->ep != __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED) ||
                         rsp0 - d->slo > d->sspan || (rsp0 & 7) ||
                         (!fn3 && !__atomic_load_n(&se64_dd_fn64, __ATOMIC_RELAXED)) || !p ||
                         !__atomic_load_n(&se64_nt_armed64, __ATOMIC_RELAXED) ||
                         __atomic_load_n(&se64_brpush_state64, __ATOMIC_RELAXED) <= 0 || se64_brpush_observed64(c), 0)) {
        const unsigned w = se64_dd_fix64(c, rsp0);
        if (w) return se64_dd_fall_tail64(c, target, rsp0, w);
    }
    if (!burst && bl >= 2u && __builtin_expect(__atomic_load_n(&t->process->waiters, __ATOMIC_RELAXED) != 0, 0))
        return se64_dd_fall_tail64(c, target, rsp0, SE64_DD_W_WAITERS);
    const uint64_t ra = *(const uint64_t *)(uintptr_t)rsp0;
    se_crash_note_cpu64(c);
#ifdef SE64_BRLOCK64_H
    const int br_fast = se64_brlock_lock_fast_flag64(&se64_brlock64, &bridge_lock);
#else
    pthread_mutex_lock(&bridge_lock);
#endif
    const int rc = __builtin_expect(fn3 != NULL, 1)
        ? fn3(p, c, slot, &d->w)
        : se64_dd_invoke_tail_legacy64(c, p, target, d);
    if (__builtin_expect(rc == SE64_DD_OK_UNMAP && __atomic_load_n(&child_observed_live64, __ATOMIC_RELAXED) != 0u, 0)) {
        const uint64_t tf_res = c->r[2];
        if (tf_res) se64_dd_unmap_obs_slow64(tf_res);
    }
#ifdef SE64_BRLOCK64_H
    se64_brlock_unlock_fast_flag64(&se64_brlock64, &bridge_lock, br_fast);
#else
    pthread_mutex_unlock(&bridge_lock);
#endif
    if (__builtin_expect(rc != 0, 0)) {
        if (__builtin_expect(rc < 0, 0))
            return se64_dd_rc_neg_tail64(c, target, rsp0, d, rc);
        if (__builtin_expect(rc == SE64_DD_PARK, 0))
            return se64_dd_park_tail_complete64(c, target, ra, rsp0, burst, bl);
        if (rc == SE64_DD_OK_UNMAP) { se64_bridge_tf_batch64.unmap_fast++; ++d->unmaps; }
        else if (rc == SE64_DD_OK_MAP) { se64_bridge_tf_batch64.map_fast++; ++d->maps; }
    }
    if (burst) se64_bridge_tf_batch64.enter_skips++;
    else { se64_bridge_tf_burst_len64 = bl; se64_bridge_tf_batch64.drop_keep++; ++d->held; }
    if (__builtin_expect(++se64_bridge_tf_batch64.calls >= 1024, 0)) se64_bridge_tf_fold64();
#ifdef SE64_NT_DIAG64_H
    if (__builtin_expect(__atomic_load_n(&se_ntdiag_epoch64, __ATOMIC_RELAXED) != 0u, 0)) se_ntdiag_callout_done64();
#else
    se_ntdiag_callout_done64();
#endif
    if (__builtin_expect(__atomic_load_n(&se64_nt_eager64, __ATOMIC_RELAXED) && !se64_nt_callout_nest64, 0)) (void)se64_nt_callout_leave_eager64(c);
    ++d->served;
    ++d->tails;
    if (__builtin_expect(c->r[4] != rsp0 + 8u || c->rip != ra, 0)) { se_return_prediction_clear64(c); ++c->return_prediction_misses; }
    return SE_OK;
}
#endif
__attribute__((noinline, cold)) static int se64_dd_batch_fix_slow64(SeCpu *c, SeDdTls64 *d, uint64_t bva, uint64_t bsz) {
    if (se64_dd_fix64(c, bva) != 0u) return 0;
    const uint64_t ssz2 = d->sspan + 8u;
    return !(bva < d->slo || bsz > ssz2 || (bva - d->slo) > (ssz2 - bsz));
}
/* Wave 39+48+49 (dd17+dd20+dd21): Fused multi-call direct D3D11 batching (1 brlock + 1 bridge call for 2..24 ops).
 * Strictly fail-closed: on any precondition decline, sets c->r[0]=0, c->rip=resume, returns SE_OK.
 * Wave 49: outline batch_fix_slow64 + check waiters before fix/poll so t/bva/bsz/nops are dead across fn4! */
__attribute__((noinline)) static int se64_dd_batch_call64(SeCpu *c, uint64_t resume) {
    SeExecutionTurn *const t = (SeExecutionTurn *)c->execution_context;
    const uint32_t nops = (uint32_t)c->r[8];
    const uint64_t bva = c->r[2];
    const uint32_t bad_cpu = (uint32_t)(c->error != 0) | (uint32_t)(c->dispatch == NULL) |
                             (uint32_t)(c->call_depth >= c->call_limit) |
                             (uint32_t)(c->return_prediction_overflow != 0) |
                             (uint32_t)(c->return_prediction_depth >= SE_RETURN_PREDICTION_CAP64) |
                             (uint32_t)(t == NULL) | (uint32_t)(nops - 1u >= SE64_DD_BATCH_MAX_OPS) |
                             (uint32_t)(bva == 0u) | (uint32_t)((bva & 7u) != 0u);
    if (__builtin_expect(bad_cpu != 0u || t->process == NULL ||
                         __atomic_load_n(&se64_bridge_tf_enabled64, __ATOMIC_RELAXED) == 0 ||
                         __atomic_load_n(&se64_routefast_state64, __ATOMIC_RELAXED) <= 0 ||
                         se64_nt_callout_nest64 + 1u == 0u ||
                         __atomic_load_n(&se64_dd_cls3_on64, __ATOMIC_RELAXED) == 0 ||
                         se_d3d11_pw_enabled64() || se_d3d11_lane_active64 ||
                         __atomic_load_n(&child_observed_live64, __ATOMIC_RELAXED) != 0u, 0)) {
        c->r[0] = 0; c->rip = resume; return SE_OK;
    }
    const int is_burst = se64_bridge_burst64;
    unsigned blen = 0;
    if (!is_burst) {
        if (__builtin_expect(t->held == 0 || se64_nt_active64 == 0 || t->import_depth != 0 || se_ntdiag_on() ||
                             se64_nt_turn_acquire_fn64 != se64_nt_turn_enter_impl64 ||
                             (se64_nt_tf_held64 != NULL && se64_nt_tf_held64 != se64_nt_turn_held_impl64), 0)) {
            c->r[0] = 0; c->rip = resume; return SE_OK;
        }
        blen = se64_bridge_tf_burst_len64 + 1u;
        if (blen >= 2u && __builtin_expect(__atomic_load_n(&t->process->waiters, __ATOMIC_RELAXED) != 0, 0)) {
            c->r[0] = 0; c->rip = resume; return SE_OK;
        }
    }
    const SeDdServeBatchFn64 fnb = __atomic_load_n(&se64_dd_fnb_64, __ATOMIC_RELAXED);
    const SeDdServeFn3_64 fn4 = __builtin_expect(fnb != NULL, 1) ? NULL : __atomic_load_n(&se64_dd_fn4_64, __ATOMIC_RELAXED);
    SeD3D11GuestProvider *const prov = child_d3d11;
    SeDdTls64 *const d = &se64_dd_tls64;
    if (__builtin_expect((fnb == NULL && fn4 == NULL) || prov == NULL, 0)) {
        c->r[0] = 0; c->rip = resume; return SE_OK;
    }
    if (__builtin_expect(!(++d->poll & ((1u << 18) - 1u)), 0)) {
        if (se64_dd_poll_slow64(1) <= 0) { c->r[0] = 0; c->rip = resume; return SE_OK; }
    }
    const uint64_t bsz = (uint64_t)nops * (uint64_t)sizeof(SeDdBatchOp64);
    const uint64_t ssz = d->sspan + 8u;
    if (__builtin_expect(d->c != c || d->ep != __atomic_load_n(&se_region_gates64.writes, __ATOMIC_RELAXED) ||
                         bva < d->slo || bsz > ssz || (bva - d->slo) > (ssz - bsz) ||
                         __atomic_load_n(&se64_nt_armed64, __ATOMIC_RELAXED) == 0 ||
                         __atomic_load_n(&se64_brpush_state64, __ATOMIC_RELAXED) <= 0 || se64_dd_obs_fast64(c), 0)) {
        if (!se64_dd_batch_fix_slow64(c, d, bva, bsz)) { c->r[0] = 0; c->rip = resume; return SE_OK; }
    }
#ifdef SE64_BRLOCK64_H
    const int br_fast = se64_brlock_lock_fast_flag64(&se64_brlock64, &bridge_lock);
#else
    pthread_mutex_lock(&bridge_lock);
#endif
    const int rc = __builtin_expect(fnb != NULL, 1) ? fnb(prov, c, &d->w) : fn4(prov, c, SE64_DD_SLOT_BATCH64, &d->w);
#ifdef SE64_BRLOCK64_H
    se64_brlock_unlock_fast_flag64(&se64_brlock64, &bridge_lock, br_fast);
#else
    pthread_mutex_unlock(&bridge_lock);
#endif
    if (__builtin_expect(rc < 0, 0)) {
        if (rc == SE64_DD_MISS) se64_dd_learn64(c, d->w.miss_addr, d->w.miss_n, d->w.miss_rw);
        c->r[0] = 0; c->rip = resume; return SE_OK;
    }
    const uint32_t done = (uint32_t)c->r[0];
    if (__builtin_expect(done > 0u, 1)) {
        const uint32_t md = (uint32_t)d->w.carry[0];
        const uint32_t ud = (uint32_t)d->w.carry[1];
        if (md) { se64_bridge_tf_batch64.map_fast += md; d->maps += md; }
        if (ud) { se64_bridge_tf_batch64.unmap_fast += ud; d->unmaps += ud; }
        if (is_burst) se64_bridge_tf_batch64.enter_skips += done;
        else { se64_bridge_tf_burst_len64 = blen; se64_bridge_tf_batch64.drop_keep += done; d->held += done; }
        se64_bridge_tf_batch64.calls += done;
        d->served += done;
        ++d->batches;
        d->batch_ops += done;
        if (__builtin_expect(se64_bridge_tf_batch64.calls >= 1024 ||
#ifdef SE64_NT_DIAG64_H
                             __atomic_load_n(&se_ntdiag_epoch64, __ATOMIC_RELAXED) != 0u ||
#else
                             1 ||
#endif
                             __atomic_load_n(&se64_nt_eager64, __ATOMIC_RELAXED) != 0, 0)) {
            se64_dd_post_slow64(c, se64_nt_callout_nest64);
        }
    }
    c->rip = resume;
    return SE_OK;
}
#endif
