/* R21 se64-ultratf: driver-log independent D3D11 route census (pure core, HOST-testable).
 *
 * Why (NOTES.md): every device fps/route number of the Ultra arms came from driver.log lines
 * (d3d11_timing, nt64 bridge_tf). libmain caps logs/driver.log at 64 MiB per session; once the cap is
 * hit no further line reaches the file and every tool silently keeps reading the LAST lines (the
 * loading screen's 15 fps / 786 tf calls per frame). This core gives the driver
 *   (1) per-reason counters for the bridge calls the turn-free route does NOT serve and that no other
 *       counter sees (the silent gate fallbacks and the uncounted cold declines),
 *   (2) a one-shot first-occurrence record per reason (re-armed every time the census switch turns on),
 *   (3) a status sink that does not go through the capped driver.log: <run>/logs/ut-stat.txt (atomic
 *       tmp+rename, first line is a cyc.sh/thermpow-compatible `d3d11_timing presents= wall_ms=` line)
 *       and a size-capped history <run>/logs/ut-hist.txt (rotated to .prev),
 *   (4) the stdio-trace limiter: under SE64_QUIET_LOG=1 the per-call `original_fseek/ftell/...` lines
 *       (70 % of a base session's driver.log) follow the drvlog64 policy (first 8 per target, then every
 *       power of two, every failing call always).
 * Host stderr / host files only: no guest register, flag, memory, MXCSR, LastError or turn effect.
 * Counters are relaxed atomics (exact totals; a status snapshot may trail a racing increment). */
#ifndef SE64_UT_CORE64_H
#define SE64_UT_CORE64_H
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
    SE_UT_R_NOACT = 0, /* bridge target at the dispatcher top, no burst, outside an NT activation */
    SE_UT_R_NEST0,     /* inside an NT activation but call-out nest < 1 */
    SE_UT_R_IMPORT,    /* turn import_depth > 0 (livelock1 law) */
    SE_UT_R_COLD,      /* cls 1/2/4 reached the route with neither the turn held nor a burst (uncounted decline) */
    SE_UT_R_C3_LANE,   /* Map/Unmap declined: present-wait or D3D11 lane active */
    SE_UT_R_C3_PROBE,  /* Map/Unmap declined by tf_probe */
    SE_UT_R_C3_LEAN,   /* lean route outcome 2 */
    SE_UT_R_C3_ADMIT,  /* tf_admit 0 */
    SE_UT_R_C3_MAP,    /* tf_map outcome 2 */
    SE_UT_R_C3_RACE,   /* tf_unmap raced */
    SE_UT_R_C3_OTHER,  /* cls 3 unhandled without a recorded decline site */
    SE_UT_R_HRFAIL,    /* SERVED turn-free device Create* (slots 3..24) / context Map returned FAILED(hr)
                        * (e.g. E_OUTOFMEMORY from a DXVK heap over budget) - not a route fallback */
    SE_UT_R_COUNT
};
#define SE_UT_CLASSES64 5u /* classify_ex 0..4 */
static const char *const se64_ut_reason_name64[SE_UT_R_COUNT] = {
    "noact", "nest0", "import", "cold", "c3lane", "c3probe", "c3lean", "c3admit", "c3map", "c3race", "c3other", "hrfail"};

typedef struct {
    uint64_t target, rip, rsp, ret, count;
    uint32_t tid, generation, hr;
    int32_t cls, main, nest, active, import_depth, held, burst, ret_ok;
} SeUtFirst64;

typedef struct {
    uint64_t fails[SE_UT_R_COUNT][SE_UT_CLASSES64][2]; /* [reason][cls][main] */
    uint64_t tb_calls[2], tb_presents;                 /* turn-bound child_d3d11_call entries [main] */
    uint64_t stdio_lines, stdio_dropped;               /* stdio import trace lines printed / limited away */
    uint32_t claimed[SE_UT_R_COUNT];                   /* generation that claimed the first record */
    SeUtFirst64 first[SE_UT_R_COUNT];
    uint32_t generation;                               /* bumped when the census switch turns on */
} SeUtCensus64;

