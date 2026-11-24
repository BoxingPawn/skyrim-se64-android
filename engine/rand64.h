/* UCRT rand/srand transcription: per-thread 32-bit LCG state (ptd->_rand_state, initial 1),
 * state=state*214013+2531011, result=(state>>16)&0x7fff. Guest threads map 1:1 to host threads. */
#ifndef SE64_RAND64_H
#define SE64_RAND64_H
#include "crt.h"
static _Thread_local uint32_t se_rand_state64=1;
static inline uint32_t se_rand_step64(uint32_t*state){*state=*state*214013u+2531011u;return (*state>>16)&0x7fffu;}
static inline int se_rand_import64(SeCpu*c){if(c->error)return c->error;return se_crt_return(c,se_rand_step64(&se_rand_state64));}
static inline int se_srand_import64(SeCpu*c){uint32_t seed=(uint32_t)c->r[1];if(c->error)return c->error;se_rand_state64=seed;return se_crt_return(c,c->r[0]);}
#endif
