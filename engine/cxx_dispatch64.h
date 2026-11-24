/* MSVC x64 C++ exception dispatch planning (__CxxFrameHandler3, FuncInfo
 * magic 0x19930520..0x19930522).  The header walks guest frames with seh64.h,
 * decodes each frame's FuncInfo/UnwindMap/TryBlockMap/HandlerType/IPtoStateMap,
 * matches the throw against the handler RTTI (CatchableTypeArray, this-
 * adjustments included) and returns an ORDERED funclet list.  It never runs
 * guest code and never writes guest memory: funclets are entered only by the
 * caller through the ROOT callback int call(void*ctx,u64 target,u64 frame).
 * Layout transcriptions follow the documented MSVC x64 EH tables
 * (FuncInfo 0x28 bytes, UnwindMapEntry 8, TryBlockMapEntry 0x14,
 * HandlerType 0x14 {adjectives, dispType, dispCatchObj, dispOfHandler,
 * dispFrame}, IPtoStateMap 8) and the ehdata.h handler adjectives.
 * Verified against the original SkyrimSE.exe: all 38211 __CxxFrameHandler3
 * frames and 705 __GSHandlerCheck_EH frames decode, every one of the 636
 * try blocks' catch handler RVAs and typed TypeDescriptor names land on real
 * code/RTTI (see check_eh_origimage64.c). */
#ifndef SE64_CXX_DISPATCH64_H
#define SE64_CXX_DISPATCH64_H
#include "runtime.h"
#include "seh64.h"
#include "cxx_eh64.h"
#include "gs_handler64.h"

enum { SE_CXX_ACT_UNWIND=1, SE_CXX_ACT_CATCH=2, SE_CXX_ACT_FINALLY=3, SE_CXX_ACT_SEH_TARGET=4 };
enum { SE_CXX_PLAN_HANDLED=0, SE_CXX_PLAN_NO_HANDLER=1,
       SE_CXX_PLAN_RETHROW=2, SE_CXX_PLAN_BAD_TABLES=3,
       SE_CXX_PLAN_BAD_HANDLER=4, SE_CXX_PLAN_CLEANUP_ESCAPE=5 };
enum { SE_CXX_MAX_ACTIONS=128, SE_CXX_MAX_FRAMES=64 };
/* FuncInfo (x64), all map pointers are image RVAs */
enum { SE_CXX_FI_MAGIC=0, SE_CXX_FI_MAXSTATE=4, SE_CXX_FI_UNWINDMAP=8,
       SE_CXX_FI_NTRY=12, SE_CXX_FI_TRYMAP=16, SE_CXX_FI_NIPMAP=20,
       SE_CXX_FI_IPMAP=24, SE_CXX_FI_UNWINDHELP=28, SE_CXX_FI_ESTYPES=32,
       SE_CXX_FI_EHFLAGS=36, SE_CXX_FI_SIZE=40 };
enum { SE_CXX_UM_TOSTATE=0, SE_CXX_UM_ACTION=4, SE_CXX_UM_SIZE=8 };
enum { SE_CXX_TB_TRYLOW=0, SE_CXX_TB_TRYHIGH=4, SE_CXX_TB_CATCHHIGH=8,
       SE_CXX_TB_NCATCH=12, SE_CXX_TB_HANDLERS=16, SE_CXX_TB_SIZE=20 };
enum { SE_CXX_HT_ADJ=0, SE_CXX_HT_TYPE=4, SE_CXX_HT_CATCHOBJ=8,
       SE_CXX_HT_HANDLER=12, SE_CXX_HT_DISPFRAME=16, SE_CXX_HT_SIZE=20 };
enum { SE_CXX_IP_ADDR=0, SE_CXX_IP_STATE=4, SE_CXX_IP_SIZE=8 };
/* HandlerType adjectives (ehdata.h) */
enum { SE_CXX_HT_CONST=1, SE_CXX_HT_VOLATILE=2, SE_CXX_HT_UNALIGNED=4,
       SE_CXX_HT_REFERENCE=8 };
/* ThrowInfo attributes (+0) and CatchableType properties (+0) */
enum { SE_CXX_TH_CONST=1, SE_CXX_TH_VOLATILE=2 };
enum { SE_CXX_CT_SIMPLE=1, SE_CXX_CT_BYREFONLY=2, SE_CXX_CT_VIRTBASE=4 };

/* FH3 and GS+EH carry the ordinary FuncInfo at HandlerData+0.
 * FH4 is reserved as an explicit unsupported stop, not interpreted as FH3.
 * On the original SkyrimSE.exe the handler RVA resolves to
 * the VCRUNTIME140 import thunk 0x153db84 for 38211 frames and to the
 * statically linked __GSHandlerCheck_EH 0x153cd00 for 705. __GSHandlerCheck
 * (449 frames, handler data = GS cookie offset) and __C_specific_handler
 * (10 frames, handler data = SCOPE_TABLE) carry no C++ state at all.  The
 * platform fills these from the original image import thunks (thunks.txt). */
