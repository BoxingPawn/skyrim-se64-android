/*
 * SEH runtime import thunks on top of seh64.h table unwind (KERNEL32
 * RtlCaptureContext/RtlLookupFunctionEntry/RtlVirtualUnwind/
 * RtlCaptureStackBackTrace/UnhandledExceptionFilter/SetUnhandledExceptionFilter
 * and VCRUNTIME140 __C_specific_handler).
 *
 * Scope-table evaluation is a pure decision function: __C_specific_handler
 * never runs guest code itself, it reports which filter/termination handler
 * must run next through a root-provided callback (SeSehFilterCall64) that owns
 * the lifted-code dispatcher, matching the cxx_eh64 funclet policy.
 *
 * Declared profile / explicit stops:
 *  - Rtl* functions do not document LastError: it is left unchanged.
 *  - RtlLookupFunctionEntry: only the static PE exception directory in the
 *    passed static images; UNWIND_HISTORY_TABLE is an optional acceleration
 *    hint and is left untouched. Dynamic function tables are not registered.
 *  - RtlVirtualUnwind: HandlerType in {0,UNW_FLAG_EHANDLER,UNW_FLAG_UHANDLER};
 *    a requested handler absent from UNWIND_INFO returns NULL; optional
 *    ContextPointers receives guest addresses of restored register slots; only the fields Windows
 *    updates are written back (Rip/Rsp/nonvolatile GPR/XMM6-15).
 *  - RtlCaptureStackBackTrace: BackTraceHash stops (the algorithm is not
 *    documented); skip+capture is bounded to 128 frames; repeated RIPs are
 *    legitimate (recursive guests) and only a step whose RSP does not advance
 *    strictly upward stops the walk.
 *  - RtlCaptureContext: CONTEXT_FULL (0x10000b) AMD64 layout; the x87 area of
 *    XSAVE_AREA is left untouched (SeCpu carries no x87 state) and only
 *    CONTEXT->MxCsr (not the XSAVE_AREA copy) is stored.
 *  - UnhandledExceptionFilter: no debugger and no WER logging sink; without a
 *    registered filter it returns EXCEPTION_EXECUTE_HANDLER. With a filter it
 *    it is entered through se_crt_callback; CONTINUE_SEARCH uses the default
 *    EXECUTE_HANDLER policy, while RESUME/EXECUTE pass through. Results
 *    outside {-1,0,1} stop. The EH adapter preserves callback CPU temporaries.
 *  - __C_specific_handler: SCOPE_TABLE = {ULONG Count; SCOPE_RECORD[]
 *    (16 bytes: BeginAddress, EndAddress, HandlerAddress, JumpTarget) starting
 *    at +4}, all RVAs. JumpTarget!=0 marks an __except scope (HandlerAddress
 *    is the filter funclet or the constant 1 = EXCEPTION_EXECUTE_HANDLER,
 *    JumpTarget the resume target); JumpTarget==0 marks a __finally
 *    (HandlerAddress is the termination funclet). Search phase: finallys are
 *    passed by and except filters are evaluated; unwind phase: finallys run
 *    through the owner callback (RCX=TRUE (AbnormalTermination), RDX=EstablisherFrame,
 *    abnormal termination - the original funclets read the frame from RDX) and
 *    an __except only stops the unwind on TARGET_UNWIND when its JumpTarget
 *    equals DISPATCHER_CONTEXT->TargetIp (+0x20). Scope count is bounded
 *    (1024); STACK_INVALID records stop. Collided resumptions retain ScopeIndex. NESTED_CALL is
 *    informational and ignored. ScopeIndex (DispatcherContext+0x48) advances
 *    past every scope that acted, so a nested exception resumes scanning
 *    after it (updated before a termination funclet runs, as Windows does).
 *    Layout and semantics verified against the original SkyrimSE.exe: its 10
 *    __C_specific_handler frames' scope records decode with records at +4,
 *    JumpTarget==0 finallys and HandlerAddress==1 filters, every decoded
 *    funclet/filter/jump RVA landing in .text (see check_eh_origimage64.c).
 */
#ifndef SE64_SEH_RUNTIME64_H
#define SE64_SEH_RUNTIME64_H
#include "seh64.h"
#include "crt.h"

/* Documented AMD64 CONTEXT layout (winnt.h transcription, 0x4d0 bytes total).
 * SeCpu r[] order rax..r15 matches the CONTEXT Rax..R15 field order. */
