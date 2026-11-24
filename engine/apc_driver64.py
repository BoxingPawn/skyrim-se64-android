"""Root-owned routing adapter for the contracted APC/ordered-detach helpers.
Worker does not edit child_pool_probe.py or prepare_pool_probe.py. Root may
call patch_apc_driver64(source) at the END of patch_driver and add STAGED below
to prepare's tuple. Anchor mismatches fail closed. No proprietary code here.
Only post-prefix APC delivery is enabled; pre-prefix Sleep keeps its profile.
"""
STAGED=('guest_callback64.h','apc64.h','alertable_wait64.h','file_apc64.h','module_thread_detach64.h')

def patch_apc_driver64(source):
 def replace(old,new):
  nonlocal source
  if source.count(old)!=1:raise ValueError('APC adapter anchor count !=1: '+old[:100])
  source=source.replace(old,new,1)
 replace('#include "file_async64.h"','#include "file_async64.h"\n#include "file_apc64.h"\n#include "alertable_wait64.h"\n#include "module_thread_detach64.h"')
 adapter=r'''
/* APC identity is the existing certified Win64 current-thread provider. */
static uint64_t child_thread_id_provider(void*);
static SeApc64 child_apcs64;static pthread_once_t child_apcs_once64=PTHREAD_ONCE_INIT;static int child_apcs_error64;
static SeModuleThreadDetach64 child_detach_modules64;static int child_detach_main64;
static void child_apcs_setup64(void){child_apcs_error64=se_apc_setup64(&child_apcs64,child_thread_id_provider,NULL);}
static int child_apcs_ensure64(SeCpu*c){
 if(pthread_once(&child_apcs_once64,child_apcs_setup64)||child_apcs_error64)return c->error=SE_TARGET;return SE_OK;
}
static int child_orderly_detach64(void*context,SeCpu*c,uint32_t id,uint32_t code){
 (void)context;(void)code;
 if(child_apcs_ensure64(c))return c->error;
 /* Pinned main-image TLS callback vector (empty in the supplied original).
  * Do not confuse UCRT's process-exit registration with thread callbacks.
  * Guest redist modules have no proved PROCESS_ATTACH inventory in this
  * harness and are not silently admitted as loader-initialized DLLs. */
 if(!child_detach_main64){
  if(se_module_detach_add64(c,&child_detach_modules64,UINT64_C(0x140000000),0,UINT64_C(0x141766fc0),1,0))return c->error;
  child_detach_main64=1;
 }
 if(se_apc_close_owner64(c,&child_apcs64,id))return c->error;
 if(se_module_thread_detach64(c,&child_detach_modules64))return c->error;
 uint64_t mutex_tid=0;if(se_mutex_thread_id64(c,&child_mutexes,&mutex_tid))return c->error;
 if(!se_mutex_can_exit64(&child_mutexes,mutex_tid))return c->error=SE_TARGET;
 return SE_OK;
}
'''
 replace('static int child_exit_thread(SeCpu*c){',adapter+'static int child_exit_thread(SeCpu*c){')
 # Mutex exit preflight follows guest detach rather than rejecting a mutex
 # which a real TLS destructor may release. Native owner publishes completion
 # only after the lifecycle hook succeeds.
 replace(' uint64_t mutex_tid=0;if(se_mutex_thread_id64(c,&child_mutexes,&mutex_tid)){se64_fatalstop64(c,"ExitThread");return c->error;}\n if(!se_mutex_can_exit64(&child_mutexes,mutex_tid)){se64_fatalstop64(c,"ExitThread");return c->error=SE_TARGET;}\n','')
 replace(' uint64_t mutex_tid=0;if(se_mutex_thread_id64(c,&child_mutexes,&mutex_tid)){se64_fatalstop64(c,"_endthreadex");return c->error;}\n if(!se_mutex_can_exit64(&child_mutexes,mutex_tid)){se64_fatalstop64(c,"_endthreadex");return c->error=SE_TARGET;}\n','')
 replace(' if(!rc&&child_dispatch_armed&&c->execution_context!=&main_guest_turn&&c->rip==guest_threads.config.return_pc){\n  uint64_t tid=0;\n  if(se_mutex_thread_id64(c,&child_mutexes,&tid)||!se_mutex_can_exit64(&child_mutexes,tid))rc=c->error=SE_TARGET;\n }','')
 replace('.stack32_vm=&child_stack32_vm};','.stack32_vm=&child_stack32_vm,.detach=child_dispatch_armed?child_orderly_detach64:NULL};')
 replace(' if((uint32_t)alertable){c->rip=UINT64_C(0x7001000040);return c->error=SE_TARGET;}', ''' if((uint32_t)alertable){
  if(!child_after_strict_prefix||child_apcs_ensure64(c))return c->error=SE_TARGET;
  return se_wait_single_ex_apc_import64(c,c->execution_context,&child_apcs64,&events,&semaphores,&guest_threads.native,&child_mutexes,child_time_scale());
 }''')
 replace('uint64_t pc=c->rip;uint32_t count=(uint32_t)se_winarg(c,2);int rc=write?se_write_file_ex_import(c,registry,&child_file_async):se_read_file_ex_import(c,registry,&child_file_async);', '''uint64_t pc=c->rip;uint32_t count=(uint32_t)se_winarg(c,2);
 if(child_apcs_ensure64(c))return c->error;
 int rc=se_file_ex_apc_import64(c,registry,&child_apcs64,write);''')
 replace('child_file_async.count);','child_apcs64.count);')
 # An OVERLAPPED fd must never enter the ordinary mmap read layer: its
 # plain ReadFile path must reach the explicit mode stop in file_handles64.h.
 replace('if(index>=0&&!native_files.files[index].writer){','if(index>=0&&!native_files.files[index].writer&&!native_files.files[index].overlapped&&!native_files.files[index].no_buffering){')
 replace('apc_delivery=declared_gap\\n','apc_delivery=thread_owned_FIFO\\n')
 replace(' return se_sleep_gate_import64(c,api,child_time_scale(),child_sleep_pending,NULL);', ''' if(api==SE_SLEEP64_SLEEP_EX&&child_after_strict_prefix){
  if(child_apcs_ensure64(c))return c->error;
  return se_sleep_ex_apc_import64(c,c->execution_context,&child_apcs64,child_time_scale());
 }
 return se_sleep_gate_import64(c,api,child_time_scale(),child_sleep_pending,NULL);''')
 return source
