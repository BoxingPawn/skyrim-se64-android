#!/usr/bin/env python3
"""Original first instance-window query after native original INI setup."""
import json,struct
from unicorn import x86_const as ux
from lift import constant
import file_copy_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x140642496
WINDOW_QUERIES=[]
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('window_lookup64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit pre-instruction stop0x140642496: original instance-window query and no-existing-window branch executed'
FRONTIER_DESCRIPTION='original native directory/INI setup and empty-runtime instance-window query; no actual window creation/menu/render/boot'
def extend(im,functions):
 roots=previous.extend(im,functions);owners=[f for f in functions if BOUNDARY in f.instructions]
 if len(owners)!=1:raise ValueError('single original owner of no-existing-window branch required')
 owners[0].prefix_stops.add(BOUNDARY);return roots
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* WINDOW_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* WINDOW_EXTRA_INCLUDES */','#include "window_lookup64.h"\nstatic const SeWindows64 window_state={NULL,0};static uint64_t window_queries;\nstatic int fixture_find_window(SeCpu*c){++window_queries;return se_find_window_a_import(c,&window_state);}')
 driver=driver.replace('/* WINDOW_EXTRA_INITIALIZE */','if(n>4)window_queries=0;')
 return driver.replace('/* WINDOW_EXTRA_OUTPUT */','{uint64_t state[]={window_queries,window_state.count};if(fwrite(state,8,2,output)!=2)return 5;}')
def finalize_driver(directory):
 previous.finalize_driver(directory);p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),window_query_executed=True,original_window_queries=WINDOW_QUERIES,native_window_scope='new isolated runtime with zero native Win32-adapter windows; no external OS desktop enumeration or window creation');p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global WINDOW_QUERIES
  super().__init__(im,uc,bindings,functions);self.window_imports={int(b['thunk'],16)for b in bindings if b['name']=='FindWindowA'};WINDOW_QUERIES=[];self.window_queries=WINDOW_QUERIES
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_find_window(c);'for a in self.window_imports]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.window_imports:return super().hook(address)
  cls=self.uc.reg_read(ux.UC_X86_REG_RCX);title=self.uc.reg_read(ux.UC_X86_REG_RDX)
  if not cls or title:raise AssertionError('original window query outside class-only first-instance profile')
  name=self.bytestring(cls)
  if not 0<len(name)<256 or not name.isascii():raise AssertionError('original window class outside bounded ASCII profile')
  self.window_queries.append({'class_name':name.decode('ascii'),'title':None,'native_runtime_window_count':0,'result':0});self.service_hits.add('FindWindowA');self.ret(0);return True
 def tail(self):
  parent=super().tail();self.tail_size+=16
  if len(self.window_queries)!=1:raise AssertionError('exactly one original instance-window lookup required')
  return parent+struct.pack('<2Q',1,0)
