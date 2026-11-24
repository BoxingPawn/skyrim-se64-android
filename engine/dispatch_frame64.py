"""Keep provider/optional diagnostic stack objects out of ordinary dispatch.

This changes native storage lifetime only. All original route predicates, call
order, provider arguments and fallback decisions are retained. Exact anchors
reject source drift; this module never reads a PE or changes guest semantics.
"""

def _once(text, old, new):
    if text.count(old) != 1:
        raise ValueError('unique dispatch-frame anchor required: ' + old[:100])
    return text.replace(old, new, 1)


_INNER = 'static int child_eh_dispatch_inner64(SeCpu *c,uint64_t target){'
_PLATFORM = '    SePlatform p={c,fixture_time,child_fixture_thread,child_fixture_process,fixture_counter};\n'
_MSVCP = ('{int msvcp_handled=0;int msvcp_rc=child_msvcp_call(c,target,&msvcp_handled);'
          'if(msvcp_handled||msvcp_rc)return msvcp_rc;}')
_REDIST = ('{unsigned redist_k;uint64_t redist_impl;'
           'if(child_redist_thunk(target,&redist_k,&redist_impl))return child_redist_jump(c,target);}')
_MEMORY = '{SeMemoryStatus p={NULL,fixture_memory};return se_memory_status_import(c,&p);}'
_SUPPORT = '''/* Provider-local objects are only constructed on their actual routes. */
static __attribute__((noinline)) int child_startup_cold64(SeCpu*c,unsigned service){
 SePlatform p={c,fixture_time,child_fixture_thread,child_fixture_process,fixture_counter};
 return se_startup_import(c,&p,service);
}
static __attribute__((noinline)) int child_memory_status_cold64(SeCpu*c){
 SeMemoryStatus p={NULL,fixture_memory};return se_memory_status_import(c,&p);
}
/* Pack the two native int results without an address-taken aggregate in the
 * hot caller. Unpack negative rc mathematically, without an out-of-range
 * unsigned-to-signed conversion. These supported HOST/ARM targets use int32. */
_Static_assert(sizeof(int)==4,"dispatch route requires int32");
static __attribute__((noinline)) uint64_t child_msvcp_route_cold64(SeCpu*c,uint64_t target){
 int handled=0;int rc=child_msvcp_call(c,target,&handled);
 return (uint64_t)(uint32_t)handled|((uint64_t)(uint32_t)rc<<32);
}
static __attribute__((noinline)) int child_redist_has_thunk_cold64(uint64_t target){
 unsigned k;uint64_t implementation;return child_redist_thunk(target,&k,&implementation)!=NULL;
}
'''

_CARTPOSE = ''' SeCartPoseFrame64 cartpose_frame;cartpose_frame.point=SE_CARTPOSE_POINTS64;
 if(child_dispatch_armed&&se_cartpose_enabled64())se_cartpose_begin64(c,target,&cartpose_frame);
 child_stop_before64(c,target,&stopcall);
 int rc=dispatch_impl(c,target);
 se_cartpose_end64(c,&cartpose_frame,rc);'''
_CARTPOSE_CALL = ''' int rc;
 if(child_dispatch_armed&&se_cartpose_enabled64())rc=child_cartpose_dispatch_cold64(c,target,&stopcall);
 else{child_stop_before64(c,target,&stopcall);rc=dispatch_impl(c,target);}'''
_CARTPOSE_SUPPORT = '''/* Optional diagnostic frame is absent from the disabled hot path. */
static __attribute__((noinline)) int child_cartpose_dispatch_cold64(SeCpu*c,uint64_t target,SeStopCall64*stopcall){
 SeRouteTrace64 route_trace;se_route_trace_begin64(c,target,&route_trace);
 SeCartPoseFrame64 cartpose_frame;cartpose_frame.point=SE_CARTPOSE_POINTS64;
 if(!se_route_trace_covers64(c,target))se_cartpose_begin64(c,target,&cartpose_frame);
 child_stop_before64(c,target,stopcall);
 int rc=dispatch_impl(c,target);
 se_cartpose_end64(c,&cartpose_frame,rc);
 se_route_trace_end64(c,&route_trace,rc);
 return rc;
}
'''


