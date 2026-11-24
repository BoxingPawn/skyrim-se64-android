#!/usr/bin/env python3
"""Four-way isolated ORIGINAL-kernel benchmark: checked / window / managed / hwmem.

Reuses the prepare step of benchmark_original_memory64.py (three original post-prefix kernels
lifted from the user's private image into an owned directory OUTSIDE the checkout).
Profiles (all built from the same canonical private C, same compiler flags, same harness):
  checked  cached-TLS bodies, canonical se_load/se_store lookup (pre-window baseline)
  window   production default of input66: cached TLS + epoch/persistent/fast region windows
  managed  managed identity helpers (live descriptor lookup on every hit)
  hwmem    managed identity helpers + SE64_HWMEM64 fast path; the harness arms the profile
  hwinline hwmem inline form: asm-goto load/store at the site + se_hw_ex fault table (no calls)
  raw      CEILING only: direct_memory64.h raw scalar accesses, no validation of any kind, no fault recovery
  raw_noobs / raw_noobs_nostep  WHAT-IF diagnostics (NOT semantics-preserving): additionally drop the per-instruction
           observer call / the per-instruction se_step error+limit+safepoint test (steps still counted)
Every run dumps the full CPU+memory state; all four must be byte-equal. Not a game continuation.
"""
import argparse, hashlib, json, os, shutil, statistics, subprocess, sys
from pathlib import Path
import benchmark_original_memory64 as B

ROOT = B.ROOT
PROFILES = ('checked', 'window', 'managed', 'hwmem', 'hwinline', 'raw', 'raw_noobs', 'raw_noobs_nostep')
FILES = ('managed_identity64.h', 'managed_identity64.c', 'runtime.h', 'direct_memory64.h', 'direct_memory64.c',
         'identity_access64.S', 'region_epoch64.h', 'region_sites64.h', 'region_lookup64.h')
import re

WINDOW_FLAGS = ['-DSE64_REGION_INDEX=1', '-DSE64_REGION_EPOCH64=1', '-DSE64_REGION_PERSIST64=1', '-DSE64_REGION_FAST64=1']


CURRENT_RUNTIME_SHA = B.sha(ROOT/'runtime.h')


def prepare(args):
    """Same lift as benchmark_original_memory64.prepare, pinned to the CURRENT runtime.h."""
    saved = B.RUNTIME_SHA
    B.RUNTIME_SHA = CURRENT_RUNTIME_SHA
    try:
        B.prepare(args)
    finally:
        B.RUNTIME_SHA = saved


def fixture(out):
    info = json.loads((out/'fixture.json').read_text())
    assert info['image_sha256'] == B.IMAGE_SHA and info['runtime_sha256'] == CURRENT_RUNTIME_SHA
    assert B.sha(out/'canonical-private.c') == info['canonical_sha256']
    return info


