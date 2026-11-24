#!/usr/bin/env python3
"""Aggregate fn_replay64 binary row logs across capture streams.

Reads one or more replay OUT.bin files (u64[24] header rows, see fn_replay64.c)
and prints per-file and combined classification counts plus distinct-function
counts and first-difference fields for any mismatches. Result codes: 0 equal,
1 mismatch, 2 native-fault, 3 invalid, 4 stop.
"""
import struct
import sys

MAGIC = 0x5345464E52504C31
NAMES = ('equal', 'mismatch', 'native_fault', 'invalid', 'stop')
FIELDS = {i: 'gpr%d' % i for i in range(1, 17)}
FIELDS.update({i: 'xmm%d' % (i - 16) for i in range(17, 33)})
FIELDS.update({33: 'rip', 34: 'flags', 35: 'mxcsr', 36: 'status', 64: 'page'})


def read_rows64(path):
    data = open(path, 'rb').read()
    off = 0
    rows = []
    while off + 24 * 8 <= len(data):
        h = struct.unpack_from('<24Q', data, off)
        if h[0] != MAGIC:
            break
        off += 24 * 8
        np = h[11]
        body = 4 * 408 + np * (8 + 3 * 4096)
        if off + body > len(data):
            break
        rows.append(h)
        off += body
    return rows


def main(argv):
    if len(argv) < 2:
        print('usage: fn_replay_report64.py OUT.bin [...]', file=sys.stderr)
        return 2
    total = {}
    entries = set()
    mismatch_fields = {}
    for path in argv:
        rows = read_rows64(path)
        counts = [0] * 5
        for h in rows:
            counts[h[5]] += 1
            entries.add(h[2])
            if h[5] == 1:
                key = (FIELDS.get(h[12], 'field%d' % h[12]), h[13])
                mismatch_fields[key] = mismatch_fields.get(key, 0) + 1
        total[path] = counts
        print('%s\trows=%d\tequal=%d\tmismatch=%d\tnative_fault=%d\tinvalid=%d\tstop=%d\tdistinct_so_far=%d'
              % (path, len(rows), *counts, len(entries)))
    combined = [sum(t[i] for t in total.values()) for i in range(5)]
    print('combined\trows=%d\tequal=%d\tmismatch=%d\tnative_fault=%d\tinvalid=%d\tstop=%d\tdistinct_entries=%d'
          % (sum(combined), *combined, len(entries)))
    if mismatch_fields:
        print('mismatch_first_fields:')
        for (name, pair), n in sorted(mismatch_fields.items(), key=lambda kv: -kv[1]):
            print('  %s(pair=%d)\t%d' % (name, pair, n))
    return 0


if __name__ == '__main__':
    raise SystemExit(main(sys.argv))
