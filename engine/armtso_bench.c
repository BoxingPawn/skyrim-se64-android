/* armtso_bench.c — cost of each x86-TSO mapping on lifted-style memory loops.
 *
 * Compile once per mapping for aarch64 (-march=armv8.2-a+rcpc); run on device.
 * Lines printed: "map=... test=... ..." (parseable).
 *   ld8_seq   contiguous 8-byte loads (throughput path)
 *   st8_seq   contiguous 8-byte stores (stlr store-store drain cost)
 *   mixed     lifted pattern: se_ld -> ALU -> se_st per element
 *   chase     dependent load chain (raw ldar/ldapr/ldr latency)
 *   xchg      uncontended se_tso_xchg loop (full-fence LOCK op path)
 *   fence     se_import_fence() in a loop (dmb cost, relevant to mapping (c))
 *   pingpong  2 threads, se_ld/se_st handoff on one line (round-trips/s);
 *             "errors" = stale-payload reads (MP violation under load)
 * Arg 1 = seconds per timed segment (default 0.3, min 0.02),
 * arg 2 = pingpong seconds (default 1.0).
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <pthread.h>
#include "arm_tso64.h"

#ifndef SE_TSO_MAP
#define SE_TSO_MAP 1
#endif
static const char *map_name(void) {
    switch (SE_TSO_MAP) {
    case SE_TSO_MAP_LDAR_STLR: return "ldar_stlr";
    case SE_TSO_MAP_LDAPR_STLR: return "ldapr_stlr";
    case SE_TSO_MAP_LOCKBARRIER: return "lockbarrier";
    case SE_TSO_MAP_PLAIN: return "plain";
    }
    return "?";
}
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}
static uint64_t A[1 << 18]; /* 2 MiB working set */
#define ABASE ((uint64_t)(uintptr_t)A)

struct pp { double t_end; uint64_t trips, errors; };
/* consumer: wait flag odd k+1, check payload, publish even k+2 */
static void *pp_consumer(void *arg) {
    struct pp *c = arg;
    uint64_t k = 0;
    while (now() < c->t_end) {
        for (;;) {
            uint64_t f = se_ld(8, ABASE);
            if (f == k + 1) break;
            if (now() >= c->t_end) return 0;
        }
        if (se_ld(8, ABASE + 8) != k + 1 + 0x1000) ++c->errors;
        se_st(8, ABASE, k + 2);
        k += 2;
        ++c->trips;
    }
    return 0;
}

