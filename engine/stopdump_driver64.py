"""Wire read-only stop diagnostics into the shared HOST/ARM driver.

No dispatch routes, original code bytes or SeCpu ABI changes. The prefix does
not enter diagnostics. Names and .pdata addresses are structural metadata.
"""
import json
from pathlib import Path


def _once(s, a, b):
    if s.count(a) != 1:
        raise ValueError('unique stopdump anchor required: ' + a[:90])
    return s.replace(a, b, 1)


# Supplemental typed names for the primary frontier calls. The checked-in
# censuses currently have method/import identities but NO parameter schemas;
# all other calls honestly retain raw Win64 slot values.
SIGNATURES = {
    '__stdio_common_vsnprintf_s': [('options','unsigned __int64'),('buffer','char*'),('buffer_count','size_t'),('max_count','size_t'),('format','LPCSTR'),('locale','_locale_t'),('arglist','va_list')],
    'ReadFile': [('hFile','HANDLE'),('lpBuffer','void*'),('nNumberOfBytesToRead','DWORD'),('lpNumberOfBytesRead','DWORD*'),('lpOverlapped','OVERLAPPED*')],
    'CreateFileA': [('lpFileName','LPCSTR'),('dwDesiredAccess','DWORD'),('dwShareMode','DWORD'),('lpSecurityAttributes','SECURITY_ATTRIBUTES*'),('dwCreationDisposition','DWORD'),('dwFlagsAndAttributes','DWORD'),('hTemplateFile','HANDLE')],
    'RaiseException': [('dwExceptionCode','DWORD'),('dwExceptionFlags','DWORD'),('nNumberOfArguments','DWORD'),('lpArguments','ULONG_PTR*')],
    'SetThreadDescription': [('hThread','HANDLE'),('lpThreadDescription','PCWSTR')],
    'IXAudio2::CreateSourceVoice': [('this','IXAudio2*'),('ppSourceVoice','IXAudio2SourceVoice**'),('pSourceFormat','WAVEFORMATEX*'),('Flags','UINT32'),('MaxFrequencyRatio','FLOAT'),('pCallback','IXAudio2VoiceCallback*'),('pSendList','XAUDIO2_VOICE_SENDS*'),('pEffectChain','XAUDIO2_EFFECT_CHAIN*')],
}


def metadata64(image):
    """Return sorted exact symbols and optional signatures from current census.

    Original import order is checked against the census before trusting it.
    Dynamic COM object identities are never inferred from a method slot alone.
    """
    root = Path(__file__).parent
    symbols = {}
    imports = [s for d in image.imports() for s in d['symbols']]
    for i, s in enumerate(imports):
        symbols[0x7001000000 + i*16] = s['name']
    census = json.loads((root/'port/import-census.json').read_text())
    for row in census['rows']:
        address = int(row['thunk'], 16)
        if address in symbols and symbols[address] != row['name']:
            raise ValueError('stopdump census/import identity mismatch')
    com = json.loads((root/'port/com-census.json').read_text())
    for row in com['rows']:
        if row.get('thunk'):
            address = int(row['thunk'], 16)
        elif row.get('family') == 'd3d11' and row.get('role') in (0, 1):
            # Published fixed device/context objects; all dynamic roles unknown.
            address = 0x7005000000 + 4096*row['role'] + 16*row['slot']
        else:
            continue
        name = row.get('method')
        if name:
            full = row['interface'] + '::' + name
            if address in symbols and symbols[address] != full:
                # e.g. common voice slots have multiple valid interface names.
                symbols[address] = 'COM::' + name
            else:
                symbols[address] = full
    from redist64 import REDIST
    for spec in REDIST:
        for address, name in spec['thunks'].values():
            symbols[address] = name
    # Audio rows in the census intentionally lack method names; source-reviewed
    # retail 2.7 slots supplement their identity without claiming execution.
    symbols[0x7009000080] = 'IXAudio2::CreateSourceVoice'
    symbols[0x7009000090] = 'IXAudio2::CreateSubmixVoice'
    symbols[0x70090000a0] = 'IXAudio2::CreateMasteringVoice'
    sigs = {a: SIGNATURES[n] for a, n in symbols.items() if n in SIGNATURES}
    return symbols, sigs


