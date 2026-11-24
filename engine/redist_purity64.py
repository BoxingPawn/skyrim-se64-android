#!/usr/bin/env python3
"""R21 se64-glm-ntredist1 step 2: per-import purity proof for the pinned redist images.

For every pinned import thunk (redist64.py: thunk -> (impl, name)) this tool proves from the
LIFTED CODE (the exact IAT-bound guest view child_redist_jump maps) whether the implementation
is safe to call as NT code with NO turn:

  pure_reg   - leaf, no calls at all, no rip-relative data, no fs:/gs: (TLS), and every memory
               operand's base/index register is provably caller-provided (incoming rcx/rdx/r8/r9,
               registers moved/lea'd from them) or the stack (rsp/rbp). Touches only caller memory:
               the NT body needs NOTHING from the image (not even the mapping).
  pure_const - as pure_reg plus rip-relative READS that resolve into read-only image sections
               (constant compares like comiss xmm0,[rip-.rdata]); the NT body reads those guest
               bytes raw, so the fast path additionally requires the image to be mapped
               (se64_nt_redist_lookup64 declines until a region scan confirms it).
  impure     - anything else: calls (imports or intra-image callees), writes/reads of writable
               image data or IAT slots, TLS, privileged/blacklisted instructions, absolute
               addresses, unreachable code or unprovable provenance. Impure entries stay
               turn-bound (dispatch: child_redist_jump -> Tier-0 under the turn).

Provenance is a conservative per-block dataflow (union merge; anything not provably ARG/STACK
is UNKNOWN), exactly the Win64 import contract level: writing through a caller-passed pointer
is the caller's memory by contract - the turn policy protects process state the callee owns.

Any call makes the entry impure: intra-image callees are not analysed transitively (fail
closed; every hot d3dx math entry is a leaf, the entries that call anything call imports).

Read-only tool: reads the pinned private DLLs, writes a TSV/JSON verdict table. No game bytes
in the outputs (addresses and instruction counts only).
"""
import argparse
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from redist64 import REDIST  # noqa: E402  (pins: sha256/base/thunks - the only inputs)

ARG_REGS = ('rcx', 'rdx', 'r8', 'r9')
STACK_REGS = ('rsp', 'rbp')
BLACKLIST = re.compile(r'^(int3?|into|syscall|sysenter|hlt|ud2|cpuid|rdtsc|rdtscp|rdmsr|wrmsr|'
                       r'in|out|cli|sti|hlt|lock\s|xabort|xbegin|xend|prefetchw|monitor|mwait|'
                       r'sgdt|sidt|sldt|str|lgdt|lidt|lldt|ltr|cli)$')
GPR64 = {'rax', 'rbx', 'rcx', 'rdx', 'rsi', 'rdi', 'rbp', 'rsp', 'r8', 'r9', 'r10', 'r11', 'r12',
         'r13', 'r14', 'r15'}
GPR_MAP = {r[:3] if not r[0].isdigit() else r: r for r in GPR64}
for _r in list(GPR64):
    GPR_MAP.setdefault(_r, _r)


def _canon(reg):
    reg = reg.strip().lstrip('{').rstrip('}')
    if reg in GPR64:
        return reg
    return GPR_MAP.get(reg[:3] if reg[:3].isalpha() and not reg[0].isdigit() else reg, None) or reg


class PurityReport:
    def __init__(self, verdict, insns, needs_const, reasons, callees, blocks):
        self.verdict, self.insns, self.needs_const = verdict, insns, needs_const
        self.reasons, self.callees, self.blocks = reasons, callees, blocks


def _readonly_ranges(pe):
    out = []
    for s in pe.sections:
        if not (s.Characteristics & 0x80000000):  # IMAGE_SCN_MEM_WRITE
            out.append((s.VirtualAddress, s.VirtualAddress + max(s.Misc_VirtualSize, s.SizeOfRawData)))
    return out


