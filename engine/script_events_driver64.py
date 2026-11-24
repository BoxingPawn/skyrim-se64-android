"""Wire opt-in test input into the shared HOST/Android driver, without changing SeCpu ABI."""
def patch_script_events64(source):
    def once(old,new):
        nonlocal source
        if source.count(old)!=1: raise ValueError('script event anchor changed: '+old[:90])
        source=source.replace(old,new,1)
    once('#include "guest_threads.h"','#include "guest_threads.h"\n#include "script_events64.h"')
    helpers=r'''
static SeScriptEvents64 child_script_events;
static pthread_once_t child_script_once=PTHREAD_ONCE_INIT;
static pthread_mutex_t child_script_lock=PTHREAD_MUTEX_INITIALIZER;
static int child_script_invalid,child_script_diag;
static void child_script_init(void){
 const char*diag=getenv("SE64_SCRIPT_INPUT_DIAG");child_script_diag=diag&&!strcmp(diag,"1");
 const char*text=getenv("SE64_SCRIPT_EVENTS");
 if(text&&*text){child_script_invalid=se_script_parse64(&child_script_events,text)!=0;
 fprintf(stderr,"script_events_config rules=%u invalid=%d xinput_test_controller=%u\n",child_script_events.count,child_script_invalid,child_script_events.uses_xinput);}
 else if(child_script_diag)fprintf(stderr,"script_events_config rules=0 invalid=0 xinput_test_controller=0 observer_only=1\n");
}
static int child_script_sink(void*ctx,unsigned kind,unsigned code,unsigned down,uint64_t present){
 (void)ctx;int ok=kind==SE_SCRIPT_KEY64?se_native_sdl_inject_key((int)code,(int)down):1;
 fprintf(stderr,"script_event_input present=%llu kind=%s code=%u down=%u value=%d queued=%d\n",(unsigned long long)present,kind==SE_SCRIPT_KEY64?"SDL":kind==SE_SCRIPT_AXIS64?"XINPUT_AXIS":"XINPUT",code,down,(int32_t)down,ok);return ok;
}
static int child_script_present(void){
 pthread_once(&child_script_once,child_script_init);if(!child_script_events.count&&!child_script_invalid&&!child_script_diag)return 0;pthread_mutex_lock(&child_script_lock);
 int rc=child_script_invalid?-1:se_script_present64(&child_script_events,child_script_sink,NULL);
 pthread_mutex_unlock(&child_script_lock);return rc;
}
static void child_script_observe(SeCpu*c,uint64_t target){
 if(!child_after_strict_prefix)return;
 /* Fast target guard precedes the snapshot and env initialization. */
 if(target!=UINT64_C(0x1409454b0)&&target!=UINT64_C(0x140937060)&&target!=UINT64_C(0x14094da60)&&target!=UINT64_C(0x140952a10))return;
 pthread_once(&child_script_once,child_script_init);if(!child_script_events.count&&!child_script_diag)return;
 unsigned event,menu;if(!se_script_guest_event64(c,target,&event,&menu))return;
 pthread_mutex_lock(&child_script_lock);
 int rc=se_script_observe64(&child_script_events,event,menu);if(rc)child_script_invalid=1;
 fprintf(stderr,"script_event_observed event=%s menu=%s occurrence=%u present=%llu target=0x%llx observer_only=1 status=%d\n",event==SE_SCRIPT_SHOW64?"menu_show":"menu_hide",se_script_menu_name64(menu),child_script_events.seen[event-1][menu],(unsigned long long)child_script_events.present,(unsigned long long)target,rc);
 pthread_mutex_unlock(&child_script_lock);
}
static int child_script_xinput(unsigned user,uint8_t out[16]){
 if(!child_after_strict_prefix||user)return 0;pthread_once(&child_script_once,child_script_init);
 pthread_mutex_lock(&child_script_lock);int active=child_script_events.uses_xinput;
 if(active)se_script_xinput_state64(&child_script_events,out);pthread_mutex_unlock(&child_script_lock);return active;
}
'''
    once('static int dispatch(SeCpu*,uint64_t);',helpers+'\nstatic int dispatch(SeCpu*,uint64_t);')
    once('    se64_perf_dispatch64(target);','    child_script_observe(c,target);\n    se64_perf_dispatch64(target);')
    once('  ++present_count;se64_perf_present64();','  ++present_count;se64_perf_present64();\n  if(!rc&&!c->error&&(int32_t)c->r[0]>=0&&child_after_strict_prefix&&child_script_present()){fprintf(stderr,"script_events_failed explicit_test_profile_stop=1\\n");return c->error=SE_TARGET;}')
    once(' int rc=dispatch_impl(c,target);',r""" SeScriptHandlerFrame64 script_handler_frame;script_handler_frame.serial=0;
 if(child_after_strict_prefix&&se_script_handler_point64(target)){
  static _Thread_local uint64_t seen[6];static _Thread_local int enabled=-1;
  if(enabled<0){const char*v=getenv("SE64_SCRIPT_INPUT_DIAG");enabled=v&&!strcmp(v,"1");}
  unsigned point=se_script_handler_point64(target);
  if(enabled&&seen[point]<4096){int saved_errno=errno;se_script_handler_capture64(c,target,&script_handler_frame);script_handler_frame.serial=++seen[point];errno=saved_errno;}
 }
 int rc=dispatch_impl(c,target);
 if(script_handler_frame.serial){pthread_mutex_lock(&child_script_lock);uint64_t at=child_script_events.present;pthread_mutex_unlock(&child_script_lock);se_script_handler_end64(c,&script_handler_frame,rc,at);}""")
    once('static int child_xinput_state(void*context,uint32_t user,uint8_t out[16]){','static int child_xinput_state(void*context,uint32_t user,uint8_t out[16]){\n if(child_script_xinput(user,out))return 1;')
    once('static int child_xinput_shm_caps(void*context,uint32_t user,uint8_t out[20]){','static int child_xinput_shm_caps(void*context,uint32_t user,uint8_t out[20]){\n uint8_t scripted[16];if(child_script_xinput(user,scripted)){se_xinput_shm_caps_bytes(out);return 1;}')
    once('static int child_xinput_set_state(SeCpu*c){','static int child_xinput_set_state(SeCpu*c){\n /* Test input controller has no motor-output provider; do not pretend rumble succeeds. */\n uint8_t scripted_motor_state[16];if(child_script_xinput((uint32_t)c->r[1],scripted_motor_state)){c->rip=UINT64_C(0x7001000c90);return c->error=SE_TARGET;}')
    return source
