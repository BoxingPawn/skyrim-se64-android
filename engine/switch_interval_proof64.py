"""Conservative interval proof for original RVA switches with CFG joins.

This is static admission, never execution coverage. Unknown operations widen
values; unknown incoming selector/base values reject a switch. Recognized other
switch edges must already have independent proofs. Generated reports stay private.
"""
from collections import deque
import bisect
import hashlib
import json
import struct
from capstone import x86
from bundle_case_validate64 import family
from postcart_switches64 import unwind_parents

U32 = (1 << 32)-1
U64 = (1 << 64)-1
REGS = ('rax','rcx','rdx','rbx','rsp','rbp','rsi','rdi')+tuple('r%d'%i for i in range(8,16))
VOLATILE = {0,1,2,8,9,10,11}
# Slots 0..15/16..31: full/low-DWORD intervals; final fields:
# sign-extension facts, equality classes, and the current comparison fact.
UNKNOWN = tuple([(0,U64)]*16+[(0,U32)]*16)+(0,tuple(1 << i for i in range(32)),None)


def reg_index(ins, reg):
    name = family(ins, reg)
    return REGS.index(name) if name in REGS else None


def detach(state, slots):
    eq = list(state[-2]);mask = sum(1 << i for i in slots)
    for k in range(32):eq[k] = 1 << k if k in slots else eq[k]&~mask
    state[-2] = tuple(eq)


def equal(state, mask):
    eq = list(state[-2]);group = mask
    for k in range(32):
        if mask >> k&1:group |= eq[k]
    for k in range(32):
        if group >> k&1:eq[k] = group
    state[-2] = tuple(eq)


def copied(state, old, index, source, size):
    # The overwritten destination views no longer name the old source value.
    mask = old[-2][source]&~((1 << index)|(1 << (index+16)))
    equal(state,mask|(1 << (index+16 if size == 4 else index)))


def assign(state, index, value, size):
    if index is None:
        return
    detach(state,{index,index+16})
    state[-3] &= ~(1 << index)
    if size == 4:
        value = value if 0 <= value[0] <= value[1] <= U32 else (0,U32)
        state[index] = state[index+16] = value
        equal(state,(1 << index)|(1 << (index+16)))
    elif size == 8:
        state[index] = value
        state[index+16] = value if value[1] <= U32 else ((value[0]&U32,)*2 if value[0] == value[1] else (0,U32))
        if value[1] <= U32:equal(state,(1 << index)|(1 << (index+16)))
    else:
        # Partial writes cannot certify the high bytes of an index/base.
        state[index], state[index+16] = (0,U64), (0,U32)


def value(state, ins, operand):
    if operand.type == x86.X86_OP_IMM:
        v = operand.imm & ((1 << (8*operand.size))-1)
        return v,v
    if operand.type == x86.X86_OP_REG:
        index = reg_index(ins, operand.reg)
        if index is not None and operand.size in (4,8):
            return state[index+(16 if operand.size == 4 else 0)]
    return 0,(1 << (8*operand.size))-1


def immutable_index_value(state, ins, operand, image, records=None):
    """Overapproximate a byte/word lookup only inside one immutable raw section.

    All feasible base/index combinations are included, including unaligned
    word loads. Unknown bases, segments, wrap and large ranges are rejected. No target is inferred from an unbounded input index.
    """
    if (image is None or operand.type != x86.X86_OP_MEM or operand.size not in (1,2)
            or ins.addr_size != 8 or operand.mem.segment):
        return None
    mem = operand.mem
    def address_part(reg):
        if not reg:return (0,0)
        if reg == x86.X86_REG_RIP:return (ins.address+ins.size,)*2
        k = reg_index(ins,reg)
        if k is None or ins.reg_name(reg) != REGS[k]:return (0,U64)
        return state[k]
    base,index = address_part(mem.base),address_part(mem.index)
    lo = base[0]+index[0]*mem.scale+mem.disp
    hi = base[1]+index[1]*mem.scale+mem.disp
    if not image.base <= lo <= hi <= U64-operand.size+1 or hi-lo > 8192:
        return None
    rva = lo-image.base;end = hi-image.base+operand.size
    section = image.pe.get_section_by_rva(rva)
    if (section is None or section.Characteristics&0x80000000
            or not section.VirtualAddress <= rva < end <= section.VirtualAddress+section.SizeOfRawData
            or end > len(image.data)):
        return None
    if (base[1]-base[0]+1)*(index[1]-index[0]+1) > 8192:
        return None
    offsets = {b+i*mem.scale+mem.disp-image.base for b in range(base[0],base[1]+1)
               for i in range(index[0],index[1]+1)}
    values = [int.from_bytes(image.data[p:p+operand.size],'little') for p in offsets]
    if not values:return None
    result = min(values),max(values)
    if records is not None:
        records.add((ins.address,lo,hi+operand.size,operand.size,result[0],result[1]))
    return result