typedef struct {
    uint64_t frame_handler3, frame_handler4; /* FH3 FuncInfo; FH4 explicit stop */
    uint64_t gs_handler_eh;                  /* FuncInfo at HandlerData+0 */
    uint64_t gs_handler, c_specific;         /* no C++ state */
    uint64_t security_cookie; /* guest address, never a cached cookie value */
} SeCxxFrameHandlers64;
/* Per-loaded-image language-handler identities. Image-relative tables and
 * security cookies always use the frame's module, never the throwing one. */
typedef struct {
    SeUnwindModule64 module;
    SeCxxFrameHandlers64 handlers;
} SeCxxModule64;
static inline int se_cxx_module_at64(SeCpu*c,const SeCxxModule64*mods,size_t n,
        uint64_t pc,const SeCxxModule64**out){
    if(!mods||!n||n>128||!out)return c->error=SE_TARGET;
    *out=NULL;
    for(size_t k=0;k<n;k++){
        const SeUnwindModule64*m=&mods[k].module;
        if(!m->size||m->image.image_base>UINT64_MAX-m->size||
           m->image.exception_size%12||
           (uint64_t)m->image.exception_rva+m->image.exception_size>m->size)
            return c->error=SE_TARGET;
        for(size_t j=0;j<k;j++){
            const SeUnwindModule64*q=&mods[j].module;
            if(m->image.image_base<q->image.image_base+q->size&&
               q->image.image_base<m->image.image_base+m->size)return c->error=SE_TARGET;
        }
        if(pc>=m->image.image_base&&pc-m->image.image_base<m->size)*out=&mods[k];
    }
    return *out?SE_OK:(c->error=SE_TARGET);
}

typedef struct {
    SeContext64 context;   /* live context at this action's owning frame */
    uint8_t kind;          /* SE_CXX_ACT_UNWIND | SE_CXX_ACT_CATCH */
    uint64_t target, frame;/* funclet guest address, establisher frame arg */
    int32_t cur_state, to_state;
    uint32_t try_index, handler_index, adjectives;
    uint64_t object;       /* this-adjusted thrown object for the catch */
    int32_t catch_obj;     /* frame offset of the catch object */
    uint32_t copy_rva;     /* catchable copy funclet, 0 = byte copy */
    uint32_t catch_size, catch_properties;
    uint32_t disp_frame;   /* HandlerType dispFrame (funclet frame offset) */
    uint64_t funcinfo;
    int32_t try_low, try_high, catch_high;
} SeCxxAction64;

typedef struct {
    unsigned count;
    SeCxxAction64 acts[SE_CXX_MAX_ACTIONS];
    uint64_t handler_frame, continuation, resume_rsp;
    SeContext64 handler_context; /* pre-unwind target context, still INSIDE its frame */
    uint64_t throw_unwind_target, throw_object; /* ThrowInfo pmfnUnwind */
    uint8_t status;
} SeCxxPlan64;

typedef struct {
    uint32_t magic, max_state, n_try, n_ip;
    uint64_t unwind_map, try_map, ip_map, funcinfo;
} SeCxxFuncInfo64;

typedef struct {
    uint32_t try_index, handler_index, adjectives, catch_rva, copy_rva;
    int32_t try_low, try_high, catch_high, catch_obj;
    uint32_t disp_frame;
    uint64_t adjusted_object;
    SeCatchable64 catchable;
} SeCxxMatch64;

static inline int se_cxx_funcinfo_ok64(uint32_t magic){
    return magic>=0x19930520u&&magic<=0x19930522u;
}
static inline int se_cxx_read_funcinfo64(SeCpu*c,uint64_t base,uint64_t fi,SeCxxFuncInfo64*out){
    memset(out,0,sizeof *out);
    if(!fi)return SE_TARGET;
    uint32_t m=(uint32_t)se_load(c,fi+SE_CXX_FI_MAGIC,4);
    if(c->error)return c->error;
    if(!se_cxx_funcinfo_ok64(m))return SE_TARGET;
    out->funcinfo=fi;out->magic=m;
    out->max_state=(uint32_t)se_load(c,fi+SE_CXX_FI_MAXSTATE,4);
    uint32_t du=(uint32_t)se_load(c,fi+SE_CXX_FI_UNWINDMAP,4);
    out->n_try=(uint32_t)se_load(c,fi+SE_CXX_FI_NTRY,4);
    uint32_t dt=(uint32_t)se_load(c,fi+SE_CXX_FI_TRYMAP,4);
    out->n_ip=(uint32_t)se_load(c,fi+SE_CXX_FI_NIPMAP,4);
    uint32_t di=(uint32_t)se_load(c,fi+SE_CXX_FI_IPMAP,4);
    if(c->error)return c->error;
    out->unwind_map=du?base+du:0;out->try_map=dt?base+dt:0;out->ip_map=di?base+di:0;
    if(out->max_state>4096||out->n_try>256||out->n_ip>4096)return SE_TARGET;
    if(out->max_state&&(!out->unwind_map||out->max_state>UINT32_MAX/SE_CXX_UM_SIZE))return SE_TARGET;
    if(out->n_try&&!out->try_map)return SE_TARGET;
    if(out->n_ip&&!out->ip_map)return SE_TARGET;
    return SE_OK;
}
/* IP-to-state: the state is that of the closest IPtoStateMap entry whose Ip
 * is at or before the control pc (map sorted by Ip); -1 when none covers it. */
