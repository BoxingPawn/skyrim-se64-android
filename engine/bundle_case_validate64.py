#!/usr/bin/env python3
"""Independently authenticate proposed switch roots from private original bytes.

No original bytes are emitted in the report. This is static admission evidence,
not proof that the original program selects or executes a proposed case.
"""
from __future__ import annotations
import argparse, bisect, collections, hashlib, json, struct
from pathlib import Path
from capstone import x86
from pe64 import Image
from body_bundle64 import chain_limit_for, indirect_validator_for, lift_target


def family(ins, reg):
    # Capstone returns None for X86_REG_INVALID (e.g. absolute LEA).
    # It is not an alias of any real register or of RIP.
    n=ins.reg_name(reg) or ''
    aliases={'rax':('eax','ax','al','ah'),'rcx':('ecx','cx','cl','ch'),
             'rdx':('edx','dx','dl','dh'),'rbx':('ebx','bx','bl','bh'),
             'rsp':('esp','sp','spl'),'rbp':('ebp','bp','bpl'),
             'rsi':('esi','si','sil'),'rdi':('edi','di','dil')}
    for full,parts in aliases.items():
        if n in parts:return full
    if n.startswith('r') and n[-1:] in ('d','w','b') and n[1:-1].isdigit():return n[:-1]
    return n


def writes(ins, reg):
    return any(family(ins,r)==reg for r in ins.regs_access()[1])


