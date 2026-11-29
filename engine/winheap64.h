/* KERNEL32 process heap + Global/Local fixed allocations over the SeHeap arena
 * or region heap. Only the declared process heap handle is modeled; every
 * returned address is a real guest pointer from se_heap_malloc (always zeroed,
 * bridge policy). GMEM_MOVEABLE/discarded handles, HeapReAlloc, HeapCreate and
 * heap serialization are outside the declared profile and stop explicitly.
 * round21:se64-glm-k32res
 *
 * UCRT layer (round21:se64-glm-heap3): _aligned_malloc/_aligned_free use the
 * UCRT aligned.cpp layout over the same heap (one block of size+alignment-1+
 * sizeof(void*), the block pointer stored in the sizeof(void*) bytes below the
 * aligned address) and _msize reports the request size heap64 recorded for the
 * block. Non-power-of-two alignment takes the documented UCRT EINVAL path
 * (errno 22, NULL); NULL arguments, zero-size aligned requests and
 * unknown/interior/double frees stop explicitly.
 */
#ifndef SE64_WINHEAP64_H
#define SE64_WINHEAP64_H
#include "heap64.h"
#include "win64.h"
#define SE_HEAP_ZERO_MEMORY64 0x00000008u
#define SE_HEAP_NO_SERIALIZE64 0x00000001u
#define SE_GMEM_MOVEABLE64 0x0002u
#define SE_GMEM_ZERO_MEMORY64 0x0040u
#define SE_GMEM_FIXED64 0x0000u
#define SE_WINHEAP_HANDLE64 UINT64_C(0x7800000000)
typedef struct{uint64_t handle;}SeWinHeap64;
static inline int se_winheap_live(const SeHeap*h,uint64_t address){
 if(!h||!address)return 0;
 if(h->arena_data&&address>=h->arena_base&&address-h->arena_base<h->arena_size)return se_arena_find64((SeHeap*)h,address,0)!=NULL;
 /* round21:se64-glm-heapfid1: a freed block kept published by SE64_FREE_KEEP is
  * still dead; only its ACCESS stays Windows-faithful, never its liveness. */
 if(se_heap_keep_freed64(h,address))return 0;
 for(size_t i=h->base_count;i<h->count;++i)if(h->owned[i]&&h->regions[i].base==address)return 1;
 return 0;
}
static inline int se_get_process_heap_import(SeCpu*c,SeWinHeap64*state){
 if(c->error)return c->error;
 if(!state||state->handle!=SE_WINHEAP_HANDLE64)return c->error=SE_TARGET;
 return se_crt_return(c,state->handle); /* LastError untouched on success */
}
/* Global fixed allocation path: NULL+LastError 8 on native failure.
 * Artificial arena capacity remains an explicit stop. HeapAlloc has a separate
 * failure contract: it does not set LastError or UCRT errno. */
