/* round21:se64-glm-stdio3 UCRT positional ("_p") and wide-stream printf entries:
 *   __stdio_common_vfprintf_p    (options,stream,narrow format,locale,va_list)
 *   __stdio_common_vfwprintf     (options,stream,wide format,locale,va_list)
 *   __stdio_common_vfwprintf_s   (options,stream,wide format,locale,va_list)
 *   __stdio_common_vfwprintf_p   (options,stream,wide format,locale,va_list)
 *   __stdio_common_vsprintf_p    (options,buffer,size,narrow format,locale,va_list)
 *   __stdio_common_vswprintf_p   (options,buffer,count,wide format,locale,va_list)
 * The buffer entries carry the size/count of their public _v*_p wrappers
 * (_vsprintf_p/_vswprintf_p take the buffer size); the stream entries accept
 * only the reserved stdout/stderr tokens and write the host stderr mirror
 * like stdio_wide64.h. Grammar: the crt.h printf grammar (flags - 0 + space #,
 * width/precision in the int domain including '*', hh h l ll z j t I I32 I64,
 * d i u x X o, f F e E g G, s S c C p, %%, %ls/%lc <=0xFF in the C locale)
 * extended with UCRT positional arguments "%N$" (N=1..100) directly after '%'.
 * UCRT positional rules modelled: every conversion in the format is positional
 * or none is (mixed stops); positions may repeat and must use all slots through the largest position; '*'
 * width/precision together with positional specifiers stops (positional width
 * unmodelled); %n stops as in crt.h. The legacy-wide option bit (0x4) with a
 * bare %s/%S/%c/%C stops. Growable staging has no fixed output cap; a bound
 * too small for the text is the UCRT invalid-parameter path (explicit stop,
 * guest state untouched). size/count == SIZE_MAX is unbounded (vsprintf
 * heritage), zero stops. No Windows UCRT DLL is executed or claimed. */
#ifndef SE64_STDIO_POSPRINTF64_H
#define SE64_STDIO_POSPRINTF64_H
#include "file_streams_ext64.h"
#include <stdlib.h>
#include <locale.h>
#define SE_PIO64_OPTIONS UINT64_C(0x1f)
#define SE_PIO64_ARGMAX 100u /* UCRT corecrt.h _ARGMAX */
enum{SE_PIO_VFPRINTF_P,SE_PIO_VFWPRINTF,SE_PIO_VFWPRINTF_S,SE_PIO_VFWPRINTF_P,
     SE_PIO_VSPRINTF_P,SE_PIO_VSWPRINTF_P};
typedef struct{int positional;unsigned position;int left,zero,plus,space,alt,star_width,star_precision;
               int64_t width,precision;int bits,length,long_only;int conv;}SePioSpec;
