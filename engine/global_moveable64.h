/* Owned Win64 HGLOBAL registry for the process-local text clipboard.
 * GMEM_MOVEABLE returns an opaque full-width handle, never its guest pointer.
 * Fixed blocks retain the existing heap ABI. Calls require the serialized
 * process turn. Realloc/discard/recovery and unrecognized flags stop. */
#ifndef SE64_GLOBAL_MOVEABLE64_H
#define SE64_GLOBAL_MOVEABLE64_H
#include "winheap64.h"
enum{SE_GMEM64_CAPACITY=64}; /* inline storage, not a live-object ceiling */
enum{SE_GMEM64_ALLOC,SE_GMEM64_LOCK,SE_GMEM64_UNLOCK,SE_GMEM64_FREE};
typedef struct{uint64_t handle,pointer,bytes;uint32_t locks,clipboard_owned;}SeGlobalBlock64;
typedef struct SeGlobalExtra64{SeGlobalBlock64 block;struct SeGlobalExtra64*next;}SeGlobalExtra64;
typedef struct{SeHeap*heap;uint64_t next_handle;SeGlobalBlock64 blocks[SE_GMEM64_CAPACITY];SeGlobalExtra64*extra;}SeGlobalMemory64;
/* Owner-phase metadata teardown; guest backing storage belongs to SeHeap.
 * Release live COM/clipboard owners first, then destroy metadata and heap. */
static inline void se_gmem_destroy64(SeGlobalMemory64*s){
 if(!s)return;while(s->extra){SeGlobalExtra64*n=s->extra;s->extra=n->next;free(n);}memset(s,0,sizeof(*s));
}
static inline int se_gmem_setup64(SeGlobalMemory64*s,SeHeap*heap,uint64_t handle_base){
 if(!s||!heap||!handle_base||(handle_base&15)||handle_base>UINT64_MAX-16)return 0;
 memset(s,0,sizeof*s);s->heap=heap;s->next_handle=handle_base;return 1;
}
static inline SeGlobalBlock64*se_gmem_find64(SeGlobalMemory64*s,uint64_t handle){
 if(!s||!handle)return NULL;
 for(unsigned i=0;i<SE_GMEM64_CAPACITY;++i)if(s->blocks[i].handle==handle)return &s->blocks[i];
 for(SeGlobalExtra64*n=s->extra;n;n=n->next)if(n->block.handle==handle)return &n->block;
 return NULL;
}
/* Returns SE_OK with *handle==0 for real backing-allocation failure. The inline registry grows stable native nodes. Remaining size/token
 * envelopes explicitly stop, rather than pretending Windows OOM. */
static inline int se_gmem_allocate_storage64(SeCpu*c,SeGlobalMemory64*s,uint64_t bytes,uint64_t*handle){
 *handle=0;if(!s||!s->heap||bytes>UINT64_C(0x40000000)||s->next_handle>UINT64_MAX-16)return c->error=SE_TARGET;
 SeGlobalBlock64*b=NULL;for(unsigned i=0;i<SE_GMEM64_CAPACITY;++i)if(!s->blocks[i].handle){b=&s->blocks[i];break;}
 SeGlobalExtra64*extra=NULL;
 if(!b){extra=calloc(1,sizeof(*extra));if(!extra)return 0;b=&extra->block;}
 uint64_t ptr=bytes?se_heap_malloc(c,NULL,s->heap,bytes):0;if(c->error){free(extra);return c->error;}
 if(bytes&&!ptr){free(extra);return 0;}
 uint64_t token=s->next_handle|2;s->next_handle+=16;
 *b=(SeGlobalBlock64){.handle=token,.pointer=ptr,.bytes=bytes};if(extra){extra->next=s->extra;s->extra=extra;}*handle=token;return 0;
}
/* Win32 wrapper; COM users take the storage operation without changing
 * LastError, then return E_OUTOFMEMORY on a genuine NULL allocation. */
