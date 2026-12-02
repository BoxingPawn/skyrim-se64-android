"""Final, opt-in pure-original dispatch scope after the wider all-v2 transform.

No target is invoked directly: the full original dispatcher/EH/observations
remain. Only known immutable-bundle original routes omit a redundant native
scope. Native routes, provider callbacks, observers and faults remain scoped.
"""
import re
from parallel_all64 import once, MARKER

HOT_GUARD = r'''
static int child_parallel_hot64(SeCpu*c,uint64_t target){
 SeExecutionTurn*t=c?c->execution_context:NULL;
#define HOTNO(n) (se_hot_why64=(n),0)
 se_hot_why64=0;
 if(!se_execution_parallel_all64(t)||!t->parallel||t->held||!t->epoch_active||t->import_depth||c->error)return HOTNO(1);
 int sleep0=target==UINT64_C(0x7001000880)&&(uint32_t)c->r[1]==0;
 if(target>=UINT64_C(0x7000000000)&&!sleep0)return HOTNO(2);
 if(!child_after_strict_prefix||!child_dispatch_armed)return HOTNO(3);
 static _Thread_local int enabled=-1;
 if(enabled<0){const char*v=getenv("SE64_PARALLEL_DISPATCH"),*strict=getenv("SE64_BODY_BUNDLE_STRICT"),*shadow=getenv("SE64_SHADOW_PC");enabled=v&&!strcmp(v,"guest-v1")&&strict&&!strcmp(strict,"1")&&(!shadow||!*shadow);}
 if(!enabled||!atomic_load_explicit(&child_eh_filter_adopted64,memory_order_acquire))return HOTNO(4);
 if(se_cartpose_enabled64()||se_script_handler_point64(target))return HOTNO(5);
 /* The cast keeps this switch from colliding with the postprefix-swap driver anchor. */
 switch((uint64_t)target){COLD_CASES return HOTNO(6);default:break;}
 /* The epoch makes provider-owned state stable, including this read. The
  * dedicated mixer needs no creator-thread dispatch pump. */
 if(child_audio_proxy&&(!child_audio_mixer64.dedicated||child_audio_mixer64.worker_status))return HOTNO(7);
 for(unsigned i=0;i<HANDLES;i++){SeBodyBundleHandle64*h=&child_parallel_hot_bundles64[i];if(!__atomic_load_n(&h->module,__ATOMIC_ACQUIRE)||!h->find||!h->find_label)return HOTNO(8);}
 if(sleep0)return 1; /* Audited ordinary Sleep(0), complete dispatch retained. */
 for(unsigned i=0;i<HANDLES;i++){
  SeBodyBundleHandle64*h=&child_parallel_hot_bundles64[i];
  if(!__atomic_load_n(&h->module,__ATOMIC_ACQUIRE)||!h->find||!h->find_label)continue;
#if SE64_BUNDLE_ADMISSION_CACHE
  const SeBodyBundleRecord64*r=__atomic_load_n(&h->admitted[se_body_admission_slot64(target)],__ATOMIC_ACQUIRE);
#else
  const SeBodyBundleRecord64*r=__atomic_load_n(&h->cached_record,__ATOMIC_ACQUIRE);
#endif
  if(!r||r->target!=target){r=h->find(target);if(!r)r=h->find_label(target);}
  if(r&&r->entry)return 1; /* Full ABI/runtime admission still runs in dispatch. */
 }
 return HOTNO(9);
}
#undef HOTNO
'''

FAULT_WRAPPER = r'''
static int child_stop_result64(SeCpu*c,uint64_t target,int rc,const SeStopCall64*call){
 SeExecutionTurn*t=c?c->execution_context:NULL;int status=rc?rc:c?c->error:0;
 int fault=status&&status!=SE_TAIL_PENDING&&status!=SE_GUEST_THREAD_EXIT&&status!=SE_THREAD_CRT_RETURN&&status!=SE_PROCESS_EXIT;
 int acquired=fault&&se_execution_parallel_all64(t)&&!t->held;
 if(acquired){if(se_execution_enter(t))return c->error=SE_TARGET;se_execution_refresh(c,t);}
 int result=child_stop_result_hot_inner64(c,target,rc,call);
 if(acquired){if(se_execution_leave(t))return c->error=SE_TARGET;se_execution_epoch_resume64(t);}
 return result;
}
'''

def hot_scopes64(scopes):
    for name in ('dispatch','child_diagnostic_dispatch'):
        anchor=' if(!t->parallel)return '+name+'_all_inner64(c,target);'
        scopes=once(scopes,anchor,anchor+'\n if(child_parallel_hot64(c,target))return '+name+'_all_inner64(c,target);')
    return scopes

