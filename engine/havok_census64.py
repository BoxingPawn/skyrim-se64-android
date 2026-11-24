#!/usr/bin/env python3
"""Direct-CFG census and unique incoming call sites; emits metadata only.

Linear sweeps can mistake jump tables for x87 instructions. Follow direct
branches within each indexed unwind/next-unwind bound, continuing after calls.
Indirect jumps remain explicit boundaries. No runtime frequency/coverage claim.
"""
import argparse,bisect,json
from collections import Counter
from capstone.x86_const import X86_OP_IMM
from pe64 import Image
from body_bundle64 import MAIN_SHA


def collect(im,index):
    ends={a:b for a,b,_ in im.unwind_ranges()};starts=sorted(ends)
    cache={};x87={};mxcsr={};counts=Counter();call_sites=set()
    for raw in index:
        a=int(raw,0);k=bisect.bisect_right(starts,a)
        end=ends.get(a,starts[k] if k<len(starts) else a+4096)
        pending=[a];seen=set()
        while pending:
            pc=pending.pop()
            if pc in seen:continue
            if not a<=pc<end:
                counts['outside_root_bound_edges']+=1;continue
            if len(seen)>=10000:
                counts['instruction_budget_roots']+=1;break
            seen.add(pc)
            try:
                if pc not in cache:cache[pc]=im.decode(pc)
                ins=cache[pc]
            except (ValueError,StopIteration):
                counts['decode_failures']+=1;continue
            if ins.mnemonic.startswith('f'):
                x87[pc]=dict(entry=raw,pc=hex(pc),mnemonic=ins.mnemonic)
            if ins.mnemonic in ('ldmxcsr','stmxcsr'):
                mxcsr[pc]=dict(entry=raw,pc=hex(pc),mnemonic=ins.mnemonic)
            name=ins.mnemonic.removeprefix('bnd ')
            if name in ('ret','repz ret','int3','ud2','syscall'):continue
            if name=='jmp' or name.startswith('j') or name in ('loop','loope','loopne'):
                if ins.operands and ins.operands[0].type==X86_OP_IMM:
                    pending.append(ins.operands[0].imm)
                else:counts['indirect_branch_boundaries']+=1
                if name=='jmp':continue
            if name=='call' and ins.operands and ins.operands[0].type==X86_OP_IMM:
                call_sites.add((pc,ins.operands[0].imm))
            pending.append(pc+ins.size)
        counts['decoded_entry_states']+=len(seen)
    incoming=Counter(hex(target) for pc,target in sorted(call_sites))
    return dict(schema='se64-direct-cfg-census-v1',entries=len(index),
        unique_decoded_sites=len(cache),counts=dict(counts),
        x87=[x87[pc] for pc in sorted(x87)],mxcsr=[mxcsr[pc] for pc in sorted(mxcsr)],
        static_incoming_reference_count=dict(incoming),limitations=[
            'Direct CFG per indexed unwind/next-unwind bound; calls continue at fallthrough; indirect jumps remain boundaries',
            'Static call sites, not runtime frequency, complete indirect closure or gameplay coverage'])


def main():
    p=argparse.ArgumentParser();p.add_argument('--image',required=True)
    p.add_argument('--index',required=True);p.add_argument('--out',required=True);a=p.parse_args()
    im=Image(a.image)
    if im.sha256!=MAIN_SHA:raise ValueError('pinned image mismatch')
    with open(a.index) as f:report=collect(im,json.load(f))
    report['image_sha256']=im.sha256
    with open(a.out,'w') as f:json.dump(report,f,indent=2);f.write('\n')
    print(json.dumps({k:v for k,v in report.items() if k!='static_incoming_reference_count'}),flush=True)

if __name__=='__main__':main()
