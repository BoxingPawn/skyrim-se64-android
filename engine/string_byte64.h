/* Plain (non-REP) byte string ops CMPSB/STOSB/LODSB, 64-bit addressing.
 *
 * Lift sweep RVA 0x0800000-0x0c00000 (se64-vb-liftsweep3): the range's only
 * non-x87 untranslated forms were cmpsb (5 sites, 0x140a656a2..0x140a656b2),
 * stosb (0x140bfe029) and lodsb (0x140bfe071). The two x87 sites of the range
 * (fstp m80 0x140bfe091, fidivr m32 0x140bfe099) stay explicit stops: there is
 * no x87 model.
 *
 * Fixed-register canonical forms: the extension claims only addr_size==8,
 * F2/F3-free, segment-free, displacement-free [RSI]/[RDI] shapes, so no operand
 * shape can be misclaimed. Pointer step -1/+1 per DF (flags bit 10, 0x400 -
 * the same bit the REP STOS and REP MOVS helpers consume). Both loads fault before
 * any flag or pointer effect; a store faults before its pointer step. CMPSB
 * updates exactly the ARITH flags via the existing 8-bit subtract model;
 * STOSB/LODSB change no flags. Unrelated registers, DF, MXCSR stay untouched.
 * Contract: check_stringbyte64.c against Unicorn x86-64 gold. */
#ifndef SE64_STRING_BYTE64_H
#define SE64_STRING_BYTE64_H
#include "runtime.h"

#define SE_STRINGBYTE_DF64 UINT64_C(0x400)

static inline int se_cmpsb64(SeCpu *c) {
    uint64_t a, b;
    if (c->error) return c->error;
    a = se_load(c, c->r[6], 1);
    b = se_load(c, c->r[7], 1);
    if (c->error) return c->error;
    (void)se_sub(c, a, b, 8);
    c->r[6] += (c->flags & SE_STRINGBYTE_DF64) ? UINT64_MAX : UINT64_C(1);
    c->r[7] += (c->flags & SE_STRINGBYTE_DF64) ? UINT64_MAX : UINT64_C(1);
    return SE_OK;
}

static inline int se_stosb64(SeCpu *c) {
    if (c->error) return c->error;
    se_store(c, c->r[7], c->r[0] & UINT64_C(0xff), 1);
    if (c->error) return c->error;
    c->r[7] += (c->flags & SE_STRINGBYTE_DF64) ? UINT64_MAX : UINT64_C(1);
    return SE_OK;
}

static inline int se_lodsb64(SeCpu *c) {
    uint64_t a;
    if (c->error) return c->error;
    a = se_load(c, c->r[6], 1);
    if (c->error) return c->error;
    se_put(c, 0, 8, 0, a);
    c->r[6] += (c->flags & SE_STRINGBYTE_DF64) ? UINT64_MAX : UINT64_C(1);
    return SE_OK;
}
#endif
