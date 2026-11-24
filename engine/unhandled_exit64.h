/* Last-chance delivery at a validated guest thread base. No debugger/WER UI.
 * The registered guest filter runs before the explicit cooperative process
 * stop. Ordinary filter returns 0/1 terminate; -1 resumes a continuable raise
 * from the supplied CONTEXT. No destructor/atexit calls are invented here.
 * Unsupported context components (segments/x87/debug state) must not change.
 */
#ifndef SE64_UNHANDLED_EXIT64_H
#define SE64_UNHANDLED_EXIT64_H
#include "rtlunwindex64.h"
#include "crtexit64.h"

enum { SE_UNHANDLED_RAISE=1, SE_UNHANDLED_CXX=2, SE_UNHANDLED_EXIT_UNWIND=3 };
enum { SE_UNHANDLED_PROCESS_STOP=1, SE_UNHANDLED_RESUMED=2,
       SE_UNHANDLED_FILTER_STOP=3, SE_UNHANDLED_BAD_VERDICT=4,
       SE_UNHANDLED_NONCONTINUABLE=5, SE_UNHANDLED_CONTEXT_STOP=6 };
typedef struct {
    uint32_t code,flags;uint64_t address,filter,record,context;
    int32_t disposition;unsigned source,reason;
} SeUnhandledExit64;
typedef int (*SeUnhandledCall64)(SeCpu*,uint64_t,uint64_t,uint64_t*);
static __thread unsigned se_unhandled_active64;

static inline int se_unhandled_mutable_context_byte64(unsigned k){
    return (k>=SE_CTX64_MxCsr&&k<SE_CTX64_MxCsr+4)||
           (k>=SE_CTX64_EFlags&&k<SE_CTX64_EFlags+4)||
           (k>=SE_CTX64_Gpr&&k<SE_CTX64_Rip+8)||
           (k>=SE_CTX64_Xmm&&k<SE_CTX64_XmmEnd);
}
/* This endpoint is not an import and never pops a fabricated return slot.
 * It can be called only AFTER a successful full search/exit walk. */
static inline int se_unhandled_exit64(SeCpu*c,SeUnhandledException64*filter,
        SeCrtExit64*process,SeUnhandledExit64*report,unsigned source,
        uint64_t record,uint64_t context,uint64_t pointers,
        SeUnhandledCall64 call,int may_resume){
    if(c->error)return c->error;
    if(!filter||!report||source<1||source>3||se_unhandled_active64)return c->error=SE_TARGET;
    if(!se_ptr(c,record,0x98,0)||!se_ptr(c,context,SE_CTX64_SIZE,0)||
       !se_ptr(c,pointers,16,0))return c->error;
    if(se_u64(c,pointers)!=record||se_u64(c,pointers+8)!=context||
       se_u32(c,record+24)>15)return c->error=SE_TARGET;
    uint8_t before[SE_CTX64_SIZE];memcpy(before,se_ptr(c,context,sizeof before,0),sizeof before);
    SeUnhandledExit64 r={.code=se_u32(c,record),.flags=se_u32(c,record+4),
        .address=se_u64(c,record+16),.filter=filter->filter,.record=record,
        .context=context,.source=source,.disposition=SE_SEH_EXECUTE};
    if(c->error)return c->error;
    if(r.filter){
        if(!call)return c->error=SE_TARGET;
        uint64_t result=0;++se_unhandled_active64;
        int rc=call(c,r.filter,pointers,&result);--se_unhandled_active64;
        if(rc||c->error){r.reason=SE_UNHANDLED_FILTER_STOP;*report=r;return c->error?c->error:rc;}
        r.disposition=(int32_t)(uint32_t)result;
    }
    if(r.disposition<SE_SEH_RESUME||r.disposition>SE_SEH_EXECUTE){
        r.reason=SE_UNHANDLED_BAD_VERDICT;*report=r;return c->error=SE_TARGET;
    }
    if(r.disposition==SE_SEH_RESUME){
        if(!may_resume||(r.flags&SE_SEH_NONCONTINUABLE)){
            r.reason=SE_UNHANDLED_NONCONTINUABLE;*report=r;return c->error=SE_TARGET;
        }
        const uint8_t*after=se_ptr(c,context,sizeof before,0);if(!after)return c->error;
        for(unsigned k=0;k<sizeof before;k++)if(!se_unhandled_mutable_context_byte64(k)&&before[k]!=after[k]){
            r.reason=SE_UNHANDLED_CONTEXT_STOP;*report=r;return c->error=SE_TARGET;
        }
        SeContext64 x;
        if(se_rtlux_context_read64(c,context,&x))return c->error;
        if(se_u32(c,context+SE_CTX64_ContextFlags)!=SE_CTX64_FULL_AMD64||
           (x.mxcsr&~UINT32_C(0xffff))||!x.rip||!x.rsp||
           se_u64(c,pointers)!=record||se_u64(c,pointers+8)!=context){
            r.reason=SE_UNHANDLED_CONTEXT_STOP;*report=r;return c->error=SE_TARGET;
        }
        memcpy(c->r,x.r,sizeof c->r);memcpy(c->xmm,x.xmm,sizeof c->xmm);
        if(x.eflags!=(uint32_t)c->flags)c->defined_flags|=ARITH;
        c->rip=x.rip;c->r[4]=x.rsp;c->flags=x.eflags;c->mxcsr=x.mxcsr;
        r.reason=SE_UNHANDLED_RESUMED;*report=r;return SE_OK;
    }
    r.reason=SE_UNHANDLED_PROCESS_STOP;*report=r;
    fprintf(stderr,"se64_unhandled: source=%u code=0x%08x flags=0x%x address=0x%llx filter=0x%llx verdict=%d process_stop=1\n",
        source,r.code,r.flags,(unsigned long long)r.address,(unsigned long long)r.filter,r.disposition);
    if(process)return se_process_exit64(c,process,SE_EXIT_UNHANDLED,r.code);
    /* A direct embedder without a process registry still gets an explicit
       stop and the complete report, never a fake import return. */
    return c->error=SE_TARGET;
}
#endif
