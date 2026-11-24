/* __stdio_common_vsscanf options2 / "%f" finite nearest C-locale
 * contract. Win64 va_list contains64-bit destination pointers; payload is32
 * bits. Other formats/options/counts/locale/rounding remain explicit stops.
 * Growable input, isolated native RN/fenv/errno, no fixed source cap.
 * Native errno/nonfinite/exception paths stop before output; guest MXCSR
 * uses the private preserve convention. No Windows UCRT DLL execution.
 */
#ifndef SE64_SCAN_FLOAT64_H
#define SE64_SCAN_FLOAT64_H
#include "crt.h"
#include "atof64.h"
static inline int se_scan_float_import(SeCpu*c){
 if(c->error)return c->error;
 uint64_t options=se_winarg(c,0),source=se_winarg(c,1),count=se_winarg(c,2),format=se_winarg(c,3),locale=se_winarg(c,4),arguments=se_winarg(c,5);if(c->error)return c->error;
 if(options!=2||count!=UINT64_MAX||locale||!source||!format||!arguments||(c->mxcsr&0x6000))return c->error=SE_TARGET;
 if(se_load(c,format,1)!='%'||se_load(c,format+1,1)!='f'||se_load(c,format+2,1)||c->error)return c->error?c->error:(c->error=SE_TARGET);
 const struct lconv*state=localeconv();if(!state||!state->decimal_point||strcmp(state->decimal_point,"."))return c->error=SE_TARGET;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 int caller_errno=errno;char*text=NULL;size_t length=0,capacity=0;
#define SE_SCAN_FLOAT_RETURN64(value) do{int se_scan_rc64=(value);free(text);errno=caller_errno;return se_scan_rc64;}while(0)
 for(;;){unsigned ch=(unsigned)se_load(c,source,1);if(c->error)SE_SCAN_FLOAT_RETURN64(c->error);
  if(se_decimal_push64(c,&text,&length,&capacity,ch))SE_SCAN_FLOAT_RETURN64(c->error);
  if(!ch)break;if(source==UINT64_MAX)SE_SCAN_FLOAT_RETURN64(c->error=SE_MEMORY);++source;}
 float number=0;fenv_t saved;if(feholdexcept(&saved))SE_SCAN_FLOAT_RETURN64(c->error=SE_TARGET);
 int env=fesetenv(FE_DFL_ENV),result=0;errno=0;if(!env)result=sscanf(text,"%f",&number);
 int native_errno=errno,raised=fetestexcept(FE_ALL_EXCEPT),restore=fesetenv(&saved);errno=caller_errno;
 if(env||restore||native_errno||(raised&~FE_INEXACT))SE_SCAN_FLOAT_RETURN64(c->error=SE_TARGET);
 if(result==1){uint32_t bits;memcpy(&bits,&number,4);if((bits&UINT32_C(0x7fffffff))>=UINT32_C(0x7f800000))SE_SCAN_FLOAT_RETURN64(c->error=SE_TARGET);
  uint64_t destination=se_load(c,arguments,8);if(c->error)SE_SCAN_FLOAT_RETURN64(c->error);if(!destination)SE_SCAN_FLOAT_RETURN64(c->error=SE_TARGET);
  if(!se_ptr(c,destination,4,1))SE_SCAN_FLOAT_RETURN64(c->error);se_store(c,destination,bits,4);if(c->error)SE_SCAN_FLOAT_RETURN64(c->error);}
 c->r[0]=(uint32_t)result;c->rip=ret;c->r[4]+=8;SE_SCAN_FLOAT_RETURN64(SE_OK);
#undef SE_SCAN_FLOAT_RETURN64
}
#endif
