#!/usr/bin/env python3
"""Original first account-name setup after the no-existing-window branch."""
import json,struct
from unicorn import x86_const as ux
from lift import Function,constant
import window_probe_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x1406424a7
USER_NAME=b'se64-user'
USER_CALLS=[]
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('user64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit pre-instruction stop0x1406424a7 after first original account-name setup and ret0 helper'
FRONTIER_DESCRIPTION='original first account-name setup, declared ASCII runtime profile; main-first pending children, no window creation/render/game boot'
def extend(im,functions):
 roots=previous.extend(im,functions);owners=[f for f in functions if previous.BOUNDARY in f.prefix_stops]
 if len(owners)!=1 or BOUNDARY not in owners[0].instructions:raise ValueError('single original owner of post-user initialization boundary required')
 owners[0].prefix_stops.remove(previous.BOUNDARY);owners[0].prefix_stops.add(BOUNDARY)
 seen={f.address for f in functions};todo=[0x14021dbc0,0x140cedd90];added=[]
 while todo:
  a=todo.pop()
  if a in seen:continue
  if len(added)>=128:raise ValueError('bounded account-name setup closure')
  f=Function(im,a,None,max_instructions=1024,max_span=16384,allow_calls=True,allow_tail=True,allow_indirect_calls=True,allow_untranslated=True);functions.append(f);seen.add(a);added.append(a);todo.extend(sorted(f.calls|f.tails))
 return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* USER_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* USER_EXTRA_INCLUDES */','#include "user64.h"\nstatic const SeUser64 user_state={"se64-user"};static uint64_t user_calls;\nstatic int fixture_user_name(SeCpu*c){++user_calls;return se_get_user_name_a_import(c,&user_state);}')
 driver=driver.replace('/* USER_EXTRA_INITIALIZE */','if(n>4)user_calls=0;')
 return driver.replace('/* USER_EXTRA_OUTPUT */','if(fwrite(&user_calls,8,1,output)!=1)return 5;')
def finalize_driver(directory):
 previous.finalize_driver(directory);p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),original_user_calls=USER_CALLS,user_profile='declared se64-user for cross-platform comparison; native effective-POSIX-account adapter independently tested, no Windows token/impersonation/AD');p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global USER_CALLS
  super().__init__(im,uc,bindings,functions);self.user_imports={int(b['thunk'],16)for b in bindings if b['name']=='GetUserNameA'};USER_CALLS=[];self.user_calls=USER_CALLS
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_user_name(c);'for a in self.user_imports]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.user_imports:return super().hook(address)
  buffer=self.uc.reg_read(ux.UC_X86_REG_RCX);count=self.uc.reg_read(ux.UC_X86_REG_RDX);capacity=self.read(count,4);value=USER_NAME+b'\0'
  if not buffer or capacity<len(value)or self.user_calls:raise AssertionError('original username outside first successful profile')
  if self.image_base<=buffer<self.image_base+len(self.pristine):self.static_write(self.uc,0,buffer,len(value),0,None)
  if self.image_base<=count<self.image_base+len(self.pristine):self.static_write(self.uc,0,count,4,0,None)
  self.uc.mem_write(buffer,value);self.write(count,len(value),4);self.user_calls.append({'capacity':capacity,'name':USER_NAME.decode('ascii'),'count_including_NULL':len(value),'result':1});self.service_hits.add('GetUserNameA');self.ret(1);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8
  if len(self.user_calls)!=1:raise AssertionError('one original account-name request required')
  return parent+struct.pack('<Q',1)
