/* Typed Win64 UCRT toupper in the established unchanged "C" locale: UCRT's
 * __ascii_toupper maps only 'a'..'z' and returns every other int unchanged
 * (including EOF and values outside 0..255). Other locales are not modelled. */
#ifndef SE64_TOUPPER64_H
#define SE64_TOUPPER64_H
#include "runtime.h"
static inline int se_toupper_import64(SeCpu*c){
 if(c->error)return c->error;
 int32_t value=(int32_t)(uint32_t)c->r[1];
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 int32_t result=value>='a'&&value<='z'?value-('a'-'A'):value;
 c->r[0]=(uint32_t)result;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
