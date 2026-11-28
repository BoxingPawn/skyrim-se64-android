/* R21 se64-opus-jobpath: two switch-gated, semantically exact levers on the BSJobs critical path.
 *
 * (1) `jpsem` (DEFAULT ON; token `nojpsem` in <run dir>/se64.jobwake or env SE64_JP_SEM=0 = old broadcast):
 *     targeted semaphore wake.
 *     syncfast64's ReleaseSemaphore wakes EVERY futex waiter (FUTEX_WAKE INT32_MAX) unless
 *     SE64_SYNC_WAKE_ONE; the original job publish 0x140cfaf10 calls ReleaseSemaphore(sem, 1) once per wanted
 *     worker (loop 0x140cfb332..0x140cfb34a, the runner's barrier re-publish 0x140cf9a43..0x140cf9a5d likewise),
 *     so the first call wakes all sleeping JobThreads, all but one re-sleep, and every further call of the loop
 *     issues another futex syscall although the woken threads are no longer in the kernel queue.
 *     jpsem: seq bump (SEQ_CST) as before, then FUTEX_WAKE(min(n, sleeping)) and NO syscall when sleeping == 0.
 *     `sleeping` = threads between "about to enter futex_wait" and "futex_wait returned" (maintained ALWAYS,
 *     in both modes, so a live flip can never meet an uncounted sleeper).
 *     Exactness: Win32 counting semaphores guarantee units, not which waiter runs. Zero-lost-wake proof =
 *     two SB/Dekker pairs: (a) waiter W1 waiters++ / W3 count re-check vs releaser R1 count+=n / R2 read waiters
 *     (unchanged); (b) waiter S1 sleeping++ (SEQ_CST RMW) ; kernel smp_mb ; compare *seq vs releaser R3 seq++
 *     (SEQ_CST RMW) ; R4 read sleeping (SEQ_CST). If R4 reads 0 the waiter's in-kernel compare sees the new seq
 *     -> EAGAIN -> re-check -> consume. A stale-high `sleeping` (thread already dequeued, not yet decremented)
 *     only costs a wake syscall that finds nobody; FUTEX_WAKE only wakes queued threads, and every queued
 *     thread is counted (inc before the syscall, dec after it). Units are never lost: a woken waiter that
 *     loses its unit to a fast-path consumer re-checks and re-sleeps (unit consumed by someone).
 *
 * (2) `jpwait[=<us>]` (env SE64_JP_WAIT=1): main's BSJobs wait 0x140cf90d0 spins
 *     `while (*(int64*)([b+0x18] + ([b+0x28]-1)*8) > 0) SwitchToThread();` (call 0x140cf9167, return
 *     0x140cf916d) when the calling thread has no JobThread slot (main) - ~10 % of main's time on the Odin, each
 *     iteration an NT import call + lazy-turn drop/re-take + sched_yield syscall. jpwait: a SwitchToThread whose
 *     return address is 0x140cf916d (and whose surrounding loop bytes 0x140cf9130..0x140cf9170 hash to the
 *     pinned FNV-1a-64, fail-closed, checked once) drops the lazily held turn ONCE (exactly the stt-off
 *     SwitchToThread path), waits natively until the guest's own exit condition holds (count <= 0), the batch
 *     fields [b+0x18]/[b+0x28] change, the switch goes off, or the bound elapses (default 1000 us), then
 *     re-takes/returns exactly like today (FALSE, the tf variant never invents success).
 *     ARM64 with HWCAP_EVTSTRM: LDAXR on the count + WFE (woken by the store of the job that decrements the
 *     count = cache-line write, or by the <= 100 us event stream) -> the prime core is clock-gated instead of
 *     syscall-spinning; otherwise a bounded `yield` spin. Exactness: SwitchToThread only yields; returning later
 *     is indistinguishable from being descheduled. No guest memory/register/LastError write besides the
 *     unchanged return path; the extra reads are of the exact addresses the guest loop itself reads every
 *     iteration (resolved through se_ptr while the turn is still held, c->error restored on any miss).
 *
 * Stays out of runtime.h (AOT identity). Off = exactly the previous code path (plus the always-maintained
 * `sleeping` counter pair around futex_wait). */
