/* round21:se64-glm-wprintf — typed Win64 UCRT __stdio_common_* printf entries.
 * One header, static inline, no globals. Guest memory only through
 * se_load/se_store/se_ptr; returns via se_crt_return (pops the import return
 * address into RIP and sets RAX). Wide text is UTF-16 units; the narrow
 * vfprintf entries are byte oriented.
 *
 * C-locale profile, without a Windows UCRT DLL bit/errno oracle:
 *  - integer d/i/u/x/X, 32-bit or ll/I64, optional zero padding;
 *  - finite binary64 f/F/e/E/g/G, flags -/0/+/space/#, optional l,
 *    width/precision in the int domain, isolated native RN formatting;
 *  - UTF-16 wide text, explicit hs/ls/hc/lc/ws/wc, modern bare s/S/c/C;
 *    legacy-wide bare specifiers, non-ASCII narrow input conversion, star
 *    fields, general integer flags, a/n/p and positional syntax stop.
 *  - growable/clipped staging, no fixed width/output/format-length cap;
 *    counts beyond INT_MAX and host allocation failure are named stops.
 *  - non-NULL locale, unknown option bits and legacy exponent output stop.
 *  - secure count / _TRUNCATE termination rules are preserved; unsupported
 *    invalid-parameter handler delivery stops before guest output.
 *  - nonsecure wide count overflow returns -1 without writes; NULL/0 queries
 *    length. Stream variants mirror reserved stdout/stderr to host stderr.
 *  - wide scanning remains a separate unsupported import profile.
 */
#ifndef SE64_STDIO_WIDE64_H
#define SE64_STDIO_WIDE64_H
#include "runtime.h"
#include "abi.h"
#include "crt.h"
#include <stdio.h>
#include <string.h>
#include <locale.h>
#include <fenv.h>
#define SE_WIO64_STDOUT UINT64_C(0x7c00000001) /* = __acrt_iob_func(1) token of file_streams_ext64.h */
#define SE_WIO64_STDERR UINT64_C(0x7c00000002) /* = __acrt_iob_func(2); 0x7a.. is the FindFirstFile range */
#define SE_WIO64_UNITS 2048
#define SE_WIO64_OPTIONS UINT64_C(0x1f) /* UCRT printf option bits 0x1..0x10 */
enum{SE_WIO_VSWPRINTF,SE_WIO_VSWPRINTF_S,SE_WIO_VSWPRINTF_P,SE_WIO_VSNWPRINTF_S,
     SE_WIO_VSPRINTF_P,SE_WIO_VSNPRINTF_S,SE_WIO_VFPRINTF,SE_WIO_VFPRINTF_S,SE_WIO_VSWSCANF};
static inline int se_wio_put(uint16_t*text,size_t capacity,size_t*used,unsigned unit){
 if(*used+1>=capacity)return 0;text[(*used)++]=(uint16_t)unit;return 1;
}
static inline int se_wio_next(SeCpu*c,uint64_t*cursor,int wide_format){
 unsigned ch=(unsigned)se_load(c,*cursor,wide_format?2u:1u);if(c->error)return -1;
 if(*cursor>UINT64_MAX-(wide_format?2u:1u))return c->error=SE_MEMORY,-1;*cursor+=wide_format?2u:1u;return (int)ch;
}
/* C-locale decimal output through the same isolated native RN helper as the
 * narrow formatter. Only the grammar probe is speculative; it commits no args. */
