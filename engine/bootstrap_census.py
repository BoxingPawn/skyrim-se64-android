#!/usr/bin/env python3
"""Bounded static dependency census from the original CRT toward WinMain.

Candidate graph only. No missing import is implemented by this tool, and static
reachability does not mean an instruction executes during a particular boot.
"""
import argparse
from collections import Counter,deque
import json
from pathlib import Path
import struct
from capstone import x86
from pe64 import Image
from lift import Function,Unsupported


def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('exe',type=Path)
    p.add_argument('--root',required=True,type=lambda x:int(x,0));p.add_argument('--stop',action='append',type=lambda x:int(x,0),default=[])
    p.add_argument('--limit',type=int,default=512);p.add_argument('--output',type=Path,required=True)
    a=p.parse_args();im=Image(a.exe);bounds={lo:hi for lo,hi,_ in im.unwind_ranges()}
    imports={int(s['iat'],16):d['dll']+'!'+s['name']for d in im.imports()for s in d['symbols']}
    def indirect_slot(ins):
        if len(ins.operands)!=1:return None
        op=ins.operands[0]
        if op.type==x86.X86_OP_MEM and op.mem.base==x86.X86_REG_RIP and not op.mem.index:
            return ins.address+ins.size+op.mem.disp
        return None
    def import_target(target):
        if not im.executable(target):return None
        ins=im.decode(target)
        return imports.get(indirect_slot(ins))if ins.mnemonic=='jmp'else None
    pending=deque([a.root]);queued={a.root};seen=set();functions=[];stops=set(a.stop)
    unsupported=Counter();allimports=Counter();mnemonics=Counter();initializers=[]
    def enqueue(target):
        if im.executable(target)and target not in queued:
            pending.append(target);queued.add(target)
    while pending and len(functions)<a.limit:
        root=pending.popleft()
        if root in seen or root in stops:continue
        seen.add(root);end=bounds.get(root,root+4096)
        pcs=deque([(root,{})]);visited=set();calls=set();tails=set();imp=Counter();bad=Counter();unresolved=[]
        while pcs and len(visited)<2048:
            pc,constant_regs=pcs.popleft()
            if pc in visited:continue
            if pc<root or pc>=end:
                tails.add(pc);enqueue(pc);continue
            try:ins=im.decode(pc)
            except ValueError:bad['invalid code']+=1;continue
            visited.add(pc);mnemonics[ins.mnemonic]+=1
            name=ins.mnemonic
            probe=Function.__new__(Function);probe.tails=set()
            if name=='jmp'and ins.operands[0].type!=x86.X86_OP_IMM:
                bad['indirect tail dispatch']+=1
            else:
                try:probe.statement(ins)
                except Unsupported as exc:bad[str(exc)]+=1
            if name=='lea'and len(ins.operands)==2 and ins.operands[0].type==x86.X86_OP_REG and ins.operands[1].type==x86.X86_OP_MEM and ins.operands[1].mem.base==x86.X86_REG_RIP:
                constant_regs[ins.reg_name(ins.operands[0].reg)]=ins.address+ins.size+ins.operands[1].mem.disp
            elif ins.operands and ins.operands[0].type==x86.X86_OP_REG and name not in ('cmp','test','call'):
                constant_regs.pop(ins.reg_name(ins.operands[0].reg),None)
            if name in ('call','jmp'):
                op=ins.operands[0];symbol=None
                if op.type==x86.X86_OP_IMM:
                    symbol=import_target(op.imm)
                    (calls if name=='call'else tails).add(op.imm)
                    if name=='call' or not root<=op.imm<end:enqueue(op.imm)
                    else:pcs.append((op.imm,{}))
                else:
                    slot=indirect_slot(ins);symbol=imports.get(slot)
                    if symbol is None:unresolved.append({'address':hex(pc),'kind':name,'slot':None if slot is None else hex(slot)})
                if symbol:
                    imp[symbol]+=1
                    # Only specifically identified CRT iterator imports justify
                    # treating RCX/RDX as an initializer-pointer array.
                    if symbol.rsplit('!',1)[-1]in ('_initterm','_initterm_e'):
                        lo,hi=constant_regs.get('rcx'),constant_regs.get('rdx')
                        if lo is not None and hi is not None and lo<=hi<=lo+1048576 and (hi-lo)%8==0:
                            values=[struct.unpack('<Q',im.read(q,8))[0]for q in range(lo,hi,8)]
                            if all(v==0 or im.executable(v)for v in values):
                                initializers.append({'caller':hex(root),'call':hex(pc),'import':symbol,'lo':hex(lo),'hi':hex(hi),'targets':[hex(v)for v in values if v]})
                                for target in values:
                                    if target:enqueue(target)
                constant_regs.clear()
                if name=='call':pcs.append((pc+ins.size,{}))
            elif name.startswith('j'):
                if ins.operands and ins.operands[0].type==x86.X86_OP_IMM:pcs.append((ins.operands[0].imm,{}))
                else:unresolved.append({'address':hex(pc),'kind':name})
                pcs.append((pc+ins.size,{}))
            elif name not in ('ret','int3','ud2','hlt'):pcs.append((pc+ins.size,dict(constant_regs)))
        unsupported.update(bad);allimports.update(imp)
        functions.append({'address':hex(root),'unwind_end':hex(bounds[root])if root in bounds else None,
                          'decoded_addresses':len(visited),'instruction_budget_exhausted':bool(pcs),
                          'direct_calls':[hex(x)for x in sorted(calls)],'tail_or_fragment_edges':[hex(x)for x in sorted(tails)],
                          'imports':dict(imp),'unsupported':dict(bad),'unresolved_indirect':unresolved})
    result={'input_sha256':im.sha256,'root':hex(a.root),'stop_addresses':[hex(x)for x in sorted(stops)],
            'candidate_functions_scanned':len(functions),'pending_candidates':len(pending),
            'frontier_reached':[hex(x)for x in sorted(stops&queued)],'unsupported_static_counts':dict(unsupported.most_common()),
            'instruction_static_counts':dict(mnemonics.most_common()),'import_static_counts':dict(allimports.most_common()),
            'initializer_arrays':initializers,'functions':functions,
            'limitations':['bounded conservative static graph; not boot execution coverage',
                           'unwind entries may be fragments; unnamed leaf bounds are provisional',
                           'unknown indirect targets and initialization dependencies remain explicit']}
    a.output.write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({k:v for k,v in result.items()if k not in ('functions','instruction_static_counts','initializer_arrays')}))


if __name__=='__main__':main()
