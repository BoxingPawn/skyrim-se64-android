/* R21 se64-opus-jobwake1: opt-in LIVE job-wait tuning + diagnostic (run-dir switch file se64.jobwake).
 *
 * Original protocol (SkyrimSE.exe, see .work/agents/se64-opus-jobwake1/RESULT.md): JobThreads (entry 0x140cf7b70) block in
 * WaitForSingleObject(sem, INFINITE) @0x140cf7bdf, run jobs (0x140cf9510); the last finisher of a batch
 * SetEvent([batch+0x68]) @0x140cf9895; main waits in 0x140cf90d0: SwitchToThread spin @0x140cf9167 while the
 * queued counter is > 0, then WaitForSingleObjectEx(event, INFINITE, FALSE) @0x140cf919c while in-flight > 0.
 * The JobThread wake (futex + Android idle-core exit, often 50-500 us) sits on main's critical path.
 *
 * Content of <run dir>/se64.jobwake (re-read every 5 s by the NT poller, like se64.mainaff):
 *   tokens separated by blanks/commas:
 *     spin=<us>   bounded spin (0..2000 us) before a semaphore/event wait really sleeps
 *     diag        per guest call site (return address) count / total / max wait time + #waits < 200 us,
 *                 printed every 60 s ("jobwake site=...")
 *     diag2       diag + the frame timeline (R21 framewait1, jobwake2_64 below): per (site, object, kind)
 *                 waits AND SetEvent calls with thread ids, begin/end offsets relative to the frame epoch
 *                 (helper "ScrapHeap JobListManager" go-wait return @0x1405fec52), named objects
 *                 ev(set,idx) / list<i> via read-only guest table lookups, JobThreads active per list.
 *   absent / unreadable / no known token -> spin 0, diag off = exactly the old code path
 *                                           (one getenv + one access() per 5 s poll).
 * Exactness: the spin only delays the moment the waiter goes to sleep. Readiness is polled under the
 * object family's own gate (no unlocked reads -> TSan clean); the real consume (count-- / auto-reset)
 * still happens in the unchanged se_sem_wait_close / se_event_operation under the gate. Only INFINITE
 * waits spin (finite timeouts keep the old path, so timeout semantics cannot shift); return codes and
 * LastError are unchanged. The spin runs with the turn already released (callers spin after leave /
 * tf block), so it never delays another guest thread's turn.
 * Stays out of runtime.h (AOT identity). */
#ifndef SE64_JOBWAKE64_H
#define SE64_JOBWAKE64_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "semaphore.h"

typedef struct { uint64_t site, count, total_ns, max_ns, short_waits, spin_hits; } SeJobwakeSite64;
enum { SE64_JOBWAKE_SITES = 256, SE64_JOBWAKE_SPIN_MAX_US = 2000, SE64_JOBWAKE_SHORT_NS = 200000 };
__attribute__((weak)) unsigned se64_jobwake_spin_us64;   /* 0 = off */
__attribute__((weak)) int se64_jobwake_diag64;           /* 0 = off */
__attribute__((weak)) SeJobwakeSite64 se64_jobwake_sites64[SE64_JOBWAKE_SITES];
__attribute__((weak)) uint64_t se64_jobwake_dropped64;