static inline int se_wio_float64(SeCpu*c,uint64_t*format,int first,int wide_format,
 uint64_t options,uint64_t*arguments,SeFmtUnits64*out,int*handled){
 uint64_t cursor=*format;int ch=first,left=0,zero=0,plus=0,space=0,alt=0;
 int64_t width=0,precision=6;int specified=0;*handled=0;
#define SE_WIO_FLOAT_NEXT64() do{if(++c->steps>c->step_limit)return c->error=SE_STEPS;ch=se_wio_next(c,&cursor,wide_format);if(ch<0)return c->error;}while(0)
 for(;;){if(ch=='-')left=1;else if(ch=='0')zero=1;else if(ch=='+')plus=1;else if(ch==' ')space=1;else if(ch=='#')alt=1;else break;SE_WIO_FLOAT_NEXT64();}
 while(ch>='0'&&ch<='9'){if(width>(INT32_MAX-(ch-'0'))/10)return c->error=SE_TARGET;width=width*10+ch-'0';SE_WIO_FLOAT_NEXT64();}
 if(ch=='.'){specified=1;precision=0;SE_WIO_FLOAT_NEXT64();while(ch>='0'&&ch<='9'){if(precision>(INT32_MAX-(ch-'0'))/10)return c->error=SE_TARGET;precision=precision*10+ch-'0';SE_WIO_FLOAT_NEXT64();}}
 if(ch=='l')SE_WIO_FLOAT_NEXT64();
#undef SE_WIO_FLOAT_NEXT64
 if(ch!='f'&&ch!='F'&&ch!='e'&&ch!='E'&&ch!='g'&&ch!='G')return SE_OK;
 *handled=1;if(ch!='f'&&ch!='F'&&(options&UINT64_C(0x18)))return c->error=SE_TARGET;
 uint64_t value=se_load(c,*arguments,8);if(c->error)return c->error;if(*arguments>UINT64_MAX-8)return c->error=SE_MEMORY;
 SeFmtBuffer64 decimal={.limit=out->used<out->limit?out->limit-out->used:0,.bounded=0};
 int rc=se_fmt_float64(c,&decimal,value,(int)width,(int)(specified?precision:6),(char)ch,left,zero,plus,space,alt);
 if(rc>0)rc=se_fmt_units_append64(c,out,decimal.bytes,decimal.used,1,0);
 int saved_errno=errno;free(decimal.bytes);errno=saved_errno;
 if(rc<=0)return c->error?c->error:(c->error=SE_TARGET);
 *arguments+=8;*format=cursor;return SE_OK;
}
/* Guest reads and native storage only. out.limit clips storage, while out.used
 * remains the complete output count needed by secure truncation/length query. */
