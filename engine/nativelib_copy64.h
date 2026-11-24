/* Authored exact-boundary accelerator for a recognized five-instruction
 * forward qword-copy loop. The original decoder remains the implementation:
 * its prologue, parsing, wild-copy extent, spill writes and epilogue execute.
 * This helper only coalesces boundaries proved unable to observe/yield/stop.
 * Return 0 without changing guest CPU/memory when that proof is unavailable.
 * Generated proprietary bodies/signatures stay outside the source tree. */
#ifndef SE64_NATIVELIB_COPY64_H
#define SE64_NATIVELIB_COPY64_H
#include "runtime.h"
#include <errno.h>
#if defined(__x86_64__)
#define SE_NATIVE_COPY_ORDER64 __ATOMIC_RELAXED
#else
#define SE_NATIVE_COPY_ORDER64 __ATOMIC_SEQ_CST
#endif

typedef struct {
    unsigned destination, offset, limit, value;
    uint64_t branch_pc;
} SeNativeCopyLoop64;

static inline int se_native_copy_overlap64(uint64_t a,uint64_t an,uint64_t b,uint64_t bn){
    if(!an||!bn)return 0;
    return a<=b ? b-a<an : a-b<bn;
}

/* Use exactly the runtime's aligned-word/unaligned-byte atomics and ordering.
 * memcpy/memmove would change both overlapping LZ4 match propagation and the
 * concurrent x86 access contract, even when logical output happened to match. */
static inline uint64_t se_native_copy_load64(const uint8_t*p,uint64_t guest){
    if(!(guest&7)&&!((uintptr_t)p&7))
        return __atomic_load_n((const uint64_t*)(const void*)p,SE_NATIVE_COPY_ORDER64);
    uint64_t v=0;
    for(unsigned i=0;i<8;++i)v|=(uint64_t)__atomic_load_n(p+i,SE_NATIVE_COPY_ORDER64)<<(8*i);
    return v;
}
static inline void se_native_copy_store64(uint8_t*p,uint64_t guest,uint64_t v){
    if(!(guest&7)&&!((uintptr_t)p&7))
        __atomic_store_n((uint64_t*)(void*)p,v,SE_NATIVE_COPY_ORDER64);
    else for(unsigned i=0;i<8;++i)__atomic_store_n(p+i,(uint8_t)(v>>(8*i)),SE_NATIVE_COPY_ORDER64);
}

static inline int se_native_copy_budget64(SeCpu*c,uint64_t count){
#ifdef SE64_INLINE_SAFEPOINT
    return se_step_block_fast64(c,count);
#else
    if(c->error||c->safepoint||c->steps>c->step_limit||count>c->step_limit-c->steps)return 0;
    SeShadowPlatform64*s=se_shadow_platform64(c);
    return !s||(!s->trace&&!s->observer);
#endif
}

/* Resolve an entire span only when every constituent access would select the
 * same unique live region. Overlapping and split descriptors retain se_ptr's
 * original per-access hint/permission/fault policy. Caller holds region_gate. */
static inline uint8_t*se_native_copy_span64(SeCpu*c,size_t count,uint64_t a,size_t n,int write,size_t*owner){
    uint8_t*result=NULL;
    for(size_t i=0;i<count;++i){
        const SeRegion*r=&c->regions[i];
        if(!se_native_copy_overlap64(a,n,r->base,r->size))continue;
        if(result||!r->data||r->base>UINT64_MAX-r->size||a<r->base||
           n>r->size||a-r->base>r->size-n||(write&&!r->writable))return NULL;
        uintptr_t p=(uintptr_t)r->data;
        if(a-r->base>UINTPTR_MAX-p)return NULL;
        p+=(uintptr_t)(a-r->base);
        if(n>UINTPTR_MAX-p)return NULL;
        result=(uint8_t*)p;*owner=i;
    }
    return result;
}

