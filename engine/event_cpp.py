#!/usr/bin/env python3
"""Original startup event handles with independent single-thread state fixture."""
import json,struct
from pathlib import Path
from unicorn import x86_const as ux
from lift import constant
import timer_cpp as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files+('events.h',)
STOP_DESCRIPTION=previous.STOP_DESCRIPTION
FRONTIER_DESCRIPTION=previous.FRONTIER_DESCRIPTION
prepare_image=previous.prepare_image
finalize_driver=previous.finalize_driver
EVENT_BASE=0x7300000000
SERVICES={'CreateEventA':'SE_EVENT_CREATE','CloseHandle':'SE_EVENT_CLOSE','SetEvent':'SE_EVENT_SET','ResetEvent':'SE_EVENT_RESET','WaitForSingleObject':'SE_EVENT_WAIT'}
def extend(im,functions):
 global BOUNDARY
 result=previous.extend(im,functions);BOUNDARY=previous.BOUNDARY;return result
def driver_extra(driver):
 for marker in('EXTRA_INCLUDES','EXTRA_INITIALIZE','EXTRA_OUTPUT','EXTRA_FINALIZE'):
  token='/* '+marker+' */';assert driver.count(token)==1;driver=driver.replace(token,token+'\n/* EVENT_'+marker+' */')
 driver=previous.driver_extra(driver)
 driver=driver.replace('/* EVENT_EXTRA_INCLUDES */','#include "events.h"\nstatic SeEvents events;static int events_ready;')
 driver=driver.replace('/* EVENT_EXTRA_INITIALIZE */','if(events_ready&&se_events_destroy(&events))abort();if(se_events_setup(&events))abort();events_ready=1;')
 driver=driver.replace('/* EVENT_EXTRA_OUTPUT */','{uint64_t event_state[129];se_events_snapshot(&events,event_state);if(fwrite(event_state,8,129,output)!=129)return 5;}')
 return driver.replace('/* EVENT_EXTRA_FINALIZE */','if(events_ready&&se_events_destroy(&events))abort();events_ready=0;')
class Oracle(previous.Oracle):
 def __init__(self,im,uc,bindings,functions):
  super().__init__(im,uc,bindings,functions);self.event_imports={int(b['thunk'],16):b['name']for b in bindings if b['name']in SERVICES};self.events=[]
 def setup(self):
  super().setup();self.events=[]
 def dispatch_lines(self):return super().dispatch_lines()+[f'case {constant(a)}:return se_event_import(c,&events,{SERVICES[name]});'for a,name in self.event_imports.items()]
 def hook(self,address):
  self.finish_division();self.finish_fp();name=self.event_imports.get(address)
  if name is None:return super().hook(address)
  u=self.uc;a,b,initial,label=[u.reg_read(r)for r in(ux.UC_X86_REG_RCX,ux.UC_X86_REG_RDX,ux.UC_X86_REG_R8,ux.UC_X86_REG_R9)];self.service_hits.add(name)
  if name=='CreateEventA':
   if a or label or len(self.events)>=64:raise AssertionError('original CreateEventA exceeds unnamed startup event fixture')
   result=EVENT_BASE+16*len(self.events);self.events.append([1,int(bool(b&0xffffffff)),int(bool(initial&0xffffffff))])
  else:
   if a<EVENT_BASE or(a-EVENT_BASE)%16 or(a-EVENT_BASE)//16>=len(self.events):raise AssertionError('original event fixture unknown handle')
   event=self.events[(a-EVENT_BASE)//16]
   if not event[0]:raise AssertionError('original event fixture closed handle')
   result=1
   if name=='CloseHandle':event[0]=0
   elif name=='SetEvent':event[2]=1
   elif name=='ResetEvent':event[2]=0
   else:
    if not event[2]and b&0xffffffff:raise AssertionError('original event blocking wait needs independent concurrent fixture')
    result=0 if event[2]else 258
    if event[2]and not event[1]:event[2]=0
  self.ret(result);return True
 def tail(self):
  parent=super().tail();values=[len(self.events)]
  for i in range(64):values.extend([EVENT_BASE+16*i,sum(v<<j for j,v in enumerate(self.events[i]))]if i<len(self.events)else[0,0])
  self.tail_size+=129*8;return parent+struct.pack('<129Q',*values)
