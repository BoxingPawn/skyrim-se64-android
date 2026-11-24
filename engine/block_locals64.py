#!/usr/bin/env python3
"""NOSTEP profile: guest GPRs and arithmetic flags in C locals inside proven blocks.

Derives block_locals64.h from runtime.h: every helper in LOCAL_HELPERS is cloned
verbatim with `SeCpu *c` replaced by `SeLoc *c` (the clone only reads/writes
r[], flags, defined_flags, which SeLoc mirrors) and its name prefixed sl_.
Run without arguments to (re)write the header; --check verifies it is in sync."""
import re, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
# Pure register/flag helpers (touch only c->r[], c->flags, c->defined_flags).
LOCAL_HELPERS = ('se_reg', 'se_put', 'se_add', 'se_sub', 'se_carry', 'se_logic', 'se_incdec',
                 'se_shift', 'se_rotate', 'se_cond', 'se_imul')
# Helpers that stay on SeCpu for memory/error/MXCSR but also touch flags: wrapped with scratch flags.
FLAG_WRAPPED = {'se_comiss': 'uint32_t', 'se_ucomiss': 'uint32_t', 'se_comisd': 'uint64_t', 'se_ucomisd': 'uint64_t'}


def _extract(runtime, name):
    m = re.search(r'static inline [^\n{;]*\b' + name + r'\(\s*SeCpu\s*\*\s*c\b[^\n{;]*\{', runtime)
    if not m:
        raise ValueError('helper not found: ' + name)
    depth, i = 0, m.end() - 1
    while True:
        ch = runtime[i]
        depth += ch == '{'
        depth -= ch == '}'
        i += 1
        if depth == 0:
            return runtime[m.start():i]


def locals_header64(runtime):
    out = ['/* Derived from runtime.h by block_locals64.py; do not edit. */',
           '#ifndef SE64_BLOCK_LOCALS64_H', '#define SE64_BLOCK_LOCALS64_H',
           '#include "runtime.h"', '#include "block_play64.h"',
           '/* Register/flag image kept in C locals while a proven block runs. The address of an',
           ' * SeLoc never escapes a body, so the compiler keeps every field in a machine register. */',
           'typedef struct { uint64_t r[16]; uint64_t flags, defined_flags; } SeLoc;']
    bodies = []
    for name in LOCAL_HELPERS:
        text = _extract(runtime, name)
        text = re.sub(r'SeCpu\s*\*\s*c\b', 'SeLoc *c', text, count=1)
        text = re.sub(r'\b(' + '|'.join(LOCAL_HELPERS) + r')\(', lambda m: 'sl_' + m.group(1)[3:] + '(', text)
        bodies.append(text.replace('static inline ', 'static inline __attribute__((always_inline)) ', 1))
    out += bodies  # LOCAL_HELPERS lists callees (add/sub) before callers (incdec)
    out.append('''/* Step budget ("fuel"). Same predicate as se_play_enter64 -- no pending error, steps <= step_limit, no
 * instruction trace/memory observer, scheduler hook is the known dispatcher and the cooperative turn would neither
 * yield nor stop -- but evaluated once for a whole chain of blocks: *fuel receives the number of guest steps that may
 * still run before ANY of those conditions could change (min of step_limit-steps, steps until next_yield-1, CAP) after
 * charging this block's `count`. Blocks then only test `count<=fuel` and add to a local step counter that is written back
 * to c->steps at every chain exit, fault pad and spill. Returns 0 (slow legacy boundary) when the block does not fit. */
#ifndef SE_LOC_FUEL_CAP64
#define SE_LOC_FUEL_CAP64 4096u
#endif
static inline __attribute__((always_inline)) int se_loc_enter64(SeCpu*c,uint64_t count,SeShadowPlatform64*s,uint64_t*fuel){
    if(SE_PLAY_MODE_OFF64()||__builtin_expect(c->error,0)||c->steps>c->step_limit)goto slow;
    uint64_t f=c->step_limit-c->steps;
    if(s&&(s->trace||s->observer))goto slow;
    if(c->safepoint){
        if(c->safepoint!=se_execution_safepoint_dispatch64)goto slow;
        SeExecutionTurn*t=(SeExecutionTurn*)c->execution_context;
        if(!t)goto slow;
        if(!t->parallel){
            if(!(t->held&&t->quantum&&t->next_yield>c->steps))goto slow;
            uint64_t y=t->next_yield-c->steps-1;
            if(y<f)f=y;
        }
    }
    if(f>SE_LOC_FUEL_CAP64)f=SE_LOC_FUEL_CAP64;
    if(count>f)goto slow;
    *fuel=f-count;
    SE_PLAY_STAT_FAST64(count);
    return 1;
slow:
    SE_PLAY_STAT_SLOW64();
    return 0;
}''')
    for name, ty in FLAG_WRAPPED.items():
        out.append('static inline __attribute__((always_inline)) int sl_%s(SeLoc *l,SeCpu *c,%s a,%s b){'
                   'c->flags=l->flags;c->defined_flags=l->defined_flags;int rc=%s(c,a,b);'
                   'l->flags=c->flags;l->defined_flags=c->defined_flags;return rc;}' % (name[3:], ty, ty, name))
    out.append('#endif')
    return '\n'.join(out) + '\n'


