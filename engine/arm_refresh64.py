#!/usr/bin/env python3
"""ARM-source header refresh derived from the prepare generator, never a hand list.

Integration-round hazard (r35 finding 1, recurred as r38 finding 1): the ARM
driver chain builds from an `arm-source` copy of the prepared driver directory
(SE64_DRIVER_SOURCE=/build/arm-source), and the rounds refreshed that copy
from a hand 12-file list inherited round to round. When prepare_pool_probe.py
gained staged headers the list did not know (cslimit `se_win_cs_at` in
`win64.h`, touchinput `se_native_sdl_player_focus`), the ARM driver container
failed after ~2 min with undeclared-function errors in child-locale-driver.c
(docs/SE64-INTEGRATION38-20261104.md, "Staging incident"). Round 38 fixed the
one build by manually refreshing ALL prepare-generated `build/driver/*.h`
(+ `d3d11/`, `input/`); this module bakes that complete refresh into the round
pipeline so rounds stop inheriting stale driver headers.

The full refresh set is derived from generator outputs, never listed by hand:

  - every prepare-staged name is read out of prepare_pool_probe.py itself
    (AST): the generator's own copy loop plus every constant
    `(directory / '<name>')[ / '<sub>']` write, in `prepare()` and in the
    helpers it calls (stage_translated_declarations64). A prepared directory
    that lacks any of these names stops loudly BEFORE the ARM build can fail
    mysteriously (the translated-declarations.h class, integration rounds 30
    and 31), and every copy-loop header must have its current source-tree
    counterpart beside prepare_pool_probe.py.
  - the headers actually staged by the generator run (extension headers
    chosen from lift.EXTENSION_HEADERS markers, main-continuation EH headers,
    the staged quoted-include closure, observed_thread_name_scope.h) are
    enumerated from the prepared directory itself: every `*.h` under it,
    including `d3d11/` and `input/`.

Usage (staging root has build/driver = the prepare output, arm-source = the
ARM chain's SE64_DRIVER_SOURCE copy):

  python3 arm_refresh64.py refresh --source <worktree>/tools/se64 \
      --prepared <staging>/build/driver --arm-source <staging>/build/arm-source
  python3 arm_refresh64.py check --source ... --prepared ... --arm-source ...

`refresh` copies the derived header set into arm-source (headers it changes
win; nothing else in arm-source is deleted or created) and writes an
`arm-source-refresh.json` receipt next to it. `check` re-derives the set and
fails with a non-zero exit listing every generated header that is missing or
byte-stale in the refreshed set; it also fails the refresh receipt is absent
or disagrees with what is on disk. Explicit stop (exit 1) for anything
outside the declared profile. No game bytes are read: only source headers the
generator copies and files already staged under the prepared directory.
"""
from __future__ import annotations
import argparse
import ast
import hashlib
import json
import posixpath
import sys
from pathlib import Path

PREPARE_NAME = 'prepare_pool_probe.py'
HEADER_SUFFIX = '.h'
MAX_PREPARE_BYTES = 1 << 22
RECEIPT_NAME = 'arm-source-refresh.json'


class Stop(Exception):
    """Explicit-stop violation (missing generated header, stale refreshed set)."""


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _constant_write_target(func_value):
    """Unzip `directory / 'a' / 'b'` chains; True when rooted at Name 'directory'."""
    parts = []
    node = func_value
    while isinstance(node, ast.BinOp) and isinstance(node.op, ast.Div) \
            and isinstance(node.right, ast.Constant) and isinstance(node.right.value, str):
        parts.append(node.right.value)
        node = node.left
    if isinstance(node, ast.Name) and node.id == 'directory' and parts:
        return list(reversed(parts))
    return None


