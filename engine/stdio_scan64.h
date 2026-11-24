/* round21:se64-glm-stdio3 UCRT __stdio_common_vfscanf / __stdio_common_vfwscanf.
 * Input is one SeStreams64 token stream (file_streams64.h model): a bounded
 * window of translated units is slurped under the registry gate, the scan runs
 * against it and the stream is left at the physical offset of the first
 * unconsumed unit, so a mismatched lookahead char stays unread like UCRT.
 * One unit is one byte of the stream widened to 0..255 (C locale); wide scanf
 * therefore sees UTF-16 units <=0xFF exactly like narrow scanf. Conversions:
 * %d %i %u %x/%X (hh h l ll I32 I64 sizes), %e %E %f %F %g %G %a %A (strtod
 * decimal forms + inf/infinity/nan), %s %S %c %C %[...] with widths and the
 * modern narrow/wide specifier mapping (%ls %hs %ws %lc %hc %wc explicit),
 * %n, %o (C octal: optional sign, octal digits only, no 0x prefix),
 * suppression '*', literal and whitespace matching. %p, positional
 * "%N$", the legacy-wide option bit with a bare %s/%S/%c/%C/%[, unknown
 * option bits, a non-NULL locale, writer streams, unreadable std tokens,
 * inputs longer than the 2048-unit window and numbers wider than 64 chars
 * are explicit stops. Out-of-range integers clamp like strtoull; hex floats
 * are not scanned (stop-free divergence is avoided: 0x input yields 0 for
 * %x/%i and matches only '0' for %f).
 * round21:se64-glm-revfix the format walk validates EVERY conversion (it used
 * to stop at the first %s/%c/%[, so a later unmodelled spec fired after guest
 * memory had already been written), and the width now budgets the floating
 * conversions exactly like the integer ones (sign, '.', exponent included).
 * Return: assigned count or EOF. */
#ifndef SE64_STDIO_SCAN64_H
#define SE64_STDIO_SCAN64_H
#include "file_streams_ext64.h"
#include <stdlib.h>
enum{SE_SCAN64_UNITS=2048};
#define SE_SCAN64_OPTIONS UINT64_C(0x7)
enum{SE_SCAN_VFSCANF,SE_SCAN_VFWSCANF};
static inline int se_scan64_space(unsigned u){return u==' '||u=='\t'||u=='\n'||u=='\v'||u=='\f'||u=='\r';}
static inline int se_scan64_digit(unsigned u,unsigned base){
 unsigned d=u>='0'&&u<='9'?u-'0':u>='a'&&u<='f'?u-'a'+10:u>='A'&&u<='F'?u-'A'+10:16;
 return d<base?(int)d:-1;
}
typedef struct{uint32_t unit[SE_SCAN64_UNITS];int64_t bound[SE_SCAN64_UNITS+1];unsigned count,at;int eof,assigned,arg_at;}SeScan64;
/* Slurp under the gate: translated units plus the physical offset before each. */
static inline int se_scan64_slurp(SeStreams64*s,int index,SeScan64*in){
 SeStream64Entry*e=&s->streams[index];FILE*f=e->stream;memset(in,0,sizeof(*in));in->eof=1;
 if(e->writer)return SE_TARGET;
 int64_t at=ftello(f);if(at<0)return SE_TARGET;
 in->bound[0]=at;
 if(e->text&&e->text_eof)return SE_OK;
 in->eof=0;
 while(in->count<SE_SCAN64_UNITS){
  in->bound[in->count]=ftello(f);
  int ch=getc(f);
  if(ch==EOF){in->eof=1;break;}
  if(e->text){
   if(ch==0x1a){e->text_eof=1;in->eof=1;break;} /* Ctrl-Z ends text input like fgetc */
   if(ch=='\r'){int next=getc(f);if(next=='\n')ch='\n';else if(next!=EOF)ungetc(next,f);else if(ferror(f)){in->eof=1;break;}}
  }
  in->unit[in->count++]=(uint32_t)(uint8_t)ch;
 }
 in->bound[in->count]=ftello(f);
 return SE_OK;
}
/* Next unconsumed unit: -1 end of input, -2 window exhausted (cannot decide). */
static inline int se_scan64_peek(const SeScan64*in){
 if(in->at<in->count)return (int)in->unit[in->at];
 return in->eof?-1:-2;
}
static inline int se_scan64_fmt(SeCpu*c,uint64_t*at,int wide){
 unsigned ch=(unsigned)se_load(c,*at,wide?2u:1u);if(c->error)return -1;
 *at+=wide?2u:1u;return (int)ch;
}
/* Append base-N digits from the input; returns digits appended. */
/* round21:se64-glm-stdio4 `units` is the conversion width budget (UINT32_MAX when
 * the format gave no width): a numeric conversion may consume at most that many
 * input units, sign and 0x prefix included. */
