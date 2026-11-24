#!/usr/bin/env python3
"""Borrow the resident native kernel module, stop before actual pool barrier."""
import json,struct
from unicorn import x86_const as ux
from lift import constant
from crt_prefix import TEB
import plugins_stream_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x140d02bd7
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('logical_processor_info64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit original pre-instruction stop before first blocking pool semaphore wait; no child instructions/window/boot'
FRONTIER_DESCRIPTION='original main-first configuration, missing Plugins stream, borrowed resident kernel module and pool-wait preparation'
CALLS=[]
def extend(image,functions):
 roots=previous.extend(image,functions);owners=[f for f in functions if BOUNDARY in f.instructions]
 if len(owners)!=1:raise AssertionError('unique original pool-wait caller required')
 owners[0].prefix_stops.add(BOUNDARY);return roots

def driver_extra(driver):
 for marker in ('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* MODULE_A_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* MODULE_A_EXTRA_INCLUDES */','''static uint64_t module_a_borrow_count,module_a_borrow_calls[16][4];
static int fixture_borrow_module_a(SeCpu*c){
 if(module_a_borrow_count==16)return c->error=SE_TARGET;uint64_t*row=module_a_borrow_calls[module_a_borrow_count];row[0]=se_winarg(c,0);if(c->error)return c->error;
 int result=se_kernel_get_module_a_import(c,&platform_kernel);if(result)return result;row[1]=c->r[0];row[2]=platform_kernel.acquired;row[3]=c->last_error;++module_a_borrow_count;return 0;
}''')
 driver=driver.replace('/* MODULE_A_EXTRA_INITIALIZE */','if(n>4){module_a_borrow_count=0;memset(module_a_borrow_calls,0,sizeof(module_a_borrow_calls));}')
 return driver.replace('/* MODULE_A_EXTRA_OUTPUT */','if(fwrite(&module_a_borrow_count,1,8,output)!=8||fwrite(module_a_borrow_calls,1,sizeof(module_a_borrow_calls),output)!=sizeof(module_a_borrow_calls))return 5;')
def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-borrowed-module-services.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'calls':CALLS,'reference_count_incremented':False,'original_Windows_DLL_executed':False,'native_full_original_integration_verified':False,'boundary':hex(BOUNDARY)},indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,image,uc,bindings,functions):
  global CALLS
  super().__init__(image,uc,bindings,functions);self.module_a_imports={int(b['thunk'],16)for b in bindings if b['name']=='GetModuleHandleA'};CALLS=[];self.module_a_calls=CALLS;self.module_a_image_base=image.base
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_borrow_module_a(c);'for a in self.module_a_imports]
 def hook(self,address):
  if address not in self.module_a_imports:return super().hook(address)
  self.finish_division();self.finish_fp();pointer=self.uc.reg_read(ux.UC_X86_REG_RCX)
  if pointer:
   name=self.bytestring(pointer)
   if name.lower()not in(b'kernel32',b'kernel32.dll',b'kernelbase.dll',b'api-ms-win-core-synch-l1-2-0.dll'):raise AssertionError('unmodeled original borrowed module')
   self.move_span(pointer,len(name)+1);result=0x7100000000
  else:result=self.module_a_image_base
  if len(self.module_a_calls)==16:raise AssertionError('bounded borrowed module trace')
  self.module_a_calls.append([pointer,result,self.kernel_references,self.read(TEB+0x68,4)]);self.service_hits.add('GetModuleHandleA(borrow native resident provider)');self.ret(result);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8+16*32
  values=[len(self.module_a_calls)]+[v for row in self.module_a_calls for v in row]+[0]*((16-len(self.module_a_calls))*4)
  return parent+struct.pack('<'+'Q'*len(values),*values)
