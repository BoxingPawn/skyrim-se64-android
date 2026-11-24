/* Typed Win64 UCRT short _fdtest(float*): pure bit classification of the
 * pointed binary32 (no FP environment effects). UCRT values: FP_INFINITE 1,
 * FP_NAN 2, FP_NORMAL -1, FP_SUBNORMAL -2, FP_ZERO 0. The short is returned
 * sign-extended in EAX, upper RAX zero (upper bits are undefined for short). */
#ifndef SE64_FDTEST64_H
#define SE64_FDTEST64_H
#include "runtime.h"
static inline int16_t se_fdtest_class64(uint32_t bits){
 uint32_t e=(bits>>23)&0xff,m=bits&0x7fffffu;
 if(e==0xff)return m?2:1;
 if(e)return -1;
 return m?-2:0;
}
static inline int se_fdtest_import64(SeCpu*c){
 if(c->error)return c->error;
 uint32_t bits=(uint32_t)se_load(c,c->r[1],4);if(c->error)return c->error;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 c->r[0]=(uint32_t)(int32_t)se_fdtest_class64(bits);c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
