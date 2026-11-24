/* Main process-heap free. NULL is a no-op, owned allocation identities only.
 * Clear the retired last slot after existing heap compaction and synchronize
 * the active CPU view. RAX0 is this adapter's explicit void-return policy. */
#ifndef SE64_FREE64_H
#define SE64_FREE64_H
#include "heap64.h"
static inline int se_heap_free_import64(SeCpu*c,SeHeap*h){
 if(c->error)return c->error;if(!h)return c->error=SE_TARGET;
 uint64_t address=se_winarg(c,0),ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 size_t count=h->count;int rc=se_heap_free(c,h,address);if(rc)return rc;
 if(h->count<count){pthread_rwlock_wrlock(&h->regions_gate);h->regions[h->count]=(SeRegion){0};h->owned[h->count]=0;se_regions_unlock64(&h->regions_gate);}
 c->regions=h->regions;c->region_count=h->count;
 c->r[0]=0;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
