#!/usr/bin/env python3
"""Attribute a simpleperf/perf.data cycle profile of the SE64 driver to bundle compile units and their
optimisation class (CODEGEN12). Pure parser of the standard PERFILE2 container (no simpleperf binary needed):
MMAP/MMAP2 records give the executable maps, samples are (ip, period) with sample_type IP|TID|TIME|ID|CPU|PERIOD.
usage: perf_units64.py <perf.data> <unstripped-baseline.so> <baseline-compile-report.json> [--top N]
Output is a summary (shares by class / dso); no raw samples are printed. Scope: sampled leaf PCs only."""
import argparse, bisect, collections, json, struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from hot_units64 import elf_owners

def records(d):
    magic, size, attr_size = struct.unpack_from('<8sQQ', d, 0)
    if magic != b'PERFILE2': raise ValueError('not a PERFILE2 container')
    attr_off, attr_sz = struct.unpack_from('<QQ', d, 24)
    data_off, data_sz = struct.unpack_from('<QQ', d, 40)
    typ, asz, config, period, sample_type, read_format = struct.unpack_from('<IIQQQQ', d, attr_off)
    want = 0x1 | 0x2 | 0x4 | 0x40 | 0x80 | 0x100
    if sample_type != want: raise ValueError('unexpected sample_type %#x' % sample_type)
    p, end = data_off, data_off + data_sz
    while p < end:
        t, misc, sz = struct.unpack_from('<IHH', d, p)
        yield t, misc, d[p + 8:p + sz]
        p += sz

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('perf'); ap.add_argument('elf'); ap.add_argument('report')
    ap.add_argument('--top', type=int, default=12); a = ap.parse_args()
    d = Path(a.perf).read_bytes()
    maps = []   # (start, end, pgoff, filename)
    samples = []
    for t, misc, body in records(d):
        if t == 10:      # MMAP2: pid tid addr len pgoff maj min ino ino_gen prot flags filename
            pid, tid, addr, ln, pgoff = struct.unpack_from('<IIQQQ', body, 0)
            name = body[64:].split(b'\0')[0].decode(errors='replace')
            maps.append((addr, addr + ln, pgoff, name))
        elif t == 1:     # MMAP: pid tid addr len pgoff filename
            pid, tid, addr, ln, pgoff = struct.unpack_from('<IIQQQ', body, 0)
            name = body[32:].split(b'\0')[0].decode(errors='replace')
            maps.append((addr, addr + ln, pgoff, name))
        elif t == 9:     # SAMPLE: ip tid(pid,tid) time id cpu(cpu,res) period
            ip, pid, tid, time, sid, cpu, res, period = struct.unpack_from('<QIIQQIIQ', body, 0)
            samples.append((ip, tid, period))
    maps.sort()
    starts = [m[0] for m in maps]
    report = json.loads(Path(a.report).read_text())
    cls = {}
    for e in report['objects']:
        s = ' '.join(e['flags']); inl = '-fno-inline-functions' not in s
        cls[e['source']] = ('hot-' + e['optimization'][1:] + ('-inline' if inl else '-outlined')) if e['hot_unit'] else 'cold' + e['optimization']
    extents = elf_owners(a.elf, report)
    if isinstance(extents, tuple): extents = extents[0]
    ex_start = [x[0] for x in extents]
    # ELF load segments (vaddr<->offset) for the baseline library
    f = open(a.elf, 'rb'); hdr = f.read(64)
    phoff, = struct.unpack_from('<Q', hdr, 32); phentsize, phnum = struct.unpack_from('<HH', hdr, 54)
    f.seek(phoff); loads = []
    for i in range(phnum):
        ph = struct.unpack('<IIQQQQQQ', f.read(phentsize))
        if ph[0] == 1: loads.append((ph[2], ph[3], ph[5]))   # offset, vaddr, filesz
    byclass = collections.Counter(); bydso = collections.Counter(); byunit = collections.Counter(); byfunc = collections.Counter(); bysplit = collections.Counter()
    total = 0
    for ip, tid, period in samples:
        total += period
        i = bisect.bisect_right(starts, ip) - 1
        if i < 0 or ip >= maps[i][1]:
            bydso['unmapped'] += period; continue
        addr, end, pgoff, name = maps[i]
        base = name.rsplit('/', 1)[-1]
        bydso[base] += period
        if base == 'libse64bodybaseline.so':
            off = ip - addr + pgoff
            va = next((v + off - o for o, v, sz in loads if o <= off < o + sz), None)
            if va is None: byclass['bundle:no-vaddr'] += period; continue
            j = bisect.bisect_right(ex_start, va) - 1
            if j >= 0 and va < extents[j][1]:
                unit, fn = extents[j][2], extents[j][3]
                c = cls.get(unit, 'unknown'); byclass[c] += period; byunit[unit] += period; byfunc[fn] += period
                bysplit[(c, 'body' if fn.startswith(('se_f_', 'se_body_')) else 'outlined-helper')] += period
            else: byclass['bundle:unowned'] += period
    helper = sum(v for k, v in byfunc.items() if not k.startswith(('se_f_', 'se_body_')))
    bodies = sum(v for k, v in byfunc.items() if k.startswith(('se_f_', 'se_body_')))
    byname = collections.Counter()
    for (k, v) in byfunc.items():
        if not k.startswith(('se_f_', 'se_body_')): byname[k] += v
    out = dict(total_period=total,
               bundle_body_functions_percent_of_process=round(100 * bodies / total, 2),
               bundle_outlined_helper_functions_percent_of_process=round(100 * helper / total, 2),
               class_split_percent_of_process={'%s/%s' % k: round(100 * v / total, 2) for k, v in sorted(bysplit.items())},
               top_outlined_helpers=[(k, round(100 * v / total, 2)) for k, v in byname.most_common(16)], samples=len(samples),
               by_dso_percent={k: round(100 * v / total, 2) for k, v in bydso.most_common(10)},
               bundle_class_percent_of_process={k: round(100 * v / total, 2) for k, v in byclass.most_common()},
               top_units=[(u, cls.get(u), round(100 * v / total, 2)) for u, v in byunit.most_common(a.top)],
               top_functions=[(u, round(100 * v / total, 2)) for u, v in byfunc.most_common(a.top)])
    print(json.dumps(out, indent=1))
main()
