#!/usr/bin/env python3
"""Original startup floating CRT imports, independently modeled finite fmodf."""
import math,json,struct
from pathlib import Path
from unicorn import x86_const as ux
from lift import constant
import semaphore_cpp as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
# Original32m stop:4 C +9512 C++ complete, current1302-node chain
# terminates at NULL. Keep a finite bound for the larger registry prefix.
instruction_budget=96000000
support_files=previous.support_files+('math_crt.h',)
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION=previous.FRONTIER_DESCRIPTION
prepare_image=previous.prepare_image
def driver_extra(driver):
 return previous.driver_extra(driver.replace('/* EXTRA_INCLUDES */','#include "math_crt.h"\n/* EXTRA_INCLUDES */'))
MATH_CALLS=[]
def extend(im,functions):
 global BOUNDARY
 result=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return result
def finalize_driver(directory):
 previous.finalize_driver(directory);(directory/'original-math-services.json').write_text(json.dumps({'scope':'independent finite C math contracts, not original UCRT DLL execution','calls':MATH_CALLS},indent=2)+'\n')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  global MATH_CALLS
  MATH_CALLS=[];super().__init__(im,uc,bindings,functions);self.math_calls=MATH_CALLS;self.math_imports={int(b['thunk'],16)for b in bindings if b['name']=='fmodf'}
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return se_fmodf_import(c);'for a in self.math_imports]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.math_imports:return super().hook(address)
  u=self.uc;a=u.reg_read(ux.UC_X86_REG_XMM0)&0xffffffff;b=u.reg_read(ux.UC_X86_REG_XMM1)&0xffffffff
  if a&0x7fffffff>=0x7f800000 or b&0x7fffffff>=0x7f800000 or not b&0x7fffffff:raise AssertionError(f'original fmodf domain outside finite contract: {a:#x},{b:#x}')
  left,right=struct.unpack('<f',struct.pack('<I',a))[0],struct.unpack('<f',struct.pack('<I',b))[0];value=struct.unpack('<I',struct.pack('<f',math.fmod(left,right)))[0];MATH_CALLS.append({'function':'fmodf','a':hex(a),'b':hex(b),'result':hex(value)})
  xmm=u.reg_read(ux.UC_X86_REG_XMM0);u.reg_write(ux.UC_X86_REG_XMM0,(xmm&~0xffffffff)|value);rsp=u.reg_read(ux.UC_X86_REG_RSP);resume=self.read(rsp);u.reg_write(ux.UC_X86_REG_RSP,rsp+8);u.reg_write(ux.UC_X86_REG_RIP,resume);self.service_hits.add('fmodf');return True
