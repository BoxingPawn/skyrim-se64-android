"""Bounded static callbacks passed to an already reached original CRT iterator.
Discovery metadata, never execution/coverage evidence; no guest state edits.
"""
from capstone import x86_const as x
from lift import Function

def callbacks(image,root,iterator):
 ends={a:b for a,b,_ in image.unwind_ranges()}
 if root not in ends or ends[root]-root>65536:raise ValueError('bounded original function required')
 f=Function(image,root,ends[root],max_instructions=4096,max_span=65536,allow_calls=True,allow_tail=True,allow_indirect_calls=True,allow_untranslated=True)
 instructions=sorted(f.instructions.values(),key=lambda i:i.address);sites=[]
 for index,ins in enumerate(instructions):
  if ins.mnemonic!='call' or len(ins.operands)!=1 or ins.operands[0].type!=x.X86_OP_IMM or ins.operands[0].imm!=iterator:continue
  next_pc=ins.address
  for before in reversed(instructions[max(0,index-12):index]):
   if before.address+before.size!=next_pc or before.mnemonic.startswith(('j','call','ret')):break
   next_pc=before.address
   _,writes=before.regs_access()
   if not any(r in (x.X86_REG_R9,x.X86_REG_R9D,x.X86_REG_R9W,x.X86_REG_R9B)for r in writes):continue
   ops=before.operands
   if before.mnemonic!='lea' or len(ops)!=2 or ops[0].reg!=x.X86_REG_R9 or ops[1].type!=x.X86_OP_MEM or ops[1].mem.base!=x.X86_REG_RIP or ops[1].mem.index:break
   target=before.address+before.size+ops[1].mem.disp
   if not image.executable(target):raise ValueError('constructor callback is not executable')
   sites.append({'callsite':hex(ins.address),'argument_instruction':hex(before.address),'callback':hex(target)});break
 return {'original_image_sha256':image.sha256,'bounded_caller_root':hex(root),'bounded_caller_end':hex(ends[root]),'already_reached_iterator':hex(iterator),'scope':'statically proven callback closure, NOT observed execution or coverage','sites':sites}
