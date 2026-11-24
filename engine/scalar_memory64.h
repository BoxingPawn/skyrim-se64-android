/* Optional scalar-memory code generation for checked lifted bodies.
 * Lookup, permissions, diagnostics and observer ordering use the unchanged
 * runtime. Constant-width atomic accesses retain guest ordering and the
 * original byte-atomic path for guest or native misalignment.
 * No identity mapping, cached descriptor, guest ABI or instruction change. */
#ifndef SE64_SCALAR_MEMORY64_H
#define SE64_SCALAR_MEMORY64_H
#include "runtime.h"

/* A hint hit can avoid the out-of-line lookup/observer helper chain in
 * -fno-inline-functions builds. The hint is still only an index: descriptors,
 * permissions and observer state are re-read on EVERY access. Gated tables,
 * misses, index lookup and faults retain the original runtime path. */
#ifdef SE64_SCALAR_LOOKUP_INLINE
static inline __attribute__((always_inline)) uint8_t *
se_scalar_ptr64(SeCpu *c,uint64_t address,size_t n,int write){
    if(!c->region_gate){
        size_t count=c->region_count_shared?*c->region_count_shared:c->region_count;
        size_t h=se_region_hint;
        if(h<count){
            SeRegion *r=&c->regions[h];
            if(address>=r->base&&n<=r->size&&address-r->base<=r->size-n&&(!write||r->writable)){
                uint8_t *p=r->data+(address-r->base);
                SeShadowPlatform64 *s=(SeShadowPlatform64*)c->platform_context;
                if(!s||s->magic!=SE_SHADOW_CONTEXT_MAGIC64){
                    s=se_shadow_active64;
                    if(s&&s->owner!=c)s=NULL;
                }
                if(s&&s->observer)s->observer(c,address,n,write,p);
                return p;
            }
        }
    }
    return se_ptr(c,address,n,write);
}
#else
#define se_scalar_ptr64 se_ptr
#endif

static inline __attribute__((always_inline)) uint64_t
se_scalar_load64(SeCpu *c,uint64_t address,unsigned n){
    if(n!=1&&n!=2&&n!=4&&n!=8)return se_load(c,address,n);
    const uint8_t *p=se_scalar_ptr64(c,address,n,0);
    if(!p)return 0;
#if defined(__x86_64__)
#define SE_SCALAR_LOAD_ORDER64 __ATOMIC_RELAXED
#elif defined(__aarch64__) && defined(SE64_TSO_RCPC64)
#define SE_SCALAR_LOAD_ORDER64 __ATOMIC_ACQUIRE
#else
#define SE_SCALAR_LOAD_ORDER64 __ATOMIC_SEQ_CST
#endif
    if(n==1)return __atomic_load_n(p,SE_SCALAR_LOAD_ORDER64);
    if(!(address&(n-1))&&!((uintptr_t)p&(n-1))){
        if(n==2)return __atomic_load_n((const uint16_t*)(const void*)p,SE_SCALAR_LOAD_ORDER64);
        if(n==4)return __atomic_load_n((const uint32_t*)(const void*)p,SE_SCALAR_LOAD_ORDER64);
        return __atomic_load_n((const uint64_t*)(const void*)p,SE_SCALAR_LOAD_ORDER64);
    }
    uint64_t value=0;
    for(unsigned i=0;i<n;++i)value|=(uint64_t)__atomic_load_n(p+i,SE_SCALAR_LOAD_ORDER64)<<(i*8);
#undef SE_SCALAR_LOAD_ORDER64
    return value;
}

static inline __attribute__((always_inline)) void
se_scalar_store64(SeCpu *c,uint64_t address,uint64_t value,unsigned n){
    if(n!=1&&n!=2&&n!=4&&n!=8){se_store(c,address,value,n);return;}
    uint8_t *p=se_scalar_ptr64(c,address,n,1);
    if(!p)return;
#if defined(__x86_64__)
#define SE_SCALAR_STORE_ORDER64 __ATOMIC_RELAXED
#elif defined(__aarch64__) && defined(SE64_TSO_RCPC64)
#define SE_SCALAR_STORE_ORDER64 __ATOMIC_RELEASE
#else
#define SE_SCALAR_STORE_ORDER64 __ATOMIC_SEQ_CST
#endif
    if(n==1)__atomic_store_n(p,(uint8_t)value,SE_SCALAR_STORE_ORDER64);
    else if(!(address&(n-1))&&!((uintptr_t)p&(n-1))){
        if(n==2)__atomic_store_n((uint16_t*)(void*)p,(uint16_t)value,SE_SCALAR_STORE_ORDER64);
        else if(n==4)__atomic_store_n((uint32_t*)(void*)p,(uint32_t)value,SE_SCALAR_STORE_ORDER64);
        else __atomic_store_n((uint64_t*)(void*)p,value,SE_SCALAR_STORE_ORDER64);
    }else for(unsigned i=0;i<n;++i)__atomic_store_n(p+i,(uint8_t)(value>>(i*8)),SE_SCALAR_STORE_ORDER64);
#undef SE_SCALAR_STORE_ORDER64
}
#endif
