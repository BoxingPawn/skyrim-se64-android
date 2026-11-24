/* Diagnostic landing counters for NT leaf/itail replay candidates (R21 ntleaf1).
 * Added to generated units ONLY by the nt_leaf_instrument64.py textual post-pass and only
 * when the units are compiled with -DNT_LEAF_COUNTERS and linked with nt_leaf_counters64.c.
 * NEVER part of a game build: the counters only prove which replayed capsule rows exercise
 * a --leaf-targets NT function or an --itail-fast indirect tail; the exactness candidate is
 * built WITHOUT them. */
#ifndef NT_LEAF_COUNTERS64_H
#define NT_LEAF_COUNTERS64_H
#ifdef NT_LEAF_COUNTERS
#include <stdint.h>
extern uint64_t nt_cnt_leaf_new_calls64, nt_cnt_leaf_old_calls64, nt_cnt_leaf_new_tails64,
    nt_cnt_leaf_old_tails64, nt_cnt_itail_fast64, nt_cnt_itail_dispatch64;
#define NT_CNT64(x) (__atomic_fetch_add(&nt_cnt_##x##64, 1, __ATOMIC_RELAXED))
#else
#define NT_CNT64(x) ((void)0)
#endif
#endif
