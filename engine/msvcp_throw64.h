/* MSVCP140 x64 STL throw helpers, source/ABI profile in
 * msvcp-throw64-contracts.md. No DLL/game bytes: metadata describes this typed
 * module with ordinary MSVC x64 RTTI, ThrowInfo and 24-byte std::exception
 * objects. The EXCEPTION_DATA is {_What pointer, _DoFree byte}, NOT std::string.
 * Names match across modules; vftable slots are deleting dtor, then what().
 * Every catch/copy/cleanup enters the same active lifted dispatcher.
 * Bounded: 64 simultaneous thrown objects, messages <=65535 bytes, FH3 tables,
 * nested catch exceptions use the shared EH engine; cleanup throws and
 * throwing new-handler remain bounded stops.
 * No handler => SE_TARGET/SE_CXX_PLAN_NO_HANDLER (CRT terminate boundary).
 */
#ifndef SE64_MSVCP_THROW64_H
#define SE64_MSVCP_THROW64_H
#include "heap64.h"
#include "eh_glue64.h"
#include "rtdynamiccast64.h"
#define SE_STLTHROW64_BASE UINT64_C(0x7f40010000)
#define SE_STLTHROW64_THUNKS UINT64_C(0x7f41080000)
enum {SE_STLTHROW64_SIZE=0x4000,SE_STLTHROW64_MAX_MESSAGE=65535,
      SE_STLTHROW64_TYPES=7,SE_STLTHROW64_SLOTS=64,
      ST_EXCEPTION=0,ST_LOGIC,ST_LENGTH,ST_ALLOC,ST_RANGE,ST_INVALID,ST_FUNCTION};