def _writable_ranges(pe):
    out = []
    for s in pe.sections:
        if s.Characteristics & 0x80000000:
            out.append((s.VirtualAddress, s.VirtualAddress + max(s.Misc_VirtualSize, s.SizeOfRawData)))
    return out


def _hit(ranges, rva):
    return any(lo <= rva < hi for lo, hi in ranges)


def analyse(view, spec, start, bound):
    """CFG + provenance dataflow over [start, bound). Returns PurityReport."""
    import capstone
    from capstone import Cs, CS_ARCH_X86, CS_MODE_64, CS_OP_IMM, CS_OP_REG, CS_OP_MEM
    from capstone import x86
    cs = Cs(CS_ARCH_X86, CS_MODE_64)
    cs.detail = True
    base = spec['image_base']
    ro = _readonly_ranges(view.pe)
    wr = _writable_ranges(view.pe)
    iat = []
    for d in getattr(view.pe, 'DIRECTORY_ENTRY_IMPORT', []):
        iat += [(i.address - base, i.address - base + 8) for i in d.imports]
    reasons, callees, needs_const = [], [], False
    text_start, text_end = spec['executable_ranges'][0]

    if bound is None or bound <= start:
        return PurityReport('impure', 0, False, ['no bound for impl root'], [], 0)
    code = bytes(view.data[start - base: bound - base]) if hasattr(view, 'data') \
        else bytes(view.pe.get_data(start - base, bound - start))
    insns = {}
    i = 0
    while i < len(code):
        ins = next(cs.disasm(code[i:], start + i), None)
        if ins is None:
            break  # undecodable tail; a reach into it is recorded as a reason below
        insns[ins.address] = ins
        i += ins.size if ins.size else 1
    if start not in insns:
        return PurityReport('impure', 0, False, ['impl root undecodable'], [], 0)

    # reachable set: intra-function control flow only; every other exit is a reason
    reach = set()
    work = [start]
    while work:
        a = work.pop()
        if a in reach:
            continue
        if a not in insns:
            reasons.append('control flow to %#x (undecodable/out of bound)' % a)
            continue
        reach.add(a)
        ins = insns[a]
        m = ins.mnemonic
        if m == 'call':
            t = ins.operands[0]
            if t.type == CS_OP_IMM:
                callees.append(t.imm)
                reasons.append('call at %#x -> %#x' % (a, t.imm))
            else:
                reasons.append('%s call at %#x' % ('register' if t.type == CS_OP_REG else 'indirect', a))
            work.append(a + ins.size)
            continue  # the fall-through is still walked: termination is judged on the whole body
        if m in ('jmp',) or m.startswith('j'):
            t = ins.operands[0]
            if t.type == CS_OP_IMM:
                if start <= t.imm < bound:
                    work.append(t.imm)
                else:
                    reasons.append('%s out of function at %#x -> %#x' % (m, a, t.imm))
            elif m == 'jmp':
                reasons.append('indirect tail-jump at %#x' % a)
            else:
                reasons.append('indirect conditional jump at %#x' % a)
            if m == 'jmp':
                continue
        if m in ('ret', 'iret', 'retf', 'iretq'):
            continue  # path terminates; never walk into the inter-function padding
        if a + ins.size in insns or (a + ins.size - start) < len(code):
            if ins.address + ins.size < bound:
                work.append(ins.address + ins.size)
    terminated = any(insns[a].mnemonic == 'ret' for a in reach)

    # provenance dataflow (union merge; prov in ARG/STACK/CONST/UNKNOWN)
    entry = {r: 'UNKNOWN' for r in GPR64}
    entry.update({r: 'ARG' for r in ARG_REGS})
    entry['rsp'] = entry['rbp'] = 'STACK'
    states = {}
    for _round in range(64):
        changed = False
        for a in sorted(reach):
            ins = insns[a]
            st = states.setdefault(a, dict(entry))
            new = dict(st)
            _step(ins, new)
            m = ins.mnemonic
            succs = []
            if m != 'ret' and m != 'jmp' and m != 'iret':
                if ins.address + ins.size < bound:
                    succs.append(ins.address + ins.size)
            if m == 'jmp' or m.startswith('j'):
                t = ins.operands[0]
                if t.type == CS_OP_IMM and start <= t.imm < bound:
                    succs.append(t.imm)
            for s in succs:
                sst = states.get(s)
                if sst is None:
                    states[s] = dict(new)
                    changed = True
                else:
                    for r in GPR64:
                        if sst[r] != new[r] and sst[r] != 'UNKNOWN':
                            sst[r] = 'UNKNOWN'
                            changed = True
            if any(new[r] != st[r] for r in GPR64):
                states[a] = new
                changed = True
        if not changed:
            break

    # per-instruction memory / segment / blacklist checks with the block's own state
    for a in sorted(reach):
        ins = insns[a]
        st = states.get(a) or entry
        if BLACKLIST.match(ins.mnemonic):
            reasons.append('%s at %#x' % (ins.mnemonic, a))
            continue
        if ins.mnemonic == 'call':
            continue  # recorded above
        for op in ins.operands:
            if op.type != CS_OP_MEM:
                continue
            mm = op.mem
            if mm.segment in (x86.X86_REG_FS, x86.X86_REG_GS):
                reasons.append('TLS segment access at %#x' % a)
            elif mm.base == x86.X86_REG_RIP:
                rva = ins.address + ins.size + mm.disp - base
                if _hit(wr, rva):
                    reasons.append('writable image data at %#x -> rva %#x' % (a, rva))
                elif any(lo <= rva < hi for lo, hi in iat):
                    reasons.append('IAT slot data access at %#x -> rva %#x' % (a, rva))
                elif _hit(ro, rva):
                    needs_const = True  # constant from a read-only section: allowed, needs mapping
                else:
                    reasons.append('rip-relative access outside sections at %#x -> rva %#x' % (a, rva))
            else:
                for regid, kind in ((mm.base, 'base'), (mm.index, 'index')):
                    if regid == 0:
                        continue
                    name = ins.reg_name(regid)
                    pv = st.get(_canon(name), 'UNKNOWN')
                    if pv not in ('ARG', 'STACK'):
                        reasons.append('memory %s register %s provenance %s at %#x (%s %s)'
                                       % (kind, name, pv, a, ins.mnemonic, ins.op_str))
    verdict = 'impure' if reasons or not terminated or callees else ('pure_const' if needs_const else 'pure_reg')
    return PurityReport(verdict, len(reach), needs_const, reasons, callees, len(reach))


