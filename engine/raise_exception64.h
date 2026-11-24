/* KERNEL32 RaiseException for non-C++ exception codes: full SEH raise
 * dispatch on the staged PE exception directory (seh64.h) and the merged
 * scope/funclet policy of seh_runtime64.h / eh_glue64.h.
 *
 * RaiseException(code,flags,count,args) builds EXCEPTION_RECORD64
 * {code, flags, NULL chain, ExceptionAddress = the raising caller's return
 * address, count, args} and a CONTEXT_FULL AMD64 capture of the raising
 * caller at the call instruction (Rip = return address, Rsp = the caller RSP
 * before the CALL pushed the return slot, all GPRs/XMMs/MXCSR/EFlags as at
 * the import), then runs the two-pass Windows dispatcher walk:
 *
 *  search pass: frames are unwound outward from the raising caller.  A
 *  __C_specific_handler frame is decided by se_seh_scope_decide64 (filters
 *  entered through the owner callback with RCX=EXCEPTION_POINTERS,
 *  RDX=EstablisherFrame).  EXCEPTION_EXECUTE_HANDLER selects the frame and
 *  its JumpTarget; EXCEPTION_CONTINUE_SEARCH walks outward; filter verdict
 *  EXCEPTION_CONTINUE_EXECUTION (-1) resumes the raising caller exactly like
 *  thread_name_exception64.h (import returns; captured registers, flags,
 *  MXCSR, XMM and LastError preserved).  MSVC C++ frames
 *  (__CxxFrameHandler3/4, __GSHandlerCheck_EH) pass by for a non-C++ code
 *  (/EHa semantics are not modeled), __GSHandlerCheck passes by; any other
 *  language handler stops. A completed no-handler walk invokes the optional
 *  embedding last-chance endpoint (registered filter/process stop); legacy
 *  standalone callers without an endpoint explicitly stop with SE_TARGET.
 *
 *  unwind pass: the guest record is marked EXCEPTION_UNWINDING and every
 *  frame strictly inside the handler frame runs its termination semantics
 *  innermost first - __C_specific_handler __finally funclets
 *  (RCX=ExceptionRecord, RDX=EstablisherFrame) through the owner callback,
 *  C++ frames contribute their UnwindMap destructor funclets down to state
 *  -1 (RCX=RDX=EstablisherFrame) exactly like the _CxxThrowException glue.
 *  The handler frame is then decided with UNWINDING|TARGET_UNWIND and
 *  TargetIp = JumpTarget (its own earlier __finally scopes run first).
 *
 *  transfer: control resumes at JumpTarget with RSP = the handler frame's
 *  mid-frame RSP - the RSP the walk observed inside that frame - and its
 *  callee-saved state restored from the frame's table unwind (Rbx,Rbp,Rsi,
 *  Rdi,R12-R15, XMM6-15, MXCSR).  This matches the original image: every
 *  __except JumpTarget of SkyrimSE.exe re-enters its function's epilogue
 *  (e.g. 0x140cebdd5 `add rsp,0x48; ret`, 0x140a9adf9 `mov rbx,[rsp+0x60];
 *  add rsp,0x50; pop rdi; ret`), which only balances from the post-prologue
 *  RSP, never from the fully-unwound establisher.  Volatile registers and
 *  flags keep their at-raise values (undefined on Windows; deterministic
 *  here).  The import never returns on this path: its return slot is
 *  abandoned like the _CxxThrowException continuation.
 *
 * Declared profile / explicit stops:
 *  - non-C++ codes only: code 0xE06D7363 stops (that throw owns
 *    _CxxThrowException and its own glue); 0x406d1388 is supported here as a
 *    plain non-C++ raise - ROOT still routes the verified fixed scope of
 *    thread_name_exception64.h first when it applies.
 *  - flags must be 0 or EXCEPTION_NONCONTINUABLE; other bits stop.  A filter
 *    returning CONTINUE_EXECUTION for a noncontinuable raise stops
 *    (STATUS_NONCONTINUABLE_EXCEPTION delivery is not modeled).
 *  - count must be <= EXCEPTION_MAXIMUM_PARAMETERS (15): the documented
 *    over-count truncation is not modeled.
 *  - record/context/EXCEPTION_POINTERS live in one zeroed scratch block
 *    0x8000 below the raising RSP (dead stack, like the raising frame of
 *    RtlRaiseException on Windows); funclets entered later grow below the
 *    raising RSP and stay clear unless one uses ~0x7900 bytes of stack below
 *    the raise point (bounded-scratch profile boundary).  RSP must be a
 *    genuine Win64 import-entry RSP (RSP%16 == 8).
 *  - RaiseException does not document LastError: it is left unchanged.
 */
