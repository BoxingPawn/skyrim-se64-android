/* Bounded AMD64 RtlUnwindEx. The first pass validates the complete target
 * walk without executing guest code; the second calls each UHANDLER through
 * the embedding runtime. CONTEXT/DC/optional EXCEPTION_RECORD are guest stack
 * objects. No native pointer crosses the guest ABI. Static PE modules only.
 *
 * Profile: <=128 frames/32 collisions, normal user stack, version-1 unwind
 * metadata, no STATUS_UNWIND_CONSOLIDATE restore. Exit unwinds run termination
 * handlers, then invoke an optional embedding last-chance endpoint. Without
 * one they explicitly stop (SE_TARGET). A callback stop can retain
 * already completed finally/destructor memory effects. Preflight stops are
 * atomic. Nested native SEH delivery through se_call remains unimplemented;
 * a genuine handler disposition ExceptionCollidedUnwind is supported through
 * its updated DISPATCHER_CONTEXT and ScopeIndex.
 */
#ifndef SE64_RTLUNWINDEX64_H
#define SE64_RTLUNWINDEX64_H
#include "seh_runtime64.h"

enum { SE_RTLUX_MAX_FRAMES=128, SE_RTLUX_MAX_COLLISIONS=32,
       SE_RTLUX_SCRATCH=0x10000, SE_RTLUX_RECORD=0x20,
       SE_RTLUX_DC=0xc0, SE_RTLUX_CTX=0x200, SE_RTLUX_SPAN=0x700 };
typedef int (*SeRtlUnwindCall64)(SeCpu*,uint64_t handler,uint64_t record,
        uint64_t frame,uint64_t context,uint64_t dc,int32_t*disposition);
typedef int (*SeRtlUnwindExit64)(SeCpu*,void*,uint64_t,uint64_t,uint64_t);
typedef struct {
    SeContext64 before,after;
    SeUnwindResult64 unwind;
    uint64_t entry;
} SeRtlUnwindFrame64;

static inline int se_rtlux_context_read64(SeCpu*c,uint64_t a,SeContext64*x){
    if(!a||!se_ptr(c,a,SE_CTX64_XmmEnd,0))return c->error?c->error:(c->error=SE_MEMORY);
    for(unsigned k=0;k<16;k++)x->r[k]=se_u64(c,a+SE_CTX64_Gpr+8*k);
    x->rsp=x->r[4];x->rip=se_u64(c,a+SE_CTX64_Rip);
    x->mxcsr=(uint32_t)se_load(c,a+SE_CTX64_MxCsr,4);
    x->eflags=(uint32_t)se_load(c,a+SE_CTX64_EFlags,4);
    memcpy(x->xmm,se_ptr(c,a+SE_CTX64_Xmm,256,0),256);return c->error;
}
static inline void se_rtlux_context_write64(SeCpu*c,uint64_t a,const SeContext64*x){
    se_store(c,a+SE_CTX64_ContextFlags,SE_CTX64_FULL_AMD64,4);
    se_store(c,a+SE_CTX64_MxCsr,x->mxcsr,4);
    se_store(c,a+SE_CTX64_EFlags,x->eflags,4);
    se_store(c,a+SE_CTX64_SegCs,SE_SEG64_CS,2);se_store(c,a+SE_CTX64_SegSs,SE_SEG64_SS,2);
    se_store(c,a+SE_CTX64_SegDs,SE_SEG64_DS,2);se_store(c,a+SE_CTX64_SegEs,SE_SEG64_ES,2);
    se_store(c,a+SE_CTX64_SegFs,SE_SEG64_FS,2);se_store(c,a+SE_CTX64_SegGs,SE_SEG64_GS,2);
    for(unsigned k=0;k<16;k++)se_store(c,a+SE_CTX64_Gpr+8*k,k==4?x->rsp:x->r[k],8);
    se_store(c,a+SE_CTX64_Rip,x->rip,8);
    memcpy(se_ptr(c,a+SE_CTX64_Xmm,256,1),x->xmm,256);
}
static inline int se_rtlux_step64(SeCpu*c,const SeUnwindModule64*mods,size_t n,
        const SeUnwindImage64*legacy,const SeContext64*x,SeRtlUnwindFrame64*f){
    memset(f,0,sizeof *f);f->before=*x;f->after=*x;
    const SeUnwindImage64*im=NULL;
    if(n>128||(!mods&&n))return c->error=SE_TARGET;
    for(size_t k=0;k<n;k++){
        if(!mods[k].size||mods[k].size>UINT64_MAX-mods[k].image.image_base)return c->error=SE_TARGET;
        if(x->rip>=mods[k].image.image_base&&x->rip-mods[k].image.image_base<mods[k].size){
            if(im)return c->error=SE_TARGET;im=&mods[k].image;}
    }
    if(!n)im=legacy;
    SeRuntimeFunction64 rf;uint64_t base=0;int rc=SE_UNWIND_NOT_FOUND;
    if(im)rc=se_rtl_lookup_function_entry_at64(c,im,x->rip,&rf,&base,&f->entry);
    if(rc==SE_UNWIND_OK){
        f->unwind.image_base=base;f->unwind.function_entry=f->entry;
        rc=se_unwind_codes64(c,im,rf,x->rip,&f->after,&f->unwind.establisher_frame,
                &f->unwind.handler_data,&f->unwind.language_handler);
        if(rc)return c->error?c->error:(c->error=SE_TARGET);
        int fl=se_unwind_final_handler_flags64(c,base,rf);
        if(fl<0)return c->error?c->error:(c->error=SE_TARGET);
        if(!(fl&2)){f->unwind.language_handler=0;f->unwind.handler_data=0;}
    }else if(rc==SE_UNWIND_NOT_FOUND){
        f->unwind.establisher_frame=x->rsp;
        if(x->rsp>UINT64_MAX-8)return c->error=SE_TARGET;
        f->after.rip=se_u64(c,x->rsp);if(c->error)return c->error;
        f->after.rsp=x->rsp+8;f->after.r[4]=f->after.rsp;
    }else return c->error?c->error:(c->error=SE_TARGET);
    if((f->unwind.establisher_frame&7)||f->after.rsp<=x->rsp)return c->error=SE_TARGET;
    return 0;
}
/* RtlUnwindEx(TargetFrame,TargetIp,ExceptionRecord,ReturnValue,Context,History).
 * The import's caller is captured, not the contents of the output CONTEXT. */
