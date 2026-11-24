/* Optional descriptor indices, stored in native function locals and shared by
 * memory instructions using the same address-base register.
 * Only a validated managed-table binding permits an alternate descriptor.
 * Bounds, backing, permission, count, table identity and observers remain live.
 * No native guest pointer/range is cached, and callbacks need no invalidation.
 */
#ifndef SE64_REGION_SITES64_H
#define SE64_REGION_SITES64_H
#include "cached_tls_helpers64.h"
#ifndef SE64_REGION_INDEX
#error "region-sites requires SE64_REGION_INDEX and cached body TLS"
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* Optional diagnostic A/B gate. An absent export enables this explicitly
 * compiled profile; a present zero keeps the original checked lookup. */
extern int se_region_sites_mode64 __attribute__((weak));
#ifdef __cplusplus
}
#endif
/* OPT-IN diagnostic counters (compile-time -DSE64_REGION_STATS64, absent from every shipped
 * build): why a site window missed and whether a fill established one. Per native thread and
 * module, relaxed adds, no ordering, no semantic effect; counting is skipped entirely when the
 * macro is undefined (SE_RS_STAT64 expands to a no-op, so the emitted code is unchanged). */
enum {SE_RS_HIT_EXACT=0,SE_RS_MISS_EPOCH=1,SE_RS_MISS_OTHER=2,SE_RS_FILL_OK=3,SE_RS_FILL_NOWIN=4,
      SE_RS_FILL_GATE=5,SE_RS_FILL_OBSERVER=6,SE_RS_FILL_GEOM=7,SE_RS_FILL_HINT=8,SE_RS_WIN_KEEP=9,
      SE_RS_WIN_KEEP_MISS=10,SE_RS_N=11};
#ifdef SE64_REGION_STATS64
__attribute__((weak,visibility("default"))) __thread uint64_t se_region_stats64[SE_RS_N];
#define SE_RS_STAT64(k) __atomic_add_fetch(&se_region_stats64[(k)],1,__ATOMIC_RELAXED)
#else
#define SE_RS_STAT64(k) ((void)0)
#endif
#ifdef SE64_REGION_EPOCH64
/* Epoch window: a validated (base,size,permission,host pointer) tuple valid only
 * while the global memory-map epoch is unchanged. Establishment requires an
 * ungated, unshared CPU with no observer/trace, taken from the region the exact
 * lookup returned, with the epoch read BEFORE that lookup. Any miss, write to a
 * read-only window, zero length or epoch change runs the exact checked path.
 * Hits skip observers only because arming bumps the epoch. */
#include "region_epoch64.h"
#ifdef SE64_REGION_FAST64
/* Fast front end (derived, never authoritative). The fields every hit reads are
 * first and contiguous (epoch,base,rspan,delta,wspan,regions) so they load as
 * pairs. Spans are 16-byte-rounded and zero unless the window is eligible;
 * delta = host data - guest base (mod 2^64). */
typedef struct { uint64_t epoch, base, rspan, delta, wspan, regions, size; uint8_t *data; int writable, verify; } SeRegionWin64;
#else
typedef struct { uint64_t epoch, base, size, regions; uint8_t *data; int writable, verify; } SeRegionWin64;
#endif
/* Optional diagnostic: nonzero makes windows filled afterwards cross-check every
 * hit against the exact lookup (abort on mismatch). Zero/absent: no checks.
 * SE64_REGION_EPOCH_VERIFY64 forces it at compile time (contracts). */
extern int se_region_epoch_verify64 __attribute__((weak));
#include <stdio.h>
#include <stdlib.h>
#if defined(SE64_REGION_PERSIST64)&&defined(SE64_REGION_FAST_LITE64)
#error "SE64_REGION_FAST_LITE64 drops the per-hit region-table compare; its soundness audit (docs/SE64-LOADPATH.md) covers function-local windows only. Persistent windows outlive the call and may meet another SeCpu table: use the strict --region-fast with --region-persist"
#endif
#ifdef SE64_REGION_PERSIST64
/* ---- CODEGEN11 persistent windows (--region-persist) ----
 * Function-local windows start cold on EVERY call, so short guest functions never reuse a validated
 * window. With this profile each function owns a block of slots in a per-thread table instead
 * (slot base = hash of the function address; collisions only cost misses, every hit is still validated
 * by epoch / bounds / permission / table pointer). One table per native thread, allocated lazily and
 * freed by a pthread-key destructor. se_region_persist_mode64 (weak): present and zero = the table
 * block is cleared at every function entry (old cold-window behaviour, same-binary A/B gate). */