static inline void se64_ut_count64(SeUtCensus64 *u, unsigned reason, unsigned cls, int main_thread) {
    if (reason >= SE_UT_R_COUNT) reason = SE_UT_R_C3_OTHER; /* defensive: never index past the table */
    if (cls >= SE_UT_CLASSES64) cls = 0;
    __atomic_fetch_add(&u->fails[reason][cls][main_thread ? 1 : 0], 1, __ATOMIC_RELAXED);
}
/* 1 = the caller owns this generation's first record for `reason` and must fill it (then publish). */
static inline int se64_ut_claim64(SeUtCensus64 *u, unsigned reason) {
    const uint32_t g = __atomic_load_n(&u->generation, __ATOMIC_ACQUIRE);
    uint32_t seen = __atomic_load_n(&u->claimed[reason], __ATOMIC_RELAXED);
    while (seen != g) {
#ifdef SE64_UT_MUTANT_CLAIM_RACE
        __atomic_store_n(&u->claimed[reason], g, __ATOMIC_RELAXED); return 1; /* mutant: non-atomic claim */
#endif
        if (__atomic_compare_exchange_n(&u->claimed[reason], &seen, g, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return 1;
    }
    return 0;
}
/* First records: written once per reason per generation, read every 5 s -> one tiny lock (never on a hot path). */
static pthread_mutex_t se64_ut_first_lock64 = PTHREAD_MUTEX_INITIALIZER;
static inline void se64_ut_publish_first64(SeUtCensus64 *u, unsigned reason, const SeUtFirst64 *f) {
    pthread_mutex_lock(&se64_ut_first_lock64);
    u->first[reason] = *f;
    pthread_mutex_unlock(&se64_ut_first_lock64);
}
/* 1 = *out is reason's record of the CURRENT generation */
static inline int se64_ut_read_first64(SeUtCensus64 *u, unsigned reason, SeUtFirst64 *out) {
    const uint32_t g = __atomic_load_n(&u->generation, __ATOMIC_ACQUIRE);
    pthread_mutex_lock(&se64_ut_first_lock64);
    *out = u->first[reason];
    pthread_mutex_unlock(&se64_ut_first_lock64);
    return out->generation == g && g != 0;
}
static inline void se64_ut_rearm64(SeUtCensus64 *u) {
    uint32_t g = __atomic_load_n(&u->generation, __ATOMIC_RELAXED) + 1u;
    if (!g) g = 1u; /* claimed[] starts at 0: generation 0 is "never armed" */
    __atomic_store_n(&u->generation, g, __ATOMIC_RELEASE);
}
static inline int se64_ut_format_first64(char *out, size_t n, unsigned reason, const SeUtFirst64 *f) {
    return snprintf(out, n,
                    "nt64 ut first reason=%s cls=%d target=0x%llx tid=%u main=%d nest=%d active=%d import_depth=%d "
                    "held=%d burst=%d rip=0x%llx rsp=0x%llx ret=0x%llx ret_ok=%d hr=0x%08x gen=%u\n",
                    se64_ut_reason_name64[reason < SE_UT_R_COUNT ? reason : SE_UT_R_C3_OTHER], f->cls,
                    (unsigned long long)f->target, f->tid, f->main, f->nest, f->active, f->import_depth, f->held, f->burst,
                    (unsigned long long)f->rip, (unsigned long long)f->rsp, (unsigned long long)f->ret, f->ret_ok,
                    f->hr, f->generation);
}

/* ---- stdio import trace limiter (SE64_QUIET_LOG=1 default on; opt-out SE64_STDIO_TRACE_ALL=1 or the
 * live run-dir file se64.stdiotraceall) ---- */
static int se64_ut_stdio_all64 = -1;   /* -1 unresolved, 0 limit (when quiet), 1 print all (opt-out) */
static int se64_ut_quiet64 = -1;       /* SE64_QUIET_LOG=1 resolved once (drvlog64 rule) */
static uint64_t se64_ut_stdio_site64[64];
static inline int se64_ut_env_is1_64(const char *name) {
    const char *e = getenv(name);
    return e && e[0] == '1' && !e[1];
}
static inline int se64_ut_stdio_limit_on64(void) {
    int q = __atomic_load_n(&se64_ut_quiet64, __ATOMIC_RELAXED);
    if (q < 0) { q = se64_ut_env_is1_64("SE64_QUIET_LOG"); __atomic_store_n(&se64_ut_quiet64, q, __ATOMIC_RELAXED); }
    if (!q) return 0;
    int a = __atomic_load_n(&se64_ut_stdio_all64, __ATOMIC_RELAXED);
    if (a < 0) { a = se64_ut_env_is1_64("SE64_STDIO_TRACE_ALL"); __atomic_store_n(&se64_ut_stdio_all64, a, __ATOMIC_RELAXED); }
    return !a;
}
/* legacy = the unchanged print condition; returns the final print decision and counts it. */
static inline int se64_ut_stdio_take64(SeUtCensus64 *u, uint64_t target, int rc, int legacy) {
    int take = legacy;
    if (take && se64_ut_stdio_limit_on64() && !rc) {
#ifndef SE64_UT_MUTANT_LIMIT_NOOP
        const uint64_t n = __atomic_add_fetch(&se64_ut_stdio_site64[(target >> 4) & 63u], 1, __ATOMIC_RELAXED);
        take = n <= 8u || (n & (n - 1u)) == 0;
#endif
    }
#ifdef SE64_UT_MUTANT_LIMIT_DROPS_ERRORS
    if (rc) take = 0;
#endif
    if (take) __atomic_fetch_add(&u->stdio_lines, 1, __ATOMIC_RELAXED);
    else if (legacy) __atomic_fetch_add(&u->stdio_dropped, 1, __ATOMIC_RELAXED);
    return take;
}

/* ---- status snapshot + sink ---- */
typedef struct {
    uint64_t wall_ms;            /* same base as the driver's d3d11_timing wall_ms */
    uint64_t presents, tf_presents, present_ms, d3d11_ms;
    uint64_t tf_calls, tf_map_fast, tf_map_slow, tf_unmap_fast, tf_declines, tf_drops, tf_burst_fixes;
    uint64_t tb_calls[2], tb_presents, nt_hits;
    uint64_t fails[SE_UT_R_COUNT][2]; /* summed over classes, [main] */
    uint64_t stdio_lines, stdio_dropped;
    int tf_enabled, nt_armed;
} SeUtSnap64;

static inline void se64_ut_snap_census64(const SeUtCensus64 *u, SeUtSnap64 *s) {
    for (unsigned r = 0; r < SE_UT_R_COUNT; ++r)
        for (unsigned m = 0; m < 2; ++m) {
            uint64_t v = 0;
            for (unsigned k = 0; k < SE_UT_CLASSES64; ++k) v += __atomic_load_n(&u->fails[r][k][m], __ATOMIC_RELAXED);
            s->fails[r][m] = v;
        }
    s->tb_calls[0] = __atomic_load_n(&u->tb_calls[0], __ATOMIC_RELAXED);
    s->tb_calls[1] = __atomic_load_n(&u->tb_calls[1], __ATOMIC_RELAXED);
    s->tb_presents = __atomic_load_n(&u->tb_presents, __ATOMIC_RELAXED);
    s->stdio_lines = __atomic_load_n(&u->stdio_lines, __ATOMIC_RELAXED);
    s->stdio_dropped = __atomic_load_n(&u->stdio_dropped, __ATOMIC_RELAXED);
}
static inline double se64_ut_rate64(uint64_t now, uint64_t prev, uint64_t ms) {
    return ms ? (double)(now >= prev ? now - prev : 0) * 1000.0 / (double)ms : 0.0;
}
/* One status block. Line 1 keeps the d3d11_timing shape (presents= wall_ms=) so the existing tools
 * read this file instead of the capped driver.log. Returns bytes written (snprintf rule). */
static inline int se64_ut_format64(char *out, size_t n, const SeUtSnap64 *s, const SeUtSnap64 *p) {
    const uint64_t ms = s->wall_ms > p->wall_ms ? s->wall_ms - p->wall_ms : 0;
    const uint64_t dp = s->presents >= p->presents ? s->presents - p->presents : 0;
    int k = snprintf(out, n, "d3d11_timing presents=%llu wall_ms=%llu d3d11_ms=%llu present_ms=%llu bridge_tf=%d source=ut\n",
                     (unsigned long long)s->presents, (unsigned long long)s->wall_ms, (unsigned long long)s->d3d11_ms,
                     (unsigned long long)s->present_ms, s->tf_enabled);
    if (k < 0 || (size_t)k >= n) return k;
    int w = snprintf(out + k, n - (size_t)k,
                     "nt64 ut window_ms=%llu fps=%.2f tf_presents/s=%.2f tb_presents/s=%.2f tf_calls/s=%.0f tf_calls/f=%.0f "
                     "map_fast/f=%.1f map_slow/s=%.1f unmap_fast/f=%.1f declines/s=%.1f drops/s=%.1f burst_fixes/s=%.0f "
                     "tb_main/s=%.0f tb_other/s=%.0f nt_hits/s=%.0f stdio_lines/s=%.0f stdio_dropped/s=%.0f armed=%d bridge_tf=%d",
                     (unsigned long long)ms, se64_ut_rate64(s->presents, p->presents, ms),
                     se64_ut_rate64(s->tf_presents, p->tf_presents, ms), se64_ut_rate64(s->tb_presents, p->tb_presents, ms),
                     se64_ut_rate64(s->tf_calls, p->tf_calls, ms),
                     dp ? (double)(s->tf_calls - p->tf_calls) / (double)dp : 0.0,
                     dp ? (double)(s->tf_map_fast - p->tf_map_fast) / (double)dp : 0.0,
                     se64_ut_rate64(s->tf_map_slow, p->tf_map_slow, ms),
                     dp ? (double)(s->tf_unmap_fast - p->tf_unmap_fast) / (double)dp : 0.0,
                     se64_ut_rate64(s->tf_declines, p->tf_declines, ms), se64_ut_rate64(s->tf_drops, p->tf_drops, ms),
                     se64_ut_rate64(s->tf_burst_fixes, p->tf_burst_fixes, ms),
                     se64_ut_rate64(s->tb_calls[1], p->tb_calls[1], ms), se64_ut_rate64(s->tb_calls[0], p->tb_calls[0], ms),
                     se64_ut_rate64(s->nt_hits, p->nt_hits, ms), se64_ut_rate64(s->stdio_lines, p->stdio_lines, ms),
                     se64_ut_rate64(s->stdio_dropped, p->stdio_dropped, ms), s->nt_armed, s->tf_enabled);
    if (w < 0) return w;
    k += w;
    if ((size_t)k >= n) return k;
    for (unsigned r = 0; r < SE_UT_R_COUNT; ++r)
        for (unsigned m = 0; m < 2; ++m) {
            const uint64_t d = s->fails[r][m] >= p->fails[r][m] ? s->fails[r][m] - p->fails[r][m] : 0;
            if (!d && !s->fails[r][m]) continue;
            w = snprintf(out + k, n - (size_t)k, " %s_%s/s=%.1f(%llu)", se64_ut_reason_name64[r], m ? "main" : "other",
                         se64_ut_rate64(s->fails[r][m], p->fails[r][m], ms), (unsigned long long)s->fails[r][m]);
            if (w < 0) return w;
            k += w;
            if ((size_t)k >= n) return k;
        }
    w = snprintf(out + k, n - (size_t)k, "\n");
    return w < 0 ? w : k + w;
}
/* Atomic replace of <dir>/<name> (tmp + rename, O_NOFOLLOW). 0 ok, -1 error (errno). */
static inline int se64_ut_write_file64(const char *dir, const char *name, const char *data, size_t len) {
    char path[600], tmp[620];
    if (snprintf(path, sizeof path, "%s%s", dir, name) >= (int)sizeof path) { errno = ENAMETOOLONG; return -1; }
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) { errno = ENAMETOOLONG; return -1; }
#ifdef SE64_UT_MUTANT_NO_RENAME
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
#else
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
#endif
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) { if (errno == EINTR) continue; int e = errno; close(fd); unlink(tmp); errno = e; return -1; }
        off += (size_t)w;
    }
    if (close(fd)) { int e = errno; unlink(tmp); errno = e; return -1; }
