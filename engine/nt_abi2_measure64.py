#!/usr/bin/env python3
"""Static publish/reload census at NT->NT direct call sites of generated NT units (R21 ntabi2 step 1).

Parses the emitted v1 text of `nt_unit_*.c` (private, read-only): every direct NT->NT call site
publishes its dirty units (`C->r[i]=L.r[i];` / `memcpy(C->xmm[i],L.xmm[i],16);`) before the call and
reloads its live-out units (`L.r[i]=C->r[i];` / `memcpy(L.xmm[i],C->xmm[i],16);` / `L.mxcsr=C->mxcsr;`)
after it. Counts per site: GPR stores/loads, XMM 16-byte memcpys, the callee-saved share (RBX,RBP,RDI,
RSI,R12-R15 = units 3,5,6,7,12-15; XMM6-15), and an ARM instruction estimate (GPR op = 1, XMM memcpy16
= 2). Output: aggregate distributions + per-site TSV (caller, callee, counts, estimate).

Usage: nt_abi2_measure64.py SRC_DIR OUT.tsv [hot.txt]   (hot.txt = one 0xADDR per line, per-function table)
"""
import re, sys, json, glob
from collections import Counter, defaultdict

CS_GPR = {3,5,6,7,12,13,14,15}
CS_XMM = set(range(6,16))

SITE = re.compile(r'L\.r\[4\]-=8;sn_store\(c,L\.r\[4\],UINT64_C\(0x[0-9a-f]+\),8\);'
                  r'(?P<pub>(?:C->r\[\d+\]=L\.r\[\d+\];|memcpy\(C->xmm\[\d+\],L\.xmm\[\d+\],16\);)*)'
                  r'rc=nt_(?P<tgt>[0-9a-f]+)\(C\);'
                  r'if\(NT_UNLIKELY\(rc\|\(C->rip!=UINT64_C\(0x[0-9a-f]+\)\)\)\)return nt_bubble64\(C,rc,UINT64_C\(0x[0-9a-f]+\)\);'
                  r'(?P<rel>(?:L\.r\[\d+\]=C->r\[\d+\];|memcpy\(L\.xmm\[\d+\],C->xmm\[\d+\],16\);|L\.mxcsr=C->mxcsr;)*)')
FN = re.compile(r'NT_FN int nt_([0-9a-f]+)\(SeCpu \*C\)\{')

def parse(path):
    out = []
    cur = None
    for line in open(path, errors='replace'):
        m = FN.search(line)
        if m:
            cur = m.group(1); continue
        for s in SITE.finditer(line):
            pub_g = [int(x) for x in re.findall(r'C->r\[(\d+)\]=L\.r\[\d+\];', s.group('pub'))]
            pub_x = [int(x) for x in re.findall(r'memcpy\(C->xmm\[(\d+)\]', s.group('pub'))]
            rel_g = [int(x) for x in re.findall(r'L\.r\[(\d+)\]=C->r\[\d+\];', s.group('rel'))]
            rel_x = [int(x) for x in re.findall(r'memcpy\(L\.xmm\[(\d+)\]', s.group('rel'))]
            out.append((cur, s.group('tgt'), pub_g, pub_x, rel_g, rel_x))
    return out