/* winnt.h AMD64 CONTEXT selector order: SegCs 0x38, SegDs 0x3a, SegEs 0x3c,
 * SegFs 0x3e, SegGs 0x40, SegSs 0x42 (two bytes each, before EFlags). */
enum {
    SE_CTX64_ContextFlags=0x30, SE_CTX64_MxCsr=0x34,
    SE_CTX64_SegCs=0x38, SE_CTX64_SegDs=0x3a, SE_CTX64_SegEs=0x3c,
    SE_CTX64_SegFs=0x3e, SE_CTX64_SegGs=0x40, SE_CTX64_SegSs=0x42,
    SE_CTX64_EFlags=0x44,
    SE_CTX64_Gpr=0x78, SE_CTX64_Rsp=0x98, SE_CTX64_Rip=0xf8,
    SE_CTX64_Xsave=0x100, SE_CTX64_Xmm=0x1a0, SE_CTX64_XmmEnd=0x2a0,
    SE_CTX64_SIZE=0x4d0,
    SE_CTX64_FULL_AMD64=0x10000b,
    SE_SEG64_CS=0x33, SE_SEG64_SS=0x2b, SE_SEG64_DS=0x2b,
    SE_SEG64_ES=0x2b, SE_SEG64_FS=0x53, SE_SEG64_GS=0x2b
};
/* Documented EXCEPTION_RECORD64 / DISPATCHER_CONTEXT offsets (TargetIp sits
 * between EstablisherPc and ContextRecord and is required for TARGET_UNWIND). */
enum {
    SE_EXR64_Flags=0x04,
    SE_DC64_ControlPc=0x00, SE_DC64_ImageBase=0x08, SE_DC64_FunctionEntry=0x10,
    SE_DC64_EstablisherPc=0x18, SE_DC64_TargetIp=0x20, SE_DC64_Context=0x28,
    SE_DC64_LanguageHandler=0x30, SE_DC64_HandlerData=0x38,
    SE_DC64_HistoryTable=0x40, SE_DC64_ScopeIndex=0x48
};
enum { /* EXCEPTION_DISPOSITION */
    SE_SEH_CONTINUE_EXECUTION=0, SE_SEH_CONTINUE_SEARCH=1,
    SE_SEH_NESTED_EXCEPTION=2, SE_SEH_COLLIDED_UNWIND=3, SE_SEH_EXECUTE_HANDLER=4,
    SE_SEH_RUN_FINALLY=5 /* decision-struct tag only, never a return value */
};
enum { /* EXCEPTION_RECORD->ExceptionFlags bits */
    SE_SEH_NONCONTINUABLE=0x1, SE_SEH_UNWINDING=0x2, SE_SEH_EXIT_UNWIND=0x4,
    SE_SEH_STACK_INVALID=0x8, SE_SEH_NESTED_CALL=0x10,
    SE_SEH_TARGET_UNWIND=0x20, SE_SEH_FLAG_COLLIDED_UNWIND=0x40
};
enum { SE_SEH_EXECUTE=1, SE_SEH_CONTINUE=0, SE_SEH_RESUME=-1,
       SE_SEH_MAX_SCOPE=1024, SE_SEH_BACKTRACE_MAX=128 };

/* RtlCaptureContext(PCONTEXT): void. Captures CONTROL/INTEGER/FLOATING_POINT:
 * Rip is the return address of the call, Rsp the value after it is popped,
 * Rcx holds the CONTEXT pointer itself, and the standard user-mode selectors
 * are stored as constants (as the original does for CS/SS/DS/ES/FS/GS). */
