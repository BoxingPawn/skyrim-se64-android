/* Windows-x64 argument positions for translated guest calls. */
#ifndef SE64_ABI_H
#define SE64_ABI_H
#include "runtime.h"
static inline uint64_t se_winarg(SeCpu *c,unsigned position){
    static const unsigned regs[4]={1,2,8,9};
    if(position<4)return c->r[regs[position]];
    return se_load(c,c->r[4]+40+(uint64_t)(position-4)*8,8);
}
static inline uint64_t se_winfloatbits(SeCpu *c,unsigned position,unsigned bytes){
    if(bytes!=4&&bytes!=8){c->error=SE_TARGET;return 0;}
    if(position<4)return se_lane(c->xmm[position],0,bytes);
    return se_load(c,c->r[4]+40+(uint64_t)(position-4)*8,bytes);
}
static inline void se_winreturn(SeCpu *c,uint64_t value){c->r[0]=value;}
static inline void se_winfloatreturn(SeCpu *c,uint64_t bits,unsigned bytes){
    if(bytes!=4&&bytes!=8){c->error=SE_TARGET;return;}
    se_setlane(c->xmm[0],0,bytes,bits);
}
#endif
