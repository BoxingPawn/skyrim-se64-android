/* CODEGEN10 "play" profile: per-basic-block step accounting.
 *
 * Opt-in and header-only; runtime.h / SeCpu / canonical lifted bodies are
 * unchanged. A generated block calls se_play_enter64(c,N) once at its leader.
 * It returns 1 and pre-adds N to c->steps only when every one of the N
 * instruction boundaries would be a no-op in the ordinary path: no pending
 * error, step limit not reached within the block, no instruction/memory
 * observer or trace, and the cooperative scheduler would neither yield nor
 * stop inside the block (identical predicate to se_step_block_fast64). Any
 * other case returns 0 and the block keeps the verbatim legacy per-instruction
 * boundary (se_play_slow64 = observe + se_step). The caller passes
 * se_shadow_platform64(c) so the cached-TLS pass can rewrite that call. */
#ifndef SE64_BLOCK_PLAY64_H
#define SE64_BLOCK_PLAY64_H
#include <stdint.h>
#include "runtime.h"
#include "execution_state64.h"
#ifdef __cplusplus
extern "C" {
#endif
int se_execution_safepoint_dispatch64(SeCpu*) __attribute__((weak));
#ifdef __cplusplus
}
#endif
/* Optional statistics build (-DSE64_PLAY_STATS64): counts proven/unproven blocks and pre-accounted
 * steps process-wide and prints them once at exit. Never part of a production profile. */
#ifdef SE64_PLAY_STATS64
#include <stdio.h>
unsigned long long se_play_stats64[3] __attribute__((weak,visibility("default")));
__attribute__((weak)) void se_play_stats_report64(void){
    static int done;if(__atomic_exchange_n(&done,1,__ATOMIC_RELAXED))return;
    fprintf(stderr,"SE64_PLAY_STATS fast_blocks=%llu slow_blocks=%llu fast_steps=%llu\n",se_play_stats64[0],se_play_stats64[1],se_play_stats64[2]);
}
__attribute__((destructor)) static void se_play_stats_dtor64(void){se_play_stats_report64();}
#define SE_PLAY_STAT_FAST64(n) do{__atomic_fetch_add(&se_play_stats64[0],1,__ATOMIC_RELAXED);__atomic_fetch_add(&se_play_stats64[2],(n),__ATOMIC_RELAXED);}while(0)
#define SE_PLAY_STAT_SLOW64() __atomic_fetch_add(&se_play_stats64[1],1,__ATOMIC_RELAXED)
#else
#define SE_PLAY_STAT_FAST64(n) ((void)0)
#define SE_PLAY_STAT_SLOW64() ((void)0)
#endif
/* Optional same-process A/B control (compile with -DSE64_PLAY_MODE_CONTROL64=symbol):
 * a weak driver-exported int; zero selects the verbatim legacy boundary, nonzero
 * (or an absent export) enables the play profile. Default builds omit the check. */
#ifdef SE64_PLAY_MODE_CONTROL64
#ifdef __cplusplus
extern "C" {
#endif
extern int SE64_PLAY_MODE_CONTROL64 __attribute__((weak));
#ifdef __cplusplus
}
#endif
#define SE_PLAY_MODE_OFF64() (&SE64_PLAY_MODE_CONTROL64&&!__atomic_load_n(&SE64_PLAY_MODE_CONTROL64,__ATOMIC_RELAXED))
#else
#define SE_PLAY_MODE_OFF64() 0
#endif
#ifdef SE64_PLAY_ENTER_NOINLINE64
#define SE_PLAY_ENTER_ATTR64 __attribute__((noinline))
#else
#define SE_PLAY_ENTER_ATTR64 __attribute__((always_inline))
#endif
static inline SE_PLAY_ENTER_ATTR64 int se_play_enter64(SeCpu*c,uint64_t count,SeShadowPlatform64*s){
    if(SE_PLAY_MODE_OFF64()||__builtin_expect(c->error,0)||c->steps>c->step_limit||count>c->step_limit-c->steps)goto slow;
    if(s&&(s->trace||s->observer))goto slow;
    if(c->safepoint){
        if(c->safepoint!=se_execution_safepoint_dispatch64)goto slow;
        SeExecutionTurn*t=(SeExecutionTurn*)c->execution_context;
        if(!t)goto slow;
        if(!t->parallel&&!(t->held&&t->quantum&&t->next_yield>c->steps&&count<t->next_yield-c->steps))goto slow;
    }
    c->steps+=count;
    SE_PLAY_STAT_FAST64(count);
    return 1;
slow:
    SE_PLAY_STAT_SLOW64();
    return 0;
}
/* The unmodified legacy boundary: observer before se_step. */
static __attribute__((noinline)) int se_play_slow64(SeCpu*c,uint64_t pc){
    se_instruction_observe64(c,pc);
    return se_step(c);
}
#endif