static inline int se_cxx_state_for_ip64(SeCpu*c,const SeCxxFuncInfo64*fi,
        uint64_t control,uint64_t base,int32_t*state){
    *state=-1;
    if(!fi->ip_map||!fi->n_ip)return SE_OK;
    uint64_t d=control>base?control-base:0;
    uint32_t rva=d>UINT32_MAX?UINT32_MAX:(uint32_t)d;
    for(uint32_t k=0;k<fi->n_ip;k++){
        uint64_t e=fi->ip_map+(uint64_t)k*SE_CXX_IP_SIZE;
        uint32_t ip=(uint32_t)se_load(c,e+SE_CXX_IP_ADDR,4);
        int32_t s=(int32_t)se_load(c,e+SE_CXX_IP_STATE,4);
        if(c->error)return c->error;
        if(s<-1||ip>rva)break;
        *state=s;
    }
    return SE_OK;
}
/* One catchable type matches the handler's TypeDescriptor the way MSVC does:
 * by DECORATED NAME (strcmp of the TypeDescriptor name at +16), never by
 * descriptor address - the same type thrown from another module has a
 * different descriptor but the same name (and pointer-to-type conversions
 * such as catch(T*) of a thrown T* are just named types in the catchable
 * array, so they fall out of the name compare).  A zero dispType is catch(...)
 * and matches any thrown object unadjusted.  Qualifier rules: a
 * CT_ByReferenceOnly catchable (MSVC: only catchable by reference) rejects a
 * by-value handler; a const/volatile thrown object (ThrowInfo attributes)
 * needs an HT_CONST/HT_VOLATILE handler when the handler binds a reference
 * (catch(E&) does not catch a thrown const E; a by-value catch copies through
 * the catchable's copy funclet instead). */
static inline int se_cxx_match_type_bases64(SeCpu*c,uint64_t base,uint64_t throw_base,uint64_t throw_info,
        uint64_t object,uint32_t want_rva,uint32_t adjectives,
        SeCatchable64*ct,uint64_t*adjusted){
    memset(ct,0,sizeof *ct);
    if(!want_rva){*adjusted=object;return 1;}
    if(!throw_info)return -1;
    int32_t cta=(int32_t)se_load(c,throw_info+12,4);
    uint32_t throw_attr=(uint32_t)se_load(c,throw_info,4);
    if(c->error||cta<=0)return -1;
    uint32_t n=(uint32_t)se_load(c,throw_base+(uint32_t)cta,4);
    if(c->error||!n||n>64)return -1;
    char wanted[256];
    if(se_cxx_name64(c,base,base+want_rva,wanted,sizeof wanted))return -1;
    if(adjectives&SE_CXX_HT_REFERENCE){
        if((throw_attr&SE_CXX_TH_CONST)&&!(adjectives&SE_CXX_HT_CONST))return 0;
        if((throw_attr&SE_CXX_TH_VOLATILE)&&!(adjectives&SE_CXX_HT_VOLATILE))return 0;
    }
    for(uint32_t k=0;k<n;k++){
        SeCatchable64 e;
        if(se_cxx_catchable64(c,throw_base,throw_info,k,&e))return -1;
        if(e.properties&SE_CXX_CT_BYREFONLY&&!(adjectives&SE_CXX_HT_REFERENCE))continue;
        char actual[256];
        if(se_cxx_name64(c,base,e.type_descriptor,actual,sizeof actual))return -1;
        if(strcmp(wanted,actual)==0){
            if(se_cxx_adjust_object64(c,object,&e,adjusted))return -1;
            *ct=e;return 1;
        }
    }
    return 0;
}
static inline int se_cxx_match_type64(SeCpu*c,uint64_t base,uint64_t info,
        uint64_t object,uint32_t type,uint32_t adj,SeCatchable64*ct,uint64_t*out){
    return se_cxx_match_type_bases64(c,base,base,info,object,type,adj,ct,out);
}
/* Handler search inside one frame: first try block covering the state wins,
 * and inside it the first matching HandlerType in declaration order.
 * Try-block selection: a state inside [tryLow,tryHigh] means the faulting PC
 * is in the try body.  A state in (tryHigh,catchHigh] means the PC is inside
 * that try block's CATCH FUNCKET (funclets get their own RUNTIME_FUNCTION
 * sharing the parent FuncInfo - verified on the original image, where the
 * funclet's IPs map to tryHigh+1..catchHigh): its own handlers must not catch
 * a rethrow from their own catch funclet, so the block is skipped and
 * enclosing try blocks, whose [tryLow,tryHigh] covers the catch funclet
 * states, take over. */