static inline uint64_t se_winheap_alloc(SeCpu*c,SeCrt*crt,SeHeap*h,uint64_t bytes){
 if(bytes>SIZE_MAX)return 0;
 uint64_t address=se_heap_malloc(c,NULL,h,bytes);
 if(address)return address;
 if(c->error)return 0; /* explicit capacity stop stays a stop */
 se_win_error(c,8);return 0;
}
static inline int se_heap_alloc_import(SeCpu*c,SeCrt*crt,SeHeap*h,const SeWinHeap64*state){
 uint64_t heap=se_winarg(c,0),bytes=se_winarg(c,2);uint32_t flags=(uint32_t)se_winarg(c,1);if(c->error)return c->error;
 if(!state||!crt||!h||heap!=SE_WINHEAP_HANDLE64)return c->error=SE_TARGET;
 if(flags&~(SE_HEAP_ZERO_MEMORY64|SE_HEAP_NO_SERIALIZE64))return c->error=SE_TARGET;
 /* HeapAlloc failure does not call SetLastError (heapapi documentation).
  * This is not malloc: NULL CRT also prevents errno/new-mode side effects. */
 uint64_t address=se_heap_malloc(c,NULL,h,bytes);if(c->error)return c->error;
 return se_crt_return(c,address); /* zeroed regardless of HEAP_ZERO_MEMORY (bridge policy) */
}
static inline int se_heap_free_import(SeCpu*c,SeHeap*h,const SeWinHeap64*state){
 uint64_t heap=se_winarg(c,0),memory=se_winarg(c,2);uint32_t flags=(uint32_t)se_winarg(c,1);if(c->error)return c->error;
 if(!h||!state||heap!=SE_WINHEAP_HANDLE64)return c->error=SE_TARGET;
 if(flags&~SE_HEAP_NO_SERIALIZE64)return c->error=SE_TARGET;
 if(!memory)return c->error=SE_TARGET; /* documented NULL behaviour unverified: stop, never invent */
 if(!se_winheap_live(h,memory))return c->error=SE_MEMORY;
 if(se_heap_free(c,h,memory))return c->error; /* unknown/double free stays SE_MEMORY */
 return se_crt_return(c,1);
}
static inline int se_global_alloc_import(SeCpu*c,SeCrt*crt,SeHeap*h){
 uint64_t bytes=se_winarg(c,1);uint32_t flags=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 if(!crt||!h)return c->error=SE_TARGET;
 if(flags&~(SE_GMEM_FIXED64|SE_GMEM_ZERO_MEMORY64))return c->error=SE_TARGET; /* GMEM_MOVEABLE handles stop */
 if(!bytes)return c->error=SE_TARGET; /* zero-byte GMEM_FIXED return value unverified */
 uint64_t address=se_winheap_alloc(c,crt,h,bytes);if(c->error)return c->error;
 return se_crt_return(c,address); /* GMEM_FIXED: pointer, not a handle */
}
static inline int se_global_lock_import(SeCpu*c,SeHeap*h){
 uint64_t memory=se_winarg(c,0);if(c->error)return c->error;
 if(!h||!memory)return c->error=SE_TARGET; /* NULL/forged handles stop */
 if(!se_winheap_live(h,memory))return c->error=SE_TARGET; /* only our fixed blocks are declared */
 return se_crt_return(c,memory); /* fixed memory: same pointer, lock count stays 0 */
}
static inline int se_global_unlock_import(SeCpu*c,SeHeap*h){
 uint64_t memory=se_winarg(c,0);if(c->error)return c->error;
 if(!h||!memory||!se_winheap_live(h,memory))return c->error=SE_TARGET;
 return se_crt_return(c,1); /* fixed memory: TRUE, LastError untouched */
}
static inline int se_local_free_import(SeCpu*c,SeHeap*h){
 uint64_t memory=se_winarg(c,0);if(c->error)return c->error;
 if(!h||!memory)return c->error=SE_TARGET;
 if(!se_winheap_live(h,memory))return c->error=SE_MEMORY;
 if(se_heap_free(c,h,memory))return c->error;
 return se_crt_return(c,0); /* NULL on success */
}
static inline int se_global_free_import(SeCpu*c,SeHeap*h){
 uint64_t memory=se_winarg(c,0);uint32_t flags=(uint32_t)se_winarg(c,1);if(c->error)return c->error;
 if(!h||flags)return c->error=SE_TARGET;
 if(!memory)return c->error=SE_TARGET;
 if(!se_winheap_live(h,memory))return c->error=SE_MEMORY;
 if(se_heap_free(c,h,memory))return c->error;
 return se_crt_return(c,0);
}
/* Requested size of a live block start: arena blocks carry it in heap64's slot
 * table, region blocks are mapped with exactly the requested byte count (a
 * zero request became one byte, see the deviation note). */