def build(args):
    from cached_tls64 import cached_tls_header64, configure_cached_tls_module64
    from managed_identity_recipe64 import module64, header_bytes64
    from region_sites64 import module64 as site_module64, header64 as site_header64
    out = args.output.resolve()
    fixture(out)
    runtime = (ROOT/'runtime.h').read_text()
    header, names = cached_tls_header64(runtime)
    canonical_src = (out/'canonical-private.c').read_text()
    tls_body, sites = configure_cached_tls_module64(canonical_src, names)
    window_body, _ = site_module64(canonical_src, False)
    window_body, _ = configure_cached_tls_module64(window_body, names)
    window_body, counts = site_module64(window_body, epoch=True, persist=True)
    receipts = []
    for mode in PROFILES:
        dest = out/mode
        if dest.exists() and any(dest.iterdir()):
            raise ValueError('build output must be empty: '+str(dest))
        dest.mkdir(exist_ok=True)
        for name in FILES:
            shutil.copyfile(ROOT/name, dest/name)
        for name in ('body_abi64.h', 'compact_boundary64.h', 'execution_state64.h'):
            shutil.copyfile(ROOT/name, dest/name)
        shutil.copyfile(ROOT/'benchmark_hwmem_original64.c', dest/'benchmark_hwmem_original64.c')
        (dest/'cached_tls_helpers64.h').write_text(header)
        flags = list(B.FLAGS)
        if mode == 'checked':
            body = tls_body
        elif mode == 'window':
            body = window_body
            (dest/'region_site_access64.h').write_text(site_header64(runtime, epoch=True, fast=True))
            flags += WINDOW_FLAGS
        elif mode.startswith('raw'):
            body = re.sub(r'\bse_cached_tls_se_load\(\s*&se_body_tls_local64\s*,\s*', 'se_direct_load64(', tls_body)
            body = re.sub(r'\bse_cached_tls_se_store\(\s*&se_body_tls_local64\s*,\s*', 'se_direct_store64(', body)
            assert 'se_direct_load64(' in body
            body = '#include "direct_memory64.h"\n'+body
            if mode in ('raw_noobs', 'raw_noobs_nostep'):
                body, n_obs = re.subn(r'se_cached_tls_se_instruction_observe64\(&se_body_tls_local64,\s*c,UINT64_C\(0x[0-9a-f]+\)\);\n', '', body)
                assert n_obs > 100, n_obs
            if mode == 'raw_noobs_nostep':
                body, n_step = re.subn(r'if\(se_step\(c\)\)return c->error;', '++c->steps;', body)
                assert n_step > 100, n_step
        else:
            body = module64(tls_body)
            (dest/'managed_identity64.h').write_bytes(header_bytes64(ROOT, 'inline' if mode == 'hwinline' else mode == 'hwmem'))
        if mode in ('managed', 'hwmem', 'hwinline'):
            body += '\n__attribute__((visibility("default"))) unsigned long long bench_hw_nslots64(void){return se_hw_fast64.nslots;}\n'
        (dest/'body-private.c').write_text(body)
        commands = [
          [args.cc, *flags, '-I'+str(dest), '-include', str(dest/'compact_boundary64.h'), '-shared',
           '-fvisibility=hidden', str(dest/'body-private.c'), '-o', str(dest/'body.so')],
          [args.cc, *B.FLAGS, '-I'+str(dest), str(dest/'benchmark_hwmem_original64.c'),
           *(str(dest/n) for n in ('managed_identity64.c', 'direct_memory64.c', 'identity_access64.S')),
           '-ldl', '-lz', '-Wl,--export-dynamic', '-o', str(dest/'harness')]]
        with (dest/'build.log').open('w') as log:
            for command in commands:
                subprocess.run(command, check=True, stdout=log, stderr=subprocess.STDOUT)
        receipts.append(dict(mode=mode, commands=commands,
                        native_sha256={n: B.sha(dest/n) for n in ('body.so', 'harness')}))
    B.save(out/'build4.json', dict(passed=True, profiles=receipts, window_counts=counts, tls_sites=sites))
    print('KERNEL_BUILDS_PASS', len(receipts))


