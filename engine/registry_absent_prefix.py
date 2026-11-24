#!/usr/bin/env python3
"""Declared empty-native-registry continuation after unavailable Galaxy backend.

Only the observed legacy Skyrim HKLM key is admitted as absent. No key/value
success is fabricated; any further registry API or key remains an explicit stop.
"""
import json,struct
from unicorn import x86_const as ux
from lift import constant
from crt_prefix import TEB
import platform_galaxy_unavailable_prefix as previous
import game_setup_prefix
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('registry_absent64.h',)
prepare_image=previous.prepare_image
KEY=b'Software\\Bethesda Softworks\\Skyrim'
CALLS=[]
STOP_DESCRIPTION='explicit stop before original RegisterClassA with unavailable native Galaxy and empty legacy registry; other missing services remain errors'
FRONTIER_DESCRIPTION='cold original main-first startup with explicit unavailable Galaxy and empty native legacy registry; no window/menu/boot'
def extend(image,functions):
 global BOUNDARY
 roots=previous.extend(image,functions);BOUNDARY=game_setup_prefix.BOUNDARY;return roots

def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* REGISTRY_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* REGISTRY_EXTRA_INCLUDES */','''#include "registry_absent64.h"
static uint64_t native_registry_count,native_registry_calls[64][7];
static int fixture_registry_absent(SeCpu*c){
 if(native_registry_count==64)return c->error=SE_TARGET;uint64_t*row=native_registry_calls[native_registry_count];for(unsigned i=0;i<5;++i)row[i]=se_winarg(c,i);if(c->error)return c->error;
 int result=se_reg_open_absent_hklm_a_import(c,"Software\\\\Bethesda Softworks\\\\Skyrim");if(result)return result;row[5]=c->r[0];row[6]=c->last_error;++native_registry_count;return 0;
}''')
 driver=driver.replace('/* REGISTRY_EXTRA_INITIALIZE */','if(n>4){native_registry_count=0;memset(native_registry_calls,0,sizeof(native_registry_calls));}')
 driver=driver.replace('/* REGISTRY_EXTRA_OUTPUT */','if(fwrite(&native_registry_count,1,8,output)!=8||fwrite(native_registry_calls,1,sizeof(native_registry_calls),output)!=sizeof(native_registry_calls))return 5;')
 return driver

def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-empty-registry-services.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'native_registry_profile':'no registered legacy Skyrim HKLM key','declared_missing_key':KEY.decode(),'calls':CALLS,'original_Windows_registry_DLL_executed':False,'native_full_startup_integration_verified':False},indent=2)+'\n')

class Oracle(previous.Oracle):
 def __init__(self,image,uc,bindings,functions):
  global CALLS
  super().__init__(image,uc,bindings,functions);self.registry_imports={int(b['thunk'],16)for b in bindings if b['name']=='RegOpenKeyExA'};CALLS=[];self.registry_calls=CALLS
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_registry_absent(c);'for a in self.registry_imports]
 def hook(self,address):
  if address not in self.registry_imports:return super().hook(address)
  self.finish_division();self.finish_fp();u=self.uc;args=[u.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)]+[self.read(u.reg_read(ux.UC_X86_REG_RSP)+0x28)]
  if args[0]!=0xffffffff80000002 or args[2]&0xffffffff or args[3]&0xffffffff!=0xf003f or self.bytestring(args[1]).lower()!=KEY.lower()or not args[4]or len(self.registry_calls)==64:raise AssertionError('registry key/mode outside declared native absent-key profile')
  self.move_span(args[4],8,True);self.write(args[4],0);error=self.read(TEB+0x68,4);self.registry_calls.append(args+[2,error]);self.service_hits.add('RegOpenKeyExA(empty native legacy registry)');self.ret(2);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8+64*56;values=[len(self.registry_calls)]+[v for row in self.registry_calls for v in row]+[0]*((64-len(self.registry_calls))*7);return parent+struct.pack('<'+'Q'*len(values),*values)
