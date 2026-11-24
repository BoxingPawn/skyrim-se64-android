/* Typed Win64 towlower for ASCII in the established C-locale profile.
 * Windows wint_t and WEOF are16-bit (WEOF0xffff), unlike native Linux types.
 * Unicode/other locales stop. Private volatile preservation is not a claim
 * about the original UCRT's unspecified volatile registers. */
#ifndef SE64_TOWLOWER64_H
#define SE64_TOWLOWER64_H
#include "runtime.h"
static inline int se_towlower_import64(SeCpu*c){
 if(c->error)return c->error;
 uint16_t value=(uint16_t)c->r[1];
 if(value>=128&&value!=UINT16_C(0xffff))return c->error=SE_TARGET;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 uint16_t result=value>='A'&&value<='Z'?(uint16_t)(value+('a'-'A')):value;
 c->r[0]=result;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
