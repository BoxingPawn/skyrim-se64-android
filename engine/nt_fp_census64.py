#!/usr/bin/env python3
"""R21 ntfp1 step 1: census of packed SSE/SSE2 float ops in the hot Havok job bodies.

Image mode (no device, read-only original): start from --roots (the JobThread hot bodies of
se64-glm-jobwork1), walk direct `call rel32` edges up to --depth, disassemble every reached
function's unwind extent and count x86 mnemonics by emission class of the NT generator
(native_tier64.py + lift.py + lift_ext_simdfp.py):

  lane_fp    per-lane sn_fp_scalar block (memcpy va/vb + 4/2 unrolled lanes + memcpy back)
             - the vector-fast-path candidates of step 2
  lane_exact packed form emitted as exact integer/byte C (no FP round, e.g. cvtdq2pd)
  bytes      exact byte/lane moves and shuffles (movaps/shufps/unpck*/vlogic/movmskps/...)
  scalar_fp  single-lane SSE FP (sn_fp_scalar / sn_minmaxss / sn_ucomiss clones)
  slow_stmt  full-SDM helper not in the NT fast vocabulary (se_minmaxps64/se_cmpps64/...):
             NT publishes the whole register image and runs the Tier-0 helper, then reloads
  tier0      not lifted at all -> the whole containing function is ineligible (stays Tier-0)

Generated mode (--scan-generated FILES...): count the emitted lane_fp patterns of a full NT
generation instead (SE_FP_* kind inside the unrolled lane blocks) plus slow-statement markers,
per file; ground truth of what the generator emits today.

Both halves print TSV (also written with --out). No game bytes are emitted, only counts.
"""
from __future__ import annotations
import argparse, re, sys
from collections import Counter
from pathlib import Path

# ---- emission classes (verified against lift.py / lift_ext_simdfp.py / native_tier64.py) ----
LANE_FP = {  # mnemonic -> (SE_FP_* kind of the per-lane block, lanes, lane width)
    'addps': ('SE_FP_ADD32', 4, 4), 'mulps': ('SE_FP_MUL32', 4, 4),
    'divps': ('SE_FP_DIV32', 4, 4), 'sqrtps': ('SE_FP_SQRT32', 4, 4),
    'cvtps2dq': ('SE_FP_F32_I32_ROUND', 4, 4), 'cvttps2dq': ('SE_FP_F32_I32_TRUNC', 4, 4),
    'cvtdq2ps': ('SE_FP_I32_F32', 4, 4),
    'addpd': ('SE_FP_ADD64', 2, 8), 'subpd': ('SE_FP_SUB64', 2, 8), 'mulpd': ('SE_FP_MUL64', 2, 8),
    'subps': ('SE_FP_SUB32', 4, 4),
    'cvtpd2ps': ('SE_FP_F64_F32', 2, 8), 'cvtps2pd': ('SE_FP_F32_F64', 2, 4),
}
LANE_EXACT = {'cvtdq2pd'}  # int32->binary64: exact C conversion, no rounding, no fp_scalar
BYTES = ('movaps movups movapd movupd movdqa movdqu lddqu shufps shufpd pshufd unpcklps unpckhps '
         'unpcklpd unpckhpd andps andpd andnps andnpd orps orpd xorps xorpd pand pandn por pxor '
         'movmskps movmskpd pcmpgtd psrldq pslld psrld psrlq psllq movhlps movlhps movlps movhps '
         'movlpd movhpd pshufb pshufhw pshuflw punpcklbw punpckhbw punpckldq punpckhdq punpcklqdq '
         'punpckhqdq punpcklwd punpckhwd pslldq psllw psrlw pavgb pavgw pmaxsw pminsw pcmpeqb '
         'pcmpeqd pcmpeqw pcmpgtb pcmpgtw pabsb pabsw pabsd pmovmskb ptest packssdw packuswb '
         'packsswb punpck*').split()