#ifndef SE64_JOBPATH64_H
#define SE64_JOBPATH64_H
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__aarch64__) && defined(__linux__)
#include <sys/auxv.h>
#ifndef HWCAP_EVTSTRM
#define HWCAP_EVTSTRM (1 << 2)
#endif
#endif

typedef struct {
    uint64_t sem_wakes __attribute__((aligned(64))); /* jpsem: FUTEX_WAKE syscalls issued */
    uint64_t sem_skips;   /* jpsem: syscalls skipped (registered waiters, none asleep) */
    uint64_t sem_woken;   /* jpsem: sum of wake counts requested */
    uint64_t w_calls __attribute__((aligned(64))); /* jpwait: SwitchToThread at the BSJobs site served natively */
    uint64_t w_ready;     /* count already <= 0 at entry */
    uint64_t w_cond;      /* left because count <= 0 */
    uint64_t w_change;    /* left because [b+0x18]/[b+0x28] changed */
    uint64_t w_bound;     /* left at the bound */
    uint64_t w_ns;        /* total native wait */
    uint64_t w_wfe;       /* WFE executions */
} Se64JobPathStats64;

__attribute__((weak, visibility("hidden"))) int se64_jp_sem64 = 1;        /* DEFAULT ON (exact, see above); 0 = broadcast */
__attribute__((weak, visibility("hidden"))) int se64_jp_wait64;           /* 0 = off */
__attribute__((weak, visibility("hidden"))) unsigned se64_jp_wait_us64 = 1000u;
__attribute__((weak, visibility("hidden"))) int se64_jp_bsjobs_verified64; /* 0 unknown, 1 ok, -1 mismatch */
__attribute__((weak, visibility("hidden"))) Se64JobPathStats64 se64_jp_stats64;

enum { SE64_JP_WAIT_US_MIN = 20, SE64_JP_WAIT_US_MAX = 20000, SE64_JP_WAIT_US_DEFAULT = 1000 };

static inline int se64_jp_sem_on64(void) { return __atomic_load_n(&se64_jp_sem64, __ATOMIC_RELAXED); }

static inline int se64_jp_env_on64(const char *name) {
    const char *e = getenv(name);
    return e && e[0] == '1' && !e[1];
}
static inline int se64_jp_env_off64(const char *name) {
    const char *e = getenv(name);
    return e && e[0] == '0' && !e[1];
}

/* token parsing (se64.jobwake): "jpsem" / "nojpsem", "jpwait", "jpwait=<us>"; separators blank , \t \r \n.
 * *sem: 1 = jpsem token, -1 = nojpsem token, 0 = neither. */
static inline void se64_jp_parse64(const char *s, int *sem, int *wait, unsigned *wait_us) {
    int sm = 0, wt = 0; unsigned us = SE64_JP_WAIT_US_DEFAULT;
    while (s && *s) {
        while (*s == ' ' || *s == ',' || *s == '\n' || *s == '\t' || *s == '\r') ++s;
        if (!*s) break;
        const char *b = s;
        while (*s && *s != ' ' && *s != ',' && *s != '\n' && *s != '\t' && *s != '\r') ++s;
        size_t len = (size_t)(s - b);
        if (len == 5 && !strncmp(b, "jpsem", 5)) { if (sm >= 0) sm = 1; }
        else if (len == 7 && !strncmp(b, "nojpsem", 7)) sm = -1;
        else if (len == 6 && !strncmp(b, "jpwait", 6)) wt = 1;
        else if (len > 7 && !strncmp(b, "jpwait=", 7)) {
            unsigned long v = 0; int ok = 1;
            for (const char *p = b + 7; p < s; ++p) {
                if (*p < '0' || *p > '9') { ok = 0; break; }
                if (v < 1000000ul) v = v * 10u + (unsigned long)(*p - '0');
            }
            if (ok) {
                if (v < SE64_JP_WAIT_US_MIN) v = SE64_JP_WAIT_US_MIN;
                if (v > SE64_JP_WAIT_US_MAX) v = SE64_JP_WAIT_US_MAX;
                us = (unsigned)v; wt = 1;
            }
        }
    }
    *sem = sm; *wait = wt; *wait_us = us;
}

