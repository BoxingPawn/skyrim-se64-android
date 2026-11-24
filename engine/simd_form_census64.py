#!/usr/bin/env python3
"""SIMD/x87 mnemonic+form coverage census (task se64-vb-simdcov, 2026-11-04).

Enumerates, for the pinned private original image (read-only, never copied):
1. every distinct mnemonic+operand-form signature of SIMD/FP instructions
   (linear capstone sweep of the executable sections - a decode census, NOT a
   reachability proof; data islands can contribute forms, see the havok
   oracle audits for reachable-only counts),
2. for each distinct form, whether the production lifter (lift.py +
   lift_ext_*.py, unmodified) emits code for it (synthetic single-instruction
   slot + RET, allow_untranslated probe; the ORIGINAL encoding bytes are
   probed in memory only and never written out),
3. which existing differential-oracle contracts already cover the form:
   - Unicorn-vs-lifted: check_vbforms_unicorn.py, check_havok_forms64.py,
     fp_cases.py (Unicorn + native scalar gold)
   - native-x86 differential contracts: simdfp_cases.py, simdint_cases.py
   - private body corpora adjudicated by havok_oracle_compare64.py
     (mnemonics of the selected functions, passed via --corpus glob)
   - x87: lift_ext_x87 docstring contract check_x87_64.c (native x86)

Usage:
  simd_form_census64.py --image SkyrimSE.exe --out census.json \
      [--corpus '/work/corpus.json' ...]

Output JSON is metadata only (mnemonics, operand shapes, counts, coverage
sources); no game bytes. Keep results tmp/private.
"""
import argparse
import collections
import fnmatch
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capstone
from capstone import x86
from capstone.x86_const import X86_OP_IMM, X86_OP_MEM, X86_OP_REG
from pe64 import Image
from insn_oracle64 import Image as SlotImage
import lift

# --- existing differential coverage, with provenance (see module docstring) ---
UNICORN_FORMS = {
    'check_vbforms_unicorn.py': ['psllw', 'psrlw', 'psubq', 'punpckhwd', 'punpckhdq',
                                 'pshufb', 'pmovsxdq', 'stmxcsr', 'ldmxcsr', 'stc', 'clc', 'bt'],
    'check_havok_forms64.py': ['rsqrtss', 'rsqrtps', 'rcpps', 'shufps', 'movaps', 'movdqa'],
    'fp_cases.py (Unicorn + native gold)': ['cvtsi2ss', 'cvtsi2sd', 'mulss', 'divsd',
                                           'cvtps2pd', 'cvttsd2si'],
}
NATIVE_FORMS = {
    'simdfp_cases.py (native Zen4)': ['maxps', 'minps', 'maxsd', 'minsd', 'cmpps', 'cmpss',
                                      'ucomisd', 'subps', 'addpd', 'subpd', 'mulpd', 'sqrtps',
                                      'cvttps2dq'],
    'simdint_cases.py (native)': ['paddd', 'punpckldq', 'pmovzxbd', 'pmulld', 'psrad',
                                  'pshuflw', 'pshufhw', 'psrld', 'packuswb', 'paddb', 'psubb',
                                  'paddq', 'punpcklbw', 'punpcklwd', 'psubd', 'movntps'],
    'check_x87_64.c (native x86, lift_ext_x87 docstring)': None,  # all x87 mnemonics
}


def _simd_reg_ids():
    from capstone.x86_const import (X86_REG_XMM0, X86_REG_XMM15, X86_REG_YMM0, X86_REG_YMM15,
                                    X86_REG_MM0, X86_REG_MM7, X86_REG_ST0, X86_REG_ST7)
    ids = set(range(X86_REG_XMM0, X86_REG_XMM15 + 1))
    ids |= set(range(X86_REG_YMM0, X86_REG_YMM15 + 1))
    ids |= set(range(X86_REG_MM0, X86_REG_MM7 + 1))
    ids |= set(range(X86_REG_ST0, X86_REG_ST7 + 1))
    return ids


SIMD_REGS = _simd_reg_ids()


def operand_sig(ins, op):
    if op.type == X86_OP_REG:
        name = ins.reg_name(op.reg)
        cls = 'xmm' if name.startswith('xmm') else 'ymm' if name.startswith('ymm') else \
            'st' if name.startswith('st') else 'mm' if name.startswith('mm') else 'gpr'
        return ('reg', cls, op.size)
    if op.type == X86_OP_MEM:
        return ('mem', op.size)
    return ('imm', op.size)


def is_simd(ins):
    name = ins.mnemonic.lower()
    if name.startswith(('f', 'xsave')) or name in ('ldmxcsr', 'stmxcsr'):
        return True
    for op in ins.operands:
        if op.type == X86_OP_REG and op.reg in SIMD_REGS:
            return True
    return False


