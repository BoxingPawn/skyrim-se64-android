/* Typed Win64 vcruntime __RTDynamicCast(inptr,VfDelta,SrcType,TargetType,isReference)
 * from the image's own MSVC x64 RTTI (image-relative, COL signature 1):
 * NULL inptr -> NULL; complete object = inptr - COL.offset (+ construction
 * displacement if cdOffset); inptr -= VfDelta; single inheritance takes the
 * first visible base of the target type; multiple (non-virtual) inheritance
 * tries the down-cast whose contained source instance sits at the source offset,
 * then an unambiguous visible cross-cast; result = complete + PMDtoOffset.
 * Type identity: same descriptor or equal decorated name. Virtual inheritance
 * hierarchies, a failing reference cast (std::bad_cast throw), non-RTTI or
 * malformed locators (__non_rtti_object) and image-base mismatch stop. */
#ifndef SE64_RTDYNAMICCAST64_H
#define SE64_RTDYNAMICCAST64_H
#include "runtime.h"
#include "abi.h"
static inline int se_rtti_name_eq64(SeCpu*c,uint64_t a,uint64_t b,int*eq){
 if(a==b){*eq=1;return 0;}
 for(unsigned i=0;i<4096;++i){unsigned x=(unsigned)se_load(c,a+16+i,1),y=(unsigned)se_load(c,b+16+i,1);if(c->error)return c->error;if(x!=y){*eq=0;return 0;}if(!x){*eq=1;return 0;}}
 return c->error=SE_TARGET;
}
static inline int64_t se_rtti_s32(SeCpu*c,uint64_t a){return (int64_t)(int32_t)(uint32_t)se_load(c,a,4);}
static inline int se_rtti_pmd64(SeCpu*c,uint64_t self,uint64_t bcd,int64_t*off){
 int64_t mdisp=se_rtti_s32(c,bcd+8),pdisp=se_rtti_s32(c,bcd+12),vdisp=se_rtti_s32(c,bcd+16);if(c->error)return c->error;
 int64_t r=0;if(pdisp>=0){r=pdisp;uint64_t vbt=se_load(c,self+(uint64_t)r,8);if(c->error)return c->error;r+=se_rtti_s32(c,vbt+(uint64_t)vdisp);if(c->error)return c->error;}
 *off=r+mdisp;return 0;
}
static inline int se_rtdynamiccast_import64(SeCpu*c,uint64_t image_base){
 if(c->error)return c->error;
 uint64_t in=c->r[1],src_t=c->r[8],dst_t=c->r[9];int64_t vfdelta=(int64_t)(int32_t)(uint32_t)c->r[2];uint32_t is_ref=(uint32_t)se_winarg(c,4);
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 uint64_t result=0;
 if(in){
  SeCpu p=*c;p.error=0;SeCpu*q=&p;
  uint64_t vft=se_load(q,in,8);uint64_t col=se_load(q,vft-8,8);if(q->error)return c->error=SE_TARGET;
  uint32_t sig=(uint32_t)se_load(q,col,4);int64_t off=se_rtti_s32(q,col+4),cdoff=se_rtti_s32(q,col+8);uint32_t chd_rva=(uint32_t)se_load(q,col+16,4),self_rva=(uint32_t)se_load(q,col+20,4);
  if(q->error||sig!=1||col-self_rva!=image_base)return c->error=SE_TARGET;
  uint64_t complete=in-(uint64_t)off;if(cdoff){complete+=(uint64_t)se_rtti_s32(q,in-(uint64_t)cdoff);if(q->error)return c->error=SE_TARGET;}
  uint64_t chd=image_base+chd_rva;uint32_t attr=(uint32_t)se_load(q,chd+4,4),count=(uint32_t)se_load(q,chd+8,4);uint64_t bca=image_base+(uint32_t)se_load(q,chd+12,4);
  if(q->error||count>4096||(attr&2))return c->error=SE_TARGET; /* virtual inheritance: open */
  uint64_t inptr=in-(uint64_t)vfdelta;int64_t src_off=(int64_t)(inptr-complete);uint64_t found=0;
  if(!(attr&1)){
   for(uint32_t i=0;i<count&&!found;++i){uint64_t bcd=image_base+(uint32_t)se_load(q,bca+4*i,4);uint64_t td=image_base+(uint32_t)se_load(q,bcd,4);uint32_t ba=(uint32_t)se_load(q,bcd+20,4);if(q->error)return c->error=SE_TARGET;
    int eq;if(se_rtti_name_eq64(q,td,dst_t,&eq))return c->error=SE_TARGET;if(eq&&!(ba&1))found=bcd;}
  }else{
   for(uint32_t i=0;i<count&&!found;++i){uint64_t bcd=image_base+(uint32_t)se_load(q,bca+4*i,4);uint64_t td=image_base+(uint32_t)se_load(q,bcd,4);uint32_t contained=(uint32_t)se_load(q,bcd+4,4);if(q->error)return c->error=SE_TARGET;
    int eq;if(se_rtti_name_eq64(q,td,dst_t,&eq))return c->error=SE_TARGET;if(!eq)continue;
    for(uint32_t j=0;j<contained&&i+1+j<count;++j){uint64_t sub=image_base+(uint32_t)se_load(q,bca+4*(i+1+j),4);uint64_t std_=image_base+(uint32_t)se_load(q,sub,4);if(q->error)return c->error=SE_TARGET;
     int seq;if(se_rtti_name_eq64(q,std_,src_t,&seq))return c->error=SE_TARGET;if(!seq)continue;int64_t o;if(se_rtti_pmd64(q,complete,sub,&o))return c->error=SE_TARGET;if(o==src_off){found=bcd;break;}}}
   for(uint32_t i=0;i<count&&!found;++i){uint64_t bcd=image_base+(uint32_t)se_load(q,bca+4*i,4);uint64_t td=image_base+(uint32_t)se_load(q,bcd,4);uint32_t ba=(uint32_t)se_load(q,bcd+20,4);if(q->error)return c->error=SE_TARGET;
    int eq;if(se_rtti_name_eq64(q,td,dst_t,&eq))return c->error=SE_TARGET;if(eq&&!(ba&3))found=bcd;}
  }
  if(found){int64_t o;if(se_rtti_pmd64(q,complete,found,&o))return c->error=SE_TARGET;result=complete+(uint64_t)o;}
  else if(is_ref)return c->error=SE_TARGET; /* std::bad_cast throw not modelled */
 }
 c->r[0]=result;c->rip=ret;c->r[4]+=8;return SE_OK;
}
static inline int se_rtdynamiccast_image64(SeCpu*c){return se_rtdynamiccast_import64(c,UINT64_C(0x140000000));}
#endif
