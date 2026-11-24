#!/usr/bin/env python3
"""Bounded next original game/platform singleton setup after account setup.

No new service result stubs. The original oracle stops on every unimplemented
import or reached ISA/indirect target; RegisterClassA is the intended boundary.
"""
import json
from capstone import x86
from lift import Function
import user_prefix as previous
BASE,SIZE=previous.BASE,previous.SIZE
BOUNDARY=None
instruction_budget=previous.instruction_budget
support_files=previous.support_files
prepare_image=previous.prepare_image
driver_extra=previous.driver_extra
STOP_DESCRIPTION='explicit SE_TARGET before original RegisterClassA; no class/window creation'
FRONTIER_DESCRIPTION='bounded original game/platform singleton setup; no class/window creation/render/boot'
def extend(im,functions):
 global BOUNDARY
 roots=previous.extend(im,functions);owners=[f for f in functions if previous.BOUNDARY in f.prefix_stops]
 if len(owners)!=1:raise ValueError('single original post-account boundary owner required')
 owner=owners[0];owner.prefix_stops.remove(previous.BOUNDARY)
 imports=[e for d in im.pe.DIRECTORY_ENTRY_IMPORT for e in d.imports];indices=[i for i,e in enumerate(imports)if e.name==b'RegisterClassA']
 if len(indices)!=1:raise ValueError('single original RegisterClassA boundary required')
 BOUNDARY=0x7001000000+16*indices[0]
 # Admit the first explicit straight-line singleton blocks only. Further
 # actually observed targets are supplied through the existing bounded census.
 todo=[]
 for pc,ins in owner.instructions.items():
  if previous.BOUNDARY<=pc<0x140642530 and ins.mnemonic=='call'and ins.operands[0].type==x86.X86_OP_IMM:todo.append(ins.operands[0].imm)
 if not todo:raise ValueError('no original initial singleton calls decoded')
 seen={f.address for f in functions};added=[]
 while todo:
  a=todo.pop()
  if a in seen:continue
  if len(added)>=512:raise ValueError('bounded first game-setup direct closure')
  f=Function(im,a,None,max_instructions=1024,max_span=16384,allow_calls=True,allow_tail=True,allow_indirect_calls=True,allow_untranslated=True);functions.append(f);seen.add(a);added.append(a);todo.extend(sorted(f.calls|f.tails))
 return roots
def finalize_driver(directory):
 previous.finalize_driver(directory);p=directory/'original-post-startup.json';d=json.loads(p.read_text());d.update(scope=FRONTIER_DESCRIPTION,boundary=hex(BOUNDARY),class_registration_executed=False);p.write_text(json.dumps(d,indent=2)+'\n')
class Oracle(previous.Oracle):pass
