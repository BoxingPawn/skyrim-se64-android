/* Plain and REP SCAS (SCASB/SCASW/SCASD/SCASQ, REPE/REPNE), 64-bit addressing.
 *
 * Retained bundle27 lift-stop audit (se64-vb-liftstops): of the 87 retained
 * stops, the SCAS group (scasd sites 0x140708ec4 in root 0x140708e91 and
 * 0x14160dce0 in root 0x14160dce0) is the only architecturally valid Win64
 * user-mode instruction form with no lifter claim. The remaining groups
 * (cli/in/out/iretd/retf/enter/outsb/scas-lookalikes, segment-register moves,
 * ah-index addressing, data blobs) are ring-0/16-bit encodings or data and
 * stay explicit stops.
 *
 * Canonical forms only (lift_ext_scas.py): addr_size==8, no segment override,
 * fixed [RDI] operand, AL/AX/EAX/RAX accumulator. SCAS is CMP acc, [RDI]:
 * flags = acc - [RDI] via the existing subtract model. The load faults before
 * any flag or pointer effect. Pointer step -size/+size per DF (flags bit 10,
 * 0x400, the same bit the REP STOS/MOVS helpers consume). Plain SCAS never
 * touches RCX. REP SCAS: RCX==0 executes nothing (flags unchanged); each
 * iteration loads, updates flags, decrements RCX, steps RDI, counts one step
 * (REP STOS policy), then exits early when REPE found !ZF or REPNE found ZF.
 * DF, MXCSR and unrelated registers stay untouched. Contract:
 * check_scas64.c against Unicorn x86-64 gold prepared by scas_cases64.py. */
#ifndef SE64_SCAS64_H
#define SE64_SCAS64_H
#include "runtime.h"

#define SE_SCAS_DF64 UINT64_C(0x400)

static inline int se_scas64(SeCpu *c, unsigned size) {
    uint64_t a, b;
    if (c->error) return c->error;
    b = se_load(c, c->r[7], size);
    if (c->error) return c->error;
    a = se_reg(c, 0, size * 8, 0);
    (void)se_sub(c, a, b, size * 8);
    c->r[7] += (c->flags & SE_SCAS_DF64) ? (uint64_t)-(int64_t)size : size;
    return SE_OK;
}

static inline int se_rep_scas64(SeCpu *c, unsigned size, int repe) {
    uint64_t a, b;
    if (c->error) return c->error;
    while (c->r[1]) {
        b = se_load(c, c->r[7], size);
        if (c->error) return c->error;
        a = se_reg(c, 0, size * 8, 0);
        (void)se_sub(c, a, b, size * 8);
        --c->r[1];
        c->r[7] += (c->flags & SE_SCAS_DF64) ? (uint64_t)-(int64_t)size : size;
        if (++c->steps > c->step_limit) return c->error = SE_STEPS;
        if (repe ? !se_cond(c, 4) : se_cond(c, 4)) break;
    }
    return SE_OK;
}
#endif
