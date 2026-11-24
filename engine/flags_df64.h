/* STD/CLD: set/clear DF (flags bit 10, 0x400) and nothing else (lift_ext_rotcarry).
 * DF is consumed by the lifted string operations (se_rep_stos* in runtime.h and
 * se_rep_movs64), which step their pointers by -size/+size per DF; check_rotcarry64.c
 * proves the direction change end to end against native x86. */
#ifndef SE64_FLAGS_DF64_H
#define SE64_FLAGS_DF64_H
#include "runtime.h"

#define SE_DF64 UINT64_C(0x400)

static inline int se_df64(SeCpu *c, int set) {
    if (set) c->flags |= SE_DF64;
    else c->flags &= ~SE_DF64;
    c->defined_flags |= SE_DF64;
    return SE_OK;
}
#endif
