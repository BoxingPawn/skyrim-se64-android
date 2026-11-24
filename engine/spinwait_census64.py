#!/usr/bin/env python3
"""Read-only private PAUSE/wait-loop census. Static candidates are not coverage.

The exact generated-loop recognizer is reused separately from a broader sweep
of import-wait backedges. No original instruction bytes are written to reports.
"""
from __future__ import annotations
import argparse
from collections import Counter
import json
from pathlib import Path
from capstone import x86
from pe64 import Image
from lift_spinwait_patterns64 import pause_loops64

MAIN_SHA = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
WAIT_NAMES = {'Sleep', 'SleepEx', 'SwitchToThread'}


def zero_arg_locally_proved64(seq, index):
    """True only after a nearest full RCX zeroing write; False is unproved.

    Partial-register and implicit writes must kill the previous value. Calls
    and control-flow boundaries prevent a local predecessor argument proof.
    This is deliberately not global constant propagation.
    """
    for ins in reversed(seq[:index]):
        if ins.mnemonic.startswith(('j','call','ret','loop')):
            break
        _,writes=ins.regs_access()
        if not any(ins.reg_name(reg) in ('rcx','ecx','cx','cl','ch') for reg in writes):
            continue
        ops=ins.operands
        return bool(len(ops)==2 and ops[0].type==x86.X86_OP_REG and
                    ins.reg_name(ops[0].reg) in ('rcx','ecx') and
                    (ins.mnemonic=='xor' and ops[1].type==x86.X86_OP_REG and ops[0].reg==ops[1].reg or
                     ins.mnemonic=='mov' and ops[1].type==x86.X86_OP_IMM and ops[1].imm==0))
    return None


def census64(image):
    imports = {int(s['iat'],16): s['name'] for dll in image.imports() for s in dll['symbols']
               if s['name'] in WAIT_NAMES}
    ranges = sorted(image.unwind_ranges())
    intervals = []
    for lo,hi in image.code:
        cuts = sorted({lo,hi} | {p for a,b,_ in ranges for p in (a,b) if lo<p<hi})
        intervals.extend(zip(cuts,cuts[1:]))
    decoder = image.decoder
    # First sweep includes import JMP veneers; decode restarts at each unwind
    # boundary and includes executable gaps. It is a candidate discovery pass.
    decoder.skipdata = True
    veneers, compact, pause_sites = {}, [], []
    stats = Counter()
    for lo,hi in intervals:
        rows = list(decoder.disasm_lite(image.read(lo,hi-lo),lo))
        stats['intervals'] += 1
        for pc,size,mnemonic,operands in rows:
            if mnemonic == '.byte':
                stats['undecodable_bytes'] += size
                continue
            stats['decoded_instruction_candidates'] += 1
            if mnemonic == 'pause':
                pause_sites.append(pc)
            if mnemonic == 'jmp' and operands.startswith('qword ptr [rip '):
                ins = image.decode(pc)
                if len(ins.operands)==1 and ins.operands[0].type==x86.X86_OP_MEM:
                    iat=pc+size+ins.operands[0].mem.disp
                    if iat in imports:veneers[pc]=imports[iat]
        if any(m=='pause' for _,_,m,_ in rows) or any(m.startswith('j') and op.startswith('0x') and int(op,16)<pc for pc,_,m,op in rows):
            compact.append((lo,hi,rows))
    loops, waits = [], []
    # Decode detail only near a bounded backwards branch; huge compiler
    # functions otherwise retain millions of Capstone detail objects at once.
    for lo,hi,rows in compact:
        for pc,size,m,op in rows:
            if not (m.startswith('j') or m in ('loop','loope','loopne')) or not op.startswith('0x'):
                continue
            target=int(op,16)
            if not lo<=target<pc or pc+size-target>256:continue
            subset={}
            pos=target
            while pos<=pc:
                ins=image.decode(pos)
                subset[pos]=ins;pos+=ins.size
            if pos!=pc+size:continue
            for item in pause_loops64(subset):
                if item['backedge']==pc:
                    item=dict(item,owner_begin=lo,owner_end=hi)
                    loops.append(item)
            seq=list(subset.values())
            for index,ins in enumerate(seq):
                if ins.mnemonic!='call' or len(ins.operands)!=1:continue
                arg=ins.operands[0];name=None
                if arg.type==x86.X86_OP_IMM:name=veneers.get(arg.imm)
                elif arg.type==x86.X86_OP_MEM and arg.mem.base==x86.X86_REG_RIP:
                    name=imports.get(ins.address+ins.size+arg.mem.disp)
                if name:
                    zero=zero_arg_locally_proved64(seq,index) if name!='SwitchToThread' else None
                    waits.append({'begin':target,'end':pc+size,'call':ins.address,'import':name,'zero_arg_locally_proved':zero,'owner_begin':lo,'owner_end':hi})
    def encode(row):
        return {key:([hex(v) for v in value] if key=='pauses' else hex(value) if key in ('begin','end','backedge','owner_begin','owner_end','call') else value) for key,value in row.items()}
    return {'image_sha256':image.sha256,'static_candidates_not_execution_coverage':True,
            'executable_bytes':sum(b-a for a,b in image.code),'swept_bytes':sum(b-a for a,b in intervals),
            'stats':dict(stats),'pause_instruction_candidates':len(pause_sites),'pause_sites':[hex(p) for p in pause_sites],
            'admitted_pause_loops':[encode(x) for x in loops],'wait_call_loops':[encode(x) for x in waits],
            'import_veneers':{hex(k):v for k,v in veneers.items()},
            'limitations':['Linear sweep can misidentify data as code, especially in executable gaps.',
                           'Body generator independently requires its recovered CFG instruction boundaries.',
                           'Only <=256-byte direct backedges within one unwind/gap interval are counted.',
                           'Polling loops without PAUSE or identified wait imports, indirect call wrappers, and cross-fragment loops are not exhaustive.',
                           'Static owner intervals may be unwind fragments, not complete functions.']}


def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--image',required=True,type=Path);p.add_argument('--output',required=True,type=Path);a=p.parse_args()
    if Path(__file__).resolve().parent in a.output.resolve().parents:raise ValueError('private output required')
    image=Image(a.image)
    if image.sha256!=MAIN_SHA:raise ValueError('original identity mismatch')
    result=census64(image);a.output.write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps({'pause_candidates':result['pause_instruction_candidates'],'pause_loops':len(result['admitted_pause_loops']),'wait_loops':len(result['wait_call_loops']),'full_sweep':result['swept_bytes']==result['executable_bytes']}))


if __name__=='__main__':main()
