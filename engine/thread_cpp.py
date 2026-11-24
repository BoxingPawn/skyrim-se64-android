#!/usr/bin/env python3
"""Original initializer prefix under an explicit main-first scheduling fixture.

CreateThread creates real native threads and maps private guest storage. The
main turn has a quantum larger than its instruction budget, so child CPUs stay
pending until this bounded prefix ends. No original child execution/boot claim.
Isolated manager and guest-thread scheduling proofs are separate prerequisites.
"""
import json,struct
from unicorn import x86_const as ux
from lift import constant
import math_cpp as previous
import tls_cpp_prefix as tls
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
GUEST_BASE=0xc00000000
GUEST_BYTES=0x90000
GUEST_STRIDE=0x100000
THREAD_BASE=0x7500000000
FIRST_ID=0x10000
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('execution.h','guest_threads.h','threads.h','time64.h','memory_compare.h')
STOP_DESCRIPTION='explicit next original callback; main-first schedule with created native child threads pending'
FRONTIER_DESCRIPTION='one main-first original startup profile; no original child CPU execution, WinMain or game boot'
prepare_image=previous.prepare_image
def extend(im,functions):
 global BOUNDARY,STOP_DESCRIPTION
 roots=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY
 if BOUNDARY==0x14153c764:STOP_DESCRIPTION='explicit pre-instruction stop after real _initterm returned; all selected original C++ callbacks completed, not WinMain'
 return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  old='/* '+marker+' */';assert driver.count(old)==1;driver=driver.replace(old,old+'\n/* THREAD_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* THREAD_EXTRA_INCLUDES */','''#include "guest_threads.h"
#include "time64.h"
#include "memory_compare.h"
static int guest_fixture_uptime(void*unused,uint64_t*out){(void)unused;*out=UINT64_C(0x123456789);return 1;}
static SeExecution guest_execution;static SeExecutionTurn main_guest_turn;
static SeGuestThreads guest_threads;static int guest_threads_ready;static SeVm guest_stack32_vm;
static int fixture_thread_priority(SeCpu*c){
 uint64_t h=se_winarg(c,0);int32_t p=(int32_t)(uint32_t)se_winarg(c,1);if(c->error)return c->error;
 if(h==SE_CURRENT_THREAD_PSEUDO){if(p!=15)return c->error=SE_TARGET;return se_crt_return(c,1);}
 if(p < -2||p > 2)return c->error=SE_TARGET;
 if(pthread_mutex_lock(&guest_threads.native.gate))return c->error=SE_TARGET;
 SeThread*t=se_thread_locked(&guest_threads.native,h);int valid=t&&!t->finished;pthread_mutex_unlock(&guest_threads.native.gate);
 if(!valid)return c->error=SE_TARGET;return se_crt_return(c,1);
}
static int fixture_resume_thread(SeCpu*c){
 uint64_t h=se_winarg(c,0);if(c->error)return c->error;
 uint32_t result=se_thread_operation(c,&guest_threads.native,SE_THREAD_RESUME,h,0);
 if(c->error)return c->error;return se_crt_return(c,result);
}''')
 d=tls.DESCRIPTOR
 setup=f'''if(n>4){{
        if(!guest_threads_ready){{
            if(se_execution_setup(&guest_execution))abort();
            main_guest_turn=(SeExecutionTurn){{&guest_execution,0,{instruction_budget+1},&heap}};
            if(se_execution_enter(&main_guest_turn))abort();
            if(se_vm_setup(c,&guest_stack32_vm,&heap,UINT64_C(0xe00000000),UINT64_C(0x4000000),UINT64_C(0x2000000)))abort();
            SeGuestThreadConfig config={{.base={constant(GUEST_BASE)},.return_pc=UINT64_C(0x7fffffff10),.tls_source={constant(d['raw_address'])},.process_id=fixture_process(NULL),.quantum=1024,.tls_raw={d['raw_size']},.tls_zero={d['zero_fill']},.first_id={FIRST_ID},.stack32_vm=&guest_stack32_vm}};
            if(se_guest_threads_setup(&guest_threads,&guest_execution,&heap,c,&config))abort();
            guest_threads_ready=1;
        }}else{{
            if(guest_threads.native.count)abort(); /* exactly one original profile */
            guest_threads.providers=*c;guest_threads.config.process_id=fixture_process(NULL);
        }}
        if(se_execution_bind(c,&main_guest_turn,{instruction_budget+1}))abort();
    }}'''
 driver=driver.replace('/* THREAD_EXTRA_INITIALIZE */',setup)
 output='''{uint64_t state[385]={0};pthread_mutex_lock(&guest_threads.native.gate);
        state[0]=guest_threads.native.count;
        for(unsigned i=0;i<guest_threads.native.count;++i){SeThread*p=&guest_threads.native.objects[i];size_t j=1+6*i;
            if(p->finished||guest_threads.slots[i].cpu.steps)abort();
            state[j]=SE_THREAD_BASE+16*i;state[j+1]=p->start;state[j+2]=p->parameter;
            state[j+3]=p->id|((uint64_t)p->suspended<<32);state[j+4]=p->active|((uint64_t)p->finished<<32);state[j+5]=p->exit_code|((uint64_t)p->fault<<32);
        }pthread_mutex_unlock(&guest_threads.native.gate);
        if(fwrite(state,8,385,output)!=385)return 5;
        for(unsigned i=0;i<guest_threads.native.count;++i)if(fwrite(guest_threads.slots[i].data,1,SE_GUEST_BYTES,output)!=SE_GUEST_BYTES)return 5;
    }
    /* Bounded helper process exits with its main turn held. Pending native
       children never execute guest code or use torn-down process providers.
       This is not a guest ExitProcess/TLS/CRT teardown compatibility proof. */'''
 return driver.replace('/* THREAD_EXTRA_OUTPUT */',output)