static inline int se_pio_next(SeCpu*c,uint64_t*at,int wide){
 unsigned ch=(unsigned)se_load(c,*at,wide?2u:1u);if(c->error)return -1;
 if(*at>UINT64_MAX-(wide?2u:1u))return c->error=SE_MEMORY,-1;*at+=wide?2u:1u;return (int)ch;
}
static inline int se_pio_put(uint16_t*text,size_t capacity,size_t*used,unsigned unit){
 if(*used>=capacity)return 0;text[(*used)++]=(uint16_t)unit;return 1;
}
/* Parse one directive after '%'. Returns 1 conversion, 0 '%%', -1 error. */
static inline int se_pio_parse(SeCpu*c,uint64_t*at,int wide,SePioSpec*q){
 memset(q,0,sizeof*q);q->precision=-1;q->width=-1;
 int ch=se_pio_next(c,at,wide);if(ch<0)return -1;
 if(ch=='%')return 0;
 if(ch>='1'&&ch<='9'){ /* optional positional %N$ */
  uint64_t saved_at=*at;int saved_ch=ch;unsigned position=(unsigned)ch-'0';
  for(;;){ch=se_pio_next(c,at,wide);if(ch<0)return -1;
   if(ch>='0'&&ch<='9'){unsigned digit=(unsigned)ch-'0';if(position>((unsigned)INT32_MAX-digit)/10)return c->error=SE_TARGET,-1;position=position*10u+digit;}
   else break;}
  if(ch=='$'){if(position>SE_PIO64_ARGMAX)return c->error=SE_TARGET,-1;q->positional=1;q->position=position;ch=se_pio_next(c,at,wide);if(ch<0)return -1;}else{*at=saved_at;ch=saved_ch;}
 }
 for(;;){
  if(ch=='-')q->left=1;else if(ch=='0')q->zero=1;else if(ch=='+')q->plus=1;
  else if(ch==' ')q->space=1;else if(ch=='#')q->alt=1;else break;
  ch=se_pio_next(c,at,wide);if(ch<0)return -1;
 }
 if(ch=='*'){q->star_width=1;ch=se_pio_next(c,at,wide);if(ch<0)return -1;}
 else if(ch>='1'&&ch<='9'){q->width=0;
  do{if(q->width>(INT32_MAX-(ch-'0'))/10)return c->error=SE_TARGET,-1;q->width=q->width*10+(ch-'0');if(q->width>INT32_MAX)return c->error=SE_TARGET,-1;
     ch=se_pio_next(c,at,wide);if(ch<0)return -1;}while(ch>='0'&&ch<='9');
 }
 if(ch=='.'){ch=se_pio_next(c,at,wide);if(ch<0)return -1;
  if(ch=='*'){q->star_precision=1;ch=se_pio_next(c,at,wide);if(ch<0)return -1;}
  else{q->precision=0;
   while(ch>='0'&&ch<='9'){if(q->precision>(INT32_MAX-(ch-'0'))/10)return c->error=SE_TARGET,-1;q->precision=q->precision*10+(ch-'0');if(q->precision>INT32_MAX)return c->error=SE_TARGET,-1;
    ch=se_pio_next(c,at,wide);if(ch<0)return -1;}}
 }
 q->bits=32;
 if(ch=='h'){q->length=1;q->bits=16;ch=se_pio_next(c,at,wide);if(ch<0)return -1;if(ch=='h'){q->bits=8;ch=se_pio_next(c,at,wide);if(ch<0)return -1;}}
 else if(ch=='l'){q->length=1;ch=se_pio_next(c,at,wide);if(ch<0)return -1;
  if(ch=='l'){q->bits=64;ch=se_pio_next(c,at,wide);if(ch<0)return -1;}else q->long_only=1;}
 else if(ch=='z'||ch=='j'||ch=='t'){q->length=1;q->bits=64;ch=se_pio_next(c,at,wide);if(ch<0)return -1;}
 else if(ch=='I'){q->length=1;ch=se_pio_next(c,at,wide);if(ch<0)return -1;
  if(ch=='6'){ch=se_pio_next(c,at,wide);if(ch<0)return -1;if(ch!='4')return c->error=SE_TARGET,-1;q->bits=64;ch=se_pio_next(c,at,wide);if(ch<0)return -1;}
  else if(ch=='3'){ch=se_pio_next(c,at,wide);if(ch<0)return -1;if(ch!='2')return c->error=SE_TARGET,-1;q->bits=32;ch=se_pio_next(c,at,wide);if(ch<0)return -1;}
  else q->bits=64;}
 else if(ch=='w'){q->length=1;q->long_only=1;ch=se_pio_next(c,at,wide);if(ch<0)return -1;}
 q->conv=ch;
 int integer=ch=='d'||ch=='i'||ch=='u'||ch=='x'||ch=='X'||ch=='o',is_signed=ch=='d'||ch=='i',
     floating=ch=='f'||ch=='F'||ch=='e'||ch=='E'||ch=='g'||ch=='G';
 if(!integer&&!floating&&ch!='s'&&ch!='S'&&ch!='c'&&ch!='C'&&ch!='p')return c->error=SE_TARGET,-1; /* %n %a ... stop */
if(q->length&&!integer&&!(floating&&q->long_only)&&ch!='s'&&ch!='c')return c->error=SE_TARGET,-1; /* %hhd %I32d on strings... stop */
 if(q->length&&(ch=='s'||ch=='c')&&!(q->long_only||q->bits==16))return c->error=SE_TARGET,-1; /* %I32s %js ... stop */
 if((q->plus||q->space)&&!is_signed&&!floating)return c->error=SE_TARGET,-1;
 if(q->alt&&ch!='x'&&ch!='X'&&ch!='o'&&!floating)return c->error=SE_TARGET,-1;
 if(q->zero&&!integer&&!floating)return c->error=SE_TARGET,-1;
 if((ch=='c'||ch=='p')&&q->precision>=0)return c->error=SE_TARGET,-1;
 return 1;
}
/* Pre-scan: enforce the UCRT all-or-none positional rule and no '*' positional. */
static inline int se_pio_prescan(SeCpu*c,uint64_t format,int wide){
 int any_positional=0,any_plain=0;unsigned largest=0;uint8_t seen[SE_PIO64_ARGMAX]={0};SePioSpec q;uint64_t at=format;
 for(;;){
  if(++c->steps>c->step_limit)return c->error=SE_STEPS;
  int ch=se_pio_next(c,&at,wide);if(ch<0)return c->error;
  if(!ch){for(unsigned i=0;i<largest;++i)if(!seen[i])return c->error=SE_TARGET;return SE_OK;}
  if(ch!='%')continue;
  int kind=se_pio_parse(c,&at,wide,&q);if(kind<0)return c->error;
  if(!kind)continue;
  if(q.positional){any_positional=1;seen[q.position-1]=1;if(q.position>largest)largest=q.position;}else any_plain=1;
  if(any_positional&&any_plain)return c->error=SE_TARGET;
  if(q.positional&&(q.star_width||q.star_precision))return c->error=SE_TARGET;
 }
 return c->error=SE_STEPS;
}
static inline uint64_t se_pio_slot(SeCpu*c,uint64_t arguments,unsigned*next,unsigned position,int positional){
 unsigned index=positional?position-1:(*next)++;
 uint64_t address=arguments+8*(uint64_t)index;
 if(address<arguments||address>UINT64_MAX-8){c->error=SE_MEMORY;return 0;}
 return se_load(c,address,8);
}
/* Emit without fixed scratch arrays. Numeric padding is counted before any
 * allocation, so huge * widths with a small declared buffer stop atomically. */
