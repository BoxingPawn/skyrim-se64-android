/* Narrow continuable MSVC thread-name exception at a verified original SEH
 * scope. Execute its ORIGINAL filter and require CONTINUE_EXECUTION (-1).
 * CONTROL|INTEGER context only; no general exception search/unwind/FP context.
 */
#ifndef SE64_THREAD_NAME_EXCEPTION64_H
#define SE64_THREAD_NAME_EXCEPTION64_H
#include "crt.h"
typedef struct{uint64_t callsite,resume,begin,end,filter;}SeThreadNameScope64;
static inline int se_thread_name_exception64(SeCpu*c,const SeThreadNameScope64*s){
 if(!s||c->rip!=s->callsite||s->callsite<s->begin||s->callsite>=s->end||!s->filter)return c->error=SE_TARGET;
 uint32_t code=(uint32_t)se_winarg(c,0),flags=(uint32_t)se_winarg(c,1),count=(uint32_t)se_winarg(c,2);uint64_t args=se_winarg(c,3),rsp=c->r[4];if(c->error)return c->error;
 if(code!=UINT32_C(0x406d1388)||flags||count!=6||se_load(c,rsp,8)!=s->resume)return c->error?c->error:(c->error=SE_TARGET);
 const uint8_t*parameters=se_ptr(c,args,48,0);if(!parameters)return c->error;uint8_t copied[48];memcpy(copied,parameters,48);
 if(rsp<0x810||(rsp&15)!=8)return c->error=SE_ALIGNMENT;
 uint64_t base=(rsp-0x800)&~UINT64_C(15),record=base+16,context=base+0x100;uint8_t*scratch=se_ptr(c,base,(size_t)(rsp-base),1);if(!scratch)return c->error;
 memset(scratch,0,(size_t)(rsp-base));se_store(c,base,record,8);se_store(c,base+8,context,8);
 se_store(c,record,code,4);se_store(c,record+16,s->callsite,8);se_store(c,record+24,count,4);memcpy(se_ptr(c,record+32,48,1),copied,48);
 /* AMD64 CONTEXT offsets. Only CONTROL and INTEGER fields are declared valid.
  * This admitted original filter ignores the exception/context structures. */
 se_store(c,context+48,0x100003,4);se_store(c,context+56,0x33,2);se_store(c,context+66,0x2b,2);se_store(c,context+68,c->flags,4);
 static const unsigned offsets[16]={120,128,136,144,152,160,168,176,184,192,200,208,216,224,232,240};
 for(unsigned i=0;i<16;++i)se_store(c,context+offsets[i],c->r[i],8);se_store(c,context+248,c->rip,8);if(c->error)return c->error;
 uint8_t records[0x5d0];memcpy(records,scratch,sizeof(records));SeCpu saved=*c;c->r[1]=base;c->r[2]=rsp+8;
 int rc=se_crt_callback(c,s->filter);if(rc)return rc;
 if((uint32_t)c->r[0]!=UINT32_MAX||memcmp(records,scratch,sizeof(records)))return c->error=SE_TARGET;
 uint64_t steps=c->steps;*c=saved;c->steps=steps;
 /* RaiseException is void; deterministic profile preserves captured RAX.
  * Pop its genuine call return; no guest branch/return-slot is rewritten. */
 return se_crt_return(c,saved.r[0]);
}
#endif
