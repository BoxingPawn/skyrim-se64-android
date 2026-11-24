#!/usr/bin/env python3
"""Map simpleperf report output of the SE64 driver child onto guest functions.

Input: text from `simpleperf report --sort dso,symbol` (optionally with -g/--children; the
last percentage column on a line is taken as self time). Bundle symbols are named
se_f_<hex>, se_body_entry_body_<hex16>, body_<hex16>; for stripped libraries pass
`--nm` (llvm-nm -n --defined-only of the unstripped .so) so raw `0x<offset>` /
`[+<offset>]` symbols can be resolved. The bundle manifest (manifest.json) only lists
guest targets; it is used to check membership. Optional `--labels` json {"0x140cf90d0": "name"}.

  devprof64.py report.txt --manifest .../manifest.json [--nm syms.txt] [--top 40] [--json]
"""
import argparse, bisect, json, re, sys
from collections import defaultdict

KNOWN_LABELS = {  # from the 2026-11-02 device watchdog (names are role descriptions, not symbols)
    0x140cf90d0: 'job-counter wait (SwitchToThread loop)',
    0x14019bf20: 'job wait caller', 0x140d0286f: 'pool worker semaphore wait site',
    0x140fdfb90: 'Scaleform AS interpreter', 0x140fae640: 'Scaleform AS interpreter',
    0x140fcc4b0: 'Scaleform AS interpreter', 0x1412b3ec0: 'job thread CS enter site',
    0x141326900: 'job thread start', 0x140ccbbc0: 'thread 10 start',
}
LINE = re.compile(r'^\s*(\d+(?:\.\d+)?)%(?:\s+(\d+(?:\.\d+)?)%)?\s+(?:(\d+)\s+)?(\S+)\s+(.*?)\s*$')
GUEST = [re.compile(p, re.I) for p in (r'^se_f_([0-9a-f]+)$', r'^se_body_entry_body_([0-9a-f]{16})$',
                                      r'^body_([0-9a-f]{16})$', r'^se_body_abi_body_([0-9a-f]{16})$')]
RAW = re.compile(r'^(?:\[\+([0-9a-f]+)\]|0x([0-9a-f]+))$', re.I)
HELPERS = [('se_load', r'se_(load|ptr|mem_read|read)\w*'), ('se_store', r'se_(store|mem_write|write)\w*'),
           ('dispatch', r'(se_)?(dispatch|find64|body_(call|lookup|find|load)\w*|indirect\w*|se_call\w*|tail\w*)'),
           ('safepoint', r'\w*(safepoint|turn|yield|handoff|se_wait|se_sched)\w*')]
HELPERS = [(n, re.compile('^' + p + '$', re.I)) for n, p in HELPERS]
DXVK_DSO = re.compile(r'dxvk|d3d11|dxgi|d3d9|vulkan|libvk|libGLES|adreno|vendor', re.I)
LIBC_DSO = re.compile(r'(^|/)(libc|libm|libdl|libc\+\+_shared|ld-android|linker64|libstdc\+\+)(\.so|$)')


def load_nm(path):
    pairs = []
    for ln in open(path, errors='replace'):
        p = ln.split(None, 2)
        if len(p) == 3 and re.fullmatch(r'[0-9a-fA-F]+', p[0]): pairs.append((int(p[0], 16), p[2].strip()))
    pairs.sort()
    return [a for a, _ in pairs], [n for _, n in pairs]


def guest_addr(sym):
    for r in GUEST:
        m = r.match(sym)
        if m: return int(m.group(1), 16)
    return None


def classify(dso, sym, nm=None, targets=None):
    """-> (category, key). category in guest/helper/dxvk/libc/other."""
    base = dso.rsplit('/', 1)[-1]
    if nm and RAW.match(sym) and ('se64' in base or 'bundle' in base):
        off = int((RAW.match(sym).group(1) or RAW.match(sym).group(2)), 16)
        i = bisect.bisect_right(nm[0], off) - 1
        if i >= 0: sym = nm[1][i]
    a = guest_addr(sym)
    if a is not None:
        return 'guest', a
    for name, rx in HELPERS:
        if rx.match(sym) and ('se64' in base or 'bundle' in base or 'exec' in base): return 'helper', name
    if DXVK_DSO.search(base) or 'dxvk' in sym.lower(): return 'dxvk', base
    if LIBC_DSO.search(dso) or base.startswith('libc'): return 'libc', sym if base.startswith('libc.') else base
    return 'other', f'{base}:{sym}'


def parse(lines):
    for ln in lines:
        m = LINE.match(ln)
        if not m: continue
        pct = float(m.group(2) if m.group(2) is not None else m.group(1))
        yield pct, m.group(4), m.group(5)


def aggregate(lines, nm=None, targets=None, labels=None):
    labels = dict(KNOWN_LABELS, **(labels or {}))
    cats = defaultdict(float); guest = defaultdict(float); helpers = defaultdict(float)
    other = defaultdict(float); dx = defaultdict(float); total = 0.0
    for pct, dso, sym in parse(lines):
        total += pct
        cat, key = classify(dso, sym, nm, targets)
        cats[cat] += pct
        {'guest': guest, 'helper': helpers, 'dxvk': dx}.get(cat, other)[key] += pct
    rows = []
    for a, v in sorted(guest.items(), key=lambda kv: -kv[1]):
        rows.append({'addr': hex(a), 'pct': round(v, 4), 'label': labels.get(a, ''),
                     'in_manifest': (a in targets) if targets is not None else None})
    return {'total_pct': round(total, 4), 'by_category': {k: round(v, 4) for k, v in sorted(cats.items())},
            'guest': rows, 'helpers': {k: round(v, 4) for k, v in sorted(helpers.items(), key=lambda kv: -kv[1])},
            'dxvk': {k: round(v, 4) for k, v in dx.items()},
            'other_top': sorted(((round(v, 4), k) for k, v in other.items()), reverse=True)[:30]}


def load_targets(path):
    return {int(e['target'], 16) for e in json.load(open(path))['entries']}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('report'); ap.add_argument('--manifest'); ap.add_argument('--nm'); ap.add_argument('--labels')
    ap.add_argument('--top', type=int, default=40); ap.add_argument('--json', action='store_true')
    a = ap.parse_args(argv)
    targets = load_targets(a.manifest) if a.manifest else None
    labels = {int(k, 16): v for k, v in json.load(open(a.labels)).items()} if a.labels else None
    r = aggregate(open(a.report, errors='replace'), load_nm(a.nm) if a.nm else None, targets, labels)
    if a.json: json.dump(r, sys.stdout, indent=1); print(); return 0
    print(f"total {r['total_pct']}%  " + '  '.join(f'{k}={v}%' for k, v in r['by_category'].items()))
    print('helpers: ' + ', '.join(f'{k}={v}%' for k, v in r['helpers'].items()))
    print('dxvk: ' + ', '.join(f'{k}={v}%' for k, v in r['dxvk'].items()))
    print('guest functions (self %):')
    for g in r['guest'][:a.top]:
        print(f"  {g['pct']:8.3f}%  {g['addr']:<14} {g['label']}" + ('' if g['in_manifest'] in (None, True) else '  [NOT IN MANIFEST]'))
    print('other top:'); [print(f'  {p:8.3f}%  {k}') for p, k in r['other_top'][:15]]
    return 0


if __name__ == '__main__': sys.exit(main())
