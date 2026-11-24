/* armtso_litmus.c — x86-TSO mapping litmus tests for lifted SE64 code.
 *
 * Compile once per mapping (SE_TSO_MAP from arm_tso64.h) for aarch64
 * (-march=armv8.2-a+rcpc) and run on device (root). Each test keeps its
 * worker threads alive and aligns them with a pthread_barrier per iteration;
 * "weak" counts outcomes that x86-TSO forbids (guest-visible divergence).
 *
 *   MP    T1: x=1; f=1           T2: r1=f; r2=x        weak: r1==1 && r2==0
 *   SB    T1: x=1; r1=y          T2: y=1; r2=x        weak: r1==0 && r2==0
 *   LB    T1: r1=y; x=1          T2: r2=x; y=1        weak: r1==1 && r2==1
 *   IRIW  T1: x=1  T2: y=1  T3: r1=x; r2=y  T4: r3=y; r4=x
 *                                                    weak: r1==1 && r2==0 && r3==1 && r4==0
 *   LOCKMP  payload via se_st, flag via se_tso_xchg (full fence lock op)
 *   LOCKSB  both flags via se_tso_xchg, cross-read via se_ld
 *
 * Expected on device (theory): weak>0 on MP/LB/IRIW is guest-visible TSO
 * divergence. PLAIN can diverge on MP/LB/IRIW. LDAPR_STLR retains LoadLoad
 * ordering and ARMv8 other-multi-copy-atomicity, so weak IRIW is forbidden;
 * LDAR_STLR is stronger still. Use probe_tso_order64.c for exit-failing tests
 * of the actual checked runtime/scalar helpers. SB is special: its "weak" outcome (both loads see 0) is ALLOWED
 * by x86-TSO itself (store buffering; the x86 HOST run showed 206/100000), so
 * SB>0 is NOT a divergence: PLAIN and LDAPR_STLR show it (TSO-faithful),
 * LDAR_STLR suppresses it (stricter than TSO, still sound, benign for guest
 * code that does not rely on racing handshakes). LOCKMP/LOCKSB pass under
 * every mapping because LOCK ops carry full fences. Exit code is always 0
 * (weak counts are measurements); argument 1 = iterations (default 300000).
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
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

/* Shared cells: one per cache line, no false sharing. */
static struct {
    uint64_t x, y, f1, f2;
    char pad[64 - 4 * sizeof(uint64_t)];
} V;
#define A_X  ((uint64_t)(uintptr_t)&V.x)
#define A_Y  ((uint64_t)(uintptr_t)&V.y)
#define A_F1 ((uint64_t)(uintptr_t)&V.f1)
#define A_F2 ((uint64_t)(uintptr_t)&V.f2)

static pthread_barrier_t bar;
static uint64_t iters = 300000;
static uint64_t res[4][2]; /* worker results, plain accesses after barriers */
static uint64_t weak_cnt, timeout_cnt;

static inline void jitter(unsigned seed) {
    /* small deterministic spin so accesses land at varying pipeline states */
    volatile uint64_t s = seed;
    uint64_t k = (seed * 2654435761u) & 31;
    for (uint64_t i = 0; i < k; ++i) s += i;
    (void)s;
}

