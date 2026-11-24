#!/usr/bin/env python3
"""Derive the cached/opaque/memoized-TLS variant of the lifted ORIGINAL reverb.

The input is the PRIVATE lifted closure (lifted-vN.c + lifted-vN.image.c).
The output stays in a caller-owned private directory under
a build output directory outside Git; no generated/original bytes enter Git.

It reuses cached_tls64.py (the body-bundle scheme): every lifted function
captures the addresses of the runtime TLS cells (se_shadow_active64,
se_region_hint) once per invocation, through a per-native-thread/per-TU
memo (--memoize), kept opaque to the compiler (--opaque). Guest semantics,
region checks, observer calls and cell VALUES are unchanged; they stay live
reads through the captured addresses. Build as before, pointing
SE64_REVERB_LIFTED_C at the emitted lifted-tls.c.

usage: reverb_tls64.py <runtime-dir> <lifted.c> <output-dir> [--no-opaque] [--no-memo]
"""
import argparse
import hashlib
import json
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cached_tls64 import cached_tls_header64, configure_cached_tls_module64
from fp_inline_codegen64 import SITE as FPI_SITE, DERIVED as FPI_DERIVED, INCLUDE as FPI_INCLUDE
FPI_MARKER = '#include "runtime.h"\n'   # the lifted reverb has no body_abi64.h


def fp_inline_reverb64(module, enabled=True):
    """CODEGEN12: --fp-inline for the lifted reverb TU (same textual, reversible pass as the body bundle).
    se_fp_scalar(c,SE_FP_<K>,..) -> se_fpi(c,SE_FP_<K>,..) (always_inline fast path, exact helper fallback)."""
    canonical = FPI_DERIVED.sub(lambda m: 'se_fp_scalar(c,' + m.group(1) + ',', module).replace(FPI_INCLUDE, '')
    if not enabled:
        return canonical, 0
    updated, count = FPI_SITE.subn(lambda m: 'se_fpi(c,' + m.group(1) + ',', canonical)
    if count:
        if canonical.count(FPI_MARKER) != 1:
            raise ValueError('fp-inline reverb needs exactly one runtime.h include')
        updated = updated.replace(FPI_MARKER, FPI_MARKER + FPI_INCLUDE, 1)
    return updated, count


def derive(runtime_dir, lifted_text, opaque=True, memo=True, vector_wide=False, fp_inline=False, inline_hot=False):
    runtime_dir = Path(runtime_dir)
    header, names = cached_tls_header64(
        (runtime_dir / 'runtime.h').read_text(),
        (runtime_dir / 'scalar_memory64.h').read_text(),
        opaque_addresses=opaque, memoize_addresses=memo, vector_wide=vector_wide, inline_hot=inline_hot)
    module, sites = configure_cached_tls_module64(
        lifted_text, names, require_abi_include=False)
    if not sites:
        raise ValueError('no TLS-using lifted function found')
    if fp_inline:
        module, _ = fp_inline_reverb64(module, True)
    return header, module, names, sites


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('runtime_dir'); ap.add_argument('lifted'); ap.add_argument('output')
    ap.add_argument('--no-opaque', action='store_true')
    ap.add_argument('--no-memo', action='store_true')
    ap.add_argument('--vector-wide', action='store_true', help='CODEGEN12: aligned 16/8/4-byte vector accesses as 2/1/1 ordered wide accesses')
    ap.add_argument('--fp-inline', action='store_true', help='CODEGEN12: inline bit-exact FP fast path at constant-kind sites (exact helper fallback)')
    ap.add_argument('--inline-hot', action='store_true',
                    help='emit the small scalar/vector guest memory helpers as always_inline in the derived header '
                         '(measured 8.4%% SLOWER on HOST; default off, kept for A/B)')
    a = ap.parse_args(argv)
    out = Path(a.output).resolve()
    if out.is_relative_to(Path(__file__).resolve().parent):
        raise SystemExit('generated redist code must stay in private storage')
    lifted = Path(a.lifted)
    image = lifted.with_name(lifted.stem + '.image.c')
    if not lifted.stat().st_size or not image.stat().st_size:
        raise SystemExit('lifted closure or image missing')
    header, module, names, sites = derive(a.runtime_dir, lifted.read_text(),
                                          not a.no_opaque, not a.no_memo, a.vector_wide, a.fp_inline,
                                          a.inline_hot)
    # The derivation is reversible and touches nothing else: undoing it must
    # reproduce the pinned private closure byte for byte.
    if configure_cached_tls_module64(fp_inline_reverb64(module, False)[0], names, False)[0] != lifted.read_text():
        raise SystemExit('derived reverb closure does not round-trip to the pinned source')
    out.mkdir(parents=True, exist_ok=True)
    (out / 'cached_tls_helpers64.h').write_text(header)
    (out / 'lifted-tls.c').write_text(module)
    shutil.copyfile(image, out / 'lifted-tls.image.c')
    report = {'source': lifted.name, 'source_sha256': hashlib.sha256(lifted.read_bytes()).hexdigest(),
              'runtime_sha256': hashlib.sha256((Path(a.runtime_dir) / 'runtime.h').read_bytes()).hexdigest(),
              'tls_sites': sites, 'helpers': names, 'opaque': not a.no_opaque, 'memoized': not a.no_memo, 'vector_wide': a.vector_wide, 'fp_inline': a.fp_inline,
              'output_sha256': hashlib.sha256((out / 'lifted-tls.c').read_bytes()).hexdigest()}
    (out / 'reverb-tls.json').write_text(json.dumps(report, indent=1))
    print('reverb tls: %d sites, %d helpers -> %s' % (sites, len(names), out))


if __name__ == '__main__':
    main()
