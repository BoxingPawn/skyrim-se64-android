#!/usr/bin/env python3
"""Observed original base+absent Custom/Prefs INI configuration and byte comparisons.

BOUNDARY must be selected from an actual later observed frontier for a strict
native proof. The far default is used only by explicitly labelled discovery.
"""
import json,struct
from unicorn import x86_const as ux
from lift import constant
from crt_prefix import TEB
import ini_settings_prefix as previous
import string_character_prefix
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x7ffffffffffffff0
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('string_compare64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='selected actual original frontier after configuration; no window/menu/boot'
FRONTIER_DESCRIPTION='original cold main-first base+absent Custom/Prefs INI configuration, native bounded byte comparison'
COMPARE_CALLS=[]
CUSTOM_CALLS=[]
def extend(image,functions):
 previous.LIMIT=8192;string_character_prefix.TRACE_LIMIT=16384
 return previous.extend(image,functions)
def driver_extra(driver):
 for marker in ('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* CONFIG_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* CONFIG_EXTRA_INCLUDES */','''#include "string_compare64.h"
static uint64_t native_compare_count,native_compare_calls[8192][4];
static int fixture_string_compare(SeCpu*c){
 if(native_compare_count==8192)return c->error=SE_TARGET;uint64_t*row=native_compare_calls[native_compare_count];row[0]=se_winarg(c,0);row[1]=se_winarg(c,1);if(c->error)return c->error;
 int result=se_strcmp_import(c);if(result)return result;row[2]=c->r[0];row[3]=c->last_error;++native_compare_count;return 0;
}''')
 driver=driver.replace('/* CONFIG_EXTRA_INITIALIZE */','if(n>4){native_compare_count=0;memset(native_compare_calls,0,sizeof(native_compare_calls));}')
 driver=driver.replace('/* CONFIG_EXTRA_OUTPUT */','''if(fwrite(&native_compare_count,1,8,output)!=8||fwrite(native_compare_calls,1,sizeof(native_compare_calls),output)!=sizeof(native_compare_calls))return 5;
 {struct stat st;uint64_t fixture_files[3];if(lstat("./Documents/My Games/Skyrim Special Edition GOG/SkyrimCustom.ini",&st)>=0||errno!=ENOENT)return 7;fixture_files[0]=1;if(stat("./Documents/My Games/Skyrim Special Edition GOG/Skyrim.INI",&st)||!S_ISREG(st.st_mode)||st.st_size!=1859)return 7;fixture_files[1]=(uint64_t)st.st_size;if(lstat("./Documents/My Games/Skyrim Special Edition GOG/SkyrimPrefs.ini",&st)>=0||errno!=ENOENT)return 7;fixture_files[2]=1;if(fwrite(fixture_files,1,sizeof(fixture_files),output)!=sizeof(fixture_files))return 5;}''')
 return driver

def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-configuration-services.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'strcmp_calls':COMPARE_CALLS,'Custom_INI_calls':CUSTOM_CALLS,'auxiliary_ini_profile':'Custom and Prefs absent in fresh owned Documents tree, base original INI exists1859B; native lstat/stat checked','original_Windows_DLL_executed':False,'native_verified':False},indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,image,uc,bindings,functions):
  global COMPARE_CALLS,CUSTOM_CALLS
  super().__init__(image,uc,bindings,functions);self.config_compare_imports={int(b['thunk'],16)for b in bindings if b['name']=='strcmp'};COMPARE_CALLS=[];CUSTOM_CALLS=[];self.config_compare_calls=COMPARE_CALLS;self.custom_ini_calls=CUSTOM_CALLS
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return fixture_string_compare(c);'for a in self.config_compare_imports]
 def hook(self,address):
  if address in self.config_compare_imports:
   self.finish_division();self.finish_fp();u=self.uc;left=u.reg_read(ux.UC_X86_REG_RCX);right=u.reg_read(ux.UC_X86_REG_RDX);a=self.bytestring(left);b=self.bytestring(right)
   if len(self.config_compare_calls)>=8192:raise AssertionError('bounded original strcmp trace')
   self.move_span(left,len(a)+1);self.move_span(right,len(b)+1);at=0
   while at<min(len(a),len(b))and a[at]==b[at]:at+=1
   result=((a[at]if at<len(a)else 0)-(b[at]if at<len(b)else 0))&0xffffffff;self.config_compare_calls.append([left,right,result,self.read(TEB+0x68,4)]);self.service_hits.add('strcmp(unsigned-byte difference contract)');self.ret(result);return True
  integer=address in self.ini_imports
  if not integer and address not in self.ini_string_imports:return super().hook(address)
  u=self.uc;stack=u.reg_read(ux.UC_X86_REG_RSP);args=[u.reg_read(r)for r in (ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)]
  if not integer:args += [self.read(stack+0x28),self.read(stack+0x30)]
  filename=self.bytestring(args[3]if integer else args[5]).decode('ascii')
  if len(self.file_copies)!=1:raise AssertionError('INI query before one original copied INI')
  base=self.file_copies[0]['destination'];custom=base.rsplit('\\',1)[0]+'\\SkyrimCustom.ini'
  if filename.casefold()==base.casefold():return super().hook(address)
  prefs=base.rsplit('\\',1)[0]+'\\SkyrimPrefs.ini'
  if filename.casefold()not in (custom.casefold(),prefs.casefold()):raise AssertionError('undeclared original INI file: '+filename)
  self.finish_division();self.finish_fp()
  if len(self.custom_ini_calls)>=8192:raise AssertionError('bounded Custom INI trace')
  if integer:
   if len(self.ini_calls)>=previous.LIMIT:raise AssertionError('bounded configuration integer trace')
   result=args[2]&0xffffffff;self.ini_calls.append(args+[result,self.read(TEB+0x68,4)])
  else:
   capacity=args[4]&0xffffffff
   if not 0<capacity<=4096 or len(self.ini_string_calls)>=previous.LIMIT:raise AssertionError('Custom string capacity/trace outside native contract')
   data=(self.bytestring(args[2]).rstrip(b' ')if args[2]else b'')[:capacity-1];self.move_span(args[3],capacity,True);u.mem_write(args[3],data+b'\0');self.write(TEB+0x68,2,4);result=len(data);self.ini_string_calls.append(args+[result,2])
  self.custom_ini_calls.append({'integer':integer,'file':filename,'section':self.bytestring(args[0]).decode('ascii'),'key':self.bytestring(args[1]).decode('ascii'),'result':result,'last_error':self.read(TEB+0x68,4)});self.service_hits.add('actual fresh-profile SkyrimCustom.ini absent');self.ret(result);return True
 def tail(self):
  parent=super().tail();self.tail_size+=8+8192*32+24;values=[len(self.config_compare_calls)]+[v for row in self.config_compare_calls for v in row]+[0]*((8192-len(self.config_compare_calls))*4)+[1,1859,1];return parent+struct.pack('<'+'Q'*len(values),*values)
