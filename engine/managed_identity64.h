/* Opt-in managed identity backing. No runtime/SeCpu/seed ABI change.
 * Owner phase initializes once, before creating CPUs. Every failed startup
 * reservation falls back to checked storage without replacing any host VMA.
 * All direct scalar hits revalidate the LIVE descriptor; native backing and
 * byte bounds therefore remain correct across slot/VM/table reuse. */
#ifndef SE64_MANAGED_IDENTITY64_H
#define SE64_MANAGED_IDENTITY64_H
#include "runtime.h"
#include <sys/mman.h>
#if defined(SE64_HWMEM_INLINE64)&&!defined(SE64_HWMEM64)
#define SE64_HWMEM64 1
#endif
#ifdef __cplusplus
extern "C" {
#endif
int se_identity_start64(int requested,uint64_t limit);
int se_identity_finish64(void);
int se_identity_active64(void);
void *se_identity_alloc64(uint64_t base,uint64_t size,int protection);
int se_identity_release64(void *data,uint64_t size);
/* Replace an owned mapping only after its old native thread is joined and
 * the guest execution turn is owned. Stage bytes elsewhere until commit;
 * failed publication can restore exactly the old bytes and ownership. */
int se_identity_replace64(void *data,uint64_t size,const void *bytes);
int se_identity_owns64(const void *data,uint64_t size);
int se_identity_fault_install64(void);
int se_identity_fault_remove64(void);
uint64_t se_identity_native_load64(SeCpu*,uint64_t,unsigned);
void se_identity_native_store64(SeCpu*,uint64_t,uint64_t,unsigned);
/* Hardware-checked profile (hwmem64, opt-in, post-prefix; docs/SE64-HWMEM.md).
 * While armed, aligned 1/2/4/8-byte scalar accesses to eligible 1 MiB slots of the
 * aperture take the raw native leaf WITHOUT descriptor lookup: the MMU enforces mapped/permission
 * and a SIGSEGV/SIGBUS maps the fault to SE_MEMORY exactly as today. A slot is
 * eligible only while every descriptor touching it is identity-backed, host-page
 * aligned and mirrored by native protections; a violating descriptor (subpage /
 * non-identity / partial) keeps ITS slots on the checked path; observer windows
 * (suspend) and the parallel gate disarm everything. */
enum {SE_HW_OK=0,SE_HW_NOT_ACTIVE=1,SE_HW_NONIDENTITY=2,SE_HW_SUBPAGE=3,SE_HW_PARTIAL=4,SE_HW_TABLE=5,SE_HW_PROTECT=6,SE_HW_GATED=7,SE_HW_SUSPENDED=8,SE_HW_PAGE=9};
/* violation_kinds is a bitmask of (1<<SE_HW_*) for descriptors that keep their 1 MiB slot(s) on the checked path. */
typedef struct {uint64_t validations,arms,disarms,faults,unexpected_faults,protect_calls;int armed,reason,suspended;uint64_t bad_base,bad_size,marked_slots,eligible_slots;unsigned violators,violation_kinds;} SeHwStats64;
/* regions/count identify the authoritative table (SeHeap::regions/count); the
 * epoch hook re-reads both on every memory-map mutation. Owner phase only. */
int se_hw_arm64(SeRegion*regions,const size_t*count);
void se_hw_disarm64(void);
void se_hw_suspend64(void);
void se_hw_resume64(void);
void se_hw_stats64(SeHwStats64*);
/* 1: a fault whose address the checked table would have ACCEPTED aborts with a
 * diagnostic (protection drift detector). */
void se_hw_set_verify64(int);
/* Cross-check /proc/self/maps against the table: every accessible aperture page
 * must be covered by a descriptor with matching writability and vice versa.
 * Returns the number of mismatching pages (0 = native protections mirror). */
long se_hw_audit_maps64(uint64_t*first_bad);
/* Cheap lock-free count of MMU-delivered guest faults (diagnostics/contracts). */
uint64_t se_hw_fault_count64(void);
/* Inline-form fault table (SE64_HWMEM_INLINE64): (fault pc, recovery label) pairs of the "se_hw_ex" section of one
 * link unit. Each unit registers once (constructor); dedupe by begin address. */
void se_hw_register_ex64(const void*begin,const void*end) __attribute__((weak,visibility("default")));
#ifdef __cplusplus
}
#endif
/* Slot table: one byte per 1 MiB of the aperture; 1 = every access to an
 * aligned scalar in that slot may take the raw native leaf. nslots == 0 means
 * disarmed (checked path). Weak default definition: a DSO not bound to the
 * driver export keeps the checked path. The table itself lives in the driver. */