def form_key(ins):
    return (ins.mnemonic.lower(), tuple(operand_sig(ins, op) for op in ins.operands))


def corpus_mnemonics(patterns):
    import glob as _glob
    covered = {}
    for pat in patterns:
        for p in sorted(_glob.glob(pat)):
            p = Path(p)
            try:
                d = json.loads(p.read_text())
            except Exception:
                continue
            mns = set()
            for f in d.get('functions', []):
                mns.update(f.get('mnemonics', {}))
            if mns:
                covered.setdefault(str(p), set()).update(mns)
    return covered


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--image', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--corpus', action='append', default=[], help='private corpus.json glob(s)')
    a = ap.parse_args()
    im = Image(a.image)
    dec = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    dec.detail = True
    forms = {}
    for lo, hi in im.code:
        buf = im.read(lo, hi - lo)
        pos = 0
        end = len(buf)
        while pos < end:
            run = list(dec.disasm_lite(buf[pos:], lo + pos))  # C-speed; stops at bad bytes
            if not run:
                pos += 1  # undecodable byte: resync the linear sweep
                continue
            pos = run[-1][0] - lo + run[-1][1]
            for addr, size, mn, ops in run:
                # cheap prefilter: FP mnemonic or any vector/stack register in ops
                if not (mn[0] == 'f' or 'mm' in ops or 'st' in ops
                        or mn in ('ldmxcsr', 'stmxcsr') or mn.startswith('xsave')):
                    continue
                raw = buf[addr - lo:addr - lo + size]
                ins = next(dec.disasm(raw, addr, count=1))
                if is_simd(ins):
                    k = form_key(ins)
                    rec = forms.setdefault(k, {'count': 0, 'hex': raw.hex(),  # hex stays
                                               'mnemonic': ins.mnemonic.lower()})  # memory only
                    rec['count'] += 1
    corpus = corpus_mnemonics(a.corpus)
    corpus_all = set().union(*corpus.values()) if corpus else set()
    slot = SlotImage(b'\x90' * 32 * len(forms))
    x87_cover = None
    rows = []
    for i, (k, rec) in enumerate(sorted(forms.items(), key=lambda kv: -kv[1]['count'])):
        mn, sig = k
        data = bytearray(32 * len(forms))
        b = bytes.fromhex(rec['hex']) + b'\xc3'
        data[i * 32:i * 32 + len(b)] = b
        slot.data = bytes(data)
        status, why = 'emitted', None
        try:
            f = lift.Function(slot, 0x1000 + i * 32, allow_untranslated=True)
            if f.untranslated:
                status = 'unsupported'
                why = sorted(f.untranslated.values())[0]
        except Exception as e:
            status, why = 'lift_error', str(e)[:80]
        covered = []
        for src, mns in UNICORN_FORMS.items():
            if mn in mns:
                covered.append(src)
        for src, mns in NATIVE_FORMS.items():
            if mns is None:
                if mn.startswith('f') or mn in ('ldmxcsr', 'stmxcsr'):
                    if x87_cover is None:
                        x87_cover = src
                    covered.append(src)
            elif mn in mns:
                covered.append(src)
        for src, mns in corpus.items():
            if mn in mns:
                covered.append('corpus:' + Path(src).parent.name + ' (havok_oracle_compare64.py)')
        rows.append({'mnemonic': mn, 'form': str(sig), 'image_count': rec['count'],
                     'lift': status, 'lift_why': why, 'covered_by': sorted(set(covered))})
        rec.pop('hex', None)  # never write original-image bytes into any output
    out = {
        'schema': 'se64-simd-form-census-v1',
        'image_sha256': im.sha256,
        'sweep': 'linear capstone decode of executable sections; NOT reachability proof',
        'distinct_forms': len(rows),
        'corpora': {Path(s).parent.name: len(v) for s, v in corpus.items()},
        'forms': rows,
    }
    Path(a.out).write_text(json.dumps(out, indent=2) + '\n')
    emitted = [r for r in rows if r['lift'] == 'emitted']
    uncovered = [r for r in emitted if not r['covered_by']]
    unsupported = [r for r in rows if r['lift'] != 'emitted']
    print(json.dumps({'distinct_forms': len(rows), 'emitted': len(emitted),
                      'emitted_uncovered': len(uncovered),
                      'unsupported_or_error': len(unsupported)}))
    print('UNCOVERED EMITTED (mnemonic, form, image_count):')
    for r in uncovered[:200]:
        print(' ', r['mnemonic'], r['form'], r['image_count'])


if __name__ == '__main__':
    main()
