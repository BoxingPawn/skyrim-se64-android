/* Typed Win64 native-libm tanf; see shared explicit profile/limitations. */
#ifndef SE64_TANF64_H
#define SE64_TANF64_H
#include "native_trig64.h"
static inline int se_tanf_import64(SeCpu*c){return se_native_trig_import64(c,SE_TRIG_TANF64);}
#endif