if __name__ == '__main__':
    runtime = (HERE / 'runtime.h').read_text()
    text = locals_header64(runtime)
    target = HERE / 'block_locals64.h'
    if '--check' in sys.argv:
        sys.exit(0 if target.read_text() == text else 1)
    target.write_text(text)


# ---------------------------------------------------------------------------------------------
# Generator (called from lift.Function.emit(block_locals=...)); no game bytes, text-to-text on the
# canonical lifted statements.
_SUBST = re.compile(r'\bse_(reg|put|add|sub|carry|logic|incdec|shift|rotate|cond|imul)\(c,')
_WRAP = re.compile(r'\bse_(comiss|ucomiss|comisd|ucomisd)\(c,')
# Helpers that keep `c` for memory/error/MXCSR and neither read nor write r[]/flags/defined_flags.
_C_OK = ('se_load', 'se_store', 'se_vload', 'se_vstore', 'se_ptr', 'se_atomic', 'se_atomic_delta32',
         'se_fp_scalar', 'se_divss', 'se_minmaxss', 'se_minmaxps64', 'se_cmpps64', 'se_fence')
_C_OK_RE = re.compile(r'\b(?:' + '|'.join(_C_OK) + r')\(c,')
_WRAP_OK_RE = re.compile(r'\bsl_(?:comiss|ucomiss|comisd|ucomisd)\(&L,c,')


def local_text(text):
    """Rewrite one canonical statement to operate on the SeLoc `L`, or None if it still needs SeCpu state."""
    t = _SUBST.sub(lambda m: 'sl_' + m.group(1) + '(&L,', text)
    t = _WRAP.sub(lambda m: 'sl_' + m.group(1) + '(&L,c,', t)
    t = t.replace('c->defined_flags', 'L.defined_flags').replace('c->flags', 'L.flags')
    t = re.sub(r'\bc->r\[', 'L.r[', t)
    rest = _WRAP_OK_RE.sub('', _C_OK_RE.sub('', t))
    rest = re.sub(r'\bc->(?:error|xmm|mxcsr)\b', '', rest)
    if re.search(r'\bc\b', rest):
        return None
    return t


def _usage(texts):
    body = '\n'.join(texts)
    read, write = set(), set()
    for m in re.finditer(r'\bsl_(reg|put)\(&L,(\d+),', body):
        read.add(int(m.group(2)))
        if m.group(1) == 'put':
            write.add(int(m.group(2)))
    for m in re.finditer(r'\bL\.r\[(\d+)\]', body):
        read.add(int(m.group(1)))
        write.add(int(m.group(1)))  # conservative: any direct access may be a write
    flags = bool(re.search(r'\bL\.(?:flags|defined_flags)\b|\bsl_(?:add|sub|carry|logic|incdec|shift|rotate|cond|imul|comiss|ucomiss|comisd|ucomisd)\(', body))
    return sorted(read | write), sorted(write), flags


