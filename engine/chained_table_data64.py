"""Exclude positively identified RVA table bytes from static root discovery.

Chained PE unwind entries describe address ranges, including MSVC's embedded
switch tables. They are not unconditional evidence that BeginAddress is code.
This analysis follows original direct CFG edges and structurally proven table
edges for discovery only; it never changes a generated guest control-flow edge.
Unproved candidates remain admitted for the ordinary lift gate.
"""
from collections import defaultdict
import struct
from capstone import x86
from cfg_reach64 import direct_branch, ends_stream


def reg_key(ins, reg):
    name = ins.reg_name(reg)
    families = {
        'rax': ('rax','eax','ax','al','ah'), 'rbx': ('rbx','ebx','bx','bl','bh'),
        'rcx': ('rcx','ecx','cx','cl','ch'), 'rdx': ('rdx','edx','dx','dl','dh'),
        'rsi': ('rsi','esi','si','sil'), 'rdi': ('rdi','edi','di','dil'),
        'rsp': ('rsp','esp','sp','spl'), 'rbp': ('rbp','ebp','bp','bpl'),
    }
    for family, names in families.items():
        if name in names:
            return family
    if name.startswith('r') and name[-1:] in ('d','w','b') and name[1:-1].isdigit():
        return name[:-1]
    return name


def overlaps_code(table, end, insns):
    return any(p < end and table < p + i.size for p, i in insns.items())