def _step(ins, prov):
    """Conservative register-provenance transfer for one x86-64 instruction."""
    from capstone import CS_OP_REG, CS_OP_IMM
    ops = ins.operands
    m = ins.mnemonic

    def dst():
        if ops and ops[0].type == CS_OP_REG:
            return _canon(ins.reg_name(ops[0].reg))
        return None

    if m == 'push':
        return
    if m == 'pop':
        return
    if m == 'leave':
        return
    if m in ('mov', 'vmovd', 'vmovq') and len(ops) == 2 and ops[0].type == CS_OP_REG \
            and ops[1].type == CS_OP_REG:
        d, s = _canon(ins.reg_name(ops[0].reg)), _canon(ins.reg_name(ops[1].reg))
        if d in prov:
            prov[d] = prov.get(s, 'UNKNOWN')
        return
    if m == 'lea' and ops[0].type == CS_OP_REG:
        d = _canon(ins.reg_name(ops[0].reg))
        mem = ops[1].mem
        p = prov.get(_canon(ins.reg_name(mem.base)), 'UNKNOWN') if mem.base else None
        if d in prov:
            if p in ('ARG', 'STACK'):
                prov[d] = p
            elif mem.base == 0 and not mem.index:
                prov[d] = 'CONST'  # lea rX, [absolute]
            else:
                prov[d] = 'UNKNOWN'
        return
    if m == 'xor' and len(ops) == 2 and ops[0].type == CS_OP_REG and ops[1].type == CS_OP_REG \
            and ops[0].reg == ops[1].reg:
        d = _canon(ins.reg_name(ops[0].reg))
        if d in prov:
            prov[d] = 'CONST'
        return
    if m in ('add', 'sub') and len(ops) == 2 and ops[0].type == CS_OP_REG \
            and ops[1].type == CS_OP_IMM:
        d = _canon(ins.reg_name(ops[0].reg))
        if d in prov and prov[d] in ('ARG', 'STACK', 'CONST'):
            return  # pointer +/- immediate keeps the class
        return
    if m == 'xchg' and len(ops) == 2:
        for op in ops[:2]:
            c = _canon(ins.reg_name(op.reg)) if op.type == CS_OP_REG else None
            if c in prov:
                prov[c] = 'UNKNOWN'
        return
    d = dst()
    if d is None or m in ('cmp', 'test', 'bt', 'nop'):
        return
    if d in prov and prov[d] != 'STACK':
        prov[d] = 'UNKNOWN'
    return