static inline int se_cxx_search_frame_bases64(SeCpu*c,uint64_t base,uint64_t throw_base,const SeCxxFuncInfo64*fi,
        int32_t state,uint64_t throw_info,uint64_t object,SeCxxMatch64*m){
    memset(m,0,sizeof *m);
    if(!fi->try_map||!fi->n_try)return SE_OK;
    for(uint32_t t=0;t<fi->n_try&&!m->catch_rva;t++){
        uint64_t tb=fi->try_map+(uint64_t)t*SE_CXX_TB_SIZE;
        int32_t low=(int32_t)se_load(c,tb+SE_CXX_TB_TRYLOW,4);
        int32_t high=(int32_t)se_load(c,tb+SE_CXX_TB_TRYHIGH,4);
        uint32_t nc=(uint32_t)se_load(c,tb+SE_CXX_TB_NCATCH,4);
        uint32_t ha=(uint32_t)se_load(c,tb+SE_CXX_TB_HANDLERS,4);
        if(c->error)return c->error;
        if(state<low||state>high||!nc||nc>64||!ha)continue;
        for(uint32_t h=0;h<nc;h++){
            uint64_t he=base+ha+(uint64_t)h*SE_CXX_HT_SIZE; /* stride 0x14 */
            uint32_t adj=(uint32_t)se_load(c,he+SE_CXX_HT_ADJ,4);
            uint32_t type=(uint32_t)se_load(c,he+SE_CXX_HT_TYPE,4);
            int32_t cobj=(int32_t)se_load(c,he+SE_CXX_HT_CATCHOBJ,4);
            uint32_t handler_rva=(uint32_t)se_load(c,he+SE_CXX_HT_HANDLER,4);
            uint32_t dframe=(uint32_t)se_load(c,he+SE_CXX_HT_DISPFRAME,4);
            if(c->error)return c->error;
            if(!handler_rva)continue; /* unwinds only, no catch funclet */
            SeCatchable64 ct;uint64_t adj_obj=0;
            int hit=se_cxx_match_type_bases64(c,base,throw_base,throw_info,object,type,adj,&ct,&adj_obj);
            if(hit<0)return c->error?c->error:SE_TARGET;
            if(!hit)continue;
            m->try_index=t;m->handler_index=h;m->adjectives=adj;m->catch_rva=handler_rva;
            m->try_low=low;m->try_high=high;
            m->catch_high=(int32_t)se_load(c,tb+SE_CXX_TB_CATCHHIGH,4);
            if(c->error)return c->error;
            m->catch_obj=cobj;m->adjusted_object=adj_obj;
            m->disp_frame=dframe;
            m->catchable=ct;m->copy_rva=(uint32_t)ct.copy_rva;
            break;
        }
    }
    return SE_OK;
}
static inline int se_cxx_search_frame64(SeCpu*c,uint64_t base,const SeCxxFuncInfo64*fi,
        int32_t state,uint64_t info,uint64_t object,SeCxxMatch64*m){
    return se_cxx_search_frame_bases64(c,base,base,fi,state,info,object,m);
}
/* C++ establisher frame is the live frame base, BEFORE virtual unwind undoes
 * stack allocation, matching the shared version-1 virtual-unwind primitive.
 * Calls during a partially executed prologue are bounded stops here; ordinary
 * frame-pointer/frameless post-prologue calls and chained records work. */
