/* Chained unwind fragments (UNW_FLAG_CHAININFO): ranges of code belonging to a root
 * function placed elsewhere (hot/cold split). Emitted by native_tier64.py
 * --merge-fragments/--frag-table into nt_frag.c (sorted by lo); weak defaults in
 * native_tier_rt64.c keep the runtime linkable when the table is absent. Diagnostic
 * only (SE64_NT_FRAGCOUNT=1 classifies nt_tail_dispatch64 targets); never a code path.
 * Standalone header on purpose: native_tier64.h is GENERATED (header64 template, and a
 * --tso/--vector-fp build shadows it with a variant in OUT/src), so a declaration here
 * would change that header's bytes in every build - including ones that never use
 * fragments.  With the flags OFF nothing includes this file at all. */
#ifndef SE64_NT_FRAG64_H
#define SE64_NT_FRAG64_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SeNtFragRange64 { uint64_t lo, hi, root; } SeNtFragRange64;
extern const SeNtFragRange64 se_nt_frag_ranges64[] __attribute__((visibility("hidden")));
extern const unsigned se_nt_frag_count64 __attribute__((visibility("hidden")));
static inline int nt_frag_of64(uint64_t t, uint64_t *root_out){
    unsigned lo=0, hi=se_nt_frag_count64;
    while(lo<hi){unsigned mid=(lo+hi)/2;
        if(t<se_nt_frag_ranges64[mid].lo)hi=mid;
        else if(t>=se_nt_frag_ranges64[mid].hi)lo=mid+1;
        else{if(root_out)*root_out=se_nt_frag_ranges64[mid].root;return 1;}}
    return 0;
}
/* Diagnostics getter (native_tier_rt64.c): out[0]=tail dispatches, out[1]=of those, targets
 * inside a chained fragment. Zeroes unless SE64_NT_FRAGCOUNT=1 armed the counter. */
void se64_nt_frag_stats64(uint64_t *out);
#ifdef __cplusplus
}
#endif
#endif
