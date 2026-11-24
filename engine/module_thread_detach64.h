/* Ordered PE module TLS/DllMain thread-detach notifications. Embedding owns
 * the verified module-initialization order and calls add only after successful
 * PROCESS_ATTACH. Modules must be frozen while a thread exits; generic loader
 * lock/reentrant LoadLibrary, FLS and SEH are outside this profile.
 * UCRT's module EXE atexit slot is NOT inserted here: it is the primary-thread
 * process-exit callback, not a per-thread LIFO registration (ucrt/startup/exit.cpp).
 * For DLLs: reverse completed-initialization order, TLS array in forward
 * order, then DllMain(base,DLL_THREAD_DETACH,NULL). EXE TLS is delivered last.
 * Sources: Microsoft PE TLS/DllMain docs; Wine loader.c LdrShutdownThread /
 * MODULE_InitDLL and call_tls_callbacks provide an independent order model. */
#ifndef SE64_MODULE_THREAD_DETACH64_H
#define SE64_MODULE_THREAD_DETACH64_H
#include "guest_callback64.h"
enum{SE_DETACH_MODULES64=16,SE_DETACH_CALLBACKS64=64,SE_DLL_THREAD_DETACH64=3};
typedef struct{uint64_t base,entry,tls[SE_DETACH_CALLBACKS64];unsigned count,disabled,exe;}SeDetachModule64;
typedef struct{SeDetachModule64 modules[SE_DETACH_MODULES64];unsigned count;}SeModuleThreadDetach64;
static inline int se_module_detach_add64(SeCpu*c,SeModuleThreadDetach64*p,uint64_t base,
 uint64_t entry,uint64_t tls_array,int exe,int disabled){
 if(c->error)return c->error;
 if(!p||!base||p->count>=SE_DETACH_MODULES64||(exe&&entry))return c->error=SE_TARGET;
 for(unsigned i=0;i<p->count;++i)if(p->modules[i].base==base||(exe&&p->modules[i].exe))return c->error=SE_TARGET;
 SeDetachModule64 next={.base=base,.entry=entry,.disabled=disabled!=0,.exe=exe!=0};
 if(tls_array){
  for(unsigned i=0;;++i){
   if(tls_array>UINT64_MAX-(uint64_t)i*8)return c->error=SE_MEMORY;
   uint64_t target=se_load(c,tls_array+(uint64_t)i*8,8);if(c->error)return c->error;
   if(!target)break;
   if(i==SE_DETACH_CALLBACKS64)return c->error=SE_TARGET;
   next.tls[next.count++]=target;
  }
 }
 /* DisableThreadLibraryCalls cannot suppress static TLS notifications. */
 if(disabled&&next.count)return c->error=SE_TARGET;
 p->modules[p->count++]=next;return SE_OK;
}
static inline int se_module_thread_detach64(SeCpu*c,const SeModuleThreadDetach64*p){
 if(c->error)return c->error;
 if(!p||p->count>SE_DETACH_MODULES64)return c->error=SE_TARGET;
 int has_callbacks=0;
 for(unsigned i=0;i<p->count;++i){
  const SeDetachModule64*m=&p->modules[i];
  if(!m->base||m->count>SE_DETACH_CALLBACKS64||m->exe>1||m->disabled>1||(m->exe&&m->entry))return c->error=SE_TARGET;
  for(unsigned j=0;j<m->count;++j)if(!m->tls[j])return c->error=SE_TARGET;
  if(!m->disabled&&(m->count||m->entry))has_callbacks=1;
 }
 if(has_callbacks&&se_guest_callback_preflight64(c))return c->error;
 /* EXE callbacks last even when the EXE record was registered after a DLL. */
 for(unsigned pass=0;pass<2;++pass)for(unsigned n=p->count;n>0;--n){
  const SeDetachModule64*m=&p->modules[n-1];if(m->disabled||m->exe!=pass)continue;
  if(m->count>SE_DETACH_CALLBACKS64)return c->error=SE_TARGET;
  const uint64_t args[3]={m->base,SE_DLL_THREAD_DETACH64,0};
  for(unsigned i=0;i<m->count;++i)if(se_guest_callback64(c,m->tls[i],args))return c->error;
  /* DllMain return value is ignored for THREAD_DETACH. */
  if(m->entry&&se_guest_callback64(c,m->entry,args))return c->error;
 }
 return SE_OK;
}
#endif
