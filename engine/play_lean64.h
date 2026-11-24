/* CODEGEN13 (--play-lean): one out-of-line legacy boundary per body TU.
 *
 * A play body keeps the ordinary per-instruction boundary verbatim for the case its block
 * proof failed (`!se_pf64`). Emitted inline, that arm costs the RIP store, the call setup and
 * the error return at EVERY instruction of the body; `--play-lean` folds all of them into this
 * single function, which performs exactly the same two operations in the same order:
 * store c->rip, then run the unmodified observer+step boundary (se_play_slow64).
 *
 * It is declared `static` and `noinline` on purpose: a body is one translation unit, so the
 * bundle ends up with one copy per body (instead of one copy per instruction), and the call
 * cannot be inlined back into the fast chain. Nothing else about the body changes; the
 * faulting landing pads (PF_/PX_) and the final instruction keep their original text.
 */
#ifndef SE64_PLAY_LEAN64_H
#define SE64_PLAY_LEAN64_H
#include "block_play64.h"
/* Slow (unproved) side of an interior play instruction: identical to the previously inlined
 * `c->rip=PC; if(se_play_slow64(c,PC))return c->error;` arm. Returns the exact se_step status so
 * the caller can `return c->error` unchanged. */
static __attribute__((noinline)) int se_play_legacy64(SeCpu *c, uint64_t pc) {
    c->rip = pc;
    return se_play_slow64(c, pc);
}
#endif
