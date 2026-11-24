#!/usr/bin/env python3
"""Audit packaged DSOs for STATIC-TLS relocations (bionic dlopen compatibility).

input78c stopped ~60 s into the Tab boot (arm C1, 2026-11-11):
    original_CoCreateInstance_audio callsite=0x140cbecb2 ... status=3
    child_frontier ... error=3 tid=65604
The exact failure: original_reverb_load64() (xaudio27_api.c) dlopen()s
libse64_original_reverb.so; the input78b "cheap win c" build gave that DSO
-ftls-model=initial-exec, so it carried R_AARCH64_TLS_TPREL64 relocations
(5 of them, static TLS). Bionic's dynamic linker cannot satisfy static-TLS
relocations for a module loaded AFTER process start (no IE surplus for
dlopen on the device loader), the dlopen fails, original_reverb_load64()
returns SE_TARGET (=3) and cocreate_locked() stops the audio thread - the
C1 evidence line for line. The byte-identical global-dynamic build
(input78/input74e, sha f1c12ed3...) uses R_AARCH64_TLSDESC instead and loads.

bionic's own linker64 is not available on any build host (checked for
input78c), so this gate is the sanctioned readelf form: reject every
static-TLS dynamic relocation in any DSO the driver loads lazily (dlopen):
  R_AARCH64_TLS_TPREL64        initial-exec GOT/offset (the input78c bug)
  R_AARCH64_TLS_TPREL_GLOB_DAT IE GOT entry (defensive; same failure class)
R_AARCH64_TLS_DTPMOD64/DTPREL64/TLSDESC (general/local-dynamic) are dlopen
safe and only reported as notes. Static executables (ET_EXEC linked -static)
may use TPREL freely - they are accepted with a note when passed explicitly
via --dso (the driver-start qemu gate links static binaries on purpose).

Usage: dso_tls_audit64.py --dso lib.so [--dso ...]
                         [--jni-libs dir]      # every *.so under dir (our 12 APK payloads)
                         [--readelf R] [--json out.json]
Exit 0 = PASS, 3 = FAIL, 2 = usage/tool error.
"""
import argparse, json, os, re, subprocess, sys

STATIC_TLS = ('R_AARCH64_TLS_TPREL64', 'R_AARCH64_TLS_TPREL_GLOB_DAT',
              'R_AARCH64_TLS_TPREL', 'R_AARCH64_TLS_TPREL_IRRELATIVE')
DYNAMIC_TLS = ('R_AARCH64_TLS_DTPMOD64', 'R_AARCH64_TLS_DTPREL64', 'R_AARCH64_TLSDESC')

def run(cmd):
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        raise SystemExit('command failed (%d): %s\n%s' % (p.returncode, ' '.join(cmd), p.stderr[-1500:]))
    return p.stdout

def elf_type(readelf, path):
    out = run([readelf, '-hW', path])
    m = re.search(r'Type:\s+(\S+)', out)
    return m.group(1) if m else '?'

def tls_relocations(readelf, path):
    out = run([readelf, '-rW', path])
    rel = {}
    for line in out.splitlines():
        m = re.match(r'([0-9a-f]{8,16})\s+([0-9a-f]{16})\s+(\S+)\s+([0-9a-f]{16})?\s+(\S+)', line)
        if m and m.group(3).startswith('R_AARCH64_TLS'):
            rel.setdefault(m.group(3), []).append(int(m.group(1), 16))
    return rel

def audit(paths, readelf):
    problems, notes, per = [], [], {}
    for path in paths:
        rel = tls_relocations(readelf, path)
        et = elf_type(readelf, path)
        name = os.path.basename(path)
        static = {t: v for t, v in rel.items() if t in STATIC_TLS}
        dynamic = {t: v for t, v in rel.items() if t in DYNAMIC_TLS}
        per[name] = {'type': et, 'static_tls': static, 'dynamic_tls':
                     {t: len(v) for t, v in dynamic.items()}}
        if static and et != 'EXEC':
            problems.append('%s: %d STATIC-TLS relocation(s) %s - bionic cannot dlopen '
                            'a module with initial-exec TLS after process start '
                            '(input78c arm C1 stop class)'
                            % (name, sum(len(v) for v in static.values()),
                               ','.join('%s x%d' % (t, len(v)) for t, v in sorted(static.items()))))
        elif static:
            notes.append('%s: static-TLS relocations allowed (static executable %s)' % (name, et))
        if dynamic:
            notes.append('%s: dynamic-TLS %s (dlopen safe)' % (name,
                            ','.join('%s x%d' % (t, len(v)) for t, v in sorted(dynamic.items()))))
    return problems, notes, per

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dso', action='append', default=[], help='DSO to audit (repeatable)')
    ap.add_argument('--jni-libs', help='audit every *.so under this directory')
    ap.add_argument('--readelf', default='llvm-readelf')
    ap.add_argument('--json')
    ns = ap.parse_args()
    paths = list(ns.dso)
    if ns.jni_libs:
        for root, _, files in os.walk(ns.jni_libs):
            for f in sorted(files):
                if f.endswith('.so'):
                    paths.append(os.path.join(root, f))
    if not paths:
        print('usage: no DSOs given (--dso / --jni-libs)', file=sys.stderr)
        return 2
    problems, notes, per = audit(paths, ns.readelf)
    for n in notes:
        print('note: ' + n)
    for p in problems:
        print('DSO_TLS_AUDIT_FAIL: ' + p)
    verdict = 'DSO_TLS_AUDIT_PASS' if not problems else 'DSO_TLS_AUDIT_FAIL'
    print(verdict + ' (%d DSOs)' % len(paths))
    if ns.json:
        open(ns.json, 'w').write(json.dumps({'verdict': verdict, 'dsos': per,
                                             'problems': problems, 'notes': notes}, indent=2) + '\n')
    return 0 if not problems else 3

if __name__ == '__main__':
    sys.exit(main())