#include <pthread.h>
#define SE_WIN_TABLE_N64 16384
extern int se_region_persist_mode64 __attribute__((weak));
__thread SeRegionWin64 *se_win_tab64 __attribute__((weak));
static pthread_key_t se_win_key64;static pthread_once_t se_win_once64=PTHREAD_ONCE_INIT;
static void se_win_key_free64(void*p){se_win_tab64=NULL;free(p);}
static void se_win_key_init64(void){(void)pthread_key_create(&se_win_key64,se_win_key_free64);}
static __attribute__((noinline)) SeRegionWin64 *se_win_tab_alloc64(void){
    SeRegionWin64*t=se_win_tab64;if(t)return t;
    (void)pthread_once(&se_win_once64,se_win_key_init64);
    t=(SeRegionWin64*)calloc(SE_WIN_TABLE_N64,sizeof *t);
    if(!t){fputs("region_persist: window table allocation failed\n",stderr);abort();}
    (void)pthread_setspecific(se_win_key64,t);se_win_tab64=t;return t;
}
static inline __attribute__((always_inline)) SeRegionWin64 *se_win_slots64(unsigned base,unsigned n){
    SeRegionWin64*t=se_win_tab64;
    if(__builtin_expect(!t,0))t=se_win_tab_alloc64();
    t+=base;
    if(__builtin_expect(&se_region_persist_mode64&&!__atomic_load_n(&se_region_persist_mode64,__ATOMIC_RELAXED),0))
        for(unsigned i=0;i<n;++i)t[i].epoch=0;
    return t;
}
#endif
#ifdef SE64_REGION_FAST64
/* The part of se_region_site_ptr64 that runs after its window test failed on an EPOCH mismatch (such a
 * window can never hit): identical lookup and fill rules, epoch read before the lookup. */
