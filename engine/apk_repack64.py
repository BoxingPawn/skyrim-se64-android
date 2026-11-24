#!/usr/bin/env python3
"""Repack a signed base APK with replaced/added native libraries (driver-only candidates).

Every lib/*.so is stored uncompressed and 16 KiB aligned (Android 15+ page-size readiness and
extractNativeLibs=false loading); old v1 signature files are dropped; sign the result with
apksigner afterwards (our pinned key). Fails closed if a --replace target is absent or an --add
target already exists. Verifies the alignment of the written file.

  apk_repack64.py BASE.apk OUT.apk --replace lib/arm64-v8a/libX.so=PATH ... --add lib/arm64-v8a/libY.so=PATH ...
"""
import argparse, hashlib, json, struct, sys, zipfile


def aligned_extra(offset, filename, alignment):
    b = offset + 30 + len(filename.encode('utf-8'))
    pad = (-b) % alignment
    if pad and pad < 4:
        pad += alignment
    return struct.pack('<HH', 0xD935, pad - 4) + b'\0' * (pad - 4) if pad else b''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('base')
    ap.add_argument('out')
    ap.add_argument('--replace', action='append', default=[])
    ap.add_argument('--add', action='append', default=[])
    a = ap.parse_args()
    rep = dict(x.split('=', 1) for x in a.replace)
    add = dict(x.split('=', 1) for x in a.add)
    zin = zipfile.ZipFile(a.base)
    names = {i.filename for i in zin.infolist()}
    for n in rep:
        if n not in names:
            sys.exit(f'--replace target not in base: {n}')
    for n in add:
        if n in names:
            sys.exit(f'--add target already in base: {n}')
    zout = zipfile.ZipFile(a.out, 'w', zipfile.ZIP_STORED)
    report = {}
    items = list(zin.infolist()) + [None] * len(add)
    added = list(add.items())
    for it in zin.infolist():
        n = it.filename
        if n.startswith('META-INF/') and (n.endswith('.SF') or n.endswith('.RSA') or n.endswith('.EC') or n == 'META-INF/MANIFEST.MF'):
            continue
        data = open(rep[n], 'rb').read() if n in rep else zin.read(n)
        zi = zipfile.ZipInfo(n, it.date_time)
        zi.external_attr = it.external_attr
        if n.startswith('lib/') or n in ('AndroidManifest.xml', 'resources.arsc') or it.compress_type == zipfile.ZIP_STORED:
            zi.compress_type = zipfile.ZIP_STORED
            zi.extra = aligned_extra(zout.fp.tell(), n, 16384 if n.endswith('.so') else 4)
            zout.writestr(zi, data, zipfile.ZIP_STORED)
        else:
            zout.writestr(zi, data, zipfile.ZIP_DEFLATED)
        if n in rep:
            report[n] = hashlib.sha256(data).hexdigest()
    for n, path in added:
        data = open(path, 'rb').read()
        zi = zipfile.ZipInfo(n, (2026, 11, 14, 0, 0, 0))
        is_exec = n.endswith('/libse64_driver_exec.so') or n.endswith('/libse64_coop_sidecar.so')
        zi.external_attr = (0o755 if is_exec else 0o644) << 16
        zi.compress_type = zipfile.ZIP_STORED
        zi.extra = aligned_extra(zout.fp.tell(), n, 16384)
        zout.writestr(zi, data, zipfile.ZIP_STORED)
        report[n] = hashlib.sha256(data).hexdigest()
    zout.close()
    z = zipfile.ZipFile(a.out)
    f = open(a.out, 'rb')
    for it in z.infolist():
        f.seek(it.header_offset)
        h = f.read(30)
        nl, el = struct.unpack('<HH', h[26:30])
        off = it.header_offset + 30 + nl + el
        if it.filename.endswith('.so'):
            assert it.compress_type == 0 and off % 16384 == 0, (it.filename, off % 16384)
    print(json.dumps({'entries': len(z.infolist()), 'changed': report, 'aligned16k': True}))


if __name__ == '__main__':
    main()
