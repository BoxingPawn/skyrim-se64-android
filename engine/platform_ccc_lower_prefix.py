#!/usr/bin/env python3
"""Continue real original CCC startup through bounded ASCII buffer lowering."""
import struct,json
from unicorn import x86_const as ux
from lift import constant
from crt_prefix import TEB
import platform_file_prefix as previous
import game_setup_prefix
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('string_lower64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit stop before original RegisterClassA after readonly CCC startup; earlier missing services remain errors'
FRONTIER_DESCRIPTION='bounded original readonly CCC/lowercase startup; no window/menu/boot'
CALLS=[]
def extend(image,functions):
 global BOUNDARY
 roots=previous.extend(image,functions);BOUNDARY=game_setup_prefix.BOUNDARY;return roots

def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* LOWER_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* LOWER_EXTRA_INCLUDES */','''#include "string_lower64.h"
static uint64_t original_lower_count,original_lowers[64][4];
static int fixture_original_lower(SeCpu*c){
 if(original_lower_count==64)return c->error=SE_TARGET;uint64_t*row=original_lowers[original_lower_count];row[0]=se_winarg(c,0);row[1]=se_winarg(c,1);if(c->error)return c->error;
 int result=se_strlwr_s_import(c);if(result)return result;row[2]=c->r[0];row[3]=c->last_error;++original_lower_count;return 0;
}''')
 driver=driver.replace('/* LOWER_EXTRA_INITIALIZE */','if(n>4){original_lower_count=0;memset(original_lowers,0,sizeof(original_lowers));}')
 driver=driver.replace('/* LOWER_EXTRA_OUTPUT */','if(fwrite(&original_lower_count,1,8,output)!=8||fwrite(original_lowers,1,sizeof(original_lowers),output)!=sizeof(original_lowers))return 5;')
 return driver

def finalize_driver(directory):
 previous.finalize_driver(directory);(directory/'original-ccc-lower-calls.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'boundary':hex(BOUNDARY),'calls':CALLS,'class_registration_executed':False},indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,image,uc,bindings,functions):
  global CALLS
  super().__init__(image,uc,bindings,functions);self.lower_imports={int(b['thunk'],16)for b in bindings if b['name']=='_strlwr_s'};CALLS=[];self.lower_calls=CALLS
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_original_lower(c);'for a in self.lower_imports]
 def hook(self,address):
  if address not in self.lower_imports:return super().hook(address)
  self.finish_division();self.finish_fp();source=self.uc.reg_read(ux.UC_X86_REG_RCX);capacity=self.uc.reg_read(ux.UC_X86_REG_RDX)
  if not source or not capacity or len(self.lower_calls)==64:raise AssertionError('original lowercase invalid-handler/bounded-call profile')
  data=self.bytestring(source)
  if len(data)>=min(capacity,1048576)or any(ch>=128 for ch in data):raise AssertionError('original lowercase requires additional locale/source support')
  self.move_span(source,len(data)+1,True);self.uc.mem_write(source,data.lower()+b'\0');error=self.read(TEB+0x68,4);self.lower_calls.append([source,capacity,0,error]);self.service_hits.add('_strlwr_s');self.ret(0);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8+64*32;values=[len(self.lower_calls)]+[x for row in self.lower_calls for x in row]+[0]*((64-len(self.lower_calls))*4);return parent+struct.pack('<'+'Q'*len(values),*values)