/* ---- MP --------------------------------------------------------------- */
static void *mp_t1(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        jitter((unsigned)it);
        se_st(8, A_X, 1);
        se_st(8, A_F1, 1);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
static void *mp_t2(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        jitter((unsigned)it + 7u);
        res[1][0] = se_ld(8, A_F1);
        res[1][1] = se_ld(8, A_X);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
/* ---- SB --------------------------------------------------------------- */
static void *sb_t1(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        jitter((unsigned)it);
        se_st(8, A_X, 1);
        res[0][0] = se_ld(8, A_Y);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
static void *sb_t2(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        jitter((unsigned)it + 7u);
        se_st(8, A_Y, 1);
        res[1][0] = se_ld(8, A_X);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
/* ---- LB (forbidden outcome: both loads see 1) -------------------------- */
static void *lb_t1(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        jitter((unsigned)it);
        res[0][0] = se_ld(8, A_Y);
        se_st(8, A_X, 1);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
static void *lb_t2(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        jitter((unsigned)it + 7u);
        res[1][0] = se_ld(8, A_X);
        se_st(8, A_Y, 1);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
/* ---- IRIW (4 threads) -------------------------------------------------- */
static void *iriw_w1(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        se_st(8, A_X, 1);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
static void *iriw_w2(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        se_st(8, A_Y, 1);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
static void *iriw_r1(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        res[2][0] = se_ld(8, A_X);
        res[2][1] = se_ld(8, A_Y);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
static void *iriw_r2(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        res[3][0] = se_ld(8, A_Y);
        res[3][1] = se_ld(8, A_X);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
/* ---- lock-mediated MP: payload plain, flag only through XCHG ---------- */
static void *lockmp_t1(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        se_st(8, A_X, it + 1);
        uint64_t old;
        se_tso_xchg(4, A_F1, 1, &old);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
static void *lockmp_t2(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        uint64_t got = 0, spins = 0;
        while (spins < 100000000u) {
            uint64_t old;
            if (se_tso_xchg(4, A_F1, 0, &old)) break;
            if (old == 1) { got = 1; break; }
            ++spins;
        }
        res[1][1] = got ? se_ld(8, A_X) : 0;
        if (!got) __atomic_fetch_add(&timeout_cnt, 1, __ATOMIC_RELAXED);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
/* ---- lock-mediated SB -------------------------------------------------- */
static void *locksb_t1(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        uint64_t old;
        se_tso_xchg(8, A_F1, 1, &old);
        res[0][0] = se_ld(8, A_F2);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}
static void *locksb_t2(void *a) {
    for (uint64_t it = 0; it < iters; ++it) {
        pthread_barrier_wait(&bar);
        uint64_t old;
        se_tso_xchg(8, A_F2, 1, &old);
        res[1][0] = se_ld(8, A_F1);
        pthread_barrier_wait(&bar);
    }
    (void)a; return 0;
}

static void run2(const char *name, void *(*f1)(void *), void *(*f2)(void *)) {
    pthread_t t1, t2;
    pthread_barrier_init(&bar, 0, 3);
    weak_cnt = 0;
    pthread_create(&t1, 0, f1, 0);
    pthread_create(&t2, 0, f2, 0);
    for (uint64_t it = 0; it < iters; ++it) {
        V.x = V.y = V.f1 = V.f2 = 0;
        res[0][0] = res[0][1] = res[1][0] = res[1][1] = 0;
        pthread_barrier_wait(&bar);
        pthread_barrier_wait(&bar);
        int w = 0;
        if (name[0] == 'M' && name[1] == 'P') w = (res[1][0] == 1 && res[1][1] == 0);           /* MP */
        else if (name[0] == 'S') w = (res[0][0] == 0 && res[1][0] == 0);                        /* SB */
        else if (name[0] == 'L' && name[1] == 'B') w = (res[0][0] == 1 && res[1][0] == 1);      /* LB */
        else if (name[0] == 'L' && name[1] == 'O' && name[2] == 'C' && name[3] == 'K' && name[4] == 'M')
            w = (res[1][1] == 0);                                                               /* LOCKMP weak: payload still 0 */
        else if (name[0] == 'L' && name[1] == 'O' && name[2] == 'C' && name[3] == 'K' && name[4] == 'S')
            w = (res[0][0] == 0 && res[1][0] == 0);                                              /* LOCKSB */
        if (w) ++weak_cnt;
    }
    pthread_join(t1, 0);
    pthread_join(t2, 0);
    pthread_barrier_destroy(&bar);
    printf("map=%s test=%-7s weak=%llu / %llu\n", map_name(), name,
           (unsigned long long)weak_cnt, (unsigned long long)iters);
}

static void run4(const char *name) {
    pthread_t t[4];
    pthread_barrier_init(&bar, 0, 5);
    weak_cnt = 0;
    pthread_create(&t[0], 0, iriw_w1, 0);
    pthread_create(&t[1], 0, iriw_w2, 0);
    pthread_create(&t[2], 0, iriw_r1, 0);
    pthread_create(&t[3], 0, iriw_r2, 0);
    for (uint64_t it = 0; it < iters; ++it) {
        V.x = V.y = V.f1 = V.f2 = 0;
        res[2][0] = res[2][1] = res[3][0] = res[3][1] = 0;
        pthread_barrier_wait(&bar);
        pthread_barrier_wait(&bar);
        if (res[2][0] == 1 && res[2][1] == 0 && res[3][0] == 1 && res[3][1] == 0) ++weak_cnt;
    }
    for (int i = 0; i < 4; ++i) pthread_join(t[i], 0);
    pthread_barrier_destroy(&bar);
    printf("map=%s test=%-7s weak=%llu / %llu\n", map_name(), name,
           (unsigned long long)weak_cnt, (unsigned long long)iters);
}

int main(int argc, char **argv) {
    if (argc > 1) iters = strtoull(argv[1], 0, 0);
    printf("# se64 arm-tso litmus  mapping=%s (%d)  iters=%llu  weak>0 diverges only on MP/LB/IRIW\n",
           map_name(), SE_TSO_MAP, (unsigned long long)iters);
    printf("# note: SB both-loads-0 is ALLOWED by x86-TSO (store buffering); LDAR/STLR suppresses it\n");
    run2("MP", mp_t1, mp_t2);
    run2("SB", sb_t1, sb_t2);
    run2("LB", lb_t1, lb_t2);
    run4("IRIW");
    run2("LOCKMP", lockmp_t1, lockmp_t2);
    run2("LOCKSB", locksb_t1, locksb_t2);
    if (timeout_cnt)
        printf("# WARNING: %llu LOCKMP spins timed out (harness bug, not a measurement)\n",
               (unsigned long long)timeout_cnt);
    return 0;
}
