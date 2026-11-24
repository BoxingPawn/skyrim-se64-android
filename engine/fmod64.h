/* Typed Win64 fmod: exact integer reduction for all finite values, including
 * subnormals, and infinite divisor. See math_crt.h for error/profile limits. */
#ifndef SE64_FMOD64_H
#define SE64_FMOD64_H
#include "math_crt.h"
static inline int se_fmod_import64(SeCpu*c){return se_fmod_exact_import64(c,8);}
#endif