def audit_original_routes64(source):
    rows=[]
    allowed={'UINT64_C','child_parallel_legacy64','child_replay_legacy64',
             'se_shadow_call64','se_body_guest_invoke64'}
    for target,body in re.findall(r'case UINT64_C\((0x[0-9a-f]+)\):([^\n]*)',source):
        if int(target,16)>=0x7000000000:continue
        body=body.split('/*',1)[0].strip()
        if re.search(r'\+\+|--|(?<![=!<>])=(?!=)|[{}]',body):raise ValueError('mutable original dispatch case '+target)
        calls=re.findall(r'\b([A-Za-z_]\w*)\s*\(',body)
        if not body.startswith('return ') or not body.endswith(';') or body.count(';')!=1 or not calls:
            raise ValueError('unrecognized original dispatch case '+target)
        # The Android/main-continuation driver also carries the postprefix-swap
        # alias form se_f_<addr>_after_prefix (still a translated original body
        # route, selected by main_continuation_active); it is the same audited
        # class as se_current_f_<addr>.
        if any(c not in allowed and not re.fullmatch(r'se_(?:current_)?f_[0-9a-f]+(?:_after_prefix)?',c) for c in calls):
            raise ValueError('native or unknown original dispatch case '+target)
        rows.append(target)
    if not rows and __import__('os').environ.get('SE64_CLEAN_ROOM_DRIVER') != '1':
        raise ValueError('hot dispatch requires audited original body routes')
    return rows

def patch_parallel_hot64(source):
    if MARKER not in source:raise ValueError('apply hot dispatch after complete all-v2 scopes')
    if '/* guest-v1 audited original dispatch */'in source:raise ValueError('hot dispatch already applied')
    audit_original_routes64(source)
    # This is the only admitted native route. Fail closed if the typed route
    # or its ordinary-sleep helper changes; never admit SleepEx/APC or a generic
    # native address from bundle metadata.
    sleep_route='case UINT64_C(0x7001000880):return child_sleep_gate(c,target,SE_SLEEP64_SLEEP);'
    sleep_helper='''static int child_sleep_gate(SeCpu*c,uint64_t thunk,unsigned api){
 (void)thunk;
 if(api==SE_SLEEP64_SLEEP_EX&&child_after_strict_prefix){
  if(child_apcs_ensure64(c))return c->error;
  return se_sleep_ex_apc_import64(c,c->execution_context,&child_apcs64,child_time_scale());
 }
 return se_sleep_gate_import64(c,api,child_time_scale(),child_sleep_pending,NULL);
}'''
    helpers=re.findall(r'static int child_sleep_gate\(SeCpu\*c,uint64_t thunk,unsigned api\)\{.*?\n\}',source,re.S)
    if source.count(sleep_route)!=1 or len(helpers)!=1 or re.sub(r'\s+','',helpers[0])!=re.sub(r'\s+','',sleep_helper):
        raise ValueError('unrecognized ordinary Sleep route for guest lane')
    a=source.index('static void child_script_observe(SeCpu*c,uint64_t target){')
    b=source.index('static ',a+10)
    observer=re.findall(r'target!=UINT64_C\((0x[0-9a-f]+)\)',source[a:b])
    a=source.index('static int child_diagnostic_dispatch_all_inner64(SeCpu*c,uint64_t target){')
    b=source.index('static ',a+10)
    diagnostic=re.findall(r'target==UINT64_C\((0x[0-9a-f]+)\)',source[a:b])
    if len(set(observer))!=4 or len(set(diagnostic))!=2:
        raise ValueError('unrecognized original observer guards')
    cold=sorted(set(observer+diagnostic),key=lambda x:int(x,16))
    anchor='static SeBodyBundleHandle64 bundle;'
    parts=source.split(anchor);handles=len(parts)-1
    if handles not in (1,2):raise ValueError('unrecognized immutable bundle handles')
    source=parts[0]+''.join('/* static handle retained at file scope */'+re.sub(r'&bundle\b','&child_parallel_hot_bundles64[%d]'%i,p)for i,p in enumerate(parts[1:]))
    # The Android/main-continuation driver includes body_bundle64.h twice (the
    # second one sits inside the !__ANDROID__ body-loader section); the file-scope
    # handle array only has to be declared before the first use.
    inc='#include "body_bundle64.h"'
    if source.count(inc) not in (1,2):raise ValueError('unrecognized body_bundle64.h include count')
    source=source.replace(inc,inc+'\nstatic SeBodyBundleHandle64 child_parallel_hot_bundles64[%d];'%handles,1)
    before,scopes=source.split(MARKER)
    source=before+'static int child_parallel_hot64(SeCpu*,uint64_t);\n'+MARKER+hot_scopes64(scopes)
    source=once(source,'static int child_stop_result64(SeCpu*c,uint64_t target,int rc,const SeStopCall64*call){',
        'static int child_stop_result_hot_inner64(SeCpu*c,uint64_t target,int rc,const SeStopCall64*call){')
    # This diagnostic path unconditionally exits its owned process. Drain
    # before inspecting native registries, including when the fault was hot.
    source=once(source,' if(rc&&rc!=SE_GUEST_THREAD_EXIT){\n  child_stop_result64(c,target,rc,NULL);',
        ' if(rc&&rc!=SE_GUEST_THREAD_EXIT){\n  SeExecutionTurn*hot_turn=c->execution_context;\n  if(se_execution_parallel_all64(hot_turn)&&!hot_turn->held){if(se_execution_enter(hot_turn))_exit(91);se_execution_refresh(c,hot_turn);}\n  child_stop_result64(c,target,rc,NULL);')
    guard=HOT_GUARD.replace('COLD_CASES',''.join('case UINT64_C('+t+'):'for t in cold)).replace('HANDLES',str(handles))
    return source+'\n/* guest-v1 audited original dispatch */\n'+guard+FAULT_WRAPPER
