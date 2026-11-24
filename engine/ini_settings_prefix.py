#!/usr/bin/env python3
"""Actual original cold startup through the observed INI settings batch."""
import json,re,struct
from decimal import Decimal
from fractions import Fraction
from unicorn import x86_const as ux
from lift import constant
from crt_prefix import TEB
from timer_cpp import rounded
import string_character_prefix as baseline
import ini_float_prefix
BASE,SIZE=baseline.BASE,baseline.SIZE
BOUNDARY=0x7001001ad0
LIMIT=4096
instruction_budget=baseline.instruction_budget
support_files=baseline.support_files+('ini_missing_int64.h','ini_string_value64.h','ini_integer_value64.h','scan_float64.h')
prepare_image=baseline.prepare_image
STOP_DESCRIPTION='explicit stop before first original strcmp after the observed real INI settings batch; no window/menu/boot'
FRONTIER_DESCRIPTION='actual original cold startup with native copied-INI strings, canonical decimal integers and bounded float format/scan'
INTEGER_CALLS=[]
STRING_CALLS=[]
SCAN_CALLS=[]
def extend(image,functions):return baseline.extend(image,functions)
def driver_extra(driver):
 for marker in ('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* INI_SETTINGS_'+marker+' */')
 driver=baseline.driver_extra(driver)
 driver=driver.replace('/* INI_SETTINGS_EXTRA_INCLUDES */','''#include "ini_integer_value64.h"
#include "scan_float64.h"
static uint64_t native_ini_count,native_ini_calls[4096][6];
static uint64_t native_ini_string_count,native_ini_string_calls[4096][8];
static uint64_t native_scan_float_count,native_scan_float_calls[4096][9];
static int fixture_ini_integer(SeCpu*c){
 if(native_ini_count==4096)return c->error=SE_TARGET;uint64_t*row=native_ini_calls[native_ini_count];for(unsigned i=0;i<4;++i)row[i]=se_winarg(c,i);if(c->error)return c->error;
 int result=se_ini_int_a_import(c,&folder_state);if(result)return result;row[4]=c->r[0];row[5]=c->last_error;++native_ini_count;return 0;
}
static int fixture_ini_string(SeCpu*c){
 if(native_ini_string_count==4096)return c->error=SE_TARGET;uint64_t*row=native_ini_string_calls[native_ini_string_count];for(unsigned i=0;i<6;++i)row[i]=se_winarg(c,i);if(c->error)return c->error;
 int result=se_ini_string_a_import(c,&folder_state);if(result)return result;row[6]=c->r[0];row[7]=c->last_error;++native_ini_string_count;return 0;
}
static int fixture_scan_float(SeCpu*c){
 if(native_scan_float_count==4096)return c->error=SE_TARGET;uint64_t*row=native_scan_float_calls[native_scan_float_count];for(unsigned i=0;i<6;++i)row[i]=se_winarg(c,i);if(c->error)return c->error;uint64_t destination=se_load(c,row[5],8);
 int result=se_scan_float_import(c);if(result)return result;row[6]=destination;row[7]=se_load(c,destination,4);row[8]=c->r[0];if(c->error)return c->error;++native_scan_float_count;return 0;
}'''.replace('4096',str(LIMIT)))
 driver=driver.replace('/* INI_SETTINGS_EXTRA_INITIALIZE */','if(n>4){native_ini_count=native_ini_string_count=native_scan_float_count=0;memset(native_ini_calls,0,sizeof(native_ini_calls));memset(native_ini_string_calls,0,sizeof(native_ini_string_calls));memset(native_scan_float_calls,0,sizeof(native_scan_float_calls));}')
 driver=driver.replace('/* INI_SETTINGS_EXTRA_OUTPUT */','if(fwrite(&native_ini_count,1,8,output)!=8||fwrite(native_ini_calls,1,sizeof(native_ini_calls),output)!=sizeof(native_ini_calls)||fwrite(&native_ini_string_count,1,8,output)!=8||fwrite(native_ini_string_calls,1,sizeof(native_ini_string_calls),output)!=sizeof(native_ini_string_calls)||fwrite(&native_scan_float_count,1,8,output)!=8||fwrite(native_scan_float_calls,1,sizeof(native_scan_float_calls),output)!=sizeof(native_scan_float_calls))return 5;')
 return driver

