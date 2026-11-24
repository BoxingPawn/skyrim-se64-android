/* Historical synthetic per-native-thread void(void) callback list.
 * This is NOT the UCRT _register_thread_local_exe_atexit_callback export:
 * that export stores one module callback used for primary-thread process
 * exit (ucrt/startup/exit.cpp; see crtexit64.h). Do not route that import to
 * this list despite the legacy helper name below. Actual PE thread-detach
 * TLS callbacks take (module, DLL_THREAD_DETACH, NULL), in loader order; see
 * module_thread_detach64.h and the guest_threads.h orderly-exit hook.
 * The synthetic list is retained only for its existing isolated contracts.
 * It drains LIFO on its owning native thread; it proves no UCRT export or
 * original guest-thread lifecycle behavior. */
#ifndef SE64_THREAD_EXITS64_H
#define SE64_THREAD_EXITS64_H
#include "crt.h"
#include "threads.h"
enum{SE_TLEXIT_MAX=32,SE_TLEXIT_THREADS=64};
typedef struct{uint64_t targets[SE_TLEXIT_MAX];unsigned count;}SeThreadExitList;
typedef struct{
 pthread_mutex_t gate;pthread_key_t key;int key_ready;
 SeThreadExitList*lists[SE_TLEXIT_THREADS];unsigned list_count;
}SeThreadExits;
static inline int se_tlexits_setup(SeThreadExits*p){
 memset(p,0,sizeof(*p));
 if(pthread_mutex_init(&p->gate,NULL))return -1;
 if(pthread_key_create(&p->key,NULL)){pthread_mutex_destroy(&p->gate);return -1;}
 p->key_ready=1;return 0;
}
static inline void se_tlexits_destroy(SeThreadExits*p){
 if(!p->key_ready)return;
 pthread_mutex_lock(&p->gate);
 for(unsigned i=0;i<p->list_count;++i)free(p->lists[i]);
 p->list_count=0;p->key_ready=0;
 pthread_mutex_unlock(&p->gate);
 pthread_key_delete(p->key);pthread_mutex_destroy(&p->gate);
}
/* Caller must hold no other lock; called on the registering thread. */
static inline int se_tlexit_register(SeCpu*c,SeThreadExits*p,uint64_t target){
 if(!p->key_ready||!target)return c->error=SE_TARGET;
 pthread_mutex_lock(&p->gate);
 SeThreadExitList*list=pthread_getspecific(p->key);
 if(!list){
  if(p->list_count>=SE_TLEXIT_THREADS){pthread_mutex_unlock(&p->gate);return c->error=SE_TARGET;}
  list=calloc(1,sizeof(*list));
  if(!list){pthread_mutex_unlock(&p->gate);return c->error=SE_TARGET;}
  p->lists[p->list_count++]=list;
  if(pthread_setspecific(p->key,list)){free(list);--p->list_count;pthread_mutex_unlock(&p->gate);return c->error=SE_TARGET;}
 }
 if(list->count>=SE_TLEXIT_MAX){pthread_mutex_unlock(&p->gate);return c->error=SE_TARGET;}
 list->targets[list->count++]=target;
 pthread_mutex_unlock(&p->gate);return SE_OK;
}
/* Run and drain the CALLING thread's list, LIFO. Called on the exiting thread.
 * A callback error stops the run and propagates; already-run callbacks stay
 * run. An empty list is a no-op success. */
static inline int se_tlexits_run(SeCpu*c,SeThreadExits*p){
 if(!p->key_ready)return c->error=SE_TARGET;
 for(;;){
  pthread_mutex_lock(&p->gate);
  SeThreadExitList*list=pthread_getspecific(p->key);
  if(!list||!list->count){pthread_mutex_unlock(&p->gate);return SE_OK;}
  uint64_t target=list->targets[--list->count];
  pthread_mutex_unlock(&p->gate);
  if(se_crt_callback(c,target))return c->error;
 }
}
/* Legacy synthetic registrar: void return, RAX untouched. Never route the
 * actual UCRT module registrar here; use crtexit64.h. */
static inline int se_register_thread_local_exe_atexit_import64(SeCpu*c,SeThreadExits*p){
 uint64_t target=se_winarg(c,0);if(c->error)return c->error;
 if(se_tlexit_register(c,p,target))return c->error;
 c->rip=se_load(c,c->r[4],8);if(c->error)return c->error;c->r[4]+=8;return SE_OK;
}
/* UCRT thread exit with callbacks first: _endthreadex(code) after the list. */
static inline int se_endthreadex_tlexits_import64(SeCpu*c,SeThreadExits*p){
 uint64_t code=se_winarg(c,0);if(c->error)return c->error;
 if(se_tlexits_run(c,p))return c->error;
 c->r[1]=(uint32_t)code;return c->error=SE_GUEST_THREAD_EXIT;
}
#endif