static inline unsigned se_scan64_digits(SeScan64*in,unsigned base,char*buf,unsigned n,unsigned cap,unsigned units){
 unsigned used=0;
 while(n+used<cap&&used<units){
  int ch=se_scan64_peek(in);if(ch==-2)return -1;
  int d=ch<0?-1:se_scan64_digit((unsigned)ch,base);
  if(d<0)break;
  buf[n+used++]=(char)(d<10?'0'+d:'a'+d-10);in->at++;
 }
 if(n+used>=cap){int nx=se_scan64_peek(in);if(nx>=0&&se_scan64_digit((unsigned)nx,base)>=0)return UINT32_MAX;} /* >78-digit numbers stop */
 return used;
}
static inline int se_scan64_store(SeCpu*c,uint64_t where,uint64_t value,unsigned bytes){
 if(!where)return c->error=SE_MEMORY;
 se_store(c,where,value,bytes);return c->error;
}
/* round21:se64-glm-revfix %f-family scan into buf with the conversion width
 * budget `units` (UINT32_MAX when the format gave no width): every unit the
 * conversion consumes counts, '.', exponent letter/sign and digits included
 * (the sign itself is spent by the caller). Returns 1 ok, 0 clean mismatch,
 * -1 window exhausted. */
static inline int se_scan64_float(SeScan64*in,unsigned units,char*buf,unsigned cap){
 unsigned n=0;int any=0;int u=se_scan64_peek(in);if(u==-2)return -1;if(u<0)return 0;
 const char*word=(u=='i'||u=='I')?"infinity":(u=='n'||u=='N')?"nan":0;
 if(word){
  unsigned save=in->at;const char*p=word;int ok=1;
  while(*p){
   if(!units){ok=0;break;} /* the width cuts the word: the short form decides */
   int v=se_scan64_peek(in);if(v==-2)return -1;if(v<0||((unsigned)(v|32)!=(unsigned)(unsigned char)*p)){ok=0;break;}
   in->at++;p++;units--;
  }
  if(!ok){in->at=save;p=word;unsigned got=0;
   while(got<3&&got<units){int v=se_scan64_peek(in);if(v==-2)return -1;if(v<0||((unsigned)(v|32)!=(unsigned)(unsigned char)p[got]))break;in->at++;got++;}
   if(got!=3)return 0;
   p=(word[0]=='i')?"inf":"nan";}
  while(*p&&n<cap)buf[n++]=*p++;
  if(n>=cap)return -1;buf[n]=0;return 1;
 }
 while(n<cap&&units){int ch=se_scan64_peek(in);if(ch==-2)return -1;if(ch<0||se_scan64_digit((unsigned)ch,10)<0)break;buf[n++]=(char)ch;in->at++;units--;any=1;}
 if(n<cap&&units&&se_scan64_peek(in)=='.'){buf[n++]='.';in->at++;units--;
  while(n<cap&&units){int ch=se_scan64_peek(in);if(ch==-2)return -1;if(ch<0||se_scan64_digit((unsigned)ch,10)<0)break;buf[n++]=(char)ch;in->at++;units--;any=1;}}
 if(any&&n+24<cap&&units&&(se_scan64_peek(in)=='e'||se_scan64_peek(in)=='E')){
  unsigned save=in->at,left=units-1;char esign=0;in->at++; /* 'e' costs one unit */
  int v=se_scan64_peek(in);if(v==-2)return -1;
  int ok=1;
  if(v=='+'||v=='-'){if(!left)ok=0;else{esign=(char)v;in->at++;left--;v=se_scan64_peek(in);if(v==-2)return -1;}}
  if(ok&&v>=0&&se_scan64_digit((unsigned)v,10)>=0&&left){ /* 'e' needs a digit inside the budget */
   buf[n++]='e';if(esign)buf[n++]=esign;
   while(n<cap&&left){int ch=se_scan64_peek(in);if(ch==-2)return -1;if(ch<0||se_scan64_digit((unsigned)ch,10)<0)break;buf[n++]=(char)ch;in->at++;left--;}
  }else in->at=save;
 }
 if(!any)return 0;
 if(n>=cap)return -1;buf[n]=0;return 1;
}