SCALAR_FP = ('addss subss mulss divss sqrtss minss maxss addsd subsd mulsd divsd sqrtsd '
             'cvtss2sd cvtsd2ss cvtsi2ss cvtsi2sd cvttss2si cvttsd2si comiss ucomiss comisd '
             'ucomisd minsd maxsd movss movsd').split()
SLOW_STMT = {'minps': 'se_minmaxps64', 'maxps': 'se_minmaxps64',
             'cmpps': 'se_cmpps64', 'cmpss': 'se_cmpps64',
             'vcmpps': 'se_cmpps64', 'vcmpss': 'se_cmpps64'}
TIER0 = ('divpd minpd maxpd sqrtpd cmppd haddps haddpd hsubps hsubpd addsubps addsubpd '
         'blendvps blendvpd pblendvb roundps roundsd roundss dpps dppd movntdq movntpd movntps '
         'lddqu maskmovdqu pmaddwd phaddw').split()
BYTES, SCALAR_FP, TIER0 = set(BYTES), set(SCALAR_FP), set(TIER0)


def classify(mn: str):
    mn = mn.removeprefix('bnd ')
    if mn.startswith('v'):  # VEX forms: this slice does not lift them (Tier-0)
        return 'tier0', mn
    if mn in LANE_FP:
        return 'lane_fp', mn
    if mn in LANE_EXACT:
        return 'lane_exact', mn
    if mn in SLOW_STMT:
        return 'slow_stmt', mn
    if mn in BYTES:
        return 'bytes', mn
    if mn in SCALAR_FP:
        return 'scalar_fp', mn
    if mn in TIER0:
        return 'tier0', mn
    base = mn.split()[0]
    if base in SLOW_STMT:
        return 'slow_stmt', base
    return None, mn


def region_census(image_path, region_bits=16):
    """Whole-image static census: every unwind function, mnemonics only (no call walk).
    Returns (total Counter, per-region Counter of lane_fp, func count, insn count)."""
    import capstone
    from pe64 import Image
    im = Image(image_path)
    fast = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    fast.detail = False
    agg, regions, funcs, insns = Counter(), Counter(), 0, 0
    for a, b, _u in im.unwind_ranges():
        if b <= a or b - a > (1 << 20) or not im.executable(a):
            continue
        funcs += 1
        off, n = a - im.base, 0
        for ins in fast.disasm(im.data[off:off + (b - a)], a):
            n += 1
            cls, key = classify(ins.mnemonic)
            if cls:
                agg[cls] += 1
                agg['op:' + key] += 1
                if cls == 'lane_fp':
                    regions[a >> region_bits] += 1
        insns += n
    return agg, regions, funcs, insns


def image_census(image_path, roots, depth, max_funcs):
    from pe64 import Image
    im = Image(image_path)
    ends = {a: b for a, b, _ in im.unwind_ranges()}
    import capstone.x86_const as x86
    seen, queue, total_ins = {}, [(r, 0) for r in roots], 0
    per_root = {}
    while queue:
        addr, d = queue.pop(0)
        if addr in seen or not im.executable(addr):
            continue
        seen[addr] = d
        end = ends.get(addr)
        if end is None or end <= addr or end - addr > 1 << 20:
            continue
        counts = Counter()
        pc = addr
        while pc < end:
            try:
                ins = im.decode(pc)
            except Exception:
                break
            total_ins += 1
            n = ins.mnemonic
            if n == 'call' and ins.operands and ins.operands[0].type == x86.X86_OP_IMM:
                t = ins.operands[0].imm
                if t not in seen and d < depth:
                    queue.append((t, d + 1))
                counts['calls_direct'] += 1
            elif n == 'call':
                counts['calls_indirect'] += 1
            cls, key = classify(n)
            if cls:
                counts[cls] += 1
                counts['op:' + key] += 1
            pc += ins.size
        per_root[addr] = counts
    return im, seen, per_root, total_ins