int main(int argc, char **argv) {
    double budget = argc > 1 ? atof(argv[1]) : 0.3;
    if (budget < 0.02) budget = 0.02;
    uint64_t n = sizeof(A) / sizeof(A[0]);
    for (uint64_t i = 0; i < n; ++i) A[i] = i * 2654435761u + 7;

    { /* ld8_seq */
        uint64_t reps = 16, acc = 0;
        double t0 = now(), t1 = t0;
        for (;;) {
            acc = 0;
            for (uint64_t r = 0; r < reps; ++r)
                for (uint64_t i = 0; i < n; ++i) acc += se_ld(8, ABASE + i * 8);
            t1 = now();
            if (t1 - t0 > budget) break;
            reps *= 2;
            t0 = t1;
        }
        printf("map=%s test=%-8s ns_per_op=%8.3f  Mops_per_s=%8.1f  acc=%llu\n", map_name(), "ld8_seq",
               1e9 * (t1 - t0) / (double)(reps * n), (double)(reps * n) / (t1 - t0) / 1e6,
               (unsigned long long)acc);
    }
    { /* st8_seq */
        uint64_t reps = 16;
        double t0 = now(), t1 = t0;
        for (;;) {
            for (uint64_t r = 0; r < reps; ++r)
                for (uint64_t i = 0; i < n; ++i) se_st(8, ABASE + i * 8, i);
            t1 = now();
            if (t1 - t0 > budget) break;
            reps *= 2;
            t0 = t1;
        }
        printf("map=%s test=%-8s ns_per_op=%8.3f  Mops_per_s=%8.1f\n", map_name(), "st8_seq",
               1e9 * (t1 - t0) / (double)(reps * n), (double)(reps * n) / (t1 - t0) / 1e6);
    }
    { /* mixed: lifted load->add->store pattern */
        uint64_t reps = 16;
        double t0 = now(), t1 = t0;
        for (;;) {
            for (uint64_t r = 0; r < reps; ++r)
                for (uint64_t i = 0; i < n; ++i) {
                    uint64_t a = se_ld(8, ABASE + i * 8);
                    se_st(8, ABASE + ((i * 8 + 4096) & (sizeof(A) - 8)), a + 1);
                }
            t1 = now();
            if (t1 - t0 > budget) break;
            reps *= 2;
            t0 = t1;
        }
        printf("map=%s test=%-8s ns_per_guest_op=%8.3f  Mops_per_s=%8.1f  (load+store each)\n",
               map_name(), "mixed", 1e9 * (t1 - t0) / (double)(reps * n),
               (double)(reps * n) / (t1 - t0) / 1e6);
    }
    { /* chase: dependent loads (latency) */
        for (uint64_t i = 0; i < n; ++i) A[i] = ((i + 257) % n) * 8;
        uint64_t p = 0, reps = 1;
        double t0 = now(), t1 = t0;
        for (;;) {
            for (uint64_t r = 0; r < reps; ++r)
                for (uint64_t k = 0; k < n; ++k) p = se_ld(8, ABASE + p);
            t1 = now();
            if (t1 - t0 > budget) break;
            reps *= 2;
            t0 = t1;
        }
        printf("map=%s test=%-8s ns_per_load=%8.3f  p=%llu\n", map_name(), "chase",
               1e9 * (t1 - t0) / (double)(reps * n), (unsigned long long)p);
        for (uint64_t i = 0; i < n; ++i) A[i] = i; /* restore */
    }
    { /* xchg: uncontended full-fence LOCK op */
        uint64_t reps = 1024, old = 0;
        double t0 = now(), t1 = t0;
        for (;;) {
            for (uint64_t r = 0; r < reps; ++r) se_tso_xchg(8, ABASE, r, &old);
            t1 = now();
            if (t1 - t0 > budget) break;
            reps *= 2;
            t0 = t1;
        }
        printf("map=%s test=%-8s ns_per_op=%8.3f  Mops_per_s=%8.1f  old=%llu\n", map_name(), "xchg",
               1e9 * (t1 - t0) / (double)reps, (double)reps / (t1 - t0) / 1e6,
               (unsigned long long)old);
    }
    { /* fence: import-boundary fence */
        uint64_t reps = 1024;
        double t0 = now(), t1 = t0;
        for (;;) {
            for (uint64_t r = 0; r < reps; ++r) se_import_fence();
            t1 = now();
            if (t1 - t0 > budget) break;
            reps *= 2;
            t0 = t1;
        }
        printf("map=%s test=%-8s ns_per_op=%8.3f\n", map_name(), "fence",
               1e9 * (t1 - t0) / (double)reps);
    }
    { /* pingpong: 2 threads hand off via se_ld/se_st; payload check = MP */
        double secs = argc > 2 ? atof(argv[2]) : 1.0;
        double t_end = now() + secs;
        A[0] = 0; A[1] = 0; /* flag at A[0], payload at A[1], same cache line */
        struct pp cfg = { t_end, 0, 0 };
        pthread_t th;
        pthread_create(&th, 0, pp_consumer, &cfg);
        uint64_t k = 0;
        while (now() < t_end) {
            for (;;) {
                if (se_ld(8, ABASE) == k) break;
                if (now() >= t_end) goto done;
            }
            se_st(8, ABASE + 8, k + 1 + 0x1000);
            se_st(8, ABASE, k + 1);
            k += 2;
        }
    done:
        pthread_join(th, 0);
        printf("map=%s test=%-8s round_trips_per_s=%8.0f  handoff_ns=%6.1f  errors=%llu\n",
               map_name(), "pingpong", (double)cfg.trips / secs,
               1e9 * secs / (double)(2 * (cfg.trips ? cfg.trips : 1)),
               (unsigned long long)cfg.errors);
    }
    return 0;
}
