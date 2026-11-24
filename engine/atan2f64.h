/* Typed Win64 se_atan2f_import64 (XMM0,XMM1); see native_libm2_64.h. */
#ifndef SE64_ATAN2F64_H
#define SE64_ATAN2F64_H
#include "native_libm2_64.h"
static inline int se_atan2f_import64(SeCpu*c){return se_native_libm2_import64(c,SE_L2_ATAN2F,4);}
#endif
