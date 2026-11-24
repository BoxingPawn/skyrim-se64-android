#!/usr/bin/env python3
"""C4: attribute qemu-aarch64 -d exec trace lines to benchmark bodies (docs/SE64-HOTROOTS.md).

  hb_qcount64.py <trace.log> <ranges.txt> <bench-res.txt> [base-hex]

<ranges.txt>: 'lo hi name' per body from bench_hotroots64.py ranges (guest link vaddrs).
<bench-res.txt>: the harness stdout of the SAME run (steps per body).
Trace line: 'Trace 0: <pc> [cflags/pc/num_insns/flags] sym' -- the 3rd field is the TB's
instruction count; a TB is charged to the body whose range contains its pc.
"""
import re, sys

def main():
    log, ranges, res = sys.argv[1:4]
    base = int(sys.argv[4], 16) if len(sys.argv) > 4 else 0
    rs = []
    for line in open(ranges):
        lo, hi, name = line.split()
        rs.append((int(lo, 16) + base, int(hi, 16) + base, name))
    rs.sort()
    steps = {}
    for line in open(res):
        p = line.split()
        if p and re.fullmatch(r'[0-9a-f]{9,16}', p[0]):
            steps['se_f_' + p[0]] = int(p[2])
    import bisect
    los = [r[0] for r in rs]
    cnt = {r[2]: [0, 0] for r in rs}   # name -> [insns, tbs]
    unparsed = tot_i = tot_l = 0
    for line in open(log):
        m = re.match(r'Trace \d+: 0?x?([0-9a-f]+) \[[0-9a-f]+/[0-9a-f]+/(\d+)/', line)
        if not m:
            continue
        pc, n = int(m.group(1), 16), int(m.group(2))
        tot_i += n; tot_l += 1
        i = bisect.bisect_right(los, pc) - 1
        if i >= 0 and pc < rs[i][1]:
            cnt[rs[i][2]][0] += n; cnt[rs[i][2]][1] += 1
        else:
            unparsed += n
    print('body\tsteps\texec_insns\tinsns/step\ttbs')
    ts = ti = 0
    for name, (insns, tbs) in sorted(cnt.items()):
        s = steps.get(name, 0); ts += s; ti += insns
        print('%s\t%d\t%d\t%.1f\t%d' % (name[5:], s, insns, insns / s if s else 0.0, tbs))
    print('BODIES_TOTAL\t%d\t%d\t%.1f\t(trace: %d insns, %d TBs, non-body %d)' %
          (ts, ti, ti / ts if ts else 0.0, tot_i, tot_l, unparsed))

if __name__ == '__main__':
    main()
