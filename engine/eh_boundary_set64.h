/* SE64_EH_BOUNDARY_SET64: per-dispatch control-boundary deny-set
 * (eh_boundary_set64.h / eh_boundary_set64.py).
 *
 * eh_glue64.h arms one setjmp on the OUTERMOST dispatch of a CPU
 * (se_eh_dispatch_boundary64) so a guest C++ throw or SEH fault raised inside
 * an import can escape the translated host call chain (se_eh_transfer64 longjmps
 * to it). An import that provably cannot raise, cannot unwind and cannot call
 * back into guest code never needs that boundary: nothing it executes can
 * reach se_eh_transfer64, so skipping the arm for it is exactly the nested
 * dispatch path the same import already takes inside a guest call chain.
 *
 * This header is the lookup half: a bitmap over the provider thunk band
 * (0x7001000000 + 16*i, i < slots) with one bit per thunk. The build step
 * (eh_boundary_set64.py) derives the bits from the generated driver's own
 * dispatch case bodies plus an explicit allow-list of import families, proves
 * every member is an import of the pinned image and refuses every address whose
 * body mentions an EH/raise/callback/guest-call entry point.
 *
 * The lookup is branch-predictable and O(1): one subtraction, one compare, one
 * shift, one load. A target outside the band, or a band address beyond the
 * built slot count, is NOT in the set (the boundary stays armed), so a driver
 * whose dispatch switch routes a new thunk by hand can never lose its boundary
 * by accident.
 */
#ifndef SE64_EH_BOUNDARY_SET64_H
#define SE64_EH_BOUNDARY_SET64_H

#include <stdint.h>

typedef struct SeEhBoundarySet64 {
    const uint64_t *words;   /* bitmap, one bit per thunk slot */
    unsigned word_count;
    uint64_t base;           /* first thunk address of the band */
    unsigned stride_shift;   /* log2 of the thunk stride in bytes */
    unsigned slots;          /* number of thunk slots covered by the bitmap */
} SeEhBoundarySet64;

/* 1 = this target may skip the outermost control boundary. */
static inline int se_eh_boundary_safe64(const SeEhBoundarySet64 *set, uint64_t target) {
    if (!set || !set->words || target < set->base) return 0;
    uint64_t offset = target - set->base;
    if (offset >= ((uint64_t)set->slots << set->stride_shift)) return 0;
    if (offset & ((UINT64_C(1) << set->stride_shift) - 1)) return 0; /* unaligned: never in the set */
    unsigned slot = (unsigned)(offset >> set->stride_shift);
    if (slot >= set->slots) return 0;
    return (int)((set->words[slot >> 6] >> (slot & 63)) & 1u);
}

/* 1 = the boundary is needed (the unchanged path). Written as the driver's own
 * gate so the generated text has exactly one decision point. */
static inline int se_eh_boundary_needed64(const SeEhBoundarySet64 *set, uint64_t target) {
    return !se_eh_boundary_safe64(set, target);
}

#endif /* SE64_EH_BOUNDARY_SET64_H */
