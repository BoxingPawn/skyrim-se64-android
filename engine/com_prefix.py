#!/usr/bin/env python3
"""Original first WinMain COM-apartment registration, before system metrics.

Independent local apartment state, not Windows ole32 execution/class activation.
"""
import json,struct
from lift import Function,constant
import game_entry_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('com64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit SE_TARGET at original GetSystemMetrics call after local COM-apartment registration'
FRONTIER_DESCRIPTION='initial WinMain code/local COM state only; main-first pending original children, no window/render/game boot'
def extend(im,functions):
 global BOUNDARY
 roots=previous.extend(im,functions);imports=[e for d in im.pe.DIRECTORY_ENTRY_IMPORT for e in d.imports];indices=[i for i,e in enumerate(imports)if e.name==b'GetSystemMetrics']
 if len(indices)!=1:raise ValueError('single GetSystemMetrics import required')
 BOUNDARY=0x7001000000+16*indices[0]
 seen={f.address for f in functions};todo=[0x140ce94c0];added=[]
 while todo:
  a=todo.pop()
  if a in seen:continue
  if len(added)>=128:raise ValueError('bounded post-COM helper closure')
  f=Function(im,a,None,max_instructions=512,max_span=8192,allow_calls=True,allow_tail=True,allow_indirect_calls=True,allow_untranslated=True);functions.append(f);seen.add(a);added.append(a);todo.extend(sorted(f.calls|f.tails))
 return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* COM_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* COM_EXTRA_INCLUDES */','#include "com64.h"\nstatic SeComProcess com_process;static _Thread_local SeComThread com_thread;static int com_ready;')
 driver=driver.replace('/* COM_EXTRA_INITIALIZE */','if(n>4){if(!com_ready){if(se_com_setup(&com_process))abort();com_ready=1;}else if(com_thread.references)abort();memset(&com_thread,0,sizeof(com_thread));}')
 return driver.replace('/* COM_EXTRA_OUTPUT */','{uint64_t state[8];se_com_snapshot(&com_process,&com_thread,state);if(fwrite(state,8,8,output)!=8)return 5;}')
def finalize_driver(directory):
 previous.finalize_driver(directory);p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),WinMain_body_executed=True,COM_service_executed=True,COM_scope='independent local apartment registration only, not class activation/RPC/OLE');p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  super().__init__(im,uc,bindings,functions);self.com_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in('CoInitialize','CoInitializeEx','CoUninitialize')}
 def setup(self):
  super().setup();self.com_state=[1,0,0,0,0,0,0,0]
 def dispatch_lines(self):
  mapping={'CoInitialize':'SE_COM_INITIALIZE','CoInitializeEx':'SE_COM_INITIALIZE_EX','CoUninitialize':'SE_COM_UNINITIALIZE'}
  return super().dispatch_lines()+[f'case {constant(a)}:if(!com_thread.process&&se_com_attach(&com_process,&com_thread,fixture_thread(NULL)))return c->error=SE_TARGET;return se_com_import(c,&com_thread,{mapping[name]});'for a,name in self.com_imports.items()]
 def hook(self,address):
  self.finish_division();self.finish_fp();name=self.com_imports.get(address)
  if name is None:return super().hook(address)
  # Only the first observed main-thread CoInitialize(NULL) is admitted here.
  # Repeated/mixed/concurrent native contracts are separately tested.
  from unicorn import x86_const as ux
  if name!='CoInitialize'or self.uc.reg_read(ux.UC_X86_REG_RCX)or self.com_state[6]:raise AssertionError('original COM call outside initial STA profile')
  self.com_state=[2,self.fixture_thread_id,1,0,self.fixture_thread_id,0x7700000100,1,2];self.service_hits.add(name);self.ret(0);return True
 def tail(self):
  parent=super().tail();self.tail_size+=64;return parent+struct.pack('<8Q',*self.com_state)
