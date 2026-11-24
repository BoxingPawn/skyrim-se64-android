"""Fail closed on static TLS in dlopen body DSOs (HOST x86-64 / Android ARM64).

Checks ELF tables directly, so no platform readelf dependency is required.
Android's linker rejects IE references to TLS owned by a dlopened module:
https://android.googlesource.com/platform/bionic/+/HEAD/docs/elf-tls.md
"""
import argparse
import json
import mmap
import struct
from pathlib import Path


def inspect_tls(data):
    def unpack(fmt, offset):
        if offset < 0 or offset + struct.calcsize(fmt) > len(data):
            raise ValueError('truncated ELF table')
        return struct.unpack_from(fmt, data, offset)
    h = unpack('<16sHHIQQQIHHHHHH', 0)
    if h[0][:7] != b'\x7fELF\x02\x01\x01' or h[1] != 3 or h[2] not in (62, 183):
        raise ValueError('little-endian ELF64 HOST/ARM64 shared object required')
    machine, phoff, shoff, phsize, phnum, shsize, shnum = h[2], h[5], h[6], h[9], h[10], h[11], h[12]
    if phsize != 56 or not phnum or not shnum or shsize != 64:
        raise ValueError('complete ELF program/section tables required')
    bad, tls_relocs = [], 0
    # Check dynamic flags independently of relocation tables. A linker may
    # mark static TLS even when a particular relocation is optimized away.
    for i in range(phnum):
        p = unpack('<IIQQQQQQ', phoff + i * phsize)
        if p[0] != 2:
            continue
        if p[5] % 16 or p[2] + p[5] > len(data):
            raise ValueError('invalid dynamic segment')
        for offset in range(p[2], p[2] + p[5], 16):
            tag, value = unpack('<QQ', offset)
            if tag == 0:
                break
            if tag == 30 and value & 0x10:
                bad.append({'kind': 'DF_STATIC_TLS', 'offset': offset})
    for i in range(shnum):
        s = unpack('<IIQQQQIIQQ', shoff + i * shsize)
        if s[1] not in (4, 9):
            continue
        stride = 24 if s[1] == 4 else 16
        if s[9] != stride or s[5] % stride or s[4] + s[5] > len(data):
            raise ValueError('invalid relocation section')
        for offset in range(s[4], s[4] + s[5], stride):
            address, info = unpack('<QQ', offset)
            kind = info & 0xffffffff
            forbidden = kind in (18, 22, 23) if machine == 62 else (539 <= kind <= 559 or kind == 1030)
            if (16 <= kind <= 23 or 34 <= kind <= 36) if machine == 62 else (512 <= kind <= 573 or 1028 <= kind <= 1031):
                tls_relocs += 1
            if forbidden:
                bad.append({'kind': kind, 'address': hex(address), 'offset': offset})
    return {'machine': machine, 'tls_relocations': tls_relocs, 'static_tls': bad, 'pass': not bad}


def require_dynamic_tls(path):
    with Path(path).open('rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        report = inspect_tls(data)
    if not report['pass']:
        raise ValueError('dlopen static TLS forbidden: ' + json.dumps(report['static_tls'][:12]))
    return report


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('elf', nargs='+')
    args = p.parse_args()
    for path in args.elf:
        report = require_dynamic_tls(path)
        print(json.dumps({'path': path, **report}))


if __name__ == '__main__':
    main()