def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-thread-services.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'main_quantum':instruction_budget+1,'instruction_budget':instruction_budget,'created_threads':THREADS,'priority_calls':THREAD_PRIORITIES,'resume_calls':THREAD_RESUMES,'original_child_instructions_executed':0,'native_helper_process_exit_ends_pending_threads':True,'no_guest_thread_teardown_compatibility_claim':True},indent=2)+'\n')
THREADS=[]
THREAD_PRIORITIES=[]
THREAD_RESUMES=[]
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global THREADS,THREAD_PRIORITIES,THREAD_RESUMES
  super().__init__(im,uc,bindings,functions);self.original_image=im;self.thread_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in('CreateThread','GetTickCount64','memcmp','SetThreadPriority','ResumeThread')};THREADS=[];THREAD_PRIORITIES=[];THREAD_RESUMES=[];self.threads=THREADS
 def setup(self):
  super().setup()
  if self.threads:raise AssertionError('main-first thread prefix supports exactly one cold profile')
 def dispatch_lines(self):
  mapping={'CreateThread':'se_guest_thread_create_import(c,&main_guest_turn,&guest_threads);','GetTickCount64':'se_tickcount64_import(c,guest_fixture_uptime,NULL);','memcmp':'se_memcmp_import(c);','SetThreadPriority':'fixture_thread_priority(c);','ResumeThread':'fixture_resume_thread(c);'}
  return super().dispatch_lines()+[f'case {constant(a)}:return '+mapping[name]for a,name in self.thread_imports.items()]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.thread_imports:return super().hook(address)
  if self.thread_imports[address]=='GetTickCount64':self.service_hits.add('GetTickCount64');self.ret(0x123456789);return True
  if self.thread_imports[address]=='memcmp':
   a,b,n=[self.uc.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8)]
   if n:self.move_span(a,n);self.move_span(b,n)
   left=bytes(self.uc.mem_read(a,n))if n else b'';right=bytes(self.uc.mem_read(b,n))if n else b'';result=next((x-y for x,y in zip(left,right)if x!=y),0)
   self.service_hits.add('memcmp');self.ret(result&0xffffffff);return True
  if self.thread_imports[address]=='SetThreadPriority':
   handle=self.uc.reg_read(ux.UC_X86_REG_RCX);priority=self.uc.reg_read(ux.UC_X86_REG_RDX)&0xffffffff
   if priority&0x80000000:priority-=0x100000000
   if handle==0xfffffffffffffffe:
    if priority!=15:raise AssertionError(f'original SetThreadPriority pseudo-handle profile changed: priority={priority}')
   else:
    match=next((t for t in self.threads if int(t['handle'],16)==handle),None)
    if match is None or priority not in(-2,-1,0,1,2):raise AssertionError(f'original SetThreadPriority outside live owned-thread profile: handle={handle:#x} priority={priority}')
    match['priority']=priority
   THREAD_PRIORITIES.append({'handle':hex(handle),'priority':priority,'result':1,'last_error_preserved':True})
   self.service_hits.add('SetThreadPriority');self.ret(1);return True
  if self.thread_imports[address]=='ResumeThread':
   handle=self.uc.reg_read(ux.UC_X86_REG_RCX)
   match=next((t for t in self.threads if int(t['handle'],16)==handle),None)
   if match is None:raise AssertionError(f'original ResumeThread outside pending owned-thread profile: handle={handle:#x}')
   result=match['suspended'];match['suspended']=0
   THREAD_RESUMES.append({'handle':hex(handle),'previous_suspend_count':result,'result':result,'last_error_preserved':True})
   self.service_hits.add('ResumeThread');self.ret(result);return True
  u=self.uc;security,stack,start,parameter=[u.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)];rsp=u.reg_read(ux.UC_X86_REG_RSP);flags=self.read(rsp+40)&0xffffffff;id_out=self.read(rsp+48)
  if security or stack not in(0,0x40000,0x8000)or flags not in(0,4)or len(self.threads)>=64:raise AssertionError(f'original CreateThread outside declared default/256KiB/32KiB stack fixture: security={security:#x} stack={stack:#x} flags={flags:#x} count={len(self.threads)}')
  if not self.original_image.executable(start):raise AssertionError('original thread start is not executable')
  n=len(self.threads);tid=FIRST_ID+4*n;handle=THREAD_BASE+16*n;base=GUEST_BASE+n*GUEST_STRIDE
  u.mem_map(base,GUEST_BYTES)
  if id_out:
   self.move_span(id_out,4,True)
   if self.image_base<=id_out<self.image_base+len(self.pristine):self.static_write(u,0,id_out,4,0,None)
   self.write(id_out,tid,4)
  self.threads.append({'handle':hex(handle),'start':hex(start),'parameter':hex(parameter),'stack_bytes':stack,'id':tid,'suspended':int(bool(flags&4)),'guest_base':hex(base),'original_instructions_executed':0});self.service_hits.add('CreateThread');self.ret(handle);return True
 def tail(self):
  parent=super().tail();state=[len(self.threads)]
  for i in range(64):
   if i<len(self.threads):t=self.threads[i];state.extend((int(t['handle'],16),int(t['start'],16),int(t['parameter'],16),t['id']|(t['suspended']<<32),1,259))
   else:state.extend((0,)*6)
  extra=struct.pack('<385Q',*state)+b''.join(bytes(self.uc.mem_read(int(t['guest_base'],16),GUEST_BYTES))for t in self.threads);self.tail_size+=len(extra);return parent+extra
