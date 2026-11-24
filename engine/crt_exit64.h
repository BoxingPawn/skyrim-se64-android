/* UCRT process/thread termination imports (typed headers, no UCRT oracle).
 * Family ranked by static reachability from the hot gameplay functions
 * (work/se64-glm-imports census 2026-11-02): exit, _exit, _cexit, _c_exit,
 * abort, terminate, _endthread, _register_thread_local_exe_atexit_callback,
 * _crt_at_quick_exit - all IAT thunks the device driver leaves unrouted
 * (unresolved_original_dispatch stops).
 * Semantics from Microsoft docs / UCRT behaviour:
 *  - exit(code): run the registered thread-local exe atexit callbacks of the
 *    calling thread in reverse registration order, flush every registry
 *    stream, then terminate: the static profile has no guest continuation
 *    after process exit, so the import ends in an explicit SE_TARGET stop
 *    with rip=thunk marker. Nothing is invented as "success".
 *  - _exit(code): immediate termination, no callbacks, no flush (docs).
 *  - _cexit(): callbacks + stream flush, then RETURNS 0 to the guest.
 *  - _c_exit(): quick cleanup without callbacks/flush, returns 0.
 *  - abort(): SIGABRT path, no flush/cleanup, explicit stop.
 *  - terminate(): default handler calls abort: explicit stop.
 *  - _endthread(): calling guest thread ends: explicit stop.
 *  - _register_thread_local_exe_atexit_callback(cb): stores cb for the
 *    calling thread (identified by its SeCpu address, the turn identity used
 *    by the driver); returns 0. NULL/overflow is the UCRT invalid-parameter
 *    path: explicit stop.
 *  - _crt_at_quick_exit(f): registers a quick-exit table slot, returns 0.
 * On a stop, guest registers/flags/memory/LastError are untouched. */
#ifndef SE64_CRT_EXIT64_H
#define SE64_CRT_EXIT64_H
#include "crt.h"
#include "file_streams64.h"
enum{SE_CRT_EXIT_CB=16,SE_CRT_QUICK_CB=8};
typedef struct{uint64_t owner;uint64_t target[SE_CRT_EXIT_CB];unsigned count;
 uint64_t quick[SE_CRT_QUICK_CB];unsigned quick_count;}SeCrtExit64;
static inline void se_crt_exit_setup64(SeCrtExit64*s){memset(s,0,sizeof(*s));}
static inline int se_crt_exit_flush64(SeCpu*c,const SeStreams64*streams){
 if(!streams)return SE_OK;
 for(unsigned i=0;i<streams->count;++i)if(fflush(streams->streams[i].stream))return c->error=SE_TARGET;
 return SE_OK;
}
static inline int se_crt_exit_callbacks64(SeCpu*c,SeCrtExit64*s){
 while(s->count){uint64_t target=s->target[--s->count];
  if(se_crt_callback(c,target))return c->error;}
 return SE_OK;
}
static inline int se_exit_import64(SeCpu*c,SeCrtExit64*s,const SeStreams64*streams,uint64_t thunk){
 uint64_t owner=(uint64_t)(uintptr_t)c;unsigned keep=0;
 SeCrtExit64 run=*s;se_crt_exit_setup64(s);
 for(unsigned i=0;i<run.count;++i)if(run.owner==owner)run.target[keep++]=run.target[i]; /* calling thread only */
 run.count=keep;
 if(se_crt_exit_callbacks64(c,&run))return c->error;
 int flush=se_crt_exit_flush64(c,streams);if(flush)return flush;
 c->rip=thunk;return c->error=SE_TARGET; /* terminal: process exit */
}
static inline int se__exit_import64(SeCpu*c,uint64_t thunk){
 c->rip=thunk;return c->error=SE_TARGET; /* no callbacks, no flush */
}
static inline int se_cexit_import64(SeCpu*c,SeCrtExit64*s,const SeStreams64*streams){
 uint64_t owner=(uint64_t)(uintptr_t)c;unsigned keep=0;
 SeCrtExit64 run=*s;
 for(unsigned i=0;i<run.count;++i)if(run.owner==owner)run.target[keep++]=run.target[i];
 run.count=keep;
 if(se_crt_exit_callbacks64(c,&run))return c->error;
 s->count=0; /* consumed: atexit-style callbacks run once */
 if(se_crt_exit_flush64(c,streams))return c->error;
 return se_crt_return(c,0);
}
static inline int se_c__exit_import64(SeCpu*c){
 return se_crt_return(c,0); /* quick cleanup: nothing registered here */
}
static inline int se_abort_import64(SeCpu*c,uint64_t thunk){
 c->rip=thunk;return c->error=SE_TARGET; /* SIGABRT: no cleanup */
}
static inline int se_terminate_import64(SeCpu*c,uint64_t thunk){
 c->rip=thunk;return c->error=SE_TARGET; /* default handler -> abort */
}
static inline int se_endthread_import64(SeCpu*c,uint64_t thunk){
 c->rip=thunk;return c->error=SE_TARGET; /* calling thread ends */
}
static inline int se_register_tls_atexit_import64(SeCpu*c,SeCrtExit64*s){
 uint64_t cb=se_winarg(c,0);if(c->error)return c->error;
 if(!cb||!s||s->count>=SE_CRT_EXIT_CB)return c->error=SE_TARGET; /* invalid-parameter path */
 s->owner=(uint64_t)(uintptr_t)c;s->target[s->count++]=cb;
 return se_crt_return(c,0);
}
static inline int se_crt_at_quick_exit_import64(SeCpu*c,SeCrtExit64*s){
 uint64_t cb=se_winarg(c,0);if(c->error)return c->error;
 if(!cb||!s||s->quick_count>=SE_CRT_QUICK_CB)return c->error=SE_TARGET;
 s->quick[s->quick_count++]=cb;
 return se_crt_return(c,0);
}
#endif