def prove_switch(im, fragment, site, missing, *, allow_wide_guard=False):
    ranges={a:(b,u) for a,b,u in im.unwind_ranges()}; starts=sorted(ranges)
    parents={}
    for e in im.pe.DIRECTORY_ENTRY_EXCEPTION:
        ui=getattr(e,'unwindinfo',None)
        if ui is not None and ui.Flags&4:parents[im.base+e.struct.BeginAddress]=im.base+ui.get_chained_function_entry().struct.BeginAddress
    root=fragment;seen=set()
    while root in parents:
        if root in seen:raise ValueError('unwind parent cycle')
        seen.add(root);root=parents[root]
    group={root};again=True
    while again:
        old=len(group);group.update(a for a,p in parents.items() if p in group);again=len(group)!=old
    if root in ranges:
        end=max(ranges[a][0] for a in group)
        bound_kind='unwind-chain'
    else:
        # Windows x64 leaf functions need no RUNTIME_FUNCTION entry. Accept
        # only an executable entry outside every previous .pdata interval,
        # bounded by a real next interval, with a conservative 8 KiB ceiling.
        # The independent guard/base/CFG proofs below still apply unchanged.
        index=bisect.bisect_right(starts,root)
        assert im.executable(root) and index<len(starts),'no bounded leaf interval'
        assert not index or ranges[starts[index-1]][0]<=root,'interior entry needs its unwind owner'
        end=starts[index]
        assert 0<end-root<=8192,'leaf interval exceeds proof bound'
        bound_kind='leaf-to-next-unwind'
    decoded_jump=im.decode(site)
    assert decoded_jump.mnemonic=='jmp' and decoded_jump.operands[0].type==x86.X86_OP_REG and decoded_jump.operands[0].size==8
    prefix=list(im.decoder.disasm(im.read(fragment,site-fragment+decoded_jump.size),fragment))
    if not prefix or prefix[-1].address!=site:raise ValueError('jump not an instruction boundary')
    jump=prefix[-1]
    assert jump.mnemonic=='jmp' and jump.operands[0].type==x86.X86_OP_REG
    add,load=prefix[-2],prefix[-3]
    assert add.mnemonic=='add' and load.mnemonic in ('mov','movsxd')
    dst,mem=load.operands; assert dst.type==x86.X86_OP_REG and mem.type==x86.X86_OP_MEM and mem.size==4 and mem.mem.scale==4
    target=family(jump,jump.operands[0].reg);base=family(load,mem.mem.base);index=family(load,mem.mem.index)
    assert target!=base,'table load clobbers image-base register'
    assert load.addr_size==8 and load.reg_name(mem.mem.base)==base and load.reg_name(mem.mem.index)==index,'non-full64 table addressing'
    assert family(load,dst.reg)==target and dst.size in (4,8)
    assert add.operands[0].type==add.operands[1].type==x86.X86_OP_REG
    assert add.operands[0].size==add.operands[1].size==8,'image-base addition is not full64'
    assert family(add,add.operands[0].reg)==target and family(add,add.operands[1].reg)==base
    # Walk the straight-line selector-copy chain back to the original cmp/ja.
    alias=index;guard=None;selector_before={load.address:index}
    for pos in range(len(prefix)-4,-1,-1):
        ins=prefix[pos]
        if ins.mnemonic=='ja' and pos and prefix[pos-1].mnemonic=='cmp':
            cmp=prefix[pos-1];a,b=cmp.operands
            if a.type==x86.X86_OP_REG and b.type==x86.X86_OP_IMM and family(cmp,a.reg)==alias:
                assert a.size in ((4,8) if allow_wide_guard else (4,)) and 0<=b.imm<4096
                guard=(cmp,ins,b.imm);break
        if writes(ins,alias):
            if ins.mnemonic=='cdqe' and alias=='rax':
                selector_before[ins.address]=alias
                continue
            assert ins.mnemonic in ('mov','movsxd') and len(ins.operands)==2
            a,b=ins.operands;assert a.type==b.type==x86.X86_OP_REG and a.size==8 and b.size in (4,8)
            alias=family(ins,b.reg)
        selector_before[ins.address]=alias
        assert not ins.mnemonic.startswith('j') and ins.mnemonic not in ('ret','call'), 'nonlinear selector guard'
    assert guard is not None,'no independently recovered unsigned bound'
    cmp,branch,bound=guard
    guard_width=cmp.operands[0].size
    rva=mem.mem.disp;count=bound+1
    section=im.pe.get_section_by_rva(rva)
    assert section is not None and not section.Characteristics&0x80000000
    assert rva+count*4<=section.VirtualAddress+section.SizeOfRawData
    # MOV r32 zero-extends the dword; MOVSXD sign-extends it.
    fmt='<i' if load.mnemonic=='movsxd' else '<I'
    targets=[im.base+struct.unpack_from(fmt,im.data,rva+4*k)[0] for k in range(count)]
    assert all(root<=t<end and im.executable(t) for t in targets)
    assert set(missing)<=set(targets),'proposal outside bounded original table'
    # Decode the complete direct CFG, including this table's recovered edges.
    nodes={};succ={};todo=[root]
    while todo:
        pc=todo.pop()
        if pc in nodes or not root<=pc<end:continue
        ins=im.decode(pc);nodes[pc]=ins;out=[]
        if pc==site:out=targets
        elif ins.mnemonic=='jmp':
            if ins.operands[0].type==x86.X86_OP_IMM:out=[ins.operands[0].imm]
        elif ins.mnemonic.startswith('j') and ins.operands and ins.operands[0].type==x86.X86_OP_IMM:out=[pc+ins.size,ins.operands[0].imm]
        elif ins.mnemonic not in ('ret','retf','int3','ud2'):out=[pc+ins.size]
        succ[pc]=[v for v in out if root<=v<end];todo.extend(succ[pc])
    assert load.address in nodes and site in nodes
    predecessors=collections.defaultdict(set)
    for pc,out in succ.items():
        for dest in out:predecessors[dest].add(pc)
    # Every decoded entrance to the guarded suffix must pass cmp/ja.
    previous=branch.address;additional_guards=[]
    for ins in prefix:
        if branch.address < ins.address <= load.address:
            assert previous in predecessors[ins.address]
            for other in sorted(predecessors[ins.address]-{previous}):
                edge=nodes[other]
                assert edge.mnemonic=='jbe' and edge.operands[0].imm==ins.address,'unguarded suffix entrance'
                compares=[v for v in nodes.values() if v.address+v.size==other and v.mnemonic=='cmp']
                assert len(compares)==1;check=compares[0];lhs,rhs=check.operands
                assert lhs.type==x86.X86_OP_REG and lhs.size==guard_width and family(check,lhs.reg)==selector_before[ins.address]
                assert rhs.type==x86.X86_OP_IMM and 0<=rhs.imm<=bound
                additional_guards.append({'compare':hex(check.address),'branch':hex(other),'condition':'jbe','bound_inclusive':rhs.imm,'destination':hex(ins.address)})
            previous=ins.address
    # Forward fixed point: each path must carry the original image-base value.
    # None means an unknown/clobbered value; absence means not reached yet.
    incoming={root:{None}};queue=collections.deque([root]);definitions=set()
    while queue:
        pc=queue.popleft();ins=nodes[pc];values=incoming[pc]
        result=set(values)
        if writes(ins,base):
            result={None}
            if ins.mnemonic=='lea' and len(ins.operands)==2:
                a,b=ins.operands
                if a.type==x86.X86_OP_REG and a.size==8 and family(ins,a.reg)==base and b.type==x86.X86_OP_MEM and family(ins,b.mem.base)=='rip' and not b.mem.index:
                    result={pc+ins.size+b.mem.disp};definitions.add(pc)
        if ins.mnemonic=='call' and base in ('rax','rcx','rdx','r8','r9','r10','r11'):result={None}
        for dest in succ[pc]:
            old=incoming.get(dest,set());new=old|result
            if old!=new:incoming[dest]=new;queue.append(dest)
    assert incoming[load.address]=={im.base}, ('image-base proof',base,incoming[load.address])
    # A target may not straddle any independently decoded instruction or table.
    for t in targets:
        ins=im.decode(t)
        if t in missing:assert ins.mnemonic not in ('int3','ud2','nop'),'proposal targets trap/padding'
        assert not im.base+rva<=t<im.base+rva+count*4
        assert t in nodes,'case unreachable through original recovered CFG'
        assert not any(a<t<a+i.size for a,i in nodes.items()),'case in instruction interior'
    return {'fragment':hex(fragment),'site':hex(site),'chain_root':hex(root),'chain_end':hex(end),'bound_kind':bound_kind,'compare':hex(cmp.address),'unsigned_guard':hex(branch.address),'bound_inclusive':bound,'table_rva':hex(rva),'table_entries':count,'unique_table_targets':len(set(targets)),'table_section':section.Name.rstrip(b'\0').decode(),'image_base_register':base,'base_definitions':[hex(v) for v in sorted(definitions)],'all_decoded_cfg_paths_preserve_image_base':True,'additional_unsigned_guards':additional_guards,'targets':[hex(v) for v in targets],'missing_targets':[hex(v) for v in missing]}


