#!/usr/bin/env python3
"""--inline-leaves census (ntinline1): for profiled hot NT functions, count the direct NT->NT
call sites whose callee is an inlinable NT leaf (inline_leaf_summary) per budget, and which
hot functions are themselves inlinable leaves. Static only (no call counts exist): a site in a
function with profile share p is weighted by p (sites inside loops are not distinguished).
usage: nt_inline_census64.py IMAGE JUMPS PROFILE... [--budgets 16,32,64]"""
import re, sys, json
from collections import Counter
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import native_tier64 as N


def load_prof(p):
    rows = []
    for ln in Path(p).read_text().splitlines():
        m = re.match(r'\s*([0-9.]+)%?\s+nt_([0-9a-f]+)\s*$', ln)
        if m:
            rows.append((float(m.group(1)), int(m.group(2), 16)))
    return rows


def main():
    a = sys.argv[1:]
    budgets = [16, 32, 64]
    if '--budgets' in a:
        i = a.index('--budgets'); budgets = [int(x) for x in a[i + 1].split(',')]; del a[i:i + 2]
    image, jumps, profs = a[0], a[1], a[2:]
    from pe64 import Image
    im = Image(image)
    N.G.update(flags_passthrough=True, test_mem_flags=True, rep_string_flags=True,
               switch_heuristic=True, switch_relax=True, switch_lea_base=True, max=6000)
    merge = N.fragment_map(im)
    N.G['merge'] = merge
    N._init(image, jumps, im)
    N.G['iat'] = N.iat_slots(im)
    N.G['import_stubs'] = N.import_stubs(im, N.G['iat'])
    cache = {}

    def an(t):
        if t in cache:
            return cache[t]
        try:
            fn = N.build_function(im, t, N.G['ends'], N.G['starts'], N.G['jumps'], merge if merge.get(t) else None)
            cap = N.G['max'] + sum(h - l for l, h in merge.get(t, ()))
            order, live = N.analyse(fn, cap, N.G['iat'], N.G['import_stubs'])
            r = (fn, order, live)
        except Exception as e:
            r = None
        cache[t] = r
        return r

    def leaf(t, b):
        if merge.get(t):
            return None
        r = an(t)
        return None if r is None else N.inline_leaf_summary(r[0], r[1], r[2], b)

    out = {}
    for p in profs:
        rows = load_prof(p)
        tot = {b: [0, 0, 0.0, 0.0] for b in budgets}   # sites, leafsites, w_sites, w_leafsites
        selfleaf = {b: 0.0 for b in budgets}
        callees = {b: Counter() for b in budgets}
        nfun = 0
        for share, f in rows:
            r = an(f)
            if r is None:
                continue
            nfun += 1
            for b in budgets:
                if leaf(f, b):
                    selfleaf[b] += share
            sites = [I for I in r[1] if I.kind == 'call' and I.imp is None]
            for b in budgets:
                ls = [I for I in sites if leaf(I.target, b)]
                tot[b][0] += len(sites); tot[b][1] += len(ls)
                tot[b][2] += share * len(sites); tot[b][3] += share * len(ls)
                for I in ls:
                    callees[b][I.target] += 1
        out[p] = {'functions': nfun, 'share_sum': round(sum(s for s, _ in rows), 2)}
        for b in budgets:
            s, l, ws, wl = tot[b]
            out[p][b] = {'nt_call_sites': s, 'leaf_sites': l,
                         'site_fraction': round(l / s, 3) if s else 0,
                         'weighted_fraction': round(wl / ws, 3) if ws else 0,
                         'hot_self_share_in_leaves_pct': round(selfleaf[b], 2),
                         'top_leaf_callees': [('%x' % t, n, leaf(t, b)['n']) for t, n in callees[b].most_common(8)]}
    print(json.dumps(out, indent=1))


if __name__ == '__main__':
    main()
