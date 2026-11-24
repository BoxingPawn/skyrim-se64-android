/* MINSD/MAXSD with the full SDM semantics of se_minmaxss at 64 bits: NaN in either source
 * returns source2 and raises IE, subnormal sources become signed zero under DAZ or raise DE,
 * equal values (incl. +0/-0) return source2; the upper lane is preserved. An unmasked raised
 * flag (#XM) or reserved MXCSR bits stop with nothing committed. Lift extension header. */
#ifndef SE64_MINMAXSD64_H
#define SE64_MINMAXSD64_H
static inline int se_minmaxsd64(SeCpu*c,uint8_t*dst,uint64_t b,unsigned minimum){
 if(c->error)return c->error;
 if(!dst||minimum>1)return c->error=SE_TARGET;
 if(c->mxcsr&UINT32_C(0xffff0000))return c->error=SE_TRAP;
 const uint64_t sign=UINT64_C(0x8000000000000000),expo=UINT64_C(0x7ff0000000000000);
 uint64_t a,result;uint32_t raise=0;memcpy(&a,dst,8);
 if(c->mxcsr&0x40){if(!(a&expo))a&=sign;if(!(b&expo))b&=sign;}
 uint64_t aa=a&~sign,bb=b&~sign;
 if(aa>expo||bb>expo){raise=1;result=b;}
 else{
  if((aa&&aa<UINT64_C(0x0010000000000000))||(bb&&bb<UINT64_C(0x0010000000000000)))raise=2;
  if(a==b||(!aa&&!bb))result=b;
  else{int less=((a^b)&sign)?!!(a>>63):((a>>63)?a>b:a<b);result=minimum?(less?a:b):(less?b:a);}
 }
 if(raise&~(c->mxcsr>>7))return c->error=SE_TRAP;
 c->mxcsr|=raise;memcpy(dst,&result,8);return SE_OK;
}
#endif
