#!/usr/bin/env python3
"""Original semaphore initialization and logical table, independent serial fixture."""
import struct
from unicorn import x86_const as ux
from lift import constant
import dynamic_tls_cpp as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('semaphore.h',)
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION=previous.FRONTIER_DESCRIPTION
prepare_image=previous.prepare_image
finalize_driver=previous.finalize_driver
SEM_BASE=0x7400000000
SERVICES={'CreateSemaphoreA':'SE_SEM_CREATE','ReleaseSemaphore':'SE_SEM_RELEASE','WaitForSingleObject':'SE_SEM_WAIT','CloseHandle':'SE_SEM_CLOSE'}
def extend(im,functions):
 global BOUNDARY
 result=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return result
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT','EXTRA_FINALIZE'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* SEMAPHORE_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* SEMAPHORE_EXTRA_INCLUDES */','#include "semaphore.h"\nstatic SeSemaphores semaphores;static int semaphores_ready;')
 driver=driver.replace('/* SEMAPHORE_EXTRA_INITIALIZE */','if(semaphores_ready&&se_sem_destroy(&semaphores))abort();if(se_sem_setup(&semaphores))abort();semaphores_ready=1;')
 driver=driver.replace('/* SEMAPHORE_EXTRA_OUTPUT */','{uint64_t state[193];se_sem_snapshot(&semaphores,state);if(fwrite(state,8,193,output)!=193)return 5;}')
 return driver.replace('/* SEMAPHORE_EXTRA_FINALIZE */','if(semaphores_ready&&se_sem_destroy(&semaphores))abort();semaphores_ready=0;')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  super().__init__(im,uc,bindings,functions);self.sem_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in SERVICES};self.semaphores=[]
 def setup(self):
  super().setup();self.semaphores=[]
 def dispatch_lines(self):
  shared={a:name for a,name in self.sem_imports.items()if name in('WaitForSingleObject','CloseHandle')};lines=[line for line in super().dispatch_lines()if not any(line.startswith(f'case {constant(a)}:')for a in shared)]
  for a,name in self.sem_imports.items():
   lines.append(f'case {constant(a)}:return se_waitable_import(c,&events,&semaphores,{int(name=="WaitForSingleObject")});'if a in shared else f'case {constant(a)}:return se_sem_import(c,&semaphores,{SERVICES[name]});')
  return lines
 def hook(self,address):
  self.finish_division();self.finish_fp();name=self.sem_imports.get(address)
  if name is None:return super().hook(address)
  u=self.uc;a,b,maximum,label=[u.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)]
  if name in('CloseHandle','WaitForSingleObject')and not SEM_BASE<=a<SEM_BASE+64*16:return super().hook(address)
  self.service_hits.add(name);result=1
  if name=='CreateSemaphoreA':
   initial=b&0xffffffff;maximum&=0xffffffff
   if a or label or initial>0x7fffffff or not 0<maximum<=0x7fffffff or initial>maximum or len(self.semaphores)>=64:raise AssertionError('original semaphore creation exceeds unnamed successful fixture')
   result=SEM_BASE+len(self.semaphores)*16;self.semaphores.append([1,initial,maximum])
  else:
   if a<SEM_BASE or(a-SEM_BASE)%16 or(a-SEM_BASE)//16>=len(self.semaphores):raise AssertionError('unknown original semaphore handle')
   sem=self.semaphores[(a-SEM_BASE)//16]
   if not sem[0]:raise AssertionError('original closed semaphore handle')
   if name=='CloseHandle':sem[0]=0
   elif name=='WaitForSingleObject':
    if not sem[1]and b&0xffffffff:raise AssertionError('original blocking semaphore wait requires concurrent fixture')
    result=0 if sem[1]else 258
    if sem[1]:sem[1]-=1
   else:
    release=b&0xffffffff
    if not 0<release<=0x7fffffff or release>sem[2]-sem[1]:raise AssertionError('original semaphore release failure requires error fixture')
    if maximum:self.move_span(maximum,4,True);self.write(maximum,sem[1],4)
    sem[1]+=release
  self.ret(result);return True
 def tail(self):
  parent=super().tail();values=[len(self.semaphores)]
  for i in range(64):values.extend((SEM_BASE+16*i,self.semaphores[i][0],self.semaphores[i][1]|(self.semaphores[i][2]<<32))if i<len(self.semaphores)else(0,0,0))
  self.tail_size+=193*8;return parent+struct.pack('<193Q',*values)
