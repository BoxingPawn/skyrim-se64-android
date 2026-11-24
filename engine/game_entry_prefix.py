#!/usr/bin/env python3
"""First actual original WinMain instructions, explicit stop at CoInitialize.

No success stubs for COM/window/graphics. Original instructions/helper paths
before the first COM import run unchanged; unknown dependencies fail closed.
"""
import json
import winmain_prefix as previous
from lift import Function
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files
prepare_image=previous.prepare_image
driver_extra=previous.driver_extra
STOP_DESCRIPTION='explicit SE_TARGET at first original CoInitialize call inside WinMain, before COM service execution'
FRONTIER_DESCRIPTION='initial original WinMain/helper instructions only; main-first pending child CPUs, no COM/window/render/game boot'
def extend(im,functions):
 global BOUNDARY
 roots=previous.extend(im,functions)
 imports=[e for d in im.pe.DIRECTORY_ENTRY_IMPORT for e in d.imports];indices=[i for i,e in enumerate(imports)if e.name==b'CoInitialize']
 if len(indices)!=1:raise ValueError('CoInitialize boundary requires exactly one original import')
 BOUNDARY=0x7001000000+16*indices[0]
 # Follow only initial helpers, not all hundred-plus calls in the complete
 # application initializer. Actual subsequent targets are admitted on evidence.
 seen={f.address for f in functions};todo=[0x140640bd0,0x140642380,0x140ce9560,0x140ce9540,0x140ce9580,0x140fb9960];added=[]
 while todo:
  a=todo.pop()
  if a in seen:continue
  if len(added)>=128:raise ValueError('bounded first game-entry helper closure')
  large=a==0x140642380
  f=Function(im,a,None,max_instructions=2048 if large else 512,max_span=16384 if large else 8192,allow_calls=True,allow_tail=True,allow_indirect_calls=True,allow_untranslated=True)
  functions.append(f);seen.add(a);added.append(a)
  if a not in(0x140640bd0,0x140642380):todo.extend(sorted(f.calls|f.tails))
 return roots
Oracle=previous.Oracle
def finalize_driver(directory):
 previous.finalize_driver(directory)
 p=directory/'original-post-startup.json';data=json.loads(p.read_text());data.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),WinMain_body_executed=True,COM_service_executed=False);p.write_text(json.dumps(data,indent=2)+'\n')
