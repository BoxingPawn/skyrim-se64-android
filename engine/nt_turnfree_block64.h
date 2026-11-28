/* SE64 turn-free BLOCKING protocol (R21 se64-glm-par3 step 2, plan 4.10/6 phase 5.2).
 *
 * A parallel-NT thread calling a DIRECT|TURNFREE import may still LAZILY hold the process
 * turn (bec2c2c1: NT keeps the turn and gives it up only at a 262144-step quantum when
 * someone waits). A blocking primitive must never sleep with the turn held (threadsafe2
 * rule 4.4 / plan 4.10 "blocking imports never block while holding a lock"):
 * se64_nt_tf_block64() drops exactly that lazily-held turn and se64_nt_tf_unblock64()
 * re-takes it, so the wait itself runs holding nothing but the primitive's own leaf gate.
 *
 * Discriminator (why this is exactly the NT direct-call case and nothing else):
 *   - se64_nt_turnfree_flag64: set once at parallel arming, monotonic, never cleared;
 *   - se64_nt_active64 > 0: this host thread is inside an se64_nt_try64 NT activation
 *     (nt_driver64.h bumps it around f(c); the stress harness bumps it around its calls);
 *   - se64_nt_callout_nest64 == 0: NOT inside a guest callback reached from an import
 *     (se64_nt_callout_enter64 counts every se_call/tail-dispatch call-out; the device
 *     arm N3 rule: guest callbacks keep the turn - the import's host frames below them
 *     still own driver state);
 *   - turn->held: the lazy hold itself.
 * Tier-0 dispatch-routed calls reach the same wrappers with active == 0 (main loop) or
 * nest > 0 (call-out from NT): both make block64 a no-op, so serial NT and Tier-0 behave
 * exactly as before. Lock order everywhere: native leaf gate taken AFTER the turn is
 * released and released BEFORE the turn is re-taken (leaf-gate -> turn), and no gate is
 * ever held across the blocking call itself.
 *
 * One instance per link unit (weak, the law of runtime.h's weak TLS export): the driver,
 * the extracted wrapper fragment and the phase-5.2 stress harness share the state. */
#ifndef SE64_NT_TURNFREE_BLOCK64_H
#define SE64_NT_TURNFREE_BLOCK64_H
#include "nt_turnfree_ctx64.h"
#if defined(__aarch64__) && defined(SE64_MANAGED_BACKING64) && defined(SE64_POSTPREFIX_SWAP_DEFAULT) && !defined(SE64_NO_LOCAL_EXEC_TLS)
#define SE64_NT_TF_TLS_LE64 __attribute__((tls_model("local-exec")))
#else
#define SE64_NT_TF_TLS_LE64
#endif
/* NT activation depth on this host thread (se64_nt_try64 brackets f(c) with it). */
__attribute__((weak)) _Thread_local unsigned se64_nt_active64 SE64_NT_TF_TLS_LE64;
/* Guest call-out depth (se64_nt_callout_enter64/leave64; was a static of nt_driver64.h -
 * shared now so wrapper fragments and the harness see the same counter). */
__attribute__((weak)) _Thread_local unsigned se64_nt_callout_nest64 SE64_NT_TF_TLS_LE64;
/* Bound by the driver at parallel arming to its turn impls (se64_nt_turn_release_fn64 /
 * se64_nt_turn_acquire_fn64, injected by nt_driver_patch64.py); the harness binds its own.
 * Invariant: flag == 1 => both bound (arming binds them BEFORE the release store of the
 * flag; block64/unblock64 only run when the flag is observed 1 with acquire). */
__attribute__((weak)) int (*se64_nt_tf_release64)(void *);
__attribute__((weak)) int (*se64_nt_tf_acquire64)(void *);
/* 1 = the turn WAS lazily held and is now released (the caller MUST unblock afterwards);
 * 0 = nothing was released (serial / Tier-0 / inside a guest call-out / already free /
 * not armed). In every 0 case the caller either already holds no turn or is exactly the
 * serial path that keeps its original leave/enter protocol. */