static inline int se_seh_capture_context_import64(SeCpu *c){
    if(c->error)return c->error;
    uint64_t ctx=se_winarg(c,0);
    if(c->error)return c->error;
    if(!ctx||!se_ptr(c,ctx,SE_CTX64_XmmEnd,1))return c->error?c->error:(c->error=SE_MEMORY);
    uint64_t ret=se_load(c,c->r[4],8),rsp=c->r[4]+8;
    if(c->error)return c->error;
    se_store(c,ctx+SE_CTX64_ContextFlags,(uint32_t)SE_CTX64_FULL_AMD64,4);
    se_store(c,ctx+SE_CTX64_MxCsr,c->mxcsr,4);
    se_store(c,ctx+SE_CTX64_SegCs,SE_SEG64_CS,2);
    se_store(c,ctx+SE_CTX64_SegSs,SE_SEG64_SS,2);
    se_store(c,ctx+SE_CTX64_SegDs,SE_SEG64_DS,2);
    se_store(c,ctx+SE_CTX64_SegEs,SE_SEG64_ES,2);
    se_store(c,ctx+SE_CTX64_SegFs,SE_SEG64_FS,2);
    se_store(c,ctx+SE_CTX64_SegGs,SE_SEG64_GS,2);
    se_store(c,ctx+SE_CTX64_EFlags,(uint32_t)c->flags,4);
    for(unsigned k=0;k<16;++k)
        se_store(c,ctx+SE_CTX64_Gpr+8*k,k==1?ctx:(k==4?rsp:c->r[k]),8);
    se_store(c,ctx+SE_CTX64_Rip,ret,8);
    uint8_t *p=se_ptr(c,ctx+SE_CTX64_Xmm,16*16,1);
    if(!p)return c->error;
    memcpy(p,c->xmm,16*16);
    return se_crt_return(c,0);
}

/* RtlLookupFunctionEntry(ControlPc,&ImageBase,HistoryTable): PRUNTIME_FUNCTION.
 * Legacy single-directory helper: on a miss ImageBase is untouched because
 * SeUnwindImage64 has no loaded-module extent. The driver uses the module
 * helper below, which supplies ImageBase on leaf and outside-module misses.
 * The returned pointer addresses the matching guest .pdata entry. */
static inline int se_seh_lookup_function_entry_import64(SeCpu *c,const SeUnwindImage64 *img){
    if(c->error)return c->error;
    if(!img)return c->error=SE_TARGET;
    uint64_t pc=se_winarg(c,0),base_out=se_winarg(c,1),history=se_winarg(c,2);
    if(c->error)return c->error;
    (void)history;
    if(!base_out||!se_ptr(c,base_out,8,1)||!se_ptr(c,c->r[4],8,0))
        return c->error?c->error:(c->error=SE_MEMORY);
    SeRuntimeFunction64 f;uint64_t base,entry=0;
    int rc=se_rtl_lookup_function_entry_at64(c,img,pc,&f,&base,&entry);
    if(rc==SE_UNWIND_OK){
        se_store(c,base_out,base,8);
        return se_crt_return(c,entry);
    }
    if(rc==SE_UNWIND_NOT_FOUND){
        return se_crt_return(c,0);
    }
    return c->error?c->error:(c->error=SE_TARGET);
}

/* Process-wide static lookup. ImageBase is the containing loaded module even
 * for a leaf/gap (NULL entry), or zero when no module contains ControlPc.
 * HistoryTable is a cache hint, never a source of dynamic registrations.
 * All output and import-return addresses are preflighted before any writes. */
static inline int se_seh_lookup_function_entry_modules_import64(SeCpu*c,
        const SeUnwindModule64*modules,size_t count){
    if(c->error)return c->error;
    if((count&&!modules)||count>1024)return c->error=SE_TARGET;
    uint64_t pc=se_winarg(c,0),out=se_winarg(c,1);
    if(!out||!se_ptr(c,out,8,1)||!se_ptr(c,c->r[4],8,0))
        return c->error?c->error:(c->error=SE_MEMORY);
    const SeUnwindModule64*found=NULL;
    for(size_t k=0;k<count;k++){
        const SeUnwindModule64*m=&modules[k];
        if(!m->size||m->size>UINT64_MAX-m->image.image_base||
           (uint64_t)m->image.exception_rva+m->image.exception_size>m->size)
            return c->error=SE_TARGET;
        if(pc>=m->image.image_base&&pc-m->image.image_base<m->size){
            if(found)return c->error=SE_TARGET; /* ambiguous loaded ranges */
            found=m;
        }
    }
    uint64_t base=found?found->image.image_base:0,entry=0;
    if(found){
        SeRuntimeFunction64 f;
        int rc=se_rtl_lookup_function_entry_at64(c,&found->image,pc,&f,&base,&entry);
        if(rc!=SE_UNWIND_OK&&rc!=SE_UNWIND_NOT_FOUND)
            return c->error?c->error:(c->error=SE_TARGET);
    }
    se_store(c,out,base,8);
    return se_crt_return(c,entry);
}

