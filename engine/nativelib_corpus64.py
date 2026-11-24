#!/usr/bin/env python3
"""Private LZ4 differential corpus: synthetic and exact original BSA blocks.

This command writes copyrighted payloads to --output, which MUST be outside
this repository. Public summaries contain sizes/digests only. No game runs.
"""
import argparse
import ctypes
import ctypes.util
import hashlib
import json
from pathlib import Path
import random
import struct
from scan_xwma_bsa import Lz4Frame, read_archive


def generate(output, archive):
    source = Path(__file__).resolve().parent
    if output.resolve() == source or source in output.resolve().parents:
        raise ValueError('corpus must stay outside source tree')
    lib = ctypes.CDLL(ctypes.util.find_library('lz4'))
    lib.LZ4_compress_default.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
    lib.LZ4_decompress_safe.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
    rows = []
    output.parent.mkdir(parents=True, exist_ok=True)
    f = output.open('wb')

    def add(packed, raw, kind):
        f.write(struct.pack('<II', len(packed), len(raw)))
        f.write(packed)
        f.write(raw)
        rows.append(dict(kind=kind, packed_bytes=len(packed), plain_bytes=len(raw),
                         packed_sha256=hashlib.sha256(packed).hexdigest(),
                         plain_sha256=hashlib.sha256(raw).hexdigest()))

    rng = random.Random(523456)
    for n in (0, 1, 12, 13, 31, 255, 1024, 4096, 65536, 262144):
        for pattern in range(4):
            raw = (bytes(n) if pattern == 0 else
                   bytes(i % 251 for i in range(n)) if pattern == 1 else
                   rng.randbytes(n) if pattern == 2 else
                   (b'static-library-contract-'*((n+23)//24+1))[:n])
            bound = n+n//255+16
            dst = ctypes.create_string_buffer(bound)
            size = lib.LZ4_compress_default(raw, dst, n, bound)
            if size <= 0:
                raise ValueError('native compression failed')
            add(dst.raw[:size], raw, 'synthetic-native-lz4')

    for i in range(128):
        n = rng.randrange(32, 65537)
        raw = (rng.randbytes(n) if i % 3 == 0 else
               (rng.randbytes(rng.randrange(1, 256))*65537)[:n])
        bound = n+n//255+16
        dst = ctypes.create_string_buffer(bound)
        size = lib.LZ4_compress_default(raw, dst, n, bound)
        if size <= 0:
            raise ValueError("random compression failed")
        add(dst.raw[:size], raw, "random-native-lz4")

    class Enough(Exception):
        pass

    class Extract(Lz4Frame):
        def decode(self, data, expected):
            raw = super().decode(data, expected)
            if data[:4] != b'\x04\x22\x4d\x18':
                raise ValueError('unexpected frame magic')
            flags = data[4]
            p = 6+(8 if flags & 8 else 0)+(4 if flags & 1 else 0)+1
            word = struct.unpack_from('<I', data, p)[0]
            count = word & 0x7fffffff
            if count and not word & 0x80000000 and not flags & 1:
                packed = data[p+4:p+4+count]
                dst = ctypes.create_string_buffer(4*1024*1024)
                size = lib.LZ4_decompress_safe(packed, dst, len(packed), len(dst))
                if size < 0 or dst.raw[:size] != raw[:size]:
                    raise ValueError('first original frame block differs from native oracle')
                add(packed, dst.raw[:size], 'exact-first-original-bsa-block')
            if sum(r['kind'].startswith('exact') for r in rows) >= 12:
                raise Enough
            return raw

    try:
        read_archive(archive, Extract(), wanted_exts={'.nif', '.hkx', '.txt', '.pex'},
                     visitor=lambda *args: None)
    except Enough:
        pass
    f.close()
    result = dict(rows=rows, original_archive=archive.name,
                  corpus_sha256=hashlib.sha256(output.read_bytes()).hexdigest(),
                  original_game_executed=False)
    output.with_suffix('.json').write_text(json.dumps(result, indent=2)+'\n')
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--archive', type=Path, required=True)
    a = p.parse_args()
    r = generate(a.output, a.archive)
    print(json.dumps(dict(rows=len(r['rows']), original_bsa_rows=sum(
        x['kind'].startswith('exact') for x in r['rows']), corpus_sha256=r['corpus_sha256'])))


if __name__ == '__main__':
    main()
