/* UCRT locale services for the "C" locale only.
 * localeconv is `struct lconv* __cdecl localeconv(void)`: NO argument, and it
 * returns a pointer to CRT-owned storage that stays valid until the next
 * setlocale call. The host maps that static lconv plus a string scratch page
 * into the guest and passes both guest addresses in SeLocale64, so the return
 * value is a guest pointer and no host address is ever exposed. UCRT x64
 * corecrt\locale.h layout: 10 char* members at 0..72, 8 char members
 * (int_frac_digits..n_sign_posn) at 80..87, 8 wchar_t* members at 88..144,
 * sizeof 152. C locale: decimal_point "." / L".", every other string "" / L"",
 * grouping "", all 8 char members CHAR_MAX (127).
 * wcscoll in the C locale is wcscmp; _wcsicoll is _wcsicmp, i.e. a towlower
 * (LOWERCASE) fold of ASCII, so [ \ ] ^ _ ` keep their code point order
 * relative to folded letters (e.g. L"[" < L"a" and L"[" < L"A"). Both return
 * the collation SIGN only (-1/0/1 as 64-bit values), not a code point delta,
 * and stop on non-ASCII characters (outside the declared C-locale profile).
 * round21:se64-glm-k32res2
 */
#ifndef SE64_LOCALE64_H
#define SE64_LOCALE64_H
#include "abi.h"
enum{SE_LCONV_SIZE64=152,SE_LCONV_SCRATCH64=16};
/* Scratch layout: +0 "" and +1 "." (narrow), +8 L"" and +12 L"." (wide). */
typedef struct{uint64_t lconv;uint64_t strings;size_t strings_size;}SeLocale64;
static inline int se_localeconv_import(SeCpu*c,SeLocale64*state){
 if(c->error)return c->error;
 if(!state||!state->lconv||!state->strings||state->strings_size<SE_LCONV_SCRATCH64)return c->error=SE_TARGET;
 if(!se_ptr(c,state->lconv,SE_LCONV_SIZE64,1)||!se_ptr(c,state->strings,SE_LCONV_SCRATCH64,1))return c->error;
 se_store(c,state->strings,0,1);
 se_store(c,state->strings+1,'.',1);se_store(c,state->strings+2,0,1);
 se_store(c,state->strings+8,0,2);
 se_store(c,state->strings+12,'.',2);se_store(c,state->strings+14,0,2);
 if(c->error)return c->error;
 uint64_t empty=state->strings,point=state->strings+1,wide_empty=state->strings+8,wide_point=state->strings+12;
 for(unsigned i=0;i<10;++i)se_store(c,state->lconv+(uint64_t)i*8,i?empty:point,8);
 for(unsigned i=0;i<8;++i)se_store(c,state->lconv+80+i,127,1); /* CHAR_MAX: no monetary limits in the C locale */
 for(unsigned i=0;i<8;++i)se_store(c,state->lconv+88+(uint64_t)i*8,i?wide_empty:wide_point,8);
 if(c->error)return c->error;
 return se_crt_return(c,state->lconv); /* pointer to CRT-owned storage, independent of RCX */
}
static inline int se_wcs_read64(SeCpu*c,uint64_t guest,uint16_t text[512],size_t*length){
 if(!guest)return c->error=SE_TARGET,-1;
 for(size_t n=0;n<512;++n){
  if(guest+n*2<guest)return c->error=SE_MEMORY,-1;text[n]=(uint16_t)se_load(c,guest+n*2,2);
  if(c->error)return -1;if(!text[n]){*length=n;return 1;}
 }
 return c->error=SE_TARGET,-1;
}
static inline int se_wcscoll_import(SeCpu*c){
 uint64_t left=se_winarg(c,0),right=se_winarg(c,1);if(c->error)return c->error;
 uint16_t a[512],b[512];size_t n=0,m=0;
 if(!se_wcs_read64(c,left,a,&n)||!se_wcs_read64(c,right,b,&m))return c->error;
 for(size_t i=0;i<=n&&i<=m;++i){if(a[i]>127||b[i]>127)return c->error=SE_TARGET; /* C locale: ASCII only */
  if(a[i]!=b[i])return se_crt_return(c,a[i]<b[i]?UINT64_MAX:1);}
 return se_crt_return(c,0);
}
/* C-locale towlower for ASCII: only A-Z folds; [ \ ] ^ _ ` and a-z are fixed. */
static inline unsigned se_wcs_lower64(unsigned ch){return(ch>='A'&&ch<='Z')?ch+32:ch;}
static inline int se_wcsicoll_import(SeCpu*c){
 uint64_t left=se_winarg(c,0),right=se_winarg(c,1);if(c->error)return c->error;
 uint16_t a[512],b[512];size_t n=0,m=0;
 if(!se_wcs_read64(c,left,a,&n)||!se_wcs_read64(c,right,b,&m))return c->error;
 for(size_t i=0;i<=n&&i<=m;++i){
  unsigned x=se_wcs_lower64(a[i]),y=se_wcs_lower64(b[i]);
  if(a[i]>127||b[i]>127)return c->error=SE_TARGET;
  if(x!=y)return se_crt_return(c,x<y?UINT64_MAX:1);}
 return se_crt_return(c,0);
}
#endif
