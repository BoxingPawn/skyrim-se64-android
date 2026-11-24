#!/usr/bin/env python3
"""Dynamic TLS startup fixture: current original thread only; native keys tested separately."""
import struct
from unicorn import x86_const as ux
from lift import constant
import event_cpp as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('dynamic_tls.h',)
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION=previous.FRONTIER_DESCRIPTION
prepare_image=previous.prepare_image
finalize_driver=previous.finalize_driver
SERVICES={'TlsAlloc':'SE_DTLS_ALLOC','TlsFree':'SE_DTLS_FREE','TlsGetValue':'SE_DTLS_GET','TlsSetValue':'SE_DTLS_SET'}
def extend(im,functions):
 global BOUNDARY
 result=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return result
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT','EXTRA_FINALIZE'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* DYNAMIC_TLS_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* DYNAMIC_TLS_EXTRA_INCLUDES */','#include "dynamic_tls.h"\nstatic SeDynamicTls dynamic_tls;static int dynamic_tls_ready;')
 driver=driver.replace('/* DYNAMIC_TLS_EXTRA_INITIALIZE */','if(dynamic_tls_ready&&se_dtls_destroy(&dynamic_tls))abort();if(se_dtls_setup(&dynamic_tls))abort();dynamic_tls_ready=1;')
 driver=driver.replace('/* DYNAMIC_TLS_EXTRA_OUTPUT */','{uint64_t state[128];se_dtls_snapshot(&dynamic_tls,state);if(fwrite(state,8,128,output)!=128)return 5;}')
 return driver.replace('/* DYNAMIC_TLS_EXTRA_FINALIZE */','if(dynamic_tls_ready&&se_dtls_destroy(&dynamic_tls))abort();dynamic_tls_ready=0;')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  super().__init__(im,uc,bindings,functions);self.dtls_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in SERVICES};self.dtls=[None]*64
 def setup(self):
  super().setup();self.dtls=[None]*64
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return se_dtls_import(c,&dynamic_tls,{SERVICES[name]});'for a,name in self.dtls_imports.items()]
 def hook(self,address):
  self.finish_division();self.finish_fp();name=self.dtls_imports.get(address)
  if name is None:return super().hook(address)
  u=self.uc;self.service_hits.add(name);result=0
  if name=='TlsAlloc':
   try:index=self.dtls.index(None)
   except ValueError:raise AssertionError('original exceeds bounded dynamic TLS slots')
   self.dtls[index]=0;result=index
  else:
   index=u.reg_read(ux.UC_X86_REG_RCX)&0xffffffff
   if index>=64 or self.dtls[index]is None:raise AssertionError('original uses unallocated dynamic TLS index')
   if name=='TlsFree':self.dtls[index]=None;result=1
   elif name=='TlsSetValue':self.dtls[index]=u.reg_read(ux.UC_X86_REG_RDX);result=1
   else:result=self.dtls[index];self.write(u.reg_read(ux.UC_X86_REG_GS_BASE)+0x68,0,4)
  self.ret(result);return True
 def tail(self):
  parent=super().tail();values=[]
  for value in self.dtls:values.extend((int(value is not None),value or 0))
  self.tail_size+=128*8;return parent+struct.pack('<128Q',*values)