static inline __attribute__((always_inline)) int se64_nt_tf_block64(void *cpu){
    if(!__builtin_expect(__atomic_load_n(&se64_nt_turnfree_flag64,__ATOMIC_ACQUIRE),0))return 0;
    if(!cpu||se64_nt_active64==0||se64_nt_callout_nest64!=0)return 0;
    if(!se64_nt_tf_release64)return 0;
    return se64_nt_tf_release64(cpu)==1;
}
/* R21 se64-opus-turn4: se64.nt letter 'u' = LAZY TF UNBLOCK (live, set by the nt_driver64.h applier
 * in parallel mode only; 0 = today's re-take). Device evidence (Odin o19 ntdiag): ~30 % of a JobThread's
 * ~940 turn entries/s and main's 62k SwitchToThread re-takes per 60 s were 'tfu' = this re-take after
 * a turn-free WFSO / Sleep / _Thrd_sleep / SwitchToThread / contended CS-SRW-mutex wait, although the NT
 * code that follows usually needs no turn. With 'u' the wake does NOT re-take: the CPU continues in
 * exactly the state of a back-edge quantum drop (the leave impl already bound the SHARED region view,
 * next_yield = max), and the next boundary that really needs the turn takes it - a turn-bound call-out
 * (enter hook, or the 'l' burst route + its re-take boundaries), a turn-bound direct row (turn hooks),
 * the activation end (se64_nt_try64). block64 only drops at nest 0 inside an NT activation, so the
 * caller of a dropping wrapper is always NT code (never a Tier-0 body or an import host frame).
 * View law (tfrace1): a CPU that did NOT re-take must not refresh (refresh = snapshot re-sync, valid only
 * under the turn) - se64_nt_tf_unblock_lazy64 clears *dropped on the skip, so the callers' unchanged
 * `if(dropped)se_execution_refresh(c,turn)` runs exactly when the turn was really re-held. */
__attribute__((weak)) int se64_nt_tf_lazyub64;
/* R21 loadfast1: se64.jobwake token 'stt' (parsed by jobwake64.h) - the generated tf SwitchToThread
 * drops the lazily held turn only when another guest thread waits (Sleep(0) shape); 0 = always drop. */
__attribute__((weak)) int se64_jobwake_stt64;
__attribute__((weak)) uint64_t se64_nt_tf_lazyub_skips64;
/* Re-take what block64 released (or, with 'u', deliberately not). Returns 0 ok / -1 failed (caller sets
 * its stop); *dropped stays 1 iff the turn is held again (refresh it), 0 after a lazy skip. */
static inline __attribute__((always_inline)) int se64_nt_tf_unblock_lazy64(void *cpu,int *dropped){
    if(!*dropped)return 0;
    if(__builtin_expect(__atomic_load_n(&se64_nt_tf_lazyub64,__ATOMIC_ACQUIRE),0)){
        *dropped=0;
        __atomic_fetch_add(&se64_nt_tf_lazyub_skips64,1,__ATOMIC_RELAXED);
        return 0;
    }
    if(!se64_nt_tf_acquire64)return -1;
    return se64_nt_tf_acquire64(cpu)==1?0:-1;
}
/* by-value form (the generated tf wrappers: CS enter, Sleep/SwitchToThread, _Thrd_sleep - none of them
 * refreshes afterwards, so the same lazy skip applies without any change of the driver text) */
static inline __attribute__((always_inline)) int se64_nt_tf_unblock64(void *cpu,int dropped){
    return se64_nt_tf_unblock_lazy64(cpu,&dropped);
}
/* Bound by the driver at parallel arming (before the flag's release store, like the two
 * pointers above): 1 iff this CPU's host thread holds the process turn right now (1 when the
 * CPU has no turn context - keeps the turn-bound route). */
__attribute__((weak)) int (*se64_nt_tf_held64)(void *);
/* Turn-free direct-call context: parallel armed AND inside an NT activation AND either not
 * inside a guest call-out, OR inside one while this thread does NOT hold the turn. The second
 * case exists since R21 livelock1 (2cca744a): an NT activation re-entered through a plain guest
 * dispatch call-out (nest >= 1, import_depth == 0) may release the turn at a back-edge quantum;
 * the wrapper's turn-bound body would then run WITHOUT the turn (arm N3q: EnterCriticalSection
 * at 0x141030d80 -> SE_TARGET at boot). Without the turn the turn-free variant is the only
 * correct route; with the turn held at nest >= 1 the turn-bound body stays (N3 rule unchanged:
 * callbacks under an import host frame never release, so they always hold the turn here).
 * The wrapper tf branches (nt_import_fns64.py, step 2) route on this. */
