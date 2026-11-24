/* Diagnostic decode of an MSVC x64 _CxxThrowException(void*object,const ThrowInfo*info):
 * ThrowInfo{u32 attributes; i32 pmfnUnwind,pForwardCompat,pCatchableTypeArray} (image RVAs),
 * CatchableTypeArray{i32 n; i32 types[n]}, CatchableType{u32 props; i32 pType; i32 mdisp,pdisp,vdisp;
 * i32 size; i32 copy}, TypeDescriptor{u64 vftable,spare; char name[]}. Reads only; never
 * unwinds or changes guest state. Writes up to max names of at most 127 chars each. */
#ifndef SE64_CXX_THROW_DIAG64_H
#define SE64_CXX_THROW_DIAG64_H
#include "runtime.h"
static inline int se_cxx_throw_types64(SeCpu*c,uint64_t image_base,uint64_t info,char names[][128],unsigned max,unsigned*count){
 *count=0;SeCpu p=*c;p.error=0;if(!info)return -1;
 int32_t cta=(int32_t)se_load(&p,info+12,4);if(p.error||cta<=0)return -1;
 int32_t n=(int32_t)se_load(&p,image_base+(uint32_t)cta,4);if(p.error||n<=0||n>64)return -1;
 for(int32_t i=0;i<n&&*count<max;++i){
  int32_t ct=(int32_t)se_load(&p,image_base+(uint32_t)cta+4+4*(uint32_t)i,4);if(p.error||ct<=0)return -1;
  int32_t td=(int32_t)se_load(&p,image_base+(uint32_t)ct+4,4);if(p.error||td<=0)return -1;
  char*out=names[(*count)++];unsigned k=0;for(;k<127;++k){char ch=(char)se_load(&p,image_base+(uint32_t)td+16+k,1);if(p.error)return -1;out[k]=ch;if(!ch)break;}out[k]=0;
 }
 return 0;
}
#endif
