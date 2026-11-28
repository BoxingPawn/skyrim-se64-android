/* strand ntcall: batched NT back-edge polls (native_tier64.py --poll-batch, default OFF = not included).
 *
 * The v1 back-edge poll (native_tier64.h nt_poll64) charges the loop's instruction count to C->steps and
 * evaluates the turn/step-limit predicate at EVERY back-edge: ~11 ARM instructions with a load-add-store
 * of C->steps (a loop-carried store-forwarding chain) plus 3-4 dependent loads (execution_context,
 * parallel, next_yield, step_limit) that clang cannot hoist because every guest store may alias SeCpu.
 *
 * --poll-batch keeps the charge in an activation-local register accumulator `nt_pb` and runs the
 * UNCHANGED nt_poll64 predicate only once the accumulator reaches the live threshold
 * se64_nt_pollb_thr64. Every normal activation exit (ret, static/indirect/import tail) flushes the
 * remainder into C->steps, so steps still advance for short activations (lazy turn release, quantum
 * and watchdog keep making progress). Guest-visible state is never involved: C->steps is host
 * scheduling accounting (the poll publishes no guest register, plan 4.10).
 *
 * Threshold 0 (DEFAULT, switch absent) = the v1 schedule exactly: every back-edge adds k to C->steps
 * and evaluates nt_poll64's predicate at once (nt_pb is always 0 between back-edges, the flush is a
 * no-op). Threshold T > 0: the predicate is evaluated at most T-1+k steps later than v1 would have
 * (T = 4096 by default, the turn quantum is 262144 steps), the step-limit stop fires at most that much
 * later, and an activation that leaves through a bubble/error/stop path loses < T uncharged steps
 * (those paths end the NT activation; the v1 accounting is approximate by design).
 *
 * Live switch: env SE64_NT_POLLB=0|1|2|3, else the file se64.ntpoll next to SE64_LIVECTL_FILE or
 * SE64_LIVECTL_FILE_ALT (the run dir); '1'/empty/newline = 4096, '2' = 1024, '3' = 16384, anything
 * else / absent = 0 (off). Probed synchronously at library load (constructor), then re-probed once per
 * second by one detached host watcher thread the constructor starts (getenv + open/read/close + nanosleep,
 * no guest state, no loader calls) - the back-edge path only ever loads the threshold cell.
 * Generated back-edge text (native_tier64.py _poll): ON = threshold load, cbz, add, cmp, branch;
 * OFF = one extra load + cbz in front of the v1 nt_poll64. Requires native_tier64.h first. */
#ifndef SE64_NT_POLLB64_H
#define SE64_NT_POLLB64_H
#include "runtime.h"
#include <fcntl.h>
#include <pthread.h>
#include <time.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __cplusplus
extern "C" {
#endif

/* one cell per library (weak, hidden by -fvisibility=hidden): the live threshold, on its own line */
__attribute__((weak, aligned(128))) uint64_t se64_nt_pollb_thr64[16];
/* -1 = not probed yet; >= 0 = last probed threshold; contracts pin with se64_nt_pollb_set64 */
__attribute__((weak)) int64_t se64_nt_pollb_pin64 = -1;

static inline uint64_t se64_nt_pollb_code64(char b) {
    if (b == '1' || b == '\n' || b == 0) return 4096u;
    if (b == '2') return 1024u;
    if (b == '3') return 16384u;
    return 0u;
}

__attribute__((noinline, cold)) static uint64_t se64_nt_pollb_probe64(void) {
    if (se64_nt_pollb_pin64 >= 0) return (uint64_t)se64_nt_pollb_pin64;
    const char *e = getenv("SE64_NT_POLLB");
    if (e && e[0] >= '0' && e[0] <= '3' && !e[1]) return e[0] == '0' ? 0u : se64_nt_pollb_code64(e[0]);
    static const char *const names[2] = {"SE64_LIVECTL_FILE", "SE64_LIVECTL_FILE_ALT"};
    for (unsigned i = 0; i < 2u; ++i) {
        const char *p = getenv(names[i]);
        size_t n = p ? strlen(p) : 0;
        if (n < 8u || n > 480u || strcmp(p + n - 8u, "se64.ctl")) continue;
        char path[512];
        memcpy(path, p, n - 8u);
        memcpy(path + n - 8u, "se64.ntpoll", 12u);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char b = 0;
        ssize_t r = read(fd, &b, 1);
        close(fd);
        return se64_nt_pollb_code64(r <= 0 ? 0 : b);
    }
    return 0u;
}

/* first probe at library load (dlopen at NT arming: libmain has exported the live-control paths by
 * then), then the watcher. Every unit carries a copy; the first one to run claims (thr[1]). */
__attribute__((noinline, cold)) static void *se64_nt_pollb_watch64(void *arg) {
    (void)arg;
    for (;;) {
        struct timespec ts = {1, 0};
        nanosleep(&ts, NULL);
        __atomic_store_n(&se64_nt_pollb_thr64[0], se64_nt_pollb_probe64(), __ATOMIC_RELAXED);
    }
    return NULL;
}
__attribute__((constructor)) static void se64_nt_pollb_init64(void) {
    if (__atomic_exchange_n(&se64_nt_pollb_thr64[1], 1u, __ATOMIC_RELAXED)) return;
    __atomic_store_n(&se64_nt_pollb_thr64[0], se64_nt_pollb_probe64(), __ATOMIC_RELAXED);
    const char *w = getenv("SE64_NT_POLLB_WATCH");      /* contracts: 0 = no watcher thread */
    if (w && w[0] == '0' && !w[1]) return;
    pthread_attr_t at;
    pthread_t th;
    if (pthread_attr_init(&at)) return;
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 64u * 1024u);
    (void)pthread_create(&th, &at, se64_nt_pollb_watch64, NULL);
    pthread_attr_destroy(&at);
}

/* contracts: pin a threshold (>= 0) or -1 = forget the pin and re-probe env/file */
static inline void se64_nt_pollb_set64(int64_t thr) {
    se64_nt_pollb_pin64 = thr;
    __atomic_store_n(&se64_nt_pollb_thr64[0], se64_nt_pollb_probe64(), __ATOMIC_RELAXED);
}

/* the live threshold (0 = off) */
static inline __attribute__((always_inline)) uint64_t nt_pollb_thr64(void) {
    return __atomic_load_n(&se64_nt_pollb_thr64[0], __ATOMIC_RELAXED);
}
/* threshold reached: charge the accumulated steps and run the v1 predicate on the new value */
__attribute__((noinline, cold)) static int nt_pollb_charge64(SeCpu *C, uint64_t v) {
    C->steps += v;
    const SeExecutionTurn *t = (const SeExecutionTurn *)C->execution_context;
    if (__builtin_expect(t && (t->parallel || C->steps < t->next_yield) && C->steps <= C->step_limit, 1)) return 0;
    return nt_poll_slow64(C);
}

/* normal activation exit: charge the remainder (no predicate - the next poll of the caller/callee
 * evaluates it, exactly like v1 where a loop exit does not poll either) */
static inline __attribute__((always_inline)) void nt_pbflush64(SeCpu *C, uint64_t pb) {
    if (pb) C->steps += pb;
}

#ifdef __cplusplus
}
#endif
#endif