def main():
    ap=argparse.ArgumentParser();ap.add_argument('--image',required=True);ap.add_argument('--proposals',required=True);ap.add_argument('--gaps',required=True);ap.add_argument('--output',required=True);ap.add_argument('--manifest-out',required=True);a=ap.parse_args()
    im=Image(a.image);p=json.loads(Path(a.proposals).read_text());g=json.loads(Path(a.gaps).read_text());assert im.sha256==p['main_image_sha256']
    ends={b:e for b,e,_ in im.unwind_ranges()};unwind=(ends,sorted(ends));limit=chain_limit_for(im,unwind);positive=indirect_validator_for(im,unwind)
    proofs=[];failures=[];proven=set()
    for row in g['rows']:
        try:
            proof=prove_switch(im,int(row['function'],16),int(row['site'],16),[int(v,16) for v in row['missing_targets']]);proofs.append(proof);proven.update(row['missing_targets'])
        except Exception as e:failures.append({'site':row['site'],'reason':type(e).__name__+': '+str(e),'targets':row['missing_targets']})
    accepted=[];rejected=[]
    for e in p['entries']:
        t=int(e['target'],16)
        try:
            assert e['target'] in proven,'original table proof failed'
            reason=positive(t);assert reason is None,reason
            fn=lift_target(im,t,None,unwind,limit);assert not fn.untranslated,'unsupported instructions'
            digest=hashlib.sha256(fn.emit(multi_entry=True).encode()).hexdigest();assert digest==e['source_sha256'],'proposal source digest differs'
            accepted.append(e)
        except Exception as exc:rejected.append({'target':e['target'],'reason':str(exc)})
    report={'pass':not failures and not rejected,'scope':'independent original compare/table/CFG/Capstone proofs plus production lift admission; no original case execution','image_sha256':im.sha256,'candidate_count':len(p['entries']),'accepted_count':len(accepted),'rejected':rejected,'switch_failures':failures,'switch_proofs':proofs}
    Path(a.output).write_text(json.dumps(report,indent=2)+'\n');Path(a.manifest_out).write_text(json.dumps({**p,'count':len(accepted),'entries':accepted},indent=2)+'\n')
    print(json.dumps({k:v for k,v in report.items() if k not in ('switch_proofs','rejected','switch_failures')}));print('failures',failures)
    return 0 if report['pass'] else 1
if __name__=='__main__':raise SystemExit(main())
