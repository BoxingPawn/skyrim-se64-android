/* Opt-in identity-memory prototype. This header NEVER changes runtime.h's
 * default preprocessing tokens or SeCpu. Imports must keep using se_ptr.
 * See DIRECTMEM64.md for the valid-access profile and fault limitations. */
#ifndef SE64_DIRECT_MEMORY64_H
#define SE64_DIRECT_MEMORY64_H
#include "runtime.h"
#include <sys/mman.h>
#include <setjmp.h>
#include <signal.h>

#define SE_DIRECT_CEILING64 UINT64_C(0x8000000000)
typedef struct {
    uint64_t base, size;
    void *data;
} SeDirectMapping64;
#ifdef __cplusplus
extern "C" {
#endif
/* Exact page mappings: never replace host mappings; old kernels which ignore
 * NOREPLACE are detected by comparing the returned pointer before publishing. */
int se_direct_map64(SeDirectMapping64 *,uint64_t,uint64_t,int);
int se_direct_protect64(const SeDirectMapping64 *,uint64_t,uint64_t,int);
int se_direct_decommit64(const SeDirectMapping64 *,uint64_t,uint64_t);
int se_direct_unmap64(SeDirectMapping64 *);
int se_direct_regions64(const SeCpu *,int);
/* Signal recovery is an explicitly owned, single-thread test membrane. The
 * callback must contain only guest memory work, no host locks/resources/imports.
 * A fault returns SE_MEMORY with current guest state; no SEH/unwind claim. */
typedef int (*SeDirectCallback64)(SeCpu *,void *);
typedef struct {uint64_t address,rip;int signal_number,signal_code;} SeDirectFault64;
int se_direct_run64(SeCpu *,SeDirectCallback64,void *,SeDirectFault64 *);
#ifdef __cplusplus
}
#endif

#if defined(__x86_64__)
#define SE_DIRECT_LOAD_ORDER64 __ATOMIC_RELAXED
#define SE_DIRECT_STORE_ORDER64 __ATOMIC_RELAXED
#elif defined(__aarch64__) && defined(SE64_TSO_RCPC64)
#define SE_DIRECT_LOAD_ORDER64 __ATOMIC_ACQUIRE
#define SE_DIRECT_STORE_ORDER64 __ATOMIC_RELEASE
#else
#define SE_DIRECT_LOAD_ORDER64 __ATOMIC_SEQ_CST
#define SE_DIRECT_STORE_ORDER64 __ATOMIC_SEQ_CST
#endif

/* Same atomic widths/order and unaligned byte accesses as runtime.h. This is
 * not memcpy/plain C memory: ARM ordering and LOCK behavior must not weaken.
 * Bounds/permissions are hardware-page enforced, NOT byte-region enforced.
 * Raw access to host VAs or subpage slack is outside the opt-in profile.
 * Cross-page stores use the checked path so a bad tail never commits bytes. */
static inline __attribute__((always_inline)) uint64_t
se_direct_load64(SeCpu*c,uint64_t a,unsigned n){
    if(n!=1&&n!=2&&n!=4&&n!=8)return se_load(c,a,n);
    uint8_t*p=(uint8_t*)(uintptr_t)a;uint64_t v=0;
    if(!(a&(n-1))){
        if(n==1)return __atomic_load_n(p,SE_DIRECT_LOAD_ORDER64);
        if(n==2)return __atomic_load_n((const uint16_t*)(const void*)p,SE_DIRECT_LOAD_ORDER64);
        if(n==4)return __atomic_load_n((const uint32_t*)(const void*)p,SE_DIRECT_LOAD_ORDER64);
        return __atomic_load_n((const uint64_t*)(const void*)p,SE_DIRECT_LOAD_ORDER64);
    }
    if((a&4095)>4096-n)return se_load(c,a,n);
    for(unsigned i=0;i<n;++i)v|=(uint64_t)__atomic_load_n(p+i,SE_DIRECT_LOAD_ORDER64)<<(8*i);
    return v;
}
static inline __attribute__((always_inline)) void
se_direct_store64(SeCpu*c,uint64_t a,uint64_t v,unsigned n){
    if(n!=1&&n!=2&&n!=4&&n!=8){se_store(c,a,v,n);return;}
    uint8_t*p=(uint8_t*)(uintptr_t)a;
    if(!(a&(n-1))){
        if(n==1)__atomic_store_n(p,(uint8_t)v,SE_DIRECT_STORE_ORDER64);
        else if(n==2)__atomic_store_n((uint16_t*)(void*)p,(uint16_t)v,SE_DIRECT_STORE_ORDER64);
        else if(n==4)__atomic_store_n((uint32_t*)(void*)p,(uint32_t)v,SE_DIRECT_STORE_ORDER64);
        else __atomic_store_n((uint64_t*)(void*)p,v,SE_DIRECT_STORE_ORDER64);
    }else{
        if((a&4095)>4096-n){se_store(c,a,v,n);return;}
        for(unsigned i=0;i<n;++i)__atomic_store_n(p+i,(uint8_t)(v>>(8*i)),SE_DIRECT_STORE_ORDER64);
    }
}
#endif