def chained_table_ranges(im):
    entries = {im.base + e.struct.BeginAddress: e
               for e in getattr(im.pe, 'DIRECTORY_ENTRY_EXCEPTION', [])}
    ends = {a: im.base + e.struct.EndAddress for a, e in entries.items()}
    parents = {}
    for a, e in entries.items():
        ui = getattr(e, 'unwindinfo', None)
        if ui is not None and ui.Flags & 4:
            try:
                parents[a] = im.base + ui.get_chained_function_entry().struct.BeginAddress
            except (AttributeError, ValueError, IndexError):
                pass
    def root(a):
        seen = set()
        while a in parents:
            if a in seen:
                return None
            seen.add(a)
            a = parents[a]
        return a if a in entries else None
    groups = defaultdict(list)
    owners = {a: root(a) for a in entries}
    for a, owner in owners.items():
        if owner is not None:
            groups[owner].append(a)
    proposals = defaultdict(dict)
    for a in parents:
        owner = owners.get(a)
        if owner is None or ends[a] - a < 8:
            continue
        if not any(im.base + sec.VirtualAddress <= a
                   and ends[a] <= im.base + sec.VirtualAddress + min(sec.Misc_VirtualSize, sec.SizeOfRawData)
                   and not sec.Characteristics & 0x80000000 for sec in im.pe.sections):
            continue
        # A payload is only a proposal until original reachable code consumes
        # it with a proven image base and load/add/indirect-jump sequence.
        values = []
        for pc in range(a, ends[a] - 3, 4):
            v = im.base + struct.unpack('<I', im.read(pc, 4))[0]
            if not im.executable(v) or a <= v < ends[a]:
                break
            # Every RVA must point into a different fragment of this chain.
            if not any(b <= v < ends[b] for b in groups[owner]):
                break
            values.append(v)
        if len(values) >= 2:
            proposals[owner][a] = values
    result = []
    for owner, tables in sorted(proposals.items()):
        lo, hi = owner, max(ends[a] for a in groups[owner])
        insns, edges = {}, defaultdict(set)
        def walk(seeds):
            pending = list(seeds)
            while pending:
                pc = pending.pop()
                if pc in insns or not lo <= pc < hi:
                    continue
                try:
                    ins = im.decode(pc)
                except ValueError:
                    continue
                if pc + ins.size > hi:
                    continue
                insns[pc] = ins
                target = direct_branch(ins)
                if target is not None and lo <= target < hi:
                    edges[pc].add(target)
                    pending.append(target)
                if not ends_stream(ins) and pc + ins.size < hi:
                    edges[pc].add(pc + ins.size)
                    pending.append(pc + ins.size)
        walk([owner])
        proved = set()
        while True:
            predecessors = defaultdict(set)
            for p, successors in edges.items():
                for q in successors:
                    predecessors[q].add(p)
            def image_base_reaches(pc, key):
                memo, visiting = {}, set()
                valid_definition = [False]
                def prove(p):
                    if p in memo:
                        return memo[p]
                    if p in visiting:
                        return True  # all cycle exits are still checked
                    if p not in insns:
                        return False
                    visiting.add(p)
                    ins = insns[p]
                    _, written = ins.regs_access()
                    if any(reg_key(ins, r) == key for r in written):
                        ok = False
                        if ins.mnemonic == 'lea' and len(ins.operands) == 2:
                            d, s = ins.operands
                            if d.type == x86.X86_OP_REG and d.size == 8 and s.type == x86.X86_OP_MEM:
                                m = s.mem
                                ok = (m.base == x86.X86_REG_RIP and not m.index and not m.segment
                                      and p + ins.size + m.disp == im.base)
                        if ok:
                            valid_definition[0] = True
                    elif ins.mnemonic == 'call' and key in ('rax','rcx','rdx','r8','r9','r10','r11'):
                        ok = False
                    else:
                        ps = predecessors[p]
                        ok = p != owner and bool(ps) and all(prove(q) for q in ps)
                    visiting.remove(p)
                    memo[p] = ok
                    return ok
                ps = predecessors[pc]
                return bool(ps) and all(prove(p) for p in ps) and valid_definition[0]
            added = False
            for pc, ins in sorted(list(insns.items())):
                if pc in proved or ins.mnemonic not in ('mov','movsxd') or len(ins.operands) != 2:
                    continue
                d, s = ins.operands
                if d.type != x86.X86_OP_REG or s.type != x86.X86_OP_MEM or s.size != 4:
                    continue
                m = s.mem
                if ins.addr_size != 8 or m.segment or not m.base or not m.index or m.scale != 4:
                    continue
                address = im.base + m.disp
                table = next((a for a, vs in tables.items() if a <= address < a + 4 * len(vs)
                              and (address - a) % 4 == 0), None)
                if table is None:
                    continue
                key, base = reg_key(ins, d.reg), reg_key(ins, m.base)
                add = insns.get(pc + ins.size)
                # MSVC may reload the image base after the dword load has
                # overwritten its original base register. Only an independent
                # full-width RIP-relative LEA may intervene.
                if add is not None and add.mnemonic == 'lea' and len(add.operands) == 2:
                    ld, ls = add.operands
                    if (ld.type == x86.X86_OP_REG and ld.size == 8
                            and reg_key(add, ld.reg) != key
                            and ls.type == x86.X86_OP_MEM and ls.mem.base == x86.X86_REG_RIP
                            and not ls.mem.index and not ls.mem.segment
                            and add.address + add.size + ls.mem.disp == im.base):
                        add = insns.get(add.address + add.size)
                if add is None or add.mnemonic != 'add' or len(add.operands) != 2:
                    continue
                ad, av = add.operands
                if (ad.type != x86.X86_OP_REG or av.type != x86.X86_OP_REG
                        or ad.size != 8 or av.size != 8
                        or reg_key(add, ad.reg) != key):
                    continue
                jump = insns.get(add.address + add.size)
                if (jump is None or jump.mnemonic != 'jmp' or len(jump.operands) != 1
                        or jump.operands[0].type != x86.X86_OP_REG
                        or reg_key(jump, jump.operands[0].reg) != key
                        or not image_base_reaches(pc, base)
                        or not image_base_reaches(add.address, reg_key(add, av.reg))):
                    continue
                values = tables[table]
                end = table + 4 * len(values)
                # Known code always wins over a data interpretation, including
                # alternate direct entry paths and instructions straddling it.
                if overlaps_code(table, end, insns):
                    continue
                result.append({'start': hex(table), 'end': hex(end), 'chain_root': hex(owner),
                               'load': hex(pc), 'jump': hex(jump.address), 'entries': len(values),
                               'reason': 'chained unwind RVA table consumed by original load/add/jmp'})
                proved.add(pc)
                edges[jump.address].update(values)
                walk(values)
                added = True
            if not added:
                break
        # A later discovered table edge can expose a conflicting code path.
        # Recheck earlier proofs after the entire group's discovery closure.
        result = [r for r in result if r['chain_root'] != hex(owner) or not overlaps_code(
            int(r['start'], 16), int(r['end'], 16), insns)]
    # Multiple dispatches may consume one table. Keep each proof in the ledger.
    return result


def data_reason(target, ranges):
    for r in ranges:
        if int(r['start'], 16) <= target < int(r['end'], 16):
            return (r['reason'] + ': ' + r['start'] + '..' + r['end']
                    + ' load=' + r['load'] + ' chain=' + r['chain_root'])
    return None
