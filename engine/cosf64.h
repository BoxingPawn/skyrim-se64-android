/* Typed Win64 native-libm cosf; see shared explicit profile/limitations. */
#ifndef SE64_COSF64_H
#define SE64_COSF64_H
#include "native_trig64.h"
static inline int se_cosf_import64(SeCpu*c){return se_native_trig_import64(c,SE_TRIG_COSF64);}
#endif
