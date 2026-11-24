/* SE64_QUIET_PRELUDE64: one fused dispatch-diagnostic word (dispatch_prelude64.py).
 *
 * Every dispatch of the generated driver (471 k/frame in-world, se64-ds-rtdiet2
 * item 5) used to evaluate the same chain of independently cached diagnostic
 * gates before and after dispatch_impl: the SeStopCall64 frame initialisation,
 * the stop-dump pair, the contention-scope pair, the perf-timing pair, the
 * script-observer target scan and the cart-pose gate. All of them are pure
 * HOST-side bookkeeping: with every facility disarmed they change no guest
 * state, no SeCpu field, no memory, no return status. This header folds the
 * whole chain into ONE word that is computed once per process and is monotonic
 * (a facility can only be armed later, never disarmed), so a single relaxed
 * load plus two tests decides "no diagnostic facility is armed" and the caller
 * takes the unchanged-success path without any of the per-facility checks.
 *
 * Bits are deliberately derived from the *environment only* (SE64_STOPDUMP,
 * SE64_SCRIPT_INPUT_DIAG, SE64_CARTPOSE_DIAG, SE64_CONTENTION) and from the
 * live perf atomics, never from lazily initialised per-thread state: a word
 * computed by the first dispatch of an early thread must not be able to hide a
 * facility that a *later* thread initialises. `live` carries the only bits that
 * can be armed after the first dispatch (the perf sampler is monotonic 0->1).
 *
 * A caller must only use the quiet answer when the runtime conditions that are
 * NOT part of the word (the parallel lane bracket of execution.h) are also
 * provably closed; that test stays at the call site, in the unchanged form.
 */
#ifndef SE64_DISPATCH_PRELUDE64_H
#define SE64_DISPATCH_PRELUDE64_H

#include <stdint.h>

#define SE64_DQ_STOPDUMP   (UINT64_C(1) << 0) /* SE64_STOPDUMP!=0: ring record / call capture */
#define SE64_DQ_SCRIPT     (UINT64_C(1) << 1) /* SE64_SCRIPT_INPUT_DIAG=1: handler frames */
#define SE64_DQ_CARTPOSE   (UINT64_C(1) << 2) /* SE64_CARTPOSE_DIAG=1: cart-pose/route frames */
#define SE64_DQ_CONTENTION (UINT64_C(1) << 3) /* SE64_CONTENTION=1: contention scope rows */
#define SE64_DQ_TIMING     (UINT64_C(1) << 4) /* SE64_PERF_TIMING=1: dispatch ns frames */
#define SE64_DQ_ALL        (SE64_DQ_STOPDUMP | SE64_DQ_SCRIPT | SE64_DQ_CARTPOSE | \
                            SE64_DQ_CONTENTION | SE64_DQ_TIMING)
/* Sentinel for "not computed yet". Never returned by se_dq_compose64() and never
 * treated as quiet, so a partially initialised word can only cost a slow path. */
#define SE64_DQ_UNSET      (UINT64_C(1) << 63)

typedef struct SeDispatchQuiet64 {
    /* Fused facility word. 0 = every facility disarmed (the quiet profile). */
    uint64_t word;
    /* Evidence counters. inits is 1 per process (concurrent first dispatches of
     * two threads may both compute it; the value is a pure function of the
     * environment, so the stores are idempotent). miss counts the dispatches
     * that took the unchanged slow path, i.e. everything that was NOT quiet. */
    uint64_t inits;
    uint64_t miss;
} SeDispatchQuiet64;

/* Pure composition of the environment-derived facility bits. */
static inline uint64_t se_dq_compose64(int stopdump, int script, int cartpose,
                                       int contention, int timing) {
    uint64_t w = 0;
    if (stopdump) w |= SE64_DQ_STOPDUMP;
    if (script) w |= SE64_DQ_SCRIPT;
    if (cartpose) w |= SE64_DQ_CARTPOSE;
    if (contention) w |= SE64_DQ_CONTENTION;
    if (timing) w |= SE64_DQ_TIMING;
    return w & SE64_DQ_ALL;
}

/* One relaxed load + one OR on the hot path.
 *   q      : per-process fused state (driver-owned, zero initialised)
 *   probe  : called ONCE per process; returns the environment-derived bits
 *            (se_dq_compose64 of the env probes)
 *   live   : bits armed after the first dispatch (perf timing); monotonic
 * Returns the fused facility word: 0 only when every per-facility check of the
 * dispatch prelude would have taken its early-out. The caller owns the miss
 * accounting (se_dq_miss64) so a call-site condition such as the parallel lane
 * bracket is counted exactly once. */
static inline uint64_t se_dq_word64(SeDispatchQuiet64 *q, uint64_t (*probe)(void), uint64_t live) {
    uint64_t w = __atomic_load_n(&q->word, __ATOMIC_RELAXED);
    if (__builtin_expect(w == SE64_DQ_UNSET, 0)) {
        w = (probe ? (*probe)() : 0u) & SE64_DQ_ALL;
        __atomic_add_fetch(&q->inits, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&q->word, w, __ATOMIC_RELAXED);
    }
    return w | (live & SE64_DQ_ALL); /* monotonic: a late arm is never lost */
}

/* Slow-path accounting for a quiet answer that had to be overridden by a
 * call-site condition (the parallel lane bracket). Same counter, same meaning:
 * "this dispatch did not take the slim path". */
static inline void se_dq_miss64(SeDispatchQuiet64 *q) {
    __atomic_add_fetch(&q->miss, 1u, __ATOMIC_RELAXED);
}

#endif /* SE64_DISPATCH_PRELUDE64_H */
