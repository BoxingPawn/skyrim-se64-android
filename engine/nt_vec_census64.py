#!/usr/bin/env python3
"""R21 ntvec2 step 1: weighted census of the packed SSE ops that still run per lane / per
element / via a Tier-0 slow statement in the hot JobThread (Havok) code.

Focus (task R21 se64-glm-ntvec2): everything --vector-fp (ntfp1) did NOT cover:
  perm_bytes  shufps/pshufd/shufpd/unpck*/movlhps/movhlps/pshuflw/pshufhw/punpck*/psrldq/
              pshufb/pmovzx*/pmovsxdq/pack*  - emitted as constant-offset memcpy runs or
              byte/word lane loops (per-element C, no NEON)
  logic2x64   andps/andpd/andnps/orps/orpd/xorps/xorpd/pand/pandn/por/pxor - sn_vlogic,
              two 64-bit scalar ops (near-optimal; counted for reference)
  int_lane    padd*/psub*/pmull*/pcmpeq*/pcmpgt*/psll*/psrl*/psra* - unrolled per-lane
              se_setlane/se_lane blocks (2..16 lanes per op)
  movmsk      movmskps/movmskpd/pmovmskb - shift/or chains into a GPR
  slow_stmt   minps/maxps (se_minmaxps64), cmpps/cmpss (se_cmpps64), minsd/maxsd
              (se_minmaxsd64): NT publishes the whole register image, runs the helper on the
              real SeCpu and reloads
  table_rcp   rcpps/rsqrtps/rcpss/rsqrtss - Zen4 12-bit table lookups per lane (exact profile,
              task says keep)
  lane_fp     ntfp1 --vector-fp classes (counted for continuity)
  unlifted    instruction no lifter claims -> the containing function stays Tier-0

Method: walk direct `call rel32` edges from --roots (jobwork1 hot JobThread bodies + job
runner) up to --depth, disassemble every reached function's unwind extent, and classify every
SIMD/x87-ish instruction by PROBING the production lifter with the instruction's own bytes
(slot + ret, allow_untranslated) - the emitted statement text defines the class. NT
eligibility of each function is probed with the real lift.Function + native_tier64.analyse
(no jumps file: conservative; the full generator can only rescue switch cases).

--samples WEIGHT.tsv (jobwork1 watch profile) adds per-function dynamic weights (self_n,
stack_n) to the aggregate. --image-wide runs the op census over every unwind function
(mnemonics + lifter probe only, no eligibility walk). --scan-generated counts the emitted
shapes in generated NT unit files (post-unroll ground truth).

No game bytes are written out: counts, mnemonics and addresses only.
"""
from __future__ import annotations
import argparse, re, sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

# jobwork1 step-2 hot JobThread roots (28) - behavior update/generate/clip/spline/modifier +
# job runner + submit/wake helpers + BSHavok + the main-thread actors feeding them.
DEFAULT_ROOTS = """0x140c33d80 0x140ab3380 0x140ab48c0 0x140ab6b70 0x140ad00c4 0x140ad21f0
0x140b0dfb0 0x140b06400 0x140b0a000 0x1411f3530 0x140ba5710 0x140bb0320 0x140bb3e30
0x140bb4500 0x140cf9510 0x140cf9100 0x140cf8e90 0x140ec8000 0x140ec8a00 0x140ea0c70
0x14069d565 0x1406a5b85 0x1402f777b 0x1405487fe 0x14054c388 0x140fdfb90 0x140786ef0
0x140ab8590"""

# ---- emission class of a lifted statement text ------------------------------------------------
_SLOW = ('se_minmaxps64(', 'se_cmpps64(', 'se_minmaxsd64(')


