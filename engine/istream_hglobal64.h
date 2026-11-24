/* Typed guest IStream over the process HGLOBAL registry (ole32
 * CreateStreamOnHGlobal). The guest receives a real COM object cell in guest
 * memory whose first qword points at a vtable of SE_ISTREAM64_THUNK entries,
 * exactly like the msvcp140/xaudio27 guest objects: the guest's own
 * "mov rax,[rcx]; call [rax+N]" sites reach se_istream_dispatch64.
 *
 * Census of the original EXE (istream-census.tsv): both callers
 * (0x140e62970, 0x140e62aa0) pass hGlobal=NULL and fDeleteOnRelease=TRUE and
 * use only Release (slot 2), Read (3), Seek (5, STREAM_SEEK_SET) and Stat
 * (12, STATFLAG_NONAME). Those four plus QueryInterface/AddRef/Write/SetSize
 * (needed for exact growth and refcount semantics) are implemented; the
 * remaining IStream slots have no caller and stop explicitly.
 * Backing storage is a GMEM_MOVEABLE block from global_moveable64.h, so the
 * registry's Global* behaviour stays coherent. Growth re-registers a larger
 * block (the registry has no GlobalReAlloc): the handle value changes, which
 * is unobservable here because GetHGlobalFromStream is not imported.
 * HRESULTs: S_OK 0, S_FALSE 1, E_NOINTERFACE 0x80004002, E_POINTER 0x80004003,
 * E_INVALIDARG 0x80070057, E_OUTOFMEMORY 0x8007000e, STG_E_INVALIDPARAMETER /
 * STG_E_INVALIDFLAG 0x80030057, STG_E_MEDIUMFULL 0x80030070.
 * agent/se64-vb-istream 2026-11-03 */
#ifndef SE64_ISTREAM_HGLOBAL64_H
#define SE64_ISTREAM_HGLOBAL64_H
#include "runtime.h"
#include "abi.h"
#include "crt.h"
#include "global_moveable64.h"

#define SE_ISTREAM64_THUNK UINT64_C(0x7f43000000) /* dispatch-only band; never mapped (cf. msvcp vthunks) */
enum{SE_ISTREAM64_SLOTS=14,  /* IUnknown 3 + ISequentialStream 2 + IStream 9 */
     SE_ISTREAM64_MAX=8,     /* inline streams; overflow grows stable nodes */
     SE_ISTREAM64_CELL=16};  /* guest object cell: [0] vtable, [8] reserved 0 */
enum{IS64_QI=0,IS64_ADDREF,IS64_RELEASE,IS64_READ,IS64_WRITE,IS64_SEEK,IS64_SETSIZE,
     IS64_COPYTO,IS64_COMMIT,IS64_REVERT,IS64_LOCK,IS64_UNLOCK,IS64_STAT,IS64_CLONE};
enum{SE_ISTREAM64_NONAME=1,SE_ISTREAM64_STATSTG=0x58};
enum{SE_HR_E_NOINTERFACE=0x80004002,SE_HR_E_POINTER=0x80004003,SE_HR_E_INVALIDARG=0x80070057,
     SE_HR_E_OUTOFMEMORY=0x8007000e,SE_HR_STG_INVALID=0x80030057,SE_HR_STG_MEDIUMFULL=0x80030070,
     SE_HR_STG_INVALIDFUNCTION=0x80030001};
typedef struct{uint64_t object,handle,size,pos;uint32_t refs,delete_on_release,owned;}SeIstreamHg64;
typedef struct SeIstreamExtra64{SeIstreamHg64 item;struct SeIstreamExtra64*next;}SeIstreamExtra64;
typedef struct{SeHeap*heap;SeGlobalMemory64*gmem;uint64_t vtable,cells;SeIstreamHg64 items[SE_ISTREAM64_MAX];SeIstreamExtra64*extra;}SeIstreamState64;

static inline int se_istream_is_thunk64(uint64_t target){
 return (target>=SE_ISTREAM64_THUNK&&target<SE_ISTREAM64_THUNK+16u*SE_ISTREAM64_SLOTS);
}
static inline int se_istream_ret64(SeCpu*c,uint64_t hr,uint64_t ret){c->r[0]=hr;c->rip=ret;c->r[4]+=8;return c->error;}
static inline int se_istream_copy64(SeCpu*c,uint64_t dst,uint64_t src,uint64_t bytes){
 if(!bytes)return 0;
 uint8_t*d=se_ptr(c,dst,bytes,1),*s=se_ptr(c,src,bytes,0);
 if(c->error)return c->error;
 if(d&&s)memcpy(d,s,(size_t)bytes);
 else for(uint64_t i=0;i<bytes;++i){uint8_t b=(uint8_t)se_load(c,src+i,1);if(c->error)return c->error;se_store(c,dst+i,b,1);if(c->error)return c->error;}
 return 0;
}
/* Map the vtable + object cells into the process heap once. The registry is
 * owned by the embedder (clipboard HGLOBALs stay usable side by side). */
