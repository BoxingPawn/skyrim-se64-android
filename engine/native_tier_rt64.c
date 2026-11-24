/* Native tier runtime glue: exact call/return protocol at NT boundaries and the entry lookup.
 * See docs/PLAN-SE64-NATIVE-TIER.md 4.4/4.5/4.7. */
#include "native_tier64.h"
#include "native_tier_table64.h"
#include "nt_import_table64.h"
#include "nt_frag64.h"
#include <stdio.h>
#include <stdlib.h>

/* ---- phase 5 parallel NT: turn hooks from the driver (NULL = serial NT under the turn, unchanged) ---------------
 * enter: 1 = acquired, 0 = nothing to do (already held / unbound CPU), -1 = error (C->error set).
 * leave: 1 = released, 0 = nothing held. Every non-NT transfer from NT code (se_call, tail dispatch) runs under
 * the turn; NT code itself runs without it. */
static int (*nt_turn_enter64)(SeCpu*);
static int (*nt_turn_leave64)(SeCpu*,int);
static int (*nt_turn_quantum64)(SeCpu*);
__attribute__((visibility("default"))) void se64_nt_set_turn_hooks64(int (*enter)(SeCpu*), int (*leave)(SeCpu*,int),
                                                                    int (*quantum)(SeCpu*)){
    __atomic_store_n(&nt_turn_quantum64, quantum, __ATOMIC_RELEASE);
    __atomic_store_n(&nt_turn_leave64, leave, __ATOMIC_RELEASE);
    __atomic_store_n(&nt_turn_enter64, enter, __ATOMIC_RELEASE);
}
static inline int nt_turn_in64(SeCpu *C){
    int (*en)(SeCpu*)=__atomic_load_n(&nt_turn_enter64,__ATOMIC_ACQUIRE);
    return en?en(C):0;
}
static inline void nt_turn_out64(SeCpu *C,int entered){
    /* always called after an nt_turn_in64 that did not fail: the driver keeps its per-thread call-out nesting
     * count balanced (callbacks reached inside a call-out stay under the turn) and releases what it acquired */
    int (*lv)(SeCpu*,int)=__atomic_load_n(&nt_turn_leave64,__ATOMIC_ACQUIRE);if(lv)lv(C,entered>0);
}

/* ---- direct import calls (plan 4.6) --------------------------------------------------------
 * The driver (nt_import_fns64.py, SE64_IMPORT_FNS_BUILD=1) hands its import table over at
 * arming: one se_imp_<thunk> function per switch-routed import plus the flags that say which
 * ones provably cannot raise/unwind/callback. A call site the generator marked as a direct
 * import looks the function up here; 0 (table not installed, entry not direct, older driver)
 * keeps se_call, i.e. the unchanged dispatch chain. */
static const SeImportEntry64 *volatile nt_import_table64;
static unsigned nt_import_installed64;
static int (*nt_exit_pending64)(void);

__attribute__((visibility("default"))) int se64_nt_set_imports64(const SeImportEntry64 *entries, unsigned count) {
    if (!entries || !count) return 0;
    for (unsigned i = 0; i < count; ++i) /* canonical order: index i <-> thunk base+16*i */
        if (entries[i].thunk != UINT64_C(0x7001000000) + ((uint64_t)i << 4)) return -1;
    unsigned callable = 0;
    for (unsigned i = 0; i < count; ++i)
        if (entries[i].fn && (entries[i].flags & SE_IMP_DIRECT64)) ++callable;
    __atomic_store_n(&nt_import_table64, entries, __ATOMIC_RELEASE);
    __atomic_store_n(&nt_import_installed64, count, __ATOMIC_RELEASE);
    return (int)callable;
}

__attribute__((visibility("default"))) void se64_nt_set_exit_poll64(int (*pending)(void)) {
    __atomic_store_n(&nt_exit_pending64, pending, __ATOMIC_RELEASE);
}

__attribute__((visibility("default"))) SeImpFn64 se64_nt_import64(unsigned index) {
    const SeImportEntry64 *t = __atomic_load_n(&nt_import_table64, __ATOMIC_ACQUIRE);
    if (!t || index >= __atomic_load_n(&nt_import_installed64, __ATOMIC_ACQUIRE)) return 0;
    const SeImportEntry64 *e = &t[index];
    return (e->flags & SE_IMP_DIRECT64) && (e->flags & SE_IMP_TURNFREE64) ? e->fn : 0;
}