static inline __attribute__((always_inline)) uint8_t *se_region_site_ptr_miss64(
        SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t address,size_t n,int write){
    uint64_t e=se_mem_epoch_load64();
    SE_RS_STAT64(w->epoch!=e?SE_RS_MISS_EPOCH:SE_RS_MISS_OTHER);
    if(&se_region_sites_mode64&&!__atomic_load_n(&se_region_sites_mode64,__ATOMIC_RELAXED))
        return se_cached_tls_se_ptr(t,c,address,n,write);
#ifdef SE64_REGION_WIN_KEEP64
    /* OPT-IN cheap miss path (compile-time -DSE64_REGION_WIN_KEEP64, default off): if the window's
     * EPOCH alone went stale, the descriptor it was filled from is re-read live at the same hint
     * index and compared field by field (base, size, host data, write permission for a store). An
     * exact match proves the mapping this window describes is byte-for-byte unchanged, so the
     * answer is the same pointer the full lookup would return (region tables are non-overlapping;
     * the shipped hit path already serves later accesses from a window without re-searching).
     * Only the epoch is refreshed. Any difference, an observer/trace being armed (arming bumps the
     * epoch, so this path can meet it) or a gate/shared table falls through to the unchanged path. */
    if(n&&!w->verify&&!c->region_gate&&!c->region_count_shared&&address>=w->base&&address-w->base<=w->size-n){
        SeShadowPlatform64*s=se_cached_tls_se_shadow_platform64(t,c);
        size_t i=*t->hint;
        if((!s||(!s->observer&&!s->trace))&&i<c->region_count){
            const SeRegion*r=&c->regions[i];
            if(r->base==w->base&&r->size==w->size&&r->data==w->data&&(!write||r->writable)){
                w->epoch=e;
                SE_RS_STAT64(SE_RS_WIN_KEEP);
                return w->data+(address-w->base);
            }
        }
    }
#endif
    uint8_t*p=se_cached_tls_se_ptr(t,c,address,n,write);
    if(p&&n&&!c->region_gate&&!c->region_count_shared){
        SeShadowPlatform64*s=se_cached_tls_se_shadow_platform64(t,c);
        size_t i=*t->hint;
        if((!s||(!s->observer&&!s->trace))&&i<c->region_count){
            const SeRegion*r=&c->regions[i];
            if(address>=r->base&&n<=r->size&&address-r->base<=r->size-n&&p==r->data+(address-r->base)){
                w->epoch=e;w->base=r->base;w->size=r->size;w->data=r->data;w->writable=r->writable;
                w->regions=(uintptr_t)c->regions;
#ifdef SE64_REGION_EPOCH_VERIFY64
                w->verify=1;
#else
                w->verify=&se_region_epoch_verify64&&__atomic_load_n(&se_region_epoch_verify64,__ATOMIC_RELAXED);
#endif
                w->rspan=w->wspan=0;
                if(!w->verify&&!(r->base&7)&&!((uintptr_t)r->data&7)&&r->size>=16){
                    uint64_t span=r->size&~UINT64_C(15);
                    w->rspan=span;w->wspan=r->writable?span:0;
                    w->delta=(uint64_t)(uintptr_t)r->data-r->base;
                }
                SE_RS_STAT64(SE_RS_FILL_OK);
            }else SE_RS_STAT64(SE_RS_FILL_HINT);
        }else SE_RS_STAT64(s&&(s->observer||s->trace)?SE_RS_FILL_OBSERVER:
                          (c->region_gate||c->region_count_shared)?SE_RS_FILL_GATE:SE_RS_FILL_HINT);
    }else if(p)SE_RS_STAT64(SE_RS_FILL_NOWIN);
    return p;
}
#endif
static inline __attribute__((always_inline)) uint8_t *se_region_site_ptr64(
        SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t address,size_t n,int write){
    uint64_t e=se_mem_epoch_load64();
    if(__builtin_expect(w->epoch==e&&n&&n<=w->size&&address-w->base<=w->size-n&&(!write||w->writable)&&
                        (uintptr_t)c->regions==w->regions,1)){
        uint8_t*p=w->data+(address-w->base);
        SE_RS_STAT64(SE_RS_HIT_EXACT);
        if(__builtin_expect(w->verify,0)){   /* diagnostic oracle: exact lookup must agree */
            uint8_t*q=se_cached_tls_se_ptr(t,c,address,n,write);
            if(q!=p){fprintf(stderr,"region_epoch VERIFY MISMATCH addr=%llx n=%zu w=%d window=%p exact=%p epoch=%llu\n",
                (unsigned long long)address,n,write,(void*)p,(void*)q,(unsigned long long)e);abort();}
        }
        return p;
    }
#ifdef SE64_REGION_FAST64
    return se_region_site_ptr_miss64(t,w,c,address,n,write);   /* the single shared fill path */
}
#else
    if(&se_region_sites_mode64&&!__atomic_load_n(&se_region_sites_mode64,__ATOMIC_RELAXED))
        return se_cached_tls_se_ptr(t,c,address,n,write);
    uint8_t*p=se_cached_tls_se_ptr(t,c,address,n,write);
    if(p&&n&&!c->region_gate&&!c->region_count_shared){
        SeShadowPlatform64*s=se_cached_tls_se_shadow_platform64(t,c);
        size_t i=*t->hint;
        if((!s||(!s->observer&&!s->trace))&&i<c->region_count){
            const SeRegion*r=&c->regions[i];
            if(address>=r->base&&n<=r->size&&address-r->base<=r->size-n&&p==r->data+(address-r->base)){
                w->epoch=e;w->base=r->base;w->size=r->size;w->data=r->data;w->writable=r->writable;
                w->regions=(uintptr_t)c->regions;
#ifdef SE64_REGION_EPOCH_VERIFY64
                w->verify=1;
#else
                w->verify=&se_region_epoch_verify64&&__atomic_load_n(&se_region_epoch_verify64,__ATOMIC_RELAXED);
#endif
            }
        }
    }
    return p;
}
#endif
/* ---- CODEGEN11 loop hoisting (--region-hoist): per-iteration group arming ----
 * A group is a validated host range [ptr, ptr+len) covering every hoisted site of one
 * register-term cluster for the CURRENT loop iteration. The loop header re-arms it every
 * iteration (se_lh_arm64 returns the host pointer or NULL) and every loop exit edge sets the
 * function-local pointer back to NULL. Sites take the pointer BY VALUE (kept in a register) and
 * use ptr+constant offset while it is non-NULL; otherwise the unchanged epoch-window / exact
 * path runs (never an early or different fault). */
/* Optional A/B gate (same-binary): present and zero = no group arming (codegen9 windows only);
 * absent or nonzero = hoisting active. */