/* live apply (called by the jobwake poller with the file text, "" when absent).
 * jpsem: DEFAULT ON; `nojpsem` token or env SE64_JP_SEM=0 turns it off (an explicit `jpsem` token wins over
 * the env). jpwait: default OFF; `jpwait[=us]` token or env SE64_JP_WAIT=1 turns it on. */
static inline void se64_jp_apply_text64(const char *text) {
    int sm, wt; unsigned us;
    se64_jp_parse64(text, &sm, &wt, &us);
    if (sm == 0) sm = se64_jp_env_off64("SE64_JP_SEM") ? 0 : 1;
    else sm = sm > 0 ? 1 : 0;
    if (!wt && se64_jp_env_on64("SE64_JP_WAIT")) wt = 1;
    int osm = __atomic_exchange_n(&se64_jp_sem64, sm, __ATOMIC_RELAXED);
    unsigned ous = __atomic_exchange_n(&se64_jp_wait_us64, us, __ATOMIC_RELAXED);
    int owt = __atomic_exchange_n(&se64_jp_wait64, wt, __ATOMIC_RELAXED);
    if (osm != sm || owt != wt || (wt && ous != us))
        fprintf(stderr, "nt64 control jobpath jpsem=%d jpwait=%d wait_us=%u\n", sm, wt, us);
}
/* 1 iff the live state differs from the no-file default (the poller then re-applies "" when the file is gone) */
static inline int se64_jp_nondefault64(void) {
    int dsm = se64_jp_env_off64("SE64_JP_SEM") ? 0 : 1, dwt = se64_jp_env_on64("SE64_JP_WAIT");
    return __atomic_load_n(&se64_jp_sem64, __ATOMIC_RELAXED) != dsm || __atomic_load_n(&se64_jp_wait64, __ATOMIC_RELAXED) != dwt;
}
static inline int se64_jp_any_on64(void) {
    return __atomic_load_n(&se64_jp_sem64, __ATOMIC_RELAXED) || __atomic_load_n(&se64_jp_wait64, __ATOMIC_RELAXED);
}
static inline void se64_jp_stats_line64(FILE *f) {
    Se64JobPathStats64 *s = &se64_jp_stats64;
    uint64_t a = __atomic_load_n(&s->sem_wakes, __ATOMIC_RELAXED), b = __atomic_load_n(&s->sem_skips, __ATOMIC_RELAXED);
    uint64_t wc = __atomic_load_n(&s->w_calls, __ATOMIC_RELAXED);
    if (!a && !b && !wc && !se64_jp_any_on64()) return;
    fprintf(f, "nt64 jobpath jpsem=%d wakes=%llu skips=%llu woken=%llu jpwait=%d calls=%llu ready=%llu cond=%llu "
               "change=%llu bound=%llu wait_ms=%.3f wfe=%llu verified=%d\n",
            __atomic_load_n(&se64_jp_sem64, __ATOMIC_RELAXED), (unsigned long long)a, (unsigned long long)b,
            (unsigned long long)__atomic_load_n(&s->sem_woken, __ATOMIC_RELAXED),
            __atomic_load_n(&se64_jp_wait64, __ATOMIC_RELAXED), (unsigned long long)wc,
            (unsigned long long)__atomic_load_n(&s->w_ready, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&s->w_cond, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&s->w_change, __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&s->w_bound, __ATOMIC_RELAXED),
            (double)__atomic_load_n(&s->w_ns, __ATOMIC_RELAXED) / 1e6,
            (unsigned long long)__atomic_load_n(&s->w_wfe, __ATOMIC_RELAXED),
            __atomic_load_n(&se64_jp_bsjobs_verified64, __ATOMIC_RELAXED));
}

/* ---------------------------------------------------------------- jpwait: native BSJobs wait */
#define SE64_JP_BSJOBS_RET64   UINT64_C(0x140cf916d)
#define SE64_JP_BSJOBS_CODE64  UINT64_C(0x140cf9130)
#define SE64_JP_BSJOBS_LEN64   64u
#ifndef SE64_JP_BSJOBS_FNV64 /* HOST contracts pin their synthetic loop bytes */
#define SE64_JP_BSJOBS_FNV64   UINT64_C(0x79959fcc2398bf58) /* FNV-1a-64 of the 64 original loop bytes */
#endif

