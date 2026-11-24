/* Typed Win64 _finite(double): nonzero iff XMM0 lane0 is a finite binary64.
 * round21:se64-glm-crtmath
 * Pure bit classification (significand ignored for Inf), no floating
 * operation, no MXCSR/errno/fenv effect, every encoding classified.
 * Result in EAX zero-extended into RAX; only RAX/RSP/RIP change. */
#ifndef SE64_FINITE64_H
#define SE64_FINITE64_H
#include "runtime.h"
static inline int se_finite_import64(SeCpu*c){
 if(c->error)return c->error;
 uint64_t bits=se_lane(c->xmm[0],0,8);
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=(bits&UINT64_C(0x7fffffffffffffff))<UINT64_C(0x7ff0000000000000)?1:0;
 c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