/* RtlVirtualUnwind returns a matching language handler, or NULL. HandlerType
 * zero never returns the continuation PC; that PC is in ContextRecord->Rip.
 * Missing handler flags and PCs in prologues/epilogues are successful NULL
 * results. Every guest output is preflighted before any write. */
static inline int se_seh_virtual_unwind_import64(SeCpu *c){
    if(c->error)return c->error;
    uint32_t ht=(uint32_t)se_winarg(c,0);
    uint64_t base=se_winarg(c,1),control=se_winarg(c,2),entry=se_winarg(c,3);
    uint64_t ctx=se_winarg(c,4),hd=se_winarg(c,5),ef=se_winarg(c,6),cp=se_winarg(c,7);
    if(c->error)return c->error;if(ht&~3u)return c->error=SE_TARGET;
    if(!ctx||!se_ptr(c,ctx,SE_CTX64_XmmEnd,1))return c->error?c->error:(c->error=SE_MEMORY);
    if(hd&&!se_ptr(c,hd,8,1))return c->error;
    if(ef&&!se_ptr(c,ef,8,1))return c->error;
    if(cp&&!se_ptr(c,cp,sizeof(SeUnwindPointers64),1))return c->error;
    if(!se_ptr(c,c->r[4],8,0)||c->r[4]>UINT64_MAX-8)return c->error?c->error:(c->error=SE_TARGET);
    SeContext64 x;memset(&x,0,sizeof x);
    for(unsigned k=0;k<16;k++)x.r[k]=se_load(c,ctx+SE_CTX64_Gpr+8*k,8);
    x.rsp=x.r[4];x.rip=control;x.mxcsr=(uint32_t)se_load(c,ctx+SE_CTX64_MxCsr,4);
    memcpy(x.xmm,se_ptr(c,ctx+SE_CTX64_Xmm,256,0),256);
    SeUnwindPointers64 loc;memset(&loc,0,sizeof loc);
    uint64_t est=x.rsp,hdata=0,handler=0;
    if(!entry){if(x.rsp>UINT64_MAX-8)return c->error=SE_TARGET;
        x.rip=se_u64(c,x.rsp);if(c->error)return c->error;x.rsp+=8;x.r[4]=x.rsp;
    }else{
        if(!se_ptr(c,entry,12,0))return c->error;
        SeRuntimeFunction64 f={se_u32(c,entry),se_u32(c,entry+4),se_u32(c,entry+8)};
        SeUnwindImage64 image={base,0,0};
        int rc=se_unwind_codes_ex64(c,&image,f,control,&x,&est,&hdata,&handler,cp?&loc:NULL);
        if(rc)return c->error?c->error:(c->error=SE_TARGET);
        int fl=se_unwind_final_handler_flags64(c,base,f);
        if(fl<0)return c->error?c->error:(c->error=SE_TARGET);
        if(!(ht&(unsigned)fl)){handler=0;hdata=0;}
    }
    se_store(c,ctx+SE_CTX64_Rip,x.rip,8);se_store(c,ctx+SE_CTX64_Rsp,x.rsp,8);
    for(unsigned k=0;k<16;k++)if(se_unwind_nv64(k))se_store(c,ctx+SE_CTX64_Gpr+8*k,x.r[k],8);
    memcpy(se_ptr(c,ctx+SE_CTX64_Xmm+96,160,1),x.xmm+6,160);
    if(cp)for(unsigned k=0;k<16;k++){
        if(loc.floating[k])se_store(c,cp+8*k,loc.floating[k],8);
        if(loc.integer[k])se_store(c,cp+128+8*k,loc.integer[k],8);
    }
    if(ef)se_store(c,ef,est,8);if(hd)se_store(c,hd,handler?hdata:0,8);
    return se_crt_return(c,handler);
}

/* RtlCaptureStackBackTrace(FramesToSkip,FramesToCapture,BackTrace,BackTraceHash): USHORT.
 * Frame 0 is the caller of this import; deeper frames go through
 * RtlVirtualUnwind with the leaf fallback for PCs outside the table. Frames are
 * buffered host-side and only committed once the walk succeeded, so a stop
 * leaves guest memory unchanged. */
