#!/usr/bin/env python3
"""Actual original startup after all static callbacks, stop before WinMain.

Main-first fixture only; native child CPUs remain pending. Original post-init
helpers execute unchanged; unknown services/TLS callbacks stop explicitly.
"""
import json,struct
from unicorn import x86_const as ux
from lift import Function,constant
import thread_cpp as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x140640bd0
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('launch64.h',)
COMMAND=0xd00000000
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit SE_TARGET at actual original WinMain entry, before any WinMain instruction'
FRONTIER_DESCRIPTION='original startup only, main-first pending child CPUs; no WinMain body/menu/render/game boot'
def extend(im,functions):
 roots=previous.extend(im,functions)
 if previous.BOUNDARY!=0x14153c764:raise ValueError('WinMain prefix requires the complete original C++ table')
 owner=[f for f in functions if 0x14153c764 in f.prefix_stops]
 if len(owner)!=1:raise ValueError('missing exact original post-initializer boundary')
 owner[0].prefix_stops.remove(0x14153c764)
 seen={f.address for f in functions};todo=[0x14153dad4,0x14153dadc,0x14153bb6c,0x14153cfc0,0x14153dfe0];added=[]
 while todo:
  a=todo.pop()
  if a in seen or a==BOUNDARY:continue
  if len(added)>=128:raise ValueError('bounded post-startup helper closure exceeded')
  f=Function(im,a,None,max_instructions=512,max_span=8192,allow_calls=True,allow_tail=True,allow_indirect_calls=True,allow_untranslated=True)
  functions.append(f);seen.add(a);added.append(a);todo.extend(sorted(f.calls|f.tails))
 return roots
def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-post-startup.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'boundary':hex(BOUNDARY),'WinMain_body_executed':False,'original_child_instructions_executed':0,'launch_profile':'flags0/show0; narrow command line --se64-oracle, not general argv parsing or an Android window'},indent=2)+'\n')
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* LAUNCH_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* LAUNCH_EXTRA_INCLUDES */',f'#include "launch64.h"\nstatic uint8_t launch_command[4096];\nstatic const SeLaunch64 launch_state={{.command_line={constant(COMMAND)}}};')
 driver=driver.replace('/* LAUNCH_EXTRA_INITIALIZE */',f'if(n>4){{memset(launch_command,0,sizeof(launch_command));memcpy(launch_command,"--se64-oracle",14);if(se_heap_map(c,&heap,{constant(COMMAND)},sizeof(launch_command),launch_command,0))abort();}}')
 return driver.replace('/* LAUNCH_EXTRA_OUTPUT */','if(fwrite(launch_command,1,sizeof(launch_command),output)!=sizeof(launch_command))return 5;')
class Oracle(previous.Oracle):
 additional_memory=previous.Oracle.additional_memory+((COMMAND,COMMAND+4096),)
 def __init__(self,im,uc,bindings,functions):
  super().__init__(im,uc,bindings,functions);uc.mem_map(COMMAND,4096);self.launch_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in('GetStartupInfoW','_get_narrow_winmain_command_line')}
 def setup(self):
  super().setup();self.uc.mem_write(COMMAND,b'--se64-oracle\0'+bytes(4096-14))
 def dispatch_lines(self):
  return super().dispatch_lines()+[f'case {constant(a)}:return '+('se_startup_info_w_import(c,&launch_state);'if name=='GetStartupInfoW'else'se_winmain_command_line_import(c,&launch_state);')for a,name in self.launch_imports.items()]
 def hook(self,address):
  self.finish_division();self.finish_fp();u=self.uc
  if address in self.memset_imports and self.read(u.reg_read(ux.UC_X86_REG_RSP))==0x14153cfd7:
   dest=u.reg_read(ux.UC_X86_REG_RCX);n=u.reg_read(ux.UC_X86_REG_R8);value=u.reg_read(ux.UC_X86_REG_RDX)&255
   if n!=104 or value:raise AssertionError('original startup-info104-byte zero initialization changed')
   self.move_span(dest,n,True);u.mem_write(dest,bytes(n));self.service_hits.add('memset');self.ret(dest);return True
  name=self.launch_imports.get(address)
  if name is None:return super().hook(address)
  self.service_hits.add(name)
  if name=='_get_narrow_winmain_command_line':self.ret(COMMAND);return True
  dest=u.reg_read(ux.UC_X86_REG_RCX);self.move_span(dest,104,True);u.mem_write(dest,struct.pack('<I',104)+bytes(100));self.ret(0);return True
 def tail(self):
  parent=super().tail();self.tail_size+=4096;return parent+bytes(self.uc.mem_read(COMMAND,4096))