def transfer(state, ins, image=None, table_reads=None):
    out = list(state)
    writes = {reg_index(ins, r) for r in ins.regs_access()[1]}-{None}
    if out[-1] is not None and out[-1][0] in writes:
        out[-1] = None
    n, ops = ins.mnemonic.removeprefix('bnd '), ins.operands
    if n == 'call':
        for index in VOLATILE:
            assign(out,index,(0,U64),8)
        out[-1] = None
        return tuple(out)
    for index in writes:
        size = next((o.size for o in ops if o.type == x86.X86_OP_REG and reg_index(ins,o.reg) == index), 8)
        assign(out,index,(0,U32) if size == 4 else (0,U64),size)
    if x86.X86_REG_EFLAGS in ins.regs_access()[1]:
        out[-1] = None
    if n == 'cmp' and len(ops) == 2 and ops[0].type == x86.X86_OP_REG and ops[0].size in (4,8):
        index = reg_index(ins,ops[0].reg)
        rhs = value(state,ins,ops[1])
        if index is not None and rhs[0] == rhs[1] and 0 <= rhs[0] <= U32:
            out[-1] = index,ops[0].size,rhs[0]
    if n == 'cdqe':
        lo,hi = state[16]
        assign(out,0,(lo,hi) if hi < 1 << 31 else (0,U64),8)
        out[-3] |= 1
        return tuple(out)
    if not ops or ops[0].type != x86.X86_OP_REG:
        return tuple(out)
    index = reg_index(ins,ops[0].reg)
    if index is None:
        return tuple(out)
    size = ops[0].size
    if n == 'mov' and len(ops) == 2:
        assign(out,index,value(state,ins,ops[1]),size)
        if ops[1].type == x86.X86_OP_REG and size in (4,8):
            source = reg_index(ins,ops[1].reg)
            if source is not None:
                copied(out,state,index,source+(16 if ops[1].size == 4 else 0),size)
                if size == 8 and state[-3] >> source&1:out[-3] |= 1 << index
    elif n in ('movsxd','movsx','movzx') and len(ops) == 2:
        lo,hi = ((immutable_index_value(state,ins,ops[1],image,table_reads) if n == 'movzx' else None) or value(state,ins,ops[1]));bits = ops[1].size*8
        if n != 'movzx' and hi >= 1 << (bits-1):
            if lo >= 1 << (bits-1):
                lo,hi = lo+(1 << (size*8))-(1 << bits),hi+(1 << (size*8))-(1 << bits)
            else:
                lo,hi = 0,(1 << (size*8))-1
        assign(out,index,(lo,hi),size)
        if n != 'movzx' and size == 8 and ops[1].size <= 4:out[-3] |= 1 << index
        if ops[1].type == x86.X86_OP_REG:
            source = reg_index(ins,ops[1].reg)
            if source is not None and ins.reg_name(ops[1].reg) not in ('ah','bh','ch','dh'):
                source_slot = source+(16 if ops[1].size == 4 else 0)
                if ops[1].size < 4:
                    source_slot = (source if state[source][1] < 1 << bits else
                                   source+16 if state[source+16][1] < 1 << bits else None)
                source_range = state[source_slot] if source_slot is not None else None
                if source_range is not None and (n == 'movzx' or source_range[1] < 1 << (bits-1)):
                    copied(out,state,index,source_slot,size)
    elif n.startswith('cmov') and len(ops) == 2 and size in (4,8) and ops[1].type == x86.X86_OP_REG:
        a,b = value(state,ins,ops[0]),value(state,ins,ops[1])
        assign(out,index,(min(a[0],b[0]),max(a[1],b[1])),size)
    elif n == 'lea' and len(ops) == 2 and ops[1].type == x86.X86_OP_MEM:
        mem = ops[1].mem
        base = ((ins.address+ins.size,)*2 if mem.base == x86.X86_REG_RIP else
                state[reg_index(ins,mem.base)] if reg_index(ins,mem.base) is not None else (0,0))
        source = state[reg_index(ins,mem.index)] if reg_index(ins,mem.index) is not None else (0,0)
        lo,hi = base[0]+source[0]*mem.scale+mem.disp,base[1]+source[1]*mem.scale+mem.disp
        mask = (1 << (min(size,ins.addr_size)*8))-1
        if lo == hi:
            lo = hi = lo&mask
        elif not 0 <= lo <= hi <= mask:
            lo,hi = 0,mask
        assign(out,index,(lo,hi),size)
    elif n == 'xor' and len(ops) == 2 and ops[1].type == x86.X86_OP_REG and ops[0].reg == ops[1].reg:
        assign(out,index,(0,0),size)
    elif n in ('add','sub','and') and len(ops) == 2 and ops[1].type == x86.X86_OP_IMM and size in (4,8):
        lo,hi = value(state,ins,ops[0]);v = ops[1].imm;mask = (1 << (size*8))-1
        if n == 'and':
            lo,hi = 0,v&mask
        else:
            delta = v if n == 'add' else -v
            lo,hi = lo+delta,hi+delta
            if lo == hi:
                lo = hi = lo&mask
            elif not 0 <= lo <= hi <= mask:
                lo,hi = 0,mask
        assign(out,index,(lo,hi),size)
    return tuple(out)