static inline int se_native_copy_metadata_alias64(SeCpu*c,const uint8_t*p,size_t n,size_t count){
    uint64_t a=(uintptr_t)p;
    if(count>SIZE_MAX/sizeof(SeRegion)||
       se_native_copy_overlap64(a,n,(uintptr_t)c,sizeof(*c))||
       se_native_copy_overlap64(a,n,(uintptr_t)c->regions,count*sizeof(SeRegion)))return 1;
    if(c->region_count_shared&&se_native_copy_overlap64(a,n,(uintptr_t)c->region_count_shared,sizeof(size_t)))return 1;
    if(c->region_gate&&se_native_copy_overlap64(a,n,(uintptr_t)c->region_gate,sizeof(pthread_rwlock_t)))return 1;
    if(c->platform_context&&se_native_copy_overlap64(a,n,(uintptr_t)c->platform_context,sizeof(SeShadowPlatform64)))return 1;
    if(se_shadow_active64&&se_native_copy_overlap64(a,n,(uintptr_t)se_shadow_active64,sizeof(SeShadowPlatform64)))return 1;
    if(se_native_copy_overlap64(a,n,(uintptr_t)&se_shadow_active64,sizeof(se_shadow_active64))||
       se_native_copy_overlap64(a,n,(uintptr_t)&se_region_hint,sizeof(se_region_hint)))return 1;
#ifdef SE64_REGION_INDEX
    if(se_native_copy_overlap64(a,n,(uintptr_t)&se_region_index64,sizeof(se_region_index64))||
       (se_region_index64&&se_native_copy_overlap64(a,n,(uintptr_t)se_region_index64,sizeof(*se_region_index64))))return 1;
#endif
    if(c->execution_context&&
       se_native_copy_overlap64(a,n,(uintptr_t)c->execution_context,sizeof(SeExecutionTurn)))return 1;
    return 0;
}

static inline int se_native_copy_loop64(SeCpu*c,const SeNativeCopyLoop64*d){
    if(d->destination>=16||d->offset>=16||d->limit>=16||d->value>=16||
       d->destination==d->offset||d->destination==d->limit||d->destination==d->value||
       d->offset==d->limit||d->offset==d->value||d->limit==d->value)return 0;
    uint64_t out=c->r[d->destination],end=c->r[d->limit];
    /* Small loops retain the translation: checked span discovery costs more
     * than it saves there. Reject wrapping iteration counts and additions. */
    if(end<=out)return 0;
    uint64_t rounds=(end-out-1)/8+1;
    if(rounds<4||rounds>SIZE_MAX/8||rounds>UINT64_MAX/5)return 0;
    size_t bytes=(size_t)rounds*8;
    uint64_t in=out+c->r[d->offset];
    if(out>UINT64_MAX-bytes||in>UINT64_MAX-bytes||!se_native_copy_budget64(c,rounds*5))return 0;
    int saved_errno=errno;
    if(c->region_gate&&pthread_rwlock_rdlock(c->region_gate)){errno=saved_errno;return 0;}
    size_t count=c->region_count_shared?*c->region_count_shared:c->region_count;
    size_t source_owner=0,destination_owner=0;
    uint8_t*source=se_native_copy_span64(c,count,in,bytes,0,&source_owner);
    uint8_t*destination=se_native_copy_span64(c,count,out,bytes,1,&destination_owner);
    if(!source||!destination||se_native_copy_metadata_alias64(c,source,bytes,count)||
       se_native_copy_metadata_alias64(c,destination,bytes,count)){
        if(c->region_gate)pthread_rwlock_unlock(c->region_gate);
        errno=saved_errno;return 0;
    }
    uint64_t last=0;
    for(size_t i=0;i<bytes;i+=8){
        last=se_native_copy_load64(source+i,in+i);
        se_native_copy_store64(destination+i,out+i,last);
    }
    c->r[d->value]=last;
    c->r[d->destination]=out+bytes;
    (void)se_sub(c,out+bytes,end,64);
    c->steps+=rounds*5;
    c->rip=d->branch_pc;
    se_region_hint=destination_owner;
    if(c->region_gate)pthread_rwlock_unlock(c->region_gate);
    errno=saved_errno;return 1;
}
#undef SE_NATIVE_COPY_ORDER64
#endif