static inline uint64_t se64_jobwake_now64(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}
static inline void se64_jobwake_relax64(void) {
#if defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#elif defined(__x86_64__)
    __asm__ __volatile__("pause" ::: "memory");
#endif
}
/* parse; returns 1 if the content held at least one known token */
static inline int se64_jobwake_parse64(const char *s, unsigned *spin, int *diag) {
    unsigned sp = 0; int dg = 0, known = 0;
    while (s && *s) {
        while (*s == ' ' || *s == ',' || *s == '\n' || *s == '\t' || *s == '\r') ++s;
        if (!*s) break;
        if (!strncmp(s, "spin=", 5)) { char *e; unsigned long v = strtoul(s + 5, &e, 10);
            if (e != s + 5) { sp = v > SE64_JOBWAKE_SPIN_MAX_US ? SE64_JOBWAKE_SPIN_MAX_US : (unsigned)v; known = 1; } s = e; }
        else if (!strncmp(s, "diag2", 5)) { dg = 2; known = 1; s += 5; }
        else if (!strncmp(s, "diag", 4)) { if (dg < 1) dg = 1; known = 1; s += 4; }
        while (*s && *s != ' ' && *s != ',' && *s != '\n' && *s != '\t' && *s != '\r') ++s;
    }
    *spin = known ? sp : 0; *diag = known ? dg : 0;
    return known;
}
/* readiness peek: lock-free atomic peek when syncfast64 is ON, else under the family gate */
static inline int se64_jobwake_ready64(SeEvents *events, SeSemaphores *sems, uint64_t handle) {
    int r;
    if (se_sem_range(handle)) {
        if (se64_syncfast_enabled64()) {
            SeSemaphore *p = se_sem_fast_lookup64(sems, handle);
            if (p) {
                r = __atomic_load_n(&p->count, __ATOMIC_ACQUIRE) != 0;
#ifdef SE64_JOBWAKE_MUTANT_CONSUME
                if (r > 0) (void)se_sem_try_consume64(p); /* mutant: the peek consumes */
#endif
                return r;
            }
        }
        pthread_mutex_lock(&sems->gate); SeSemaphore *p = se_sem_locked(sems, handle);
        r = p ? __atomic_load_n(&p->count, __ATOMIC_ACQUIRE) != 0 : -1;
#ifdef SE64_JOBWAKE_MUTANT_CONSUME
        if (r > 0) --p->count; /* mutant: the peek consumes */
#endif
        pthread_mutex_unlock(&sems->gate);
    } else {
        if (se64_syncfast_enabled64()) {
            SeEvent *p = se_event_fast_lookup64(events, handle);
            if (p) return __atomic_load_n(&p->signaled, __ATOMIC_ACQUIRE) != 0;
        }
        pthread_mutex_lock(&events->gate); SeEvent *p = se_event_locked(events, handle);
        r = p ? __atomic_load_n(&p->signaled, __ATOMIC_ACQUIRE) != 0 : -1; pthread_mutex_unlock(&events->gate);
    }
    return r;
}
/* Bounded spin; only for INFINITE waits on event/semaphore handles (finite timeouts keep the old
 * path untouched, so timeout semantics cannot shift). Returns 1 if the object became ready while
 * spinning (the caller still performs the normal wait, which then returns immediately). */