def derived_prepare_paths64(source_dir: Path):
    """Every name prepare() unconditionally stages, derived from the generator AST.

    Returns a dict of relative posix path -> record with
      kind  'loop-staged'   copied from beside prepare_pool_probe.py by the
                            generator's own copy loop (source_required)
            'prepare-write' write_bytes/write_text of staged or generated
                            content (per-run file optionally pre-staged, so
                            still required in every prepared output)
    Names written through loop variables (`for h in extension_headers`,
    `for h in EH_HEADERS`, worker body names) are intentionally NOT collected:
    they are conditional on this round's generation (lift.EXTENSION_HEADERS,
    main-continuation EH headers, the quoted-include closure) and are covered
    by enumerating the prepared directory instead.
    """
    prepare_path = source_dir / PREPARE_NAME
    if not prepare_path.is_file():
        raise Stop(f'{PREPARE_NAME} not found in source tree: {source_dir}')
    text = prepare_path.read_bytes()
    if len(text) > MAX_PREPARE_BYTES:
        raise Stop(f'{PREPARE_NAME} unexpectedly large, refusing to parse')
    tree = ast.parse(text.decode(), filename=str(prepare_path))
    functions = [n for n in tree.body if isinstance(n, ast.FunctionDef)]
    prepare = next((n for n in functions if n.name == 'prepare'), None)
    if prepare is None:
        raise Stop(f'no prepare() function in {PREPARE_NAME}')

    derived = {}

    def collect(func, within_prepare):
        # <target> = directory / 'name'[/ 'sub'] assignments, so writes made
        # through the local variable still derive the staged name
        # (stage_translated_declarations64's translated-declarations.h).
        assigned = {}
        for node in ast.walk(func):
            if isinstance(node, ast.Assign) and len(node.targets) == 1 \
                    and isinstance(node.targets[0], ast.Name):
                parts = _constant_write_target(node.value)
                if parts:
                    assigned[node.targets[0].id] = parts
        loop = None
        for node in ast.walk(func):
            if isinstance(node, ast.For) and isinstance(node.iter, ast.Tuple) \
                    and node.iter.elts \
                    and all(isinstance(e, ast.Constant) and isinstance(e.value, str)
                            for e in node.iter.elts) \
                    and isinstance(node.target, ast.Name):
                # the generator's copy loop is the one that stages each name
                # from the CURRENT SOURCE TREE: (directory / name).write_bytes(
                #     Path(__file__).with_name(name)...)
                # Tuple loops whose body writes other content (dynamic
                # constant staging, e.g. main-continuation EH headers) are
                # left to the prepared-directory enumeration instead.
                stages_from_source = False
                for inner in ast.walk(node):
                    if isinstance(inner, ast.Call) and isinstance(inner.func, ast.Attribute) \
                            and inner.func.attr == 'with_name' \
                            and inner.args and isinstance(inner.args[0], ast.Name) \
                            and inner.args[0].id == node.target.id:
                        stages_from_source = True
                if stages_from_source:
                    if loop is not None:
                        raise Stop('multiple copy loops in prepare generator')
                    loop = node
        if within_prepare and loop is None:
            raise Stop('prepare copy loop not found; generator shape changed unexpectedly')
        if loop is not None:
            for element in loop.iter.elts:
                if element.value in derived:
                    raise Stop(f'duplicate staged name in generator: {element.value}')
                derived[element.value] = {'kind': 'loop-staged', 'source_required': True}
        for node in ast.walk(func):
            if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) \
                    and node.func.attr in ('write_bytes', 'write_text'):
                if isinstance(node.func.value, ast.Name):
                    parts = assigned.get(node.func.value.id)
                else:
                    parts = _constant_write_target(node.func.value)
                if parts:
                    name = '/'.join(parts)
                    if name.endswith('/') or posixpath.normpath(name) != name \
                            or name.startswith('..') or name.startswith('/'):
                        raise Stop(f'unacceptable staged path shape in generator: {name}')
                    if name in derived:
                        raise Stop(f'duplicate staged name in generator: {name}')
                    derived[name] = {'kind': 'prepare-write', 'source_required': False}

    collect(prepare, within_prepare=True)
    for func in functions:
        if func.name != 'prepare':
            # helpers prepare calls (e.g. stage_translated_declarations64) share
            # the `directory` parameter and stage into the same output.
            collect(func, within_prepare=False)
    for name in ('worker-locale-generation.json',):
        if name not in derived:
            raise Stop(f'expected generated output missing from derivation: {name}')
    return derived


def _check_derivation_integrity(source_dir: Path, derived: dict):
    missing_source = sorted(name for name, record in derived.items()
                            if record['kind'] == 'loop-staged'
                            and not (source_dir / name).is_file())
    if missing_source:
        raise Stop('copy-loop names with no source-tree counterpart (prepare would '
                   'abort when it stages them): ' + ', '.join(missing_source))


def _prepared_headers64(prepared_dir: Path):
    """Every header actually present under the prepared (generator output) tree."""
    headers = []
    for path in sorted(prepared_dir.rglob('*')):
        if path.is_file() and path.suffix == HEADER_SUFFIX:
            headers.append(path.relative_to(prepared_dir).as_posix())
    return headers


def arm_refresh_set64(source_dir: Path, prepared_dir: Path):
    """The full ARM header refresh set, derived from generator outputs.

    Raises Stop when the prepared directory is missing any generator-derived
    staged name (a prepare/staging bug the ARM build would only surface as
    undeclared symbols) or when a copy-loop header has no source counterpart.
    """
    if not prepared_dir.is_dir():
        raise Stop(f'prepared driver directory not found: {prepared_dir}')
    derived = derived_prepare_paths64(source_dir)
    _check_derivation_integrity(source_dir, derived)
    missing_prepared = sorted(name for name in derived if not (prepared_dir / name).is_file())
    if missing_prepared:
        raise Stop('prepared directory lacks generator-staged file(s) (bad staging '
                   'regen?): ' + ', '.join(missing_prepared))
    # Header completeness: everything dynamically staged this round (extension
    # headers, EH headers, include closure, thread-name scope, declarations)
    # is enumerated from the generator's own output directory.
    enumerated = _prepared_headers64(prepared_dir)
    derived_headers = sorted(name for name in derived if name.endswith(HEADER_SUFFIX))
    refresh_set = sorted(set(enumerated) | set(derived_headers))
    return {
        'derived_staged': dict(sorted(derived.items())),
        'derived_headers': derived_headers,
        'prepared_headers_enumerated': enumerated,
        'refresh_set': refresh_set,
    }