/* Direct rows that are not turn-free: parallel NT runs them under the legacy turn (the hooks keep
 * the driver's call-out nesting balanced: callbacks reached inside the import stay under the turn,
 * device arm N3 rule). Without turn hooks (serial NT) this is the plain direct call of before. */
__attribute__((visibility("default"))) SeImpFn64 se64_nt_import_turn64(unsigned index) {
    const SeImportEntry64 *t = __atomic_load_n(&nt_import_table64, __ATOMIC_ACQUIRE);
    if (!t || index >= __atomic_load_n(&nt_import_installed64, __ATOMIC_ACQUIRE)) return 0;
    const SeImportEntry64 *e = &t[index];
    return (e->flags & SE_IMP_DIRECT64) && !(e->flags & SE_IMP_TURNFREE64) ? e->fn : 0;
}

__attribute__((visibility("default"))) int se64_nt_import_turn_call64(SeCpu *C, SeImpFn64 fn) {
    if (!fn) { if (!C->error) C->error = SE_TARGET; return C->error; }
    int entered = nt_turn_in64(C);
    if (NT_UNLIKELY(entered < 0)) return C->error ? C->error : (C->error = SE_TARGET);
    int rc = fn(C);
    nt_turn_out64(C, entered);
    return rc;
}

__attribute__((visibility("default"))) unsigned se64_nt_import_count64(void) {
    return __atomic_load_n(&nt_import_installed64, __ATOMIC_ACQUIRE);
}

/* ---- R21 ntbridge1: bridge-bank direct call-out (opt-in --bridge-direct sites) ------------------------------
 * The driver hands ONE entry here at arming (after se64_nt_arm64, beside the import-table handoff):
 * (c, target, resume, rsp0); resume != 0 selects the CALL protocol (the return address to push,
 * exactly nt_se_call64), resume == 0 the TAIL protocol (rsp0 = the activation's entry RSP, exactly
 * nt_tail_dispatch64). The entry runs the driver's bridge route semantics itself and returns
 * SE_NTBRIDGE_FALLBACK64 when it did not serve the call; se64_nt_bridge_try64 (native_tier64.h,
 * inlined into every generated site) turns that into "not served" so the site falls back to the
 * unchanged se_call / nt_tail_dispatch64 chain. The entry pointer is an exported DATA symbol the
 * generated sites load directly - no per-call wrapper hop. NULL (older driver, handoff refused) =
 * every call not served: byte-identical. */
__attribute__((visibility("default"))) SeNtBridgeFn64 volatile se64_nt_bridge_fn64;
__attribute__((visibility("default"))) int se64_nt_set_bridge_call64(SeNtBridgeFn64 fn) {
    if (!fn) return 0;
    __atomic_store_n(&se64_nt_bridge_fn64, fn, __ATOMIC_RELEASE);
    return 1;
}

/* A non-zero callee result or a return to an address other than the pushed one. Non-zero results
 * bubble unchanged (errors, non-local transfers that already counted a prediction miss). A plain
 * return to a different address is handled exactly like an se_ret prediction miss: predictions are
 * abandoned and the outer dispatcher continues at C->rip with the complete state in C. */
__attribute__((cold,noinline)) int nt_bubble64(SeCpu *C,int rc,uint64_t resume){
    {static unsigned logs; /* diagnostic: where a callee did not return to its pushed address */
     if(__atomic_fetch_add(&logs,1,__ATOMIC_RELAXED)<64)
        fprintf(stderr,"nt64_bubble rc=%d rip=0x%llx expected=0x%llx rsp=0x%llx misses=%llu depth=%u\n",rc,
                (unsigned long long)C->rip,(unsigned long long)resume,(unsigned long long)C->r[4],
                (unsigned long long)C->return_prediction_misses,(unsigned)C->return_prediction_depth);}
    if(rc)return rc;
    se_return_prediction_clear64(C);++C->return_prediction_misses;
    return SE_TAIL_PENDING;
}

/* ---- chained-fragment tail-dispatch diagnostics (SE64_NT_FRAGCOUNT=1) -----------------------
 * A tail target inside a chained unwind fragment (UNW_FLAG_CHAININFO hot/cold split) is code of
 * another function reached mid-frame: the dispatched Tier-0 body runs the fragment - and possibly
 * the rest of its parent - UNDER THE TURN in the parallel profile. With --merge-fragments those
 * transfers are compiled into local gotos; this counter quantifies what remains. The table is
 * emitted by native_tier64.py (--merge-fragments/--frag-table, nt_frag.c); weak defaults keep
 * every older build linkable and make the check two loads + a branch when disabled. */