#define SE_HW_SLOT_SHIFT64 20
#define SE_HW_SLOTS64 (UINT64_C(0x4000000000)>>SE_HW_SLOT_SHIFT64)
typedef struct {const volatile uint8_t*slots;uint64_t nslots;} SeHwFast64;
#ifdef __cplusplus
extern "C" {
#endif
extern volatile SeHwFast64 se_hw_fast64 __attribute__((weak,visibility("default")));
volatile SeHwFast64 se_hw_fast64 __attribute__((weak,visibility("default")))={0,0};
#ifdef __cplusplus
}
#endif
/* Cache addresses of live cells at native body entry. The binding is to a
 * validated disjoint owner table; all its mutators preserve disjointness.
 * Copied/foreign CPUs, changed table pointers and gated/parallel tables retain
 * canonical hint-first lookup. Never cache a descriptor/pointer/permission. */
#define SE_IDENTITY_INDEX_SLOTS64 1024
/* Legacy standalone operations use a native-thread fault record. Generated
 * scalar leaves instead recover CPU/address from declared native registers. */
typedef struct {SeCpu*volatile cpu;uint64_t address;unsigned width;int write;} SeIdentityFault64;
typedef struct {
 SeCpu*cpu;SeRegion*regions;size_t*indices;uint64_t limit;
 SeIdentityFault64*fault;const int*signals;
} SeIdentityBinding64;
#ifdef __cplusplus
extern "C" {
#endif
extern __thread size_t se_identity_indices64[SE_IDENTITY_INDEX_SLOTS64];
extern __thread SeIdentityBinding64 se_identity_binding64;
int se_identity_bind_cpu64(SeCpu*);
/* Internal fast entry: caller has checked the live descriptor, bound CPU,
 * identity range, scalar width/alignment and live signal/nesting policy. */
uint64_t se_identity_scalar_load1_64(SeCpu*,uint64_t);
void se_identity_scalar_store1_64(SeCpu*,uint64_t,uint64_t);
uint64_t se_identity_scalar_load2_64(SeCpu*,uint64_t);
void se_identity_scalar_store2_64(SeCpu*,uint64_t,uint64_t);
uint64_t se_identity_scalar_load4_64(SeCpu*,uint64_t);
void se_identity_scalar_store4_64(SeCpu*,uint64_t,uint64_t);
uint64_t se_identity_scalar_load8_64(SeCpu*,uint64_t);
void se_identity_scalar_store8_64(SeCpu*,uint64_t,uint64_t);
#ifdef __cplusplus
}
#endif
#if defined(__x86_64__)
#define SE_ID_LOAD_ORDER64 __ATOMIC_RELAXED
#define SE_ID_STORE_ORDER64 __ATOMIC_RELAXED
#elif defined(__aarch64__) && defined(SE64_TSO_RCPC64)
#define SE_ID_LOAD_ORDER64 __ATOMIC_ACQUIRE
#define SE_ID_STORE_ORDER64 __ATOMIC_RELEASE
#else
#define SE_ID_LOAD_ORDER64 __ATOMIC_SEQ_CST
#define SE_ID_STORE_ORDER64 __ATOMIC_SEQ_CST
#endif
typedef struct {SeShadowPlatform64**shadow;size_t*hint;SeIdentityBinding64*binding;} SeManagedAccess64;
static inline __attribute__((always_inline)) SeManagedAccess64 se_managed_access_capture64(void){
 return(SeManagedAccess64){&se_shadow_active64,&se_region_hint,&se_identity_binding64};
}
/* Contract/diagnostic only (SE64_HWMEM_AUDIT64): every raw hit is cross-checked
 * against the exact lookup. The raw access result must equal the checked verdict:
 * checked accepts => identity-backed and no fault; checked rejects => the MMU
 * faulted. Mismatch = abort. */