def _read_set(source_dir: Path, prepared_dir: Path):
    info = arm_refresh_set64(source_dir, prepared_dir)
    return info, set(info['refresh_set'])


def refresh_arm_source64(source_dir: Path, prepared_dir: Path, arm_source_dir: Path):
    """Copy the derived header set from prepared_dir into arm_source_dir.

    Every refresh_set header is copied (overwrites stale bytes; nothing in
    arm-source is deleted) and an arm-source-refresh.json receipt is written
    beside the copy. Fails loudly BEFORE the ARM build can fail mysteriously.
    """
    info, refresh_set = _read_set(source_dir, prepared_dir)
    arm_source_dir.mkdir(parents=True, exist_ok=True)
    copied = []
    for name in sorted(refresh_set):
        target = arm_source_dir / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes((prepared_dir / name).read_bytes())
        copied.append(name)
    receipt = {
        'schema': 1,
        'tool': 'arm_refresh64.py',
        'source_dir': str(source_dir),
        'prepared_dir': str(prepared_dir),
        'arm_source_dir': str(arm_source_dir),
        'refreshed_generated_headers': len(copied),
        'refresh_set': sorted(refresh_set),
        'derived_staged_count': len(info['derived_staged']),
        'header_sha256': {name: _sha256(prepared_dir / name) for name in sorted(refresh_set)},
    }
    (arm_source_dir / RECEIPT_NAME).write_text(json.dumps(receipt, indent=2) + '\n')
    return receipt


def check_arm_source64(source_dir: Path, prepared_dir: Path, arm_source_dir: Path):
    """Regression gate: fail when any generated header is missing from the
    refreshed set (or byte-stale there, or when no refresh receipt exists).

    Returns a report dict; raises Stop with every violation collected.
    """
    info, refresh_set = _read_set(source_dir, prepared_dir)
    violations = []
    for name in sorted(refresh_set):
        target = arm_source_dir / name
        if not target.is_file():
            violations.append(f'refreshed set is missing generated header: {name}')
        elif _sha256(target) != _sha256(prepared_dir / name):
            violations.append(f'refreshed header is byte-stale vs prepared output: {name}')
    receipt = arm_source_dir / RECEIPT_NAME
    if not receipt.is_file():
        violations.append(f'refreshed set has no {RECEIPT_NAME}: arm-source was '
                          'never refreshed by arm_refresh64.py')
    else:
        recorded = json.loads(receipt.read_text())
        recorded_set = set(recorded.get('refresh_set', []))
        if recorded_set != refresh_set:
            violations.append('refresh receipt does not match the derived refresh set '
                             f'(stale refresh: {len(recorded_set)} recorded vs '
                             f'{len(refresh_set)} derived)')
    if violations:
        raise Stop('; '.join(violations))
    return {
        'passed': True,
        'refreshed_headers': sorted(refresh_set),
        'derived_staged_count': len(info['derived_staged']),
        'arm_source_dir': str(arm_source_dir),
        'prepared_dir': str(prepared_dir),
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description='ARM-source header refresh derived '
                                     'from prepare_pool_probe/generator outputs (no hand list)')
    sub = parser.add_subparsers(dest='command', required=True)
    common = lambda p: (
        p.add_argument('--source', required=True, type=Path,
                       help='worktree tools/se64 (contains prepare_pool_probe.py)'),
        p.add_argument('--prepared', required=True, type=Path,
                       help='prepared driver directory (prepare output, e.g. staging build/driver)'),
        p.add_argument('--arm-source', required=True, type=Path,
                       help='ARM chain SE64_DRIVER_SOURCE copy to refresh/check'),
    )
    p_derive = sub.add_parser('derive', help='print the derived staged-name sets')
    p_derive.add_argument('--source', required=True, type=Path)
    p_derive.add_argument('--prepared', type=Path)
    p_refresh = sub.add_parser('refresh', help='copy the full derived header set into arm-source')
    p_check = sub.add_parser('check', help='fail on any generated header missing from the refreshed set')
    common(p_refresh)
    common(p_check)
    args = parser.parse_args(argv)
    try:
        if args.command == 'derive':
            derived = derived_prepare_paths64(args.source)
            _check_derivation_integrity(args.source, derived)
            print(json.dumps({'staged_by_generator': dict(sorted(derived.items()))}, indent=2))
            return 0
        if args.command == 'refresh':
            receipt = refresh_arm_source64(args.source, args.prepared, args.arm_source)
            print(json.dumps({'refreshed': True,
                              'refreshed_generated_headers': receipt['refreshed_generated_headers'],
                              'arm_source_dir': receipt['arm_source_dir']}, indent=2))
            return 0
        report = check_arm_source64(args.source, args.prepared, args.arm_source)
        print(json.dumps(report, indent=2))
        return 0
    except Stop as stop:
        print(json.dumps({'passed': False, 'violations': str(stop)}), file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