static inline int se_wio_format(SeCpu*c,uint64_t format,int wide_format,uint64_t options,
                                uint64_t arguments,SeFmtUnits64*out){
 int legacy_wide=(options&UINT64_C(4))!=0;out->used=0;
#define SE_WIO_APPEND64(src,n,w,r) do{int se_wio_rc64=se_fmt_units_append64(c,out,(src),(n),(w),(r));if(se_wio_rc64<=0)return c->error?c->error:(c->error=SE_TARGET);}while(0)
 for(;;){
  if(++c->steps>c->step_limit)return c->error=SE_STEPS;
  int ch=se_wio_next(c,&format,wide_format);if(ch<0)return c->error;if(!ch)return SE_OK;
  if(ch!='%'){uint16_t unit=(uint16_t)ch;SE_WIO_APPEND64(&unit,1,2,0);continue;}
  ch=se_wio_next(c,&format,wide_format);if(ch<0)return c->error;if(ch=='%'){SE_WIO_APPEND64(NULL,1,0,'%');continue;}
  int floating=0;if(se_wio_float64(c,&format,ch,wide_format,options,&arguments,out,&floating))return c->error;if(floating)continue;
  unsigned zero_width=0;
  if(ch=='0'){ch=se_wio_next(c,&format,wide_format);if(ch<0)return c->error;if(ch<'1'||ch>'9')return c->error=SE_TARGET;
   do{unsigned digit=(unsigned)ch-'0';if(zero_width>((unsigned)INT32_MAX-digit)/10)return c->error=SE_TARGET;zero_width=zero_width*10+digit;ch=se_wio_next(c,&format,wide_format);if(ch<0)return c->error;}while(ch>='0'&&ch<='9');
  }else if(ch>='1'&&ch<='9')return c->error=SE_TARGET; /* general integer width grammar remains separate */
  int long_long=0,prefix=0;
  if(ch=='h'){ch=se_wio_next(c,&format,wide_format);if(ch<0)return c->error;if(ch!='s'&&ch!='c')return c->error=SE_TARGET;prefix=1;}
  else if(ch=='l'){int d=se_wio_next(c,&format,wide_format);if(d<0)return c->error;if(d=='l'){long_long=1;ch=se_wio_next(c,&format,wide_format);if(ch<0)return c->error;}else{prefix=2;ch=d;}}
  else if(ch=='I'){if(se_wio_next(c,&format,wide_format)!='6'||se_wio_next(c,&format,wide_format)!='4')return c->error?c->error:(c->error=SE_TARGET);long_long=1;ch=se_wio_next(c,&format,wide_format);if(ch<0)return c->error;}
  else if(ch=='w'){ch=se_wio_next(c,&format,wide_format);if(ch<0)return c->error;if(ch!='s'&&ch!='c')return c->error=SE_TARGET;prefix=2;}
  if(ch=='d'||ch=='i'||ch=='u'||ch=='x'||ch=='X'){
   uint64_t value=se_load(c,arguments,8);if(c->error)return c->error;if(arguments>UINT64_MAX-8)return c->error=SE_MEMORY;arguments+=8;
   uint64_t magnitude=long_long?value:(uint32_t)value;int negative=(ch=='d'||ch=='i')&&(long_long?!!(value>>63):!!((uint32_t)value>>31));
   if(negative){SE_WIO_APPEND64(NULL,1,0,'-');magnitude=long_long?UINT64_C(0)-value:(uint64_t)(-(int64_t)(int32_t)value);}
   uint16_t digits[24];unsigned n=0,radix=(ch=='x'||ch=='X')?16u:10u;
   do{unsigned digit=(unsigned)(magnitude%radix);digits[n++]=(uint16_t)(digit<10?'0'+digit:(ch=='X'?'A':'a')+digit-10);magnitude/=radix;}while(magnitude);
   unsigned occupied=n+(unsigned)negative;if(occupied<zero_width)SE_WIO_APPEND64(NULL,zero_width-occupied,0,'0');
   while(n){uint16_t unit=digits[--n];SE_WIO_APPEND64(&unit,1,2,0);}
  }else if(ch=='s'||ch=='S'||ch=='c'||ch=='C'){
   int is_string=ch=='s'||ch=='S',wide_arg;
   if(prefix==1)wide_arg=0;else if(prefix==2)wide_arg=1;else{if(legacy_wide&&wide_format)return c->error=SE_TARGET;wide_arg=wide_format?(ch=='s'||ch=='c'):(ch=='S'||ch=='C');}
   uint64_t value=se_load(c,arguments,8);if(c->error)return c->error;if(arguments>UINT64_MAX-8)return c->error=SE_MEMORY;arguments+=8;
   if(is_string){if(!value)return c->error=SE_TARGET;uint64_t cursor=value;unsigned unit_width=wide_arg?2:1;
    for(;;){if(++c->steps>c->step_limit)return c->error=SE_STEPS;unsigned unit=(unsigned)se_load(c,cursor,unit_width);if(c->error)return c->error;if(!unit)break;if(!wide_arg&&unit>=0x80)return c->error=SE_TARGET;
     uint16_t u=(uint16_t)unit;SE_WIO_APPEND64(&u,1,2,0);if(cursor>UINT64_MAX-unit_width)return c->error=SE_MEMORY;cursor+=unit_width;}
   }else{uint16_t unit=(uint16_t)(wide_arg?value&0xffff:value&0xff);SE_WIO_APPEND64(&unit,1,2,0);}
  }else return c->error=SE_TARGET;
 }
#undef SE_WIO_APPEND64
}
static inline int se_wio_store_wide(SeCpu*c,uint64_t buffer,const uint16_t*units,size_t n){
 if(buffer>UINT64_MAX-2*(n+1)||!se_ptr(c,buffer,2*(n+1),1))return c->error?c->error:(c->error=SE_MEMORY);
 for(size_t i=0;i<n;++i)se_store(c,buffer+2*i,units[i],2);
 se_store(c,buffer+2*n,0,2);return c->error;
}
static inline int se_wio_store_narrow(SeCpu*c,uint64_t buffer,const uint16_t*units,size_t n){
 if(buffer>UINT64_MAX-(n+1)||!se_ptr(c,buffer,n+1,1))return c->error?c->error:(c->error=SE_MEMORY);
 for(size_t i=0;i<n;++i)if(units[i]>0xff)return c->error=SE_TARGET;
 for(size_t i=0;i<n;++i)se_store(c,buffer+i,units[i],1);
 se_store(c,buffer+n,0,1);return c->error;
}
static inline int se_stdio_wide_import64(SeCpu*c,unsigned service){
 if(c->error)return c->error;
 if(service==SE_WIO_VSWSCANF)return c->error=SE_TARGET; /* not modelled: any wide scanf */
 uint64_t options=se_winarg(c,0),a1=se_winarg(c,1),a2=se_winarg(c,2),format=se_winarg(c,3),
          locale=se_winarg(c,4),arguments=se_winarg(c,5);
 uint64_t sn_count=0;if(c->error)return c->error;
 /* (options,buffer,format,locale,arguments) entries: format is the 3rd Win64
  * argument and arguments the 5th. The _sn*_s entries carry size and count:
  * (options,buffer,size,count,format,locale,arguments). Re-map before any
  * validation so option/locale/format checks see the real parameters. */
 if(service==SE_WIO_VSWPRINTF_P||service==SE_WIO_VSPRINTF_P||service==SE_WIO_VFPRINTF||service==SE_WIO_VFPRINTF_S){
  format=a2;locale=se_winarg(c,3);arguments=se_winarg(c,4);a2=0;if(c->error)return c->error;}
 if(service==SE_WIO_VSNWPRINTF_S||service==SE_WIO_VSNPRINTF_S){
  sn_count=format;format=locale;locale=arguments;arguments=se_winarg(c,6);}
 if(!se_ptr(c,c->r[4],8,0))return c->error; /* genuine import return slot readable */
 if(options&~SE_WIO64_OPTIONS||locale||!format)return c->error=SE_TARGET;
 int caller_errno=errno;SeFmtUnits64 out={.limit=INT32_MAX};uint16_t*text=NULL;size_t used=0;

#define SE_WIO_RETURN64(value) do{int se_wio_rc64=(value);free(out.units);errno=caller_errno;return se_wio_rc64;}while(0)
 switch(service){
 case SE_WIO_VSWPRINTF:case SE_WIO_VSWPRINTF_S:{
  uint64_t buffer=a1,count=a2;
  if(!format)SE_WIO_RETURN64(c->error=SE_TARGET);
  out.limit=buffer&&count?(size_t)(count-1):0;if(out.limit>(size_t)INT32_MAX)out.limit=INT32_MAX;
  if(se_wio_format(c,format,1,options,arguments,&out))SE_WIO_RETURN64(c->error);
  used=out.used;text=out.units;
  if(!buffer){ /* (NULL,0) length query of the non-secure entry only */
   if(count||service==SE_WIO_VSWPRINTF_S)SE_WIO_RETURN64(c->error=SE_TARGET);
   SE_WIO_RETURN64(se_crt_return(c,(uint32_t)used));
  }
  if(!count)SE_WIO_RETURN64(c->error=SE_TARGET);
  if(used+1>count){
   if(service==SE_WIO_VSWPRINTF_S)SE_WIO_RETURN64(c->error=SE_TARGET); /* invalid-parameter path */
   SE_WIO_RETURN64(se_crt_return(c,UINT32_MAX)); /* C99 vswprintf: -1, nothing written */
  }
  if(se_wio_store_wide(c,buffer,text,used))SE_WIO_RETURN64(c->error);
  SE_WIO_RETURN64(se_crt_return(c,(uint32_t)used));
 }
 case SE_WIO_VSWPRINTF_P:case SE_WIO_VSPRINTF_P:{
  uint64_t buffer=a1;
  if(!buffer)SE_WIO_RETURN64(c->error=SE_TARGET);
  if(se_wio_format(c,format,service==SE_WIO_VSWPRINTF_P,options,arguments,&out))SE_WIO_RETURN64(c->error);
  used=out.used;text=out.units;
  if(service==SE_WIO_VSWPRINTF_P){if(se_wio_store_wide(c,buffer,text,used))SE_WIO_RETURN64(c->error);}
  else{if(se_wio_store_narrow(c,buffer,text,used))SE_WIO_RETURN64(c->error);}
  SE_WIO_RETURN64(se_crt_return(c,(uint32_t)used));
 }
 case SE_WIO_VSNWPRINTF_S:case SE_WIO_VSNPRINTF_S:{ /* count already in sn_count */
  uint64_t buffer=a1,size=a2,count=sn_count;
  if(!buffer&&!size&&!count)SE_WIO_RETURN64(se_crt_return(c,0));
  if(!buffer||!size)SE_WIO_RETURN64(c->error=SE_TARGET);
  int truncate=count==UINT64_MAX,limited=count<size;
  uint64_t capacity=limited?count+1:size;
  out.limit=capacity>INT32_MAX?INT32_MAX:(size_t)capacity;
  if(se_wio_format(c,format,service==SE_WIO_VSNWPRINTF_S,options,arguments,&out))SE_WIO_RETURN64(c->error);
  used=out.used;text=out.units;
  /* Microsoft UCRT stdio/output.cpp common_vsnprintf_s (upstream source:
   * https://github.com/huangqinjin/ucrt/blob/master/stdio/output.cpp).
   * UCRT common_vsprintf's string adapter first fills capacity units. Its
   * legacy-null and standard-snprintf bits control result/termination before
   * common_vsnprintf_s applies the secure wrapper's own rules. */
  size_t copied=used<(size_t)capacity?used:(size_t)capacity;
  int result=(used<=capacity||(options&2))?(int)used:-1;
  size_t terminator=SIZE_MAX;
  if(options&1){
   if(copied!=capacity)terminator=copied;
   else if(result>=0&&(uint64_t)result>capacity)result=-1;
  }else if(options&2){
   terminator=copied==capacity?(size_t)capacity-1:copied;
  }else if(copied==capacity){
   terminator=(size_t)capacity-1;result=-2;
  }else terminator=copied;
  int forced_last=!limited;
  if(result==-2){
   if(!limited&&!truncate)SE_WIO_RETURN64(c->error=SE_TARGET); /* invalid-parameter handler */
   result=-1; /* allowed finite-count or _TRUNCATE truncation keeps the prefix */
  }else if(result<0)terminator=0; /* secure wrapper clears buffer[0] */
  unsigned unit=service==SE_WIO_VSNWPRINTF_S?2:1;
  size_t touched=copied;
  if(terminator!=SIZE_MAX&&touched<terminator+1)touched=terminator+1;
  if(forced_last&&touched<size)touched=(size_t)size;
  if(touched>SIZE_MAX/unit||buffer>UINT64_MAX-touched*unit||!se_ptr(c,buffer,touched*unit,1))SE_WIO_RETURN64(c->error?c->error:(c->error=SE_MEMORY));
  if(unit==1)for(size_t i=0;i<copied;++i)if(text[i]>0xff)SE_WIO_RETURN64(c->error=SE_TARGET);
  for(size_t i=0;i<copied;++i)se_store(c,buffer+unit*i,text[i],unit);
  if(terminator!=SIZE_MAX)se_store(c,buffer+unit*terminator,0,unit);
  if(forced_last)se_store(c,buffer+unit*(size-1),0,unit);
  SE_WIO_RETURN64(se_crt_return(c,(uint32_t)result));
 }
 case SE_WIO_VFPRINTF:case SE_WIO_VFPRINTF_S:{
  if(a1!=SE_WIO64_STDOUT&&a1!=SE_WIO64_STDERR)SE_WIO_RETURN64(c->error=SE_TARGET);
  if(se_wio_format(c,format,0,options,arguments,&out))SE_WIO_RETURN64(c->error);
  used=out.used;text=out.units;
  for(size_t i=0;i<used;++i)if(text[i]>0xff)SE_WIO_RETURN64(c->error=SE_TARGET);
  char bytes[1024];for(size_t at=0;at<used;){size_t n=used-at;if(n>sizeof bytes)n=sizeof bytes;for(size_t i=0;i<n;++i)bytes[i]=(char)text[at+i];if(fwrite(bytes,1,n,stderr)!=n)SE_WIO_RETURN64(c->error=SE_TARGET);at+=n;}
  SE_WIO_RETURN64(se_crt_return(c,(uint32_t)used));
 }
 }
 SE_WIO_RETURN64(c->error=SE_TARGET);
}
#undef SE_WIO_RETURN64

#endif
