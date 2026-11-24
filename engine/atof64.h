/* Win64 C99/UCRT atof/strtod in the C locale. Growable token storage removes
 * any fixed input cap. Handles decimal, hex floats (0x...p...), INF/INFINITY,
 * NAN/NAN(...), overflow (+/-HUGE_VAL), underflow/subnormals, and non-numeric
 * prefixes (including words starting with i/I/n/N/0x like "Iron", "Nord",
 * "None") cleanly without fatal SE_TARGET stops. Native fenv/errno and private
 * guest MXCSR/high-lane state are preserved. */
#ifndef SE64_ATOF64_H
#define SE64_ATOF64_H
#include "runtime.h"
#include <errno.h>
#include <fenv.h>
#include <stdlib.h>
#include <locale.h>
#include <stdio.h>
#include <string.h>
static inline int se_is_hex64(unsigned ch){
 return (ch>='0'&&ch<='9')||(ch>='a'&&ch<='f')||(ch>='A'&&ch<='F');
}
static inline int se_is_nanchar64(unsigned ch){
 return (ch>='0'&&ch<='9')||(ch>='a'&&ch<='z')||(ch>='A'&&ch<='Z')||ch=='_';
}
static inline int se_decimal_push64(SeCpu*c,char**text,size_t*n,size_t*capacity,unsigned ch){
 if(*n>SIZE_MAX-2)return c->error=SE_MEMORY;
 if(*n+2>*capacity){size_t grown=*capacity?*capacity:256;if(grown<=SIZE_MAX/2)grown*=2;else grown=*n+2;
  char*p=realloc(*text,grown);if(!p){fprintf(stderr,"se64_math_stop decimal_host_storage request=%zu\n",grown);return c->error=SE_TARGET;}*text=p;*capacity=grown;}
 (*text)[(*n)++]=(char)ch;(*text)[*n]=0;return SE_OK;
}
static inline int se_decimal_import64(SeCpu*c,int with_end){
 if(c->error)return c->error;
 uint64_t start=c->r[1],endp=c->r[2],p=start;unsigned ch,valid=0;char*text=NULL;size_t n=0,capacity=0;int caller_errno=errno;
#define SE_DEC_RETURN(value) do{int se_dec_rc64=(value);free(text);errno=caller_errno;return se_dec_rc64;}while(0)
#define SE_DEC_READ(address,out) do{out=(unsigned)se_load(c,(address),1);if(c->error)SE_DEC_RETURN(c->error);}while(0)
#define SE_DEC_TAKE() do{if(se_decimal_push64(c,&text,&n,&capacity,ch))SE_DEC_RETURN(c->error);if(p==UINT64_MAX)SE_DEC_RETURN(c->error=SE_MEMORY);++p;SE_DEC_READ(p,ch);}while(0)
 for(;;){SE_DEC_READ(p,ch);if(ch==' '||(ch>=9&&ch<=13)){if(p==UINT64_MAX)SE_DEC_RETURN(c->error=SE_MEMORY);++p;continue;}break;}
 if(ch=='+'||ch=='-')SE_DEC_TAKE();
 if(ch=='0'){
  unsigned x=0;
  if(p<UINT64_MAX)SE_DEC_READ(p+1,x);
  if(x=='x'||x=='X'){
   unsigned d0=0,d1=0;
   if(p<=UINT64_MAX-2)SE_DEC_READ(p+2,d0);
   int is_hex_float=se_is_hex64(d0);
   if(!is_hex_float&&d0=='.'&&p<=UINT64_MAX-3){SE_DEC_READ(p+3,d1);is_hex_float=se_is_hex64(d1);}
   if(is_hex_float){
    SE_DEC_TAKE(); /* '0' */
    SE_DEC_TAKE(); /* 'x'/'X' */
    while(se_is_hex64(ch)){valid=1;SE_DEC_TAKE();}
    if(ch=='.'){SE_DEC_TAKE();while(se_is_hex64(ch)){valid=1;SE_DEC_TAKE();}}
    if(valid&&(ch=='p'||ch=='P')){
     if(p<UINT64_MAX){
      uint64_t q=p+1;unsigned ex=0,ey=0;SE_DEC_READ(q,ex);ey=ex;
      if((ex=='+'||ex=='-')&&q<UINT64_MAX)SE_DEC_READ(q+1,ey);
      if(ey>='0'&&ey<='9'){SE_DEC_TAKE();if(ch=='+'||ch=='-')SE_DEC_TAKE();while(ch>='0'&&ch<='9')SE_DEC_TAKE();}
     }
    }
   }else{
    /* "0x..." without hex digits: C99/UCRT strtod consumes only '0' */
    valid=1;SE_DEC_TAKE();
   }
  }else{
   while(ch>='0'&&ch<='9'){valid=1;SE_DEC_TAKE();}
   if(ch=='.'){SE_DEC_TAKE();while(ch>='0'&&ch<='9'){valid=1;SE_DEC_TAKE();}}
   if(valid&&(ch=='e'||ch=='E')){
    if(p<UINT64_MAX){
     uint64_t q=p+1;unsigned ex=0,ey=0;SE_DEC_READ(q,ex);ey=ex;
     if((ex=='+'||ex=='-')&&q<UINT64_MAX)SE_DEC_READ(q+1,ey);
     if(ey>='0'&&ey<='9'){SE_DEC_TAKE();if(ch=='+'||ch=='-')SE_DEC_TAKE();while(ch>='0'&&ch<='9')SE_DEC_TAKE();}
    }
   }
  }
 }else if(ch=='i'||ch=='I'){
  unsigned c1=0,c2=0;
  if(p<=UINT64_MAX-2){SE_DEC_READ(p+1,c1);SE_DEC_READ(p+2,c2);}
  if((c1=='n'||c1=='N')&&(c2=='f'||c2=='F')){
   SE_DEC_TAKE();SE_DEC_TAKE();SE_DEC_TAKE();valid=1;
   if(p<=UINT64_MAX-4){
    unsigned t[5];const char*rest="inity";int match=1;
    for(int i=0;i<5;++i){SE_DEC_READ(p+(uint64_t)i,t[i]);if((t[i]|32u)!=(unsigned)rest[i]){match=0;break;}}
    if(match){for(int i=0;i<5;++i)SE_DEC_TAKE();}
   }
  }
 }else if(ch=='n'||ch=='N'){
  unsigned c1=0,c2=0;
  if(p<=UINT64_MAX-2){SE_DEC_READ(p+1,c1);SE_DEC_READ(p+2,c2);}
  if((c1=='a'||c1=='A')&&(c2=='n'||c2=='N')){
   SE_DEC_TAKE();SE_DEC_TAKE();SE_DEC_TAKE();valid=1;
   if(ch=='('){
    uint64_t q=p+1;int closed=0;size_t scan=0;
    while(q<UINT64_MAX&&scan<256){
     unsigned nc=0;SE_DEC_READ(q,nc);
     if(nc==')'){closed=1;break;}
     if(!se_is_nanchar64(nc))break;
     ++q;++scan;
    }
    if(closed){
     SE_DEC_TAKE(); /* '(' */
     while(ch!=')')SE_DEC_TAKE();
     SE_DEC_TAKE(); /* ')' */
    }
   }
  }
 }else{
  while(ch>='0'&&ch<='9'){valid=1;SE_DEC_TAKE();}
  if(ch=='.'){SE_DEC_TAKE();while(ch>='0'&&ch<='9'){valid=1;SE_DEC_TAKE();}}
  if(valid&&(ch=='e'||ch=='E')){
   if(p<UINT64_MAX){
    uint64_t q=p+1;unsigned ex=0,ey=0;SE_DEC_READ(q,ex);ey=ex;
    if((ex=='+'||ex=='-')&&q<UINT64_MAX)SE_DEC_READ(q+1,ey);
    if(ey>='0'&&ey<='9'){SE_DEC_TAKE();if(ch=='+'||ch=='-')SE_DEC_TAKE();while(ch>='0'&&ch<='9')SE_DEC_TAKE();}
   }
  }
 }
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)SE_DEC_RETURN(c->error);
 if(with_end&&endp&&!se_ptr(c,endp,8,1))SE_DEC_RETURN(c->error);
 double value=0.0;uint64_t end=start;
 if(valid){
  const struct lconv*locale=localeconv();if(!locale||!locale->decimal_point||strcmp(locale->decimal_point,"."))SE_DEC_RETURN(c->error=SE_TARGET);
  fenv_t saved;if(feholdexcept(&saved))SE_DEC_RETURN(c->error=SE_TARGET);
  int env=fesetenv(FE_DFL_ENV);char*last=NULL;errno=0;
  if(!env){double(*volatile convert)(const char*,char**)=strtod;value=convert(text,&last);}
  int restore=fesetenv(&saved);errno=caller_errno;
  if(env||restore||!last)SE_DEC_RETURN(c->error=SE_TARGET);
  size_t consumed=(size_t)(last-text);
  if(consumed==n)end=p;
  else if(consumed>0)end=p-(uint64_t)(n-consumed);
  else{value=0.0;end=start;}
 }
 if(with_end&&endp){se_store(c,endp,end,8);if(c->error)SE_DEC_RETURN(c->error);}
 uint64_t out;memcpy(&out,&value,8);se_setlane(c->xmm[0],0,8,out);if(with_end)c->r[0]=end;c->rip=ret;c->r[4]+=8;SE_DEC_RETURN(SE_OK);
#undef SE_DEC_TAKE
#undef SE_DEC_READ
#undef SE_DEC_RETURN
}
static inline int se_atof_import64(SeCpu*c){return se_decimal_import64(c,0);}
#endif