typedef struct {
    uint8_t data[SE_STLTHROW64_SIZE];SeHeap*heap;SeCrt*crt;SeEhState64*eh;
    uint64_t used;unsigned last_status;
} SeStlThrow64;
static inline unsigned se_stl_type_off64(unsigned t){return 0x400+0x400*t;}
static inline uint64_t se_stl_addr64(unsigned off){return SE_STLTHROW64_BASE+off;}
static inline uint64_t se_stl_thunk64(unsigned t,unsigned op){return SE_STLTHROW64_THUNKS+16*(4*t+op);}
static inline uint32_t se_stl_rva64(uint64_t address){return (uint32_t)(address-SE_STLTHROW64_BASE);}
static inline void se_stl_put32_64(SeStlThrow64*s,unsigned off,uint32_t x){memcpy(s->data+off,&x,4);}
static inline void se_stl_put64_64(SeStlThrow64*s,unsigned off,uint64_t x){memcpy(s->data+off,&x,8);}
static inline unsigned se_stl_parent64(unsigned t){
    return (t==ST_LENGTH||t==ST_RANGE||t==ST_INVALID)?ST_LOGIC:ST_EXCEPTION;
}
static inline int se_stl_throw_index64(unsigned n){
    switch(n){case 0x2e:return ST_LENGTH;case 0x2f:return ST_ALLOC;
    case 0x36:return ST_RANGE;case 0x52:return ST_INVALID;case 0x60:return ST_FUNCTION;
    default:return -1;}
}
static inline int se_stl_throw_setup64(SeCpu*c,SeStlThrow64*s,SeHeap*h,SeCrt*crt,SeEhState64*eh){
    if(c->error)return c->error;
    memset(s,0,sizeof *s);s->heap=h;s->crt=crt;s->eh=eh;
    static const char*const names[]={".?AVexception@std@@",".?AVlogic_error@std@@",
        ".?AVlength_error@std@@",".?AVbad_alloc@std@@",".?AVout_of_range@std@@",
        ".?AVinvalid_argument@std@@",".?AVbad_function_call@std@@"};
    strcpy((char*)s->data+0x200,"Unknown exception");
    strcpy((char*)s->data+0x240,"bad allocation");
    strcpy((char*)s->data+0x280,"bad function call");
    se_stl_put64_64(s,0x100,SE_STLTHROW64_THUNKS+16*28); /* type_info dtor */
    for(unsigned t=0;t<SE_STLTHROW64_TYPES;t++){
        unsigned o=se_stl_type_off64(t),chain[3]={t,0,0},n=1;
        if(t!=ST_EXCEPTION){chain[n++]=se_stl_parent64(t);if(chain[1]!=ST_EXCEPTION)chain[n++]=ST_EXCEPTION;}
        se_stl_put64_64(s,o,se_stl_addr64(0x100));
        strcpy((char*)s->data+o+16,names[t]);
        /* CatchableType: props, TD RVA, PMD(0,-1,0), size 24, copy RVA. */
        se_stl_put32_64(s,o+0x64,o);se_stl_put32_64(s,o+0x6c,UINT32_MAX);
        se_stl_put32_64(s,o+0x74,24);
        se_stl_put32_64(s,o+0x78,se_stl_rva64(se_stl_thunk64(t,2)));
        se_stl_put32_64(s,o+0x80,n);
        for(unsigned k=0;k<n;k++)se_stl_put32_64(s,o+0x84+4*k,se_stl_type_off64(chain[k])+0x60);
        se_stl_put32_64(s,o+0xa4,se_stl_rva64(se_stl_thunk64(t,3)));
        se_stl_put32_64(s,o+0xac,o+0x80);
        /* RTTICompleteObjectLocator signature 1, offset/cdOffset 0, TD, CHD,self. */
        se_stl_put32_64(s,o+0xc0,1);se_stl_put32_64(s,o+0xcc,o);
        se_stl_put32_64(s,o+0xd0,o+0xe0);se_stl_put32_64(s,o+0xd4,o+0xc0);
        se_stl_put32_64(s,o+0xe8,n);se_stl_put32_64(s,o+0xec,o+0xf0);
        for(unsigned k=0;k<n;k++){
            unsigned b=o+0x100+28*k;
            se_stl_put32_64(s,o+0xf0+4*k,b);se_stl_put32_64(s,b,se_stl_type_off64(chain[k]));
            se_stl_put32_64(s,b+4,n-k-1);se_stl_put32_64(s,b+12,UINT32_MAX);
            se_stl_put32_64(s,b+20,64);se_stl_put32_64(s,b+24,se_stl_type_off64(chain[k])+0xe0);
        }
        se_stl_put64_64(s,o+0x178,se_stl_addr64(o+0xc0));
        se_stl_put64_64(s,o+0x180,se_stl_thunk64(t,0));
        se_stl_put64_64(s,o+0x188,se_stl_thunk64(t,1));
    }
    return se_heap_map(c,h,SE_STLTHROW64_BASE,sizeof s->data,s->data,0);
}
static inline int se_stl_message_length64(SeCpu*c,uint64_t msg,size_t*n){
    if(!msg)return c->error=SE_MEMORY;
    for(size_t k=0;k<=SE_STLTHROW64_MAX_MESSAGE;k++){
        if(msg>UINT64_MAX-k)return c->error=SE_MEMORY;
        unsigned ch=(unsigned)se_load(c,msg+k,1);if(c->error)return c->error;
        if(!ch){*n=k;return SE_OK;}
    }
    return c->error=SE_TARGET;
}
static inline uint64_t se_stl_clone64(SeCpu*c,SeStlThrow64*s,uint64_t msg,size_t n){
    uint64_t p=se_heap_malloc(c,s->crt,s->heap,n+1);if(c->error||!p)return 0;
    for(size_t k=0;k<=n;k++)se_store(c,p+k,se_load(c,msg+k,1),1);
    return p;
}
static inline int se_stl_destroy64(SeCpu*c,SeStlThrow64*s,uint64_t obj){
    if(!se_ptr(c,obj,24,1))return c->error;
    uint64_t msg=se_load(c,obj+8,8);unsigned owned=(unsigned)se_load(c,obj+16,1);
    if(owned>1)return c->error=SE_TARGET;
    if(owned){if(!msg)return c->error=SE_TARGET;
        if(se_heap_free(c,s->heap,msg))return c->error;
        se_store(c,obj+8,0,8);se_store(c,obj+16,0,1);
    }
    return c->error;
}
/* Internal ctor/dtor/what thunks occupy the existing MSVCP vthunk gate. */
static inline int se_stl_throw_virtual64(SeCpu*c,SeStlThrow64*s,uint64_t target,int*handled){
    *handled=0;
    if(target<SE_STLTHROW64_THUNKS||target>=SE_STLTHROW64_THUNKS+16*29||target&15)return SE_OK;
    *handled=1;if(c->error)return c->error;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;(void)ret;
    unsigned i=(unsigned)((target-SE_STLTHROW64_THUNKS)>>4),t=i/4,op=i%4;
    uint64_t obj=c->r[1],from=c->r[2];
    if(i==28){ /* type_info's vector deleting dtor is not an exported API */
        if(from)return c->error=SE_TARGET;return se_crt_return(c,obj);
    }
    if(!se_ptr(c,obj,24,op!=1))return c->error;
    uint64_t vt=se_load(c,obj,8);
    if(op==2){
        if(!se_ptr(c,from,24,0))return c->error;
        uint64_t msg=se_load(c,from+8,8);unsigned owned=(unsigned)se_load(c,from+16,1);
        if(owned>1)return c->error=SE_TARGET;
        if(owned){size_t n;if(se_stl_message_length64(c,msg,&n))return c->error;
            msg=se_stl_clone64(c,s,msg,n);if(c->error)return c->error;owned=msg!=0;
        }
        uint8_t*p=se_ptr(c,obj,24,1);if(!p)return c->error;
        memset(p,0,24);se_store(c,obj,se_stl_addr64(se_stl_type_off64(t)+0x180),8);
        se_store(c,obj+8,msg,8);se_store(c,obj+16,owned,1);
        return se_crt_return(c,obj);
    }
    if(vt!=se_stl_addr64(se_stl_type_off64(t)+0x180))return c->error=SE_TARGET;
    if(op==1){
        uint64_t msg=se_load(c,obj+8,8);
        if(t==ST_FUNCTION)msg=se_stl_addr64(0x280);
        else if(!msg)msg=se_stl_addr64(0x200);
        return se_crt_return(c,msg);
    }
    if(op==0&&(uint32_t)from)return c->error=SE_TARGET; /* deleting form outside the throw profile */
    if(se_stl_destroy64(c,s,obj))return c->error;
    /* Nondeleting destructor finishes as std::exception::~exception. */
    se_store(c,obj,se_stl_addr64(se_stl_type_off64(ST_EXCEPTION)+0x180),8);
    return se_crt_return(c,obj);
}
/* The original __RTDynamicCast route used a pinned main-image base. These
 * exact seven vftables belong to this typed module; all other objects retain
 * the existing main-image implementation and its explicit-stop profile. */
