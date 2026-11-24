#!/usr/bin/env python3
"""Weak-undefined symbol gate for shipped SE64 body bundles (input80b rule, ROOT NOTE
2026-11-12 00:05 CET).

A weak-undefined FUNCTION in libse64bodybaseline.so / libse64bodybundle.so is a null
function pointer unless something defines it at load time: the input80 device crash was
exactly `se_t2n_resolve64` (weak, undefined everywhere, called unguarded from the first
indirect tier2n call site -> SIGSEGV pc=0 three seconds after launch).

This gate refuses any weak-undefined FUNC unless one of:
  driver   the shipped DRIVER .so defines it in its dynamic symbol table (the loader
           resolves it before any body runs), or
  allow    the symbol is in the allowlist AND its every reference in the bundle SOURCE
           tree (--src-dir) matches the entry's guard regex (e.g. `&sym&&`, `&sym?`),
           i.e. the emission provably never calls it through a null pointer, or
  allow-manual (opt-in only) a reviewed manual entry; recorded as a deviation.

Weak-undefined DATA objects are reported but do not fail the gate (their addresses are
compared, never called; se_t2_arena_lo64/hi64 & se_mem_epoch64 are the known pair).

usage: weak_undef_gate64.py --libs L1.so [L2.so ...] --driver D.so [--src-dir DIR]
       [--allow weak_allow64.json] [--readelf PATH] [--json OUT] [-v]
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path


def strip_comments64(text):
    """Blank out // and /* */ comments, preserving newlines (scanner fix, present1:
    t2e's line scan flagged a doc-comment mentioning se_region_persist_mode64; a
    comment is not a reference and stripping cannot hide code, only prose)."""
    tokens = r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^"\\])*\'|/\*.*?\*/|//[^\n]*'
    return re.sub(tokens, lambda m: ('\n' * m[0].count('\n'))
                  if m[0].startswith(('/*', '//')) else m[0], text, flags=re.S)


def dynsyms(readelf, path):
    """{name: (type, bind, ndx)} from the dynamic symbol table."""
    out = subprocess.run([readelf, '--dyn-syms', str(path)],
                         capture_output=True, text=True, check=True).stdout
    syms = {}
    for ln in out.splitlines():
        m = re.match(r'\s*\d+:\s+[0-9a-f]+\s+\d+\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)', ln)
        if m:
            typ, bind, _vis, ndx, name = m.groups()
            name = name.split('@')[0]
            syms.setdefault(name, (typ, bind, ndx))
    return syms


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument('--libs', nargs='+', required=True)
    ap.add_argument('--driver', required=True)
    ap.add_argument('--src-dir', default=None)
    ap.add_argument('--allow', default=None)
    ap.add_argument('--allow-manual', action='store_true')
    ap.add_argument('--readelf', default='llvm-readelf')
    ap.add_argument('--json', default=None)
    ap.add_argument('-v', '--verbose', action='store_true')
    a = ap.parse_args()

    allow = {}
    if a.allow and Path(a.allow).is_file():
        allow = json.loads(Path(a.allow).read_text())

    drv = dynsyms(a.readelf, a.driver)
    drv_defined = {n for n, (t, b, ndx) in drv.items() if ndx != 'UND'}

    failures, ok, data_notes, report = [], [], [], {}
    for lib in a.libs:
        syms = dynsyms(a.readelf, lib)
        weak_undef = sorted(n for n, (t, b, ndx) in syms.items()
                            if ndx == 'UND' and b == 'WEAK')
        rows = []
        for name in weak_undef:
            typ, _bind, _ndx = syms[name]
            # The NDK/lld dynsym carries weak-undefined functions as NOTYPE (observed:
            # se_t2n_resolve64, the input80 crasher).  FUNC and NOTYPE are both
            # potentially callable -> must be proven; OBJECT data are address-compared
            # only -> note.
            if typ not in ('FUNC', 'NOTYPE'):
                data_notes.append(f'{Path(lib).name}: {name} (weak-undef {typ}, not called)')
                continue
            if name in drv_defined:
                ok.append(f'{Path(lib).name}: {name} (defined in driver .dynsym)')
                rows.append({'symbol': name, 'verdict': 'driver-defined'})
                continue
            ent = allow.get(name)
            if ent is None:
                failures.append(f'{Path(lib).name}: {name} weak-undefined FUNC, not in '
                                f'driver exports, no allowlist entry')
                rows.append({'symbol': name, 'verdict': 'FAIL unproven'})
                continue
            if ent.get('proof') == 'manual':
                if a.allow_manual:
                    ok.append(f'{Path(lib).name}: {name} (manual: {ent.get("reason", "")})')
                    rows.append({'symbol': name, 'verdict': 'manual-allowed'})
                else:
                    failures.append(f'{Path(lib).name}: {name} manual entry needs '
                                    '--allow-manual')
                    rows.append({'symbol': name, 'verdict': 'FAIL manual not confirmed'})
                continue
            if ent.get('proof') != 'guarded-ref':
                failures.append(f'{Path(lib).name}: {name} unknown proof {ent.get("proof")}')
                continue
            guard = re.compile(ent['guard_regex'])
            bad, total = [], 0
            if a.src_dir:
                for src in Path(a.src_dir).rglob('*'):
                    if src.suffix not in ('.c', '.h'):
                        continue
                    try:
                        text = src.read_text(errors='replace')
                    except OSError:
                        continue
                    for i, ln in enumerate(strip_comments64(text).splitlines(), 1):
                        if name in ln:
                            total += 1
                            if not guard.search(ln):
                                bad.append(f'{src.name}:{i}: {ln.strip()[:120]}')
            if not a.src_dir:
                failures.append(f'{Path(lib).name}: {name} guarded-ref proof needs --src-dir')
            elif bad or total == 0:
                failures.append(f'{Path(lib).name}: {name} {len(bad)}/{total} references '
                                f'unguarded' + ('; first: ' + bad[0] if bad else
                                                '; NO reference found (symbol must come '
                                                'from a header; re-check)'))
            else:
                ok.append(f'{Path(lib).name}: {name} (all {total} source references match '
                          f'guard {ent["guard_regex"]!r})')
                rows.append({'symbol': name, 'verdict': 'guarded',
                             'references': total})
        report[Path(lib).name] = rows

    print(f'weak_undef_gate64: driver={Path(a.driver).name} '
          f'({len(drv_defined)} defined FUNC exports)')
    for line in ok:
        print(f'  OK    {line}')
    for line in data_notes:
        print(f'  NOTE  {line}')
    for line in failures:
        print(f'  FAIL  {line}', file=sys.stderr)
    verdict = 'WEAK_UNDEF_GATE_PASS' if not failures else 'WEAK_UNDEF_GATE_FAIL'
    print(verdict)
    if a.json:
        Path(a.json).write_text(json.dumps(
            {'verdict': verdict, 'failures': failures, 'ok': ok, 'data_notes': data_notes,
             'per_lib': report}, indent=1))
    return 0 if not failures else 1


if __name__ == '__main__':
    main()