def main():
    srcdir = sys.argv[1]
    rows = []
    for p in sorted(glob.glob(srcdir + '/nt_unit_*.c')):
        rows.extend(parse(p))
    # distribution
    hist_pub, hist_rel, hist_cs = Counter(), Counter(), Counter()
    reg_pub, reg_rel = Counter(), Counter()
    xmm_pub, xmm_rel = Counter(), Counter()
    est = 0
    per_fn = defaultdict(lambda: [0,0,0,0,0,0])  # sites, pub_g, pub_x, rel_g, rel_x, est
    for caller, tgt, pg, px, rg, rx in rows:
        hist_pub[len(pg)] += 1; hist_rel[len(rg)] += 1
        csg = sum(1 for i in pg if i in CS_GPR); csx = sum(1 for i in px if i in CS_XMM)
        hist_cs[(csg+csx)] += 1
        for i in pg: reg_pub[i] += 1
        for i in rg: reg_rel[i] += 1
        for i in px: xmm_pub[i] += 1
        for i in rx: xmm_rel[i] += 1
        e = len(pg) + 2*len(px) + len(rg) + 2*len(rx) + (1 if 'L.mxcsr=C->mxcsr' else 0)
        est += len(pg)+2*len(px)+len(rg)+2*len(rx)
        v = per_fn[caller]; v[0]+=1; v[1]+=len(pg); v[2]+=len(px); v[3]+=len(rg); v[4]+=len(rx)
        v[5]+=len(pg)+2*len(px)+len(rg)+2*len(rx)
    print('sites', len(rows))
    print('total publish GPR stores', sum(reg_pub.values()), 'reload GPR loads', sum(reg_rel.values()))
    print('total publish XMM memcpy16', sum(xmm_pub.values()), 'reload XMM memcpy16', sum(xmm_rel.values()))
    print('est ARM instr on pub/rel per-site total', est, 'mean', est/max(1,len(rows)))
    print('publish-GPR-count hist', dict(sorted(hist_pub.items())))
    print('reload-GPR-count hist', dict(sorted(hist_rel.items())))
    print('callee-saved publish units per site hist', dict(sorted(hist_cs.items())))
    print('publish per GPR', dict(sorted(reg_pub.items())))
    print('reload per GPR', dict(sorted(reg_rel.items())))
    print('publish per XMM', dict(sorted(xmm_pub.items())))
    print('reload per XMM', dict(sorted(xmm_rel.items())))
    # per-site TSV
    with open(sys.argv[2], 'w') as f:
        f.write('caller\tcallee\tpub_gpr\tpub_xmm\trel_gpr\trel_xmm\tpub_cs_gpr\tpub_cs_xmm\trel_cs_gpr\trel_cs_xmm\test_arm\n')
        for caller, tgt, pg, px, rg, rx in rows:
            f.write(f'0x{caller}\t0x{tgt}\t{len(pg)}\t{len(px)}\t{len(rg)}\t{len(rx)}\t'
                    f'{sum(1 for i in pg if i in CS_GPR)}\t{sum(1 for i in px if i in CS_XMM)}\t'
                    f'{sum(1 for i in rg if i in CS_GPR)}\t{sum(1 for i in rx if i in CS_XMM)}\t'
                    f'{len(pg)+2*len(px)+len(rg)+2*len(rx)}\n')
    if len(sys.argv) > 3:
        hot_table(rows, sys.argv[3])
    return rows, per_fn


def hot_table(rows, path):
    # Per-function table for the hot functions given as addresses in `path`
    # (one 0x... per line, matched against the CALLER of each NT->NT site).
    try:
        fns = [int(l.strip(), 16) for l in open(path)
               if l.strip().startswith('0x')]
    except OSError:
        return
    agg = defaultdict(lambda: [0, 0, 0, 0])  # sites, est, max_est, cs_units
    for caller, tgt, pg, px, rg, rx in rows:
        e = len(pg) + 2*len(px) + len(rg) + 2*len(rx)
        cs = sum(1 for i in pg if i in CS_GPR) + sum(1 for i in px if i in CS_XMM) \
           + sum(1 for i in rg if i in CS_GPR) + sum(1 for i in rx if i in CS_XMM)
        v = agg[caller]; v[0] += 1; v[1] += e; v[2] = max(v[2], e); v[3] += cs
    print('fn\tn_sites\tmean_est_arm\tmax_est_arm\tmean_cs_units')
    for f in fns:
        k = f'{f:x}'
        if k not in agg:
            print(f'0x{f:x}\tNOT-NT-OR-NO-CALLS\t0\t0\t0')
            continue
        v = agg[k]
        print(f'0x{f:x}\t{v[0]}\t{v[1]/v[0]:.1f}\t{v[2]}\t{v[3]/v[0]:.1f}')


if __name__ == '__main__':
    main()