__attribute__((visibility("hidden"),weak)) const SeNtFragRange64 se_nt_frag_ranges64[]={};
__attribute__((visibility("hidden"),weak)) const unsigned se_nt_frag_count64=0;
static int nt_fragcount_on64(void){
    static int on=-1;
    if(__builtin_expect(on<0,0)){const char*e=getenv("SE64_NT_FRAGCOUNT");on=(e&&*e=='1')?1:0;}
    return on;
}
static uint64_t nt_frag_stats64[3];  /* total tails, fragment tails, fragment roots seen */

/* Guest tail jump from an NT activation to a target without an NT function. The current guest
 * return slot is the activation's return address: give the Tier-0 target the same prediction a
 * caller's se_call would have pushed, dispatch (looping over trampoline tail edges), and return
 * with C->rip = the popped return address. */
#undef se_call
/* se_call (runtime.h) with diagnostics: identical protocol; logs (bounded) any error status or a return
 * to an address other than the pushed resume. */
int nt_se_call64(SeCpu *C,uint64_t target,uint64_t resume){
    uint64_t rsp_before=C->r[4];unsigned depth=C->return_prediction_depth;uint64_t misses=C->return_prediction_misses;
    int entered=nt_turn_in64(C);
    if(NT_UNLIKELY(entered<0))return C->error?C->error:(C->error=SE_TARGET);
    int rc=se_call(C,target,resume);
    nt_turn_out64(C,entered);
    if(NT_UNLIKELY(rc&&rc!=SE_TAIL_PENDING)||NT_UNLIKELY(rc==SE_TAIL_PENDING&&C->return_prediction_misses!=misses)){
        static unsigned logs;
        if(__atomic_fetch_add(&logs,1,__ATOMIC_RELAXED)<64)
            fprintf(stderr,"nt64_se_call target=0x%llx resume=0x%llx rc=%d error=%d rip=0x%llx rsp_before=0x%llx rsp=0x%llx "
                    "misses=%llu->%llu depth=%u->%u\n",(unsigned long long)target,(unsigned long long)resume,rc,C->error,
                    (unsigned long long)C->rip,(unsigned long long)rsp_before,(unsigned long long)C->r[4],
                    (unsigned long long)misses,(unsigned long long)C->return_prediction_misses,depth,
                    (unsigned)C->return_prediction_depth);
    }
    return rc;
}

