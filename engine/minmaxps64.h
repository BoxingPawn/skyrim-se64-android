/* Packed MINPS/MAXPS with the full SDM semantics of se_minmaxss (runtime.h), applied per
 * lane: a NaN in either lane source returns source2 and raises IE, subnormal sources become
 * signed zero under DAZ or raise DE, equal values (incl. +0/-0) return source2. Status flags
 * of all four lanes accumulate; an unmasked raised flag (#XM) or reserved MXCSR bits stop
 * with neither the destination nor MXCSR committed. Lift extension header (lift_ext_simdfp). */
#ifndef SE64_MINMAXPS64_H
#define SE64_MINMAXPS64_H
static inline int se_minmaxps64(SeCpu*c,uint8_t*dst,const uint8_t*source2,unsigned minimum){
 if(c->error)return c->error;
 if(!dst||!source2||minimum>1)return c->error=SE_TARGET;
 if(c->mxcsr&UINT32_C(0xffff0000))return c->error=SE_TRAP;
 uint32_t raise=0;uint8_t out[16];
 for(unsigned j=0;j<4;++j){
  uint32_t a,b,result;memcpy(&a,dst+4*j,4);memcpy(&b,source2+4*j,4);
  if(c->mxcsr&0x40){if(!(a&UINT32_C(0x7f800000)))a&=UINT32_C(0x80000000);if(!(b&UINT32_C(0x7f800000)))b&=UINT32_C(0x80000000);}
  uint32_t aa=a&UINT32_C(0x7fffffff),bb=b&UINT32_C(0x7fffffff);
  if(aa>UINT32_C(0x7f800000)||bb>UINT32_C(0x7f800000)){raise|=1;result=b;}
  else{
   if((aa&&aa<UINT32_C(0x800000))||(bb&&bb<UINT32_C(0x800000)))raise|=2;
   if(a==b||(!aa&&!bb))result=b;
   else{int less=((a^b)&UINT32_C(0x80000000))?!!(a>>31):((a>>31)?a>b:a<b);result=minimum?(less?a:b):(less?b:a);}
  }
  memcpy(out+4*j,&result,4);
 }
 if(raise&~(c->mxcsr>>7))return c->error=SE_TRAP;
 c->mxcsr|=raise;memcpy(dst,out,16);return SE_OK;
}
#endif
