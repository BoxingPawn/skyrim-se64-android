/* ole32 allocation and GUID services over the declared process model.
 * CoTaskMemAlloc/CoTaskMemFree use the same CRT heap as KERNEL32 LocalAlloc
 * (documented equivalence); CoCreateGuid is a version-4 GUID from an explicit
 * per-process entropy generator (no host/global RNG state). IStream/ISequential
 * stream creation on HGLOBAL is implemented in istream_hglobal64.h as a typed
 * guest COM object over the process HGLOBAL registry.
 * round21:se64-glm-k32res; agent/se64-vb-istream 2026-11-03
 */
#ifndef SE64_OLE32_64_H
#define SE64_OLE32_64_H
#include "winheap64.h"
typedef struct{uint64_t entropy;}SeOle32State64;
static inline uint64_t se_ole32_entropy(SeOle32State64*state){
 uint64_t x=state->entropy; if(!x)x=UINT64_C(0x9e3779b97f4a7c15);
 x^=x>>12;x^=x<<25;x^=x>>27;state->entropy=x;return x*UINT64_C(0x2545f4914f6cdd1d);
}
static inline int se_co_task_mem_alloc_import(SeCpu*c,SeCrt*crt,SeHeap*h){
 if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 uint64_t bytes=se_winarg(c,0);if(c->error)return c->error;
 if(!crt||!h)return c->error=SE_TARGET;
 uint64_t address=se_winheap_alloc(c,crt,h,bytes);if(c->error)return c->error;
 return se_crt_return(c,address); /* zero bytes: a valid zero-length item (documented) */
}
static inline int se_co_task_mem_free_import(SeCpu*c,SeHeap*h){
 if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 uint64_t memory=se_winarg(c,0);if(c->error)return c->error;
 if(!h)return c->error=SE_TARGET;
 if(!memory)return se_crt_return(c,c->r[0]); /* VOID: NULL is a documented no-op */
 if(!se_winheap_live(h,memory))return c->error=SE_MEMORY;
 if(se_heap_free(c,h,memory))return c->error;
 return se_crt_return(c,c->r[0]); /* VOID: preserve RAX, consume the real RET */
}
static inline int se_co_create_guid_import(SeCpu*c,SeOle32State64*state){
 if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 uint64_t out=se_winarg(c,0);if(c->error)return c->error;
 if(!state)return c->error=SE_TARGET; /* round21:se64-glm-k32res2: NULL state is outside the profile, not a silent success */
 if(!se_ptr(c,out,16,1))return c->error; /* bad guest pointer keeps SE_MEMORY */
 uint64_t words[2]={se_ole32_entropy(state),se_ole32_entropy(state)};
 for(unsigned i=0;i<8;++i){uint8_t low=(uint8_t)(words[0]>>(i*8)),high=(uint8_t)(words[1]>>(i*8));
  se_store(c,out+i,low,1);se_store(c,out+8+i,high,1);if(c->error)return c->error;}
 uint64_t version=se_load(c,out+7,1),variant=se_load(c,out+8,1);if(c->error)return c->error;
 se_store(c,out+7,(version&0x0f)|0x40,1); /* Data3 high nibble: version 4 */
 se_store(c,out+8,(variant&0x3f)|0x80,1); /* Data4[0] top bits 10: RFC 4122 variant */
 return c->error?c->error:se_crt_return(c,0); /* S_OK, LastError untouched */
}
/* CreateStreamOnHGlobal: typed guest IStream over the process HGLOBAL
 * registry, implemented in istream_hglobal64.h as
 * se_create_stream_on_hglobal_import64(c,state); NULL state stays an explicit
 * stop, no invented object/output. The one-argument form below is kept for the
 * already-generated driver so it keeps stopping identically until ROOT rewires
 * the call to the typed entry point. */
static inline int se_create_stream_on_hglobal_import(SeCpu*c){
 (void)se_winarg(c,0);(void)se_winarg(c,1);(void)se_winarg(c,2);if(c->error)return c->error;
 return c->error=SE_TARGET; /* unwired driver path: declared stop */
}
#endif
