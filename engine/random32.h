/* Microsoft CRT rand/srand sequence. State belongs to a guest thread/context;
 * do not share a host-global libc generator across guest threads. */
#ifndef SE64_RANDOM32_H
#define SE64_RANDOM32_H
#include "crt.h"
typedef struct{uint32_t value;}SeRandom32;
#define SE_RANDOM32_INITIALIZER {UINT32_C(1)}
static inline int se_srand_import(SeCpu*c,SeRandom32*state){
 if(c->error)return c->error;if(!state)return c->error=SE_TARGET;
 state->value=(uint32_t)se_winarg(c,0);return c->error?c->error:se_crt_return(c,0); /* Private void-return convention. */
}
static inline int se_rand_import(SeCpu*c,SeRandom32*state){
 if(c->error)return c->error;if(!state)return c->error=SE_TARGET;
 state->value=state->value*UINT32_C(214013)+UINT32_C(2531011);
 return se_crt_return(c,(state->value>>16)&UINT32_C(32767));
}
#endif