static inline int se_stl_rtdynamiccast_import64(SeCpu*c){
    if(c->error)return c->error;
    if(c->r[1]){
        SeCpu probe=*c;uint64_t vt=se_load(&probe,c->r[1],8);
        if(!probe.error)for(unsigned t=0;t<SE_STLTHROW64_TYPES;t++)
            if(vt==se_stl_addr64(se_stl_type_off64(t)+0x180))
                return se_rtdynamiccast_import64(c,SE_STLTHROW64_BASE);
    }
    return se_rtdynamiccast_image64(c);
}
/* mp_export hook. It receives the real import context, so no synthetic guest
 * call/return slot or temporary register rewrite is used to begin the throw. */
static inline int se_stl_throw_export64(SeCpu*c,void*context,unsigned n){
    SeStlThrow64*s=context;int type=se_stl_throw_index64(n);
    if(c->error)return c->error;
    if(!s||!s->eh||type<0||se_eh_unwind_depth64||se_eh_cleanup_depth64||
       (se_eh_catch64&&se_eh_catch64->cpu==c&&
        (se_eh_catch64->eh!=s->eh||!se_eh_catch64->link.target)))return c->error=SE_TARGET;
    SeContext64 at;if(se_eh_throw_context64(c,&at))return c->error;
    size_t len=0;uint64_t source=c->r[1];
    int has_message=type==ST_LENGTH||type==ST_RANGE||type==ST_INVALID;
    if(has_message&&se_stl_message_length64(c,source,&len))return c->error;
    unsigned slot=0;while(slot<64&&(s->used&(UINT64_C(1)<<slot)))slot++;
    if(slot==64)return c->error=SE_TARGET;
    uint64_t obj=se_stl_addr64(0x3000+32*slot);
    uint64_t info=se_stl_addr64(se_stl_type_off64((unsigned)type)+0xa0);
    /* Search first. A terminate/bad-table stop precedes allocation or frame writes. */
    SeCpu probe=*c;SeCxxPlan64 plan;
    SeCxxCatchFrame64 parents[64];unsigned np=0;
    for(SeEhCatch64*p=se_eh_catch64;p;p=p->previous)if(p->cpu==c){
        if(np==64)return c->error=SE_TARGET;parents[np++]=p->link;
    }
    int rc=se_cxx_plan_frames_bases64(&probe,&s->eh->image,&s->eh->handlers,&at,obj,info,SE_STLTHROW64_BASE,parents,np,&plan);
    s->last_status=plan.status;
    if(rc)return c->error=probe.error?probe.error:SE_TARGET;
    uint64_t msg=0;unsigned owned=0;
    if(has_message){msg=se_stl_clone64(c,s,source,len);if(c->error)return c->error;owned=msg!=0;}
    else if(type==ST_ALLOC)msg=se_stl_addr64(0x240);
    s->used|=UINT64_C(1)<<slot;
    uint8_t*p=se_ptr(c,obj,24,1);if(!p)return c->error;
    memset(p,0,24);se_store(c,obj,se_stl_addr64(se_stl_type_off64((unsigned)type)+0x180),8);
    se_store(c,obj+8,msg,8);se_store(c,obj+16,owned,1);
    rc=se_eh_throw_object64(c,s->eh,obj,info,SE_STLTHROW64_BASE);
    s->last_status=se_eh_last_plan_status64;
    /* Retire this bridge-owned exception storage even on a bounded stop.
     * Preserve the stop context; only the private exception/message is freed. */
    SeCpu cleanup=*c;cleanup.error=0;
    se_stl_destroy64(&cleanup,s,obj);s->used&=~(UINT64_C(1)<<slot);
    c->regions=cleanup.regions;c->region_count=cleanup.region_count;
    if(!rc&&cleanup.error)rc=c->error=cleanup.error;
    return rc?rc:se_eh_transfer64(c);
}
#endif