static inline int se_cxx_live_frame64(SeCpu*c,const SeUnwindImage64*img,
        const SeContext64*x,uint64_t*out){
    SeRuntimeFunction64 fn;uint64_t base;
    if(se_rtl_lookup_function_entry64(c,img,x->rip,&fn,&base))return SE_TARGET;
    uint64_t u=base+fn.unwind;
    unsigned ver=(unsigned)se_load(c,u,1),prolog=(unsigned)se_load(c,u+1,1);
    unsigned count=(unsigned)se_load(c,u+2,1),fr=(unsigned)se_load(c,u+3,1);
    if(c->error)return c->error;
    if((ver&7)!=1||x->rip-base-fn.begin<prolog)return SE_TARGET;
    for(unsigned depth=0;ver&32;depth++){
        if(depth>=32)return SE_TARGET;
        uint64_t chain=(u+4+2*count+3)&~UINT64_C(3);
        uint32_t next=(uint32_t)se_load(c,chain+8,4);
        if(c->error||!next)return SE_TARGET;
        u=base+next;ver=(unsigned)se_load(c,u,1);
        count=(unsigned)se_load(c,u+2,1);
        unsigned parent_fr=(unsigned)se_load(c,u+3,1);
        if(parent_fr)fr=parent_fr;
        if(c->error||(ver&7)!=1)return SE_TARGET;
    }
    if(fr&&!(fr&15))return SE_TARGET;
    if(fr){uint64_t off=(uint64_t)(fr>>4)*16;
        if(x->r[fr&15]<off)return SE_TARGET;
        *out=x->r[fr&15]-off;
    }else *out=x->rsp;
    return SE_OK;
}
/* Linked-list UnwindMap walk from cur down to target, emitting one action per
 * non-zero destructor funclet, innermost state first. */
static inline int se_cxx_emit_unwind64(SeCpu*c,uint64_t base,const SeCxxFuncInfo64*fi,
        int32_t cur,int32_t target,uint64_t frame,SeCxxPlan64*plan){
    unsigned guard=0;
    while(cur>target){
        if(cur<0||(uint32_t)cur>=fi->max_state)return SE_TARGET;
        if(++guard>4096)return SE_TARGET;
        uint64_t e=fi->unwind_map+(uint64_t)cur*SE_CXX_UM_SIZE;
        int32_t to=(int32_t)se_load(c,e+SE_CXX_UM_TOSTATE,4);
        uint32_t act=(uint32_t)se_load(c,e+SE_CXX_UM_ACTION,4);
        if(c->error)return c->error;
        if(to>=cur)return SE_TARGET;      /* unwind map must move downwards */
        if(plan->count>=SE_CXX_MAX_ACTIONS)return SE_TARGET;
        if(act){
            SeCxxAction64*a=&plan->acts[plan->count++];
            memset(a,0,sizeof *a);
            a->kind=SE_CXX_ACT_UNWIND;a->target=base+act;a->frame=frame;
            a->cur_state=cur;a->to_state=to;
        }
        cur=to;
    }
    return SE_OK;
}
/* A live catch funclet is invoked by the native EH bridge, so its native
 * sentinel is not a guest caller. Recover its actual parent CONTEXT before
 * walking outward; the catch PC still selects the parent's catch EH state.
 * Entries are innermost first. No guessed return addresses or stack writes. */
typedef struct {
    SeContext64 parent;
    uint64_t target, frame, funcinfo;
    int32_t try_low, try_high, catch_high;
} SeCxxCatchFrame64;
/* A host-entered cleanup has a native sentinel, not an original caller.
 * The exact post-return RSP identifies the owned callback activation. Search
 * may catch inside it; crossing an unwind cleanup stops, while a normal
 * exception-object destructor resumes its saved post-catch parent context. */
typedef struct {
    SeContext64 parent;
    uint64_t return_rsp;
    uint8_t can_escape;
} SeCxxCleanupFrame64;
static inline const SeCxxCleanupFrame64*se_cxx_cleanup_after64(
        const SeCxxCleanupFrame64*frames,unsigned n,const SeContext64*x){
    if(x->rip!=UINT64_C(0xfffffffffffffff1))return NULL;
    for(unsigned j=0;j<n;j++)if(x->rsp==frames[j].return_rsp)return &frames[j];
    return NULL;
}
/* Phase 1 + 2 in one outward walk from the throw context: frames without a
 * matching catch contribute their destructors (unwind to state -1); the frame
 * that matches contributes destructors down to its try block entry state and
 * then the catch funclet.  Only frames whose language handler is
 * __CxxFrameHandler3 or __GSHandlerCheck_EH (see SeCxxFrameHandlers64) are
 * C++ frames; __GSHandlerCheck/__C_specific_handler frames carry no C++ state
 * and pass by; any other handler is outside the declared profile (stop).
 * Without a scope callback this walk only reads guest state. With a callback,
 * real filter memory effects remain observable; no planned cleanup executes
 * before a complete handler search. Partial plans remain diagnostic only. */