#ifdef SE64_HWMEM_AUDIT64
#include <stdio.h>
#include <stdlib.h>
static inline void se_hw_audit64(SeCpu*c,uint8_t*q,uint64_t a,unsigned n,int w,int e0){
 int bad=0;
 if(q&&(uintptr_t)q!=a)bad=1;                 /* accepted but not identity-backed */
 else if(q&&c->error!=e0)bad=2;               /* accepted by table, faulted natively */
 else if(!q&&c->error==e0)bad=3;              /* rejected by table, accepted natively */
 if(bad){fprintf(stderr,"hwmem AUDIT MISMATCH(%d) %s %llx/%u\n",bad,w?"store":"load",(unsigned long long)a,n);abort();}
}
#define SE_HW_LOAD64(N,c,a) ({int e0_=(c)->error;uint8_t*q_=se_ptr((c),(a),N,0);(c)->error=e0_;uint64_t v_=se_identity_scalar_load##N##_64((c),(a));se_hw_audit64((c),q_,(a),N,0,e0_);v_;})
#define SE_HW_STORE64(N,c,a,v) do{int e0_=(c)->error;uint8_t*q_=se_ptr((c),(a),N,1);(c)->error=e0_;se_identity_scalar_store##N##_64((c),(a),(v));se_hw_audit64((c),q_,(a),N,1,e0_);}while(0)
#else
#define SE_HW_LOAD64(N,c,a) se_identity_scalar_load##N##_64((c),(a))
#define SE_HW_STORE64(N,c,a,v) se_identity_scalar_store##N##_64((c),(a),(v))
#endif
static inline __attribute__((always_inline)) int se_managed_bound64(const SeManagedAccess64*t,const SeCpu*c){
 return !c->region_gate&&!c->region_count_shared&&t->binding->cpu==c&&t->binding->regions==c->regions;
}
static inline __attribute__((always_inline)) uint8_t *
se_identity_ptr_ctx64(const SeManagedAccess64*t,SeCpu*c,uint64_t a,unsigned n,int write){
 if(!c->region_gate&&!c->region_count_shared){
  SeShadowPlatform64*s=(SeShadowPlatform64*)c->platform_context;
  if(!s||s->magic!=SE_SHADOW_CONTEXT_MAGIC64){s=*t->shadow;if(s&&s->owner!=c)s=NULL;}
  if(!s||(!s->observer&&!s->trace)){
   size_t h=*t->hint;
   if(h<c->region_count){SeRegion*r=&c->regions[h];
    if(a>=r->base&&n<=r->size&&a-r->base<=r->size-n&&(!write||r->writable))return r->data+(a-r->base);
   }
   if(se_managed_bound64(t,c)){
    unsigned k=(unsigned)(((a>>12)*UINT64_C(0x9e3779b97f4a7c15))>>54);
    size_t i=t->binding->indices[k];
    if(i<c->region_count){SeRegion*r=&c->regions[i];
     if(a>=r->base&&n<=r->size&&a-r->base<=r->size-n&&(!write||r->writable)){*t->hint=i;return r->data+(a-r->base);}
    }
    uint8_t*p=se_ptr(c,a,n,write);if(p)t->binding->indices[k]=*t->hint;return p;
   }
  }
 }
 return se_ptr(c,a,n,write);
}
static inline __attribute__((always_inline,unused)) uint64_t
se_managed_impl_load64(const SeManagedAccess64*t,SeCpu*c,uint64_t a,unsigned n){
 if(n!=1&&n!=2&&n!=4&&n!=8)return se_load(c,a,n);
 uint8_t*p=se_identity_ptr_ctx64(t,c,a,n,0);if(!p)return 0;
 if((uintptr_t)p==a&&a>=65536&&a<t->binding->limit&&!(a&(n-1))&&se_managed_bound64(t,c)){
  SeIdentityFault64*f=t->binding->fault;
  if(!*t->binding->signals||f->cpu){c->error=SE_TARGET;return 0;}
  if(n==1)return se_identity_scalar_load1_64(c,a);
if(n==2)return se_identity_scalar_load2_64(c,a);
if(n==4)return se_identity_scalar_load4_64(c,a);
  return se_identity_scalar_load8_64(c,a);
 }
 uint64_t v=0;
 if(!(a&(n-1))&&!((uintptr_t)p&(n-1))){
  if(n==1)return __atomic_load_n(p,SE_ID_LOAD_ORDER64);
  if(n==2)return __atomic_load_n((const uint16_t*)(const void*)p,SE_ID_LOAD_ORDER64);
  if(n==4)return __atomic_load_n((const uint32_t*)(const void*)p,SE_ID_LOAD_ORDER64);
  return __atomic_load_n((const uint64_t*)(const void*)p,SE_ID_LOAD_ORDER64);
 }
 for(unsigned i=0;i<n;++i)v|=(uint64_t)__atomic_load_n(p+i,SE_ID_LOAD_ORDER64)<<(8*i);
 return v;
}
static inline __attribute__((always_inline,unused)) void
se_managed_impl_store64(const SeManagedAccess64*t,SeCpu*c,uint64_t a,uint64_t v,unsigned n){
 if(n!=1&&n!=2&&n!=4&&n!=8){se_store(c,a,v,n);return;}
 uint8_t*p=se_identity_ptr_ctx64(t,c,a,n,1);if(!p)return;
 if((uintptr_t)p==a&&a>=65536&&a<t->binding->limit&&!(a&(n-1))&&se_managed_bound64(t,c)){
  SeIdentityFault64*f=t->binding->fault;
  if(!*t->binding->signals||f->cpu){c->error=SE_TARGET;return;}
  if(n==1)se_identity_scalar_store1_64(c,a,v);
else if(n==2)se_identity_scalar_store2_64(c,a,v);
else if(n==4)se_identity_scalar_store4_64(c,a,v);
  else se_identity_scalar_store8_64(c,a,v);return;
 }
 if(!(a&(n-1))&&!((uintptr_t)p&(n-1))){
  if(n==1)__atomic_store_n(p,(uint8_t)v,SE_ID_STORE_ORDER64);
  else if(n==2)__atomic_store_n((uint16_t*)(void*)p,(uint16_t)v,SE_ID_STORE_ORDER64);
  else if(n==4)__atomic_store_n((uint32_t*)(void*)p,(uint32_t)v,SE_ID_STORE_ORDER64);
  else __atomic_store_n((uint64_t*)(void*)p,v,SE_ID_STORE_ORDER64);
 }else for(unsigned i=0;i<n;++i)__atomic_store_n(p+i,(uint8_t)(v>>(8*i)),SE_ID_STORE_ORDER64);
}
/* Constant-width compact specializations, sharing all declared checks. */
/* Constant-width compact specializations. The checked/managed bodies are the
 * outlined *_slow_ functions; under SE64_HWMEM64 the exported wrapper is a
 * frameless fast path (slot table + alignment + CPU binding) that tail-calls
 * the exact scalar leaf, or tail-calls the slow function. */
