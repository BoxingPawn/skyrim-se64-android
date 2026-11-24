"""Fragment-aware MSVC jump-table scanner for --merge-fragments NT builds.

jumptable_scan64.py proves relative jump tables inside ONE .pdata extent and keys
them by that extent's begin.  With chained unwind fragments (UNW_FLAG_CHAININFO,
hot/cold splits) the dispatchers often live INSIDE a fragment and their case
targets span the parent extent and several fragments, so the one-extent rule
rejects (or dead-keys) them: every dispatch leaves NT through nt_tail_dispatch64
and runs Tier-0 to the parent's return - under the turn in the parallel profile.

This companion reuses the proven shape test (guard cmp/ja, movsxd [base+idx*4+rva],
add base, jmp reg, image-base LEA proof, read-only tables, exact-entry decode) but
bounds targets by the UNION of the parent extent and all chained fragment ranges
(fragment_map: chains walked to the root).  Output is keyed by the ROOT function
(the shape native_tier64.py --merge-fragments builds): {hex(root): {hex(jmp): [targets]}}.
Case targets never become separate NT entries (9098f19d stands); fragments stay
inside the parent body.

Usage: nt_frag_jumptables64.py <image> <out.json> [--root 0x...]
"""
from __future__ import annotations
import hashlib, json, struct, sys

import pefile
import capstone
from capstone import x86
from cfg_reach64 import reachable_starts, instruction_start_reason
from native_tier64 import fragment_map
from pe64 import Image


def reg_key(ins, reg):
    name = ins.reg_name(reg)
    if name.startswith('e') and name[1:] in ('ax','bx','cx','dx','si','di','sp','bp'):
        name = 'r' + name[1:]
    elif name in ('eax','ebx','ecx','edx','esi','edi','esp','ebp'):
        name = 'r' + name[1:]
    elif name.endswith('d') and name[0] == 'r' and name[1:-1].isdigit():
        name = name[:-1]
    elif len(name) == 2 and name[0] in 'abcd' and name[1] in 'lh':
        name = {'a':'rax','b':'rbx','c':'rcx','d':'rdx'}[name[0]]
    elif name in ('sil','dil','spl','bpl'):
        name = {'sil':'rsi','dil':'rdi','spl':'rsp','bpl':'rbp'}[name]
    return name


def writes_reg(ins, key):
    try:
        _,written=ins.regs_access()
        if any(reg_key(ins,r)==key for r in written): return True
    except Exception:
        pass
    return bool(ins.operands and ins.operands[0].type==x86.X86_OP_REG and reg_key(ins,ins.operands[0].reg)==key)


def image_base_reaches(insns,load,key,base):
    """Every direct-CFG path backwards from the table load defines base via a
    64-bit RIP-relative LEA resolving exactly to the PE image base (as in
    jumptable_scan64.py; unchanged, applied inside the dispatch's own range)."""
    by={i.address:i for i in insns}; addrs=sorted(by); nextpc={a:addrs[n+1] if n+1<len(addrs) else None for n,a in enumerate(addrs)}
    pred={a:[] for a in by}
    for pc,ins in by.items():
        fall=nextpc[pc]; m=ins.mnemonic; succ=[]
        if m in ('ret','retf','ud2','int3'): pass
        elif m=='jmp':
            if ins.operands and ins.operands[0].type==x86.X86_OP_IMM and ins.operands[0].imm in by:succ=[ins.operands[0].imm]
        elif m.startswith('j') and ins.operands and ins.operands[0].type==x86.X86_OP_IMM:
            if ins.operands[0].imm in by:succ.append(ins.operands[0].imm)
            if fall is not None:succ.append(fall)
        elif fall is not None:succ=[fall]
        for q in succ:pred[q].append(pc)
    volatile=key in ('rax','rcx','rdx','r8','r9','r10','r11')
    memo={}; visiting=set(); valid_defs=[False]
    def prove(pc):
        if pc in memo:return memo[pc]
        if pc in visiting:return True
        visiting.add(pc); ins=by[pc]
        if writes_reg(ins,key):
            ok=False
            if (ins.mnemonic=='lea' and ins.operands and ins.operands[0].type==x86.X86_OP_REG
                    and ins.operands[0].size==8 and len(ins.operands)==2 and ins.operands[1].type==x86.X86_OP_MEM):
                m=ins.operands[1].mem
                ok=bool(m.base and reg_key(ins,m.base)=='rip' and not m.index and ins.address+ins.size+m.disp==base)
                if ok:valid_defs[0]=True
            visiting.remove(pc);memo[pc]=ok;return ok
        if ins.mnemonic=='call' and volatile:
            visiting.remove(pc);memo[pc]=False;return False
        parents=pred.get(pc,())
        ok=bool(parents) and all(prove(p) for p in parents)
        visiting.remove(pc);memo[pc]=ok;return ok
    return bool(pred.get(load)) and all(prove(p) for p in pred[load]) and valid_defs[0]


