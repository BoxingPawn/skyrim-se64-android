/* SQRTSD scalar double square root (driver-side softfloat, fp_softfloat.c). Declared here,
 * not in runtime.h, so existing body DSO cache keys stay valid. Profile: all rounding modes, DAZ/FTZ and
 * partial exception masks; raised unmasked exceptions stop before commit. x86 default results
 * (negative -> default QNaN with IE, NaN propagation, denormal operand DE, inexact PE). */
#ifndef SE64_SQRT64_EXT_H
#define SE64_SQRT64_EXT_H
#include "runtime.h"
int se_fp_sqrt64(SeCpu*c,uint64_t a,uint64_t*out);
#endif