#define SE_HW_COND64(a,n,c,t) (((a)>>SE_HW_SLOT_SHIFT64)<se_hw_fast64.nslots&&se_hw_fast64.slots[(a)>>SE_HW_SLOT_SHIFT64]&&!((a)&((n)-1))&&(t)->binding->cpu==(c))
#define SE_MANAGED_SPEC64(N) \
 static __attribute__((noinline,unused)) uint64_t se_managed_ctx_load##N##_slow_64(const SeManagedAccess64*t,SeCpu*c,uint64_t a){return se_managed_impl_load64(t,c,a,N);} \
 static __attribute__((noinline,unused)) void se_managed_ctx_store##N##_slow_64(const SeManagedAccess64*t,SeCpu*c,uint64_t a,uint64_t v){se_managed_impl_store64(t,c,a,v,N);}
SE_MANAGED_SPEC64(1) SE_MANAGED_SPEC64(2) SE_MANAGED_SPEC64(4) SE_MANAGED_SPEC64(8)
#undef SE_MANAGED_SPEC64
#ifdef SE64_HWMEM64
#define SE_HW_SPEC64(N) \
 static __attribute__((noinline,unused)) uint64_t se_managed_ctx_load##N##_64(const SeManagedAccess64*t,SeCpu*c,uint64_t a){ \
  if(__builtin_expect(SE_HW_COND64(a,N,c,t),1))return SE_HW_LOAD64(N,c,a); \
  return se_managed_ctx_load##N##_slow_64(t,c,a);} \
 static __attribute__((noinline,unused)) void se_managed_ctx_store##N##_64(const SeManagedAccess64*t,SeCpu*c,uint64_t a,uint64_t v){ \
  if(__builtin_expect(SE_HW_COND64(a,N,c,t),1)){SE_HW_STORE64(N,c,a,v);return;} \
  se_managed_ctx_store##N##_slow_64(t,c,a,v);}
