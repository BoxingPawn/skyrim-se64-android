#!/usr/bin/env python3
"""Original game setup with the loaded guest image's configured logical path."""
import json,struct
from unicorn import x86_const as ux
from lift import constant
import game_setup_prefix as previous
from crt_prefix import TEB
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
MODULE_PATH=b'Z:\\SE64\\Game\\SkyrimSE.exe'
MODULE_CALLS=[]
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('module_file64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION='bounded original game setup and own loaded-image path; no DLL loader/class/window creation/render/boot'
def extend(im,functions):
 global BOUNDARY
 roots=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* MODULE_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* MODULE_EXTRA_INCLUDES */','#include "module_file64.h"\nstatic const SeModuleFile64 module_state={UINT64_C(0x140000000),"Z:\\\\SE64\\\\Game\\\\SkyrimSE.exe"};static uint64_t module_calls;\nstatic int fixture_module_file(SeCpu*c){++module_calls;return se_module_filename_a_import(c,&module_state);}')
 driver=driver.replace('/* MODULE_EXTRA_INITIALIZE */','if(n>4)module_calls=0;')
 return driver.replace('/* MODULE_EXTRA_OUTPUT */','if(fwrite(&module_calls,8,1,output)!=1)return 5;')
def finalize_driver(directory):
 previous.finalize_driver(directory);p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,original_module_path_calls=MODULE_CALLS,module_path_profile='logical loaded GOG guest image path, not helper ELF path or general DLL loader');p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global MODULE_CALLS
  super().__init__(im,uc,bindings,functions);self.module_imports={int(b['thunk'],16)for b in bindings if b['name']=='GetModuleFileNameA'};MODULE_CALLS=[];self.module_calls=MODULE_CALLS
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_module_file(c);'for a in self.module_imports]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.module_imports:return super().hook(address)
  handle,buffer,capacity=[self.uc.reg_read(reg)for reg in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8)];capacity&=0xffffffff
  if handle not in(0,self.image_base)or not capacity or not buffer:raise AssertionError('original module request outside own loaded image profile')
  text=MODULE_PATH[:capacity-1]+b'\0';truncated=len(MODULE_PATH)>=capacity;result=capacity if truncated else len(MODULE_PATH)
  if self.image_base<=buffer<self.image_base+len(self.pristine):self.static_write(self.uc,0,buffer,len(text),0,None)
  self.uc.mem_write(buffer,text)
  if truncated:self.uc.mem_write(TEB+0x68,struct.pack('<I',122))
  self.module_calls.append({'module':hex(handle),'capacity':capacity,'path':MODULE_PATH.decode('ascii'),'result':result,'truncated':truncated});self.service_hits.add('GetModuleFileNameA');self.ret(result);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8;return parent+struct.pack('<Q',len(self.module_calls))