static inline int se_cxx_plan_modules_scopes64(SeCpu*c,const SeUnwindImage64*legacy_img,const SeCxxFrameHandlers64*legacy_handlers,
        const SeCxxModule64*modules,size_t module_count,
        const SeContext64*at_throw,uint64_t object,uint64_t throw_info,uint64_t throw_base,
        const SeCxxCatchFrame64*parents,unsigned nparents,const SeCxxCleanupFrame64*cleanups,unsigned ncleanups,
        int(*scope)(SeCpu*,void*,const SeUnwindImage64*,const SeContext64*,const SeUnwindResult64*,SeCxxPlan64*),
        void*scope_context,SeCxxPlan64*plan){
    if(!c||!legacy_img||!legacy_handlers||!at_throw||!plan)return SE_TARGET;
    if((modules==NULL)!=(module_count==0))return c->error=SE_TARGET;
    memset(plan,0,sizeof *plan);plan->status=SE_CXX_PLAN_BAD_TABLES;
    if(!object||!throw_info){ /* throw; needs ROOT's active-exception state */
        plan->status=SE_CXX_PLAN_RETHROW;return c->error=SE_TARGET;
    }
    int32_t pmunwind=(int32_t)se_load(c,throw_info+4,4);
    if(c->error)return c->error;
    if(pmunwind<0)return c->error=SE_TARGET;
    if(pmunwind>0){plan->throw_unwind_target=throw_base+(uint32_t)pmunwind;
        plan->throw_object=object;}
    if(nparents>64||(!parents&&nparents)||ncleanups>64||(!cleanups&&ncleanups))return c->error=SE_TARGET;
    SeContext64 x=*at_throw;
    for(unsigned f=0;f<SE_CXX_MAX_FRAMES&&x.rip;f++){
        uint64_t frame_rip=x.rip;SeContext64 here=x,funclet_here=x;
        const SeUnwindImage64*img=legacy_img;
        const SeCxxFrameHandlers64*handlers=legacy_handlers;
        if(module_count){
            const SeCxxModule64*m;
            if(se_cxx_module_at64(c,modules,module_count,frame_rip,&m))return c->error;
            img=&m->module.image;handlers=&m->handlers;
        }
        const SeCxxCatchFrame64*parent=NULL;
        SeRuntimeFunction64 current;uint64_t current_base;
        int lookup=se_rtl_lookup_function_entry64(c,img,frame_rip,&current,&current_base);
        if(lookup!=SE_UNWIND_NOT_FOUND&&lookup!=SE_UNWIND_OK)return c->error=SE_TARGET;
        if(!lookup)for(unsigned j=0;j<nparents;j++){
            SeRuntimeFunction64 owner;uint64_t owner_base;
            const SeCxxModule64*owner_module=NULL;
            if(module_count&&se_cxx_module_at64(c,modules,module_count,parents[j].target,&owner_module))return c->error;
            if((!owner_module||owner_module->module.image.image_base==img->image_base)&&
               !se_rtl_lookup_function_entry64(c,img,parents[j].target,&owner,&owner_base)&&
               current_base==owner_base&&current.begin==owner.begin&&current.end==owner.end){
                uint64_t actual_frame;
                if(se_cxx_live_frame64(c,img,&funclet_here,&actual_frame))return c->error=c->error?c->error:SE_TARGET;
                if(actual_frame!=parents[j].frame)continue;
                parent=&parents[j];break;
            }
        }
        if(c->error)return c->error;
        /* Parent registers/stack describe the handling function, whereas its
         * current funclet PC supplies IPtoStateMap and excludes its own try. */
        uint64_t unwind_pc=frame_rip;
        if(parent){here=parent->parent;x=parent->parent;unwind_pc=x.rip;}
        SeUnwindResult64 u;int rc=se_rtl_virtual_unwind64(c,img,unwind_pc,&x,&u);
        if(rc==SE_UNWIND_NOT_FOUND){        /* leaf: return address at [rsp] */
            if(x.rsp>UINT64_MAX-8)return c->error=SE_TARGET;
            uint64_t ret=se_u64(c,x.rsp);
            if(c->error)return c->error;
            x.rsp+=8;x.rip=ret;
            const SeCxxCleanupFrame64*b=se_cxx_cleanup_after64(cleanups,ncleanups,&x);
            if(b){if(!b->can_escape){plan->status=SE_CXX_PLAN_CLEANUP_ESCAPE;return c->error=SE_TARGET;}x=b->parent;}
            continue;
        }
        if(rc)return c->error=SE_TARGET;
        const SeCxxCleanupFrame64*cleanup=se_cxx_cleanup_after64(cleanups,ncleanups,&x);
        if(cleanup&&cleanup->can_escape)x=cleanup->parent;
        uint64_t lh=u.language_handler;
        if(!lh){
            if(cleanup&&!cleanup->can_escape){plan->status=SE_CXX_PLAN_CLEANUP_ESCAPE;return c->error=SE_TARGET;}
            continue; /* plain frame */
        }
        /* Compressed FH4 tables are a different ABI, never parse as FH3. */
        if(handlers->frame_handler4&&lh==handlers->frame_handler4){
            plan->status=SE_CXX_PLAN_BAD_HANDLER;return c->error=SE_TARGET;
        }
        uint8_t gs_phase=3;
        if(lh==handlers->gs_handler||lh==handlers->gs_handler_eh){
            SeRuntimeFunction64 gs_fn;uint64_t gs_base;
            if(se_rtl_lookup_function_entry64(c,img,unwind_pc,&gs_fn,&gs_base)||
               se_gs_check64(c,gs_base,gs_fn.unwind,u.establisher_frame,
                   u.handler_data+(lh==handlers->gs_handler_eh?4:0),
                   handlers->security_cookie,&gs_phase))return c->error=c->error?c->error:SE_TARGET;
        }
        if(lh!=handlers->frame_handler3&&lh!=handlers->frame_handler4&&
           lh!=handlers->gs_handler_eh){
            if(lh!=handlers->gs_handler&&lh!=handlers->c_specific){
                plan->status=SE_CXX_PLAN_BAD_HANDLER;return c->error=SE_TARGET;
            }
            if(lh==handlers->c_specific&&scope){
                if(scope(c,scope_context,img,&here,&u,plan))return c->error=c->error?c->error:SE_TARGET;
                if(plan->status==SE_CXX_PLAN_HANDLED)return SE_OK;
            }
            if(cleanup&&!cleanup->can_escape){plan->status=SE_CXX_PLAN_CLEANUP_ESCAPE;return c->error=SE_TARGET;}
            continue; /* GS-only or non-handling C-specific frame */
        }
        uint32_t fi_rva=(uint32_t)se_load(c,u.handler_data,4);
        if(c->error)return c->error;
        SeCxxFuncInfo64 fi;
        if(se_cxx_read_funcinfo64(c,img->image_base,img->image_base+fi_rva,&fi)){
            plan->status=SE_CXX_PLAN_BAD_TABLES;return c->error=SE_TARGET;
        }
        int32_t state=-1;
        if(se_cxx_state_for_ip64(c,&fi,frame_rip,img->image_base,&state))return c->error;
        SeCxxMatch64 m;
        memset(&m,0,sizeof m);
        int search_rc=(gs_phase&1)?se_cxx_search_frame_bases64(c,img->image_base,throw_base,&fi,state,throw_info,object,&m):SE_OK;
        if(search_rc)return c->error=c->error?c->error:search_rc;
        if(m.catch_rva&&!(m.adjectives&SE_CXX_HT_REFERENCE)&&
           (m.catchable.properties&SE_CXX_CT_VIRTBASE))return c->error=SE_TARGET;
        uint64_t live_frame;
        if(parent)live_frame=parent->frame;
        else if(se_cxx_live_frame64(c,img,&here,&live_frame))return c->error=c->error?c->error:SE_TARGET;
        unsigned first_action=plan->count;
        if(m.catch_rva){                     /* this frame handles the throw */
            if((gs_phase&2)&&se_cxx_emit_unwind64(c,img->image_base,&fi,state,m.try_low,
                    live_frame,plan))return c->error=SE_TARGET;
            if(plan->count>=SE_CXX_MAX_ACTIONS)return c->error=SE_TARGET;
            SeCxxAction64*a=&plan->acts[plan->count++];
            memset(a,0,sizeof *a);
            for(unsigned k=first_action;k+1<plan->count;k++)plan->acts[k].context=here;
            a->context=here;a->kind=SE_CXX_ACT_CATCH;a->target=img->image_base+m.catch_rva;
            a->frame=live_frame;a->try_index=m.try_index;
            a->handler_index=m.handler_index;a->adjectives=m.adjectives;
            a->object=m.adjusted_object;a->catch_obj=m.catch_obj;
            a->copy_rva=m.copy_rva;a->catch_size=m.catchable.size;
            a->catch_properties=m.catchable.properties;
            a->cur_state=state;a->disp_frame=m.disp_frame;
            a->funcinfo=fi.funcinfo;a->try_low=m.try_low;a->try_high=m.try_high;a->catch_high=m.catch_high;
            plan->handler_frame=live_frame;plan->handler_context=here;
            if(parent&&m.try_low>parent->try_high&&m.catch_high<=parent->catch_high){
                plan->handler_context=funclet_here;plan->resume_rsp=funclet_here.rsp;
            }
            plan->status=SE_CXX_PLAN_HANDLED;   /* continuation: catch funclet RAX */
            return SE_OK;
        }
        if((gs_phase&2)&&se_cxx_emit_unwind64(c,img->image_base,&fi,state,-1,live_frame,plan))
            return c->error=SE_TARGET;
        for(unsigned k=first_action;k<plan->count;k++)plan->acts[k].context=here;
        if(cleanup&&!cleanup->can_escape){plan->status=SE_CXX_PLAN_CLEANUP_ESCAPE;return c->error=SE_TARGET;}
    }
    if(x.rip)return c->error=SE_TARGET; /* frame budget is not thread base */
    plan->status=SE_CXX_PLAN_NO_HANDLER;    /* caller owns last-chance delivery */
    return c->error=SE_TARGET;
}
static inline int se_cxx_plan_modules_boundaries64(SeCpu*c,const SeUnwindImage64*img,const SeCxxFrameHandlers64*handlers,
        const SeCxxModule64*modules,size_t nm,const SeContext64*at,uint64_t object,uint64_t info,uint64_t base,
        const SeCxxCatchFrame64*parents,unsigned np,const SeCxxCleanupFrame64*cleanups,unsigned nc,SeCxxPlan64*plan){
    return se_cxx_plan_modules_scopes64(c,img,handlers,modules,nm,at,object,info,base,parents,np,cleanups,nc,NULL,NULL,plan);
}
/* Compatibility entry point for standalone single-image contracts. */
static inline int se_cxx_plan_frames_boundaries64(SeCpu*c,const SeUnwindImage64*img,const SeCxxFrameHandlers64*handlers,
        const SeContext64*at,uint64_t object,uint64_t info,uint64_t base,
        const SeCxxCatchFrame64*parents,unsigned np,const SeCxxCleanupFrame64*cleanups,unsigned nc,SeCxxPlan64*plan){
    return se_cxx_plan_modules_boundaries64(c,img,handlers,NULL,0,at,object,info,base,parents,np,cleanups,nc,plan);
}
static inline int se_cxx_plan_frames_bases64(SeCpu*c,const SeUnwindImage64*img,const SeCxxFrameHandlers64*handlers,
        const SeContext64*at,uint64_t object,uint64_t info,uint64_t base,
        const SeCxxCatchFrame64*parents,unsigned nparents,SeCxxPlan64*plan){
    return se_cxx_plan_frames_boundaries64(c,img,handlers,at,object,info,base,parents,nparents,NULL,0,plan);
}
static inline int se_cxx_plan_bases64(SeCpu*c,const SeUnwindImage64*img,const SeCxxFrameHandlers64*handlers,
        const SeContext64*at,uint64_t object,uint64_t info,uint64_t base,SeCxxPlan64*plan){
    return se_cxx_plan_frames_bases64(c,img,handlers,at,object,info,base,NULL,0,plan);
}
static inline int se_cxx_plan64(SeCpu*c,const SeUnwindImage64*img,const SeCxxFrameHandlers64*handlers,
        const SeContext64*at,uint64_t object,uint64_t info,SeCxxPlan64*plan){
    return se_cxx_plan_bases64(c,img,handlers,at,object,info,img?img->image_base:0,plan);
}
/* Ordered execution of the plan through ROOT's funclet callback.  Any funclet
 * failure stops the walk; success is never invented. */
