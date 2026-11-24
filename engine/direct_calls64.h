/* Opt-in direct transfer for INDIRECT guest edges inside an AOT body bundle
 * (generator switch `aot_bundle64.py --direct-calls`, runtime define
 * SE64_DIRECT_CALLS=1 on the bundle build, matching driver text emitted by
 * direct_calls_driver64.py). Default builds never include this file and keep
 * every byte of the previous dispatch path.
 *
 * What it does, in one sentence: a lifted bundle body remembers which body the
 * driver (dispatch) actually invoked for the last indirect transfer at that
 * call site, and the next transfer of the same guest target at the same site
 * becomes a plain C call to that same entry.
 *
 * Why this cannot invent a route:
 *  - the cache entry is not computed from the guest target. It is copied from
 *    the record the driver published immediately before it invoked a body of
 *    the whole-image bundle (se_body_bundle_call64). A target that the driver
 *    serves from the 14,261-case switch (immutable prefix AOT), from the
 *    post-prefix swap table, or from an import/thunk range never publishes, so
 *    it can never be cached here;
 *  - every hit re-checks the same gates the dispatch path evaluates around
 *    those routes (strict prefix serialized + dispatch armed, target outside
 *    the import/thunk range, stop-dump diagnostics closed, script-handler
 *    observer not interested, post-prefix swap not owning the target) WITHOUT
 *    calling into the driver: the driver publishes one lane word that
 *    snapshots every target-independent input (see the hoisted-gate block
 *    below), the site records the word it was published under, and the two
 *    per-transfer inputs (target range, per-CPU observer platform) stay inline.
 *    A gate that closes later, or a diagnostics profile that arms later,
 *    re-publishes the word and therefore turns every cached site back into the
 *    unchanged dispatch path on its very next use;
 *  - the transfer itself reuses the existing, already shipped direct-entry
 *    contract se_call_entry()/se_tail_entry(): the guest return address is
 *    stored through se_store() at RSP-8, the return prediction is pushed
 *    exactly as in se_call(), the C frame nests, TAIL_PENDING is drained, the
 *    post-return guest RSP is verified (c->rip == resume) and call_depth is
 *    bounded by c->call_limit. Nothing about the guest stack, registers,
 *    flags, MXCSR, steps or the SEH/longjmp behaviour changes;
 *  - a mid-run observer install is never missed: the gate requires that no
 *    shadow/trace platform is attached to the CPU (se_shadow_platform64(c)),
 *    which is the same predicate the memory/instruction observers use.
 *
 * Bounded host depth: a direct transfer nests one host frame, exactly like the
 * static direct binding that ships today (aot_bundle64.bind_direct_calls ->
 * se_call_entry), and is bounded by the unchanged c->call_limit.
 * Stop requests and turn yields stay per-instruction (se_step inside the
 * callee); a direct transfer only removes the driver's per-transfer
 * bookkeeping, not the in-body safepoint.
 */
#ifndef SE64_DIRECT_CALLS64_H
#define SE64_DIRECT_CALLS64_H
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*SeDirectEntry64)(struct SeCpu *);

/* Published by the driver once per successful bundle-route invocation. The
 * sequence word is a seqlock: odd while a publish is in flight, so a reader
 * that races a writer reports a miss instead of mixing two generations. */
typedef struct {
    uint32_t seq;
    uint64_t target;
    SeDirectEntry64 entry;
    uint64_t word;              /* lane word the driver served this route under */
    uint64_t *perf;             /* accounting slots live at publication */
} SeDirectLast64;

/* Driver symbols. Absent (older/other driver) => weak references are NULL and
 * every site keeps the unchanged dispatch path. */
__attribute__((weak, visibility("default"))) extern SeDirectLast64 se64_direct_last64;
__attribute__((weak, visibility("default"))) extern int se64_direct_gate64(struct SeCpu *, uint64_t);

#ifdef __cplusplus
}
#endif