def bound_of(view, spec, impl):
    """Same boundary law as native_tier64.build_function: pdata end, else the next pdata start."""
    import bisect
    ends = {a: b for a, b, _u in view.unwind_ranges()}
    starts = sorted(ends)
    if impl in ends:
        return ends[impl]
    k = bisect.bisect_right(starts, impl)
    if k > 0 and ends[starts[k - 1]] > impl:
        return None  # inside another function's fragment: refuse
    if k < len(starts):
        return starts[k]
    return None


def analyse_all(spec, view):
    rows = []
    for thunk, (impl, name) in sorted(spec['thunks'].items()):
        b = bound_of(view, spec, impl)
        if b is None:
            rows.append({'name': name, 'thunk': hex(thunk), 'impl': hex(impl), 'verdict': 'impure',
                         'insns': 0, 'needs_const': False, 'reasons': ['no bound for impl root'],
                         'callees': []})
            continue
        rep = analyse(view, spec, impl, b)
        rows.append({'name': name, 'thunk': hex(thunk), 'impl': hex(impl), 'verdict': rep.verdict,
                     'insns': rep.insns, 'needs_const': rep.needs_const,
                     'reasons': rep.reasons[:8], 'callees': [hex(c) for c in rep.callees[:8]]})
    return rows


def main(argv=None):
    import argparse as _ap
    ap = _ap.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('image', help='redist DLL file (must match a redist64.py pin)')
    ap.add_argument('--tsv', default=None, help='write the verdict table here')
    ap.add_argument('--json', default=None, help='write the verdict table here')
    a = ap.parse_args(argv)
    import hashlib
    from pe64 import Image
    im = Image(a.image)
    spec = next((s for s in REDIST if im.sha256 == s['sha256']), None)
    if spec is None:
        print('redist_purity64: %s is not a pinned redist image' % a.image, file=sys.stderr)
        return 1
    # the IAT-bound guest view (identical law to native_tier64 --extra-image)
    from redist64 import mapped_image
    class _View:
        pass
    v = _View()
    v.pe = im.pe
    v.base = im.base
    v.unwind_ranges = im.unwind_ranges
    v.data, _bindings = mapped_image(spec, im)
    rows = analyse_all(spec, v)
    hdr = ['name', 'thunk', 'impl', 'verdict', 'insns', 'needs_const', 'reasons', 'callees']
    lines = ['\t'.join(hdr)]
    for r in rows:
        lines.append('\t'.join([r['name'], r['thunk'], r['impl'], r['verdict'], str(r['insns']),
                                str(int(r['needs_const'])), ';'.join(r['reasons']) or '-',
                                ';'.join(r['callees']) or '-']))
    text = '\n'.join(lines) + '\n'
    if a.tsv:
        Path(a.tsv).write_text(text)
    if a.json:
        Path(a.json).write_text(json.dumps({'image': spec['name'], 'rows': rows}, indent=1))
    sys.stdout.write(text)
    return 0


if __name__ == '__main__':
    sys.exit(main())
