/* Authored workload, compiled identically for baseline and opt-in CPU target.
 * Host-side AArch64 execution uses Unicorn: counts are NOT native timing.
 * Cached helper TLS cells are explicit caller-owned pointers, as in the body
 * entry specialization. No TLS resolver/OS call may run in this fixture. */
#include "cached_tls_helpers64.h"
#include <stddef.h>
__attribute__((visibility("default")))
int buildopt_run64(SeCpu*c,SeBodyTls64*t,unsigned mode,uint64_t count){
 for(uint64_t i=0;i<count;++i){
  if(se_step(c))return c->error;
  if(mode==0){
   c->r[0]=se_add(c,c->r[0],c->r[1],64);
   c->r[1]=se_logic(c,(c->r[1]^c->r[0])*UINT64_C(0x9e3779b97f4a7c15),64);
   c->r[2]=se_shift(c,c->r[2],c->r[1],64,0);
  }else if(mode==1){
   uint64_t a=c->r[3]+((i*8)&127);
   uint64_t v=se_cached_tls_se_load(t,c,a,8);
   if(c->error)return c->error;
   se_cached_tls_se_store(t,c,a,v+c->r[1],8);
   if(c->error)return c->error;
   c->r[0]^=v;
  }else if(mode==2){
   /* Same seq_cst RMW ordering under both compiler targets. */
   uint64_t *p=(uint64_t*)c->regions[0].data;
   c->r[0]=__atomic_fetch_add(p,c->r[1],__ATOMIC_SEQ_CST);
  }else{
   /* Finite binary64 arithmetic; no contraction/reassociation permitted. */
   double a,b;__builtin_memcpy(&a,&c->r[0],8);__builtin_memcpy(&b,&c->r[1],8);
   a=a*b+0.125;__builtin_memcpy(&c->r[0],&a,8);
  }
 }
 return c->error;
}
/* Metadata for the independent Python whole-state model, never used by code. */
const uint64_t buildopt_layout64[]={sizeof(SeCpu),offsetof(SeCpu,r),offsetof(SeCpu,flags),offsetof(SeCpu,defined_flags),offsetof(SeCpu,steps),offsetof(SeCpu,step_limit),offsetof(SeCpu,error),offsetof(SeCpu,regions),offsetof(SeCpu,region_count),sizeof(SeRegion),offsetof(SeRegion,base),offsetof(SeRegion,size),offsetof(SeRegion,data),offsetof(SeRegion,writable),sizeof(SeBodyTls64),offsetof(SeBodyTls64,shadow),offsetof(SeBodyTls64,hint),offsetof(SeBodyTls64,index),offsetof(SeBodyTls64,tail),SE_STEPS,SE_MEMORY};