/* ---- hoisted per-transfer gate: the driver lane word (R21 input78b) ----
 *
 * MEASURED (device G1, input78): the per-hit call into se64_direct_gate64 cost
 * 75-110 ARM instructions per indirect transfer (site wrapper + hit + ADRP
 * thunk + gate + accounting + note) while the gate refused 100% of the hits
 * under the play profile, so every rewritten site paid the full wrapper AND
 * the unchanged dispatch chain. The gate decision is now hoisted out of the
 * per-hit path the same way the memory windows hoist the region epoch: the
 * driver publishes ONE word that snapshots every target-independent routing
 * input, and a site entry additionally records the word that was live when the
 * driver published the transfer it served.
 *
 * The word is (generation << 32) | flags. The generation never decreases and
 * starts at 1 (0 = never published, refused by the positive PREFIX test), so a
 * site cannot mistake an unpublished lane for a valid one. The driver
 * re-publishes, bumping the generation, at EVERY change of an input the word
 * snapshots: dispatch arming, the strict-prefix transition, the perf
 * counters/timing arming, the stop-dump and script-handler diagnostics arming
 * (both lazily resolved from a fixed environment, so constant per run), the
 * post-prefix swap mode/state transition and the parallel-routes arming.
 *
 * Invariant (why a matching word proves the route): while the live word equals
 * the word copied at publication,
 *  - the strict prefix is over and dispatch is armed (PREFIX set, positive
 *    test, so the dispatcher would take the same bundle route at all),
 *  - the post-prefix swap table is the SAME immutable generation: the swap
 *    table is written only by se_postswap_init_locked64 (state 0->1->2, never
 *    rewritten), a swap-owned target is served by se_postswap_try64 BEFORE the
 *    bundle route and therefore can never be published, and any state or mode
 *    change (including the measurement override) re-publishes the word,
 *  - no timing frames, stop-dump ring or script-handler observer needs to see
 *    the transfer (their refuse bits are clear),
 *  - the process does not run parallel-all lanes (whose bundle invocation
 *    releases and re-acquires the exclusive turn around the entry), and
 *  - the perf counter state is unchanged, so the exact per-transfer accounting
 *    the sampler reports (dispatch / body_bundle / direct hits) keeps its
 *    meaning: a direct hit adds to the very counters the dispatcher adds to.
 * The two remaining per-transfer inputs are checked inline, not hoisted: the
 * target range (the site can only hold a bundle target, the range test is belt
 * and braces) and the per-CPU shadow/trace platform, which is exact per CPU
 * and therefore cannot be a process-wide word.
 *
 * The driver keeps exporting se64_direct_gate64 as the independent authority:
 * it re-evaluates the same inputs from live state (not from the word) and is
 * what the contract compares the hoisted fast path against. */
#define SE64_DIRECT_F_PREFIX64  0x01u  /* dispatch armed && strict prefix over */
#define SE64_DIRECT_F_PERF64    0x02u  /* plain perf counters run: count here */
#define SE64_DIRECT_F_TIMING64  0x10u  /* SE64_PERF_TIMING: per-dispatch ns => refuse */
#define SE64_DIRECT_F_STOPD64   0x20u  /* stop ring/signature armed => refuse */
#define SE64_DIRECT_F_SCRIPT64  0x40u  /* script-handler observer armed => refuse */
#define SE64_DIRECT_F_SWAP64    0x80u  /* post-prefix swap ready (per-target owner) */
#define SE64_DIRECT_F_PARALLEL64 0x100u /* parallel-all lanes => refuse */
#define SE64_DIRECT_REFUSE64    (SE64_DIRECT_F_TIMING64 | SE64_DIRECT_F_STOPD64 | \
                                 SE64_DIRECT_F_SCRIPT64 | SE64_DIRECT_F_PARALLEL64)
/* Exact accounting slots the driver publishes while the plain perf counters
 * run (index order is part of the driver/bundle pair, asserted by contract):
 * [0] dispatch total, [1] body-bundle invocations, [2] direct hits. */
typedef struct {
    uint32_t seq;               /* odd while a publish is in flight */
    uint32_t gen;               /* never 0 after the first publish */
    uint32_t flags;
    uint64_t *perf;             /* NULL unless SE64_DIRECT_F_PERF64 */
} SeDirectLane64;
__attribute__((weak, visibility("default"))) extern SeDirectLane64 se64_direct_lane64;
/* Driver hook: (re)publishes the lane word. NULL (older driver) => the bundle
 * never publishes a word and every site keeps the unchanged dispatch path. */
extern void (*se64_direct_lane_publish64)(void) __attribute__((weak, visibility("default")));