def patch_stopdump64(driver, image):
    symbols, sigs = metadata64(image)
    text = 'static const SeStopSymbol64 child_stop_symbols64[] = {\n'
    text += ''.join(' {UINT64_C(0x%x),%s},\n' % (a, json.dumps(n)) for a, n in sorted(symbols.items())) + '};\n'
    for a, args in sorted(sigs.items()):
        text += 'static const SeStopArg64 child_stop_args_%x[] = {%s};\n' % (a, ','.join('{%s,%s}'%(json.dumps(n),json.dumps(t)) for n,t in args))
        text += 'static const SeStopSignature64 child_stop_sig_%x = {%s,%d,child_stop_args_%x};\n' % (a,json.dumps(symbols[a]),len(args),a)
    text += 'static const SeStopSignature64*child_stop_signature64(uint64_t t){switch(t){\n'
    text += ''.join('case UINT64_C(0x%x):return &child_stop_sig_%x;\n'%(a,a) for a in sorted(sigs)) + 'default:return NULL;}}\n'
    names = {s['name']: 0x7001000000 + i*16 for i,s in enumerate([s for d in image.imports() for s in d['symbols']])}
    text += '#define CHILD_SD_READFILE UINT64_C(0x%x)\n' % names['ReadFile']
    text += '#define CHILD_SD_RAISE UINT64_C(0x%x)\n' % names['RaiseException']
    text += '#define CHILD_SD_DESCRIPTION UINT64_C(0x%x)\n' % names.get('SetThreadDescription', 0)
    driver = _once(driver, '#include "guest_threads.h"', '#include "guest_threads.h"\n#include "stopdump64.h"')
    forward = '''static _Thread_local SeStopRing64 child_stop_ring64;
static _Thread_local int child_stop_enabled64=-1;
static const SeCpu*child_stop_main64;
static void child_stop_before64(SeCpu*,uint64_t,SeStopCall64*);
static int child_stop_result64(SeCpu*,uint64_t,int,const SeStopCall64*);
'''
    driver = _once(driver, 'static int dispatch(SeCpu*,uint64_t);', forward+'static int dispatch(SeCpu*,uint64_t);')
    # Preserve existing EH/contention/import bracket logic exactly. All return
    # edges of the one public wrapper gain the same result observer.
    head = 'static int dispatch(SeCpu *c,uint64_t target){'
    start = driver.index(head)
    end = driver.index('\n}\n', start) + 3
    wrapper = driver[start:end]
    wrapper = _once(wrapper, head, head+'\n SeStopCall64 stopcall;stopcall.count=0;stopcall.valid=0;stopcall.target=target;stopcall.pc=c->rip;stopcall.rsp=c->r[4];')
    wrapper = _once(wrapper, ' int rc=dispatch_impl(c,target);', ' child_stop_before64(c,target,&stopcall);\n int rc=dispatch_impl(c,target);')
    wrapper = wrapper.replace('return c->error=SE_TARGET;', 'return child_stop_result64(c,target,c->error=SE_TARGET,&stopcall);')
    wrapper = _once(wrapper, ' return rc;', ' return child_stop_result64(c,target,rc,&stopcall);')
    driver = driver[:start] + wrapper + driver[end:]
    driver = _once(driver, ' if(rc&&rc!=SE_GUEST_THREAD_EXIT){',
                   ' if(rc&&rc!=SE_GUEST_THREAD_EXIT){\n  child_stop_result64(c,target,rc,NULL);')
    driver = _once(driver, 'child_after_strict_prefix=1; /* post-prefix profiles', 'child_stop_main64=&c;child_after_strict_prefix=1; /* post-prefix profiles')
    return driver + '\n' + text + SUPPORT


