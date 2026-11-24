/* Parallel-NT context test for generated wrapper guards (R21 se64-glm-par2, plan 4.10/6 phase 5.2).
 *
 * In parallel NT mode (se64.nt '2') NT code runs WITHOUT the process turn, so a CPU that is
 * executing guest code can have turn->held == 0. Generated import wrappers guard with
 * `if(!child_dispatch_armed||!turn||!turn->held) stop` - a turn-identity check that must accept
 * exactly one more context: this CPU is running NT code while parallel NT is armed. The flag is
 * set once by nt_driver64.h at arming (monotonic 0 -> 1, never cleared) with release semantics
 * after the parallel turn hooks are installed; wrappers read it acquire. A wrapper that observed
 * a stale 0 would stop an import that parallel mode promised to serve, so the pair is not
 * relaxed; the tso1 device study measured acquire loads at plain-load cost on the target SoC.
 *
 * The generated driver and the phase-5.2 stress harness include this same header, so the guard
 * rewrite (`!turn->held` -> `!(turn->held||se64_nt_turnfree_ctx64(c))`) and the test it calls
 * cannot drift apart. With the flag 0 (serial NT / Tier-0 / unpatched driver) the rewritten
 * guard is value-identical to the original text. */
#ifndef SE64_NT_TURNFREE_CTX64_H
#define SE64_NT_TURNFREE_CTX64_H
/* One instance per link unit: weak definition (same law as runtime.h's weak TLS index export)
 * so the generated driver and the phase-5.2 stress harness (which compiles the extracted
 * wrapper fragment as its own TU) share the flag the harness flips between the serial and
 * parallel sections. 0 unless parallel NT armed (nt_driver64.h sets it). */
__attribute__((weak)) int se64_nt_turnfree_flag64;
static inline int se64_nt_turnfree_ctx64(void *cpu){
    return __builtin_expect(__atomic_load_n(&se64_nt_turnfree_flag64,__ATOMIC_ACQUIRE),0)&&cpu!=0;
}
#endif
