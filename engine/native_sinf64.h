/* Typed Win64 native-libm sinf finite normal/zero range; see native_trig64.h profile. */
#ifndef SE64_NATIVE_SINF64_H
#define SE64_NATIVE_SINF64_H
#include "native_trig64.h"
static inline int se_sinf_native_import64(SeCpu*c){return se_native_trig_import64(c,SE_TRIG_SINF64);}
#endif
