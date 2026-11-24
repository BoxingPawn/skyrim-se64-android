/* Win64 binary64 cos: native libm argument reduction for finite normal or
 * signed-zero input. RN/all-masked/no DAZ/FTZ; result/errno/fenv guards remain
 * in native_libm1_64.h. No Windows UCRT bit/errno equivalence is asserted. */
#ifndef SE64_COS64_H
#define SE64_COS64_H
#include "native_libm1_64.h"
/* Diagnostic of the OLD input profile, with no guest/native state changes. */
static inline const char*se_cos_legacy_reject64(const SeCpu*c){
 if(c->error)return "preset_error";
 if((c->mxcsr&~UINT32_C(0x3f))!=UINT32_C(0x1f80))return "MXCSR";
 uint64_t bits=se_lane(c->xmm[0],0,8),m=bits&UINT64_C(0x7fffffffffffffff);
 if(m&&(m<UINT64_C(0x0010000000000000)||m>=UINT64_C(0x7ff0000000000000)))return "non_normal_input";
 if(m>UINT64_C(0x3ff0000000000000))return "abs_input_gt_1";
 return "none";
}
static inline int se_cos_import64(SeCpu*c){return se_native_libm1_import64(c,SE_L1_COS,8);}
#endif