#ifndef SE64_UT_MUTANT_NO_RENAME
    if (rename(tmp, path)) { int e = errno; unlink(tmp); errno = e; return -1; }
#endif
    return 0;
}
/* Append one line to <dir>/<name>; when the file reaches cap bytes it is rotated to <name>.prev. */
static inline int se64_ut_append_capped64(const char *dir, const char *name, const char *line, size_t len, uint64_t cap) {
    char path[600], prev[620];
    if (snprintf(path, sizeof path, "%s%s", dir, name) >= (int)sizeof path) { errno = ENAMETOOLONG; return -1; }
    if (snprintf(prev, sizeof prev, "%s.prev", path) >= (int)sizeof prev) { errno = ENAMETOOLONG; return -1; }
    struct stat st;
    if (!lstat(path, &st) && S_ISREG(st.st_mode) && (uint64_t)st.st_size + len > cap) (void)rename(path, prev);
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, line + off, len - off);
        if (w < 0) { if (errno == EINTR) continue; int e = errno; close(fd); errno = e; return -1; }
        off += (size_t)w;
    }
    return close(fd);
}
/* <run dir>/logs/ from a live-control path ending in "se64.ctl" (the driver's own convention). */
static inline int se64_ut_logs_dir64(const char *ctl, char *out, size_t n) {
    size_t len = ctl ? strlen(ctl) : 0;
    if (len < 8 || len > 480 || strcmp(ctl + len - 8, "se64.ctl")) return -1;
    if (len - 8 + 6 >= n) return -1;
    memcpy(out, ctl, len - 8);
    memcpy(out + len - 8, "logs/", 6);
    return 0;
}
/* run-dir switch file next to se64.ctl: 1 present / 0 absent */
static inline int se64_ut_runfile64(const char *ctl, const char *name) {
    size_t len = ctl ? strlen(ctl) : 0, nl = strlen(name);
    if (len < 8 || len > 480 || strcmp(ctl + len - 8, "se64.ctl") || nl > 31) return 0;
    char path[520];
    memcpy(path, ctl, len - 8);
    memcpy(path + len - 8, name, nl + 1);
    return access(path, R_OK) == 0;
}
#endif