static inline int se_seh_capture_stack_back_trace_import64(SeCpu *c,const SeUnwindImage64 *img){
    if(c->error)return c->error;
    if(!img)return c->error=SE_TARGET;
    uint32_t skip=(uint32_t)se_winarg(c,0),take=(uint32_t)se_winarg(c,1);
    uint64_t array=se_winarg(c,2),hash=se_winarg(c,3);
    if(c->error)return c->error;
    if(hash)return c->error=SE_TARGET; /* hash algorithm not documented */
    if((uint64_t)skip+(uint64_t)take>SE_SEH_BACKTRACE_MAX)return c->error=SE_TARGET;
    if(!take)return se_crt_return(c,0); /* nothing to capture: no walk, as on Windows */
    if(!array||!se_ptr(c,array,(size_t)take*8,1))return c->error?c->error:(c->error=SE_MEMORY);
    SeContext64 x;
    memset(&x,0,sizeof x);
    memcpy(x.r,c->r,sizeof x.r);memcpy(x.xmm,c->xmm,sizeof x.xmm);x.mxcsr=c->mxcsr;
    x.rsp=c->r[4]+8;
    x.rip=se_load(c,c->r[4],8); /* the caller's return address is frame 0 */
    if(c->error)return c->error;
    uint64_t walked[SE_SEH_BACKTRACE_MAX];
    unsigned n=0,captured=0;
    while(x.rip&&n<SE_SEH_BACKTRACE_MAX){
        walked[n++]=x.rip;
        if(n>skip&&captured<take){++captured;} /* mark slot: written below from walked[] */
        uint64_t prev_rsp=x.rsp;
        SeUnwindResult64 u;
        int rc=se_rtl_virtual_unwind64(c,img,x.rip,&x,&u);
        if(rc==SE_UNWIND_NOT_FOUND){ /* leaf: return address at RSP */
            uint64_t next=se_load(c,x.rsp,8);
            if(c->error)return c->error;
            x.rsp+=8;x.rip=next;
        }else if(rc)return c->error?c->error:(c->error=SE_TARGET);
        /* A repeated RIP is legitimate (recursion re-enters the same caller);
         * a step that fails to move RSP strictly upward is a broken chain. */
        if(x.rip&&x.rsp<=prev_rsp)return c->error=SE_TARGET;
        if(captured==take&&take)break;
    }
    for(unsigned k=0;k<captured;++k)se_store(c,array+(uint64_t)k*8,walked[skip+k],8);
    return se_crt_return(c,captured);
}

/* SetUnhandledExceptionFilter/UnhandledExceptionFilter pair: the registered
 * top-level filter is process state owned by the embedding platform. */
typedef struct { uint64_t filter; } SeUnhandledException64;

static inline int se_seh_set_unhandled_filter_import64(SeCpu *c,SeUnhandledException64 *s){
    if(c->error)return c->error;
    if(!s)return c->error=SE_TARGET;
    uint64_t filter=se_winarg(c,0);
    if(c->error)return c->error;
    if(!se_ptr(c,c->r[4],8,0))return c->error;
    uint64_t old=s->filter;
    s->filter=filter;
    return se_crt_return(c,old);
}

/* UnhandledExceptionFilter(ExceptionInfo): LONG. No debugger is attached and
 * there is no WER/log sink in this runtime, so without a filter the declared
 * profile is EXCEPTION_EXECUTE_HANDLER. A registered filter is entered with
 * RCX=ExceptionInfo. CONTINUE_SEARCH falls back to the default no-debugger
 * EXECUTE_HANDLER policy; RESUME/EXECUTE pass through. */
static inline int se_seh_unhandled_exception_filter_import64(SeCpu *c,SeUnhandledException64 *s){
    if(c->error)return c->error;
    if(!s)return c->error=SE_TARGET;
    uint64_t info=se_winarg(c,0);
    if(c->error)return c->error;
    if(!se_ptr(c,c->r[4],8,0))return c->error;
    if(!s->filter)return se_crt_return(c,SE_SEH_EXECUTE); /* EXCEPTION_EXECUTE_HANDLER */
    if(!c->dispatch)return c->error=SE_TARGET;
    c->r[1]=info;
    if(se_crt_callback(c,s->filter))return c->error;
    int64_t result=(int64_t)(int32_t)c->r[0];
    if(result<SE_SEH_RESUME||result>SE_SEH_EXECUTE)return c->error=SE_TARGET;
    return se_crt_return(c,result==SE_SEH_CONTINUE?SE_SEH_EXECUTE:(uint32_t)c->r[0]);
}

