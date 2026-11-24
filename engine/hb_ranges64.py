#!/usr/bin/env python3
"""C4b: body ranges (guest link vaddr lo hi per se_f_* root) read from the symtab of the EXACT
benchmark executable that is about to be run.

`bench_hotroots64.py ranges` shells out to llvm-nm and unions *all* se_f_* symbols of a body object,
so a stale ranges file (from an older link, or a body object that carries more than one se_f_* symbol)
silently shifts or widens the attribution windows and then charges harness/libc code to a body. This
tool resolves each root's own symbol in the same ELF (no external tools, no address arithmetic) and
refuses roots that are missing or have no size.

  hb_ranges64.py <exe> [root ...]        # roots from argv (hex, any case) or, without args, every se_f_*
"""
import struct, sys


def symbols(path):
    d = open(path, 'rb').read()
    shoff, = struct.unpack_from('<Q', d, 0x28)
    shentsize, shnum = struct.unpack_from('<HH', d, 0x3A)
    out = {}
    for i in range(shnum):
        o = shoff + i * shentsize
        sh_type, = struct.unpack_from('<I', d, o + 4)
        if sh_type != 2:                      # SHT_SYMTAB
            continue
        sh_offset, sh_size, sh_link, = struct.unpack_from('<QQI', d, o + 0x18)
        str_off, = struct.unpack_from('<Q', d, shoff + sh_link * shentsize + 0x18)
        for j in range(sh_size // 24):
            e = sh_offset + j * 24
            st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from('<IBBHQQ', d, e)
            if st_shndx == 0 or not st_size:
                continue
            n = d[str_off + st_name:d.index(b'\0', str_off + st_name)].decode('latin-1')
            if n.startswith('se_f_'):
                out[n] = (st_value, st_size)
    return out


def main():
    exe = sys.argv[1]
    want = [int(a, 16) for a in sys.argv[2:]] or None
    syms = symbols(exe)
    rows, missing = [], []
    for name, (v, sz) in syms.items():
        root = int(name[5:], 16)
        if want is None or root in want:
            rows.append((v, v + sz, name))
    if want:
        for r in want:
            if 'se_f_%x' % r not in syms:
                missing.append('%x' % r)
    rows.sort()
    for lo, hi, name in rows:
        print('%x %x %s' % (lo, hi, name))
    if missing:
        print('# missing roots (no sized se_f_* symbol): %s' % ' '.join(missing), file=sys.stderr)
    # overlapping windows would charge one body's code to another: report, do not hide
    for a, b in zip(rows, rows[1:]):
        if b[0] < a[1]:
            print('# OVERLAP %s..%x and %s' % (a[2], a[1], b[2]), file=sys.stderr)


if __name__ == '__main__':
    main()