/* ---- unconditional bind/refusal report (R21 input78s/78b) ----------------
 * Device arm G1/G2 showed NO se64_direct* line at all while every transfer
 * went through the gate, so the run could not tell "binding" from "refusing
 * for reason X". The exported gate therefore counts every call by FIRST
 * refusal reason into one process-wide record (relaxed adds; the gate route
 * is the cold fallback of the hoisted design and the per-hit path of the
 * input78 bundle), and the driver prints the record below plus the live lane
 * word every 15 s from one detached reporter thread - no env key, no sampler,
 * ~100 relaxed adds per 15 s window on the refusing profile.
 *
 * Nothing here changes a routing decision, a guest-visible effect or any
 * struct layout above: it is a new, separate weak record. Reason codes are
 * stable (printed by name index) and MUST keep the refusal order of
 * se64_direct_gate64_inner (first refusing reason wins). */
enum {
    SE64_DIRECT_R_ALLOW64 = 0,   /* gate allowed the direct transfer */
    SE64_DIRECT_R_UNARMED64,     /* dispatch not armed or strict prefix not over */
    SE64_DIRECT_R_IMPORT64,      /* import/redist/driver-resident target range */
    SE64_DIRECT_R_SHADOW64,      /* observer/trace platform attached to the CPU */
    SE64_DIRECT_R_STOPD64,       /* stop-dump ring/signature armed (SE64_STOPDUMP) */
    SE64_DIRECT_R_SCRIPT64,      /* script-handler observer armed */
    SE64_DIRECT_R_TIMING64,      /* SE64_PERF_TIMING frames need dispatch_impl */
    SE64_DIRECT_R_PARALLEL64,    /* parallel-all lanes own the turn */
    SE64_DIRECT_R_SWAP64,        /* post-prefix swap owns the target */
    SE64_DIRECT_R_COUNT64
};
typedef struct {
    uint64_t gate_calls;                    /* every exported-gate invocation */
    uint64_t allowed;                       /* reason == ALLOW */
    uint64_t refuse[SE64_DIRECT_R_COUNT64]; /* per-reason refusals (ALLOW slot unused) */
} SeDirectReport64;
__attribute__((weak, visibility("default"))) extern SeDirectReport64 se64_direct_report64;
static inline void se64_direct_report_reason64(unsigned reason) {
    if (!&se64_direct_report64) return;
    __atomic_add_fetch(&se64_direct_report64.gate_calls, 1, __ATOMIC_RELAXED);
    if (reason == SE64_DIRECT_R_ALLOW64)
        __atomic_add_fetch(&se64_direct_report64.allowed, 1, __ATOMIC_RELAXED);
    else if (reason < SE64_DIRECT_R_COUNT64)
        __atomic_add_fetch(&se64_direct_report64.refuse[reason], 1, __ATOMIC_RELAXED);
}
/* One diagnostic line: lane word decoded by input + gate counters by reason +
 * the sampler's exact triple while plain perf counters run (lane.perf points
 * at the driver's Se64PerfCounters dispatch/body_bundle/direct_hits members,
 * the same slots the hoisted fast path adds to). An unstable lane read (a
 * publish in flight) is retried and then reported with busy=1. */