static inline int se_pio_emit(SeCpu*c,SePioSpec*q,uint64_t arguments,unsigned*next_arg,int wide_format,
                              int legacy_wide,SeFmtUnits64*out){
 int64_t width=q->width,precision=q->precision;
 if(q->star_width){uint64_t slot=se_pio_slot(c,arguments,next_arg,q->position,q->positional);if(c->error)return -1;
  int64_t w=(int32_t)(uint32_t)slot;if(w<0){q->left=1;w=-w;}width=w;}
 if(q->star_precision){uint64_t slot=se_pio_slot(c,arguments,next_arg,q->position,q->positional);if(c->error)return -1;
  int64_t p=(int32_t)(uint32_t)slot;precision=p<0?-1:p;}
 if(width>INT32_MAX)return c->error=SE_TARGET,-1;
 uint64_t value=se_pio_slot(c,arguments,next_arg,q->position,q->positional);if(c->error)return -1;
 int ch=q->conv;
#define SE_PIO_APPEND64(src,n,w,r) do{int se_pio_rc64=se_fmt_units_append64(c,out,(src),(n),(w),(r));if(se_pio_rc64<=0){if(!se_pio_rc64)c->error=SE_TARGET;return -1;}}while(0)
 int is_signed=ch=='d'||ch=='i',floating=ch=='f'||ch=='F'||ch=='e'||ch=='E'||ch=='g'||ch=='G';
 if(floating){SeFmtBuffer64 decimal={.limit=out->used<out->limit?out->limit-out->used:0,.bounded=out->bounded};
  int rc=se_fmt_float64(c,&decimal,value,(int)(width<0?0:width),(int)(precision<0?6:precision),(char)ch,q->left,q->zero,q->plus,q->space,q->alt);
  if(rc>0)rc=se_fmt_units_append64(c,out,decimal.bytes,decimal.used,1,0);
  int saved_errno=errno;free(decimal.bytes);errno=saved_errno;
  if(rc<=0){if(!rc)c->error=SE_TARGET;return -1;}return 0;
 }
 uint8_t body[32],prefix[2];size_t body_length=0,prefix_length=0,zeros=0;uint64_t string=0;unsigned string_width=1;
 if(ch=='s'||ch=='S'||ch=='c'||ch=='C'){
  int wide_arg;
  if(q->length)wide_arg=q->long_only;
  else{if(legacy_wide)return c->error=SE_TARGET,-1;wide_arg=(ch=='s'||ch=='c')?wide_format:!wide_format;}
  if(q->length&&(ch=='S'||ch=='C'))return c->error=SE_TARGET,-1;
  if(ch=='s'||ch=='S'){
   if(!value){static const uint8_t null_text[]="(null)";body_length=precision>=0&&precision<6?(size_t)precision:6;memcpy(body,null_text,body_length);}
   else{uint64_t cursor=value;string=value;string_width=wide_arg?2:1;
    for(;precision<0||(int64_t)body_length<precision;){
     if(++c->steps>c->step_limit)return c->error=SE_STEPS,-1;
     unsigned unit=(unsigned)se_load(c,cursor,string_width);if(c->error)return -1;
     if(!unit)break;if(unit>0xff)return c->error=SE_TARGET,-1;
     if(body_length==INT32_MAX)return c->error=SE_TARGET,-1;++body_length;
     if(cursor>UINT64_MAX-string_width)return c->error=SE_MEMORY,-1;cursor+=string_width;
    }
   }
  }else{unsigned unit=wide_arg?(unsigned)(value&0xffffu):(unsigned)(value&0xffu);if(unit>0xff)return c->error=SE_TARGET,-1;body[body_length++]=(uint8_t)unit;}
 }else if(ch=='p'){
  for(int shift=60;shift>=0;shift-=4){unsigned digit=(unsigned)((value>>shift)&15);body[body_length++]=(uint8_t)(digit<10?'0'+digit:'A'+digit-10);}
 }else{
  uint64_t magnitude;int negative=0;
  if(is_signed){int64_t v=q->bits==64?(int64_t)value:q->bits==32?(int64_t)(int32_t)value:q->bits==16?(int64_t)(int16_t)value:(int64_t)(int8_t)value;negative=v<0;magnitude=negative?UINT64_C(0)-(uint64_t)v:(uint64_t)v;}
  else magnitude=q->bits==64?value:q->bits==32?(uint32_t)value:q->bits==16?(uint16_t)value:(uint8_t)value;
  unsigned radix=(ch=='x'||ch=='X')?16:ch=='o'?8:10;uint8_t digits[24];size_t n=0;
  if(magnitude||precision!=0)do{unsigned digit=(unsigned)(magnitude%radix);digits[n++]=(uint8_t)(digit<10?'0'+digit:(ch=='X'?'A':'a')+digit-10);magnitude/=radix;}while(magnitude);
  if(precision>=0&&(size_t)precision>n)zeros=(size_t)precision-n;
  if(q->alt&&ch=='o'&&!zeros&&(!n||digits[n-1]!='0'))zeros=1;
  if(negative)prefix[prefix_length++]='-';else if(q->plus)prefix[prefix_length++]='+';else if(q->space)prefix[prefix_length++]=' ';
  if(q->alt&&radix==16&&n&&!(n==1&&digits[0]=='0')){prefix[0]='0';prefix[1]=(uint8_t)ch;prefix_length=2;}
  if(q->zero&&!q->left&&precision<0&&width>=0&&(size_t)width>prefix_length+zeros+n)zeros=(size_t)width-prefix_length-n;
  while(n)body[body_length++]=digits[--n];
 }
 size_t occupied=prefix_length+zeros+body_length,pad=width>=0&&(size_t)width>occupied?(size_t)width-occupied:0;
 if(!q->left)SE_PIO_APPEND64(NULL,pad,0,' ');SE_PIO_APPEND64(prefix,prefix_length,1,0);SE_PIO_APPEND64(NULL,zeros,0,'0');
 if(string){for(size_t i=0;i<body_length;++i){uint16_t unit=(uint16_t)se_load(c,string+i*string_width,string_width);if(c->error)return -1;SE_PIO_APPEND64(&unit,1,2,0);}}
 else SE_PIO_APPEND64(body,body_length,1,0);
 if(q->left)SE_PIO_APPEND64(NULL,pad,0,' ');
 return 0;
#undef SE_PIO_APPEND64
}
static inline int se_posprintf_import64(SeCpu*c,unsigned service){
 if(c->error)return c->error;
 uint64_t options=se_winarg(c,0),a1=se_winarg(c,1),a2=se_winarg(c,2),format=se_winarg(c,3),locale=se_winarg(c,4),arguments=se_winarg(c,5);
 if(c->error)return c->error;
 int wide_format=service==SE_PIO_VFWPRINTF||service==SE_PIO_VFWPRINTF_S||service==SE_PIO_VFWPRINTF_P||service==SE_PIO_VSWPRINTF_P;
 int buffer_service=service==SE_PIO_VSPRINTF_P||service==SE_PIO_VSWPRINTF_P;
 if(!buffer_service){format=a2;locale=se_winarg(c,3);arguments=se_winarg(c,4);if(c->error)return c->error;}
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 if(options&~SE_PIO64_OPTIONS||locale||!format)return c->error=SE_TARGET;
 if(buffer_service){if(!a1||!a2)return c->error=SE_TARGET;}
 else if(a1!=SE_STDIO64_BASE+SE_STDIO64_OUT&&a1!=SE_STDIO64_BASE+SE_STDIO64_ERR)return c->error=SE_TARGET;
 int caller_errno=errno;SeFmtUnits64 out={.limit=INT32_MAX,.bounded=buffer_service};
 if(buffer_service&&a2!=UINT64_MAX&&a2-1<out.limit)out.limit=(size_t)(a2-1);
#define SE_PIO_RETURN64(value) do{int se_pio_rc64=(value);free(out.units);errno=caller_errno;return se_pio_rc64;}while(0)
 if(se_pio_prescan(c,format,wide_format))SE_PIO_RETURN64(c->error);
 int legacy_wide=(options&UINT64_C(4))!=0;unsigned next_arg=0;uint64_t at=format;
 for(;;){
  if(++c->steps>c->step_limit)SE_PIO_RETURN64(c->error=SE_STEPS);
  int ch=se_pio_next(c,&at,wide_format);if(ch<0)SE_PIO_RETURN64(c->error);if(!ch)break;
  if(ch!='%'){uint16_t unit=(uint16_t)ch;if(se_fmt_units_append64(c,&out,&unit,1,2,0)<=0)SE_PIO_RETURN64(c->error?c->error:(c->error=SE_TARGET));continue;}
  SePioSpec q;int kind=se_pio_parse(c,&at,wide_format,&q);if(kind<0)SE_PIO_RETURN64(c->error);
  if(!kind){if(se_fmt_units_append64(c,&out,NULL,1,0,'%')<=0)SE_PIO_RETURN64(c->error?c->error:(c->error=SE_TARGET));continue;}
  if(se_pio_emit(c,&q,arguments,&next_arg,wide_format,legacy_wide,&out))SE_PIO_RETURN64(c->error);
 }
 size_t used=out.used;uint16_t*text=out.units;
 if(buffer_service){unsigned unit=service==SE_PIO_VSWPRINTF_P?2:1;
  if(unit==1)for(size_t i=0;i<used;++i)if(text[i]>0xff)SE_PIO_RETURN64(c->error=SE_TARGET);
  if(a1>UINT64_MAX-unit*(used+1)||!se_ptr(c,a1,unit*(used+1),1))SE_PIO_RETURN64(c->error?c->error:(c->error=SE_MEMORY));
  for(size_t i=0;i<used;++i)se_store(c,a1+unit*i,text[i],unit);se_store(c,a1+unit*used,0,unit);
  if(c->error)SE_PIO_RETURN64(c->error);SE_PIO_RETURN64(se_crt_return(c,(uint32_t)used));
 }
 for(size_t i=0;i<used;++i)if(text[i]>0xff)SE_PIO_RETURN64(c->error=SE_TARGET);
 char bytes[1024];for(size_t at=0;at<used;){size_t n=used-at;if(n>sizeof bytes)n=sizeof bytes;for(size_t i=0;i<n;++i)bytes[i]=(char)text[at+i];if(fwrite(bytes,1,n,stderr)!=n)SE_PIO_RETURN64(c->error=SE_TARGET);at+=n;}
 SE_PIO_RETURN64(se_crt_return(c,(uint32_t)used));
#undef SE_PIO_RETURN64
}
#endif
