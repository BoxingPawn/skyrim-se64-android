/* Compile-time owner hooks; ordinary builds keep their existing allocation
 * paths. Enabled builds share one process-owned backing provider. */
#ifndef SE64_IDENTITY_OWNER64_H
#define SE64_IDENTITY_OWNER64_H
#ifdef SE64_MANAGED_BACKING64
#include "managed_identity64.h"
#include <stdlib.h>
#ifdef __cplusplus
extern "C" {
#endif
void *se_identity_seed_alloc64(uint64_t,uint64_t,uint64_t,uint64_t);
void se_identity_seed_free64(void*);
void se_identity_seed_destroy64(uint64_t);
#ifdef __cplusplus
}
#endif
static inline void*se_owner_map64(uint64_t a,uint64_t n,int prot){return se_identity_alloc64(a,n,prot);}
static inline int se_owner_unmap64(void*p,size_t n){return se_identity_release64(p,n);}
#else
static inline void*se_owner_map64(uint64_t a,uint64_t n,int prot){(void)a;return mmap(NULL,(size_t)n,prot,MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE,-1,0);}
static inline int se_owner_unmap64(void*p,size_t n){return munmap(p,n);}
#endif
#endif