# ---- generated-source scan ---------------------------------------------------------------------
_KIND_RE = re.compile(r'sn_fp_scalar\(c,(SE_FP_[A-Z0-9_]+),')
_SLOW_RE = re.compile(r'(se_minmaxps64|se_cmpps64|se_minmaxsd64)\(')
_LANE_BLOCK = re.compile(r'\{uint32_t m=c->mxcsr;\{\{a=sn_lane\(')


def scan_generated(files):
    out = {}
    for p in files:
        text = Path(p).read_text(errors='replace')
        kinds, slow = Counter(_KIND_RE.findall(text)), Counter(_SLOW_RE.findall(text))
        blocks = len(_LANE_BLOCK.findall(text))
        out[p] = (kinds, slow, blocks, len(text))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--image')
    ap.add_argument('--roots', help='comma-separated hex addresses, or a file with one hex address per line')
    ap.add_argument('--depth', type=int, default=3)
    ap.add_argument('--max-funcs', type=int, default=4000)
    ap.add_argument('--out')
    ap.add_argument('--regions', action='store_true', help='whole-image static census aggregated per 64 KiB region')
    ap.add_argument('--scan-generated', nargs='*', help='count emitted patterns in generated NT unit files')
    a = ap.parse_args(argv)
    rows = []
    if a.regions:
        agg, regions, funcs, insns = region_census(a.image)
        print(f'# whole image: funcs={funcs} insns={insns} lane_fp={agg["lane_fp"]} scalar_fp={agg["scalar_fp"]} bytes={agg["bytes"]} slow={agg["slow_stmt"]} tier0={agg["tier0"]}')
        for k, v in regions.most_common(25):
            rows.append((hex(k << 16), v))
        print('# region(64K)\tlane_fp')
        for r in rows:
            print('\t'.join(str(x) for x in r))
        print('# ops:', dict(agg.most_common()))
    elif a.scan_generated is not None:
        agg, slow_agg, blocks, size = Counter(), Counter(), 0, 0
        for p, (kinds, slow, b, n) in scan_generated(a.scan_generated).items():
            agg.update(kinds)
            slow_agg.update(slow)
            blocks += b
            size += n
            rows.append((Path(p).name, sum(kinds.values()), b, sum(slow.values()), n))
        rows.append(('TOTAL', sum(agg.values()), blocks, sum(slow_agg.values()), size))
        print('# generated units\tlane_fp sn_fp_scalar calls\tlane blocks\tslow markers\tbytes')
        for r in rows:
            print('\t'.join(str(x) for x in r))
        print('# kinds:', dict(agg.most_common()))
        print('# slow:', dict(slow_agg.most_common()))
    else:
        roots = [int(x, 16) for x in (Path(a.roots).read_text().split() if a.roots.endswith('.txt')
                and Path(a.roots).is_file() else a.roots.split(',')) if x.strip()]
        im, seen, per_root, total_ins = image_census(a.image, roots, a.depth, a.max_funcs)
        agg = Counter()
        for addr in sorted(per_root):
            c = per_root[addr]
            agg.update(c)
            rows.append((hex(addr), seen[addr], c.get('lane_fp', 0), c.get('lane_exact', 0),
                         c.get('bytes', 0), c.get('scalar_fp', 0), c.get('slow_stmt', 0),
                         c.get('tier0', 0), c.get('calls_direct', 0), sum(
                             v for k, v in c.items() if k.startswith('op:'))))
        print(f'# image {a.image} roots={len(roots)} reached={len(per_root)} depth<={a.depth} insns={total_ins}')
        print('# func\tdepth\tlane_fp\tlane_exact\tbytes\tscalar_fp\tslow_stmt\ttier0\tcalls\tclassified_ops')
        for r in rows:
            print('\t'.join(str(x) for x in r))
        print('# aggregate:', {k: v for k, v in sorted(agg.items()) if k.startswith('op:')})
    if a.out:
        Path(a.out).write_text('\n'.join('\t'.join(str(x) for x in r) for r in rows) + '\n')
    return 0


if __name__ == '__main__':
    sys.exit(main())