#else
#define SE_HW_SPEC64(N) \
 static __attribute__((noinline,unused)) uint64_t se_managed_ctx_load##N##_64(const SeManagedAccess64*t,SeCpu*c,uint64_t a){return se_managed_ctx_load##N##_slow_64(t,c,a);} \
 static __attribute__((noinline,unused)) void se_managed_ctx_store##N##_64(const SeManagedAccess64*t,SeCpu*c,uint64_t a,uint64_t v){se_managed_ctx_store##N##_slow_64(t,c,a,v);}
#endif
SE_HW_SPEC64(1) SE_HW_SPEC64(2) SE_HW_SPEC64(4) SE_HW_SPEC64(8)
#undef SE_HW_SPEC64
static __attribute__((noinline,unused)) uint64_t se_managed_generic_load64(const SeManagedAccess64*t,SeCpu*c,uint64_t a,unsigned n){return se_managed_impl_load64(t,c,a,n);}
static __attribute__((noinline,unused)) void se_managed_generic_store64(const SeManagedAccess64*t,SeCpu*c,uint64_t a,uint64_t v,unsigned n){se_managed_impl_store64(t,c,a,v,n);}
/* Every argument is evaluated exactly once in the selected arm. A dynamic or
 * nonstandard width retains the generic checked behavior. No helper at a
 * guest access site is inlined; width specialization keeps the bundle compact. */
#define se_managed_ctx_load64(t,c,a,n) \
 (__builtin_constant_p(n)&&(n)==1?se_managed_ctx_load1_64(t,c,a): \
  __builtin_constant_p(n)&&(n)==2?se_managed_ctx_load2_64(t,c,a): \
  __builtin_constant_p(n)&&(n)==4?se_managed_ctx_load4_64(t,c,a): \
  __builtin_constant_p(n)&&(n)==8?se_managed_ctx_load8_64(t,c,a): \
  se_managed_generic_load64(t,c,a,n))
#define se_managed_ctx_store64(t,c,a,v,n) \
 (__builtin_constant_p(n)&&(n)==1?se_managed_ctx_store1_64(t,c,a,v): \
  __builtin_constant_p(n)&&(n)==2?se_managed_ctx_store2_64(t,c,a,v): \
  __builtin_constant_p(n)&&(n)==4?se_managed_ctx_store4_64(t,c,a,v): \
  __builtin_constant_p(n)&&(n)==8?se_managed_ctx_store8_64(t,c,a,v): \
  se_managed_generic_store64(t,c,a,v,n))
#ifdef SE64_HWMEM_INLINE64
/* Inline raw form: the access is an `asm goto` at the use site with a fault-table entry; no call, no leaf. A fault
 * at that exact instruction is redirected by the handler to the C label below (state = state at the asm statement,
 * the compiler's own asm-goto edge), where the access fails exactly as the checked path does: error = SE_MEMORY,
 * result 0. Everything the cond rejects takes the unchanged slow call. */
