#!/usr/bin/env python3
"""C4 benchmark-only variant builder (docs/SE64-HOTROOTS.md): derive a body-shape variant from an EXISTING
generated bundle source tree without re-lifting the image.

The generator (body_bundle64.py) lifts every body from the pinned PE and then runs a fixed sequence of
derived-source passes over the output directory (region sites -> stack-private -> epoch-hoist, with the
matching header derivations). This tool reproduces exactly that tail of the pipeline on a subset of body
files, so a benchmark can compare shapes the published candidates do not contain (e.g. the play body of a
hot root WITH --epoch-hoist, which no shipped bundle has). It never lifts, never touches runtime.h and never
writes into a published candidate.

  python3 hotbench_variant64.py <src-in> <src-out> <roots.json> --passes stack-private,epoch-hoist [--jobs N]

Validation: run it on a root that the input71/72 bundle already ships as a play body and compare the result
with that bundle's file (see docs/SE64-HOTROOTS.md -- the two are byte-identical for the sampled roots).
"""
import argparse, json, shutil, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))


def main():
    p = argparse.ArgumentParser()
    p.add_argument('src_in'); p.add_argument('src_out'); p.add_argument('roots')
    p.add_argument('--passes', default='stack-private,epoch-hoist')
    p.add_argument('--jobs', type=int, default=8)
    a = p.parse_args()
    passes = [x for x in a.passes.split(',') if x]
    src, out = Path(a.src_in), Path(a.src_out)
    roots = [int(t, 16) for t in json.load(open(a.roots))['targets']]
    out.mkdir(parents=True, exist_ok=True)
    for h in sorted(src.glob('*.h')):
        shutil.copyfile(h, out / h.name)
    n = 0
    for r in roots:
        f = src / ('body_%016x.c' % r)
        if f.exists():
            shutil.copyfile(f, out / f.name); n += 1
    print(f'copied {n}/{len(roots)} bodies, {len(list(src.glob("*.h")))} headers')

    # header derivations, exactly as body_bundle64.py derives them (same arguments, same order).
    # runtime.h / scalar_memory64.h are REPO files (body_bundle64.py reads them from the generator
    # directory, they are never inside a bundle tarball), so take them from HERE, not from src.
    from region_sites64 import header64 as region_site_header64
    from cached_tls64 import cached_tls_header64
    from stack_private64 import header64 as stack_private_header64, module64 as stack_private_module64
    import epoch_hoist64 as eh
    runtime = (HERE / 'runtime.h').read_text()
    if 'epoch-hoist' in passes:
        site = region_site_header64(runtime, epoch=True, hoist=False, fast=True, vector_wide=True, epoch_ticket=True)
        (out / 'region_site_access64.h').write_text(site)
        tls, _names = cached_tls_header64(runtime, (HERE / 'scalar_memory64.h').read_text(),
                                          opaque_addresses=True, memoize_addresses=True,
                                          vector_wide=True, ptr_flat=True)
        (out / 'cached_tls_helpers64.h').write_text(tls)
        (out / 'stack_private64.h').write_text(stack_private_header64(epoch_ticket=True))
        region_header = (src / 'region_sites64.h').read_text()
        (out / 'region_sites64.h').write_text(eh.header64(region_header, 'region_sites64.h'))
    if 'stack-private' in passes:
        for f in sorted(out.glob('body_*.c')):
            t, c = stack_private_module64(f.read_text())
            f.write_text(t)
    if 'epoch-hoist' in passes:
        tot = {'applied': 0, 'leaders': 0, 'guards': 0, 'accesses': 0}
        for f in sorted(out.glob('body_*.c')):
            t, c = eh.apply64(f.read_text())
            f.write_text(t)
            for k in tot:
                tot[k] += c.get(k, 0) if k == 'applied' else c.get(k, 0)
        print('epoch_hoist', tot)


if __name__ == '__main__':
    main()
