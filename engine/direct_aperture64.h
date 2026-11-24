/* Guarded low-aperture variant of the raw direct-memory experiment.
 * The embedding process must OWN the complete [64 KiB,limit) PROT_NONE
 * reservation and never munmap holes while guest work can execute. Regions
 * below limit are identity backed, page protected; subpage regions live only
 * inside the declared checked band. High addresses retain checked se_ptr.
 * This removes translation/region lookup for the ordinary low-address path;
 * two range predicates remain. It is NOT the unchecked raw profile. */
#ifndef SE64_DIRECT_APERTURE64_H
#define SE64_DIRECT_APERTURE64_H
#include "direct_memory64.h"
typedef struct {
 uint64_t limit,checked_begin,checked_end;
 uint64_t checked2_begin,checked2_end,checked3_begin,checked3_end;
} SeDirectProfile64;
static inline __attribute__((always_inline)) int
se_direct_checked64(uint64_t a,const SeDirectProfile64*p){
 return a-p->checked_begin<p->checked_end-p->checked_begin||
        a-p->checked2_begin<p->checked2_end-p->checked2_begin||
        a-p->checked3_begin<p->checked3_end-p->checked3_begin;
}
static inline int se_direct_profile64(const SeCpu*c,const SeDirectProfile64*p){
 if(!c||!p||p->limit>SE_DIRECT_CEILING64||p->limit<=65536||(p->limit&4095)||p->checked_begin>p->checked_end||p->checked_end>p->limit||((p->checked_begin|p->checked_end)&4095)||c->region_gate||c->region_count_shared)return SE_TARGET;
 if(p->checked2_begin>p->checked2_end||p->checked2_end>p->limit||((p->checked2_begin|p->checked2_end)&4095)||p->checked3_begin>p->checked3_end||p->checked3_end>p->limit||((p->checked3_begin|p->checked3_end)&4095))return SE_TARGET;
 for(size_t i=0;i<c->region_count;++i){const SeRegion*r=&c->regions[i];
  if(!r->size||r->base>UINT64_MAX-r->size)return SE_TARGET;
  if(r->base>=p->limit)continue; /* high providers remain checked */
  if(r->base+r->size>p->limit)return SE_TARGET;
  if((r->base>=p->checked_begin&&r->base+r->size<=p->checked_end)||
     (r->base>=p->checked2_begin&&r->base+r->size<=p->checked2_end)||
     (r->base>=p->checked3_begin&&r->base+r->size<=p->checked3_end))continue;
  if(r->base<65536||(uintptr_t)r->data!=r->base||
     ((r->base&4095)&&!se_direct_checked64(r->base,p))||
     (((r->base+r->size)&4095)&&!se_direct_checked64(r->base+r->size-1,p)))return SE_TARGET;
  for(size_t j=0;j<i;++j)if(r->base<c->regions[j].base+c->regions[j].size&&c->regions[j].base<r->base+r->size)return SE_TARGET;
 }
 SeShadowPlatform64*s=se_shadow_platform64((SeCpu*)c);return s&&(s->observer||s->trace)?SE_TARGET:SE_OK;
}
static inline __attribute__((always_inline)) uint64_t
se_direct_profile_load64(SeCpu*c,uint64_t a,unsigned n,const SeDirectProfile64*p){
 if(a>=p->limit||se_direct_checked64(a,p))return se_load(c,a,n);
 return se_direct_load64(c,a,n);
}
static inline __attribute__((always_inline)) void
se_direct_profile_store64(SeCpu*c,uint64_t a,uint64_t v,unsigned n,const SeDirectProfile64*p){
 if(a>=p->limit||se_direct_checked64(a,p)){se_store(c,a,v,n);return;}
 se_direct_store64(c,a,v,n);
}
#endif