def restrict(state, condition, taken):
    if state[-1] is None or condition not in ('ja','jbe','je','jne'):
        return state
    index,size,bound = state[-1]
    le = taken == (condition == 'jbe')
    slot = index+(16 if size == 4 else 0)
    lo,hi = state[slot]
    if condition in ('je','jne'):
        if taken == (condition == 'je'):lo,hi = max(lo,bound),min(hi,bound)
        elif lo == bound:lo += 1
        elif hi == bound:hi -= 1
    else:
        lo,hi = (lo,min(hi,bound)) if le else (max(lo,bound+1),hi)
    if lo > hi:
        return None
    out = list(state);group = out[-2][slot]
    while True:
        for k in range(32):
            if group >> k&1:lo,hi = max(lo,out[k][0]),min(hi,out[k][1])
        if lo > hi:return None
        for k in range(32):
            if group >> k&1:
                out[k] = lo,hi
                if k < 16 and hi <= U32:equal(out,(1 << k)|(1 << (k+16)))
        # Sign-extended 64-bit aliases become equal to their low DWORD
        # after an unsigned guard excludes negative values.
        for index in range(16):
            if out[-3] >> index&1 and out[index+16][1] < 1 << 31:
                a,b = out[index+16]
                out[index] = max(out[index][0],a),min(out[index][1],b)
                if out[index][0] > out[index][1]:return None
                equal(out,(1 << index)|(1 << (index+16)))
        updated = out[-2][slot]
        if updated == group:break
        group = updated
    return tuple(out)


def join(old, new, widen=False):
    if old is None:
        return new
    parts = []
    for k,(a,b) in enumerate(zip(old[:32],new[:32])):
        lo,hi = min(a[0],b[0]),max(a[1],b[1])
        if widen:
            if lo < a[0]:lo = 0
            if hi > a[1]:hi = U64 if k < 16 else U32
        parts.append((lo,hi))
    # Keep only equalities true on every incoming path. Their intersection is
    # an equivalence relation; no relation is invented at a CFG join.
    return tuple(parts)+(old[-3]&new[-3],tuple(a&b for a,b in zip(old[-2],new[-2])),old[-1] if old[-1] == new[-1] else None)


def shape(image, site, *, all_candidates=False):
    jump = image.decode(site)
    assert jump.mnemonic == 'jmp' and len(jump.operands) == 1 and jump.operands[0].type == x86.X86_OP_REG and jump.operands[0].size == 8
    found = []
    for pc in range(site-64,site):
        try:load = image.decode(pc)
        except (ValueError, StopIteration):continue
        if load.mnemonic not in ('mov','movsxd') or len(load.operands) != 2:continue
        dst,mem = load.operands
        if dst.type != x86.X86_OP_REG or mem.type != x86.X86_OP_MEM or mem.size != 4 or mem.mem.scale != 4:continue
        target,base,index = family(jump,jump.operands[0].reg),family(load,mem.mem.base),family(load,mem.mem.index)
        if not base or not index or family(load,dst.reg) != target or dst.size not in (4,8):continue
        if target == base:continue
        if load.addr_size != 8 or load.reg_name(mem.mem.base) != base or load.reg_name(mem.mem.index) != index:continue
        cursor=pc+load.size;add=None;valid=True;steps=0
        while cursor < site:
            try:ins=image.decode(cursor)
            except (ValueError,StopIteration):valid=False;break
            steps+=1
            if steps > 8 or cursor+ins.size > site:valid=False;break
            ops=ins.operands
            if (ins.mnemonic == 'add' and len(ops) == 2 and add is None
                    and all(o.type == x86.X86_OP_REG and o.size == 8 for o in ops)
                    and family(ins,ops[0].reg) == target and family(ins,ops[1].reg) == base):
                add=ins
            elif (ins.mnemonic == 'mov' and len(ops) == 2
                    and ops[0].type == x86.X86_OP_REG and ops[0].size in (4,8)
                    and family(ins,ops[0].reg) in REGS
                    and family(ins,ops[0].reg) not in (base,index,target)
                    and (ops[1].type == x86.X86_OP_IMM or
                         ops[1].type == x86.X86_OP_REG and family(ins,ops[1].reg) in REGS)):
                pass
            elif ins.mnemonic == 'nop':pass
            else:valid=False;break
            cursor+=ins.size
        if valid and cursor == site and add is not None:
            found.append((load,add,jump,REGS.index(base),REGS.index(index)))
    assert found,'no RVA load/add/jump shape'
    # A REX byte can also be a preceding instruction's last byte. Only the
    # root CFG, not backward decoding alone, authenticates the load boundary.
    return found if all_candidates else found[0]


