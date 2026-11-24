#!/usr/bin/env python3
"""Real copied INI missing-key continuation, stopping after the first read."""
import json,struct,configparser
from unicorn import x86_const as ux
from lift import constant
from crt_prefix import TEB
import string_character_prefix as previous
import file_copy_prefix
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x140e0d6f7
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('ini_missing_int64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit pre-instruction stop after first actual copied INI missing-key query; no window/menu/boot'
FRONTIER_DESCRIPTION='cold original startup with native unavailable Galaxy, absent legacy registry, byte strings and real copied INI missing-key read'
CALLS=[]
def extend(image,functions):
 # The observed caller body is admitted later by the shared closure. The
 # native test driver stops immediately after this first provider return;
 # the original oracle stops before executing the same return-PC instruction.
 return previous.extend(image,functions)

def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* INI_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* INI_EXTRA_INCLUDES */','''#include "ini_missing_int64.h"
static uint64_t native_ini_count,native_ini_calls[128][6];
static int fixture_ini_missing(SeCpu*c){
 if(native_ini_count==128)return c->error=SE_TARGET;uint64_t*row=native_ini_calls[native_ini_count];for(unsigned i=0;i<4;++i)row[i]=se_winarg(c,i);if(c->error)return c->error;
 int result=se_ini_missing_int_a_import(c,&folder_state);if(result)return result;row[4]=c->r[0];row[5]=c->last_error;++native_ini_count;return c->error=SE_TARGET; /* explicit test boundary after first completed provider call */
}''')
 driver=driver.replace('/* INI_EXTRA_INITIALIZE */','if(n>4){native_ini_count=0;memset(native_ini_calls,0,sizeof(native_ini_calls));}')
 driver=driver.replace('/* INI_EXTRA_OUTPUT */','if(fwrite(&native_ini_count,1,8,output)!=8||fwrite(native_ini_calls,1,sizeof(native_ini_calls),output)!=sizeof(native_ini_calls))return 5;')
 return driver

def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-ini-missing-services.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'calls':CALLS,'real_copied_source_bytes':len(file_copy_prefix.SOURCE_BYTES),'present_values_supported':False,'native_full_startup_integration_verified':False},indent=2)+'\n')

class Oracle(previous.Oracle):
 def __init__(self,image,uc,bindings,functions):
  global CALLS
  super().__init__(image,uc,bindings,functions);self.ini_imports={int(b['thunk'],16)for b in bindings if b['name']=='GetPrivateProfileIntA'};CALLS=[];self.ini_calls=CALLS;self.ini_parser=configparser.RawConfigParser();self.ini_parser.read_string(file_copy_prefix.SOURCE_BYTES.decode('ascii'))
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_ini_missing(c);'for a in self.ini_imports]
 def hook(self,address):
  if address not in self.ini_imports:return super().hook(address)
  self.finish_division();self.finish_fp();args=[self.uc.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)];section=self.bytestring(args[0]).decode('ascii');key=self.bytestring(args[1]).decode('ascii');filename=self.bytestring(args[3]).decode('ascii')
  if len(self.file_copies)!=1 or filename.casefold()!=self.file_copies[0]['destination'].casefold()or len(self.ini_calls)==128:raise AssertionError('INI file/call outside actual copied source profile')
  if any(s.casefold()==section.casefold()and self.ini_parser.has_option(s,key)for s in self.ini_parser.sections()):raise AssertionError('present INI integer value requires conversion support')
  result=args[2]&0xffffffff;self.ini_calls.append(args+[result,self.read(TEB+0x68,4)]);self.service_hits.add('GetPrivateProfileIntA(actual copied INI, missing key)');self.ret(result);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8+128*48;values=[len(self.ini_calls)]+[v for row in self.ini_calls for v in row]+[0]*((128-len(self.ini_calls))*6);return parent+struct.pack('<'+'Q'*len(values),*values)