/* Root-provided guest funclet invocation for __C_specific_handler: the owner
 * enters a lifted filter or termination funclet with the marshalled RCX/RDX
 * (filters: RCX=EXCEPTION_POINTERS, RDX=EstablisherFrame; finallys:
 * RCX=TRUE, RDX=EstablisherFrame, abnormal termination) and
 * reports its LONG result. Returning nonzero stops the import. */
typedef int (*SeSehFuncletCall64)(SeCpu *c,uint64_t funclet,uint64_t rcx,
                                  uint64_t rdx,int32_t *result);

typedef struct { int32_t disposition; uint64_t target; uint32_t scope_index; } SeSehDecision64;

/* Pure SCOPE_TABLE evaluation (documented MSVC x64 __C_specific_handler).
 * SCOPE_TABLE = {ULONG Count; SCOPE_RECORD Count[]} with 16-byte records
 * {BeginAddress,EndAddress,HandlerAddress,JumpTarget} starting at +4.
 * JumpTarget!=0 is an __except scope: HandlerAddress is the filter funclet
 * (or the constant 1 = EXCEPTION_EXECUTE_HANDLER), JumpTarget the resume
 * target. JumpTarget==0 is a __finally: HandlerAddress is the termination
 * funclet, run only while unwinding. Search phase: finallys pass by, except
 * filters are evaluated through `call`. Unwind phase: every in-range finally
 * is reported (RUN_FINALLY) so the owner can run it, then scanning continues
 * with the next scope; an __except stops the unwind only on TARGET_UNWIND and
 * only when its JumpTarget equals target_ip (the DISPATCHER_CONTEXT TargetIp);
 * a plain unwind passes __except scopes by. */
static inline int se_seh_scope_decide64(SeCpu *c,uint32_t exception_flags,uint64_t control_pc,
                                        uint64_t image_base,uint64_t scope_table,uint32_t start_index,
                                        uint64_t target_ip,uint64_t pointers,uint64_t establisher,
                                        SeSehFuncletCall64 call,SeSehDecision64 *out){
    if(c->error)return c->error;
    if(!out||!scope_table)return c->error=SE_TARGET;
    uint32_t count=(uint32_t)se_load(c,scope_table,4);
    if(c->error)return c->error;
    if(count>SE_SEH_MAX_SCOPE)return c->error=SE_TARGET;
    if(!se_ptr(c,scope_table,4+(size_t)count*16,0))return c->error;
    if(exception_flags&SE_SEH_STACK_INVALID)return c->error=SE_TARGET;
    uint32_t unwinding=exception_flags&(SE_SEH_UNWINDING|SE_SEH_EXIT_UNWIND);
    uint64_t rel=control_pc>=image_base?control_pc-image_base:UINT64_MAX;
    for(uint32_t i=start_index;i<count;++i){
        uint64_t rec=scope_table+4+(uint64_t)i*16; /* records start at +4 */
        uint32_t begin=(uint32_t)se_load(c,rec,4),end=(uint32_t)se_load(c,rec+4,4);
        uint32_t handler=(uint32_t)se_load(c,rec+8,4),jump=(uint32_t)se_load(c,rec+12,4);
        if(c->error)return c->error;
        if(begin>=end||rel<begin||rel>=end)continue;
        if(jump!=0){ /* __except scope */
            if((exception_flags&SE_SEH_TARGET_UNWIND)&&image_base+(uint64_t)jump==target_ip){
                out->disposition=SE_SEH_EXECUTE_HANDLER;out->target=image_base+jump;out->scope_index=i+1;
                return SE_OK;
            }
            if(unwinding)continue; /* plain unwind passes __except scopes by */
            int32_t verdict=SE_SEH_EXECUTE;
            if(handler!=1){ /* 1 = the constant EXCEPTION_EXECUTE_HANDLER filter */
                if(!call)return c->error=SE_TARGET; /* the owner must evaluate it */
                int rc=call(c,image_base+(uint64_t)handler,pointers,establisher,&verdict);
                if(rc||c->error)return c->error?c->error:(c->error=SE_TARGET);
            }
            if(verdict==SE_SEH_EXECUTE){
                out->disposition=SE_SEH_EXECUTE_HANDLER;out->target=image_base+jump;out->scope_index=i+1;
                return SE_OK;
            }
            if(verdict==SE_SEH_CONTINUE)continue;
            if(verdict==SE_SEH_RESUME){
                out->disposition=SE_SEH_CONTINUE_EXECUTION;out->target=0;out->scope_index=i;
                return SE_OK;
            }
            return c->error=SE_TARGET;
        }
        /* __finally scope: runs during unwind (including TARGET_UNWIND) */
        if(unwinding){
            if((exception_flags&SE_SEH_TARGET_UNWIND)&&target_ip>=image_base&&
               target_ip-image_base>=begin&&target_ip-image_base<end)continue;
            out->disposition=SE_SEH_RUN_FINALLY;out->target=image_base+(uint64_t)handler;
            out->scope_index=i+1;
            return SE_OK;
        }
    }
    out->disposition=SE_SEH_CONTINUE_SEARCH;out->target=0;out->scope_index=start_index;
    return SE_OK;
}

