#!/usr/bin/env python3
"""Static census of chained unwind fragments (UNW_FLAG_CHAININFO hot/cold splits) vs NT.

Structure (measured on the pinned image): 120,092 .pdata entries, 27,991 chained
fragments grouped under 9,218 root functions (chain depth 1..7, 3.70 MB of code).
The chaininfo slot after the unwind codes holds an INLINE parent RUNTIME_FUNCTION.

Channels through which NT leaves into fragment code today (full10-style build with
--jumps local-indirect): the generator bounds a function at its .pdata end ONLY when
the target is in the jumps map; otherwise the decode window is [entry, entry+span)
(span cap 16 KiB / instruction budget = parent bytes, >= 2048), so
  (A) jumps-map roots: bound = parent end -> every branch/fall-through into a
      fragment is a tail (nt_tail_dispatch64) or an Unsupported lift;
  (B) any root: unresolved `jmp reg` whose table cases lie in fragments (the proven
      scan prunes tables to one .pdata extent, and fragment-keyed map entries are
      dead because fragments are not NT entries since 9098f19d);
  (C) fragments beyond the window / over the instruction budget -> tails;
  (D) window-merged decode that blows the budget -> the WHOLE root stays Tier-0.

This tool decodes every root EXACTLY like native_tier64 does today (--jumps honoured)
and counts the channels.  Output: frag_sites.tsv + frag_stats_summary.json.

Usage: nt_frag_stats64.py --image SkyrimSE.exe --out DIR [--jumps local-indirect.json]
                            [--jobs N] [--roots FILE] [--merge-probe]
"""
from __future__ import annotations
import argparse, json, struct, sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import native_tier64 as nt

FRAG = {}      # root -> [(lo, hi)] filled before the pool forks
MERGE = False


def fragment_map(image):
    """{root_begin_va: [(frag_lo, frag_hi), ...]} from .pdata UNW_FLAG_CHAININFO."""
    pe, base = image.pe, image.base
    entries = [(e.struct.BeginAddress, e.struct.EndAddress, e.struct.UnwindData)
               for e in pe.DIRECTORY_ENTRY_EXCEPTION]
    parent_of = {}
    for b, e, u in entries:
        parent_of[(b, e, u)] = None
        hdr = pe.get_data(u, 4)
        if (hdr[0] >> 3) & 4:
            off = 4 + 2 * ((hdr[2] + 1) & ~1)
            parent_of[(b, e, u)] = struct.unpack_from('<III', pe.get_data(u + off, 12))
    frag_of_root = {}
    for (b, e, u), parent in parent_of.items():
        cur, seen = parent, 0
        while cur is not None:
            seen += 1
            if seen > 8 or cur not in parent_of:
                cur = None
                break
            if parent_of[cur] is None:
                break
            cur = parent_of[cur]
        if cur is None:
            continue
        frag_of_root.setdefault(cur[0], []).append((base + b, base + e))
    return {base + k: sorted(v) for k, v in frag_of_root.items()}


