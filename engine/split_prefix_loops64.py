#!/usr/bin/env python3
"""NOSTEP: split the accepted prefix AOT (translated.c) into functions WITH a backward branch ("loop") and the rest,
and emit the loop functions in legacy / play / locals form. Linking nonloop + loop-<variant> gives variants of the
immutable prefix that differ only in the loop functions (strict prefix SHA must still reproduce)."""
import argparse, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from pe64 import Image
import translated_play64 as T

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('translated'); ap.add_argument('image'); ap.add_argument('outdir')
    ap.add_argument('--limit', type=int, default=0)
    a = ap.parse_args()
    out = Path(a.outdir); out.mkdir(parents=True, exist_ok=True)
    im = Image(a.image)
    src = Path(a.translated).read_text()
    head, body = src.split('\nint se_f_', 1)
    parts = ('int se_f_' + body).split('\nint se_f_')
    parts = [parts[0]] + ['int se_f_' + x for x in parts[1:]]
    files = {k: [] for k in ('nonloop', 'loop-legacy', 'loop-play', 'loop-locals')}
    stats = {'loop': 0, 'nonloop': 0, 'loop-convert-fail': 0}
    for k, part in enumerate(parts):
        t = part.rstrip('\n')
        if a.limit and k >= a.limit:
            files['nonloop'].append(t); continue
        p = T.parse(t)
        if p is None:
            files['nonloop'].append(t); stats['nonloop'] += 1; continue
        name, addr, recs = p
        f = T.FromText(im, name, addr, recs); f._stmt = {}
        ok = True
        try:
            for pc, b in recs:
                if len(b) < 3 or b[1] != 'if(se_step(c))return c->error;': ok = False; break
        except Exception:
            ok = False
        loop = ok and T.has_backedge(T.FromText(im, name, addr, recs))
        if not loop:
            files['nonloop'].append(t); stats['nonloop'] += 1; continue
        pl, w1 = T.convert(im, t, 1, 'play')
        lo, w2 = T.convert(im, t, 1, 'locals')
        if pl is None or lo is None:
            files['nonloop'].append(t); stats['loop-convert-fail'] += 1; continue
        stats['loop'] += 1
        files['loop-legacy'].append(t); files['loop-play'].append(pl); files['loop-locals'].append(lo)
    for kind, funcs in files.items():
        extra = ''
        if kind == 'loop-play': extra = '#include "block_play64.h"\n'
        if kind == 'loop-locals': extra = '#include "block_play64.h"\n#include "block_locals64.h"\n'
        h = head if kind == 'nonloop' else head
        (out / (kind + '.c')).write_text(h.replace('#include "runtime.h"', '#include "runtime.h"\n' + extra, 1) + '\n' + '\n'.join(funcs) + '\n')
    print(stats)

if __name__ == '__main__':
    main()
