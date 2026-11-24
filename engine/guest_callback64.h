/* Runtime-to-guest Win64 callback with interrupted architectural context
 * restored on normal return. Memory side effects and instruction accounting
 * survive. Callback failure/terminal status retains its actual fault context.
 * Both an import RSP%16==8 and a normally returned thread RSP%16==0 are valid.
 * The callback home/return space is owned by this runtime, below the live RSP.
 * No guest caller's live return slot is rewritten. */
#ifndef SE64_GUEST_CALLBACK64_H
#define SE64_GUEST_CALLBACK64_H
#include "crt.h"
static inline int se_guest_callback_preflight64(SeCpu*c){
 uint64_t sp=c->r[4];
 if((sp&7)||sp<64)return c->error=SE_ALIGNMENT;
 uint64_t frame=(sp&~UINT64_C(15))-8;
 if(!c->dispatch)return c->error=SE_TARGET;
 if(c->call_depth>=c->call_limit)return c->error=SE_STEPS;
 if(!se_ptr(c,frame-48,48,1))return c->error;
 return SE_OK;
}
static inline int se_guest_callback64(SeCpu*c,uint64_t target,const uint64_t args[3]){
 if(c->error)return c->error;
 if(!target)return c->error=SE_TARGET;
 if(se_guest_callback_preflight64(c))return c->error;
 uint64_t r[16],rip=c->rip,flags=c->flags,defined=c->defined_flags;
 uint32_t mxcsr=c->mxcsr;uint8_t xmm[sizeof(c->xmm)];
 memcpy(r,c->r,sizeof(r));memcpy(xmm,c->xmm,sizeof(xmm));
 c->r[4]=(r[4]&~UINT64_C(15))-8;
 c->r[1]=args[0];c->r[2]=args[1];c->r[8]=args[2];
 if(se_crt_callback(c,target))return c->error;
 memcpy(c->r,r,sizeof(r));c->rip=rip;c->flags=flags;c->defined_flags=defined;
 c->mxcsr=mxcsr;memcpy(c->xmm,xmm,sizeof(xmm));return SE_OK;
}
#endif