SUPPORT = r'''
/* Driver-owned history/names. None of these fields are in the immutable CPU ABI. */
static pthread_mutex_t child_stop_name_gate64=PTHREAD_MUTEX_INITIALIZER;
static struct {uint64_t tid;char text[SE_SD_NAME64];} child_stop_names64[SE_THREAD_MAX+1];
static unsigned child_stop_claimed64;
static uint64_t child_stop_read_calls64,child_stop_read_bytes64;
static int child_stop_enabled_now64(void){
 if(child_stop_enabled64<0){const char*e=getenv("SE64_STOPDUMP");child_stop_enabled64=!(e&&!strcmp(e,"0"));}
 return child_stop_enabled64;
}
/* SE64_STOP_ARGS=0 (opt-in dispatch diet, docs/SE64-DISPATCH-PATH.md): the
 * eager pre-call argument frame (memset 128 B + 64 B XMM + stack args) is
 * captured only for the targets whose SUCCESS path reads it. Every other
 * target keeps the ring record and the signature; a faulting dispatch fills
 * the same SeStopCall64 from the live CPU in child_stop_result_hot_inner64
 * before the report is written, so stop dumps keep the call frame. Guest
 * state is never read differently and never written. Default: capture all. */
static int child_stop_args_now64(void){
 static int enabled=-1;int v=__atomic_load_n(&enabled,__ATOMIC_RELAXED);
 if(v<0){const char*e=getenv("SE64_STOP_ARGS");v=!(e&&e[0]=='0'&&!e[1]);__atomic_store_n(&enabled,v,__ATOMIC_RELAXED);}
 return v;
}
static void child_stop_capture64(SeCpu*c,uint64_t target,SeStopCall64*call){
 const SeStopSignature64*sig=child_stop_signature64(target);
 se_stop_call64(call,c,target,sig?sig->count:SE_SD_ARGS64);
}
static void child_stop_before64(SeCpu*c,uint64_t target,SeStopCall64*call){
 if(!child_after_strict_prefix||!child_stop_enabled_now64())return;
 se_stop_ring_record64(&child_stop_ring64,c,target);
 if(target>=UINT64_C(0x7000000000)&&target<UINT64_C(0x8000000000)){
  if(child_stop_args_now64()||target==CHILD_SD_READFILE||target==CHILD_SD_RAISE||
     (CHILD_SD_DESCRIPTION&&target==CHILD_SD_DESCRIPTION))
   child_stop_capture64(c,target,call);
 }
}
static __attribute__((noinline)) void child_stop_name_observe64(SeCpu*c,uint64_t target,const SeStopCall64*call){
 if(!call||call->count<2)return;
 SeCpu p=se_stop_peek64(c);uint64_t tid=child_fixture_thread(&p),address=0;int wide=0;p.error=0;
 if(target==CHILD_SD_RAISE&&call->count>=4&&(uint32_t)call->args[0]==0x406d1388&&(uint32_t)call->args[2]>=3){
  uint64_t info=call->args[3];if(!info||info>UINT64_MAX-24)return;
  if(se_load(&p,info,4)!=0x1000)return;address=se_load(&p,info+8,8);
  uint32_t named=(uint32_t)se_load(&p,info+16,4);if(named!=UINT32_MAX)tid=named;
 }else if(CHILD_SD_DESCRIPTION&&target==CHILD_SD_DESCRIPTION){
  uint64_t h=call->args[0];address=call->args[1];wide=1;
  if(h!=SE_CURRENT_THREAD_PSEUDO){pthread_mutex_lock(&guest_threads.native.gate);SeThread*t=se_thread_locked(&guest_threads.native,h);tid=t?t->id:0;pthread_mutex_unlock(&guest_threads.native.gate);}
 }else return;
 if(p.error||!address||!tid)return;char name[SE_SD_NAME64];unsigned n=0;
 for(;n<sizeof(name)-1;n++){if(address>UINT64_MAX-n*(wide?2u:1u))return;unsigned ch=(unsigned)se_load(&p,address+n*(wide?2u:1u),wide?2:1);if(p.error)return;name[n]=ch<128?(char)ch:'?';if(!ch)break;}name[n]=0;
 unsigned slot=SE_THREAD_MAX;
 if(tid!=fixture_thread(NULL)){
  slot=SE_THREAD_MAX+1;pthread_mutex_lock(&guest_threads.native.gate);
  for(unsigned i=0;i<guest_threads.native.count;i++)if(guest_threads.native.objects[i].id==tid){slot=i;break;}
  pthread_mutex_unlock(&guest_threads.native.gate);
 }
 if(slot<=SE_THREAD_MAX){pthread_mutex_lock(&child_stop_name_gate64);child_stop_names64[slot].tid=tid;memcpy(child_stop_names64[slot].text,name,n+1);pthread_mutex_unlock(&child_stop_name_gate64);}
}
static void child_stop_get_name64(uint64_t tid,char out[SE_SD_NAME64]){
 out[0]=0;for(unsigned i=0;i<SE_THREAD_MAX+1;i++)if(child_stop_names64[i].tid==tid){memcpy(out,child_stop_names64[i].text,SE_SD_NAME64);break;}
}
/* Keep large diagnostic CPU clones/peer arrays out of the successful-return
 * frame. Compilers reserve/probe a function's whole fixed stack at entry,
 * even when the early prefix/disabled/success gate never uses those arrays. */
static __attribute__((noinline)) void child_stop_read_result64(SeCpu*c,const SeStopCall64*call){
 __atomic_fetch_add(&child_stop_read_calls64,1,__ATOMIC_RELAXED);
 if(c->r[0]&&call&&call->count>=4&&(call->valid&8)){SeCpu p=se_stop_peek64(c);uint64_t n=se_load(&p,call->args[3],4);if(!p.error)__atomic_fetch_add(&child_stop_read_bytes64,n,__ATOMIC_RELAXED);}
}
static __attribute__((noinline,cold)) int child_stop_fault_result64(SeCpu*c,uint64_t target,int rc,const SeStopCall64*call,int status,int saved_errno){
 unsigned expected=0;if(!__atomic_compare_exchange_n(&child_stop_claimed64,&expected,1,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){errno=saved_errno;return rc;}
 SeExecutionTurn*turn=c->execution_context;
 int serial=turn&&turn->held&&(!getenv("SE64_PARALLEL_THREADS")||!getenv("SE64_PARALLEL_THREADS")[0]);
 /* Never race a running peer CPU. Normal serial mode is frozen by this owned
  * turn; parallel mode explicitly withholds peer registers/stacks. */
 SeCpu*copies=calloc(SE_THREAD_MAX+2,sizeof(SeCpu));
 SeStopThread64 views[SE_THREAD_MAX+2];char names[SE_THREAD_MAX+2][SE_SD_NAME64];size_t count=0;
 if(!copies){fprintf(stderr,"stopdump64 write_failed=allocation status=%d\n",status);errno=saved_errno;return rc;}
 uint64_t stop_tid;
 /* Resolve identity through an observer-free clone, including bad TEBs. */
 SeCpu identity=se_stop_peek64(c);stop_tid=child_fixture_thread(&identity);
 if(c->execution_context==&main_guest_turn)stop_tid=fixture_thread(NULL);
 pthread_mutex_lock(&child_stop_name_gate64);
 if(child_stop_main64){
  uint64_t tid=fixture_thread(NULL);child_stop_get_name64(tid,names[count]);
  int known=serial||child_stop_main64==c;
  if(known){copies[count]=*child_stop_main64;if(turn&&turn->space){copies[count].regions=turn->space->regions;copies[count].region_count=turn->space->count;}}
  views[count]=(SeStopThread64){known?&copies[count]:NULL,tid,names[count],child_stop_main64==c?"stopping":serial?"parked_or_waiting":"parallel_unavailable",known,0};count++;
 }
 if(guest_threads_ready){
  pthread_mutex_lock(&guest_threads.native.gate);
  for(unsigned i=0;i<guest_threads.native.count&&count<SE_THREAD_MAX+1;i++){
   const SeThread*t=&guest_threads.native.objects[i];const SeCpu*cpu=&guest_threads.slots[i].cpu;
   child_stop_get_name64(t->id,names[count]);int known=serial||cpu==c;
   if(known){copies[count]=*cpu;if(turn&&turn->space){copies[count].regions=turn->space->regions;copies[count].region_count=turn->space->count;}}
   const char*state=cpu==c?"stopping":t->finished?(t->fault?"faulted":"finished"):t->suspended?"suspended":serial?"parked_or_waiting":"parallel_unavailable";
   int started=known&&copies[count].dispatch&&copies[count].r[4];
   if(known&&!started){copies[count].rip=t->start;copies[count].r[4]=0;}
   views[count]=(SeStopThread64){known?&copies[count]:NULL,t->id,names[count],state,started,0};count++;
  }pthread_mutex_unlock(&guest_threads.native.gate);
 }
 pthread_mutex_unlock(&child_stop_name_gate64);
 int found=0;for(size_t i=0;i<count;i++)if(views[i].tid==stop_tid){found=1;
  if(call&&call->count){views[i].synthetic_top=1;}
 }
 if(!found){copies[count]=*c;names[count][0]=0;views[count]=(SeStopThread64){&copies[count],stop_tid,names[count],"stopping",1,0};if(call&&call->count){views[count].synthetic_top=1;}count++;}
 SeStopReport64 report={.modules=child_eh_modules,.module_count=sizeof(child_eh_modules)/sizeof(child_eh_modules[0]),
  .symbols=child_stop_symbols64,.symbol_count=sizeof(child_stop_symbols64)/sizeof(child_stop_symbols64[0]),
  .threads=views,.thread_count=count,.stop_cpu=c,.ring=&child_stop_ring64,.call=call&&call->count?call:NULL,
  .signature=child_stop_signature64(target),.tid=stop_tid,.status=status,
  .reason=status==SE_TARGET?"explicit_target_or_bundle_unknown":status==SE_MEMORY?"guest_memory_fault":status==SE_STEPS?"step_or_depth_limit":"guest_cpu_fault",
  .consistency=serial?"owned_serial_guest_turn":"stopping_cpu_only_peers_not_quiescent",
  .read_calls=__atomic_load_n(&child_stop_read_calls64,__ATOMIC_RELAXED),.read_bytes=__atomic_load_n(&child_stop_read_bytes64,__ATOMIC_RELAXED),.trace_records=original_file_call_count};
 char path[4096];int result=-2;unsigned file_serial=(unsigned)getpid();
 for(unsigned attempt=0;attempt<64&&result==-2;attempt++)result=se_stop_file64(&report,getenv("SE64_STOPDUMP_DIR"),file_serial+attempt,path,sizeof path);
 fprintf(stderr,"stopdump64 path=%s write_status=%d guest_status=%d tid=%llu\n",path,result,status,(unsigned long long)stop_tid);fflush(stderr);
 free(copies);errno=saved_errno;return rc;
}
static int child_stop_result64(SeCpu*c,uint64_t target,int rc,const SeStopCall64*call){
 if(!child_after_strict_prefix||!child_stop_enabled_now64())return rc;
 int saved_errno=errno;int status=rc?rc:c->error;
 if(!status){
  if(target==CHILD_SD_READFILE)child_stop_read_result64(c,call);
  if(target==CHILD_SD_RAISE||(CHILD_SD_DESCRIPTION&&target==CHILD_SD_DESCRIPTION))child_stop_name_observe64(c,target,call);
  errno=saved_errno;return rc;
 }
 /* These statuses are runtime control flow, not guest faults. */
 if(status==SE_TAIL_PENDING||status==SE_GUEST_THREAD_EXIT||status==SE_THREAD_CRT_RETURN||status==SE_PROCESS_EXIT){errno=saved_errno;return rc;}
 /* SE64_STOP_ARGS=0: the deferred pre-call frame is filled here, before the
  * report, for exactly the targets child_stop_before64 skipped. */
 if(call&&!call->count&&target>=UINT64_C(0x7000000000)&&target<UINT64_C(0x8000000000))
  child_stop_capture64(c,target,(SeStopCall64*)call);
 return child_stop_fault_result64(c,target,rc,call,status,saved_errno);
}
'''
