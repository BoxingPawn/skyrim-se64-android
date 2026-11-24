#!/usr/bin/env python3
"""Original byte-string parser continuation, with bounded native strchr."""
import json,struct
from unicorn import x86_const as ux
from lift import constant
from crt_prefix import TEB
import registry_absent_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files
prepare_image=previous.prepare_image
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION='cold original main-first startup with unavailable native Galaxy, declared absent legacy registry and native byte-string parsing; no window/menu/boot'
TRACE_LIMIT=4096
CALLS=[]
def extend(image,functions):
 global BOUNDARY
 roots=previous.extend(image,functions);BOUNDARY=previous.BOUNDARY;return roots

def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* CHARACTER_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* CHARACTER_EXTRA_INCLUDES */','''static uint64_t native_character_count,native_character_calls[4096][4];
static int fixture_character(SeCpu*c){
 if(native_character_count==4096)return c->error=SE_TARGET;uint64_t*row=native_character_calls[native_character_count];row[0]=se_winarg(c,0);row[1]=se_winarg(c,1);if(c->error)return c->error;
 int result=se_strchr_import(c);if(result)return result;row[2]=c->r[0];row[3]=c->last_error;++native_character_count;return 0;
}'''.replace('4096',str(TRACE_LIMIT)))
 driver=driver.replace('/* CHARACTER_EXTRA_INITIALIZE */','if(n>4){native_character_count=0;memset(native_character_calls,0,sizeof(native_character_calls));}')
 driver=driver.replace('/* CHARACTER_EXTRA_OUTPUT */','if(fwrite(&native_character_count,1,8,output)!=8||fwrite(native_character_calls,1,sizeof(native_character_calls),output)!=sizeof(native_character_calls))return 5;')
 return driver

def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-character-services.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'calls':CALLS,'reference':'bounded byte strings and unsigned-byte search conversion; native C library checked separately','trace_limit':TRACE_LIMIT,'native_full_startup_integration_verified':False},indent=2)+'\n')

class Oracle(previous.Oracle):
 def __init__(self,image,uc,bindings,functions):
  global CALLS
  super().__init__(image,uc,bindings,functions);self.character_imports={int(b['thunk'],16)for b in bindings if b['name']=='strchr'};CALLS=[];self.character_calls=CALLS
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(address)}:return fixture_character(c);'for address in self.character_imports]
 def hook(self,address):
  if address not in self.character_imports:return super().hook(address)
  self.finish_division();self.finish_fp();source=self.uc.reg_read(ux.UC_X86_REG_RCX);raw=self.uc.reg_read(ux.UC_X86_REG_RDX);data=self.bytestring(source)
  if len(data)>=1048576 or len(self.character_calls)>=TRACE_LIMIT:raise AssertionError('bounded original strchr source/call count')
  self.move_span(source,len(data)+1);character=raw&255;position=len(data)if not character else data.find(bytes([character]));result=0 if position<0 else source+position;self.character_calls.append([source,raw,result,self.read(TEB+0x68,4)]);self.service_hits.add('strchr');self.ret(result);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8+TRACE_LIMIT*32;values=[len(self.character_calls)]+[v for row in self.character_calls for v in row]+[0]*((TRACE_LIMIT-len(self.character_calls))*4);return parent+struct.pack('<'+'Q'*len(values),*values)