static inline int se_rtl_unwind_ex_with_exit_import64(SeCpu*c,const SeUnwindModule64*mods,
        size_t n,const SeUnwindImage64*legacy,SeRtlUnwindCall64 call,
        SeRtlUnwindExit64 exit_call,void*exit_context){
    if(c->error)return c->error;
    uint64_t target=se_winarg(c,0),ip=se_winarg(c,1),record=se_winarg(c,2),value=se_winarg(c,3);
    uint64_t ctx=se_winarg(c,4),history=se_winarg(c,5),sp=c->r[4];
    if(c->error)return c->error;
    if(!ctx||!se_ptr(c,ctx,SE_CTX64_SIZE,1)||!se_ptr(c,sp,8,0))return c->error?c->error:(c->error=SE_MEMORY);
    if((sp&15)!=8||sp<SE_RTLUX_SCRATCH||sp>UINT64_MAX-8)return c->error=SE_TARGET;
    if(target&&(!ip||(target&7)||target<sp+8))return c->error=SE_TARGET;
    uint64_t scratch=(sp-SE_RTLUX_SCRATCH)&~UINT64_C(15);
    if(!se_ptr(c,scratch,SE_RTLUX_SPAN,1))return c->error;
    /* Keep scratch distinct from caller-owned outputs and exception record. */
    if(ctx<=scratch+SE_RTLUX_SPAN-1&&ctx+SE_CTX64_SIZE>scratch)return c->error=SE_TARGET;
    if(record){
        if(!se_ptr(c,record,0x98,1))return c->error;
        if(record<=scratch+SE_RTLUX_SPAN-1&&record+0x98>scratch)return c->error=SE_TARGET;
        if(se_u32(c,record)==UINT32_C(0x80000029))return c->error=SE_TARGET;
    }
    SeContext64 start;memset(&start,0,sizeof start);
    memcpy(start.r,c->r,sizeof start.r);memcpy(start.xmm,c->xmm,sizeof start.xmm);
    start.rip=se_u64(c,sp);start.rsp=sp+8;start.r[4]=start.rsp;start.mxcsr=c->mxcsr;start.eflags=(uint32_t)c->flags;
    if(c->error)return c->error;
    /* Pass one: structural validation, target reachability, no funclets/writes. */
    SeContext64 walk=start;unsigned frames=0;int reached=0,has_handler=0;
    for(;frames<SE_RTLUX_MAX_FRAMES&&walk.rip;frames++){
        SeRtlUnwindFrame64 f;
        if(se_rtlux_step64(c,mods,n,legacy,&walk,&f))return c->error;
        if(f.unwind.language_handler)has_handler=1;
        if(target&&f.unwind.establisher_frame>target)return c->error=SE_TARGET;
        if(target&&f.unwind.establisher_frame==target){reached=1;break;}
        walk=f.after;
    }
    if(target&&!reached)return c->error=SE_TARGET;
    if(!target&&walk.rip)return c->error=SE_TARGET;
    if(has_handler&&!call)return c->error=SE_TARGET;
    /* Pass two: handlers may legitimately mutate frame memory. Re-unwind each
       frame after callbacks so restored registers observe destructor writes. */
    memset(se_ptr(c,scratch,SE_RTLUX_SPAN,1),0,SE_RTLUX_SPAN);
    uint64_t dc=scratch+SE_RTLUX_DC,collision_ctx=scratch+SE_RTLUX_CTX;
    if(!record){record=scratch+SE_RTLUX_RECORD;se_store(c,record,UINT32_C(0xc0000027),4);se_store(c,record+16,start.rip,8);}
    uint32_t flags=SE_SEH_UNWINDING|(target?0:SE_SEH_EXIT_UNWIND);
    se_store(c,record+4,flags,4);walk=start;
    for(unsigned index=0;index<SE_RTLUX_MAX_FRAMES&&walk.rip;index++){
        SeRtlUnwindFrame64 f;if(se_rtlux_step64(c,mods,n,legacy,&walk,&f))return c->error;
        unsigned collisions=0;
        int at_target=target&&f.unwind.establisher_frame==target;
        if(target&&f.unwind.establisher_frame>target)return c->error=SE_TARGET;
        se_rtlux_context_write64(c,ctx,&walk);
        se_store(c,ctx+SE_CTX64_Gpr,value,8);
        se_store(c,dc+SE_DC64_ControlPc,walk.rip,8);
        se_store(c,dc+SE_DC64_ImageBase,f.unwind.image_base,8);
        se_store(c,dc+SE_DC64_FunctionEntry,f.entry,8);
        se_store(c,dc+SE_DC64_EstablisherPc,f.unwind.establisher_frame,8);
        se_store(c,dc+SE_DC64_TargetIp,target?ip:0,8);
        se_store(c,dc+SE_DC64_Context,ctx,8);
        se_store(c,dc+SE_DC64_LanguageHandler,f.unwind.language_handler,8);
        se_store(c,dc+SE_DC64_HandlerData,f.unwind.handler_data,8);
        se_store(c,dc+SE_DC64_HistoryTable,history,8);se_store(c,dc+SE_DC64_ScopeIndex,0,4);
        if(f.unwind.language_handler){
            uint64_t handler=f.unwind.language_handler;
            for(;;){
                se_store(c,record+4,flags|(at_target?SE_SEH_TARGET_UNWIND:0)|(collisions?SE_SEH_FLAG_COLLIDED_UNWIND:0),4);
                int32_t disposition=-1;
                int rc=call(c,handler,record,f.unwind.establisher_frame,ctx,dc,&disposition);
                if(rc||c->error)return c->error?c->error:(c->error=SE_TARGET);
                if(disposition==SE_SEH_CONTINUE_SEARCH)break;
                if(disposition!=SE_SEH_COLLIDED_UNWIND||++collisions>SE_RTLUX_MAX_COLLISIONS)return c->error=SE_TARGET;
                uint64_t cp=se_u64(c,dc+SE_DC64_Context);
                if(se_rtlux_context_read64(c,cp,&walk))return c->error;
                if(walk.rsp<start.rsp||(target&&walk.rsp>target))return c->error=SE_TARGET;
                /* Copy before overwriting ctx; a collision can name ctx itself. */
                se_rtlux_context_write64(c,collision_ctx,&walk);
                if(se_rtlux_step64(c,mods,n,legacy,&walk,&f))return c->error;
                if(se_u64(c,dc+SE_DC64_ImageBase)!=f.unwind.image_base||
                   se_u64(c,dc+SE_DC64_FunctionEntry)!=f.entry||
                   se_u64(c,dc+SE_DC64_EstablisherPc)!=f.unwind.establisher_frame)return c->error=SE_TARGET;
                handler=se_u64(c,dc+SE_DC64_LanguageHandler);
                if(!handler||handler!=f.unwind.language_handler)return c->error=SE_TARGET;
                at_target=target&&f.unwind.establisher_frame==target;
                se_rtlux_context_write64(c,ctx,&walk);
                se_store(c,dc+SE_DC64_Context,ctx,8);
                /* ScopeIndex/HandlerData remain exactly as the collided handler set them. */
            }
        }
        se_store(c,record+4,flags,4);
        if(at_target){
            walk.rip=ip;walk.r[0]=value;se_rtlux_context_write64(c,ctx,&walk);
            for(unsigned k=0;k<16;k++)if(se_unwind_nv64(k))c->r[k]=walk.r[k];
            memcpy(c->xmm+6,walk.xmm+6,160);c->mxcsr=walk.mxcsr;
            c->r[0]=value;c->r[4]=walk.rsp;c->rip=ip;c->flags=walk.eflags;return 0;
        }
        /* Restores come from the completed frame, after its handlers. */
        if(se_rtlux_step64(c,mods,n,legacy,&walk,&f))return c->error;walk=f.after;
    }
    if(!target&&!walk.rip&&exit_call){
        uint64_t pointers=scratch+0xb0;
        se_rtlux_context_write64(c,ctx,&start);se_store(c,ctx+SE_CTX64_Gpr,value,8);
        se_store(c,pointers,record,8);se_store(c,pointers+8,ctx,8);
        if(c->error)return c->error;
        return exit_call(c,exit_context,record,ctx,pointers);
    }
    /* Legacy standalone profile: explicit stop without an embedding sink. */
    return c->error=SE_TARGET;
}
static inline int se_rtl_unwind_ex_import64(SeCpu*c,const SeUnwindModule64*mods,
        size_t n,const SeUnwindImage64*legacy,SeRtlUnwindCall64 call){
    return se_rtl_unwind_ex_with_exit_import64(c,mods,n,legacy,call,NULL,NULL);
}
#endif
