/* Typed Win64 VCRUNTIME type_info / std::exception helper imports, independent
 * implementation. RTTI layout is the MSVC x64 TypeDescriptor used by
 * rtdynamiccast64.h: vftable +0, spare +8, static decorated name +16 (a
 * ".?..." string, image-relative COL points at it). __std_type_info_name
 * returns that static name unchanged; names that do not start with '.' stop
 * (the heap-name/undecoration path allocates and is not modelled), so
 * __std_type_info_destroy_list only accepts an empty node list (this header
 * never enqueues). __std_type_info_compare: identical descriptors compare 0,
 * otherwise the strcmp order of the decorated names (-1/1). __std_exception_
 * {data} is {const char* what +0; uint8 doFree +8}: copy transfers the static
 * message pointer (doFree==0); an owned (doFree==1) message would need a guest
 * heap clone/deallocation and stops. __std_exception_destroy with doFree==0 is
 * the documented no-op. ?uncaught_exception@std (MSVCP140, modelled here with
 * the CRT/EH shims because its body is VCRUNTIME140 __uncaught_exceptions)
 * returns false: no guest throw can be in flight. round21:se64-glm-crtexit,
 * uncaught_exception round21:se64-glm-sjlj */
#ifndef SE64_VCRUNTIME64_H
#define SE64_VCRUNTIME64_H
#include "runtime.h"
#include "abi.h"
#include "crt.h"
#include "heap64.h"
static inline int se_rtti_name64(SeCpu*c,uint64_t descriptor,uint64_t*name){
    if(!se_ptr(c,descriptor+16,1,0))return c->error=SE_MEMORY;
    *name=descriptor+16;return c->error;
}
static inline int se_rtti_strcmp64(SeCpu*c,uint64_t a,uint64_t b,int*order){
    for(unsigned i=0;i<4096;++i){
        if(++c->steps>c->step_limit)return c->error=SE_STEPS;
        unsigned x=(unsigned)se_load(c,a+i,1),y=(unsigned)se_load(c,b+i,1);if(c->error)return c->error;
        if(x!=y){*order=x<y?-1:1;return 0;}
        if(!x){*order=0;return 0;}
    }
    return c->error=SE_TARGET; /* unterminated decorated name */
}
/* size_t __stdcall __std_type_info_name(__type_info_node* node, type_info* type):
 * node is a one-pointer header ({ void* next } at +0) used only by the heap
 * path; the static-name profile leaves it untouched. */
static inline int se__std_type_info_name_import64(SeCpu*c){
    if(c->error)return c->error;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
    uint64_t node=se_winarg(c,0),type=se_winarg(c,1);
    if(!type)return c->error=SE_TARGET; /* NULL type_info is outside the profile */
    if(!se_ptr(c,node,8,0))return c->error=SE_MEMORY;
    uint8_t first=(uint8_t)se_load(c,type+16,1);if(c->error)return c->error;
    if(first!='.')return c->error=SE_TARGET; /* heap-name/undecorated path: open */
    return se_crt_return(c,type+16);
}
static inline int se__std_type_info_compare_import64(SeCpu*c){
    if(c->error)return c->error;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
    uint64_t lhs=se_winarg(c,0),rhs=se_winarg(c,1);
    if(!lhs||!rhs)return c->error=SE_TARGET;
    if(lhs==rhs)return se_crt_return(c,0);
    int order=0;if(se_rtti_strcmp64(c,lhs+16,rhs+16,&order))return c->error;
    return se_crt_return(c,(uint64_t)(int64_t)order);
}
static inline int se__std_type_info_destroy_list_import64(SeCpu*c){
    if(c->error)return c->error;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
    uint64_t node=se_winarg(c,0);
    if(!se_ptr(c,node,8,0))return c->error=SE_MEMORY;
    uint64_t next=se_load(c,node,8);if(c->error)return c->error;
    if(next)return c->error=SE_TARGET; /* non-empty heap list: never created here */
    return se_crt_return(c,0);
}
/* __std_exception_data { const char* _What; bool _DoFree; } at +0/+8. Copy
 * follows the vcruntime source: a static (doFree==0) message transfers the
 * pointer with doFree=0; an owned (doFree==1) message is cloned with malloc
 * (strlen+1 bytes) on the process heap model (heap64.h) and the copy owns it.
 * malloc failure leaves {NULL,0} (std::exception copy is noexcept), matching
 * the no-new-handler behaviour of se_heap_malloc. __std_exception_destroy
 * frees an owned message and clears both fields; doFree==0 stays the
 * documented no-op. round21:se64-glm-bsearch */