static inline int se_gmem_allocate64(SeCpu*c,SeGlobalMemory64*s,uint64_t bytes,uint64_t*handle){
 int rc=se_gmem_allocate_storage64(c,s,bytes,handle);if(!rc&&!*handle)se_win_error(c,8);return c->error?c->error:rc;
}
static inline int se_gmem_release64(SeCpu*c,SeGlobalMemory64*s,SeGlobalBlock64*b){
 if(b->pointer&&(!se_winheap_live(s->heap,b->pointer)||se_heap_free(c,s->heap,b->pointer)))return c->error?c->error:(c->error=SE_MEMORY);
 SeGlobalExtra64**link=&s->extra;
 while(*link){if(&(*link)->block==b){SeGlobalExtra64*n=*link;*link=n->next;free(n);return 0;}link=&(*link)->next;}
 memset(b,0,sizeof*b);return 0;
}
static inline int se_gmem_import64(SeCpu*c,SeGlobalMemory64*s,unsigned api){
 if(c->error)return c->error;
 if(!s||!s->heap||!se_ptr(c,c->r[4],8,0))return c->error?c->error:(c->error=SE_TARGET);
 uint64_t arg=se_winarg(c,0);if(c->error)return c->error;
 if(api==SE_GMEM64_ALLOC){
  uint32_t flags=(uint32_t)arg;uint64_t bytes=se_winarg(c,1);if(c->error)return c->error;
  if(flags&~UINT32_C(0x2042))return c->error=SE_TARGET; /* DDESHARE is documented obsolete/ignored */
  if(flags&2){uint64_t handle;if(se_gmem_allocate64(c,s,bytes,&handle))return c->error;return se_crt_return(c,handle);}
  if(!bytes||bytes>UINT64_C(0x40000000))return c->error=SE_TARGET;
  uint64_t ptr=se_heap_malloc(c,NULL,s->heap,bytes);if(c->error)return c->error;if(!ptr)se_win_error(c,8);
  return c->error?c->error:se_crt_return(c,ptr);
 }
 if(api!=SE_GMEM64_LOCK&&api!=SE_GMEM64_UNLOCK&&api!=SE_GMEM64_FREE)return c->error=SE_TARGET;
 SeGlobalBlock64*b=se_gmem_find64(s,arg);
 if(!b){
  if(arg&&se_winheap_live(s->heap,arg)){
   if(api==SE_GMEM64_FREE){if(se_heap_free(c,s->heap,arg))return c->error;return se_crt_return(c,0);}
   return se_crt_return(c,api==SE_GMEM64_LOCK?arg:1); /* fixed memory has no lock count */
  }
  if(api==SE_GMEM64_FREE&&!arg)return se_crt_return(c,0);
  se_win_error(c,6);return c->error?c->error:se_crt_return(c,api==SE_GMEM64_FREE?arg:0);
 }
 if(b->pointer&&!se_winheap_live(s->heap,b->pointer))return c->error=SE_MEMORY;
 if(api==SE_GMEM64_LOCK){
  /* The zero-byte allocation is a valid discarded handle. Its lock failure
   * error code has no Windows oracle here: do not invent INVALID_HANDLE. */
  if(!b->pointer)return c->error=SE_TARGET;
  if(b->locks==UINT32_MAX)return c->error=SE_TARGET;
  ++b->locks;return se_crt_return(c,b->pointer);
 }
 if(api==SE_GMEM64_UNLOCK){
  if(!b->locks){se_win_error(c,158);return c->error?c->error:se_crt_return(c,0);}
  if(--b->locks)return se_crt_return(c,1);
  se_win_error(c,0);return c->error?c->error:se_crt_return(c,0); /* successful final unlock */
 }
 if(b->clipboard_owned)return c->error=SE_TARGET; /* caller may not free transferred ownership */
 if(se_gmem_release64(c,s,b))return c->error;return se_crt_return(c,0);
}
#endif