_SCRIPT_BEGIN = ''' SeScriptHandlerFrame64 script_handler_frame;script_handler_frame.serial=0;
 if(child_after_strict_prefix&&se_script_handler_point64(target)){
  static _Thread_local uint64_t seen[6];static _Thread_local int enabled=-1;
  if(enabled<0){const char*v=getenv("SE64_SCRIPT_INPUT_DIAG");enabled=v&&!strcmp(v,"1");}
  unsigned point=se_script_handler_point64(target);
  if(enabled&&seen[point]<4096){int saved_errno=errno;se_script_handler_capture64(c,target,&script_handler_frame);script_handler_frame.serial=++seen[point];errno=saved_errno;}
 }'''
_SCRIPT_END = ''' if(script_handler_frame.serial){pthread_mutex_lock(&child_script_lock);uint64_t at=child_script_events.present;pthread_mutex_unlock(&child_script_lock);se_script_handler_end64(c,&script_handler_frame,rc,at);}'''
_SCRIPT_SUPPORT = '''/* Optional handler state has invocation lifetime only on its enabled route. */
static _Thread_local uint64_t child_script_handler_seen64[6];
static _Thread_local int child_script_handler_enabled64=-1;
static inline int child_script_handler_observe64(uint64_t target){
 if(!child_after_strict_prefix||!se_script_handler_point64(target))return 0;
 if(child_script_handler_enabled64<0){const char*v=getenv("SE64_SCRIPT_INPUT_DIAG");child_script_handler_enabled64=v&&!strcmp(v,"1");}
 return child_script_handler_enabled64;
}
static __attribute__((noinline)) int child_script_handler_dispatch_cold64(SeCpu*c,uint64_t target,SeStopCall64*stopcall){
 SeScriptHandlerFrame64 script_handler_frame;script_handler_frame.serial=0;
 unsigned point=se_script_handler_point64(target);
 if(child_script_handler_seen64[point]<4096){int saved_errno=errno;se_script_handler_capture64(c,target,&script_handler_frame);script_handler_frame.serial=++child_script_handler_seen64[point];errno=saved_errno;}
'''+_CARTPOSE_CALL.replace('&stopcall','stopcall')+'\n'+_SCRIPT_END+'''
 return rc;
}
'''
_SCRIPT_CALL = ''' int rc;
 if(child_script_handler_observe64(target))rc=child_script_handler_dispatch_cold64(c,target,&stopcall);
 else{'''+_CARTPOSE_CALL.replace(' int rc;\n','')+'''}'''


def patch_script_handler_frame64(driver):
    """Storage transform after cart/route tracing; exact text rejects drift."""
    block=_SCRIPT_BEGIN+'\n'+_CARTPOSE_CALL+'\n'+_SCRIPT_END
    driver=_once(driver,block,_SCRIPT_CALL)
    head='static int dispatch(SeCpu *c,uint64_t target){'
    return _once(driver,head,_SCRIPT_SUPPORT+head)


def patch_dispatch_frames64(driver, *, providers=True, cartpose=True):
    """Apply after the existing EH/stopdump integrations, without route edits."""
    if providers:
        driver = _once(driver, _PLATFORM, '')
        for service in range(5):
            driver = _once(driver, f'se_startup_import(c,&p,{service})',
                           f'child_startup_cold64(c,{service})')
        driver = _once(driver, _MEMORY, 'return child_memory_status_cold64(c);')
        driver = _once(driver, _MSVCP,
                       '{uint64_t route=child_msvcp_route_cold64(c,target);'
                       'if(route)return (route>>63)?-1-(int)((~(route>>32))&UINT32_MAX):(int)(route>>32);}')
        driver = _once(driver, _REDIST,
                       '{if(child_redist_has_thunk_cold64(target))return child_redist_jump(c,target);}')
        driver = _once(driver, _INNER, _SUPPORT + _INNER)
    if cartpose:
        driver = _once(driver, _CARTPOSE, _CARTPOSE_CALL)
        head = 'static int dispatch(SeCpu *c,uint64_t target){'
        driver = _once(driver, head, _CARTPOSE_SUPPORT + head)
    if cartpose and 'SeScriptHandlerFrame64 script_handler_frame' in driver:
        driver = patch_script_handler_frame64(driver)
    return driver