def extent(image, fragment):
    ranges = {a:b for a,b,_ in image.unwind_ranges()};parents = unwind_parents(image);root = fragment;seen = set()
    while root in parents:
        if root in seen:raise ValueError('unwind cycle')
        seen.add(root);root = parents[root]
    if root in ranges:
        group = {root}
        while True:
            updated = group|{a for a,p in parents.items() if p in group}
            if updated == group:break
            group = updated
        return root,max(ranges[a] for a in group),'unwind-chain'
    starts = sorted(ranges);k = bisect.bisect_right(starts,root)
    assert image.executable(root) and k < len(starts) and (not k or ranges[starts[k-1]] <= root)
    assert 0 < starts[k]-root <= 8192
    return root,starts[k],'leaf-to-next-unwind'


def decode_cfg(image,root,end,tables):
    nodes,succ,todo = {},{},[root]
    while todo:
        pc = todo.pop()
        if pc in nodes or not root <= pc < end:continue
        ins = image.decode(pc);nodes[pc] = ins;n = ins.mnemonic.removeprefix('bnd ');ops = ins.operands;out = []
        if pc in tables:
            assert n == 'jmp'
            out = tables[pc]
        elif n == 'jmp':
            if ops and ops[0].type == x86.X86_OP_IMM:out = [ops[0].imm]
        elif (n.startswith('j') or n in ('loop','loope','loopne')) and ops and ops[0].type == x86.X86_OP_IMM:
            out = [pc+ins.size,ops[0].imm]
        elif n not in ('ret','retf','repz ret','int3','ud2'):
            out = [pc+ins.size]
        succ[pc] = [v for v in out if root <= v < end];todo.extend(succ[pc])
        assert len(nodes) <= 131072,'CFG instruction ceiling'
    return nodes,succ


def analyze_cfg(nodes,succ,root,image=None,table_reads=None):
    incoming,updates,queue = {root:UNKNOWN},{},deque([root]);iterations = 0
    while queue:
        pc = queue.popleft();ins = nodes[pc];state = transfer(incoming[pc],ins,image,table_reads);n = ins.mnemonic.removeprefix('bnd ')
        for dest in set(succ[pc]):
            # Distinct branch outcomes may reconverge at the very next
            # instruction. Keep both facts instead of treating the shared
            # address as proof that only the taken branch was possible.
            outcomes = ([taken for taken,address in ((False,pc+ins.size),(True,ins.operands[0].imm)) if address == dest]
                        if n in ('ja','jbe','je','jne') else [None])
            for taken in outcomes:
                out = state if taken is None else restrict(state,n,taken)
                if out is None:continue
                old = incoming.get(dest);merged = join(old,out,updates.get(dest,0) >= 32)
                if merged != old:
                    incoming[dest] = merged;updates[dest] = updates.get(dest,0)+1;queue.append(dest)
        iterations += 1
        assert iterations <= 1000000,'interval convergence ceiling'
    return incoming,iterations


def infer_interval_bound(image,fragment,site,known_switches=()):
    """Discovery hint only; the complete CFG must reprove the inferred bound.

    Excluding the current table can omit a loop through its own case bodies.
    prove_interval_switch includes those edges and rejects any widened selector.
    """
    root,end,_ = extent(image,fragment)
    tables = {int(r['site'],0):[int(t,0) for t in r['targets']] for r in known_switches if int(r['site'],0) != site}
    nodes,succ = decode_cfg(image,root,end,tables)
    choices = [v for v in shape(image,site,all_candidates=True) if v[0].address in nodes]
    assert len(choices) == 1,'no unique CFG-authenticated load boundary'
    load,_,_,base,index = choices[0]
    incoming,_ = analyze_cfg(nodes,succ,root,image)
    assert load.address in incoming
    state = incoming[load.address]
    assert state[base] == (image.base,image.base),'unproved image-base hint'
    assert state[index][1] < 4096,('unbounded selector hint',state[index])
    return state[index][1]