int nt_tail_dispatch64(SeCpu *C,uint64_t target,uint64_t rsp0){
    if(!C->dispatch){C->error=SE_TARGET;C->rip=target;return C->error;}
    if(NT_UNLIKELY(nt_fragcount_on64())){
        /* diagnostics only (SE64_NT_FRAGCOUNT=1): how many NT tail dispatches land inside a
         * chained fragment - each runs its Tier-0 body under the turn in the parallel profile.
         * Two relaxed atomics + a lookup off the hot path; nothing happens when disabled. */
        __atomic_fetch_add(&nt_frag_stats64[0],1,__ATOMIC_RELAXED);
        uint64_t frag_root;
        if(nt_frag_of64(target,&frag_root)){
            unsigned seen=(unsigned)__atomic_fetch_add(&nt_frag_stats64[1],1,__ATOMIC_RELAXED);
            if(seen<32)
                fprintf(stderr,"nt64_frag_tail#%u target=0x%llx root=0x%llx ra=0x%llx\n",seen,
                        (unsigned long long)target,(unsigned long long)frag_root,
                        (unsigned long long)*(const uint64_t*)(uintptr_t)rsp0);
        }
    }
    uint64_t ra=*(const uint64_t*)(uintptr_t)rsp0;
    unsigned mark=C->return_prediction_depth;
    /* se_return_prediction_push64 with rsp_after = rsp0+8 (the activation's own return), valid for
     * tails from any stack depth inside the activation (unresolved switch jumps included). */
    if(C->return_prediction_overflow)++C->return_prediction_overflow;
    else if(C->return_prediction_depth>=SE_RETURN_PREDICTION_CAP64){se_return_prediction_clear64(C);C->return_prediction_overflow=1;}
    else{SeReturnPrediction64*p=&C->return_predictions[C->return_prediction_depth++];p->guest_return=ra;p->guest_rsp_after=rsp0+8;p->host_continuation=se_return_host_continuation64;}
    uint64_t misses=C->return_prediction_misses;
    int entered=nt_turn_in64(C);
    if(NT_UNLIKELY(entered<0))return C->error?C->error:(C->error=SE_TARGET);
    int rc=C->dispatch(C,target);
    while(rc==SE_TAIL_PENDING&&C->return_prediction_misses==misses)rc=C->dispatch(C,C->rip);
    nt_turn_out64(C,entered);
    /* finish: pop our hint if the callee did not consume it (rsp_after is rsp0+8 here). */
    if(C->return_prediction_depth>mark){SeReturnPrediction64*p=&C->return_predictions[C->return_prediction_depth-1];
        if(p->guest_return==ra&&p->guest_rsp_after==C->r[4])--C->return_prediction_depth;else{se_return_prediction_clear64(C);++C->return_prediction_misses;}}
    if(NT_UNLIKELY(rc&&(rc!=SE_TAIL_PENDING||C->return_prediction_misses!=misses))){
        static unsigned logs;
        if(__atomic_fetch_add(&logs,1,__ATOMIC_RELAXED)<64)
            fprintf(stderr,"nt64_tail target=0x%llx ra=0x%llx rsp0=0x%llx rc=%d error=%d rip=0x%llx rsp=0x%llx misses=%llu->%llu\n",
                    (unsigned long long)target,(unsigned long long)ra,(unsigned long long)rsp0,rc,C->error,
                    (unsigned long long)C->rip,(unsigned long long)C->r[4],(unsigned long long)misses,
                    (unsigned long long)C->return_prediction_misses);
    }
    if(rc==SE_TAIL_PENDING&&C->return_prediction_misses!=misses)return rc;
    if(rc){C->error=rc;return rc;}
    return SE_OK;
}

__attribute__((visibility("default"))) void se64_nt_frag_stats64(uint64_t *out){
    out[0]=__atomic_load_n(&nt_frag_stats64[0],__ATOMIC_RELAXED);
    out[1]=__atomic_load_n(&nt_frag_stats64[1],__ATOMIC_RELAXED);
}

__attribute__((visibility("default"))) SeNtFn64 se64_nt_lookup64(uint64_t entry){
    unsigned lo=0,hi=se_nt_entry_count64;
    while(lo<hi){unsigned mid=(lo+hi)/2;uint64_t e=se_nt_entries64[mid].entry;
        if(e==entry)return se_nt_entries64[mid].fn;if(e<entry)lo=mid+1;else hi=mid;}
    return 0;
}

/* Back-edge scheduler poll slow path: the same step-limit stop and scheduler safepoint the
 * Tier-0 per-instruction boundary would reach (at a coarser, loop-iteration granularity).
 * The process-exit duty of the per-dispatch chain runs here when the driver installed its
 * exit poll: direct import calls skip the chain, so the poll is where the thread notices. */
int nt_poll_slow64(SeCpu *C){
    if(C->error)return C->error;
    if(C->steps>C->step_limit)return C->error=SE_STEPS;
    {int (*pending)(void)=__atomic_load_n(&nt_exit_pending64,__ATOMIC_ACQUIRE);
     if(pending){int rc=(*pending)();if(rc)return C->error=rc;}} /* SE_PROCESS_EXIT from the driver */
    /* parallel NT: no turn is held here, so there is no quantum to give back (the scheduler safepoint
     * would act on a turn this CPU does not own) */
    {int (*q)(SeCpu*)=__atomic_load_n(&nt_turn_quantum64,__ATOMIC_RELAXED);
     if(q){if(q(C)<0)return C->error?C->error:(C->error=SE_TARGET);}   /* parallel: lazy turn release */
     else if(C->safepoint){int rc=C->safepoint(C);if(rc)return C->error=rc;}}
    return C->error;
}

#include <stdio.h>
__attribute__((cold,noinline)) int nt_error64(SeCpu *C,uint64_t pc){
    static unsigned logs;
    if(__atomic_fetch_add(&logs,1,__ATOMIC_RELAXED)<32)
        fprintf(stderr,"nt64_error_after_call pc=0x%llx error=%d rip=0x%llx rsp=0x%llx\n",(unsigned long long)pc,C->error,
                (unsigned long long)C->rip,(unsigned long long)C->r[4]);
    C->rip=pc;return C->error;
}
