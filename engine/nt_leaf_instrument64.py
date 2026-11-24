#!/usr/bin/env python3
"""Textual post-pass: add diagnostic landing counters to generated NT units (R21 ntleaf1).

Given a generator output directory (OUT, produced with --leaf-targets [--itail-fast]) and the
original file-layout executable, it rewrites every OUT/src/nt_unit_*.c in place:
  - `rc=nt_<a>(C);`                      direct NT call whose target <a> is a LEAF entry
                                         (emitted but not a .pdata start) -> leaf_new_calls
                                         (not an explicit --targets seed) / leaf_old_calls
  - `NT_MUSTTAIL return nt_<a>(C);`      static tail to a leaf, same new/old split
  - ijmp default `if(NT_LIKELY(nf!=0)){` fast-path body entry -> itail_fast
                                         (the --itail-fast route was taken at runtime)
  - ijmp default `return nt_tail_dispatch64(C,t,rsp0);` -> itail_dispatch
                                         (fast path missed / flag off: dispatcher route)
Diagnostics only (the exactness candidate is built from unmodified generator output);
written for the replay proof, never compiled into a game build.
usage: nt_leaf_instrument64.py OUT IMAGE [--targets SEEDS]
"""
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))


def main():
    out, image = Path(sys.argv[1]), sys.argv[2]
    seeds = set()
    if '--targets' in sys.argv:
        seeds = {int(x, 16) for x in Path(sys.argv[sys.argv.index('--targets') + 1]).read_text().split() if x.strip()}
    from pe64 import Image
    ends = {a for a, _b, _u in Image(image).unwind_ranges()}
    table = (out / 'src' / 'nt_table.c').read_text()
    entries = [int(m, 16) for m in re.findall(r'UINT64_C\(0x([0-9a-f]+)\)', table)]
    leaves = {e for e in entries if e not in ends}
    new_leaves = {e for e in leaves if e not in seeds}
    stats = {'leaf_new_calls': 0, 'leaf_old_calls': 0, 'leaf_new_tails': 0, 'leaf_old_tails': 0,
             'itail_fast': 0, 'itail_dispatch': 0, 'units': 0}
    for p in sorted(out.glob('src/nt_unit_*.c')):
        text = p.read_text()
        if '#include "nt_leaf_counters64.h"' not in text:
            text = text.replace('#include "native_tier64.h"',
                                '#include "native_tier64.h"\n#include "nt_leaf_counters64.h"', 1)

        def call_sub(m):
            a = int(m.group(1), 16)
            if a not in leaves:
                return m.group(0)
            k = 'leaf_new_calls' if a in new_leaves else 'leaf_old_calls'
            stats[k] += 1
            return 'NT_CNT64(%s);%s' % (k, m.group(0))
        text = re.sub(r'rc=nt_([0-9a-f]+)\(C\);', call_sub, text)

        def tail_sub(m):
            a = int(m.group(1), 16)
            if a not in leaves:
                return m.group(0)
            k = 'leaf_new_tails' if a in new_leaves else 'leaf_old_tails'
            stats[k] += 1
            return 'NT_CNT64(%s);NT_MUSTTAIL return nt_%x(C);' % (k, a)
        text = re.sub(r'NT_MUSTTAIL return nt_([0-9a-f]+)\(C\);', tail_sub, text)

        def fast_sub(m):
            stats['itail_fast'] += 1
            return m.group(1) + '{NT_CNT64(itail_fast);'
        text, _ = re.subn(r'(default:\{SeNtFn64 nf=nt_lookup_fast64\(t\);if\(NT_LIKELY\(nf!=0\)\))\{', fast_sub, text)

        def disp_sub(m):
            stats['itail_dispatch'] += 1
            return 'NT_CNT64(itail_dispatch);' + m.group(0)
        text, _ = re.subn(r'return nt_tail_dispatch64\(C,t,rsp0\);', disp_sub, text)
        stats['units'] += 1
        p.write_text(text)
    (out / 'leaf-instrument.json').write_text(json.dumps(
        {'leaf_entries': len(leaves), 'new_leaf_entries': len(new_leaves),
         'leaves': sorted(hex(x) for x in leaves), 'new_leaves': sorted(hex(x) for x in new_leaves),
         'sites': stats}, indent=1))
    print('leaf_entries=%d new_leaf_entries=%d units=%d sites=%s' %
          (len(leaves), len(new_leaves), stats['units'],
           {k: v for k, v in stats.items() if k != 'units'}))
    return 0


if __name__ == '__main__':
    sys.exit(main())
