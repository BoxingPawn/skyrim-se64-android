"""Find proven MSVC x64 relative jump tables in the pinned image.

Accepted shape (register names vary):

    cmp index, bound\n+    ja default\n+    lea base, [rip + disp]       ; must resolve to image base\n+    movsxd target, [base+index*4+table_rva]\n+    add target, base\n+    jmp target

The optional byte-index form has a bounded ``movzx`` from a read-only section before
the relative dword table.  We emit local targets only when the guard, base,
table section, signed entries, and containing .pdata extent all agree.
"""
from __future__ import annotations
import hashlib, json, struct, sys

import pefile
import capstone
from capstone import x86
from cfg_reach64 import reachable_starts, instruction_start_reason


img, out = sys.argv[1], sys.argv[2]
only_func=int(sys.argv[3],0) if len(sys.argv)>3 else None
if hashlib.sha256(open(img,'rb').read()).hexdigest()!='9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f':
    raise SystemExit('pinned SkyrimSE.exe SHA-256 mismatch')
pe = pefile.PE(img, fast_load=True)
pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_EXCEPTION']])
base = pe.OPTIONAL_HEADER.ImageBase
data = pe.get_memory_mapped_image()
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
md.detail = True
funcs = sorted({(e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION})
if only_func is not None: funcs=[(b,e) for b,e in funcs if base+b==only_func]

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
        chars = sec.Characteristics
        # MSVC's jump tables in this executable are commonly emitted into the
        # tail of .text (for example the three Scaleform dispatch tables), as
        # well as .rdata.  Both are image-backed read-only mappings.  Never
        # accept .data or writable sections as table evidence.
        if name in (b'.rdata',b'.text') and lo <= rva and rva + size <= hi and not (chars & 0x80000000):
            return True
    return False

def reg_key(ins, reg):
    """Return the architectural GPR family, ignoring operand width."""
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

GPRS=('rax','rcx','rdx','rbx','rsp','rbp','rsi','rdi')+tuple(f'r{i}' for i in range(8,16))
def image_base_reaches(insns,load,key):
    """Require every direct-CFG path backwards from a table load to define base.

    A path stops only at a 64-bit RIP-relative LEA resolving exactly to the PE
    image base. Unknown definitions, volatile calls, and predecessor-free
    blocks fail closed. This also handles a jump-table case block reached via a
    conditional edge several instructions after the base LEA.
    """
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
        # A back edge is safe only when the cycle has no intervening base
        # write (writes are checked before recursion).  Its other predecessor
        # paths still have to terminate at the image-base LEA or fail closed.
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

def table_info(window, jump, b, e):
    """Return (rva, bound, targets, proof) for a strongly proven dispatch."""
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

    # The final target must be the loaded relative dword plus the same image base.
    add = next((i for i in reversed(before) if i.mnemonic == 'add' and len(i.operands)==2
                and i.operands[0].type==x86.X86_OP_REG and i.operands[1].type==x86.X86_OP_REG
                and reg_key(i,i.operands[0].reg)==target_key
                and reg_key(i,i.operands[1].reg)==base_key),None)
    if add is None or add.address < load.address:
        return None

    # Find a same-register unsigned upper-bound guard.  Require cmp followed
    # immediately by ja so unrelated comparisons cannot be mistaken as bounds.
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
        # The index value cannot be overwritten between the guard and table read.
        mutates=False
        for x in before[pos+2:]:
            if x.address>=load.address or not writes_reg(x,index_key):continue
            # MSVC sign-extends a guarded nonnegative EAX selector before the
            # dword table read. cmp/ja already bounds it below 0x80000000, so
            # CDQE/MOVSXD preserves the selector value exactly.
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

    # Prove every direct-CFG path to the table read carries the image base.
    if not image_base_reaches(window,load.address,base_key):
        return None

    # Only the optional byte lookup may transform the guarded index.  Its table
    # also has to be a complete read-only byte table; the selected value bounds
    # the relative dword lookup.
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
            # A byte index table cannot select outside the proven dword table range.
            lookup=data[m.disp:m.disp+bound+1]
            if not lookup:
                return None
            count=max(lookup)+1
        else:
            # A selector may itself have been loaded from guest memory before
            # its cmp/ja guard.  That is not a jump-table index remap; the cmp
            # still proves the dword table's complete bound directly.
            byte_lookup=None
            count=bound+1
    else:
        count=bound+1
    if count<=0 or count>4096 or not in_readonly(table_rva,4*count):
        return None

    targets=set()
    for k in range(count):
        rel=struct.unpack_from('<i',data,table_rva+4*k)[0]
        rva=rel # signed entry is an RVA relative to the proven image-base register
        if b<=rva<e and pe.get_section_by_rva(rva) is not None:
            # A valid target must decode at the exact entry, not in the middle
            # of another instruction.  The containing function is the hard bound.
            if next(md.disasm(bytes(data[rva:rva+15]),base+rva,count=1),None) is not None:
                targets.add(base+rva)
            else:
                return None
        else:
            # A guarded in-function table is accepted only when every entry
            # remains within the same pdata extent.
            return None
    if not targets:
        return None
    section=pe.get_section_by_rva(table_rva).Name.rstrip(b'\0').decode('ascii','replace')
    return table_rva,bound,sorted(targets),{'base':hex(base),'count':count,'byte_index':bool(byte_lookup),'section':section}

result={}; proven=[]
stats={'indirect_jmps':0,'proven_tables':0,'targets':0,'rejected':0,'pruned':0}
for b,e in funcs:
    insns=list(md.disasm(bytes(data[b:e]),base+b))
    reachable=None
    for pos,ins in enumerate(insns):
        if ins.mnemonic!='jmp' or not ins.operands or ins.operands[0].type!=x86.X86_OP_REG:
            continue
        stats['indirect_jmps']+=1
        proof=table_info(insns[:pos+1],ins,b,e)
        if proof is None:
            stats['rejected']+=1
            continue
        table_rva,bound,targets,details=proof
        if reachable is None:
            reachable=reachable_starts(decode_at,base+b,base+e)
        targets=sorted(t for t in targets
                       if instruction_start_reason(decode_at,t,reachable,base+b,base+e) is None)
        if not targets:
            stats['rejected']+=1
            continue
        stats['pruned']+=len(proof[2])-len(targets)
        stats['proven_tables']+=1;stats['targets']+=len(targets)
        result.setdefault(hex(base+b),{})[hex(ins.address)]=[hex(t) for t in targets]
        proven.append({'function':hex(base+b),'jump':hex(ins.address),'table_rva':hex(table_rva),
                       'bound':bound,'unique_targets':len(targets),**details})
        # Individual case roots preserve the old dynamic-fallback coverage when
        # a larger parent body cannot be lifted as one region.
        for t in targets: result.setdefault(hex(t),{})

json.dump({'functions':result,'bounded_readonly_original_tables_only':True,'proven':proven},open(out,'w'))
print(json.dumps(stats),'functions',len(result))