def classify_statement(mn: str, text: str):
    """(class, detail) of the statement the production lifter emits for one instruction."""
    if any(s in text for s in _SLOW):
        return 'slow_stmt', mn
    if 'se_zen4_' in text:
        return 'table_rcp', mn
    if 'se_fp_scalar' in text:
        return 'lane_fp', mn
    if re.search(r'for\(unsigned j=0;j<16;\+\+j\)[^;]*\[j\]=\(uint8_t\)', text):
        return 'logic2x64', mn          # lift.py byte loop -> NT sn_vlogic (2x64-bit)
    if 'sn_vlogic' in text or 'se_vlogic' in text:
        return 'logic2x64', mn
    m = re.search(r'for\(unsigned j=0;j<(\d+);\+\+j\)', text)
    if m and 'se_setlane(' in text:
        lanes = int(m.group(1))
        w = re.search(r'se_setlane\((?:va|vb|c->xmm\[\d+\]),j,(\d+),', text)
        return 'int_lane', f'{mn}:{lanes}x{w.group(1) if w else "?"}'
    if re.search(r'for\(unsigned j=0;j<\d+;\+\+j\)\{int32_t s=', text) or \
       re.search(r'for\(unsigned j=0;j<\d+;\+\+j\)\{uint32_t x=', text):
        return 'int_lane', mn + ':sat'      # packuswb/packssdw/psrad>=32 shapes
    if re.search(r'>>31\)<<', text) and 'movmsk' in mn:
        return 'movmsk', mn
    if 'se_setlane(' in text or 'se_lane(' in text:
        # lane extract/insert without a loop: single-lane scalar op (minss/movss/pinsrw/...)
        return 'scalar_lane', mn
    if 'memcpy(' in text or 'se_vload(' in text or 'se_vstore(' in text or text.strip('; ') == '':
        return 'perm_bytes', mn
    return 'other', mn


def is_simd(ins):
    name = ins.mnemonic.lower().removeprefix('bnd ')
    if name.startswith('f') or name in ('ldmxcsr', 'stmxcsr') or name.startswith('xsave'):
        return True
    for op in ins.operands:
        if op.type == 1 and ins.reg_name(op.reg).startswith(('xmm', 'ymm', 'mm')):
            return True
    return False


class LifterProbe:
    """Probe the production lifter with an instruction's own bytes (slot + ret)."""

    def __init__(self):
        import lift
        import insn_oracle64
        self.lift = lift
        self.slot_base = 0x10000
        self.cache = {}
        self._mk = insn_oracle64.Image

    def probe(self, raw: bytes):
        key = raw.hex()
        hit = self.cache.get(key)
        if hit is not None:
            return hit
        im = self._mk(raw + b'\xc3' + b'\x90' * 16, self.slot_base)
        try:
            fn = self.lift.Function(im, self.slot_base, allow_untranslated=True)
            if fn.untranslated:
                out = ('unlifted', sorted(fn.untranslated.values())[0][:60])
            else:
                ins = im.decode(self.slot_base)
                out = classify_statement(ins.mnemonic, fn.statement(ins))
        except Exception as e:  # lifter refusal of any kind = the function stays Tier-0
            out = ('unlifted', str(e)[:60])
        self.cache[key] = out
        return out


def load_samples(path):
    """jobwork1 watch-profile TSV -> {fn: (self_n, stack_n)}."""
    w = {}
    for line in Path(path).read_text().splitlines():
        f = line.split('\t')
        if len(f) >= 4 and f[0].startswith('0x14'):
            try:
                w[int(f[0], 16)] = (float(f[2]), float(f[4]))
            except ValueError:
                pass
    return w


def hot_census(image_path, roots, depth, samples):
    from pe64 import Image
    import capstone.x86_const as x86
    import lift
    import native_tier64 as N
    im = Image(image_path)
    ends = {a: b for a, b, _u in im.unwind_ranges()}
    starts = sorted(ends)
    import bisect
    probe = LifterProbe()
    seen, queue, rows = {}, [(r, 0) for r in roots], []
    agg_ops, agg_cls = Counter(), Counter()
    wagg_ops = Counter()
    while queue:
        addr, d = queue.pop(0)
        if addr in seen or not im.executable(addr):
            continue
        seen[addr] = d
        end = ends.get(addr)
        if end is None or end <= addr or end - addr > 1 << 20:
            continue
        # --- NT eligibility (conservative: no jumps/switch data) ---
        status = 'NT'
        fn = None
        try:
            fn = lift.Function(im, addr, end, max_instructions=6000, max_span=1 << 20,
                               allow_calls=True, allow_tail=True, allow_indirect_calls=True,
                               allow_untranslated=True)
            if fn.untranslated:
                status = 'tier0_lift:' + sorted(fn.untranslated.values())[0][:30]
            else:
                N.analyse(fn)
        except Exception as e:
            status = 'tier0:' + str(e)[:40]
        counts = Counter()
        pc, calls = addr, 0
        while pc < end:
            try:
                ins = im.decode(pc)
            except Exception:
                break
            n = ins.mnemonic
            if n == 'call' and ins.operands and ins.operands[0].type == x86.X86_OP_IMM:
                t = ins.operands[0].imm
                if t not in seen and d < depth:
                    queue.append((t, d + 1))
                calls += 1
            if is_simd(ins):
                raw = bytes(ins.bytes)
                cls, detail = probe.probe(raw)
                counts[f'{cls}|{detail}'] += 1
                counts['cls:' + cls] += 1
            pc += ins.size
        wself, wstack = samples.get(addr, (0.0, 0.0))
        for k, v in counts.items():
            if k.startswith('cls:'):
                agg_cls[k[4:]] += v
            else:
                agg_ops[k] += v
                wagg_ops[k] += v * (wself if wself else 0.0)
        rows.append((addr, d, status, calls, counts, wself, wstack))
    return rows, agg_ops, agg_cls, wagg_ops