static inline void se64_direct_lane_line64(FILE *out) {
    if (!out) return;
    SeDirectReport64 z = {0, 0, {0}}, r = &se64_direct_report64 ? se64_direct_report64 : z;
    uint32_t gen = 0, flags = 0, busy = 0;
    const uint64_t *perf = 0;
    if (&se64_direct_lane64) {
        for (unsigned tries = 0; tries < 4; ++tries) {
            uint32_t a = __atomic_load_n(&se64_direct_lane64.seq, __ATOMIC_ACQUIRE);
            if (a & 1u) { busy = 1; continue; }
            gen = __atomic_load_n(&se64_direct_lane64.gen, __ATOMIC_RELAXED);
            flags = __atomic_load_n(&se64_direct_lane64.flags, __ATOMIC_RELAXED);
            perf = __atomic_load_n(&se64_direct_lane64.perf, __ATOMIC_RELAXED);
            if (__atomic_load_n(&se64_direct_lane64.seq, __ATOMIC_ACQUIRE) == a) { busy = 0; break; }
            busy = 1;
        }
    }
    fprintf(out,
        "se64_direct_lane64 line gen=%u flags=%u busy=%u prefix=%d perf=%d timing=%d "
        "stopdump=%d script=%d swap=%d parallel=%d gate=%llu allow=%llu "
        "ref_unarmed=%llu ref_import=%llu ref_shadow=%llu ref_stopdump=%llu ref_script=%llu "
        "ref_timing=%llu ref_parallel=%llu ref_swap=%llu perf_dispatch=%llu perf_body=%llu "
        "perf_direct=%llu\n",
        (unsigned)gen, (unsigned)flags, (unsigned)busy,
        !!(flags & SE64_DIRECT_F_PREFIX64), !!(flags & SE64_DIRECT_F_PERF64),
        !!(flags & SE64_DIRECT_F_TIMING64), !!(flags & SE64_DIRECT_F_STOPD64),
        !!(flags & SE64_DIRECT_F_SCRIPT64), !!(flags & SE64_DIRECT_F_SWAP64),
        !!(flags & SE64_DIRECT_F_PARALLEL64),
        (unsigned long long)r.gate_calls, (unsigned long long)r.allowed,
        (unsigned long long)r.refuse[SE64_DIRECT_R_UNARMED64],
        (unsigned long long)r.refuse[SE64_DIRECT_R_IMPORT64],
        (unsigned long long)r.refuse[SE64_DIRECT_R_SHADOW64],
        (unsigned long long)r.refuse[SE64_DIRECT_R_STOPD64],
        (unsigned long long)r.refuse[SE64_DIRECT_R_SCRIPT64],
        (unsigned long long)r.refuse[SE64_DIRECT_R_TIMING64],
        (unsigned long long)r.refuse[SE64_DIRECT_R_PARALLEL64],
        (unsigned long long)r.refuse[SE64_DIRECT_R_SWAP64],
        (unsigned long long)(perf ? perf[0] : 0), (unsigned long long)(perf ? perf[1] : 0),
        (unsigned long long)(perf ? perf[2] : 0));
}

/* One cache entry per generated indirect call/tail site (static storage in the
 * body translation unit). Keyed by the guest target only; validity comes from
 * the driver-published lane word on every use. Several guest threads may fill
 * the same site concurrently, so the pair is published under a seqlock: a
 * reader that races a writer reports a miss instead of mixing two generations
 * (a stale entry with a fresh target would call the wrong body). */
typedef struct {
    uint32_t seq;
    uint64_t target;
    SeDirectEntry64 entry;
    uint64_t word;              /* lane word live at publication (see above) */
    uint64_t *perf;             /* accounting slots live at publication */
} SeDirectSite64;

static inline void se64_direct_publish64(uint64_t target, SeDirectEntry64 entry) {
    if (!&se64_direct_last64 || !entry) return;
    SeDirectLast64 *v = &se64_direct_last64;
    /* Older driver (no lane record): publish without a word; the positive
     * PREFIX test then keeps every site on the unchanged dispatch path. */
    uint64_t word = 0; uint64_t *perf = NULL;
    if (&se64_direct_lane64) {
        /* The first publication on a route also publishes the lane word (the
         * driver installs the hook through a static initializer - no ELF
         * constructor anywhere in this pair): one load + test on the dispatch
         * path, a full publish only once per process. */
        if (!__atomic_load_n(&se64_direct_lane64.gen, __ATOMIC_ACQUIRE) &&
            se64_direct_lane_publish64) se64_direct_lane_publish64();
        word = __atomic_load_n(&se64_direct_lane64.flags, __ATOMIC_ACQUIRE) |
               ((uint64_t)__atomic_load_n(&se64_direct_lane64.gen, __ATOMIC_ACQUIRE) << 32);
        perf = __atomic_load_n(&se64_direct_lane64.perf, __ATOMIC_ACQUIRE);
    }
    uint32_t s = __atomic_load_n(&v->seq, __ATOMIC_RELAXED);
    __atomic_store_n(&v->seq, s + 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&v->target, target, __ATOMIC_RELAXED);
    __atomic_store_n(&v->entry, entry, __ATOMIC_RELAXED);
    __atomic_store_n(&v->word, word, __ATOMIC_RELAXED);
    __atomic_store_n(&v->perf, perf, __ATOMIC_RELAXED);
    __atomic_store_n(&v->seq, s + 2u, __ATOMIC_RELEASE);
}

/* The hoisted gate: a handful of instructions, no call, no TLS. Everything
 * that can change the decision is either in the site (target, entry, publish
 * word), in the driver's one lane word, or exact per CPU. */
