/* Bounded native-MSVC exception_ptr services. Semantics: Microsoft STL
 * stl/src/excptptr.cpp (__ExceptionPtr*), not the Itanium shared-exception ABI.
 * current_exception clones the primary CatchableType; pointer copies share
 * that clone; rethrow_exception makes ANOTHER clone before dispatching it.
 *
 * No such import occurs in the pinned executable: this is a typed service,
 * deliberately not routed to an invented thunk. The two guest words are an
 * EXCEPTION_RECORD pointer plus an opaque generation token, never host pointers.
 * Single owning SeCpu, <=64 live controls, <=1MiB ordinary native objects.
 * WinRT/managed/SEH exceptions, virtual-base copy ctors, allocation-failure
 * bad_alloc fallback, throwing-copy bad_exception fallback explicitly stop.
 */
#ifndef SE64_EXCEPTION_PTR64_H
#define SE64_EXCEPTION_PTR64_H
#include "eh_glue64.h"
#include "heap64.h"
enum { SE_EP_CREATE=0,SE_EP_DESTROY,SE_EP_COPY,SE_EP_ASSIGN,SE_EP_COMPARE,
       SE_EP_TOBOOL,SE_EP_SWAP,SE_EP_CURRENT,SE_EP_RETHROW,SE_EP_COPY_EXCEPTION,
       SE_EP_DESTRUCT_RECORD };
