#!/usr/bin/env python3
"""C4 static ARM64 shape metrics per body object (docs/SE64-HOTROOTS.md).

  hb_static64.py <bodies-dir> <obj-dir> <llvm-objdump> <llvm-nm> [roots...]

For every body_*.c in <bodies-dir> with a matching .o in <obj-dir>:
  gi          = guest instructions (case labels in the generated C)
  fast_gi     = guest instructions before the first slow-path label (E_*/F_*)
  fast_calls  = outlined helper calls (se_*( / sl_*( in the fast-chain C text) per fast_gi
  text        = .text bytes of the object
  insns       = disassembled instructions inside the se_f_* symbol range
  calls       = bl/blr instructions in that range (per gi)
"""
import os, re, subprocess, sys

def main():
    bodies, objd, od, nm = sys.argv[1:5]
    roots = sys.argv[5:]
    files = [f for f in sorted(os.listdir(bodies)) if f.startswith('body_') and f.endswith('.c')]
    if roots:
        want = {'body_%016x.c' % int(r, 16) for r in roots}
        files = [f for f in files if f in want]
    print('body\tgi\tfast_gi\tfast_calls\ttext\tinsns\tcalls')
    tot = [0]*7
    for f in files:
        src = open(os.path.join(bodies, f), errors='replace').read()
        gi = len(re.findall(r'case UINT64_C\(0x[0-9a-f]+\)', src))
        m = re.search(r'\n(?:E|F)_[0-9a-f]+:', src)
        fast = src[:m.start()] if m else src
        fgi = len(re.findall(r'case UINT64_C\(0x[0-9a-f]+\)', fast))
        fcalls = len(re.findall(r'\b(?:se|sl)_[a-z0-9_]+(?= *\()', fast))
        o = os.path.join(objd, f[:-2] + '.o')
        if not os.path.exists(o) or gi == 0:
            continue
        sz = subprocess.run([nm, '-S', '--defined-only', o], capture_output=True, text=True).stdout
        text = 0; lo = 1<<62; hi = 0
        for line in sz.splitlines():
            p = line.split()
            if len(p) >= 4 and p[2] in ('t', 'T') and p[3].startswith('se_f_'):
                text += int(p[1], 16); lo = min(lo, int(p[0], 16)); hi = max(hi, int(p[0], 16) + int(p[1], 16))
        if hi <= lo:
            continue
        dis = subprocess.run([od, '-d', '--no-show-raw-insn', o], capture_output=True, text=True).stdout
        insns = calls = 0
        inr = False
        for line in dis.splitlines():
            mm = re.match(r'^[0-9a-f]+ <(.+)>:$', line)
            if mm:
                inr = mm.group(1).startswith('se_f_')
                continue
            if inr and re.match(r'^\s+[0-9a-f]+:', line):
                insns += 1
                if '\tbl' in line:
                    calls += 1
        row = [gi, fgi, fcalls, text, insns, calls]
        print('%s\t%s' % (f[5:21], '\t'.join(str(x) for x in row)))
        for i, x in enumerate([gi, fgi, fcalls, text, insns, calls]):
            tot[i] += x
    print('TOTAL\t%s\tinsns/gi=%.1f\tfast_calls/gi=%.1f\ttext/gi=%.0f\tcalls/gi=%.2f' %
          ('\t'.join(str(x) for x in tot), tot[4]/tot[0], tot[2]/max(tot[1],1), tot[3]/tot[0], tot[5]/tot[0]))

if __name__ == '__main__':
    main()