static inline int se_cxx_dispatch64(SeCpu*c,const SeUnwindImage64*img,const SeCxxFrameHandlers64*handlers,
        const SeContext64*at_throw,uint64_t object,uint64_t throw_info,
        int (*call)(void*,uint64_t,uint64_t),void*call_ctx,SeCxxPlan64*plan){
    if(!call)return SE_TARGET;
    int rc=se_cxx_plan64(c,img,handlers,at_throw,object,throw_info,plan);
    if(rc)return rc;
    for(unsigned k=0;k<plan->count;k++){
        SeCxxAction64*a=&plan->acts[k];
        if(a->kind!=SE_CXX_ACT_UNWIND&&a->kind!=SE_CXX_ACT_CATCH)return SE_TARGET;
        if(a->kind==SE_CXX_ACT_CATCH&&k+1!=plan->count)return SE_TARGET; /* catch is last */
        int r=call(call_ctx,a->target,a->frame);
        if(r)return c->error=SE_TARGET;
    }
    return SE_OK;
}
/* x64 catch funclets return the resume RIP in RAX, so the continuation cannot
 * come from the static tables: ROOT records it here after the catch funclet. */
static inline int se_cxx_plan_resume64(SeCxxPlan64*plan,uint64_t catch_funclet_rax){
    if(!plan||plan->status!=SE_CXX_PLAN_HANDLED||!catch_funclet_rax)return SE_TARGET;
    plan->continuation=catch_funclet_rax;
    return SE_OK;
}
#endif
