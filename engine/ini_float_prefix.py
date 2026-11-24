#!/usr/bin/env python3
"""Actual original startup through first INI float conversion, explicit boundary."""
import json, struct
from decimal import Decimal
from fractions import Fraction
from unicorn import x86_const as ux
from lift import constant
from crt_prefix import TEB
from timer_cpp import rounded
import ini_missing_int_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=0x140a7cdfa
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('scan_float64.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION='explicit pre-instruction stop after actual copied INI missing-string default and first float scan; no window/menu/boot'
FRONTIER_DESCRIPTION='original cold startup with real INI defaults, float formatting and float scanning'
STRING_CALLS=[]
SCAN_CALLS=[]
def extend(image,functions):return previous.extend(image,functions)
def driver_extra(driver):
 for marker in ('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* INI_FLOAT_'+marker+' */')
 driver=previous.driver_extra(driver)
 old='return c->error=SE_TARGET; /* explicit test boundary after first completed provider call */'
 assert driver.count(old)==1;driver=driver.replace(old,'return 0; /* continue original after each completed INI integer query */')
 driver=driver.replace('/* INI_FLOAT_EXTRA_INCLUDES */','''#include "scan_float64.h"
static uint64_t native_ini_string_count,native_ini_string_calls[128][8];
static uint64_t native_scan_float_count,native_scan_float_calls[128][9];
static int fixture_ini_missing_string(SeCpu*c){
 if(native_ini_string_count==128)return c->error=SE_TARGET;uint64_t*row=native_ini_string_calls[native_ini_string_count];for(unsigned i=0;i<6;++i)row[i]=se_winarg(c,i);if(c->error)return c->error;
 int result=se_ini_missing_string_a_import(c,&folder_state);if(result)return result;row[6]=c->r[0];row[7]=c->last_error;++native_ini_string_count;return 0;
}
static int fixture_scan_float(SeCpu*c){
 if(native_scan_float_count==128)return c->error=SE_TARGET;uint64_t*row=native_scan_float_calls[native_scan_float_count];for(unsigned i=0;i<6;++i)row[i]=se_winarg(c,i);if(c->error)return c->error;
 uint64_t destination=se_load(c,row[5],8);int result=se_scan_float_import(c);if(result)return result;row[6]=destination;row[7]=se_load(c,destination,4);row[8]=c->r[0];if(c->error)return c->error;++native_scan_float_count;return c->error=SE_TARGET; /* explicit test boundary after first completed scan */
}''')
 driver=driver.replace('/* INI_FLOAT_EXTRA_INITIALIZE */','if(n>4){native_ini_string_count=0;native_scan_float_count=0;memset(native_ini_string_calls,0,sizeof(native_ini_string_calls));memset(native_scan_float_calls,0,sizeof(native_scan_float_calls));}')
 driver=driver.replace('/* INI_FLOAT_EXTRA_OUTPUT */','if(fwrite(&native_ini_string_count,1,8,output)!=8||fwrite(native_ini_string_calls,1,sizeof(native_ini_string_calls),output)!=sizeof(native_ini_string_calls)||fwrite(&native_scan_float_count,1,8,output)!=8||fwrite(native_scan_float_calls,1,sizeof(native_scan_float_calls),output)!=sizeof(native_scan_float_calls))return 5;')
 return driver

def finalize_driver(directory):
 previous.finalize_driver(directory)
 (directory/'original-ini-float-services.json').write_text(json.dumps({'scope':FRONTIER_DESCRIPTION,'integer_calls':previous.CALLS,'string_calls':STRING_CALLS,'scan_calls':SCAN_CALLS,'Windows_UCRT_DLL_executed':False,'native_verified':False},indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,image,uc,bindings,functions):
  global STRING_CALLS,SCAN_CALLS
  super().__init__(image,uc,bindings,functions);STRING_CALLS=[];SCAN_CALLS=[]
  self.ini_string_calls=STRING_CALLS;self.scan_float_calls=SCAN_CALLS
  self.ini_string_imports={int(b['thunk'],16)for b in bindings if b['name']=='GetPrivateProfileStringA'}
  self.scan_float_imports={int(b['thunk'],16)for b in bindings if b['name']=='__stdio_common_vsscanf'}
 def dispatch_lines(self):
  return super().dispatch_lines()+[f'case {constant(a)}:return fixture_ini_missing_string(c);'for a in self.ini_string_imports]+[f'case {constant(a)}:return fixture_scan_float(c);'for a in self.scan_float_imports]
 def hook(self,address):
  if address not in self.ini_string_imports|self.scan_float_imports:return super().hook(address)
  self.finish_division();self.finish_fp();u=self.uc;stack=u.reg_read(ux.UC_X86_REG_RSP);args=[u.reg_read(r)for r in (ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)]+[self.read(stack+0x28),self.read(stack+0x30)]
  if address in self.ini_string_imports:
   section,key=self.bytestring(args[0]).decode('ascii'),self.bytestring(args[1]).decode('ascii');filename=self.bytestring(args[5]).decode('ascii');capacity=args[4]&0xffffffff
   if len(self.file_copies)!=1 or filename.casefold()!=self.file_copies[0]['destination'].casefold()or not 0<capacity<=4096 or len(self.ini_string_calls)==128:raise AssertionError('INI string outside actual copied file profile')
   if any(s.casefold()==section.casefold()and self.ini_parser.has_option(s,key)for s in self.ini_parser.sections()):raise AssertionError('present INI string requires value support')
   text=(self.bytestring(args[2]).rstrip(b' ')if args[2]else b'')[:capacity-1]
   self.move_span(args[3],capacity,True);u.mem_write(args[3],text+b'\0');self.ini_string_calls.append(args+[len(text),self.read(TEB+0x68,4)]);self.service_hits.add('GetPrivateProfileStringA(actual copied INI, missing key)');self.ret(len(text));return True
  options,source,count,fmt,locale,arguments=args;text=self.bytestring(source).decode('ascii')
  if options!=2 or count!=0xffffffffffffffff or locale or self.bytestring(fmt)!=b'%f' or text!='0.300000' or u.reg_read(ux.UC_X86_REG_MXCSR)&0x6000:raise AssertionError('float scan outside exact observed profile')
  destination=self.read(arguments);bits=rounded(Fraction(Decimal(text)),32,0x1f80,0)[0];self.move_span(destination,4,True);u.mem_write(destination,struct.pack('<I',bits));self.scan_float_calls.append(args+[destination,bits,1]);self.service_hits.add('__stdio_common_vsscanf(observed finite decimal float)');self.ret(1);return True
 def tail(self):
  parent=super().tail();self.tail_size+=16+128*8*8+128*9*8
  values=[len(self.ini_string_calls)]+[v for row in self.ini_string_calls for v in row]+[0]*((128-len(self.ini_string_calls))*8)+[len(self.scan_float_calls)]+[v for row in self.scan_float_calls for v in row]+[0]*((128-len(self.scan_float_calls))*9)
  return parent+struct.pack('<'+'Q'*len(values),*values)
