#!/usr/bin/env python3
"""Classify NT-candidate divergences from a fn_replay64 row log (three-way replay).

For every row of OUT.bin (u64[24] header, State pre/native/tier0/cand, page arrays - see
fn_replay64.c) and the emitted-NT entry set (nt_table.c) plus the Tier-0 bundle manifest:
  * mismatch rows: full first-difference evidence (all differing GPRs/XMM/rip, page diff
    ranges with native-vs-candidate bytes), grouped per entry;
  * stop rows: cand_rc class + candidate C->rip at the stop and whether that rip is an
    emitted NT entry / bundle target / neither (rip-left-the-set evidence);
  * native-fault rows: signal + address.

Output: TSV (entry, class, rows, evidence columns) + a summary of root-cause classes.
Pure analysis of already-written logs; no game bytes leave the private workspace.
"""
import json
import re
import struct
import sys
from collections import defaultdict

MAGIC = 0x5345464E52504C31
STATE = 408
GPR = ('rax', 'rcx', 'rdx', 'rbx', 'rsp', 'rbp', 'rsi', 'rdi', 'r8', 'r9', 'r10', 'r11', 'r12', 'r13',
       'r14', 'r15')


def read_rows64(path, want_pages=False):
    """Yield (header, pre, native, tier0, cand, [(page_addr, native, tier0, cand)])."""
    data = open(path, 'rb').read()
    off, rows = 0, []
    while off + 24 * 8 <= len(data):
        h = struct.unpack_from('<24Q', data, off)
        if h[0] != MAGIC:
            break
        off += 24 * 8
        np = h[11]
        body = 4 * STATE + np * (8 + 3 * 4096)
        if off + body > len(data):
            break
        st = [data[off + i * STATE: off + (i + 1) * STATE] for i in range(4)]
        off += 4 * STATE
        pages = []
        for _ in range(np):
            a = struct.unpack_from('<Q', data, off)[0]
            off += 8
            pages.append((a, data[off:off + 4096], data[off + 4096:off + 8192], data[off + 8192:off + 12288]))
            off += 12288
        rows.append((h, st[0], st[1], st[2], st[3], pages if want_pages else None))
    return rows


def state_parts(s):
    # fn_replay64.c State: r[16] (0..127), xmm[16][16] (128..383), rip (384), flags (392),
    # mxcsr (400), code (404); sizeof 408
    r = struct.unpack_from('<16Q', s, 0)
    rip, flags = struct.unpack_from('<2Q', s, 384)
    mxcsr, code = struct.unpack_from('<2I', s, 400)
    xmm = [s[128 + 16 * i: 144 + 16 * i] for i in range(16)]
    return r, xmm, rip, flags, mxcsr, code


def page_diffs(pages):
    out = []
    for a, nat, t0, cand in pages:
        ds = [j for j in range(4096) if nat[j] != cand[j]]
        if not ds:
            continue
        # collapse into ranges
        ranges, s, p = [], ds[0], ds[0]
        for j in ds[1:]:
            if j == p + 1:
                p = j
                continue
            ranges.append((s, p))
            s = p = j
        ranges.append((s, p))
        out.append((a, ranges, nat, cand))
    return out


def nt_entries(path):
    txt = open(path).read()
    return {int(m, 16) for m in re.findall(r'UINT64_C\(0x([0-9a-f]+)\),nt_', txt)}


def bundle_entries(path):
    m = json.load(open(path))
    return {int(e['target'], 16) for e in m['entries']}


def fmt_ranges(a, ranges, nat, cand, limit=3):
    parts = []
    for lo, hi in ranges[:limit]:
        w = hi - lo + 1
        parts.append('%x+%x:%d' % (a + lo, w, w))
    return ','.join(parts)


