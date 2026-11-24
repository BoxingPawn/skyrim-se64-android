#!/usr/bin/env python3
"""Prepare/build/replay three isolated original post-prefix memory kernels.

Original instructions remain in an owned private output, never this repository.
These deterministic argument fixtures are not a game continuation or FPS test.
Prepare needs the SE64 Python environment; build/run need a native HOST compiler
and zlib (for example the pinned HOST container). No device access is performed.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parent
IMAGE_SHA = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
RUNTIME_SHA = 'c121d5d98709371553ca9f73505316dd85600a5c17f90d46e642e3b8b1d0c269'
TARGETS = (0x140a99d10, 0x140a81fb0, 0x140fd1440)
FILES = ('managed_identity64.h', 'managed_identity64.c', 'runtime.h',
         'direct_memory64.h', 'direct_memory64.c', 'identity_access64.S')
FLAGS = ['-std=gnu11', '-O1', '-g1', '-pthread', '-fPIC',
         '-fno-inline-functions', '-ffp-contract=off', '-fno-fast-math',
         '-fno-strict-aliasing']


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def save(path, value):
    Path(path).write_text(json.dumps(value, indent=2)+'\n')


def prepare(args):
    from pe64 import Image
    from lift import Function
    out = args.output.resolve()
    if out == ROOT or ROOT in out.parents:
        raise ValueError('private original translations must be outside the source checkout')
    if out.exists() and any(out.iterdir()):
        raise ValueError('output must be empty and owned')
    image = Image(args.image)
    if image.sha256 != IMAGE_SHA or sha(ROOT/'runtime.h') != RUNTIME_SHA:
        raise ValueError('original image/runtime identity differs from this benchmark')
    out.mkdir(parents=True, exist_ok=True)
    bodies = []
    for target in TARGETS:
        fn = Function(image, target, max_instructions=512, max_span=8192)
        bodies.append(fn.emit())
    canonical = '#include "body_abi64.h"\n'+'\n'.join(bodies)
    canonical += '\n__attribute__((visibility("default"))) int bench_original_invoke64(SeCpu*c,unsigned kernel){switch(kernel){'
    canonical += ''.join(f'case {i}:return se_f_{target:x}(c);' for i,target in enumerate(TARGETS))
    canonical += 'default:return c->error=SE_TARGET;}}\n'
    (out/'canonical-private.c').write_text(canonical)
    save(out/'fixture.json', dict(image_sha256=IMAGE_SHA,runtime_sha256=RUNTIME_SHA,
         targets=[hex(t) for t in TARGETS],canonical_sha256=sha(out/'canonical-private.c'),
         provenance='roots sampled after NEW in se64-sol-postyesperf/postyes-baseline-profile.json',
         arguments='authored CRC/Adler32 inputs and 32-collision table; no captured game state',
         original_game_continuation=False,Android_execution=False))
    print('PRIVATE_KERNELS_PREPARED', out)


def fixture(out):
    info = json.loads((out/'fixture.json').read_text())
    assert info['image_sha256'] == IMAGE_SHA and info['runtime_sha256'] == RUNTIME_SHA
    assert sha(out/'canonical-private.c') == info['canonical_sha256']
    return info


def build(args):
    from cached_tls64 import cached_tls_header64, configure_cached_tls_module64
    from managed_identity_recipe64 import module64
    out = args.output.resolve()
    fixture(out)
    sources = {'checked':args.baseline_source.resolve(),
               'baseline':args.baseline_source.resolve(),
               'candidate':args.candidate_source.resolve()}
    runtime = (ROOT/'runtime.h').read_text()
    header, names = cached_tls_header64(runtime)
    canonical, sites = configure_cached_tls_module64((out/'canonical-private.c').read_text(), names)
    receipts = []
    for mode, source in sources.items():
        assert sha(source/'runtime.h') == RUNTIME_SHA
        dest = out/mode
        if dest.exists() and any(dest.iterdir()):
            raise ValueError('build output must be empty: '+str(dest))
        dest.mkdir(exist_ok=True)
        for name in FILES:
            shutil.copyfile(source/name, dest/name)
        for name in ('body_abi64.h','compact_boundary64.h','execution_state64.h',
                     'benchmark_original_memory64.c'):
            shutil.copyfile(ROOT/name, dest/name)
        (dest/'cached_tls_helpers64.h').write_text(header)
        (dest/'body-private.c').write_text(canonical if mode == 'checked' else module64(canonical))
        commands = [
          [args.cc,*FLAGS,'-I'+str(dest),'-include',str(dest/'compact_boundary64.h'),'-shared',
           '-fvisibility=hidden',str(dest/'body-private.c'),'-o',str(dest/'body.so')],
          [args.cc,*FLAGS,'-I'+str(dest),str(dest/'benchmark_original_memory64.c'),
           *(str(dest/name) for name in ('managed_identity64.c','direct_memory64.c','identity_access64.S')),
           '-ldl','-lz','-Wl,--export-dynamic','-o',str(dest/'harness')]]
        with (dest/'build.log').open('w') as log:
            for command in commands:
                subprocess.run(command, check=True, stdout=log, stderr=subprocess.STDOUT)
        receipts.append(dict(mode=mode,commands=commands,
                        source_sha256={name:sha(dest/name) for name in FILES},
                        native_sha256={name:sha(dest/name) for name in ('body.so','harness')}))
    save(out/'build.json', dict(passed=True,cached_body_tls=True,sites=sites,profiles=receipts))
    print('KERNEL_BUILDS_PASS', len(receipts))


def run(args):
    out = args.output.resolve()
    fixture(out)
    assert json.loads((out/'build.json').read_text())['passed']
    if args.rounds < 2:
        raise ValueError('at least one warmup and one measured round required')
    os.sched_setaffinity(0, {min(os.sched_getaffinity(0))})
    directory = out/'runs'
    directory.mkdir(exist_ok=False)
    profiles = ('checked','baseline','candidate')
    rows, references = [], {}
    for repeat in range(args.rounds):
        ordered = list(profiles[repeat % 3:]+profiles[:repeat % 3])
        if repeat % 2:
            ordered.reverse()
        for kernel in (range(3) if repeat % 2 == 0 else reversed(range(3))):
            for count in (8,256):
                for mode in ordered:
                    dest = directory/f'{repeat}-{kernel}-{count}-{mode}'
                    dest.mkdir()
                    command = [str(out/mode/'harness'),str(out/mode/'body.so'),str(kernel),
                               str(count),str((2000,10000,20000)[kernel]),str((1024,4096,0)[kernel])]
                    with (dest/'run.log').open('w') as log:
                        result = subprocess.run(command, cwd=dest, text=True,
                                 stdout=subprocess.PIPE, stderr=log, timeout=120, check=True)
                    row = json.loads(result.stdout)
                    state = (dest/'kernel-state.bin').read_bytes()
                    key = kernel, count
                    references.setdefault(key, state)
                    assert state == references[key], (repeat,kernel,count,mode,'full state mismatch')
                    row.update(mode=mode,repeat=repeat,full_state_equal=True,
                               state_sha256=hashlib.sha256(state).hexdigest())
                    rows.append(row)
                    with (out/'samples.jsonl').open('a') as log:
                        log.write(json.dumps(row)+'\n')
                print('KERNEL_ROUND_PASS', repeat,kernel,count,flush=True)
    summary = dict(passed=True,runs=len(rows),warmup_rounds_excluded=1,
                   cpu_affinity=list(os.sched_getaffinity(0)),cached_body_tls=True,
                   other_system_workloads_uncontrolled=True,original_game_continuation=False,
                   Android_execution=False,workloads=[])
    for kernel in range(3):
        for count in (8,256):
            selected = [r for r in rows if r['kernel'] == kernel and r['regions'] == count]
            med = {mode:statistics.median(r['cpu_ns'] for r in selected
                   if r['mode'] == mode and r['repeat'] > 0) for mode in profiles}
            summary['workloads'].append(dict(kernel=kernel,regions=count,median_cpu_ns=med,
                candidate_vs_checked=med['checked']/med['candidate'],
                candidate_vs_production=med['baseline']/med['candidate'],
                max_loop_minor_faults=max(r['loop_minor_faults'] for r in selected)))
    save(out/'summary.json', summary)
    print('KERNEL_BENCHMARK_PASS',json.dumps(summary['workloads']))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest='action',required=True)
    prep = sub.add_parser('prepare')
    prep.add_argument('--image',type=Path,required=True)
    prep.add_argument('--output',type=Path,required=True)
    bld = sub.add_parser('build')
    bld.add_argument('--output',type=Path,required=True)
    bld.add_argument('--baseline-source',type=Path,required=True)
    bld.add_argument('--candidate-source',type=Path,default=ROOT)
    bld.add_argument('--cc',default='gcc')
    replay = sub.add_parser('run')
    replay.add_argument('--output',type=Path,required=True)
    replay.add_argument('--rounds',type=int,default=8)
    args = p.parse_args()
    {'prepare':prepare,'build':build,'run':run}[args.action](args)


if __name__ == '__main__':
    main()
