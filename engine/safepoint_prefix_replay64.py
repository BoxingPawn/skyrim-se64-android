#!/usr/bin/env python3
"""Replay frozen private prefix drivers in fresh, retained fixture directories.

The driver deliberately creates Game/Skyrim.ccc with O_EXCL. Reusing a working
directory aborts during initialization, before dispatch, and truncates the output.
Never remove that guard or reuse a previous output as evidence of a new run.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def replay(binary, image, fixture, source, reference, root, *, steps, slot,
           quantum=262144, timeout=60):
    root = Path(root).resolve()
    root.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix=Path(binary).name + '-', dir=root))
    shutil.copy2(source, directory / 'source-file.bin')
    (directory / 'source-file.bin').chmod(0o400)
    env = {k: v for k, v in os.environ.items() if not k.startswith('SE64_')}
    env.update(SE64_SLOT=slot, ASAN_OPTIONS='detect_leaks=0',
               UBSAN_OPTIONS='halt_on_error=1')
    if quantum is not None:
        env['SE64_TURN_QUANTUM'] = str(quantum)
    log_path = directory / 'driver.log'
    command = [str(Path(p).resolve()) for p in (binary, image, fixture)]
    command.append('prefix.bin')
    try:
        with log_path.open('wb') as log:
            process = subprocess.run(command, cwd=directory, env=env, stdout=log,
                                     stderr=subprocess.STDOUT, timeout=timeout)
    except subprocess.TimeoutExpired as exc:
        raise RuntimeError(f'prefix timed out; retained evidence: {directory}') from exc
    log = log_path.read_text(errors='replace')
    output = directory / 'prefix.bin'
    data = output.read_bytes() if output.exists() else None
    match = re.search(r'safepoint_prefix_dispatch steps=(\d+) cpu_ns=(\d+) wall_ns=(\d+)', log)
    problems = []
    if process.returncode:
        problems.append(f'exit={process.returncode}')
    if data != reference:
        problems.append(f'output bytes={None if data is None else len(data)}; reference differs')
    if not match or int(match[1]) != steps:
        problems.append('missing or incorrect dispatch step count')
    if 'runtime error:' in log or 'ERROR: AddressSanitizer' in log:
        problems.append('sanitizer diagnostic')
    if problems:
        raise RuntimeError('; '.join(problems) + f'; retained evidence: {directory}')
    return dict(passed=True, directory=str(directory), steps=int(match[1]),
                dispatch_cpu_ns=int(match[2]), dispatch_wall_ns=int(match[3]),
                bytes=len(data), sha256=hashlib.sha256(data).hexdigest(),
                byte_equal_reference=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ('off', 'on', 'image', 'fixture', 'source', 'reference', 'root', 'summary', 'slot', 'sha256'):
        p.add_argument('--' + name, required=True)
    p.add_argument('--steps', type=int, required=True)
    p.add_argument('--pairs', type=int, default=2)
    args = p.parse_args()
    rows = []
    summary = Path(args.summary)
    summary.write_text(json.dumps(dict(passed=False, runs=rows), indent=2) + '\n')
    if args.pairs < 1:
        p.error('--pairs must be positive')
    reference = Path(args.reference).read_bytes()
    if hashlib.sha256(reference).hexdigest() != args.sha256:
        p.error('reference SHA-256 mismatch')
    # Last pair also checks the unchanged default quantum, with no override.
    for pair in range(args.pairs + 1):
        order = ('off', 'on') if pair % 2 == 0 else ('on', 'off')
        for mode in order:
            row = replay(getattr(args, mode), args.image, args.fixture, args.source,
                         reference, args.root, steps=args.steps, slot=args.slot,
                         quantum=None if pair == args.pairs else 262144)
            row.update(mode=mode, pair=pair, quantum=None if pair == args.pairs else 262144)
            rows.append(row)
            summary.write_text(json.dumps(dict(passed=False, runs=rows), indent=2) + '\n')
            print(json.dumps(row), flush=True)
    summary.write_text(json.dumps(dict(passed=True, runs=rows), indent=2) + '\n')


if __name__ == '__main__':
    main()