#ifndef SE64_RAISE_EXCEPTION64_H
#define SE64_RAISE_EXCEPTION64_H
#include "seh_runtime64.h"
#include "cxx_dispatch64.h"

enum { SE_RAISE_MAX_PARAMS=15, SE_RAISE_MAX_FRAMES=64,
       SE_RAISE_SCRATCH=0x8000, SE_RAISE_PTRS_OFF=0x10,
       SE_RAISE_RECORD_OFF=0x20, SE_RAISE_CTX_OFF=0x200,
       SE_RAISE_SCRATCH_SPAN=SE_RAISE_CTX_OFF+SE_CTX64_SIZE };

typedef struct {
    uint64_t est, handler_data, language_handler, control_pc, arrival_rsp;
    SeContext64 post; /* frame's unwound context: caller state + restored nonvolatiles */
    uint8_t gs_phase,kind; /* 1 C-specific, 2 C++, 0 plain/GS */
    uint64_t image_base;
} SeRaiseFrame64;
/* Distinguish an ordinary import return from a nonlocal handler transfer.
 * The adapter must never consume a previous C++ throw's destination. */
typedef struct {uint64_t frame,arrival_rsp;unsigned returned;} SeRaiseTransfer64;
typedef int (*SeRaiseUnhandled64)(SeCpu*,void*,uint64_t,uint64_t,uint64_t);