static inline int se_istream_setup64(SeCpu*c,SeIstreamState64*s,SeHeap*heap,SeGlobalMemory64*gmem){
 if(c->error)return c->error;
 memset(s,0,sizeof*s);
 if(!heap||!gmem||!gmem->heap)return SE_TARGET;
 s->heap=heap;s->gmem=gmem;
 uint64_t vt=se_heap_malloc(c,NULL,heap,8u*SE_ISTREAM64_SLOTS);if(c->error)return c->error;if(!vt)return SE_TARGET;
 uint64_t cells=se_heap_malloc(c,NULL,heap,(uint64_t)SE_ISTREAM64_MAX*SE_ISTREAM64_CELL);
 if(c->error)return c->error;if(!cells)return SE_TARGET;
 s->vtable=vt;s->cells=cells;
 for(unsigned i=0;i<SE_ISTREAM64_SLOTS;++i){se_store(c,vt+8*i,SE_ISTREAM64_THUNK+16u*i,8);if(c->error)return c->error;}
 for(unsigned i=0;i<SE_ISTREAM64_MAX;++i){se_store(c,cells+(uint64_t)i*SE_ISTREAM64_CELL,0,8);if(c->error)return c->error;}
 return 0;
}
/* Growth/shrink by re-registering a block (registry has no GlobalReAlloc). */
static inline int se_istream_resize64(SeCpu*c,SeIstreamState64*s,SeIstreamHg64*it,uint64_t bytes){
 SeGlobalBlock64*old=se_gmem_find64(s->gmem,it->handle);
 if(!old||(old->pointer&&!se_winheap_live(s->gmem->heap,old->pointer)))return c->error?c->error:SE_TARGET;
 if(bytes==old->bytes)return 0;
 uint64_t handle=0;
 if(se_gmem_allocate_storage64(c,s->gmem,bytes,&handle))return c->error; /* registry limit: explicit stop */
 if(bytes&&!handle)return SE_HR_E_OUTOFMEMORY; /* real backing allocation failure */
 SeGlobalBlock64*fresh=se_gmem_find64(s->gmem,handle);
 uint64_t keep=bytes<old->bytes?bytes:old->bytes;
 if(old->pointer&&keep&&se_istream_copy64(c,fresh->pointer,old->pointer,keep))return c->error;
 if(it->owned){if(se_gmem_release64(c,s->gmem,old))return c->error;}
 else it->owned=1; /* growth of an adopted HGLOBAL moves to our own block */
 it->handle=fresh->handle;it->size=fresh->bytes;
 return c->error?c->error:0;
}
/* CreateStreamOnHGlobal(HGLOBAL hGlobal, BOOL fDeleteOnRelease, IStream** ppstm) */
static inline int se_create_stream_on_hglobal_import64(SeCpu*c,SeIstreamState64*s){
 if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error?c->error:(c->error=SE_TARGET);
 uint64_t hglobal=se_winarg(c,0),fdelete=se_winarg(c,1),out=se_winarg(c,2);if(c->error)return c->error;
 if(!s||!s->gmem||!s->heap||!s->vtable||!s->cells)return c->error=SE_TARGET;
 if(!out)return se_crt_return(c,SE_HR_E_INVALIDARG); /* documented NULL ppstm */
 if(!se_ptr(c,out,8,1))return c->error; /* bad guest pointer keeps SE_MEMORY */
 SeGlobalBlock64*block=NULL;
 if(hglobal){
  block=se_gmem_find64(s->gmem,hglobal);
  if(!block||(block->pointer&&!se_winheap_live(s->gmem->heap,block->pointer)))return c->error=SE_TARGET; /* foreign/unknown handle: no oracle */
 }
 SeIstreamHg64*it=NULL;
 for(unsigned i=0;i<SE_ISTREAM64_MAX;++i)if(!s->items[i].refs){it=&s->items[i];break;}
 if(!hglobal&&s->gmem->next_handle>UINT64_MAX-16)return c->error=SE_TARGET;
 SeIstreamExtra64*extra=NULL;uint64_t cell=0;
 if(!it){
  extra=calloc(1,sizeof(*extra));if(!extra)return se_crt_return(c,SE_HR_E_OUTOFMEMORY);
  cell=se_heap_malloc(c,NULL,s->heap,SE_ISTREAM64_CELL);
  if(c->error||!cell){free(extra);return c->error?c->error:se_crt_return(c,SE_HR_E_OUTOFMEMORY);}
  it=&extra->item;
 }else cell=s->cells+(uint64_t)(it-s->items)*SE_ISTREAM64_CELL;
 if(!hglobal){
  uint64_t handle=0;
  int rc=se_gmem_allocate_storage64(c,s->gmem,0,&handle);
  if(rc||!handle){
   int error=c->error;c->error=0;
   if(extra){se_heap_free(c,s->heap,cell);free(extra);}
   if(!c->error)c->error=error;
   return c->error?c->error:se_crt_return(c,SE_HR_E_OUTOFMEMORY);
  }
  block=se_gmem_find64(s->gmem,handle);if(!block)return c->error=SE_TARGET;
 }
 *it=(SeIstreamHg64){.object=cell,.handle=block->handle,
  .size=block->bytes,.pos=0,.refs=1,.delete_on_release=(uint32_t)(fdelete&1),.owned=hglobal?0:1};
 if(extra){extra->next=s->extra;s->extra=extra;}
 se_store(c,it->object,s->vtable,8);if(c->error)return c->error;
 se_store(c,it->object+8,0,8);if(c->error)return c->error;
 se_store(c,out,it->object,8);if(c->error)return c->error;
 return se_crt_return(c,0); /* S_OK; LastError untouched */
}
static inline SeIstreamHg64*se_istream_find64(SeIstreamState64*s,uint64_t object){
 if(!s||!object)return NULL;
 for(unsigned i=0;i<SE_ISTREAM64_MAX;++i)if(s->items[i].refs&&s->items[i].object==object)return &s->items[i];
 for(SeIstreamExtra64*n=s->extra;n;n=n->next)if(n->item.refs&&n->item.object==object)return &n->item;
 return NULL;
}
static inline void se_istream_close64(SeCpu*c,SeIstreamState64*s,SeIstreamHg64*it){
 if(it->owned||it->delete_on_release){
  SeGlobalBlock64*b=se_gmem_find64(s->gmem,it->handle);
  if(b&&se_gmem_release64(c,s->gmem,b))return;
 }
 se_store(c,it->object,0,8);if(c->error)return;
 SeIstreamExtra64**link=&s->extra;
 while(*link){if(&(*link)->item==it){
   if(se_heap_free(c,s->heap,it->object))return;
   SeIstreamExtra64*n=*link;*link=n->next;free(n);return;
  }link=&(*link)->next;}
 memset(it,0,sizeof*it);
}
/* Guest IStream vtable entry. this=RCX, args RDX/R8/R9 then stack; HRESULT in RAX. */
static inline int se_istream_dispatch64(SeCpu*c,SeIstreamState64*s,uint64_t target){
 if(c->error)return c->error;
 if((target<SE_ISTREAM64_THUNK||target>=SE_ISTREAM64_THUNK+16u*SE_ISTREAM64_SLOTS)||((target-SE_ISTREAM64_THUNK)&15))
  return c->error=SE_TARGET; /* misaligned/foreign target reaches validation, not another family */
 if(!s||!s->vtable)return c->error=SE_TARGET;
 uint64_t self=se_winarg(c,0);if(c->error)return c->error;
 SeIstreamHg64*it=se_istream_find64(s,self);
 if(!it)return c->error=SE_TARGET; /* dead or foreign object cell */
 if(se_load(c,self,8)!=s->vtable)return c->error?c->error:(c->error=SE_TARGET);
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 unsigned slot=(unsigned)((target-SE_ISTREAM64_THUNK)>>4);
 if(slot==IS64_QI){
  uint64_t iid=se_winarg(c,1),out=se_winarg(c,2);if(c->error)return c->error;
  const uint8_t*guid=se_ptr(c,iid,16,0);
  if(!guid||!out||!se_ptr(c,out,8,1))return c->error?c->error:(c->error=SE_TARGET);
  static const uint8_t unknown[16]={0,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46};
  static const uint8_t stream[16]={0x0c,0,0,0,0,0,0,0,0xc0,0,0,0,0,0,0,0x46};
  static const uint8_t sequential[16]={0x30,0x3a,0x73,0x0c,0x1c,0x2a,0xce,0x11,0xad,0xe5,0,0xaa,0,0x44,0x77,0x3d};
  if(memcmp(guid,unknown,16)&&memcmp(guid,stream,16)&&memcmp(guid,sequential,16)){
   se_store(c,out,0,8);return c->error?c->error:se_istream_ret64(c,SE_HR_E_NOINTERFACE,ret);}
  if(it->refs==UINT32_MAX)return c->error=SE_TARGET;
  ++it->refs;se_store(c,out,it->object,8);return c->error?c->error:se_istream_ret64(c,0,ret);
 }
 if(slot==IS64_ADDREF){if(it->refs==UINT32_MAX)return c->error=SE_TARGET;return se_istream_ret64(c,++it->refs,ret);}
 if(slot==IS64_RELEASE){
  uint32_t left=--it->refs;
  if(!left)se_istream_close64(c,s,it);
  return c->error?c->error:se_istream_ret64(c,left,ret);
 }
 if(slot==IS64_READ||slot==IS64_WRITE){
  uint64_t buffer=se_winarg(c,1),count=se_winarg(c,2),done=se_winarg(c,3);if(c->error)return c->error;
  if(count&&(!buffer||!se_ptr(c,buffer,count,slot==IS64_READ?1:0)))return c->error?c->error:(c->error=SE_TARGET);
  if(done&&!se_ptr(c,done,8,1))return c->error;
  if(slot==IS64_READ){
   uint64_t avail=it->size>it->pos?it->size-it->pos:0,take=count<avail?count:avail;
   if(take&&se_istream_copy64(c,buffer,se_gmem_find64(s->gmem,it->handle)->pointer+it->pos,take))return c->error;
   it->pos+=take;
   if(done){se_store(c,done,take,8);if(c->error)return c->error;}
   return c->error?c->error:se_istream_ret64(c,take==count?0:1,ret); /* S_OK / S_FALSE short read */
  }
  uint64_t end=it->pos+count; /* ULARGE_INTEGER positions: wraps like the 64-bit model */
  if(end<it->pos)return c->error=SE_TARGET;
  if(end>it->size){
   int rc=se_istream_resize64(c,s,it,end);if(rc==SE_HR_E_OUTOFMEMORY)return se_istream_ret64(c,rc,ret);
   if(rc||c->error)return c->error?c->error:SE_TARGET;
  }
  SeGlobalBlock64*b=se_gmem_find64(s->gmem,it->handle);
  if(count&&se_istream_copy64(c,b->pointer+it->pos,buffer,count))return c->error;
  it->pos+=count;
  if(done){se_store(c,done,count,8);if(c->error)return c->error;}
  return c->error?c->error:se_istream_ret64(c,0,ret);
 }
 if(slot==IS64_SEEK){
  int64_t move=(int64_t)se_winarg(c,1);uint32_t origin=(uint32_t)se_winarg(c,2);uint64_t out=se_winarg(c,3);
  if(c->error)return c->error;
  if(origin>2)return se_istream_ret64(c,SE_HR_STG_INVALID,ret);
  uint64_t base=origin==0?0:origin==1?it->pos:it->size;
  uint64_t position=base+(uint64_t)move; /* unsigned wrap is defined; read back signed */
  if((int64_t)position<0)return se_istream_ret64(c,SE_HR_STG_INVALIDFUNCTION,ret); /* before the beginning: no move */
  it->pos=position;
  if(out){if(!se_ptr(c,out,8,1))return c->error;se_store(c,out,position,8);if(c->error)return c->error;}
  return se_istream_ret64(c,0,ret);
 }
 if(slot==IS64_SETSIZE){
  uint64_t bytes=se_winarg(c,1);if(c->error)return c->error;
  if(bytes>UINT64_C(0x40000000))return se_istream_ret64(c,SE_HR_E_INVALIDARG,ret); /* registry bound */
  int rc=se_istream_resize64(c,s,it,bytes);
  if(rc==SE_HR_E_OUTOFMEMORY)return se_istream_ret64(c,rc,ret);
  if(rc||c->error)return c->error?c->error:SE_TARGET;
  return se_istream_ret64(c,0,ret);
 }
 if(slot==IS64_STAT){
  uint64_t stat=se_winarg(c,1),flags=se_winarg(c,2);if(c->error)return c->error;
  if(!stat)return se_istream_ret64(c,SE_HR_E_INVALIDARG,ret);
  if(flags&~(uint32_t)SE_ISTREAM64_NONAME)return se_istream_ret64(c,SE_HR_STG_INVALID,ret);
  if(!se_ptr(c,stat,SE_ISTREAM64_STATSTG,1))return c->error;
  if(flags!=SE_ISTREAM64_NONAME)return c->error=SE_TARGET; /* STATFLAG_DEFAULT names have no oracle here */
  for(unsigned i=0;i<SE_ISTREAM64_STATSTG;i+=8)se_store(c,stat+i,0,8); /* zeroed STATSTG (incl. trailing reserved) */
  se_store(c,stat+8,2,4); /* type = STGTY_STREAM */
  se_store(c,stat+0x10,it->size,8); /* cbSize */
  se_store(c,stat+0x30,2u|(it->delete_on_release?0x1000u:0u),4); /* grfMode: STGM_READWRITE|DELETEONRELEASE */
  return c->error?c->error:se_istream_ret64(c,0,ret);
 }
 return c->error=SE_TARGET; /* CopyTo/Commit/Revert/LockRegion/UnlockRegion/Clone: no caller in the image */
}
#endif