#if defined(__x86_64__)
#define SE_HWI_LD1 "1: movzbl (%1),%k0"
#define SE_HWI_LD2 "1: movzwl (%1),%k0"
#define SE_HWI_LD4 "1: movl (%1),%k0"
#define SE_HWI_LD8 "1: movq (%1),%q0"
#define SE_HWI_ST1 "1: movb %b0,(%1)"
#define SE_HWI_ST2 "1: movw %w0,(%1)"
#define SE_HWI_ST4 "1: movl %k0,(%1)"
#define SE_HWI_ST8 "1: movq %q0,(%1)"
#define SE_HWI_STC "q"
#elif defined(__aarch64__)
#if defined(SE64_TSO_RCPC64)
#define SE_HWI_LD1 "1: ldaprb %w0,[%1]"
#define SE_HWI_LD2 "1: ldaprh %w0,[%1]"
#define SE_HWI_LD4 "1: ldapr %w0,[%1]"
#define SE_HWI_LD8 "1: ldapr %x0,[%1]"
#else
#define SE_HWI_LD1 "1: ldarb %w0,[%1]"
#define SE_HWI_LD2 "1: ldarh %w0,[%1]"
#define SE_HWI_LD4 "1: ldar %w0,[%1]"
#define SE_HWI_LD8 "1: ldar %x0,[%1]"
#endif
#define SE_HWI_ST1 "1: stlrb %w0,[%1]"
#define SE_HWI_ST2 "1: stlrh %w0,[%1]"
#define SE_HWI_ST4 "1: stlr %w0,[%1]"
#define SE_HWI_ST8 "1: stlr %x0,[%1]"
#define SE_HWI_STC "r"
#else
#error "hwmem inline form supports x86_64 and aarch64 only"
#endif
#define SE_HWI_EX "\n.pushsection se_hw_ex,\"a\"\n.balign 4\n.long 1b - ., %l2 - .\n.popsection"
#define SE_HWI_LOAD64(N,t,c,a) ({ __label__ f_,d_; uint64_t a_=(a),v_; \
  if(__builtin_expect(SE_HW_COND64(a_,N,c,t),1)){ \
   asm goto(SE_HWI_LD##N SE_HWI_EX : "=r"(v_) : "r"(a_) : "memory" : f_); goto d_; \
   f_: (c)->error=SE_MEMORY; v_=0; goto d_; } \
  v_=se_managed_ctx_load##N##_slow_64((t),(c),a_); d_: v_; })
#define SE_HWI_STORE64(N,t,c,a,v) do{ __label__ f_,d_; uint64_t a_=(a),v_=(v); \
  if(__builtin_expect(SE_HW_COND64(a_,N,c,t),1)){ \
   asm goto(SE_HWI_ST##N SE_HWI_EX :: SE_HWI_STC(v_),"r"(a_) : "memory" : f_); goto d_; \
   f_: (c)->error=SE_MEMORY; goto d_; } \
  se_managed_ctx_store##N##_slow_64((t),(c),a_,v_); d_:; }while(0)
extern const char __start_se_hw_ex[] __attribute__((weak,visibility("hidden")));
extern const char __stop_se_hw_ex[] __attribute__((weak,visibility("hidden")));
static __attribute__((constructor,used)) void se_hw_ex_ctor64(void){
 if(__start_se_hw_ex&&__stop_se_hw_ex&&se_hw_register_ex64)se_hw_register_ex64(__start_se_hw_ex,__stop_se_hw_ex);
}
#undef se_managed_ctx_load64
#undef se_managed_ctx_store64
#define se_managed_ctx_load64(t,c,a,n) \
 (__builtin_constant_p(n)&&(n)==1?SE_HWI_LOAD64(1,t,c,a): \
  __builtin_constant_p(n)&&(n)==2?SE_HWI_LOAD64(2,t,c,a): \
  __builtin_constant_p(n)&&(n)==4?SE_HWI_LOAD64(4,t,c,a): \
  __builtin_constant_p(n)&&(n)==8?SE_HWI_LOAD64(8,t,c,a): \
  se_managed_generic_load64(t,c,a,n))
#define se_managed_ctx_store64(t,c,a,v,n) \
 (__builtin_constant_p(n)&&(n)==1?({SE_HWI_STORE64(1,t,c,a,v);}): \
  __builtin_constant_p(n)&&(n)==2?({SE_HWI_STORE64(2,t,c,a,v);}): \
  __builtin_constant_p(n)&&(n)==4?({SE_HWI_STORE64(4,t,c,a,v);}): \
  __builtin_constant_p(n)&&(n)==8?({SE_HWI_STORE64(8,t,c,a,v);}): \
  se_managed_generic_store64(t,c,a,v,n))
#endif
/* Standalone callers may capture once around a loop. Generated bodies always
 * use the context forms directly, including the existing cached-TLS profile. */
static inline uint64_t se_managed_load64(SeCpu*c,uint64_t a,unsigned n){SeManagedAccess64 t=se_managed_access_capture64();return se_managed_ctx_load64(&t,c,a,n);}
static inline void se_managed_store64(SeCpu*c,uint64_t a,uint64_t v,unsigned n){SeManagedAccess64 t=se_managed_access_capture64();se_managed_ctx_store64(&t,c,a,v,n);}
#endif
