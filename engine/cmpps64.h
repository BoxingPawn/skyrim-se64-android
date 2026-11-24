/* CMPccPS/CMPccSS (imm8 0..7) with full SDM semantics per lane: subnormal sources become
 * signed zero under DAZ or raise DE, an unordered pair (either NaN) compares false for
 * EQ/LT/LE/ORD and true for NEQ/NLT/NLE/UNORD; the signaling predicates LT/LE/NLT/NLE raise
 * IE for any NaN, the quiet ones only for an SNaN. Flags of all lanes accumulate; an unmasked
 * raised flag (#XM) or reserved MXCSR bits stop with neither destination nor MXCSR committed.
 * Lift extension header (lift_ext_simdfp). */
#ifndef SE64_CMPPS64_H
#define SE64_CMPPS64_H
static inline int se_cmpps64(SeCpu*c,uint8_t*dst,const uint8_t*source2,unsigned predicate,unsigned lanes){
 if(c->error)return c->error;
 if(!dst||!source2||predicate>7||(lanes!=1&&lanes!=4))return c->error=SE_TARGET;
 if(c->mxcsr&UINT32_C(0xffff0000))return c->error=SE_TRAP;
 uint32_t raise=0;uint8_t out[16];memcpy(out,dst,16);
 const int signaling=predicate==1||predicate==2||predicate==5||predicate==6;
 for(unsigned j=0;j<lanes;++j){
  uint32_t a,b;memcpy(&a,dst+4*j,4);memcpy(&b,source2+4*j,4);
  if(c->mxcsr&0x40){if(!(a&UINT32_C(0x7f800000)))a&=UINT32_C(0x80000000);if(!(b&UINT32_C(0x7f800000)))b&=UINT32_C(0x80000000);}
  uint32_t aa=a&UINT32_C(0x7fffffff),bb=b&UINT32_C(0x7fffffff);
  int an=aa>UINT32_C(0x7f800000),bn=bb>UINT32_C(0x7f800000),un=an||bn;
  if(un){int snan=(an&&!(a&UINT32_C(0x400000)))||(bn&&!(b&UINT32_C(0x400000)));if(signaling||snan)raise|=1;}
  else if((aa&&aa<UINT32_C(0x800000))||(bb&&bb<UINT32_C(0x800000)))raise|=2;
  int eq=!un&&(a==b||(!aa&&!bb));
  int lt=!un&&!eq&&(((a^b)&UINT32_C(0x80000000))?!!(a>>31):((a>>31)?a>b:a<b));
  int r;switch(predicate){case 0:r=eq;break;case 1:r=lt;break;case 2:r=lt||eq;break;case 3:r=un;break;
   case 4:r=!eq;break;case 5:r=!lt;break;case 6:r=!(lt||eq);break;default:r=!un;break;}
  uint32_t v=r?UINT32_MAX:0;memcpy(out+4*j,&v,4);
 }
 if(raise&~(c->mxcsr>>7))return c->error=SE_TRAP;
 c->mxcsr|=raise;memcpy(dst,out,16);return SE_OK;
}
#endif