def main(argv):
    if len(argv) < 2:
        print('usage: ntdiff_report64.py OUT.bin [--nt-table F] [--manifest F] [--tsv F]', file=sys.stderr)
        return 2
    args = list(argv[1:])
    nt = set()
    if '--nt-table' in args:
        nt = nt_entries(args[args.index('--nt-table') + 1])
    bnd = set()
    if '--manifest' in args:
        bnd = bundle_entries(args[args.index('--manifest') + 1])
    tsv = None
    if '--tsv' in args:
        tsv = open(args[args.index('--tsv') + 1], 'w')
    path = args[0]
    rows = read_rows64(path, want_pages=True)
    # per entry: class -> rows; mismatch evidence; stop evidence
    per = defaultdict(lambda: defaultdict(int))
    ev = defaultdict(list)
    cand_state_missing = 0
    for h, pre, nat, t0, cand, pages in rows:
        entry, result = h[2], h[5]
        cr, tr, cln = h[9], h[8], h[18]
        if result == 0:
            per[entry]['equal'] += 1
            continue
        if result == 3:
            per[entry]['invalid'] += 1
            continue
        if result == 2:
            per[entry]['native_fault'] += 1
            ev[entry].append('nfault sig=%d addr=%x' % (h[6], h[7]))
            continue
        if result == 4:
            # stop: classify cand_rc
            r, xmm, rip, flags, mxcsr, code = state_parts(cand)
            where = 'nt' if rip in nt else ('bundle' if rip in bnd else 'outside')
            if tr:
                per[entry]['stop_tier0_rc=%d' % tr] += 1
            elif cln:
                per[entry]['stop_lookup_null'] += 1
            elif cr == 2:  # SE_STEPS: model alarm (itimer)
                per[entry]['alarm'] += 1
            else:
                per[entry]['stop_cand_rc=%d@%s' % (cr, where)] += 1
            ev[entry].append('stop rc=%d rip=%x(%s) err=%d' % (cr, rip, where, code))
            continue
        # mismatch: full evidence
        nr, nx, nrip, nflags, nmx, ncode = state_parts(nat)
        cr2, cx, crip, cflags, cmx, ccode = state_parts(cand)
        tr2, tx, trip, tflags, tmx, tcode = state_parts(t0)
        gprs = [GPR[i] for i in range(16) if nr[i] != cr2[i]]
        xmms = ['xmm%d' % i for i in range(16) if nx[i] != cx[i]]
        pds = page_diffs(pages or [])
        pinfo = ';'.join(fmt_ranges(a, rgs, n, c) for a, rgs, n, c in pds[:3])
        extra = []
        if nrip != crip:
            extra.append('rip %x->%x' % (nrip, crip))
        if ncode != ccode:
            extra.append('code %d->%d' % (ncode, ccode))
        # which GPRs differ between native and tier0 too (should be none)
        t0g = [GPR[i] for i in range(16) if nr[i] != tr2[i]]
        ev[entry].append('mm gpr=%s xmm=%s %s %s %s' % (
            ','.join(gprs), ','.join(xmms), pinfo, ' '.join(extra), ('T0DIFF:' + ','.join(t0g)) if t0g else ''))
        per[entry]['mismatch'] += 1
    if tsv:
        tsv.write('entry\tclass\trows\tevidence_first\n')
        for entry in sorted(per):
            for k, v in sorted(per[entry].items()):
                first = next((e for e in ev[entry] if e.startswith(k.split('@')[0][:6])), ev[entry][0] if ev[entry] else '')
                tsv.write('%x\t%s\t%d\t%s\n' % (entry, k, v, first.replace('\t', ' ')))
        tsv.close()
    # summary
    cls = defaultdict(int)
    for entry, d in per.items():
        for k, v in d.items():
            cls[k] += v
    print('rows\t%d\tentries\t%d' % (len(rows), len(per)))
    for k, v in sorted(cls.items(), key=lambda kv: -kv[1]):
        print('%8d\t%s' % (v, k))
    return 0


if __name__ == '__main__':
    raise SystemExit(main(sys.argv))