extern int se_region_hoist_mode64 __attribute__((weak));
#ifdef SE64_REGION_HOIST_STATS64
static uint64_t se_lh_stat_arms64,se_lh_stat_hits64,se_lh_stat_fail64;   /* contract-only counters */
#define SE_LH_STAT64(x) (++(x))
#else
#define SE_LH_STAT64(x) ((void)0)
#endif
static __attribute__((noinline)) uint8_t *se_lh_arm_slow64(SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,
        uint64_t lo,uint64_t len,int write,uint64_t e){
    SE_LH_STAT64(se_lh_stat_fail64);
    w->epoch=0;
    if(!len||lo+len<lo||c->error)return NULL;
    if(&se_region_sites_mode64&&!__atomic_load_n(&se_region_sites_mode64,__ATOMIC_RELAXED))return NULL;
    if(c->region_gate||c->region_count_shared)return NULL;
    SeShadowPlatform64*s=se_cached_tls_se_shadow_platform64(t,c);
    if(s&&(s->observer||s->trace))return NULL;
    uint8_t*p=se_cached_tls_se_ptr(t,c,lo,(size_t)len,write);
    if(!p){c->error=0;return NULL;}   /* non-faulting probe: the exact path faults at the real instruction */
    size_t i=*t->hint;
    if(i<c->region_count){
        const SeRegion*r=&c->regions[i];
        if(lo>=r->base&&len<=r->size&&lo-r->base<=r->size-len&&p==r->data+(lo-r->base)){
            w->base=r->base;w->size=r->size;w->data=r->data;w->writable=r->writable;
            w->regions=(uintptr_t)c->regions;w->verify=0;
#ifdef SE64_REGION_FAST64
            w->rspan=w->wspan=0;   /* derived fast-front-end spans of the previous fill no longer describe this window */
#endif
            w->epoch=e;SE_LH_STAT64(se_lh_stat_arms64);
            return p;
        }
    }
    return NULL;
}
static inline __attribute__((always_inline)) uint8_t *se_lh_arm64(SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,
        uint64_t lo,uint64_t len,int write){
    if(__builtin_expect(&se_region_hoist_mode64&&!__atomic_load_n(&se_region_hoist_mode64,__ATOMIC_RELAXED),0))return NULL;
    uint64_t e=se_mem_epoch_load64();
    if(__builtin_expect(w->epoch==e&&len<=w->size&&lo-w->base<=w->size-len&&(!write||w->writable)&&
                        (uintptr_t)c->regions==w->regions&&lo+len>=lo,1)){
        SE_LH_STAT64(se_lh_stat_arms64);
        return w->data+(lo-w->base);
    }
    return se_lh_arm_slow64(t,w,c,lo,len,write,e);
}
static inline __attribute__((always_inline)) uint8_t *se_lh_site_ptr64(
        SeBodyTls64*t,SeRegionWin64*w,uint8_t*group,size_t off,SeCpu*c,uint64_t address,size_t n,int write){
    if(__builtin_expect(group!=NULL,1)){
        uint8_t*p=group+off;SE_LH_STAT64(se_lh_stat_hits64);
#if defined(SE64_REGION_EPOCH_VERIFY64)||defined(SE64_REGION_HOIST_VERIFY64)
        {   /* contract oracle: the armed pointer must equal the exact lookup */
            uint8_t*q=se_cached_tls_se_ptr(t,c,address,n,write);
            if(q!=p){fprintf(stderr,"region_hoist VERIFY MISMATCH addr=%llx off=%zu n=%zu w=%d armed=%p exact=%p\n",
                (unsigned long long)address,off,n,write,(void*)p,(void*)q);abort();}
        }
#endif
        return p;
    }
    return se_region_site_ptr64(t,w,c,address,n,write);
}
#else
static inline __attribute__((always_inline)) uint8_t *se_region_site_ptr64(
        SeBodyTls64*t,size_t*site,SeCpu*c,uint64_t address,size_t n,int write){
    if(&se_region_sites_mode64&&!__atomic_load_n(&se_region_sites_mode64,__ATOMIC_RELAXED))
        return se_cached_tls_se_ptr(t,c,address,n,write);
    SeRegionIndex64*m=*t->index;
    if(n&&m&&m->owner==c&&m->regions==c->regions&&!c->region_gate&&!c->region_count_shared){
        SeShadowPlatform64*s=se_cached_tls_se_shadow_platform64(t,c);
        if(!s||(!s->observer&&!s->trace)){
            size_t i=*site;
            if(i<c->region_count){
                SeRegion*r=&c->regions[i];
                if(address>=r->base&&n<=r->size&&address-r->base<=r->size-n&&(!write||r->writable)){
                    *t->hint=i;
                    return r->data+(address-r->base);
                }
            }
            uint8_t*p=se_cached_tls_se_ptr(t,c,address,n,write);
            if(p)*site=*t->hint;
            return p;
        }
    }
    return se_cached_tls_se_ptr(t,c,address,n,write);
}
#endif
#endif