static inline int se_direct_site_hit64(SeDirectSite64 *s, SeCpu *c, uint64_t target,
                                      SeDirectEntry64 *out) {
    if (!s || !c) return 0;
    uint32_t a = __atomic_load_n(&s->seq, __ATOMIC_ACQUIRE);
    if (a & 1u) return 0;
    uint64_t t = __atomic_load_n(&s->target, __ATOMIC_RELAXED);
    SeDirectEntry64 e = __atomic_load_n(&s->entry, __ATOMIC_RELAXED);
    uint64_t w = __atomic_load_n(&s->word, __ATOMIC_RELAXED);
    uint64_t *perf = __atomic_load_n(&s->perf, __ATOMIC_RELAXED);
    if (__atomic_load_n(&s->seq, __ATOMIC_ACQUIRE) != a) return 0;
    if (t != target || !e) return 0;
    /* imports, redist thunks and driver-resident API bodies keep the dispatcher */
    if (target >= UINT64_C(0x700000000000)) return 0;
    if (!&se64_direct_lane64) return 0;             /* older driver: no word */
    uint64_t live = __atomic_load_n(&se64_direct_lane64.flags, __ATOMIC_ACQUIRE) |
                    ((uint64_t)__atomic_load_n(&se64_direct_lane64.gen, __ATOMIC_ACQUIRE) << 32);
    if (live != w) return 0;                        /* any routing input moved */
    if (!(w & SE64_DIRECT_F_PREFIX64)) return 0;    /* positive: never unpublished */
    if (w & SE64_DIRECT_REFUSE64) return 0;         /* timing/stop/script/lanes */
    /* an attached observer/trace platform must see every transfer (per CPU) */
    if (se_shadow_platform64(c)) return 0;
    if (w & SE64_DIRECT_F_PERF64) {                 /* keep the sampler exact */
        if (!perf) return 0;
        __atomic_add_fetch(&perf[0], 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&perf[1], 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&perf[2], 1, __ATOMIC_RELAXED);
    }
    *out = e;
    return 1;
}

/* Copy the driver's last publication into this site. Never derives an entry. */
static inline void se_direct_site_note64(SeDirectSite64 *s, uint64_t target) {
    if (!s || !&se64_direct_last64) return;
    SeDirectLast64 *v = &se64_direct_last64;
    uint32_t a = __atomic_load_n(&v->seq, __ATOMIC_ACQUIRE);
    if (a & 1u) return;
    uint64_t t = __atomic_load_n(&v->target, __ATOMIC_RELAXED);
    SeDirectEntry64 e = __atomic_load_n(&v->entry, __ATOMIC_RELAXED);
    if (__atomic_load_n(&v->seq, __ATOMIC_ACQUIRE) != a) return;
    if (!e || t != target) return;
    uint64_t word = __atomic_load_n(&v->word, __ATOMIC_RELAXED);
    uint64_t *perf = __atomic_load_n(&v->perf, __ATOMIC_RELAXED);
    uint32_t w = __atomic_load_n(&s->seq, __ATOMIC_RELAXED);
    __atomic_store_n(&s->seq, w + 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&s->target, t, __ATOMIC_RELAXED);
    __atomic_store_n(&s->entry, e, __ATOMIC_RELAXED);
    __atomic_store_n(&s->word, word, __ATOMIC_RELAXED);
    __atomic_store_n(&s->perf, perf, __ATOMIC_RELAXED);
    __atomic_store_n(&s->seq, w + 2u, __ATOMIC_RELEASE);
}

/* Indirect CALL (CALL reg / CALL [mem]) at one emitted site. */
static inline int se_call_site(SeCpu *c, uint64_t target, uint64_t resume, SeDirectSite64 *s) {
    SeDirectEntry64 entry;
    if (se_direct_site_hit64(s, c, target, &entry)) return se_call_entry(c, target, resume, entry);
    int rc = se_call(c, target, resume);
    if (!rc && !c->error) se_direct_site_note64(s, target);
    return rc;
}

/* Indirect JMP (tail transfer) at one emitted site. */
static inline int se_tail_site(SeCpu *c, uint64_t target, SeDirectSite64 *s) {
#ifdef SE64_TAIL_TRAMPOLINE
    SeDirectEntry64 entry;
    if (se_direct_site_hit64(s, c, target, &entry)) return se_tail_entry(c, target, entry);
#endif
    int rc = se_tail(c, target);
    if ((rc == SE_OK || rc == SE_TAIL_PENDING) && !c->error) se_direct_site_note64(s, target);
    return rc;
}
#endif