def main():
    img, out = sys.argv[1], sys.argv[2]
    only_root = None
    if len(sys.argv) > 3:
        if sys.argv[3] != '--root':
            raise SystemExit('usage: nt_frag_jumptables64.py <image> <out.json> [--root 0x...]')
        only_root = int(sys.argv[4], 0)
    if hashlib.sha256(open(img,'rb').read()).hexdigest()!='9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f':
        raise SystemExit('pinned SkyrimSE.exe SHA-256 mismatch')
    image = Image(img)
    pe, base, data = image.pe, image.base, image.data
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); md.detail = True
    frags = fragment_map(image)

    def decode_at(va):
        off = va - base
        if off < 0 or off + 16 > len(data):
            return None
        return next(md.disasm(bytes(data[off:off + 16]), va, count=1), None)

    def in_readonly(rva, size):
        for sec in pe.sections:
            name = sec.Name.rstrip(b'\0').lower()
            lo = sec.VirtualAddress
            hi = lo + max(sec.Misc_VirtualSize, sec.SizeOfRawData)
            if name in (b'.rdata',b'.text') and lo <= rva and rva + size <= hi and not (sec.Characteristics & 0x80000000):
                return True
        return False

    def in_union(rva, union):
        for b, e in union:
            if b <= rva < e:
                return b, e
        return None

    def table_info(window, jump, union):
        """(rva, bound, targets, details) for a dispatch whose targets must stay
        inside the root U fragment union (parent extent + chained ranges)."""
        before = list(window[:-1])
        if not jump.operands or jump.operands[0].type != x86.X86_OP_REG:
            return None
        target_key = reg_key(jump, jump.operands[0].reg)
        load = None
        for ins in reversed(before):
            if ins.mnemonic not in ('mov','movsxd') or len(ins.operands) != 2:
                continue
            dst, src = ins.operands
            if dst.type != x86.X86_OP_REG or reg_key(ins,dst.reg) != target_key or src.type != x86.X86_OP_MEM:
                continue
            m = src.mem
            if m.scale == 4 and m.base and m.index:
                load = ins
                break
        if load is None:
            return None
        mem = load.operands[1].mem
        base_key, index_key = reg_key(load,mem.base), reg_key(load,mem.index)
        table_rva = mem.disp
        if table_rva < 0 or not in_readonly(table_rva,4):
            return None
        add = next((i for i in reversed(before) if i.mnemonic == 'add' and len(i.operands)==2
                    and i.operands[0].type==x86.X86_OP_REG and i.operands[1].type==x86.X86_OP_REG
                    and reg_key(i,i.operands[0].reg)==target_key
                    and reg_key(i,i.operands[1].reg)==base_key),None)
        if add is None or add.address < load.address:
            return None
        bound = None
        for pos,ins in enumerate(before):
            if ins.address >= load.address:
                break
            if ins.mnemonic != 'cmp' or len(ins.operands)!=2:
                continue
            lhs,rhs=ins.operands
            if lhs.type!=x86.X86_OP_REG or rhs.type!=x86.X86_OP_IMM or reg_key(ins,lhs.reg)!=index_key:
                continue
            if pos+1>=len(before):
                continue
            branch=before[pos+1]
            if branch.mnemonic!='ja' or len(branch.operands)!=1 or branch.operands[0].type!=x86.X86_OP_IMM:
                continue
            if not (ins.address < branch.address < load.address):
                continue
            candidate=rhs.imm
            if not 0<=candidate<4096:
                continue
            mutates=False
            for x in before[pos+2:]:
                if x.address>=load.address or not writes_reg(x,index_key):continue
                if index_key=='rax' and candidate<=0x7fffffff and x.mnemonic=='cdqe':continue
                if (index_key=='rax' and candidate<=0x7fffffff and x.mnemonic=='movsxd'
                        and len(x.operands)==2 and x.operands[0].type==x86.X86_OP_REG
                        and x.operands[1].type==x86.X86_OP_REG
                        and reg_key(x,x.operands[0].reg)=='rax' and reg_key(x,x.operands[1].reg)=='rax'
                        and x.operands[1].size==4):continue
                mutates=True;break
            if mutates:
                continue
            bound=candidate
            break
        if bound is None:
            return None
        if not image_base_reaches(window,load.address,base_key,base):
            return None
        byte_lookup = None
        for ins in reversed(before):
            if ins.address >= load.address:
                continue
            if ins.mnemonic=='movzx' and len(ins.operands)==2 and ins.operands[1].type==x86.X86_OP_MEM:
                dst,src=ins.operands; m=src.mem
                if src.size==1 and dst.type==x86.X86_OP_REG and reg_key(ins,dst.reg)==index_key and m.scale==1 and m.base and m.index:
                    byte_lookup=ins; break
        if byte_lookup:
            m=byte_lookup.operands[1].mem
            if (reg_key(byte_lookup,m.base)==base_key and reg_key(byte_lookup,m.index)==index_key
                    and m.disp>=0 and in_readonly(m.disp,bound+1)):
                lookup=data[m.disp:m.disp+bound+1]
                if not lookup:
                    return None
                count=max(lookup)+1
            else:
                byte_lookup=None
                count=bound+1
        else:
            count=bound+1
        if count<=0 or count>4096 or not in_readonly(table_rva,4*count):
            return None
        targets=set()
        for k in range(count):
            rel=struct.unpack_from('<i',data,table_rva+4*k)[0]
            hit=in_union(base+rel,union)  # union ranges are VAs
            if hit is None or pe.get_section_by_rva(rel) is None:
                return None
            if next(md.disasm(bytes(data[rel:rel+15]),base+rel,count=1),None) is None:
                return None
            targets.add(base+rel)
        if not targets:
            return None
        section=pe.get_section_by_rva(table_rva).Name.rstrip(b'\0').decode('ascii','replace')
        return table_rva,bound,sorted(targets),{'base':hex(base),'count':count,'byte_index':bool(byte_lookup),'section':section}

    roots = sorted(frags)
    if only_root is not None:
        roots = [r for r in roots if r == only_root]
    # the parent's own .pdata extent
    own = {}
    for e in pe.DIRECTORY_ENTRY_EXCEPTION:
        own.setdefault(base + e.struct.BeginAddress, base + e.struct.EndAddress)

    result={}; proven=[]
    stats={'roots_scanned':0,'roots_with_frags':0,'indirect_jmps':0,'proven_tables':0,'targets':0,
           'rejected':0,'pruned':0,'roots_keyed':0}
    for root in roots:
        union=[(root, own.get(root, root))] + [(int(lo,16) if isinstance(lo,str) else lo,
                                                 int(hi,16) if isinstance(hi,str) else hi)
                                                for lo,hi in frags[root]]
        union=sorted((b,e) for b,e in union if e>b)
        stats['roots_scanned']+=1
        reachable={}
        root_tables={}
        for b,e in union:
            insns=list(md.disasm(bytes(data[b-base:e-base]),b))
            for pos,ins in enumerate(insns):
                if ins.mnemonic!='jmp' or not ins.operands or ins.operands[0].type!=x86.X86_OP_REG:
                    continue
                stats['indirect_jmps']+=1
                proof=table_info(insns[:pos+1],ins,union)
                if proof is None:
                    stats['rejected']+=1
                    continue
                table_rva,bound,targets,details=proof
                key=(b,e)
                if key not in reachable:
                    reachable[key]=reachable_starts(decode_at,b,e)
                targets=sorted(t for t in targets
                               if instruction_start_reason(decode_at,t,reachable[key],
                                   next(bb for bb,ee in union if bb<=t<ee),
                                   next(ee for bb,ee in union if bb<=t<ee)) is None)
                if not targets:
                    stats['rejected']+=1
                    continue
                stats['pruned']+=len(proof[2])-len(targets)
                stats['proven_tables']+=1;stats['targets']+=len(targets)
                root_tables[hex(ins.address)]=[hex(t) for t in targets]
                proven.append({'function':hex(root),'jump':hex(ins.address),'table_rva':hex(table_rva),
                               'bound':bound,'unique_targets':len(targets),**details})
        if root_tables:
            stats['roots_keyed']+=1
            result[hex(root)]=root_tables
    json.dump({'functions':result,'fragment_union_tables':True,'proven':proven},open(out,'w'))
    print(json.dumps(stats))

if __name__=='__main__':
    main()