def emit_locals64(fn, multi_entry=False, min_block=1):
    from capstone import x86
    from lift import Unsupported, constant, CONDS
    if not fn.prefix_stops.issubset(fn.instructions):
        raise Unsupported('prefix boundary is not an instruction')
    pcs = set(fn.instructions)
    text, klass, ltext = {}, {}, {}
    for pc, ins in fn.instructions.items():
        if pc in fn.untranslated or pc in fn.prefix_stops:
            klass[pc] = None
            continue
        text[pc] = fn.statement(ins)
        klass[pc] = fn.play_class(ins, text[pc])
    branch = {}   # pc -> ('jmp'|'jcc', target, cond)
    for pc, ins in fn.instructions.items():
        if pc in fn.untranslated or pc in fn.prefix_stops:
            continue
        n = ins.mnemonic.lower()
        n = n[4:] if n.startswith('bnd ') else n
        if ins.operands and ins.operands[0].type == x86.X86_OP_IMM and ins.operands[0].imm in pcs:
            from lift import CONDS as _C
            if n == 'jmp' and ins.operands[0].imm not in fn.tails:
                branch[pc] = ('jmp', ins.operands[0].imm, None)
            elif n.startswith('j') and n[1:] in _C and ins.operands[0].imm not in fn.tails:
                branch[pc] = ('jcc', ins.operands[0].imm, _C[n[1:]])
    for pc in text:
        if klass[pc] in ('pure', 'mem'):
            t = local_text(text[pc])
            if t is not None:
                ltext[pc] = (klass[pc], t)

    def ends(pc, ins):
        n = ins.mnemonic.lower()
        toks = n.split()
        return (pc not in ltext or pc in fn.untranslated or pc in fn.prefix_stops
                or any(t in ('call', 'ret', 'int3', 'ud2', 'syscall', 'sysenter', 'cpuid', 'xgetbv') or t.startswith(('j', 'loop', 'rep')) for t in toks)
                or n in ('movsb', 'movsw', 'movsd', 'movsq', 'stosb', 'stosw', 'stosd', 'stosq', 'lodsb', 'lodsw', 'lodsd', 'lodsq',
                         'scasb', 'scasw', 'scasd', 'scasq', 'cmpsb', 'cmpsw', 'cmpsd', 'cmpsq'))
    leaders = {fn.address}
    for pc, ins in fn.instructions.items():
        nxt = pc + ins.size
        if pc in fn.untranslated or pc in fn.prefix_stops:
            leaders.add(pc)
        if ends(pc, ins) and nxt in pcs:
            leaders.add(nxt)
        if pc in branch:
            leaders.add(branch[pc][1])
        elif any(t.startswith(('j', 'loop')) for t in ins.mnemonic.lower().split()) and ins.operands and ins.operands[0].type == x86.X86_OP_IMM:
            if ins.operands[0].imm in pcs:
                leaders.add(ins.operands[0].imm)
        for target in fn.local_indirect_targets.get(pc, ()):
            if target in pcs:
                leaders.add(target)
    blocks = {}   # leader -> walk
    for start in sorted(leaders):
        if start not in pcs:
            continue
        walk, pc = [], start
        while pc in pcs:
            ins = fn.instructions[pc]
            walk.append(pc)
            nxt = pc + ins.size
            if ends(pc, ins) or nxt not in pcs or nxt in leaders:
                break
            pc = nxt
        blocks[start] = walk
    fast = {s for s, w in blocks.items() if s not in fn.untranslated and s not in fn.prefix_stops and len(w) >= min_block}

    from collections import Counter
    stats = fn.locals_stats = dict(instructions=len(pcs), local=0, branch=0, legacy_final=0, fast_blocks=len(fast), blocks=len(blocks),
                                   legacy_final_mnemonics=Counter(), fast_block_sizes=Counter())
    for start in fast:
        stats['fast_block_sizes'][len(blocks[start])] += 1
        for pc in blocks[start]:
            if pc in branch and pc == blocks[start][-1]:
                stats['branch'] += 1
            elif pc in ltext:
                stats['local'] += 1
            else:
                stats['legacy_final'] += 1
                stats['legacy_final_mnemonics'][fn.instructions[pc].mnemonic] += 1
    LOAD, SPILL = '@@LOAD@@', '@@SPILL@@'
    lines = [f'int {fn.name}(SeCpu *c) {{', 'uint64_t a,b,t; uint8_t va[16],vb[16];', 'SeLoc L; uint64_t fuel=0,ls=0;']
    if multi_entry:
        lines.append('switch(c->rip){')
        lines.extend(f'case {constant(pc)}:goto L_{pc:x};' for pc in sorted(fn.instructions))
        lines += ['default:return c->error=SE_TARGET;', '}']
    else:
        lines.append(f'goto L_{fn.address:x};')
    used = []
    # ---- slow chain: the verbatim legacy boundary and statement, plus a re-entry check at every fast leader.
    for pc, ins in sorted(fn.instructions.items()):
        lines.append(f'L_{pc:x}:')
        if pc in fn.prefix_stops:
            lines += [f'c->rip={constant(pc)};', 'if(c->error)return c->error;',
                      'return c->error=SE_TARGET; /* explicit pre-instruction prefix boundary */']
            continue
        if pc in fast:
            lines.append(f'if(se_loc_enter64(c,{len(blocks[pc])},se_shadow_platform64(c),&fuel)){{ls=c->steps+{len(blocks[pc])};{LOAD}goto F_{pc:x};}}')
            lines.append(f'LN_{pc:x}:')
        lines += [f'c->rip={constant(pc)};', f'se_instruction_observe64(c,{constant(pc)});', 'if(se_step(c))return c->error;',
                  'return c->error=SE_TARGET; /* untranslated instruction */' if pc in fn.untranslated else text[pc]]
        if pc not in fn.untranslated and ins.mnemonic not in ('ret', 'bnd ret', 'repz ret', 'jmp', 'int3', 'ud2'):
            lines.append(f'goto L_{pc + ins.size:x};')
    # ---- fast chain
    pads = []
    for start in sorted(blocks):
        walk = blocks[start]
        if start in fast:
            lines.append(f'E_{start:x}:')
            lines.append(f'if(__builtin_expect({len(walk)}>fuel,0)){{{SPILL}goto L_{start:x};}}')
            lines.append(f'fuel-={len(walk)};ls+={len(walk)};')
            lines.append(f'F_{start:x}:')
        else:
            lines += [f'E_{start:x}:', f'{SPILL}goto L_{start:x};']
            continue
        n = len(walk)
        for k, pc in enumerate(walk):
            ins = fn.instructions[pc]
            nxt = pc + ins.size
            rem = n - 1 - k
            if pc in branch and k == n - 1:
                kind, target, cond = branch[pc]
                if kind == 'jmp':
                    lines.append(f'goto E_{target:x};')
                else:
                    lines.append(f'if(sl_cond(&L,{cond}))goto E_{target:x};')
                    lines.append(f'goto E_{nxt:x};')
                continue
            if pc in ltext:
                cls, body = ltext[pc]
                if cls == 'pure':
                    body = body.replace('if(c->error)return c->error;', '')
                else:
                    body = body.replace('return c->error=SE_ALIGNMENT;', f'{{c->error=SE_ALIGNMENT;goto PX_{pc:x};}}')
                    body = body.replace('return c->error=SE_MEMORY;', f'{{c->error=SE_MEMORY;goto PX_{pc:x};}}')
                    body = body.replace('return c->error;', f'goto PX_{pc:x};')
                used.append(body)
                lines.append(body)
                if cls == 'mem':
                    lines.append(f'if(__builtin_expect(c->error,0))goto PF_{pc:x};')
                    pads.append(f'PF_{pc:x}:c->rip={constant(nxt)};ls-={rem};goto SR;')
                    pads.append(f'PX_{pc:x}:c->rip={constant(pc)};ls-={rem};goto SR;')
                if k == n - 1:
                    lines.append(f'goto E_{nxt:x};')
                continue
            # Legacy final instruction on SeCpu: spill, publish RIP, run the canonical statement.
            assert k == n - 1, (hex(pc), 'non-local instruction inside a block')
            lines += [SPILL, f'c->rip={constant(pc)};', text[pc]]
            if ins.mnemonic not in ('ret', 'bnd ret', 'repz ret', 'jmp', 'int3', 'ud2'):
                lines.append(f'goto L_{nxt:x};')
    lines += pads
    lines += ['SR:', SPILL, 'return c->error;', '}']
    out = '\n'.join(lines)
    regs, written, flags = _usage(used)
    # branch conditions read flags too
    if any(k == 'jcc' for k, _, _ in branch.values()):
        flags = True
    load = ''.join(f'L.r[{i}]=c->r[{i}];' for i in regs) + ('L.flags=c->flags;L.defined_flags=c->defined_flags;' if flags else '')
    spill = 'c->steps=ls;' + ''.join(f'c->r[{i}]=L.r[{i}];' for i in written) + ('c->flags=L.flags;c->defined_flags=L.defined_flags;' if flags else '')
    return out.replace(LOAD, load).replace(SPILL, spill)
