/* AMD64 __GSHandlerCheckCommon, decoded from the pinned original main/D3DX
 * CRT implementations. No original bytes. GS data follows HandlerData (or
 * HandlerData+4 for GS+EH). Low bits are EH/UH/alignment; remaining signed
 * bits locate the cookie. The XOR frame uses the INITIAL UNWIND_INFO's
 * FrameOffset, even when handler data came from a chained record.
 * Failure is an explicit target stop; no host abort/guessed fail-fast ABI.
 */
#ifndef SE64_GS_HANDLER64_H
#define SE64_GS_HANDLER64_H
#include "seh64.h"
typedef struct {
    int32_t cookie_offset, aligned_base_offset;
    uint32_t alignment;
    uint8_t flags;
} SeGsData64;
static inline int se_gs_add_signed64(uint64_t a,int32_t off,uint64_t*out){
    if(off<0){uint64_t sub=(uint64_t)(-(int64_t)off);if(a<sub)return SE_TARGET;*out=a-sub;}
    else {if(a>UINT64_MAX-(uint32_t)off)return SE_TARGET;*out=a+(uint32_t)off;}
    return SE_OK;
}
static inline int se_gs_decode64(SeCpu*c,uint64_t data,SeGsData64*out){
    if(c->error)return c->error;
    if(!data||!out||data>UINT64_MAX-11)return c->error=SE_TARGET;
    SeGsData64 d={0};uint32_t raw=(uint32_t)se_load(c,data,4);
    if(c->error)return c->error;
    d.flags=raw&7;d.cookie_offset=(int32_t)(raw&UINT32_C(0xfffffff8));
    if(d.flags&4){
        d.aligned_base_offset=(int32_t)se_load(c,data+4,4);
        d.alignment=(uint32_t)se_load(c,data+8,4);
        if(c->error)return c->error;
        if(!d.alignment||(d.alignment&(d.alignment-1))||d.alignment>UINT32_C(0x40000000))
            return c->error=SE_TARGET;
    }
    *out=d;return SE_OK;
}
static inline int se_gs_check64(SeCpu*c,uint64_t image_base,uint32_t unwind,
        uint64_t frame,uint64_t data,uint64_t cookie_address,uint8_t*phase_flags){
    if(c->error)return c->error;
    if(!cookie_address||!unwind||image_base>UINT64_MAX-unwind||
       image_base+unwind>UINT64_MAX-3)return c->error=SE_TARGET;
    SeGsData64 d;if(se_gs_decode64(c,data,&d))return c->error;
    uint64_t slotbase=frame,slot,xorbase=frame;
    if(d.flags&4){
        if(se_gs_add_signed64(frame,d.aligned_base_offset,&slotbase))return c->error=SE_TARGET;
        slotbase&=~((uint64_t)d.alignment-1);
    }
    if(se_gs_add_signed64(slotbase,d.cookie_offset,&slot))return c->error=SE_TARGET;
    uint8_t fr=(uint8_t)se_load(c,image_base+unwind+3,1);
    if(c->error)return c->error;
    if(fr&15){if(xorbase>UINT64_MAX-(fr&0xf0u))return c->error=SE_TARGET;xorbase+=fr&0xf0u;}
    uint64_t stack_cookie=se_load(c,slot,8),cookie=se_load(c,cookie_address,8);
    if(c->error)return c->error;
    /* Original __security_check_cookie also rejects nonzero high 16 bits. */
    if((stack_cookie^xorbase)!=cookie||(cookie>>48))return c->error=SE_TARGET;
    if(phase_flags)*phase_flags=d.flags&3;
    return SE_OK;
}
#endif
