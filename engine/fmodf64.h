/* Typed Win64 fmodf: exact integer reduction, all finite/subnormal values
 * and infinite divisor. Cold-prefix se_fmodf_import is unchanged. */
#ifndef SE64_FMODF64_H
#define SE64_FMODF64_H
#include "math_crt.h"
static inline int se_fmodf_import64(SeCpu*c){return se_fmod_exact_import64(c,4);}
#endif
