/* Typed Win64 UCRT process-exit / onexit / failure-report imports. Independent
 * implementation. Termination is host-observed: the thunk returns the status
 * SE_PROCESS_EXIT (never fakes a guest return) with the exit code stored in
 * SeCrtExit64; guest registers/flags/memory/LastError are left unchanged at the
 * stop point. exit/_cexit run the crt.h guest atexit table via
 * se_crt_exit_callbacks (counter at CRT_EXITS, vector at CRT_EXITV, LIFO, cap
 * CRT_EXIT_MAX). _execute_onexit_table operates on the UCRT three-pointer guest
 * table {first,last,end} LIFO, NULLing executed entries and resetting _last.
 * abort models the default-SIGABRT path (no signal thunks in this profile) as
 * exit code 3; terminate routes to the same code. _invalid_parameter_noinfo,
 * _invalid_parameter_noinfo_noreturn, _wassert, _purecall and __std_terminate
 * log and stop: the real CRT invokes the invalid-parameter handler/fastfail.
 * _seh_filter_exe/_seh_filter_dll implement the documented Win32 filter
 * decision from the filter arguments (exception code, EXCEPTION_POINTERS*):
 * EXCEPTION_EXECUTE_HANDLER(1) for STATUS_STACK_BUFFER_OVERRUN, else
 * EXCEPTION_CONTINUE_SEARCH(0). UCRT qsort.cpp/onexit.cpp/seh source not
 * fetchable this round (network disabled): table field semantics and the
 * no-SIGABRT abort model are documented deviations. round21:se64-glm-crtexit */
#ifndef SE64_CRTEXIT64_H
#define SE64_CRTEXIT64_H
#include "runtime.h"
#include "abi.h"
#include "crt.h"
#include <stdio.h>
#include <stdatomic.h>
enum { SE_PROCESS_EXIT=512 /* distinct from every SE_* status (256 thread exit, 257 tail pending, 769 thread CRT return) and Win32 values */ };
enum { SE_EXIT_EXIT=1,SE_EXIT_QUICK=2,SE_EXIT__EXIT=3,SE_EXIT__C_EXIT=4,SE_EXIT_ABORT=5,SE_EXIT_TERMINATE=6,SE_EXIT_UNHANDLED=7,SE_EXIT_TERMINATE_PROCESS=8 };
#define SE_CRTEXIT_TABLE_MAX 256
typedef struct SeCrtExit64 {
    uint64_t exit_code;             /* valid when SE_PROCESS_EXIT was returned */
    unsigned exit_kind,exits;       /* kind enum of the last termination, count */
    uint64_t quick_exit[SE_CRTEXIT_TABLE_MAX];unsigned quick_count;
    uint64_t tls_exe_atexit;unsigned tls_registered; /* exactly one slot: UCRT fast-fails on a second registration */
    /* Optional embedding flush of the explicitly owned stream inventory;
     * NULL declares an empty inventory. Called AFTER guest cleanup. */
    int (*flush)(SeCpu*,void*);void*flush_context;
    unsigned cleanup_running;
    atomic_uint stopped; /* cooperative process stop, visible at every dispatch */
} SeCrtExit64;
static inline int se_crtexit_stop64(SeCpu*c,const char*what,uint64_t detail){
    fprintf(stderr,"se64_crtexit: %s rip=0x%llx detail=0x%llx\n",what,(unsigned long long)c->rip,(unsigned long long)detail);fflush(stderr);
    return c->error=SE_TARGET;
}
static inline int se_process_exit64(SeCpu*c,SeCrtExit64*s,unsigned kind,uint64_t code){
    s->exit_code=(uint32_t)code;s->exit_kind=kind;++s->exits;
    fprintf(stderr,"se64_crtexit: process exit kind=%u code=%llu\n",kind,(unsigned long long)(uint32_t)code);fflush(stderr);
    atomic_store_explicit(&s->stopped,1,memory_order_release);
    return SE_PROCESS_EXIT;
}
static inline int se_process_exit_pending64(const SeCrtExit64*s){
    return atomic_load_explicit(&s->stopped,memory_order_acquire)!=0;
}
/* Owned single-process HANDLE profile: GetCurrentProcess() is the exact
 * full-width pseudo handle -1. Foreign/unknown processes remain explicit
 * stops; this never forwards a guest HANDLE/PID to a host kill operation.
 * Self-termination has no guest return and skips CRT/DLL/stream cleanup. */
static inline int se_terminate_process_import64(SeCpu*c,SeCrtExit64*s){
    if(c->error)return c->error;
    if(!s)return c->error=SE_TARGET;
    uint64_t process=se_winarg(c,0);uint32_t code=(uint32_t)se_winarg(c,1);
    if(c->error)return c->error;
    if(process!=UINT64_MAX)return c->error=SE_TARGET;
    return se_process_exit64(c,s,SE_EXIT_TERMINATE_PROCESS,code);
}
/* Native executable/Android EXEC-driver boundary only, never an in-process
 * library embedding. A genuine terminal status ends this owned process and
 * all its native guest threads without running native libc atexit handlers.
 * Guest CRT cleanup has already run on exit(); TerminateProcess/_exit skip
 * it intentionally. POSIX wait status carries 8 bits; retain/log the DWORD. */
