/* Opt-in pure-register span code generation. No SeCpu/guest ABI changes. */
#ifndef SE64_REGISTER_SPAN64_H
#define SE64_REGISTER_SPAN64_H
#include "runtime.h"
#include "execution_state64.h"
#ifdef __cplusplus
extern "C" {
#endif
int se_execution_safepoint_dispatch64(SeCpu*) __attribute__((weak));
#ifdef __cplusplus
}
#endif

/* The generated fast span has no memory operations, calls, callbacks, FP,
 * traps or control transfers. Each architectural output is published before
 * the next ordinary instruction boundary. Unknown scheduler hooks, observers,
 * errors and near limits always run the original instruction path.
 *
 * Recognize the exported scheduler identity independently of the body's
 * INLINE_SAFEPOINT profile: ordinary boundaries need not expand just to
 * prove these spans. Missing exports/other callbacks retain the slow path. */
static inline __attribute__((always_inline)) int se_register_span_ready64(SeCpu*c,uint64_t count){
#ifdef SE64_INLINE_SAFEPOINT
    return se_step_block_fast64(c,count);
#else
    if(!count||c->error||c->steps>c->step_limit||count>c->step_limit-c->steps)return 0;
    SeShadowPlatform64*s=se_shadow_platform64(c);
    if(s&&(s->trace||s->observer))return 0;
    if(!c->safepoint)return 1;
    if(c->safepoint!=se_execution_safepoint_dispatch64)return 0;
    SeExecutionTurn*t=(SeExecutionTurn*)c->execution_context;
    return t&&(t->parallel||(t->held&&t->quantum&&t->next_yield>c->steps&&
                            count<t->next_yield-c->steps));
#endif
}

/* Only writes that are live at the span exit are emitted. All architectural
 * flags, including stored values of undefined flags, remain exact on exit.
 * kind: 0 ADD, 1 SUB/NEG/CMP, 2 logic/TEST, 3 INC, 4 DEC. */
static inline __attribute__((always_inline)) uint64_t se_register_span_alu64(
        uint64_t*f,uint64_t*d,uint64_t a,uint64_t b,unsigned bits,unsigned kind,uint64_t live){
    uint64_t mask=bits==64?UINT64_MAX:(UINT64_C(1)<<bits)-1;
    uint64_t sign=UINT64_C(1)<<(bits-1);a&=mask;b&=mask;
    uint64_t r=(kind==0||kind==3?a+b:kind==1||kind==4?a-b:a)&mask;
    uint64_t flags=0;
    if(live&ZF)flags|=!r?ZF:0;
    if(live&SF)flags|=r&sign?SF:0;
    if(live&PF)flags|=!__builtin_parity((unsigned)(r&255))?PF:0;
    if(kind!=2){
        if(live&AF)flags|=(a^b^r)&16?AF:0;
        if(live&CF)flags|=(kind==0||kind==3?r<a:a<b)?CF:0;
        if(live&OF)flags|=(kind==0||kind==3?~(a^b)&(a^r)&sign:(a^b)&(a^r)&sign)?OF:0;
    }
    *f=(*f&~live)|flags;
    *d=(*d&~live)|(kind==2?live&~(uint64_t)AF:live);
    return r;
}
#endif