def prove_interval_switch(image, fragment, site, bound, known_switches=()):
    root,end,bound_kind = extent(image,fragment)
    assert root <= site < end and 0 <= bound < 4096
    tables = {int(r['site'],0):[int(t,0) for t in r['targets']] for r in known_switches if int(r['site'],0) != site}
    prefix_nodes,_ = decode_cfg(image,root,end,tables)
    shapes = [v for v in shape(image,site,all_candidates=True) if v[0].address in prefix_nodes]
    assert len(shapes) == 1,'no unique CFG-authenticated load boundary'
    load,add,jump,base,index = shapes[0]
    rva = load.operands[1].mem.disp;count = bound+1
    section = image.pe.get_section_by_rva(rva)
    assert section is not None and not section.Characteristics&0x80000000
    assert section.VirtualAddress <= rva and rva+count*4 <= section.VirtualAddress+section.SizeOfRawData
    fmt = '<i' if load.mnemonic == 'movsxd' else '<I'
    targets = [image.base+struct.unpack_from(fmt,image.data,rva+4*k)[0] for k in range(count)]
    assert all(root <= t < end and image.executable(t) for t in targets)
    tables[site] = targets
    nodes,succ = decode_cfg(image,root,end,tables)
    assert load.address in nodes and site in nodes,'dispatch unreachable from authenticated entry'
    # A bounded selector at the table load proves nothing about another path
    # entering the ADD/JMP suffix with an unrelated target register. Every
    # suffix instruction must be reached only from its decoded predecessor.
    # Entrances to the load itself remain allowed: the interval fixed point
    # checks its selector/base on every incoming path, including case loops.
    predecessors = {}
    for pc,destinations in succ.items():
        for dest in destinations:predecessors.setdefault(dest,set()).add(pc)
    previous,cursor = load.address,load.address+load.size
    while cursor <= site:
        assert cursor in nodes and predecessors.get(cursor,set()) == {previous},'unguarded dispatch suffix entrance'
        previous,cursor = cursor,cursor+nodes[cursor].size
    high = root
    for pc,ins in sorted(nodes.items()):
        assert pc >= high,'overlapping CFG instruction boundaries'
        high = pc+ins.size
        assert not image.base+rva <= pc < image.base+rva+count*4,'table bytes decoded as code'
    assert all(t in nodes for t in targets)
    table_reads = set()
    incoming,iterations = analyze_cfg(nodes,succ,root,image,table_reads)
    assert load.address in incoming
    state = incoming[load.address]
    assert all(not any(lo <= pc < hi or pc <= lo < pc+ins.size for pc,ins in nodes.items())
               for _,lo,hi,_,_,_ in table_reads),'immutable index bytes decoded as code'
    assert state[base] == (image.base,image.base),('unknown image base',state[base])
    assert state[index][1] <= bound,('selector not bounded on every CFG path',state[index],bound)
    terminals = [t for t in sorted(set(targets)) if nodes[t].mnemonic in ('int3','ud2')]
    proposed = sorted(set(targets)-set(terminals))
    assert all(nodes[t].mnemonic != 'nop' for t in proposed),'padding target'
    return dict(proof_kind='interval-selector-cfg',fragment=hex(fragment),site=hex(site),chain_root=hex(root),chain_end=hex(end),
                bound_kind=bound_kind,bound_inclusive=bound,table_rva=hex(rva),table_entries=count,
                targets=[hex(t) for t in targets],terminal_targets=[hex(t) for t in terminals],
                admissible_targets=[hex(t) for t in proposed],selector_register=REGS[index],
                selector_interval=list(state[index]),image_base_register=REGS[base],image_base_value=hex(image.base),
                decoded_cfg_nodes=len(nodes),dataflow_iterations=iterations,
                immutable_index_reads=[dict(site=hex(pc),begin=hex(lo),end=hex(hi),element_bytes=size,value_interval=[a,b])
                                       for pc,lo,hi,size,a,b in sorted(table_reads)],
                cfg_boundaries_sha256=hashlib.sha256(json.dumps([(pc,i.size) for pc,i in sorted(nodes.items())]).encode()).hexdigest(),
                other_proved_switches=[hex(pc) for pc in sorted(tables) if pc != site and pc in nodes],
                call_profile='Win64 nonvolatile registers preserved; volatile GPRs and compare facts become unknown')