static inline int se_process_host_finish64(const SeCrtExit64*s,int status){
    if(status!=SE_PROCESS_EXIT||!s||!se_process_exit_pending64(s))return status;
    uint32_t code=(uint32_t)s->exit_code;
    fprintf(stderr,"se64_process_exit guest_code=%u host_code=%u kind=%u native_process=1\n",code,code&255u,s->exit_kind);
    fflush(stderr);
    _Exit((int)(code&255u));
}
static inline int se_exit_import64(SeCpu*c,SeCrt*crt,SeCrtExit64*s){
    if(c->error)return c->error;
    if(!crt||!s||s->cleanup_running)return c->error=SE_TARGET;
    uint64_t code=se_winarg(c,0);
    /* Validate the process registry and callback stack before consuming any
     * handlers. Callback failures have real partial effects, never rollback. */
    uint64_t count=se_load(c,crt->base+CRT_EXITS,8);if(c->error)return c->error;
    if(count>CRT_EXIT_MAX)return c->error=SE_MEMORY;
    if(count&&!se_ptr(c,crt->base+CRT_EXITV,(size_t)count*8,0))return c->error;
    if(count||s->tls_exe_atexit){
        if(c->r[4]<48||(c->r[4]&15)!=8)return c->error=SE_ALIGNMENT;
        if(!se_ptr(c,c->r[4]-48,48,1))return c->error;
    }
    s->cleanup_running=1;
    /* UCRT common_exit: dynamic TLS callback(NULL,DLL_PROCESS_DETACH,NULL)
     * precedes process atexit/onexit. No fabricated return from exit itself.
     * https://learn.microsoft.com/cpp/c-runtime-library/reference/exit-exit-exit */
    if(s->tls_exe_atexit){
        c->r[1]=0;c->r[2]=0;c->r[8]=0;
        if(se_crt_callback(c,s->tls_exe_atexit))return c->error;
    }
    int rc=se_crt_exit_callbacks(c,crt);if(rc)return rc; /* atexit/onexit table, LIFO */
    if(s->flush&&(rc=s->flush(c,s->flush_context)))return c->error=rc;
    s->cleanup_running=0;
    return se_process_exit64(c,s,SE_EXIT_EXIT,code);
}
static inline int se_cexit_import64(SeCpu*c,SeCrt*crt){
    if(c->error)return c->error;
    int rc=se_crt_exit_callbacks(c,crt);if(rc)return rc;
    return se_crt_return(c,0);
}
static inline int se__exit_import64(SeCpu*c,SeCrtExit64*s){
    if(c->error)return c->error; /* no atexit/onexit, no stream flush */
    return se_process_exit64(c,s,SE_EXIT__EXIT,se_winarg(c,0));
}
/* _c_exit is the "quick cleanup" counterpart of _cexit: it runs no atexit/
 * onexit handlers and does not flush streams, but it also does NOT terminate
 * the process - it returns to the caller (Microsoft docs: quick cleanup,
 * returns). The guest-visible part of that path is therefore only the return;
 * the CRT-internal terminator tables are not modelled here. round21 change
 * from "terminates with the exit code": that is _exit, not _c_exit. */
static inline int se__c_exit_import64(SeCpu*c,SeCrtExit64*s){
    if(c->error)return c->error;
    (void)s;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error; /* validate the return slot */
    return se_crt_return(c,0);
}
static inline int se_abort_import64(SeCpu*c,SeCrtExit64*s){
    if(c->error)return c->error; /* default SIGABRT disposition: exit code 3; signal thunks are outside this profile */
    return se_process_exit64(c,s,SE_EXIT_ABORT,3);
}
static inline int se_terminate_import64(SeCpu*c,SeCrtExit64*s){
    if(c->error)return c->error; /* unhandled std::terminate -> abort() -> 3 */
    return se_process_exit64(c,s,SE_EXIT_TERMINATE,3);
}
static inline int se__crt_at_quick_exit_import64(SeCpu*c,SeCrtExit64*s){
    if(c->error)return c->error;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
    uint64_t fn=se_winarg(c,0);
    if(!fn)return se_crt_return(c,1); /* documented failure, nonzero */
    if(s->quick_count>=SE_CRTEXIT_TABLE_MAX){se_capacity_stop64(c,"quick_exit_callbacks",s->quick_count,SE_CRTEXIT_TABLE_MAX,1);return c->error;}
    s->quick_exit[s->quick_count++]=fn; /* executed only by quick_exit, owned by the host */
    return se_crt_return(c,0);
}
/* The UCRT keeps exactly one thread-local-exe atexit callback per module:
 * a second registration is a fast-fail, modelled as an explicit stop with the
 * guest state frozen. Per-thread teardown delivery is owned by the host. */