def finalize_driver(directory):
 baseline.finalize_driver(directory)
 (directory/'original-ini-settings-services.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'integer_calls':INTEGER_CALLS,'string_calls':STRING_CALLS,'scan_calls':SCAN_CALLS,'Windows_UCRT_profile_DLL_executed':False,'native_verified':False},indent=2)+'\n')
class Oracle(ini_float_prefix.Oracle):
 def __init__(self,image,uc,bindings,functions):
  global INTEGER_CALLS,STRING_CALLS,SCAN_CALLS
  super().__init__(image,uc,bindings,functions);INTEGER_CALLS=[];STRING_CALLS=[];SCAN_CALLS=[];self.ini_calls=INTEGER_CALLS;self.ini_string_calls=STRING_CALLS;self.scan_float_calls=SCAN_CALLS;self.settings_imports=self.ini_imports|self.ini_string_imports|self.scan_float_imports
 def dispatch_lines(self):
  return baseline.Oracle.dispatch_lines(self)+[f'case {constant(a)}:return fixture_ini_integer(c);'for a in self.ini_imports]+[f'case {constant(a)}:return fixture_ini_string(c);'for a in self.ini_string_imports]+[f'case {constant(a)}:return fixture_scan_float(c);'for a in self.scan_float_imports]
 def hook(self,address):
  if address not in self.settings_imports:return baseline.Oracle.hook(self,address)
  self.finish_division();self.finish_fp();u=self.uc;stack=u.reg_read(ux.UC_X86_REG_RSP);args=[u.reg_read(r)for r in (ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)]
  if address in self.ini_string_imports|self.scan_float_imports:args += [self.read(stack+0x28),self.read(stack+0x30)]
  if address in self.ini_imports|self.ini_string_imports:
   section,key=self.bytestring(args[0]).decode('ascii'),self.bytestring(args[1]).decode('ascii');filename=self.bytestring(args[3]if address in self.ini_imports else args[5]).decode('ascii')
   if len(self.file_copies)!=1 or filename.casefold()!=self.file_copies[0]['destination'].casefold():raise AssertionError('INI query outside actual copied1859B source')
   found=[s for s in self.ini_parser.sections()if s.casefold()==section.casefold()and self.ini_parser.has_option(s,key)]
   if address in self.ini_imports:
    if len(self.ini_calls)==LIMIT:raise AssertionError('bounded INI integer calls')
    result=args[2]&0xffffffff
    if found:
     text=self.ini_parser.get(found[0],key)
     if not re.fullmatch('[0-9]+',text)or int(text)>0xffffffff:raise AssertionError('INI present integer needs new numeric contract')
     result=int(text)
    self.ini_calls.append(args+[result,self.read(TEB+0x68,4)]);self.service_hits.add('GetPrivateProfileIntA(actual copied INI)');self.ret(result);return True
   capacity=args[4]&0xffffffff
   if not 0<capacity<=4096 or len(self.ini_string_calls)==LIMIT:raise AssertionError('INI string capacity/trace outside native bounds')
   if found:
    text=self.ini_parser.get(found[0],key)
    if len(text)>=2 and text[0]in ("'",'"')and text[-1]==text[0]:text=text[1:-1]
    data=text.encode('ascii')
   else:data=self.bytestring(args[2]).rstrip(b' ')if args[2]else b''
   data=data[:capacity-1];self.move_span(args[3],capacity,True);u.mem_write(args[3],data+b'\0');self.ini_string_calls.append(args+[len(data),self.read(TEB+0x68,4)]);self.service_hits.add('GetPrivateProfileStringA(actual copied INI)');self.ret(len(data));return True
  options,source,count,fmt,locale,arguments=args;text=self.bytestring(source).decode('ascii')
  if options!=2 or count!=0xffffffffffffffff or locale or self.bytestring(fmt)!=b'%f' or u.reg_read(ux.UC_X86_REG_MXCSR)&0x6000 or not re.fullmatch(r'\s*[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\s*',text)or len(self.scan_float_calls)==LIMIT:raise AssertionError('float scan needs new native mode')
  value=Fraction(Decimal(text.strip()));bits=rounded(value,32,0x1f80,int(not value and text.strip().startswith('-')))[0];exponent=(bits>>23)&255
  if exponent==255 or not exponent and bits&0x7fffff:raise AssertionError('scan beyond finite normal/zero contract')
  destination=self.read(arguments);self.move_span(destination,4,True);u.mem_write(destination,struct.pack('<I',bits));self.scan_float_calls.append(args+[destination,bits,1]);self.service_hits.add('__stdio_common_vsscanf(finite decimal float)');self.ret(1);return True
 def tail(self):
  parent=baseline.Oracle.tail(self);values=[]
  for calls,width in [(self.ini_calls,6),(self.ini_string_calls,8),(self.scan_float_calls,9)]:values += [len(calls)]+[v for row in calls for v in row]+[0]*((LIMIT-len(calls))*width)
  self.tail_size+=24+LIMIT*(6+8+9)*8;return parent+struct.pack('<'+'Q'*len(values),*values)