/* Input-independent format walk: every stop the scan could take on the FORMAT
 * alone fires here, before any guest write or stream move. */
static inline int se_scan64_validate(SeCpu*c,uint64_t at,int wide,int legacy_wide){
 for(unsigned scanned=0;scanned<8192;++scanned){
  if(++c->steps>c->step_limit)return c->error=SE_STEPS;
  int ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;
  if(!ch){c->error=SE_OK;return SE_OK;}
  if(se_scan64_space((unsigned)ch)||ch!='%')continue;
  ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;
  if(!ch)return c->error=SE_TARGET; /* '%' at the end of the format */
  if(ch=='*'){ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;if(!ch)return c->error=SE_TARGET;}
  if(ch>='0'&&ch<='9'){
   unsigned width=0;
   do{width=width*10u+(unsigned)ch-'0';if(width>4095)return c->error=SE_TARGET;
      ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;}while(ch>='0'&&ch<='9');
   if(!width)return c->error=SE_TARGET;
  }
  int bits=32,explicit_length=0;
  if(ch=='h'){explicit_length=1;bits=16;ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;if(ch=='h'){bits=8;ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;}}
  else if(ch=='l'){explicit_length=1;ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;if(ch=='l'){bits=64;ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;}}
  else if(ch=='w'){explicit_length=1;ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;
   if(ch!='s'&&ch!='c'&&ch!='['&&ch!='S'&&ch!='C')return c->error=SE_TARGET;}
  else if(ch=='I'){explicit_length=1;ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;
   if(ch=='3'){ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;if(ch!='2')return c->error=SE_TARGET;ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;}
   else if(ch=='6'){ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;if(ch!='4')return c->error=SE_TARGET;bits=64;ch=se_scan64_fmt(c,&at,wide);if(ch<0)return c->error;}
   else return c->error=SE_TARGET;}
  int numeric=ch=='d'||ch=='i'||ch=='u'||ch=='x'||ch=='X'||ch=='o',floating=ch=='e'||ch=='E'||ch=='f'||ch=='F'||ch=='g'||ch=='G'||ch=='a'||ch=='A';
  if(ch=='n'||ch=='%'||numeric||floating)continue;
  if(ch=='s'||ch=='S'||ch=='c'||ch=='C'){
   if(legacy_wide&&!explicit_length)return c->error=SE_TARGET; /* bare specifiers: legacy remapping unmodelled */
   continue; /* element width resolved at scan time; keep walking the format */
  }
  if(ch=='['&&legacy_wide)return c->error=SE_TARGET;
  if(ch=='['){
   int f=se_scan64_fmt(c,&at,wide);if(f<0)return c->error;
   if(f=='^'){f=se_scan64_fmt(c,&at,wide);if(f<0)return c->error;}
   if(f==']')f=se_scan64_fmt(c,&at,wide);
   for(;;){
    if(f<0)return c->error;
    if(!f)return c->error=SE_TARGET; /* unterminated %[ */
    if(f==']')break; /* scanset complete: the walk continues after it */
    if(f>255)return c->error=SE_TARGET;
    int g=se_scan64_fmt(c,&at,wide);if(g<0)return c->error;
    if(g=='-'){
     int h=se_scan64_fmt(c,&at,wide);if(h<0)return c->error;
     if(h==']')break; /* trailing '-' closes the scanset */
     if(h>255||(unsigned)h<(unsigned)f)return c->error=SE_TARGET;
     f=se_scan64_fmt(c,&at,wide);if(f<0)return c->error;
    }else f=g;
   }
   continue;
  }
  return c->error=SE_TARGET; /* %p positional '$' and unknown letters */
 }
 return c->error=SE_STEPS;
}

/* The scan proper: no stream state is touched here, only `in`. Returns an
 * error code (0 ok). input_end is set when input ran out before the first
 * assignment could complete. */
