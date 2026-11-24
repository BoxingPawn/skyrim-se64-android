/* Opt-in continuation profile: fully commit the PE's bounded main stack.
 * This is not Windows guard-page growth. Caller holds the process execution
 * gate, after the immutable prefix snapshot. CPU layout and guest SP/PC are
 * unchanged. The old fixture storage remains borrowed and byte-identical.
 */
#ifndef SE64_STACK_PROFILE64_H
#define SE64_STACK_PROFILE64_H
#include "heap64.h"
typedef struct { uint8_t *storage; SeRegion previous; size_t index; } SeCommittedStack64;
static inline int se_stack64_full_commit(SeCpu*c,SeHeap*h,uint64_t reserve,SeCommittedStack64*s){
    if(c->error)return c->error;
    if(s->storage||c->regions!=h->regions||c->region_count!=h->count||
       c->gs_base>UINT64_MAX-24)return c->error=SE_TARGET;
    if(!se_ptr(c,c->gs_base+8,16,1))return c->error;
    uint64_t top=se_load(c,c->gs_base+8,8),limit=se_load(c,c->gs_base+16,8);
    if(!reserve||(reserve&4095)||reserve>UINT64_C(0x1000000)||top<reserve||
       limit>=top||reserve<top-limit||c->r[4]<limit||c->r[4]>=top)return c->error=SE_TARGET;
    size_t index=h->count;uint64_t bottom=top-reserve;
    for(size_t i=0;i<h->count;++i){SeRegion*r=&h->regions[i];
        if(r->base==limit&&r->size==top-limit&&r->writable)index=i;
    }
    if(index==h->count||index>=h->base_count||h->owned[index])return c->error=SE_TARGET;
    for(size_t i=0;i<h->count;++i)if(i!=index){SeRegion*r=&h->regions[i];
        if(r->base>UINT64_MAX-r->size||(bottom<r->base+r->size&&r->base<top))return c->error=SE_MEMORY;
    }
    #ifdef SE64_MANAGED_BACKING64
    uint8_t*storage=se_owner_map64(bottom,reserve,PROT_READ|PROT_WRITE);if(storage==MAP_FAILED)return c->error=SE_MEMORY;
#else
    uint8_t*storage=calloc((size_t)reserve,1);if(!storage)return c->error=SE_MEMORY;
#endif
    SeRegion previous=h->regions[index];memcpy(storage+reserve-previous.size,previous.data,(size_t)previous.size);
    *s=(SeCommittedStack64){storage,previous,index};
    h->regions[index]=(SeRegion){bottom,reserve,storage,1};
    se_mem_epoch_bump_cause64(SE_EPOCH_CAUSE_STACK);
    se_store(c,c->gs_base+16,bottom,8);return c->error;
}
/* Release only after all CPUs have stopped using this process region table. */
static inline void se_stack64_profile_destroy(SeHeap*h,SeCommittedStack64*s){
    if(s->storage){
#ifdef SE64_MANAGED_BACKING64
        size_t owner_size=(size_t)h->regions[s->index].size;
#endif
        h->regions[s->index]=s->previous;se_mem_epoch_bump_cause64(SE_EPOCH_CAUSE_STACK);
#ifdef SE64_MANAGED_BACKING64
        if(se_owner_unmap64(s->storage,owner_size))abort();
#else
        free(s->storage);
#endif
        memset(s,0,sizeof(*s));}
}
#endif