typedef struct {
    const int64_t *cnt;       /* host view of the last group's pending count */
    const uint64_t *arr_ptr;  /* host view of [b+0x18] */
    const uint32_t *n_ptr;    /* host view of [b+0x28] */
    uint64_t arr;
    uint32_t n;
} Se64JpBsjobs64;

static inline uint64_t se64_jp_fnv64(const uint8_t *p, size_t n) {
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= UINT64_C(0x100000001b3); }
    return h;
}
static inline uint64_t se64_jp_now_ns64(void) {
#if defined(__aarch64__)
    static uint64_t freq;
    uint64_t f = __atomic_load_n(&freq, __ATOMIC_RELAXED);
    if (__builtin_expect(!f, 0)) {
        __asm__ __volatile__("mrs %0, cntfrq_el0" : "=r"(f));
        if (!f) f = 1;
        __atomic_store_n(&freq, f, __ATOMIC_RELAXED);
    }
    uint64_t cnt;
    __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(cnt));
    return (uint64_t)(((__uint128_t)cnt * UINT64_C(1000000000)) / f);
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
#endif
}
__attribute__((weak, visibility("hidden"))) int se64_jp_evtstrm_state64 = -1;
static inline int se64_jp_evtstrm64(void) {
    int v = __atomic_load_n(&se64_jp_evtstrm_state64, __ATOMIC_RELAXED);
    if (__builtin_expect(v < 0, 0)) {
#if defined(__aarch64__) && defined(__linux__)
        v = (getauxval(AT_HWCAP) & HWCAP_EVTSTRM) ? 1 : 0;
        if (se64_jp_env_on64("SE64_JP_NOWFE")) v = 0;
#else
        v = 0;
#endif
        __atomic_store_n(&se64_jp_evtstrm_state64, v, __ATOMIC_RELAXED);
        fprintf(stderr, "nt64 jobpath evtstrm=%d\n", v);
    }
    return v;
}
/* One low-power wait step on the count's cache line: returns at once if count <= 0, else WFE (woken by any
 * write to the monitored granule, the event stream, an interrupt or SEV). */
static inline void se64_jp_wfe_step64(const int64_t *p) {
#if defined(__aarch64__)
    int64_t v;
    __asm__ __volatile__("ldaxr %0, [%1]" : "=&r"(v) : "r"(p) : "memory");
    if (v <= 0) return;
    __asm__ __volatile__("wfe" ::: "memory");
#else
    (void)p;
#endif
}
static inline void se64_jp_relax64(void) {
#if defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#elif defined(__x86_64__)
    __asm__ __volatile__("pause" ::: "memory");
#else
    __asm__ __volatile__("" ::: "memory");
#endif
}

#if defined(SE64_RUNTIME_H) || defined(SE64_JOBPATH_STANDALONE)
/* Probe while the turn is still held: 1 = this SwitchToThread is the BSJobs main wait and *o is filled;
 * 0 = decline (caller runs the unchanged SwitchToThread path). Never leaves c->error changed. */