static inline int se_winheap_request64(const SeHeap*h,uint64_t address,uint64_t*request){
 if(!h||!address)return 0;
 if(se_heap_keep_freed64(h,address))return 0; /* freed block: dead even when kept published */
 if(h->arena_data&&address>=h->arena_base&&address-h->arena_base<h->arena_size){
  SeArenaSlot64*slot=se_arena_find64((SeHeap*)h,address,0);
  if(!slot)return 0;
  *request=slot->request;return 1;
 }
 for(size_t i=h->base_count;i<h->count;++i)
  if(h->owned[i]&&h->regions[i].base==address){*request=h->regions[i].size;return 1;}
 return 0;
}
/* _msize: usable size of a malloc block == the request UCRT would report. */
static inline int se_msize_import(SeCpu*c,SeHeap*h){
 uint64_t memory=se_winarg(c,0);if(c->error)return c->error;
 if(!h||!memory)return c->error=SE_TARGET; /* NULL: UCRT raises _invalid_parameter, unverified */
 uint64_t size=0;
 if(!se_winheap_request64(h,memory,&size))return c->error=SE_MEMORY; /* unknown/interior/freed pointer */
 return se_crt_return(c,size); /* LastError untouched */
}
/* _aligned_malloc(size,alignment): UCRT layout on top of the same heap. */
static inline int se_aligned_malloc_import(SeCpu*c,SeCrt*crt,SeHeap*h){
 uint64_t size=se_winarg(c,0),alignment=se_winarg(c,1);if(c->error)return c->error;
 if(!h||!crt)return c->error=SE_TARGET;
 if(!alignment||(alignment&(alignment-1))){
  se_store(c,crt->base+CRT_ERRNO,22,4);if(c->error)return c->error; /* documented EINVAL path */
  return se_crt_return(c,0);
 }
 if(!size)return c->error=SE_TARGET; /* invalid-parameter handler still unverified */
 /* An overflowing aligned block is intrinsically impossible, independent of
  * our arena limit. UCRT documents NULL/ENOMEM for oversized requests.
  * Microsoft WinSDK malloc.h: _WIN64 _HEAP_MAXREQ = 0xFFFFFFFFFFFFFFE0. */
 uint64_t overhead=alignment-1+sizeof(void*);
 if(size>UINT64_C(0xffffffffffffffe0)-overhead){
  se_store(c,crt->base+CRT_ERRNO,12,4);if(c->error)return c->error;
  return se_crt_return(c,0);
 }
 uint64_t block=se_heap_malloc(c,crt,h,size+alignment-1+sizeof(void*));
 if(c->error){fprintf(stderr,"se64_aligned_malloc_err stage=malloc err=%d size=0x%llx align=0x%llx block=0x%llx arena_top=0x%llx arena_size=0x%llx arena_live=%zu rsp=0x%llx\n",c->error,(unsigned long long)size,(unsigned long long)alignment,(unsigned long long)block,(unsigned long long)h->arena_top,(unsigned long long)h->arena_size,h->arena_live,(unsigned long long)c->r[4]);return c->error;} /* OOM stop (new-mode) stays a stop */
 if(!block)return se_crt_return(c,0); /* errno ENOMEM(12) set by se_heap_oom */
 uint64_t aligned=(block+sizeof(void*)+alignment-1)&~(alignment-1);
 se_store(c,aligned-sizeof(void*),block,8);
 if(c->error){fprintf(stderr,"se64_aligned_malloc_err stage=store err=%d size=0x%llx align=0x%llx block=0x%llx aligned=0x%llx arena_base=0x%llx arena_top=0x%llx arena_size=0x%llx arena_live=%zu rsp=0x%llx\n",c->error,(unsigned long long)size,(unsigned long long)alignment,(unsigned long long)block,(unsigned long long)aligned,(unsigned long long)h->arena_base,(unsigned long long)h->arena_top,(unsigned long long)h->arena_size,h->arena_live,(unsigned long long)c->r[4]);return c->error;}
 int rrc=se_crt_return(c,aligned);
 if(rrc){fprintf(stderr,"se64_aligned_malloc_err stage=ret err=%d size=0x%llx block=0x%llx aligned=0x%llx rsp=0x%llx\n",rrc,(unsigned long long)size,(unsigned long long)block,(unsigned long long)aligned,(unsigned long long)c->r[4]);}
 return rrc;
}
/* _aligned_free(aligned): frees exactly the block pointer stored below it. */
static inline int se_aligned_free_import(SeCpu*c,SeHeap*h){
 uint64_t memory=se_winarg(c,0);if(c->error)return c->error;
 if(!h||!memory)return c->error=SE_TARGET; /* NULL: unverified */
 uint64_t block=se_load(c,memory-sizeof(void*),8);if(c->error)return c->error; /* unmapped guest pointer */
 if(!se_winheap_live(h,block))return c->error=SE_MEMORY; /* forged/stale hidden pointer */
 if(se_heap_free(c,h,block))return c->error; /* unknown/double free stays SE_MEMORY */
 return se_crt_return(c,0); /* void; LastError untouched */
}
#endif