def _row(root):
    from capstone import x86
    ranges = FRAG[root]

    def cover(a):
        return any(lo <= a < hi for lo, hi in ranges)

    frag_bytes = sum(hi - lo for lo, hi in ranges)
    row = {'root': root, 'n_frag': len(ranges), 'frag_bytes': frag_bytes,
           'frag_max_dist': max(hi for lo, hi in ranges) - root}
    try:
        fn = nt.build_function(nt.G['image'], root, nt.G['ends'], nt.G['starts'], nt.G['jumps'])
    except Exception as e:
        row['decode'] = 'lift:' + type(e).__name__
        row['reason'] = str(e)[:60]
        return row
    ins = fn.instructions
    row['today_ins'] = len(ins)
    row['frag_ins_today'] = sum(1 for p in ins if cover(p))
    try:
        nt.analyse(fn, 6000, None)
        row['eligible'] = 1
    except nt.Ineligible as e:
        row['eligible'], row['reason'] = 0, str(e)
    except Exception as e:
        row['eligible'], row['reason'] = 0, 'error:' + type(e).__name__
    sites = indirect = unresolved = 0
    tgt = set()
    for pc, ins_ in sorted(ins.items()):
        n = nt._mnemonic(ins_)
        if n == 'jmp' and ins_.operands and ins_.operands[0].type != x86.X86_OP_IMM:
            ts = [p for p in fn.local_indirect_targets.get(pc, ()) if cover(p)]
            if ts:
                indirect += 1
                tgt.update(ts)
            elif not fn.local_indirect_targets.get(pc):
                unresolved += 1
            continue
        if not n.startswith('j') or not ins_.operands or ins_.operands[0].type != x86.X86_OP_IMM:
            continue
        t = ins_.operands[0].imm
        if t in fn.tails and cover(t):
            sites += 1
            tgt.add(t)
    row.update({'sites_own_frag': sites, 'sites_own_frag_ijmp': indirect,
                'unresolved_ijmp': unresolved, 'targets': len(tgt)})
    return row


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--image', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--jumps')
    ap.add_argument('--jobs', type=int, default=8)
    ap.add_argument('--roots')
    args = ap.parse_args()
    import multiprocessing as mp
    from pe64 import Image
    im = Image(args.image)
    frag = fragment_map(im)
    print('roots_with_fragments', len(frag), 'fragments', sum(len(v) for v in frag.values()))
    roots = sorted(frag)
    if args.roots:
        want = {int(x, 16) for x in Path(args.roots).read_text().split() if x.strip()}
        roots = [r for r in roots if r in want]
        print('roots filtered', len(roots))
    nt._init(args.image, args.jumps)
    FRAG.clear()
    FRAG.update({k: v for k, v in frag.items() if k in set(roots)})
    ctx = mp.get_context('fork')
    rows = []
    with ctx.Pool(args.jobs) as pool:
        for row in pool.imap_unordered(_row, roots, chunksize=16):
            rows.append(row)
    rows.sort(key=lambda r: (-(r.get('sites_own_frag', 0) + r.get('sites_own_frag_ijmp', 0)), r['root']))
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    with open(out / 'frag_sites.tsv', 'w') as fh:
        fh.write('root\tn_frag\tfrag_bytes\tfrag_max_dist\ttoday_ins\tfrag_ins_today\teligible\t'
                 'reason\tsites_own_frag\tsites_own_frag_ijmp\ttargets\tunresolved_ijmp\n')
        for r in rows:
            fh.write('0x%x\t%d\t%d\t%d\t%d\t%d\t%d\t%s\t%d\t%d\t%d\t%d\n' % (
                r['root'], r['n_frag'], r['frag_bytes'], r.get('frag_max_dist', 0),
                r.get('today_ins', 0), r.get('frag_ins_today', 0), r.get('eligible', 0),
                r.get('reason', ''), r.get('sites_own_frag', 0), r.get('sites_own_frag_ijmp', 0),
                r.get('targets', 0), r.get('unresolved_ijmp', 0)))
    st = Counter()
    for r in rows:
        if 'decode' in r:
            st['decode_fail_' + r['reason'][:24]] += 1
            continue
        st['roots'] += 1
        st['frag_bytes'] += r['frag_bytes']
        if r.get('frag_ins_today'):
            st['roots_window_merged'] += 1
            st['frag_ins_window_merged'] += r['frag_ins_today']
        full = r.get('frag_ins_today', 0)
        if r.get('eligible'):
            st['eligible'] += 1
            if r.get('sites_own_frag') or r.get('sites_own_frag_ijmp'):
                st['eligible_with_frag_sites'] += 1
                st['frag_sites'] += r['sites_own_frag'] + r['sites_own_frag_ijmp']
        else:
            st['ineligible_' + r.get('reason', '?')[:24]] += 1
        if r.get('unresolved_ijmp'):
            st['roots_unresolved_ijmp'] += 1
    print(json.dumps(dict(st.most_common()), indent=1))
    (out / 'frag_stats_summary.json').write_text(json.dumps(dict(st.most_common()), indent=1))
    return 0


if __name__ == '__main__':
    sys.exit(main())
