#!/usr/bin/env python3
"""CODEGEN10: derive play-profile bodies from an accepted legacy translated.c (text -> text).

Each legacy function is parsed back into (pc, statement) records, the instructions are
decoded from the pinned image (mnemonic/size/branch target only; statements are used
VERBATIM), and Function.emit_play lays out the play version. A self-check re-renders the
legacy text from the parsed records and requires byte equality with the input, so the
parser cannot silently drop or reorder anything. Functions that do not round-trip stay legacy."""
import argparse, re, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from lift import Function, constant
from pe64 import Image

LABEL = re.compile(r'^L_([0-9a-f]+):$')
HEAD = re.compile(r'^int (se_f_[0-9a-f]+)\(SeCpu \*c\) \{$')

def parse(text):
    """-> (name, address, [(pc, statement_lines, has_goto, rip_line, step_line)]) or None"""
    lines = text.split('\n')
    if not lines or not HEAD.match(lines[0]) or lines[-1] != '}' or lines[1] != 'uint64_t a,b,t; uint8_t va[16],vb[16];':
        return None
    name = HEAD.match(lines[0]).group(1)
    m = re.match(r'^goto L_([0-9a-f]+);$', lines[2])
    if not m: return None
    addr = int(m.group(1), 16)
    recs = []; i = 3; end = len(lines) - 1
    while i < end:
        m = LABEL.match(lines[i])
        if not m: return None
        pc = int(m.group(1), 16); i += 1
        j = i
        while j < end and not LABEL.match(lines[j]): j += 1
        recs.append((pc, lines[i:j]))
        i = j
    return name, addr, recs

class FromText(Function):
    def __init__(self, image, name, addr, recs):
        self.address = addr; assert name == f"se_f_{addr:x}"
        self.instructions = {}; self.untranslated = {}; self.prefix_stops = set()
        self.local_indirect_targets = {}; self.calls = set(); self.tails = set(); self.indirect_calls = 0
        self._text = {}
        for pc, body in recs:
            self.instructions[pc] = image.decode(pc)
            self._text[pc] = body
    def statement(self, ins):
        return self._stmt[ins.address]

def legacy_render(f, recs):
    out = [f'int {f.name}(SeCpu *c) {{', 'uint64_t a,b,t; uint8_t va[16],vb[16];', f'goto L_{f.address:x};']
    for pc, body in recs:
        out.append(f'L_{pc:x}:'); out += body
    out.append('}')
    return '\n'.join(out)

def has_backedge(f):
    from capstone import x86
    for pc, ins in f.instructions.items():
        if ins.mnemonic.lower().replace('bnd ', '').startswith('j') and ins.operands and ins.operands[0].type == x86.X86_OP_IMM and ins.operands[0].imm <= pc and ins.operands[0].imm in f.instructions:
            return True
    return False

def convert(image, text, min_block=1, mode='play', only_loops=False):
    p = parse(text)
    if p is None: return None, 'unparsed'
    name, addr, recs = p
    f = FromText(image, name, addr, recs); f._stmt = {}
    for pc, body in recs:
        rip = f'c->rip={constant(pc)};'
        if len(body) < 3 or body[0] != rip: return None, 'rip-line'
        if body[1] == 'if(se_step(c))return c->error;':
            stmt_lines = body[2:]
        else:
            return None, 'step-line'
        ins = f.instructions[pc]
        if ins.mnemonic not in ('ret', 'bnd ret', 'repz ret', 'jmp', 'int3', 'ud2'):
            # emit() appends the fall-through goto after every other instruction
            if not stmt_lines or stmt_lines[-1] != f'goto L_{pc + ins.size:x};': return None, 'goto-mismatch'
            stmt_lines = stmt_lines[:-1]
        if len(stmt_lines) != 1: return None, 'multiline'
        s = stmt_lines[0]
        if 'untranslated instruction' in s or 'explicit pre-instruction prefix boundary' in s: return None, 'special'
        f._stmt[pc] = s
    # byte-exact round trip of the legacy layout
    again = []
    for pc, body in recs: again.append((pc, body))
    if legacy_render(f, recs) != text: return None, 'roundtrip'
    if only_loops and not has_backedge(f): return None, 'no-loop'
    try:
        if mode == 'locals':
            return f.emit(multi_entry=False, block_locals=min_block), 'ok'
        return f.emit_play(multi_entry=False, min_block=min_block), 'ok'
    except Exception as e:
        return None, 'emit:' + type(e).__name__

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('translated'); ap.add_argument('image'); ap.add_argument('output')
    ap.add_argument('--min-block', type=int, default=1); ap.add_argument('--only-loops', action='store_true', help='convert only functions that contain a backward branch (others stay legacy text)'); ap.add_argument('--locals', action='store_true', help='NOSTEP block-locals profile instead of block-play'); ap.add_argument('--limit', type=int, default=0)
    a = ap.parse_args()
    im = Image(a.image)
    src = Path(a.translated).read_text()
    head, body = src.split('\nint se_f_', 1)
    parts = ('int se_f_' + body).split('\nint se_f_')
    parts = [parts[0]] + ['int se_f_' + x for x in parts[1:]]
    out = [head.replace('#include "runtime.h"', '#include "runtime.h"\n#include "block_play64.h"' + ('\n#include "block_locals64.h"' if a.locals else ''), 1)]
    stats = {}
    for k, part in enumerate(parts):
        if a.limit and k >= a.limit: out.append(part.rstrip('\n')); continue
        t = part.rstrip('\n')
        r, why = convert(im, t, a.min_block, 'locals' if a.locals else 'play', a.only_loops)
        stats[why] = stats.get(why, 0) + 1
        out.append(r if r is not None else t)
    Path(a.output).write_text('\n'.join(out) + '\n')
    print(stats)

if __name__ == '__main__':
    main()
