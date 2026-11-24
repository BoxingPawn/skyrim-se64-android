/* Optional removal of redundant instruction-observer resolution within a
 * block already proved observer-free by se_step_block_fast64. Never cache an
 * observer pointer or change SeCpu. The environment is a startup profile;
 * unset, malformed or zero values retain every original observer call. */
#ifndef SE64_BLOCK_OBSERVER64_H
#define SE64_BLOCK_OBSERVER64_H
#include <stdlib.h>
#include "runtime.h"
static inline int se_block_observer_enabled64(void){
    static int enabled=-1;
    int mode=__atomic_load_n(&enabled,__ATOMIC_ACQUIRE);
    if(mode<0){
        const char*v=getenv("SE64_BLOCK_OBSERVER_GUARD");
        int parsed=v&&v[0]=='1'&&v[1]=='\0',expected=-1;
        __atomic_compare_exchange_n(&enabled,&expected,parsed,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
        mode=__atomic_load_n(&enabled,__ATOMIC_ACQUIRE);
    }
    return mode;
}
/* Share the ordinary boundary path rather than copying its observer/TLS and
 * scheduler logic at every original instruction in a guarded body. Keep the
 * observer before se_step, including its ability to change budgets/state. */
static __attribute__((noinline)) int se_block_slow_boundary64(SeCpu*c,uint64_t pc){
    se_instruction_observe64(c,pc);
    return se_step(c);
}
#endif
