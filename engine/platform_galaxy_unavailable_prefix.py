#!/usr/bin/env python3
"""Continue real game startup with an explicitly unavailable native Galaxy backend.

This profile exercises the original error branch, not Galaxy64.dll or SDK
success. All other missing services remain stops. The test is main-thread-only.
"""
import json,struct
from unicorn import x86_const as ux,UC_PROT_READ
from lift import constant
import platform_ccc_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('galaxy_unavailable64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit stop before original RegOpenKeyExA under declared unavailable-native-Galaxy-backend profile; all earlier missing services remain errors'
FRONTIER_DESCRIPTION='cold original main-first startup with native Galaxy initialization failure; no SDK success/window/menu/boot'
ERROR_BASE=0xe10000000
ERROR_METHODS={0x7001100000:0,0x7001100010:1,0x7001100020:2}
CALLS=[]
def extend(image,functions):
 global BOUNDARY
 roots=previous.extend(image,functions);imports=[e for d in image.pe.DIRECTORY_ENTRY_IMPORT for e in d.imports];indices=[i for i,e in enumerate(imports)if e.name==b'RegOpenKeyExA']
 if len(indices)!=1:raise ValueError('single actual original RegOpenKeyExA boundary required')
 BOUNDARY=0x7001000000+16*indices[0];return roots

def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* GALAXY_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* GALAXY_EXTRA_INCLUDES */','''#include "galaxy_unavailable64.h"
static SeGalaxyUnavailable64 native_galaxy_unavailable;static uint8_t native_galaxy_error[SE_GALAXY_ERROR_BYTES];
static uint64_t native_galaxy_calls[128][4],native_galaxy_call_count;
static int fixture_galaxy_unavailable(SeCpu*c,unsigned operation){
 if(native_galaxy_call_count==128)return c->error=SE_TARGET;uint64_t*row=native_galaxy_calls[native_galaxy_call_count];row[0]=operation;row[1]=operation==1?0:se_winarg(c,0);if(c->error)return c->error;
 int result=operation==0?se_galaxy_unavailable_init_import(c,&native_galaxy_unavailable):operation==1?se_galaxy_unavailable_get_error_import(c,&native_galaxy_unavailable):se_galaxy_unavailable_error_import(c,&native_galaxy_unavailable,operation-2);
 if(result)return result;row[2]=c->r[0];row[3]=c->last_error;++native_galaxy_call_count;return 0;
}''')
 driver=driver.replace('/* GALAXY_EXTRA_INITIALIZE */',f'''if(n>4){{se_galaxy_unavailable_setup(&native_galaxy_unavailable,{constant(ERROR_BASE)},native_galaxy_error);if(se_heap_map(c,&heap,{constant(ERROR_BASE)},sizeof(native_galaxy_error),native_galaxy_error,0))abort();native_galaxy_call_count=0;memset(native_galaxy_calls,0,sizeof(native_galaxy_calls));}}''')
 driver=driver.replace('/* GALAXY_EXTRA_OUTPUT */','''{uint64_t state[5]={native_galaxy_unavailable.attempts,native_galaxy_unavailable.queries,native_galaxy_unavailable.options,native_galaxy_unavailable.base,native_galaxy_unavailable.failed};if(fwrite(state,1,sizeof(state),output)!=sizeof(state)||fwrite(native_galaxy_error,1,sizeof(native_galaxy_error),output)!=sizeof(native_galaxy_error)||fwrite(&native_galaxy_call_count,1,8,output)!=8||fwrite(native_galaxy_calls,1,sizeof(native_galaxy_calls),output)!=sizeof(native_galaxy_calls))return 5;}''')
 return driver

def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-galaxy-unavailable-services.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'native_backend_registered':False,'original_Galaxy_DLL_executed':False,'SDK_success_reported':False,'calls':CALLS,'error_proxy':hex(ERROR_BASE),'context_scope':'one guest thread','full_startup_integration_native_verified':False},indent=2)+'\n')

class Oracle(previous.Oracle):
 def __init__(self,image,uc,bindings,functions):
  global CALLS
  super().__init__(image,uc,bindings,functions);self.galaxy_imports={int(b['thunk'],16):0 if b['name'].startswith('?Init@')else 1 for b in bindings if b['name']in('?Init@api@galaxy@@YAXAEBUInitOptions@12@@Z','?GetError@api@galaxy@@YAPEBVIError@12@XZ')};self.galaxy_imports.update({address:slot+2 for address,slot in ERROR_METHODS.items()});CALLS=[];self.galaxy_calls=CALLS;self.galaxy_attempts=self.galaxy_queries=self.galaxy_options=self.galaxy_failed=0
  proxy=bytearray(256);struct.pack_into('<4Q',proxy,0,ERROR_BASE+8,*ERROR_METHODS);proxy[32:46]=b'IRuntimeError\0';message=b'Native Galaxy backend is not registered.\0';proxy[64:64+len(message)]=message;self.galaxy_proxy=bytes(proxy);uc.mem_map(ERROR_BASE,4096);uc.mem_write(ERROR_BASE,self.galaxy_proxy);uc.mem_protect(ERROR_BASE,4096,UC_PROT_READ)
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(address)}:return fixture_galaxy_unavailable(c,{operation});'for address,operation in self.galaxy_imports.items()]
 def hook(self,address):
  operation=self.galaxy_imports.get(address)
  if operation is None:return super().hook(address)
  self.finish_division();self.finish_fp();arg=self.uc.reg_read(ux.UC_X86_REG_RCX)if operation!=1 else 0
  if len(self.galaxy_calls)==128:raise AssertionError('bounded unavailable Galaxy trace')
  if operation==0:
   if self.galaxy_attempts or not arg:raise AssertionError('only one observed native unavailable-backend Init supported')
   fields=struct.unpack('<7Q',self.uc.mem_read(arg,56));port=self.read(arg+56,2)
   if not all(fields[:3])or any(fields[3:])or port:raise AssertionError('additional native Galaxy InitOptions shape needs support')
   self.galaxy_attempts=self.galaxy_failed=1;self.galaxy_options=arg;result=0;self.service_hits.add('Galaxy::Init(native backend unavailable)')
  elif operation==1:self.galaxy_queries+=1;result=ERROR_BASE if self.galaxy_failed else 0;self.service_hits.add('Galaxy::GetError(native backend unavailable)')
  else:
   if not self.galaxy_failed or arg!=ERROR_BASE:raise AssertionError('invalid native Galaxy error proxy')
   result=ERROR_BASE+32 if operation==2 else ERROR_BASE+64 if operation==3 else 3
   self.service_hits.add('Galaxy::IError(native backend unavailable)')
  from crt_prefix import TEB
  error=self.read(TEB+0x68,4);self.galaxy_calls.append([operation,arg,result,error]);self.ret(result);return True
 def tail(self):
  parent=super().tail();self.tail_size+=40+256+8+128*32
  values=[len(self.galaxy_calls)]+[v for row in self.galaxy_calls for v in row]+[0]*((128-len(self.galaxy_calls))*4)
  return parent+struct.pack('<5Q',self.galaxy_attempts,self.galaxy_queries,self.galaxy_options,ERROR_BASE,self.galaxy_failed)+self.galaxy_proxy+struct.pack('<'+'Q'*len(values),*values)