static inline __attribute__((always_inline)) int se64_nt_tf_ctx64(void *cpu){
    if(!__builtin_expect(__atomic_load_n(&se64_nt_turnfree_flag64,__ATOMIC_ACQUIRE),0))return 0;
    if(!cpu||se64_nt_active64==0)return 0;
    if(se64_nt_callout_nest64==0)return 1;
    return se64_nt_tf_held64!=0&&se64_nt_tf_held64(cpu)==0;
}
/* R21 tfrace1 (arm N3z, 2026-11-15): the REGION VIEW law of a CPU that runs without the turn.
 *
 * A CPU that is not a parallel lane keeps a lock-free SNAPSHOT view (regions + region_count,
 * region_gate/region_count_shared NULL) - safe only under the se_execution_refresh invariant
 * "all publishers hold the same process turn": while this CPU HOLDS the turn no publisher can
 * run, so its snapshot cannot go stale. Parallel NT breaks exactly that premise: the CPU runs
 * long stretches WITHOUT the turn (lazy release, dropped at a back-edge quantum, re-taken at
 * the next call-out) and the turn-free imports still do guest accesses (se_store/se_load ->
 * se_ptr) in that state. Publishers rewrite the shared registry in place under the heap's
 * regions_gate (se_heap_map append; se_vm_commit/decommit removes every span descriptor of the
 * touched reservation with swap-with-last and appends the merged set at the end - "Registry
 * users hold the same execution turn", vm64.h) and update only the CALLING CPU's snapshot, so
 * the turn-free CPU scans a stale prefix of the same array: a region appended after its last
 * refresh, or moved to a higher index, is invisible -> SE_MEMORY for an address that is valid
 * process-wide (N3z: tf EnterCriticalSection stored the CS fields at 0x900000088 inside a guest
 * VM region another thread had just re-published; relaunch passed -> race).
 *
 * Law (exactly what parallel lanes get from guest_threads.h at birth): while this CPU does NOT
 * hold the turn, its view is the LIVE shared registry (region_gate + region_count_shared), so
 * se_ptr takes the registry rdlock and reads the live count - no stale prefix, and no torn
 * descriptor read racing a swap-with-last either. When it re-takes the turn it returns to the
 * lock-free snapshot (refresh + clear), because a turn holder can never race a publisher and
 * the serial Tier-0 path must keep its unlocked fast path. Parallel turns keep their own
 * binding untouched (their snapshot is never consulted while the shared view is bound).
 *
 * R21 tfrace2 (arms O2b/O2c/O2d): that "never" is a POLICY of the import table, not a property
 * of the machine. The 9 registry-publisher rows (VirtualAlloc/VirtualFree/HeapAlloc/HeapFree/
 * malloc/free/calloc/_aligned_malloc/_aligned_free) rewrite the shared registry under their own
 * gate and had graduated SE_IMP_TURNFREE64, so they published with NO turn while turn holders
 * (and CPUs with a lazily-held turn inside an uncontested tf import - an uncontended tf
 * EnterCriticalSection never drops it) scanned their stale lock-free prefix: a span appended or
 * re-appended beyond the reader's count = SE_MEMORY for a valid address, and a swap-with-last
 * could tear a descriptor read into a wrong host pointer. nt_import_fns64.py therefore keeps
 * every row that reaches a registry write DIRECT but TURN-BOUND (tier 2, the publish happens
 * under the turn) and refuses to build if any turn-free row still reaches one; the d3dtf 'b'
 * bridge keeps the same law for its own publishers (Map/Unmap are classify==3). A "re-check on
 * miss under the registry lock" would NOT close this hole: it cannot repair a torn HIT.
 *
 * Callers: the driver's turn impls (nt_driver_patch64.py) - shared64 immediately BEFORE every
 * turn release that leaves this CPU executing (leave impl, quantum impl), snapshot64 right
 * after every acquire. Idempotent, no allocation, no lock taken here.
 *
 * Typed: needs the complete SeCpu (runtime.h) and SeExecutionTurn/SeHeap (execution_state64.h,
 * heap64.h), i.e. the execution.h include order. Standalone consumers of this header (the
 * truth-table checks, which pass a void*) do not get them; the helpers compile away there. */
#if defined(SE64_RUNTIME_H) && defined(SE64_EXECUTION_STATE64_H) && defined(SE64_HEAP64_H)
static inline __attribute__((always_inline)) void se64_nt_tf_view_shared64(SeCpu *c,SeExecutionTurn *t){
    if(!c||!t||!t->space||t->parallel||c->region_gate||c->region_count_shared)return;
#ifdef SE64_REGION_GATES64_H
    /* R21 gatebr1: the CPU's own registered reader gate when se64.gatebr is on (else the shared gate) */
    c->region_gate=se_region_gate_bind64(c,&t->space->regions_gate);c->region_count_shared=&t->space->count;
#else
    c->region_gate=&t->space->regions_gate;c->region_count_shared=&t->space->count;
#endif
}
static inline __attribute__((always_inline)) void se64_nt_tf_view_snapshot64(SeCpu *c,SeExecutionTurn *t){
    if(!c||!t||t->parallel)return;
    c->region_gate=NULL;c->region_count_shared=NULL;
    if(t->space){c->regions=t->space->regions;c->region_count=t->space->count;}
}
#endif
#endif