static inline int se_scan64_parse(SeCpu*c,SeScan64*in,uint64_t format,uint64_t arglist,int wide_format,int legacy_wide,int*input_end_out){
 uint64_t at=format;int input_end=0;
 for(unsigned scanned=0;scanned<8192;++scanned){
  if(++c->steps>c->step_limit)return c->error=SE_STEPS;
  int ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;
  if(!ch)break;
  if(se_scan64_space((unsigned)ch)){ /* whitespace directive: eat all whitespace */
   for(;;){int u=se_scan64_peek(in);if(u==-2)return c->error=SE_TARGET;if(u<0||!se_scan64_space((unsigned)u))break;in->at++;}
   continue;
  }
  if(ch!='%'){ /* literal */
   int u=se_scan64_peek(in);
   if(u==-2)return c->error=SE_TARGET;
   if(u<0){input_end=1;break;}
   if(u!=ch)break;
   in->at++;continue;
  }
  ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;
  if(!ch)return c->error=SE_TARGET; /* '%' at end of format */
  int suppress=0;
  if(ch=='*'){suppress=1;ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;if(!ch)return c->error=SE_TARGET;}
  unsigned width=0;
  if(ch>='0'&&ch<='9'){
   do{width=width*10u+(unsigned)ch-'0';if(width>4095)return c->error=SE_TARGET;
      ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;}while(ch>='0'&&ch<='9');
   if(!width)return c->error=SE_TARGET;
  }
  int bits=32,bytes=4,long_size=0,widen=-1; /* widen: 0 narrow, 1 wide, -1 follow the function */
  if(ch=='h'){bits=16;bytes=2;ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;
   if(ch=='h'){bits=8;bytes=1;ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;}}
  else if(ch=='l'){long_size=1;ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;
   if(ch=='l'){bits=64;bytes=8;ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;}}
  else if(ch=='w'){widen=1;ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;
   if(ch!='s'&&ch!='c'&&ch!='['&&ch!='S'&&ch!='C')return c->error=SE_TARGET;}
  else if(ch=='I'){ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;
   if(ch=='3'){ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;if(ch!='2')return c->error=SE_TARGET;ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;}
   else if(ch=='6'){ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;if(ch!='4')return c->error=SE_TARGET;bits=64;bytes=8;ch=se_scan64_fmt(c,&at,wide_format);if(ch<0)return c->error;}
   else return c->error=SE_TARGET;}
  int numeric=ch=='d'||ch=='i'||ch=='u'||ch=='x'||ch=='X'||ch=='o',floating=ch=='e'||ch=='E'||ch=='f'||ch=='F'||ch=='g'||ch=='G'||ch=='a'||ch=='A';
  if(ch=='n'){ /* %n: units consumed so far, never counted, no store failure invented */
   if(!suppress){uint64_t where=se_load(c,arglist+8*in->arg_at,8);if(c->error)return c->error;in->arg_at++;
    int nb=bits==64?8:bits==16?2:bits==8?1:4; /* Windows long stays 32-bit */
    int bad=se_scan64_store(c,where,in->at,nb);if(bad)return bad;}
   continue;
  }
  if(!numeric&&!floating&&ch!='s'&&ch!='S'&&ch!='c'&&ch!='C'&&ch!='%'&&ch!='[')
   return c->error=SE_TARGET; /* %p positional '$' and unknown letters stop */
  if(ch=='%'){
   int u=se_scan64_peek(in);
   if(u==-2)return c->error=SE_TARGET;
   if(u<0){input_end=1;break;}
   if(u!='%')break;
   in->at++;continue;
  }
  uint64_t where=0;
  if(!suppress){where=se_load(c,arglist+8*in->arg_at,8);if(c->error)return c->error;in->arg_at++;}
  if(numeric||floating){ /* d i u x and the float family skip leading whitespace */
   for(;;){int u=se_scan64_peek(in);if(u==-2)return c->error=SE_TARGET;if(u<0||!se_scan64_space((unsigned)u))break;in->at++;}
  }
  if(numeric){
   int negative=0;int u=se_scan64_peek(in);
   if(u==-2)return c->error=SE_TARGET;
   if(u<0){input_end=1;break;}
   unsigned budget=width?width:UINT32_MAX; /* width counts every unit the conversion consumes */
   if(u=='+'||u=='-'){negative=u=='-';in->at++;--budget;}
   char buf[80];unsigned n=0,used=0;
   u=se_scan64_peek(in);if(u==-2)return c->error=SE_TARGET;
   if(u=='0'&&budget&&(ch=='x'||ch=='X'||ch=='i')){
    buf[n++]='0';in->at++;used=1;--budget;
    int u1=se_scan64_peek(in);if(u1==-2)return c->error=SE_TARGET;
    if(u1=='x'||u1=='X'){
     int u2=in->at+1<in->count?(int)in->unit[in->at+1]:in->eof?-1:-2;
     if(u2==-2)return c->error=SE_TARGET;
     if(u2>=0&&se_scan64_digit((unsigned)u2,16)>=0&&budget){buf[n++]='x';in->at++;used=0;--budget;}
    }
    unsigned more=(ch=='x'||ch=='X')?16u:ch=='i'?(u1=='x'||u1=='X')?16u:8u:16u;
    if(!(ch=='i'&&more==8u&&(u1<0||se_scan64_digit((unsigned)u1,8)<0))){
     unsigned got=se_scan64_digits(in,more,buf,n,sizeof buf,budget);if(got==UINT32_MAX)return c->error=SE_TARGET;n+=got;used+=got;
    }
   }else{
    unsigned base=ch=='i'?10u:(ch=='x'||ch=='X')?16u:ch=='o'?8u:10u;
    unsigned got=se_scan64_digits(in,base,buf,0,sizeof buf,budget);if(got==UINT32_MAX)return c->error=SE_TARGET;n=used=got;
   }
   if(!used){if(se_scan64_peek(in)==-1)input_end=1;break;}
   buf[n>=sizeof buf?sizeof buf-1:n]=0;
   unsigned parse_base=ch=='i'?0u:(ch=='x'||ch=='X')?16u:ch=='o'?8u:10u; /* %i autodetects from the collected text */
   uint64_t value=strtoull(buf,NULL,parse_base);
   if(negative)value=UINT64_MAX-value+1;
   if(!suppress){int bad=se_scan64_store(c,where,value,bytes);if(bad)return bad;in->assigned++;}
   continue;
  }
  if(floating){
   int negative=0;int u=se_scan64_peek(in);
   if(u==-2)return c->error=SE_TARGET;
   if(u<0){input_end=1;break;}
   unsigned budget=width?width:UINT32_MAX; /* the width counts every unit, sign included */
   if(u=='+'||u=='-'){negative=u=='-';in->at++;--budget;}
   char buf[96];int got=se_scan64_float(in,budget,buf,sizeof buf-1);
   if(got==-1)return c->error=SE_TARGET;
   if(!got){if(se_scan64_peek(in)==-1)input_end=1;break;}
   else{double value=strtod(buf,NULL);if(negative)value=-value;
    if(long_size||bits==64){uint64_t raw;memcpy(&raw,&value,8);
     if(!suppress){int bad=se_scan64_store(c,where,raw,8);if(bad)return bad;in->assigned++;}}
    else{float small=(float)value;uint32_t raw;memcpy(&raw,&small,4);
     if(!suppress){int bad=se_scan64_store(c,where,raw,4);if(bad)return bad;in->assigned++;}}
    continue;}
  }
  /* %s %S %c %C %[ : resolve the element width */
  int wide_store;
  if(widen>=0)wide_store=widen;
  else if(long_size||bits==64)wide_store=1; /* l/ll elements are wide */
  else if(bits==16||bits==8)wide_store=0;   /* h/hh elements are narrow */
  else{
   if(legacy_wide)return c->error=SE_TARGET;
   if(ch=='s'||ch=='c'||ch=='[')wide_store=wide_format?1:0;
   else wide_store=wide_format?0:1; /* %S/%C are the opposite of %s/%c */
  }
  uint8_t set[32];int invert=0;
  if(ch=='['){
   memset(set,0,sizeof set);
   int f=se_scan64_fmt(c,&at,wide_format);if(f<0)return c->error;
   if(f=='^'){invert=1;f=se_scan64_fmt(c,&at,wide_format);if(f<0)return c->error;}
   if(f==']'){set[']'>>3]|=1u<<(']'&7);f=se_scan64_fmt(c,&at,wide_format);if(f<0)return c->error;}
   for(;;){
    if(f<0)return c->error;
    if(!f)return c->error=SE_TARGET; /* unterminated %[ in the format */
    if(f==']')break;
    if(f>255)return c->error=SE_TARGET; /* non-ASCII scanset elements unmodelled */
    int g=se_scan64_fmt(c,&at,wide_format);if(g<0)return c->error;
    if(g=='-'){
     int h=se_scan64_fmt(c,&at,wide_format);if(h<0)return c->error;
     if(h==']'){set[f>>3]|=1u<<(f&7);set['-'>>3]|=1u<<('-'&7);break;}
     if(h>255||(unsigned)h<(unsigned)f)return c->error=SE_TARGET;
     for(int k=f;k<=h;++k)set[k>>3]|=1u<<(k&7);
     f=se_scan64_fmt(c,&at,wide_format);if(f<0)return c->error;
    }else{set[f>>3]|=1u<<(f&7);f=g;}
   }
   if(invert)for(unsigned i=0;i<32;++i)set[i]^=255u;
  }
  unsigned limit=width?width:(ch=='c'?1u:UINT32_MAX),stored=0;
  if(ch=='s')for(;;){int u=se_scan64_peek(in);if(u==-2)return c->error=SE_TARGET;if(u<0||!se_scan64_space((unsigned)u))break;in->at++;}
  while(stored<limit){
   int u=se_scan64_peek(in);
   if(u==-2)return c->error=SE_TARGET;
   if(u<0)break;
   if(ch=='['&&!((set[(unsigned)u>>3]>>(u&7))&1))break;
   if(ch=='s'&&se_scan64_space((unsigned)u))break;
   in->at++;stored++;
   if(!suppress){int bad=se_scan64_store(c,where+(uint64_t)stored-1,(uint64_t)(unsigned)u,wide_store?2u:1u);if(bad)return bad;}
  }
  if(!suppress&&ch!='c'){int bad=se_scan64_store(c,where+(uint64_t)stored,0,wide_store?2u:1u);if(bad)return bad;}
  if(!stored){if(se_scan64_peek(in)==-1)input_end=1;break;}
  if(!suppress)in->assigned++;
 }
 *input_end_out=input_end;
 return SE_OK;
}
static inline int se_vfscanf_import64(SeCpu*c,SeStreams64*s,int wide_format){
 uint64_t options=se_winarg(c,0),token=se_winarg(c,1),format=se_winarg(c,2),locale=se_winarg(c,3),arglist=se_winarg(c,4);
 if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error; /* genuine import return slot readable */
 if(options&~SE_SCAN64_OPTIONS||locale||!format||!s)return c->error=SE_TARGET;
 int legacy_wide=(options&UINT64_C(4))!=0;
 if(se_scan64_validate(c,format,wide_format,legacy_wide))return c->error; /* format-only stops happen before any effect */
 static _Thread_local SeScan64 in; /* one scan at a time per host thread: single guest turn */
 memset(&in,0,sizeof in);in.eof=1;
 int std_token=se_stream_is_stdio(token),index=-1;
 if(!std_token){
  if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
  index=se_stream64_lookup(s,token);
  if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
  int bad=se_scan64_slurp(s,index,&in);
  pthread_mutex_unlock(&s->gate);
  if(bad)return c->error=SE_TARGET;
 }else if(token!=SE_STDIO64_BASE+SE_STDIO64_IN)return c->error=SE_TARGET; /* stdin: EOF-only source; stdout/stderr unreadable */
 int64_t entry=in.bound[0];int input_end=0;
 int rc=se_scan64_parse(c,&in,format,arglist,wide_format,legacy_wide,&input_end);
 if(rc||c->error){ /* a stop restores the stream to the position on entry */
  if(!std_token){
   if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
   int live=se_stream64_lookup(s,token);
   if(live>=0&&fseeko(s->streams[live].stream,(off_t)entry,SEEK_SET))c->error=c->error?c->error:SE_TARGET;
   pthread_mutex_unlock(&s->gate);
  }
  return rc?rc:c->error;
 }
 {unsigned k=in.at; /* leave the stream at the first unconsumed unit; logical follows the units read */
  if(!std_token){
   if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
   int live=se_stream64_lookup(s,token);
   if(live<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
   s->streams[live].logical+=k;
   if(fseeko(s->streams[live].stream,(off_t)in.bound[k],SEEK_SET))c->error=SE_TARGET;
   pthread_mutex_unlock(&s->gate);
  }
 }
 if(c->error)return c->error;
 if(input_end&&!in.assigned)return se_crt_return(c,UINT32_MAX); /* EOF: input failure before the first assignment */
 return se_crt_return(c,(uint64_t)(uint32_t)in.assigned);
}
#endif