#ifdef SE64_CRT_FAST_MEM64
#define SE64_JP_PTR_RO(c, addr, n) se_crt_ptr_fast64((c), (addr), (n), 0)
#else
#define SE64_JP_PTR_RO(c, addr, n) se_ptr((c), (addr), (n), 0)
#endif
static inline int se64_jp_bsjobs_probe64(SeCpu *c, Se64JpBsjobs64 *o) {
    int saved = c->error;
    const uint8_t *sp = (const uint8_t *)SE64_JP_PTR_RO(c, c->r[4], 8);
    if (!sp) { c->error = saved; return 0; }
    uint64_t ra; memcpy(&ra, sp, 8);
    if (ra != SE64_JP_BSJOBS_RET64) return 0;
    int v = __atomic_load_n(&se64_jp_bsjobs_verified64, __ATOMIC_RELAXED);
    if (!v) {
        const uint8_t *code = (const uint8_t *)SE64_JP_PTR_RO(c, SE64_JP_BSJOBS_CODE64, SE64_JP_BSJOBS_LEN64);
        if (!code) c->error = saved;
        v = (code && se64_jp_fnv64(code, SE64_JP_BSJOBS_LEN64) == SE64_JP_BSJOBS_FNV64) ? 1 : -1;
        __atomic_store_n(&se64_jp_bsjobs_verified64, v, __ATOMIC_RELAXED);
        fprintf(stderr, "nt64 jobpath bsjobs site verified=%d\n", v);
    }
    if (v != 1) return 0;
    uint64_t b = c->r[3];
    if (b > UINT64_MAX - 0x2c || (b & 7)) return 0;
    const uint8_t *fb = (const uint8_t *)SE64_JP_PTR_RO(c, b + 0x18, 0x14);
    if (!fb) { c->error = saved; return 0; }
    const uint64_t *arr_ptr = (const uint64_t *)fb;
    const uint32_t *n_ptr = (const uint32_t *)(fb + 0x10);
    uint64_t arr = __atomic_load_n(arr_ptr, __ATOMIC_ACQUIRE);
    uint32_t n = __atomic_load_n(n_ptr, __ATOMIC_ACQUIRE);
    if (!n || (arr & 7)) return 0;
    uint64_t off = (uint64_t)(n - 1u) * 8u;
    if (arr > UINT64_MAX - off - 8) return 0;
    const uint8_t *cp = (const uint8_t *)SE64_JP_PTR_RO(c, arr + off, 8);
    if (!cp) { c->error = saved; return 0; }
    if ((uintptr_t)cp & 7) return 0;
    o->cnt = (const int64_t *)cp; o->arr_ptr = arr_ptr; o->n_ptr = n_ptr; o->arr = arr; o->n = n;
    return 1;
}
#endif

/* The native wait (turn already dropped by the caller exactly like the SwitchToThread path). Reads only. */
static inline void se64_jp_bsjobs_wait64(const Se64JpBsjobs64 *o) {
    Se64JobPathStats64 *s = &se64_jp_stats64;
    __atomic_fetch_add(&s->w_calls, 1, __ATOMIC_RELAXED);
    if (__atomic_load_n(o->cnt, __ATOMIC_ACQUIRE) <= 0) { __atomic_fetch_add(&s->w_ready, 1, __ATOMIC_RELAXED); return; }
    unsigned us = __atomic_load_n(&se64_jp_wait_us64, __ATOMIC_RELAXED);
    if (us < SE64_JP_WAIT_US_MIN) us = SE64_JP_WAIT_US_MIN;
    if (us > SE64_JP_WAIT_US_MAX) us = SE64_JP_WAIT_US_MAX;
    int wfe = se64_jp_evtstrm64();
    uint64_t t0 = se64_jp_now_ns64(), deadline = t0 + (uint64_t)us * 1000u, t = t0;
    uint64_t nwfe = 0;
    for (;;) {
#ifndef SE64_JP_MUTANT_NOCOND
        if (__atomic_load_n(o->cnt, __ATOMIC_ACQUIRE) <= 0) { __atomic_fetch_add(&s->w_cond, 1, __ATOMIC_RELAXED); break; }
#endif
        if (__atomic_load_n(o->n_ptr, __ATOMIC_ACQUIRE) != o->n || __atomic_load_n(o->arr_ptr, __ATOMIC_ACQUIRE) != o->arr) {
            __atomic_fetch_add(&s->w_change, 1, __ATOMIC_RELAXED); break;
        }
        t = se64_jp_now_ns64();
        if (t >= deadline || !__atomic_load_n(&se64_jp_wait64, __ATOMIC_RELAXED)) {
            __atomic_fetch_add(&s->w_bound, 1, __ATOMIC_RELAXED); break;
        }
        if (wfe) { se64_jp_wfe_step64(o->cnt); ++nwfe; }
        else for (int i = 0; i < 32; ++i) se64_jp_relax64();
    }
    __atomic_fetch_add(&s->w_ns, se64_jp_now_ns64() - t0, __ATOMIC_RELAXED);
    if (nwfe) __atomic_fetch_add(&s->w_wfe, nwfe, __ATOMIC_RELAXED);
}
#endif
