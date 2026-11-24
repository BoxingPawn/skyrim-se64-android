/* Typed Win64 se_pow_import64 (XMM0,XMM1); see native_libm2_64.h: finite
 * normal/signed-zero inputs, including negative bases with integral powers;
 * actual UCRT EDOM/ERANGE/_matherr paths still stop. No magnitude rectangle.
 * Native libm profile, not a Windows UCRT bit oracle. */
#ifndef SE64_POW64_H
#define SE64_POW64_H
#include "native_libm2_64.h"
static inline int se_pow_import64(SeCpu*c){return se_native_libm2_import64(c,SE_L2_POW,8);}
#endif
