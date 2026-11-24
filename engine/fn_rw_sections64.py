#!/usr/bin/env python3
"""Emit writable PE section intervals for the fn/havok capsule replay tools.

Reads the pinned loaded PE image, prints one "<hex-address> <hex-size>" pair
per section with IMAGE_SCN_MEM_WRITE (0x80000000), page-aligned and covering
the full virtual size (BSS tails included). Those intervals stay unmapped in
the replay harness except for pages captured in a capsule row.
"""
import struct
import sys

BASE = 0x140000000
MEM_WRITE = 0x80000000


def rw_sections64(data):
    if len(data) < 0x40 or data[:2] != b'MZ':
        raise ValueError('not a PE image')
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    if data[pe:pe + 4] != b'PE\0\0':
        raise ValueError('bad PE signature')
    machine, nsec, _, _, _, opt_size, _ = struct.unpack_from('<HHIIIHH', data, pe + 4)
    if machine != 0x8664:
        raise ValueError('not AMD64')
    table = pe + 24 + opt_size
    out = []
    for i in range(nsec):
        off = table + 40 * i
        name = data[off:off + 8].rstrip(b'\0').decode('ascii', 'replace')
        vsize, vaddr, rsize, _rptr = struct.unpack_from('<IIII', data, off + 8)
        chars = struct.unpack_from('<I', data, off + 36)[0]
        if not chars & MEM_WRITE:
            continue
        size = max(vsize, rsize)
        size = (size + 0xFFF) & ~0xFFF
        out.append((BASE + vaddr, size, name))
    return out


def main(argv):
    if len(argv) != 2:
        print('usage: fn_rw_sections64.py IMAGE', file=sys.stderr)
        return 2
    data = open(argv[1], 'rb').read()
    for addr, size, name in rw_sections64(data):
        print('%x %x' % (addr, size))
    return 0


if __name__ == '__main__':
    raise SystemExit(main(sys.argv))
