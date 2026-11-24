/* Typed Win64 se_atanf_import64; native_libm1_64.h profile plus signed infinity -> signed pi/2. */
#ifndef SE64_ATANF64_H
#define SE64_ATANF64_H
#include "native_libm1_64.h"
static inline int se_atanf_import64(SeCpu*c){return se_native_libm1_import64(c,SE_L1_ATANF,4);}
#endif
