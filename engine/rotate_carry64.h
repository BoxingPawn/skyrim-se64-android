/* RCL/RCR: rotate through carry, every count form (imm8 or CL), 8/16/32/64-bit
 * operands (lift_ext_rotcarry).  The (bits+1)-bit rotate cycle is evaluated in a
 * 128-bit field so no C shift ever reaches the word width; the count is masked
 * exactly like every other x86 rotate (0x1F, 0x3F with REX.W) and then taken
 * modulo (bits+1), because CF is part of the cycle.
 *
 * Flags per Intel SDM: CF is defined for every non-zero count, OF only for
 * count==1 (RCL: OF = MSB(result) ^ CF; RCR: OF = MSB(result) ^ MSB-1(result));
 * SF/ZF/AF/PF are architecturally undefined for rotates and are left undefined.
 * A count of 0 affects no flags and leaves the operand unchanged.
 * Verified against native x86 by check_rotcarry64.c and the memory-form oracle.
 */
#ifndef SE64_ROTATE_CARRY64_H
#define SE64_ROTATE_CARRY64_H
#include "runtime.h"

static inline int se_rclrcr(SeCpu *c, uint64_t a, uint64_t count, unsigned bits,
                            int right, uint64_t *result) {
    if (bits != 8 && bits != 16 && bits != 32 && bits != 64)
        return c->error = SE_TARGET; /* unmodelled width: explicit stop */
    unsigned masked = (unsigned)(count & (bits == 64 ? 63u : 31u));
    uint64_t m = se_mask(bits);
    a &= m;
    *result = a;
    if (!masked)
        return SE_OK; /* count 0: no flags, no operand change */
    unsigned n = masked % (bits + 1u);
    if (n) {
        unsigned cycle = bits + 1u;
        unsigned __int128 v = ((unsigned __int128)(c->flags & CF ? 1 : 0) << bits) | a;
        unsigned __int128 cmask = (((unsigned __int128)1 << cycle) - 1);
        unsigned __int128 rot = right ? ((v >> n) | (v << (cycle - n)))
                                      : ((v << n) | (v >> (cycle - n)));
        rot &= cmask;
        *result = (uint64_t)rot & m;
        c->flags = (c->flags & ~(uint64_t)CF) | (((uint64_t)(rot >> bits) & 1u) ? CF : 0);
    } /* n==0 (whole cycles): operand and CF return to their inputs */
    c->defined_flags = (c->defined_flags & ~(uint64_t)(OF | SF | ZF | AF | PF)) | CF;
    if (masked == 1) {
        uint64_t msb = (*result >> (bits - 1)) & 1u;
        uint64_t overflow = right ? (msb ^ ((*result >> (bits - 2)) & 1u))
                                  : (msb ^ (uint64_t)((c->flags & CF) ? 1 : 0));
        c->flags = (c->flags & ~(uint64_t)OF) | (overflow ? OF : 0);
        c->defined_flags |= OF;
    }
    return SE_OK;
}
#endif
