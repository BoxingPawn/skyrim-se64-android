#!/usr/bin/env python3
"""Original next game setup with a consistent logical working directory."""
import json,struct
from unicorn import x86_const as ux
from lift import constant
import module_file_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
CURRENT_DIRECTORY=b'Z:\\SE64\\Game'
DIRECTORY_QUERIES=[]
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('current_directory64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION='bounded original platform setup with loaded image/logical guest cwd; no class/window/render/boot'
def extend(im,functions):
 global BOUNDARY
 if previous.MODULE_PATH.rsplit(b'\\',1)[0]!=CURRENT_DIRECTORY:raise ValueError('initial module/cwd profile mismatch')
 roots=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* CWD_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* CWD_EXTRA_INCLUDES */','#include "current_directory64.h"\nstatic const SeCurrentDirectory64 current_directory={"Z:\\\\SE64\\\\Game"};static uint64_t cwd_queries;\nstatic int fixture_current_directory(SeCpu*c){++cwd_queries;return se_get_current_directory_a_import(c,&current_directory);}')
 driver=driver.replace('/* CWD_EXTRA_INITIALIZE */','if(n>4)cwd_queries=0;')
 return driver.replace('/* CWD_EXTRA_OUTPUT */','if(fwrite(&cwd_queries,8,1,output)!=1)return 5;')
def finalize_driver(directory):
 previous.finalize_driver(directory);p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,original_cwd_queries=DIRECTORY_QUERIES,guest_cwd_profile='declared initial logical Z:\\SE64\\Game; native process cwd is untouched; SetCurrentDirectory/file resolution not implemented here');p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global DIRECTORY_QUERIES
  super().__init__(im,uc,bindings,functions);self.cwd_imports={int(b['thunk'],16)for b in bindings if b['name']=='GetCurrentDirectoryA'};DIRECTORY_QUERIES=[];self.cwd_queries=DIRECTORY_QUERIES
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_current_directory(c);'for a in self.cwd_imports]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.cwd_imports:return super().hook(address)
  capacity=self.uc.reg_read(ux.UC_X86_REG_RCX)&0xffffffff;buffer=self.uc.reg_read(ux.UC_X86_REG_RDX);needed=len(CURRENT_DIRECTORY)+1
  if capacity<needed:result=needed
  else:
   if not buffer:raise AssertionError('original cwd successful request needs valid buffer')
   if self.image_base<=buffer<self.image_base+len(self.pristine):self.static_write(self.uc,0,buffer,needed,0,None)
   self.uc.mem_write(buffer,CURRENT_DIRECTORY+b'\0');result=len(CURRENT_DIRECTORY)
  self.cwd_queries.append({'capacity':capacity,'directory':CURRENT_DIRECTORY.decode('ascii'),'result':result});self.service_hits.add('GetCurrentDirectoryA');self.ret(result);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8;return parent+struct.pack('<Q',len(self.cwd_queries))
