/* Typed Win64 se_log10f_import64; see native_libm1_64.h: positive normal
 * input only (log10f(+0)/negative is UCRT -HUGE_VALF/EDOM+ERANGE -> stop). */
#ifndef SE64_LOG10F64_H
#define SE64_LOG10F64_H
#include "native_libm1_64.h"
static inline int se_log10f_import64(SeCpu*c){return se_native_libm1_import64(c,SE_L1_LOG10F,4);}
#endif