# ---- generated-source scan (post-unroll emitted shapes) ---------------------------------------
def scan_generated(files):
    """Count emitted shapes per generated NT unit (ground truth of today's emission)."""
    out = Counter()
    shapes = [
        # (name, regex) - one match == one op site (unrolled lane 0 blocks are unique per site)
        ('paddb', r'sn_setlane\(va,0,1,sn_lane\(va,0,1\)\+sn_lane\(vb,0,1\)\)'),
        ('psubb', r'sn_setlane\(va,0,1,sn_lane\(va,0,1\)-sn_lane\(vb,0,1\)\)'),
        ('paddw', r'sn_setlane\(va,0,2,\(sn_lane\(va,0,2\)\+sn_lane\(vb,0,2\)\)&'),
        ('psubw', r'sn_setlane\(va,0,2,\(sn_lane\(va,0,2\)-sn_lane\(vb,0,2\)\)&'),
        ('paddd', r'sn_setlane\(va,0,4,sn_lane\(va,0,4\)\+sn_lane\(vb,0,4\)\)'),
        ('psubd', r'sn_setlane\(va,0,4,sn_lane\(va,0,4\)-sn_lane\(vb,0,4\)\)'),
        ('paddq', r'sn_setlane\(va,0,8,sn_lane\(va,0,8\)\+sn_lane\(vb,0,8\)\)'),
        ('psubq', r'sn_setlane\(va,0,8,sn_lane\(va,0,8\)-sn_lane\(vb,0,8\)\)'),
        ('pmulld', r'\(int64_t\)\(int32_t\)\(uint32_t\)sn_lane\(va,0,4\)\*'),
        ('pcmpeqb', r'sn_setlane\(va,0,1,sn_lane\(va,0,1\)==sn_lane\(vb,0,1\)'),
        ('pcmpeqw', r'sn_setlane\(va,0,2,sn_lane\(va,0,2\)==sn_lane\(vb,0,2\)'),
        ('pcmpeqd', r'sn_setlane\(va,0,4,sn_lane\(va,0,4\)==sn_lane\(vb,0,4\)'),
        ('pcmpgtd', r'sn_setlane\(c->xmm\[\d+\],0,4,\(\(a\^UINT64_C\(0x80000000\)\)>'),
        ('pslld_imm', r'sn_setlane\(c->xmm\[\d+\],0,4,sn_lane\(c->xmm\[\d+\],0,4\)<<'),
        ('psrld_imm', r'sn_setlane\(c->xmm\[\d+\],0,4,\(\(uint32_t\)sn_lane\(c->xmm\[\d+\],0,4\)\)>>'),
        ('psrad_imm', r'sn_setlane\(c->xmm\[\d+\],0,4,\(uint32_t\)\(\(int32_t\)\(uint32_t\)sn_lane'),
        ('psllw_imm', r'sn_setlane\(c->xmm\[\d+\],0,2,sn_lane\(c->xmm\[\d+\],0,2\)<<'),
        ('psrlw_imm', r'sn_setlane\(c->xmm\[\d+\],0,2,\(\(uint16_t\)'),
        ('logic2x64', r'sn_vlogic\('),
        ('slow_minmaxps', r'se_minmaxps64\('),
        ('slow_cmpps', r'se_cmpps64\('),
        ('slow_minmaxsd', r'se_minmaxsd64\('),
        ('table_rcp', r'se_zen4_'),
        ('movmskps', r'=\(\(sn_lane\(c->xmm\[\d+\],0,4\)>>31\)<<0\)'),
    ]
    shuf_run = re.compile(
        r'memcpy\(c->xmm\[(\d+)\]\+0,(va|vb)\+(\d+),4\);memcpy\(c->xmm\[\1\]\+4,(va|vb)\+(\d+),4\);'
        r'memcpy\(c->xmm\[\1\]\+8,(va|vb)\+(\d+),4\);memcpy\(c->xmm\[\1\]\+12,(va|vb)\+(\d+),4\);')
    unpck8 = re.compile(
        r'memcpy\(c->xmm\[(\d+)\]\+0,(va|vb)\+(\d+),8\);memcpy\(c->xmm\[\1\]\+8,(va|vb)\+(\d+),8\);')
    movlh = re.compile(r'memcpy\(va,c->xmm\[\d+\],16\);memcpy\(c->xmm\[(\d+)\]\+(\d+),va\+(\d+),8\);')
    totals = Counter()
    for p in files:
        text = Path(p).read_text(errors='replace')
        c = Counter()
        for name, pat in shapes:
            n = len(re.findall(pat, text))
            if n:
                c[name] += n
        for m in shuf_run.finditer(text):
            srcs = (m.group(2), m.group(4), m.group(6), m.group(8))
            offs = (int(m.group(3)), int(m.group(5)), int(m.group(7)), int(m.group(9)))
            if srcs == ('va', 'va', 'vb', 'vb'):
                c['shufps'] += 1
            elif srcs == ('vb', 'vb', 'vb', 'vb'):
                c['pshufd'] += 1
            elif srcs == ('va', 'vb', 'va', 'vb'):
                c['unpcklps' if offs[0] < 8 else 'unpckhps'] += 1
            else:
                c['perm4_other'] += 1
        for m in unpck8.finditer(text):
            srcs = (m.group(2), m.group(4))
            offs = (int(m.group(3)), int(m.group(5)))
            if srcs == ('va', 'vb'):
                c['unpcklpd' if offs[0] < 8 else 'unpckhpd'] += 1
            else:
                c['perm8_other'] += 1
        for m in movlh.finditer(text):
            c['movhlps' if m.group(2) == '0' else 'movlhps'] += 1
        out[Path(p).name] = c
        totals.update(c)
    return out, totals


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--image')
    ap.add_argument('--roots', help='comma-separated hex addresses or a file (default: jobwork1 hot roots)')
    ap.add_argument('--depth', type=int, default=3)
    ap.add_argument('--samples', help='jobwork1 watch-profile TSV for dynamic weights')
    ap.add_argument('--out', help='write per-function TSV here')
    ap.add_argument('--scan-generated', nargs='*', help='generated NT unit files')
    a = ap.parse_args(argv)
    if a.scan_generated is not None:
        per, tot = scan_generated(a.scan_generated)
        print('# unit\t' + '\t'.join(k for k, _ in tot.most_common()))
        for name, c in per.items():
            print(name + '\t' + '\t'.join(str(c.get(k, 0)) for k, _ in tot.most_common()))
        print('TOTAL\t' + '\t'.join(str(v) for _, v in tot.most_common()))
        return 0
    roots = DEFAULT_ROOTS.split()
    if a.roots:
        roots = (Path(a.roots).read_text().split() if Path(a.roots).is_file()
                 else a.roots.replace(',', ' ').split())
    roots = [int(x, 16) for x in roots]
    samples = load_samples(a.samples) if a.samples else {}
    rows, agg_ops, agg_cls, wagg = hot_census(a.image, roots, a.depth, samples)
    lines = [f'# image {a.image} roots={len(roots)} depth<={a.depth} reached={len(rows)}']
    lines.append('# func\tdepth\tnt_status\tcalls\tperm_bytes\tlogic2x64\tint_lane\tmovmsk\tslow_stmt'
                 '\ttable_rcp\tlane_fp\tscalar_lane\tunlifted\tother\twatch_self\twatch_stack')
    for addr, d, status, calls, counts, wself, wstack in rows:
        def g(cls):
            return counts.get('cls:' + cls, 0)
        lines.append('\t'.join(str(x) for x in (
            hex(addr), d, status, calls, g('perm_bytes'), g('logic2x64'), g('int_lane'),
            g('movmsk'), g('slow_stmt'), g('table_rcp'), g('lane_fp'), g('scalar_lane'),
            g('unlifted'), g('other'), wself, wstack)))
    print('\n'.join(lines))
    print('# aggregate classes:', dict(agg_cls.most_common()))
    print('# aggregate ops (class|op, static, watch_self-weighted):')
    for k, v in sorted(agg_ops.items(), key=lambda kv: -kv[1]):
        print(f'# {k}\t{v}\t{wagg[k]:.1f}')
    if a.out:
        Path(a.out).write_text('\n'.join(lines) + '\n')
    return 0


if __name__ == '__main__':
    sys.exit(main())
