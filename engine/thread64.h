/* Minimal mapped AMD64 NT_TIB/TEB for original GS accesses.
 * No host pointer is stored in guest memory. TLS slot/callback lifecycle remains
 * the loader's responsibility; this only wires a supplied per-thread vector.
 */
#ifndef SE64_THREAD64_H
#define SE64_THREAD64_H
#include "runtime.h"
static inline int se_thread64(SeCpu *c,uint64_t teb,uint64_t stack_base,
                              uint64_t stack_limit,uint64_t tls_vector){
    if(!se_ptr(c,teb,0x60,1))return c->error;
    se_store(c,teb,UINT64_MAX,8); /* exception-list sentinel */
    se_store(c,teb+8,stack_base,8);se_store(c,teb+16,stack_limit,8);
    se_store(c,teb+0x30,teb,8);se_store(c,teb+0x58,tls_vector,8);
    c->gs_base=teb;return c->error;
}
/* Attach one already indexed PE module to caller-owned per-thread storage.
 * Loader assigns AddressOfIndex once before threads start. This copies the
 * relocated raw TLS template + zero fill and wires its 64-bit vector slot;
 * it does not execute PE TLS callbacks or allocate/move a live TLS vector. */
static inline int se_tls_attach(SeCpu *c,uint32_t index,uint64_t vector,size_t slots,
                                uint64_t data,uint64_t source,size_t raw,size_t zero){
    if(index>=slots||slots>SIZE_MAX/8||raw>SIZE_MAX-zero)return c->error=SE_MEMORY;
    uint8_t *out=se_ptr(c,data,raw+zero,1),*in=raw?se_ptr(c,source,raw,0):NULL;
    if(!out||(raw&&!in)||!se_ptr(c,vector,slots*8,1)||
       c->gs_base>UINT64_MAX-0x58||!se_ptr(c,c->gs_base+0x58,8,1))return c->error=c->error?c->error:SE_MEMORY;
    if(raw)memmove(out,in,raw);if(zero)memset(out+raw,0,zero);
    se_store(c,vector+(uint64_t)index*8,data,8);se_store(c,c->gs_base+0x58,vector,8);
    return c->error;
}
typedef struct{
    uint64_t teb,stack_base,stack_limit,tls_vector,tls_data,tls_source;
    uint64_t process_id;size_t tls_raw,tls_zero,tls_slots;uint32_t tls_index;
}SeThreadLayout;
/* Initialize independent guest register/stack/TEB/TLS state. Caller supplies
 * an immutable region table and private mapped storage; no storage allocation
 * or loader TLS callbacks are hidden here. The prototype supplies providers
 * only, never parent register values or the parent's mutated TLS data. */
static inline int se_thread_cpu(SeCpu*c,const SeCpu*providers,SeRegion*regions,size_t count,
                                const SeThreadLayout*l,uint32_t id,uint64_t start,
                                uint64_t parameter,uint64_t return_pc){
    if(c==providers)return SE_TARGET;
    memset(c,0,sizeof(*c));c->regions=regions;c->region_count=count;c->region_gate=providers->region_gate;c->region_count_shared=providers->region_count_shared;
    c->dispatch=providers->dispatch;c->platform_context=providers->platform_context;
    c->cpuid=providers->cpuid;c->xgetbv=providers->xgetbv;
    c->step_limit=providers->step_limit;c->call_limit=providers->call_limit;
    c->flags=2;c->mxcsr=0x1f80;c->r[1]=parameter;c->rip=start;
    if(!id||!start||!return_pc||(l->stack_base&15)||l->stack_base<l->stack_limit||l->stack_base-l->stack_limit<40)return c->error=SE_TARGET;
    c->r[4]=l->stack_base-40; /* return slot +32 bytes Win64 home space */
    if(!se_ptr(c,c->r[4],40,1))return c->error;
    for(unsigned i=0;i<40;++i)se_store(c,c->r[4]+i,0,1);
    se_store(c,c->r[4],return_pc,8);
    if(se_thread64(c,l->teb,l->stack_base,l->stack_limit,l->tls_vector))return c->error;
    se_store(c,l->teb+0x40,l->process_id,8);se_store(c,l->teb+0x48,id,8);
    return se_tls_attach(c,l->tls_index,l->tls_vector,l->tls_slots,l->tls_data,
                         l->tls_source,l->tls_raw,l->tls_zero);
}
#endif
