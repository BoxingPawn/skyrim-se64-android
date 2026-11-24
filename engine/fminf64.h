/* Typed Win64 se_fminf_import64 (XMM0,XMM1); see native_libm2_64.h. */
#ifndef SE64_FMINF64_H
#define SE64_FMINF64_H
#include "native_libm2_64.h"
static inline int se_fminf_import64(SeCpu*c){return se_native_libm2_import64(c,SE_L2_FMINF,4);}
#endif