static inline int se_raise_exception_result64(SeCpu *c,const SeUnwindImage64 *legacy_img,
        const SeCxxFrameHandlers64 *legacy_handlers,SeSehFuncletCall64 call,
        SeRaiseUnhandled64 unhandled,void*exit_context,
        const SeCxxModule64*modules,size_t module_count,SeRaiseTransfer64*transfer){
    if(c->error)return c->error;
    if(transfer)memset(transfer,0,sizeof *transfer);
    if(!legacy_img||!legacy_img->exception_size||!legacy_handlers||!call||
       (modules==NULL)!=(module_count==0))return c->error=SE_TARGET;
    uint32_t code=(uint32_t)se_winarg(c,0),flags=(uint32_t)se_winarg(c,1);
    uint32_t count=(uint32_t)se_winarg(c,2);uint64_t args=se_winarg(c,3);
    if(c->error)return c->error;
    if(code==SE_CXX_EXCEPTION_CODE)return c->error=SE_TARGET; /* C++ throw owns its glue */
    if(flags&~UINT32_C(1))return c->error=SE_TARGET; /* 0 or EXCEPTION_NONCONTINUABLE */
    if(count>SE_RAISE_MAX_PARAMS)return c->error=SE_TARGET; /* documented truncation unmodeled */
    if(!se_ptr(c,c->r[4],8,0))return c->error; /* genuine return slot first */
    uint64_t ret=se_load(c,c->r[4],8),rsp=c->r[4];
    if(c->error)return c->error;
    if((rsp&15)!=8)return c->error=SE_ALIGNMENT;
    uint64_t info[SE_RAISE_MAX_PARAMS];
    memset(info,0,sizeof info);
    if(count){
        const uint8_t *p=se_ptr(c,args,(size_t)count*8,0);
        if(!p)return c->error;
        memcpy(info,p,(size_t)count*8);
    }
    uint64_t base=(rsp-SE_RAISE_SCRATCH)&~UINT64_C(15);
    uint64_t ptrs=base+SE_RAISE_PTRS_OFF,record=base+SE_RAISE_RECORD_OFF,
             context=base+SE_RAISE_CTX_OFF;
    {uint8_t *p=se_ptr(c,base,SE_RAISE_SCRATCH_SPAN,1);if(!p)return c->error;
     memset(p,0,SE_RAISE_SCRATCH_SPAN);}
    se_store(c,ptrs,record,8);se_store(c,ptrs+8,context,8);
    se_store(c,record,code,4);se_store(c,record+SE_EXR64_Flags,flags,4);
    se_store(c,record+8,0,8);se_store(c,record+16,ret,8);
    se_store(c,record+24,(uint32_t)count,4);
    for(unsigned i=0;i<count;++i)se_store(c,record+32+(uint64_t)i*8,info[i],8);
    uint64_t mid_rsp=rsp+8; /* caller RSP before its CALL pushed the return */
    se_store(c,context+SE_CTX64_ContextFlags,(uint32_t)SE_CTX64_FULL_AMD64,4);
    se_store(c,context+SE_CTX64_MxCsr,c->mxcsr,4);
    se_store(c,context+SE_CTX64_SegCs,SE_SEG64_CS,2);se_store(c,context+SE_CTX64_SegSs,SE_SEG64_SS,2);
    se_store(c,context+SE_CTX64_SegDs,SE_SEG64_DS,2);se_store(c,context+SE_CTX64_SegEs,SE_SEG64_ES,2);
    se_store(c,context+SE_CTX64_SegFs,SE_SEG64_FS,2);se_store(c,context+SE_CTX64_SegGs,SE_SEG64_GS,2);
    se_store(c,context+SE_CTX64_EFlags,(uint32_t)c->flags,4);
    for(unsigned k=0;k<16;++k)
        se_store(c,context+SE_CTX64_Gpr+8*k,k==4?mid_rsp:c->r[k],8);
    se_store(c,context+SE_CTX64_Rip,ret,8);
    {uint8_t *p=se_ptr(c,context+SE_CTX64_Xmm,16*16,1);if(!p)return c->error;
     memcpy(p,c->xmm,16*16);}
    if(c->error)return c->error;

    /* pass 1: search outward from the raising caller */
    SeContext64 x;memset(&x,0,sizeof x);
    memcpy(x.r,c->r,sizeof x.r);memcpy(x.xmm,c->xmm,sizeof x.xmm);
    x.mxcsr=c->mxcsr;x.rip=ret;x.rsp=mid_rsp;
    SeRaiseFrame64 frames[SE_RAISE_MAX_FRAMES];
    unsigned nf=0,walked=0;int handler_frame=-1;uint64_t target=0,resume_at_raise=0;
    while(x.rip&&walked++<SE_RAISE_MAX_FRAMES){
        uint64_t pc=x.rip,arrival=x.rsp;
        const SeUnwindImage64*img=legacy_img;
        const SeCxxFrameHandlers64*handlers=legacy_handlers;
        if(module_count){
            const SeCxxModule64*m;
            if(se_cxx_module_at64(c,modules,module_count,pc,&m))return c->error;
            img=&m->module.image;handlers=&m->handlers;
        }
        SeUnwindResult64 u;
        int rc=se_rtl_virtual_unwind64(c,img,pc,&x,&u);
        if(rc==SE_UNWIND_NOT_FOUND){ /* leaf frame: return address at RSP */
            uint64_t next=se_load(c,x.rsp,8);
            if(c->error)return c->error;
            if(x.rsp>UINT64_MAX-8)return c->error=SE_TARGET;
            x.rsp+=8;x.rip=next;continue;
        }
        if(rc)return c->error?c->error:(c->error=SE_TARGET);
        if(x.rsp<=arrival)return c->error=SE_TARGET;
        frames[nf].est=u.establisher_frame;frames[nf].handler_data=u.handler_data;
        frames[nf].language_handler=u.language_handler;frames[nf].control_pc=pc;
        frames[nf].arrival_rsp=arrival;frames[nf].post=x;
        uint64_t lh=u.language_handler;
        frames[nf].image_base=img->image_base;
        frames[nf].kind=lh&&lh==handlers->c_specific?1:
            (lh&&(lh==handlers->frame_handler3||lh==handlers->gs_handler_eh)?2:0);
        if(lh&&handlers->frame_handler4&&lh==handlers->frame_handler4)return c->error=SE_TARGET;
        frames[nf].gs_phase=3;
        if(lh&&(lh==handlers->gs_handler||lh==handlers->gs_handler_eh)){
            SeRuntimeFunction64 fn;uint64_t gs_base;
            if(se_rtl_lookup_function_entry64(c,img,pc,&fn,&gs_base)||
               se_gs_check64(c,gs_base,fn.unwind,u.establisher_frame,
                   u.handler_data+(lh==handlers->gs_handler_eh?4:0),
                   handlers->security_cookie,&frames[nf].gs_phase))return c->error=c->error?c->error:SE_TARGET;
        }
        if(lh&&lh==handlers->c_specific){
            SeSehDecision64 d;
            rc=se_seh_scope_decide64(c,flags,pc,img->image_base,u.handler_data,0,0,
                                     ptrs,u.establisher_frame,call,&d);
            if(rc||c->error)return c->error?c->error:(c->error=SE_TARGET);
            if(d.disposition==SE_SEH_EXECUTE_HANDLER){
                handler_frame=(int)nf;target=d.target;break;
            }
            if(d.disposition==SE_SEH_CONTINUE_EXECUTION){
                if(flags&SE_SEH_NONCONTINUABLE)return c->error=SE_TARGET;
                resume_at_raise=1;break;
            }
            /* CONTINUE_SEARCH: keep walking outward */
        }else if(lh&&lh!=handlers->frame_handler3&&lh!=handlers->frame_handler4&&
                 lh!=handlers->gs_handler_eh&&lh!=handlers->gs_handler)
            return c->error=SE_TARGET; /* unmodeled language handler */
        ++nf;
    }
    if(resume_at_raise){ /* filter said CONTINUE_EXECUTION: import returns */
        if(c->error)return c->error;
        if(transfer)transfer->returned=1;
        return se_crt_return(c,c->r[0]); /* RaiseException is void; captured RAX */
    }
    if(handler_frame<0){
        if(x.rip||!unhandled)return c->error=SE_TARGET; /* bounded/corrupt walks are not thread base */
        return unhandled(c,exit_context,record,context,ptrs);
    }

    /* pass 2: unwind the frames strictly inside the handler frame */
    se_store(c,record+SE_EXR64_Flags,flags|SE_SEH_UNWINDING,4);
    for(unsigned j=0;j<(unsigned)handler_frame;++j){
        SeRaiseFrame64 *f=&frames[j];
        if(f->kind==1){
            uint32_t start=0;
            for(unsigned guard=0;;++guard){
                SeSehDecision64 d;
                int rc=se_seh_scope_decide64(c,flags|SE_SEH_UNWINDING,f->control_pc,
                        f->image_base,f->handler_data,start,0,ptrs,f->est,call,&d);
                if(rc||c->error)return c->error?c->error:(c->error=SE_TARGET);
                if(d.disposition!=SE_SEH_RUN_FINALLY)break;
                if(guard>SE_SEH_MAX_SCOPE||d.scope_index<=start)return c->error=SE_TARGET;
                int32_t dummy=0;
                rc=call(c,d.target,1,f->est,&dummy);
                if(rc||c->error)return c->error?c->error:(c->error=SE_TARGET);
                start=d.scope_index;
            }
        }else if(f->kind==2){
            if(!(f->gs_phase&2))continue;
            uint32_t fi_rva=(uint32_t)se_load(c,f->handler_data,4);
            if(c->error)return c->error;
            SeCxxFuncInfo64 fi;
            if(se_cxx_read_funcinfo64(c,f->image_base,f->image_base+fi_rva,&fi))
                return c->error=SE_TARGET;
            int32_t state=-1;
            if(se_cxx_state_for_ip64(c,&fi,f->control_pc,f->image_base,&state))
                return c->error;
            SeCxxPlan64 plan;memset(&plan,0,sizeof plan);
            if(se_cxx_emit_unwind64(c,f->image_base,&fi,state,-1,f->est,&plan))
                return c->error=SE_TARGET;
            for(unsigned k=0;k<plan.count;++k){
                int32_t dummy=0;
                int rc=call(c,plan.acts[k].target,f->est,f->est,&dummy);
                if(rc||c->error)return c->error?c->error:(c->error=SE_TARGET);
            }
        } /* GS-only frames have already passed their cookie check. */
    }

    /* target frame: run its earlier finallys, then stop the unwind on JumpTarget */
    {
        SeRaiseFrame64 *f=&frames[handler_frame];
        se_store(c,record+SE_EXR64_Flags,flags|SE_SEH_UNWINDING|SE_SEH_TARGET_UNWIND,4);
        if(c->error)return c->error;
        uint32_t start=0;
        for(unsigned guard=0;;++guard){
            SeSehDecision64 d;
            int rc=se_seh_scope_decide64(c,flags|SE_SEH_UNWINDING|SE_SEH_TARGET_UNWIND,
                    f->control_pc,f->image_base,f->handler_data,start,target,
                    ptrs,f->est,call,&d);
            if(rc||c->error)return c->error?c->error:(c->error=SE_TARGET);
            if(d.disposition==SE_SEH_RUN_FINALLY){
                if(guard>SE_SEH_MAX_SCOPE||d.scope_index<=start)return c->error=SE_TARGET;
                int32_t dummy=0;
                rc=call(c,d.target,1,f->est,&dummy);
                if(rc||c->error)return c->error?c->error:(c->error=SE_TARGET);
                start=d.scope_index;continue;
            }
            if(d.disposition!=SE_SEH_EXECUTE_HANDLER||d.target!=target)
                return c->error=SE_TARGET;
            break;
        }
        /* transfer: mid-frame RSP + the frame's restored callee-saved state */
        SeContext64 post=f->post;
        for(unsigned k=0;k<16;++k)
            if(k==3||k==5||k==6||k==7||(k>=12&&k<=15))c->r[k]=post.r[k];
        memcpy(c->xmm[6],post.xmm[6],10*16);
        c->mxcsr=post.mxcsr;
        c->rip=target;
        c->r[4]=f->arrival_rsp;
        if(transfer){transfer->frame=f->est;transfer->arrival_rsp=f->arrival_rsp;}
        return SE_OK;
    }
}
static inline int se_raise_exception_import_ex64(SeCpu*c,const SeUnwindImage64*img,
        const SeCxxFrameHandlers64*handlers,SeSehFuncletCall64 call,
        SeRaiseUnhandled64 unhandled,void*context){
    return se_raise_exception_result64(c,img,handlers,call,unhandled,context,NULL,0,NULL);
}
/* Legacy standalone callers explicitly retain the no-exit-sink profile. */
static inline int se_raise_exception_import64(SeCpu*c,const SeUnwindImage64*img,
        const SeCxxFrameHandlers64*handlers,SeSehFuncletCall64 call){
    return se_raise_exception_import_ex64(c,img,handlers,call,NULL,NULL);
}
#endif