static inline int se__std_exception_copy_import64(SeCpu*c,SeCrt*crt,SeHeap*heap){
    if(c->error)return c->error;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
    uint64_t from=se_winarg(c,0),to=se_winarg(c,1);
    if(!se_ptr(c,from,9,0)||!se_ptr(c,to,9,1))return c->error=SE_MEMORY;
    uint64_t what=se_load(c,from,8);uint8_t do_free=(uint8_t)se_load(c,from+8,1);if(c->error)return c->error;
    if(!do_free){
        if(what&&!se_ptr(c,what,1,0))return c->error=SE_MEMORY;
        se_store(c,to,what,8);se_store(c,to+8,0,1);if(c->error)return c->error;
        return se_crt_return(c,0);
    }
    if(!what)return c->error=SE_TARGET; /* owned but empty message: outside the source profile */
    size_t length=0;
    for(;;++length){
        if(++c->steps>c->step_limit)return c->error=SE_STEPS;
        if(!se_load(c,what+length,1))break;if(c->error)return c->error;
    }
    uint64_t block=se_heap_malloc(c,crt,heap,length+1);if(c->error)return c->error;
    if(!block){se_store(c,to,0,8);se_store(c,to+8,0,1);return se_crt_return(c,0);} /* malloc failed: no message */
    for(size_t i=0;i<=length;++i){uint8_t byte=(uint8_t)se_load(c,what+i,1);if(c->error)return c->error;se_store(c,block+i,byte,1);}
    if(c->error)return c->error;
    se_store(c,to,block,8);se_store(c,to+8,1,1);if(c->error)return c->error;
    return se_crt_return(c,0);
}
/* bool ?uncaught_exception@std@@YA_NXZ: the MSVCP140 export is the literal
 * transcription of the STL declaration (Microsoft STL <exception>: "bool
 * __cdecl uncaught_exception() throw()" implemented as
 * "__uncaught_exceptions() != 0"). The count is nonzero only between a C++
 * throw and its matching catch, and no guest call can sit inside that window
 * here: every guest throw is the explicit _CxxThrowException stop and
 * unwinding/catch is not modelled, so the exact answer for every reachable
 * call is false. Zero arguments and no guest memory access; the bool is
 * returned in AL with RAX fully zeroed (the native DLL only writes AL, guest
 * callers test AL only). round21:se64-glm-sjlj */
static inline int se_uncaught_exception_import64(SeCpu*c){
    if(c->error)return c->error;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error; /* return slot must be readable */
    (void)ret;
    return se_crt_return(c,0);
}
static inline int se__std_exception_destroy_import64(SeCpu*c,SeHeap*heap){
    if(c->error)return c->error;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
    uint64_t data=se_winarg(c,0);
    if(!se_ptr(c,data,9,0))return c->error=SE_MEMORY;
    uint64_t what=se_load(c,data,8);uint8_t do_free=(uint8_t)se_load(c,data+8,1);if(c->error)return c->error;
    if(do_free){
        if(!what)return c->error=SE_TARGET; /* owned but empty message: outside the source profile */
        if(se_heap_free(c,heap,what))return c->error; /* not a live heap block */
        se_store(c,data,0,8);se_store(c,data+8,0,1);if(c->error)return c->error;
    }
    return se_crt_return(c,0);
}
#endif