def run(args):
    out = args.output.resolve()
    fixture(out)
    assert json.loads((out/'build4.json').read_text())['passed']
    os.sched_setaffinity(0, {sorted(os.sched_getaffinity(0))[args.cpu % len(os.sched_getaffinity(0))]})
    directory = out/'runs4'
    directory.mkdir(exist_ok=False)
    rows, references = [], {}
    for repeat in range(args.rounds):
        ordered = list(PROFILES[repeat % len(PROFILES):]+PROFILES[:repeat % len(PROFILES)])
        if repeat % 2:
            ordered.reverse()
        for kernel in (range(3) if repeat % 2 == 0 else reversed(range(3))):
            for count in (8, 256):
                for mode in ordered:
                    dest = directory/f'{repeat}-{kernel}-{count}-{mode}'
                    dest.mkdir()
                    command = [str(out/mode/'harness'), str(out/mode/'body.so'), str(kernel), str(count),
                               str((2000, 10000, 20000)[kernel]), str((1024, 4096, 0)[kernel]),
                               'hw' if mode in ('hwmem', 'hwinline') else 'no']
                    with (dest/'run.log').open('w') as log:
                        result = subprocess.run(command, cwd=dest, text=True, stdout=subprocess.PIPE,
                                                stderr=log, timeout=180, check=True)
                    row = json.loads(result.stdout)
                    state = (dest/'kernel-state.bin').read_bytes()
                    key = kernel, count
                    references.setdefault(key, state)
                    assert state == references[key], (repeat, kernel, count, mode, 'full state mismatch')
                    row.update(mode=mode, repeat=repeat, full_state_equal=True,
                               state_sha256=hashlib.sha256(state).hexdigest())
                    rows.append(row)
                    with (out/'samples4.jsonl').open('a') as log:
                        log.write(json.dumps(row)+'\n')
                    shutil.rmtree(dest)
        print('KERNEL_ROUND_PASS', repeat, flush=True)
    summary = dict(passed=True, runs=len(rows), warmup_rounds_excluded=1, cpu_affinity=sorted(os.sched_getaffinity(0)),
                   other_system_workloads_uncontrolled=True, original_game_continuation=False,
                   Android_execution=False, workloads=[])
    for kernel in range(3):
        for count in (8, 256):
            sel = [r for r in rows if r['kernel'] == kernel and r['regions'] == count]
            med = {m: statistics.median(r['cpu_ns'] for r in sel if r['mode'] == m and r['repeat'] > 0) for m in PROFILES}
            summary['workloads'].append(dict(kernel=kernel, regions=count, median_cpu_ns=med,
                hwmem_vs_checked=med['checked']/med['hwmem'], hwinline_vs_window=med['window']/med['hwinline'], hwinline_vs_checked=med['checked']/med['hwinline'], hwmem_vs_window=med['window']/med['hwmem'],
                hwmem_vs_managed=med['managed']/med['hwmem'], window_vs_checked=med['checked']/med['window'],
                raw_vs_window=med['window']/med['raw'], raw_vs_checked=med['checked']/med['raw'],
                noobs_vs_window=med['window']/med['raw_noobs'], nostep_vs_window=med['window']/med['raw_noobs_nostep'],
                guest_steps=sel[0]['guest_steps']))
    B.save(out/'summary4.json', summary)
    print('KERNEL_BENCHMARK_PASS', json.dumps(summary['workloads']))


def fault_run(args):
    """Body-level fault exactness on the real lifted kernels: every semantics-preserving profile must stop with
    the byte-identical full CPU+memory state (rip, steps, registers, flags, error) as the checked profile."""
    out = args.output.resolve()
    fixture(out)
    directory = out/'faults4'
    directory.mkdir(exist_ok=False)
    results = []
    for kernel in (0, 1):
        ref = None
        for mode in ('checked', 'window', 'managed', 'hwmem', 'hwinline'):
            dest = directory/f'{kernel}-{mode}'
            dest.mkdir()
            cmd = [str(out/mode/'harness'), str(out/mode/'body.so'), str(kernel), '8', '1', '0',
                   'hw' if mode in ('hwmem', 'hwinline') else 'no', 'fault']
            with (dest/'run.log').open('w') as log:
                r = subprocess.run(cmd, cwd=dest, text=True, stdout=subprocess.PIPE, stderr=log, timeout=120, check=True)
            row = json.loads(r.stdout)
            state = (dest/'kernel-state.bin').read_bytes()
            ref = ref or state
            assert state == ref, (kernel, mode, 'fault state differs from checked')
            if mode in ('hwmem', 'hwinline'):
                assert row['hw_faults'] >= 1, (kernel, mode, 'fault was not delivered by the MMU')
            results.append(dict(kernel=kernel, mode=mode, rip=row['rip'], steps=row['steps'], hw_faults=row.get('hw_faults', 0),
                                state_sha256=hashlib.sha256(state).hexdigest(), equal_to_checked=True))
            shutil.rmtree(dest)
    B.save(out/'faults4.json', dict(passed=True, results=results))
    print('KERNEL_FAULT_PASS', json.dumps(results))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest='action', required=True)
    prep = sub.add_parser('prepare'); prep.add_argument('--image', type=Path, required=True); prep.add_argument('--output', type=Path, required=True)
    bld = sub.add_parser('build'); bld.add_argument('--output', type=Path, required=True); bld.add_argument('--cc', default='gcc')
    f = sub.add_parser('fault'); f.add_argument('--output', type=Path, required=True)
    r = sub.add_parser('run'); r.add_argument('--output', type=Path, required=True); r.add_argument('--rounds', type=int, default=8); r.add_argument('--cpu', type=int, default=0)
    args = p.parse_args()
    if args.action == 'prepare':
        prepare(args)
    else:
        {'build': build, 'run': run, 'fault': fault_run}[args.action](args)


if __name__ == '__main__':
    main()