static inline int se64_jobwake_spin64(SeEvents *events, SeSemaphores *sems, uint64_t handle, uint32_t ms) {
    unsigned us = __atomic_load_n(&se64_jobwake_spin_us64, __ATOMIC_RELAXED);
#ifdef SE64_JOBWAKE_MUTANT_FINITE
    if (!us || !events || !sems) return 0; /* mutant: finite waits spin too */
#else
    if (!us || ms != UINT32_MAX || !events || !sems) return 0;
#endif
    uint64_t deadline = se64_jobwake_now64() + (uint64_t)us * 1000u;
    for (;;) {
        int r = se64_jobwake_ready64(events, sems, handle);
        if (r) return r > 0;
        if (se64_jobwake_now64() >= deadline) return 0;
        for (int i = 0; i < 32; ++i) se64_jobwake_relax64();
    }
}
/* diag record keyed by guest return address (open addressing, lock-free insert) */
static inline void se64_jobwake_note64(uint64_t site, uint64_t ns, int spin_hit) {
    uint64_t h = (site * UINT64_C(0x9e3779b97f4a7c15)) >> 56;
    for (unsigned i = 0; i < 16; ++i) {
        SeJobwakeSite64 *e = &se64_jobwake_sites64[(h + i) % SE64_JOBWAKE_SITES];
        uint64_t cur = __atomic_load_n(&e->site, __ATOMIC_ACQUIRE);
        if (cur == 0) { uint64_t z = 0;
            if (!__atomic_compare_exchange_n(&e->site, &z, site, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) cur = z; else cur = site; }
        if (cur != site) continue;
        __atomic_fetch_add(&e->count, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&e->total_ns, ns, __ATOMIC_RELAXED);
        if (ns < SE64_JOBWAKE_SHORT_NS) __atomic_fetch_add(&e->short_waits, 1, __ATOMIC_RELAXED);
        if (spin_hit) __atomic_fetch_add(&e->spin_hits, 1, __ATOMIC_RELAXED);
        uint64_t m = __atomic_load_n(&e->max_ns, __ATOMIC_RELAXED);
        while (ns > m && !__atomic_compare_exchange_n(&e->max_ns, &m, ns, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
        return;
    }
    __atomic_fetch_add(&se64_jobwake_dropped64, 1, __ATOMIC_RELAXED);
}
static inline int se64_jobwake_diag_on64(void) { return __atomic_load_n(&se64_jobwake_diag64, __ATOMIC_RELAXED); }
/* print + reset (called by the poller every 60 s while diag is on) */
static inline void se64_jobwake_dump64(FILE *f, unsigned period_s) {
    for (unsigned i = 0; i < SE64_JOBWAKE_SITES; ++i) {
        SeJobwakeSite64 *e = &se64_jobwake_sites64[i];
        uint64_t site = __atomic_load_n(&e->site, __ATOMIC_ACQUIRE);
        if (!site) continue;
        uint64_t n = __atomic_exchange_n(&e->count, 0, __ATOMIC_RELAXED);
        uint64_t t = __atomic_exchange_n(&e->total_ns, 0, __ATOMIC_RELAXED);
        uint64_t m = __atomic_exchange_n(&e->max_ns, 0, __ATOMIC_RELAXED);
        uint64_t s = __atomic_exchange_n(&e->short_waits, 0, __ATOMIC_RELAXED);
        uint64_t sh = __atomic_exchange_n(&e->spin_hits, 0, __ATOMIC_RELAXED);
        if (!n) continue;
        fprintf(f, "jobwake site=0x%llx waits=%llu total_ms=%.3f avg_us=%.1f max_us=%.1f short=%llu spin_hits=%llu period_s=%u spin_us=%u\n",
                (unsigned long long)site, (unsigned long long)n, t / 1e6, t / 1e3 / (double)n, m / 1e3,
                (unsigned long long)s, (unsigned long long)sh, period_s, __atomic_load_n(&se64_jobwake_spin_us64, __ATOMIC_RELAXED));
    }
    uint64_t d = __atomic_exchange_n(&se64_jobwake_dropped64, 0, __ATOMIC_RELAXED);
    if (d) fprintf(f, "jobwake dropped=%llu\n", (unsigned long long)d);
}
#include "jobwake2_64.h" /* R21 framewait1: diag2 frame timeline */
static inline void se64_jobwake_dump_all64(FILE *f, unsigned period_s) {
    se64_jobwake_dump64(f, period_s);
    if (__atomic_load_n(&se64_jobwake_diag64, __ATOMIC_RELAXED) == 2) se64_jobwake2_dump64(f, period_s);
    se64_jobspin_stats_line64(f);
    se64_jp_stats_line64(f); /* R21 jobpath */
}
/* driver poll (5 s): <run dir>/se64.jobwake, run dir from SE64_LIVECTL_FILE / _ALT (like se64.mainaff) */
/* R21 se64-opus-wfsoex1: token `wfsoex` = non-alertable WaitForSingleObjectEx takes the
 * WaitForSingleObject turn-free route (the derived driver's wfsoex_driver_patch64.py guard in the
 * se_imp_7001000040 wrapper reads this flag; 0 = the unchanged turn-bound route). Parsed separately
 * so spin/diag parsing and its "known" result stay exactly as before. */
__attribute__((weak)) int se64_jobwake_wfsoex64;
static inline int se64_jobwake_parse_wfsoex64(const char *s) {
    while (s && *s) {
        while (*s == ' ' || *s == ',' || *s == '\n' || *s == '\t' || *s == '\r') ++s;
        if (!*s) break;
        const char *b = s;
        while (*s && *s != ' ' && *s != ',' && *s != '\n' && *s != '\t' && *s != '\r') ++s;
        if (s - b == 6 && !strncmp(b, "wfsoex", 6)) return 1;
    }
    return 0;
}
/* R21 se64-opus-loadfast1: token `stt` = turn-free SwitchToThread keeps an UNCONTENDED lazily held
 * turn (Sleep(0) shape, nt_import_fns64.py TF_VARIANTS_C); flag shared with nt_turnfree_block64.h. */
__attribute__((weak)) int se64_jobwake_stt64;
static inline int se64_jobwake_parse_word64(const char *s, const char *w) {
    size_t wl = strlen(w);
    while (s && *s) {
        while (*s == ' ' || *s == ',' || *s == '\n' || *s == '\t' || *s == '\r') ++s;
        if (!*s) break;
        const char *b = s;
        while (*s && *s != ' ' && *s != ',' && *s != '\n' && *s != '\t' && *s != '\r') ++s;
        if ((size_t)(s - b) == wl && !strncmp(b, w, wl)) return 1;
    }
    return 0;
}
/* root limsleep (2026-11-19) + qolfix default-ON: the ORIGINAL frame limiter 0x140e46200 (min frame
 * 16.393 ms, `while ((QPC-last)*1e-6 < min) Sleep(0);`) sleeps 250 us per Sleep(0) instead of a
 * sched_yield spin (device O66: ~53 % of the main thread's cycles at the 61 fps cap were that spin;
 * device O73: nt64 limsleep site verified=1).
 * Default ON, still strictly fail-closed on exact original bytes at 0x140e46250 and return address
 * 0x140e46258. Opt-out via `nolimsleep` token in se64.jobwake and/or env SE64_LIMSLEEP=0; explicit
 * `limsleep` token in se64.jobwake stays accepted for backwards compatibility. */
#define SE64_LIMSLEEP_RET_PC64   UINT64_C(0x140e46258)
#define SE64_LIMSLEEP_CODE_PC64  UINT64_C(0x140e46250)
#define SE64_LIMSLEEP_SLEEP_NS64 250000L
__attribute__((weak)) int se64_jobwake_limsleep64 = 1;
__attribute__((weak)) int se64_jobwake_limsleep_init64; /* 0 = uninit, 1 = busy, 2 = ready/logged */
__attribute__((weak)) int se64_limsleep_verified64;     /* 0 = unknown, 1 = ok, -1 = mismatch */
static inline int se64_limsleep_env_off64(void) {
    const char *e = getenv("SE64_LIMSLEEP");
    return e && e[0] == '0' && !e[1];
}
static inline int se64_limsleep_default64(void) {
    return se64_limsleep_env_off64() ? 0 : 1;
}
static inline int se64_limsleep_eval64(const char *text, const char **why) {
    if (se64_jobwake_parse_word64(text, "nolimsleep")) {
        if (why) *why = "opt-out";
        return 0;
    }
    if (se64_jobwake_parse_word64(text, "limsleep")) {
        if (why) *why = "explicit";
        return 1;
    }
    if (se64_limsleep_env_off64()) {
        if (why) *why = "opt-out";
        return 0;
    }
    if (why) *why = "default";
    return 1;
}
static inline int se64_limsleep_enabled64(void) {
    int st = __atomic_load_n(&se64_jobwake_limsleep_init64, __ATOMIC_ACQUIRE);
    if (__builtin_expect(st != 2, 0)) {
        int expected = 0;
        if (__atomic_compare_exchange_n(&se64_jobwake_limsleep_init64, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            int def = se64_limsleep_default64();
            __atomic_store_n(&se64_jobwake_limsleep64, def, __ATOMIC_RELEASE);
            __atomic_store_n(&se64_jobwake_limsleep_init64, 2, __ATOMIC_RELEASE);
            fprintf(stderr, "nt64 control jobwake limsleep=%d (%s)\n", def, def ? "default" : "opt-out");
        } else {
            while (__atomic_load_n(&se64_jobwake_limsleep_init64, __ATOMIC_ACQUIRE) != 2) se64_jobwake_relax64();
        }
    }
    return __atomic_load_n(&se64_jobwake_limsleep64, __ATOMIC_ACQUIRE);
}
static inline int se64_limsleep_site_check64(SeCpu *c, int *verified_cache) {
    if (!c || !verified_cache) return 0;
    int saved_err = c->error;
    const uint64_t *sp = (const uint64_t *)se_ptr(c, c->r[4], 8, 0);
    if (!sp) { c->error = saved_err; return 0; }
    if (*sp != SE64_LIMSLEEP_RET_PC64) return 0;
    int v = __atomic_load_n(verified_cache, __ATOMIC_RELAXED);
    if (!v) {
        static const unsigned char want[8] = {0x33, 0xc9, 0xff, 0x15, 0xe0, 0xa2, 0x90, 0x00};
        const unsigned char *code = (const unsigned char *)se_ptr(c, SE64_LIMSLEEP_CODE_PC64, 8, 0);
        if (!code) c->error = saved_err;
        v = (code && !memcmp(code, want, 8)) ? 1 : -1;
        __atomic_store_n(verified_cache, v, __ATOMIC_RELAXED);
        fprintf(stderr, "nt64 limsleep site verified=%d\n", v);
    }
    return v == 1;
}
static inline int se64_limsleep_should_sleep64(SeCpu *c) {
    return se64_limsleep_enabled64() && se64_limsleep_site_check64(c, &se64_limsleep_verified64);
}
#include "loadcap64.h" /* R21 loadfast1: se64.loadcap (Present cap while the LoadingMenu is open) */
static inline void se64_jobwake_apply_text64(const char *text) {
    unsigned sp = 0; int dg = 0;
    int wx = se64_jobwake_parse_wfsoex64(text);
    if (__atomic_exchange_n(&se64_jobwake_wfsoex64, wx, __ATOMIC_RELAXED) != wx)
        fprintf(stderr, "nt64 control jobwake wfsoex=%d\n", wx);
    const char *ls_why = "default";
    int ls = se64_limsleep_eval64(text, &ls_why);
    int ls_first = (__atomic_exchange_n(&se64_jobwake_limsleep_init64, 2, __ATOMIC_ACQ_REL) == 0);
    int ls_old = __atomic_exchange_n(&se64_jobwake_limsleep64, ls, __ATOMIC_RELEASE);
    if (ls_first || ls_old != ls)
        fprintf(stderr, "nt64 control jobwake limsleep=%d (%s)\n", ls, ls_why);
    int st = se64_jobwake_parse_word64(text, "stt");
    if (__atomic_exchange_n(&se64_jobwake_stt64, st, __ATOMIC_RELAXED) != st)
        fprintf(stderr, "nt64 control jobwake stt=%d\n", st);
    se64_jobspin_apply_text64(text);
    se64_jp_apply_text64(text); /* R21 jobpath: jpsem / jpwait[=us] */
    se64_jobwake_parse64(text, &sp, &dg);
    unsigned osp = __atomic_exchange_n(&se64_jobwake_spin_us64, sp, __ATOMIC_RELAXED);
    int odg = __atomic_exchange_n(&se64_jobwake_diag64, dg, __ATOMIC_RELAXED);
    se64_jobwake2_enable64(dg == 2);
    if (osp != sp || odg != dg) fprintf(stderr, "nt64 control jobwake spin_us=%u diag=%d\n", sp, dg);
}
static void se64_jobwake_poll64(void) {
    static const char *const names[2] = {"SE64_LIVECTL_FILE", "SE64_LIVECTL_FILE_ALT"};
    static unsigned ticks;
    char path[512], buf[128]; int found = 0;
    for (unsigned i = 0; i < 2 && !found; ++i) {
        const char *p = getenv(names[i]);
        size_t n = p ? strlen(p) : 0;
        if (n < 8 || n > 480 || strcmp(p + n - 8, "se64.ctl")) continue;
        memcpy(path, p, n - 8); memcpy(path + n - 8, "se64.jobwake", 13);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        size_t k = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[k] = 0;
        se64_jobwake_apply_text64(buf); found = 1;
    }
    if (!found && (__atomic_load_n(&se64_jobwake_limsleep_init64, __ATOMIC_ACQUIRE) != 2 ||
                   __atomic_load_n(&se64_jobspin_init_state64, __ATOMIC_ACQUIRE) != 2 ||
                   __atomic_load_n(&se64_jobwake_spin_us64, __ATOMIC_RELAXED) || se64_jobwake_diag_on64() ||
                   __atomic_load_n(&se64_jobwake_wfsoex64, __ATOMIC_RELAXED) ||
                   __atomic_load_n(&se64_jobwake_stt64, __ATOMIC_RELAXED) ||
                   se64_jp_nondefault64() ||
                   __atomic_load_n(&se64_jobwake_limsleep64, __ATOMIC_RELAXED) != se64_limsleep_default64() ||
                   __atomic_load_n(&se64_jobspin_max_us64, __ATOMIC_RELAXED) != se64_jobspin_env_default64()))
        se64_jobwake_apply_text64("");
    se64_loadcap_poll64(); /* R21 loadfast1: <run dir>/se64.loadcap, same 5 s cadence */
    if (se64_jobwake_diag_on64()) { if (++ticks % 12 == 0) se64_jobwake_dump_all64(stderr, 60); }
    else if (se64_jp_any_on64()) { if (++ticks % 12 == 0) se64_jp_stats_line64(stderr); } /* R21 jobpath */
    else ticks = 0;
}
#endif
