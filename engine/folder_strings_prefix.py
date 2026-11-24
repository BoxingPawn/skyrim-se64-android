#!/usr/bin/env python3
"""Original startup folder path concatenation with native bounded strcat_s."""
from unicorn import x86_const as ux
from lift import constant
import folders_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('string_concat.h',)
prepare_image=previous.prepare_image
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION=previous.FRONTIER_DESCRIPTION
finalize_driver=previous.finalize_driver
def extend(im,functions):
 global BOUNDARY
 roots=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return roots
def driver_extra(driver):
 token='/* EXTRA_INCLUDES */';assert driver.count(token)==1
 return previous.driver_extra(driver.replace(token,token+'\n#include "string_concat.h"'))
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  super().__init__(im,uc,bindings,functions);self.concat_imports={int(b['thunk'],16)for b in bindings if b['name']=='strcat_s'}
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return se_strcat_s_import(c);'for a in self.concat_imports]
 def hook(self,address):
  self.finish_division();self.finish_fp()
  if address not in self.concat_imports:return super().hook(address)
  dest,capacity,source=[self.uc.reg_read(reg)for reg in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8)]
  if not dest or not source or not 0<capacity<=4096:raise AssertionError('strcat_s profile requires bounded valid buffers')
  prefix=self.bytestring(dest);suffix=self.bytestring(source)
  if len(prefix)+len(suffix)>=capacity or dest<=source<dest+capacity or source<=dest<source+len(suffix)+1:raise AssertionError('strcat_s error/overlap requires separate invalid-handler fixture')
  if self.image_base<=dest<self.image_base+len(self.pristine):self.static_write(self.uc,0,dest,capacity,0,None)
  self.uc.mem_write(dest,prefix+suffix+b'\0');self.service_hits.add('strcat_s');self.ret(0);return True
