/* Typed Win64 se_asin_import64; see native_libm1_64.h for the shared explicit profile. */
#ifndef SE64_ASIN64_H
#define SE64_ASIN64_H
#include "native_libm1_64.h"
static inline int se_asin_import64(SeCpu*c){return se_native_libm1_import64(c,SE_L1_ASIN,8);}
#endif