typedef struct {
    uint64_t record,object,info,base,token,refs;
} SeExceptionPtrControl64;
typedef struct {
    SeHeap*heap;SeCrt*crt;SeEhState64*eh;SeCpu*cpu;
    uint64_t generation;
    SeExceptionPtrControl64 controls[64];
} SeExceptionPtrs64;
static inline int se_ep_resolve64(SeCpu*c,SeExceptionPtrs64*s,uint64_t p,SeExceptionPtrControl64**out){
    if(!se_ptr(c,p,16,0))return c->error;
    uint64_t record=se_load(c,p,8),token=se_load(c,p+8,8);*out=NULL;
    if(!record&&!token)return SE_OK;
    if(!record||!token)return c->error=SE_TARGET;
    for(unsigned j=0;j<64;j++)if(s->controls[j].record==record&&s->controls[j].token==token&&s->controls[j].refs){
        *out=&s->controls[j];return SE_OK;
    }
    return c->error=SE_TARGET;
}
static inline void se_ep_put64(SeCpu*c,uint64_t p,const SeExceptionPtrControl64*e){
    se_store(c,p,e?e->record:0,8);se_store(c,p+8,e?e->token:0,8);
}
static inline int se_ep_release64(SeCpu*c,SeExceptionPtrs64*s,SeExceptionPtrControl64*e){
    if(!e)return SE_OK;
    if(e->refs>1){--e->refs;return SE_OK;}
    if(e->refs!=1)return c->error=SE_TARGET;
    if(se_eh_destruct_object64(c,e->object,e->info,e->base))return c->error;
    if(se_heap_free(c,s->heap,e->record))return c->error;
    memset(e,0,sizeof *e);return SE_OK;
}
/* Validate metadata before allocating or entering a guest constructor. */
static inline int se_ep_primary64(SeCpu*c,uint64_t object,uint64_t info,uint64_t base,SeCatchable64*ct){
    uint32_t attr=(uint32_t)se_load(c,info,4);if(c->error)return c->error;
    if(attr&~3u)return c->error=SE_TARGET;
    if(se_cxx_catchable64(c,base,info,0,ct))return c->error=c->error?c->error:SE_TARGET;
    if(ct->properties&~3u||!ct->size||ct->size>0x100000||ct->copy_rva<0)return c->error=SE_TARGET;
    if(!se_ptr(c,object,ct->size,0))return c->error;
    return SE_OK;
}
static inline int se_ep_clone_into64(SeCpu*c,uint64_t dst,uint64_t src,uint64_t base,const SeCatchable64*ct){
    if(!(ct->properties&SE_CXX_CT_SIMPLE)&&ct->copy_rva){
        uint64_t adjusted,rax;if(se_cxx_adjust_object64(c,src,ct,&adjusted))return c->error=c->error?c->error:SE_TARGET;
        ++se_eh_cleanup_depth64;
        int rc=se_eh_guest_call64(c,base+(uint32_t)ct->copy_rva,dst,adjusted,&rax);
        --se_eh_cleanup_depth64;
        return rc?c->error=c->error?c->error:rc:SE_OK;
    }
    uint8_t*from=se_ptr(c,src,ct->size,0),*to=se_ptr(c,dst,ct->size,1);
    if(!from||!to)return c->error;memmove(to,from,ct->size);return SE_OK;
}
static inline int se_ep_capture64(SeCpu*c,SeExceptionPtrs64*s,uint64_t dst,
        uint64_t object,uint64_t info,uint64_t base){
    SeExceptionPtrControl64*old=NULL;if(se_ep_resolve64(c,s,dst,&old))return c->error;
    SeCatchable64 ct;if(se_ep_primary64(c,object,info,base,&ct))return c->error;
    unsigned slot=0;while(slot<64&&s->controls[slot].record)slot++;
    if(slot==64||s->generation==UINT64_C(0x0000ffffffffffff))return c->error=SE_TARGET;
    uint64_t record=se_heap_malloc(c,s->crt,s->heap,0xa0+ct.size);
    if(c->error||!record)return c->error=c->error?c->error:SE_TARGET;
    uint64_t clone=record+0xa0;
    int rc=se_ep_clone_into64(c,clone,object,base,&ct);
    if(rc){SeCpu cleanup=*c;cleanup.error=0;se_heap_free(&cleanup,s->heap,record);c->regions=cleanup.regions;c->region_count=cleanup.region_count;return rc;}
    if(se_cxx_build_exception_record64(c,record,clone,info,base,0))return c->error;
    se_store(c,record+4,1,4); /* EXCEPTION_NONCONTINUABLE */
    SeExceptionPtrControl64 fresh={record,clone,info,base,UINT64_C(0x7eed000000000000)|++s->generation,1};
    if(se_ep_release64(c,s,old)){
        SeCpu cleanup=*c;cleanup.error=0;se_eh_destruct_object64(&cleanup,clone,info,base);se_heap_free(&cleanup,s->heap,record);
        c->regions=cleanup.regions;c->region_count=cleanup.region_count;return c->error;
    }
    s->controls[slot]=fresh;se_ep_put64(c,dst,&s->controls[slot]);return c->error;
}
static inline int se_exception_ptr_import64(SeCpu*c,SeExceptionPtrs64*s,unsigned op){
    if(c->error)return c->error;
    if(!s||s->cpu!=c||!s->heap||!s->crt||!s->eh||op>SE_EP_DESTRUCT_RECORD)return c->error=SE_TARGET;
    if(!se_ptr(c,c->r[4],8,0)||c->r[4]>UINT64_MAX-8)return c->error=c->error?c->error:SE_TARGET;
    uint64_t a=se_winarg(c,0),b=se_winarg(c,1),answer=0;
    int writes=op==SE_EP_CREATE||op==SE_EP_DESTROY||op==SE_EP_COPY||op==SE_EP_ASSIGN||op==SE_EP_SWAP||op==SE_EP_CURRENT||op==SE_EP_COPY_EXCEPTION;
    if(!se_ptr(c,a,op==SE_EP_DESTRUCT_RECORD?0x98:16,writes))return c->error;
    SeExceptionPtrControl64*x=NULL,*y=NULL;
    if(op!=SE_EP_CREATE&&op!=SE_EP_COPY&&op!=SE_EP_DESTRUCT_RECORD)
        if(se_ep_resolve64(c,s,a,&x))return c->error;
    switch(op){
    case SE_EP_CREATE:se_ep_put64(c,a,NULL);break;
    case SE_EP_DESTROY:if(se_ep_release64(c,s,x))return c->error;se_ep_put64(c,a,NULL);break;
    case SE_EP_COPY:case SE_EP_ASSIGN:
        if(se_ep_resolve64(c,s,b,&y))return c->error;
        if(a==b)return se_crt_return(c,0);
        if(y&&y->refs==UINT64_MAX)return c->error=SE_TARGET;
        if(y)++y->refs;
        if(op==SE_EP_ASSIGN&&se_ep_release64(c,s,x)){if(y)--y->refs;return c->error;}
        se_ep_put64(c,a,y);break;
    case SE_EP_COMPARE:if(se_ep_resolve64(c,s,b,&y))return c->error;answer=x==y;break;
    case SE_EP_TOBOOL:answer=x!=NULL;break;
    case SE_EP_SWAP:
        if(!se_ptr(c,b,16,1)||se_ep_resolve64(c,s,b,&y))return c->error;
        se_ep_put64(c,a,y);se_ep_put64(c,b,x);break;
    case SE_EP_CURRENT:{
        SeEhCatch64*active=se_eh_catch64;
        if(active&&active->cpu==c&&active->eh==s->eh&&!active->retired)
            if(se_ep_capture64(c,s,a,active->object,active->info,active->base))return c->error;
        break;}
    case SE_EP_COPY_EXCEPTION:
        if(se_ep_capture64(c,s,a,b,se_winarg(c,2),s->eh->image.image_base))return c->error;
        break;
    case SE_EP_RETHROW:{
        if(!x)return c->error=SE_TARGET; /* MSVC bad_exception fallback remains open */
        SeCatchable64 ct;if(se_ep_primary64(c,x->object,x->info,x->base,&ct))return c->error;
        uint64_t clone=se_heap_malloc(c,s->crt,s->heap,ct.size);
        if(c->error||!clone)return c->error=c->error?c->error:SE_TARGET;
        if(x->refs==UINT64_MAX){se_heap_free(c,s->heap,clone);return c->error=SE_TARGET;}
        ++x->refs;
        uint64_t info=x->info,base=x->base;
        int rc=se_ep_clone_into64(c,clone,x->object,base,&ct);
        if(!rc)rc=se_ep_release64(c,s,x);else --x->refs;
        if(!rc)rc=se_eh_throw_object64(c,s->eh,clone,info,base);
        SeCpu cleanup=*c;cleanup.error=0;se_heap_free(&cleanup,s->heap,clone);
        c->regions=cleanup.regions;c->region_count=cleanup.region_count;
        if(!rc&&cleanup.error)rc=c->error=cleanup.error;
        return rc?rc:se_eh_transfer64(c);
    }
    case SE_EP_DESTRUCT_RECORD:{
        if((uint32_t)se_load(c,a,4)!=SE_CXX_EXCEPTION_CODE||se_load(c,a+24,4)!=4||
           se_load(c,a+32,8)!=SE_CXX_EXCEPTION_MAGIC)return c->error=SE_TARGET;
        uint64_t obj=se_load(c,a+40,8),info=se_load(c,a+48,8),base=se_load(c,a+56,8);
        if(c->error||!obj||!info||!base)return c->error=c->error?c->error:SE_TARGET;
        for(SeEhCatch64*p=se_eh_catch64;p;p=p->previous)if(p->cpu==c&&p->object==obj)return c->error=SE_TARGET;
        for(unsigned j=0;j<64;j++)if(s->controls[j].object==obj)return c->error=SE_TARGET;
        if(se_eh_destruct_object64(c,obj,info,base))return c->error;break;
    }
    default:return c->error=SE_TARGET;
    }
    return c->error?c->error:se_crt_return(c,answer);
}
#endif