static inline int se__register_thread_local_exe_atexit_callback_import64(SeCpu*c,SeCrtExit64*s){
    if(c->error)return c->error;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
    uint64_t fn=se_winarg(c,0);
    if(s->tls_registered)return se_crtexit_stop64(c,"_register_thread_local_exe_atexit_callback: second registration fast-fail",fn);
    s->tls_exe_atexit=fn;s->tls_registered=1;
    return se_crt_return(c,0);
}
/* UCRT _onexit_table_t { _onexit_t _first,_last,_end } at +0/+8/+16.
 * Registered entries occupy [begin,last); they execute LIFO, each executed slot
 * is NULLed, then _last resets to begin. This is the raw-pointer profile used
 * by crt.h registration, not UCRT's private pointer encoding or realloc. */
static inline int se__execute_onexit_table_import64(SeCpu*c){
    if(c->error)return c->error;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
    uint64_t table=se_winarg(c,0);
    if(!table||!se_ptr(c,table,24,1))return c->error=SE_MEMORY;
    uint64_t begin=se_load(c,table,8),last=se_load(c,table+8,8),end=se_load(c,table+16,8);if(c->error)return c->error;
    if((begin|end|last)&7||begin>end||last<begin||last>end||(end-begin)/8>CRT_EXIT_MAX)return c->error=SE_TARGET;
    if(last>begin&&!se_ptr(c,begin,(size_t)(last-begin),1))return c->error;
    if(last>begin){
        if(c->r[4]<48||(c->r[4]&15)!=8)return c->error=SE_ALIGNMENT;
        if(!se_ptr(c,c->r[4]-48,48,1))return c->error;
    }
    while(last>begin){
        if(++c->steps>c->step_limit)return c->error=SE_STEPS;
        last-=8;
        uint64_t target=se_load(c,last,8);if(c->error)return c->error;
        se_store(c,last,0,8);if(c->error)return c->error;
        se_store(c,table+8,last,8);if(c->error)return c->error;
        if(target&&se_crt_callback(c,target))return c->error;
        /* A callback may register another entry in this same bounded table. */
        last=se_load(c,table+8,8);if(c->error)return c->error;
        if(last<begin||last>end||(last&7))return c->error=SE_TARGET;
    }
    return se_crt_return(c,0);
}
/* The real CRT invokes the invalid-parameter handler or fastfails: log + stop. */
static inline int se__invalid_parameter_noinfo_import64(SeCpu*c){if(c->error)return c->error;return se_crtexit_stop64(c,"_invalid_parameter_noinfo",0);}
static inline int se__invalid_parameter_noinfo_noreturn_import64(SeCpu*c){if(c->error)return c->error;return se_crtexit_stop64(c,"_invalid_parameter_noinfo_noreturn",0);}
static inline int se__purecall_import64(SeCpu*c){if(c->error)return c->error;return se_crtexit_stop64(c,"_purecall",0);}
static inline int se__std_terminate_import64(SeCpu*c){if(c->error)return c->error;return se_crtexit_stop64(c,"__std_terminate",0);}
static inline int se__wassert_import64(SeCpu*c){
    if(c->error)return c->error;
    uint64_t expression=se_winarg(c,0),file=se_winarg(c,1),line=se_winarg(c,2);
    fprintf(stderr,"se64_crtexit: _wassert rip=0x%llx line=%llu expr=\"",(unsigned long long)c->rip,(unsigned long long)line);
    for(unsigned i=0;i<128;++i){unsigned ch=(unsigned)se_load(c,expression+(uint64_t)i*2,2);if(c->error)break;if(!ch)break;fputc(ch<128?(int)ch:'?',stderr);}
    fprintf(stderr,"\" file=\"");
    for(unsigned i=0;i<128;++i){unsigned ch=(unsigned)se_load(c,file+(uint64_t)i*2,2);if(c->error)break;if(!ch)break;fputc(ch<128?(int)ch:'?',stderr);}
    fprintf(stderr,"\"\n");fflush(stderr);
    if(c->error)return c->error;
    return c->error=SE_TARGET;
}
enum { SE_EXCEPTION_CONTINUE_SEARCH=0,SE_EXCEPTION_EXECUTE_HANDLER=1 };
#define SE_STATUS_STACK_BUFFER_OVERRUN UINT32_C(0xC0000409)
/* Filter contract: __except(_seh_filter_exe(GetExceptionCode(),GetExceptionInformation())).
 * Fail-fast /GS overrun is handled by the CRT frame, everything else continues
 * the search. EXE and DLL variants share the decision. */
static inline int se_seh_filter_import64(SeCpu*c){
    if(c->error)return c->error;
    uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
    uint32_t code=(uint32_t)se_winarg(c,0);
    uint64_t info=se_winarg(c,1);
    if(!se_ptr(c,info,16,0))return c->error=SE_MEMORY;
    return se_crt_return(c,code==SE_STATUS_STACK_BUFFER_OVERRUN?SE_EXCEPTION_EXECUTE_HANDLER:SE_EXCEPTION_CONTINUE_SEARCH);
}
static inline int se__seh_filter_exe_import64(SeCpu*c){return se_seh_filter_import64(c);}
static inline int se__seh_filter_dll_import64(SeCpu*c){return se_seh_filter_import64(c);}
#endif