/* __C_specific_handler(ExceptionRecord,EstablisherFrame,ContextRecord,
 *                       DispatcherContext): EXCEPTION_DISPOSITION.
 * The scope table comes from DispatcherContext->HandlerData; filters receive
 * EXCEPTION_POINTERS{ExceptionRecord,ContextRecord} built in this frame's
 * Win64 home space (scratch above the return address, as the original does on
 * its own stack). Termination funclets run one by one through the root
 * callback, each followed by a rescan from the next scope, so every in-range
 * __finally of the frame executes before the frame is left. No guest code
 * runs here except through that callback. */
static inline int se_seh_c_specific_handler_import64(SeCpu *c,SeSehFuncletCall64 call){
    if(c->error)return c->error;
    uint64_t record=se_winarg(c,0),establisher=se_winarg(c,1),context=se_winarg(c,2),dc=se_winarg(c,3);
    if(c->error)return c->error;
    if(!se_ptr(c,c->r[4],8,0))return c->error; /* genuine return slot first */
    if(!record||!dc||!se_ptr(c,dc,SE_DC64_ScopeIndex+4,0))return c->error?c->error:(c->error=SE_TARGET);
    uint32_t flags=(uint32_t)se_load(c,record+SE_EXR64_Flags,4);
    if(flags&SE_SEH_STACK_INVALID)return c->error=SE_TARGET;
    uint64_t control=se_load(c,dc+SE_DC64_ControlPc,8),image_base=se_load(c,dc+SE_DC64_ImageBase,8);
    uint64_t scope=se_load(c,dc+SE_DC64_HandlerData,8),target_ip=se_load(c,dc+SE_DC64_TargetIp,8);
    uint32_t start=(uint32_t)se_load(c,dc+SE_DC64_ScopeIndex,4);
    if(c->error)return c->error;
    uint64_t pointers=0;
    if(!(flags&(SE_SEH_UNWINDING|SE_SEH_EXIT_UNWIND))){
        pointers=c->r[4]+8; /* home space: EXCEPTION_POINTERS for filter funclets */
        if(!se_ptr(c,pointers,16,1))return c->error?c->error:(c->error=SE_MEMORY);
        se_store(c,pointers,record,8);se_store(c,pointers+8,context,8);
    }
    SeSehDecision64 d;
    for(unsigned guard=0;;++guard){
        int rc=se_seh_scope_decide64(c,flags,control,image_base,scope,start,target_ip,
                                     pointers,establisher,call,&d);
        if(rc)return rc;
        if(d.disposition!=SE_SEH_RUN_FINALLY)break;
        if(!call)return c->error=SE_TARGET; /* the owner must run the finally */
        if(guard>SE_SEH_MAX_SCOPE)return c->error=SE_TARGET; /* scope_index must advance */
        /* Windows records the next scope before the funclet runs, so a fault
         * inside the finally resumes scanning after it. */
        se_store(c,dc+SE_DC64_ScopeIndex,d.scope_index,4);
        if(c->error)return c->error;
        int32_t dummy=0;
        rc=call(c,d.target,1,establisher,&dummy); /* BOOLEAN AbnormalTermination=TRUE */
        if(rc||c->error)return c->error?c->error:(c->error=SE_TARGET);
        start=d.scope_index;
    }
    if(d.disposition==SE_SEH_EXECUTE_HANDLER)
        se_store(c,dc+SE_DC64_ScopeIndex,d.scope_index,4);
    return se_crt_return(c,(uint64_t)(uint32_t)d.disposition);
}
#endif
