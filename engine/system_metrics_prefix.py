#!/usr/bin/env python3
"""Original local-session startup branch before the FindWindowA query."""
import json,struct
from unicorn import x86_const as ux
from lift import Function,constant
import com_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('desktop64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit SE_TARGET at original FindWindowA query; no window enumeration/creation executed'
FRONTIER_DESCRIPTION='WinMain local-session branch and declared platform profile only; main-first pending children, no window/render/boot'
def extend(im,functions):
 global BOUNDARY
 roots=previous.extend(im,functions);imports=[e for d in im.pe.DIRECTORY_ENTRY_IMPORT for e in d.imports];indices=[i for i,e in enumerate(imports)if e.name==b'FindWindowA']
 if len(indices)!=1:raise ValueError('single FindWindowA boundary required')
 BOUNDARY=0x7001000000+16*indices[0];seen={f.address for f in functions};todo=[0x14064d3c0];added=[]
 while todo:
  a=todo.pop()
  if a in seen:continue
  if len(added)>=128:raise ValueError('bounded local-session helper closure')
  f=Function(im,a,None,max_instructions=512,max_span=8192,allow_calls=True,allow_tail=True,allow_indirect_calls=True,allow_untranslated=True);functions.append(f);seen.add(a);added.append(a);todo.extend(sorted(f.calls|f.tails))
 return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* DESKTOP_'+marker+' */')
 driver=previous.driver_extra(driver);driver=driver.replace('/* DESKTOP_EXTRA_INCLUDES */','#include "desktop64.h"\nstatic const SeDesktop64 desktop_state={.remote_session=0};')
 return driver.replace('/* DESKTOP_EXTRA_OUTPUT */','{uint64_t session=desktop_state.remote_session;if(fwrite(&session,8,1,output)!=1)return 5;}')
def finalize_driver(directory):
 previous.finalize_driver(directory);p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),remote_session_profile=False,window_query_executed=False);p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  super().__init__(im,uc,bindings,functions);self.metric_imports={int(b['thunk'],16)for b in bindings if b['name']=='GetSystemMetrics'}
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return se_system_metric_import(c,&desktop_state);'for a in self.metric_imports]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.metric_imports:return super().hook(address)
  if self.uc.reg_read(ux.UC_X86_REG_RCX)&0xffffffff!=0x1000:raise AssertionError('original system metric outside declared local-session profile')
  self.service_hits.add('GetSystemMetrics');self.ret(0);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8;return parent+struct.pack('<Q',0)
