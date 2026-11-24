#!/usr/bin/env python3
"""Read-only AMD64 unwind census; prints counts, never image bytes/paths.

Counts RUNTIME_FUNCTION records separately from unique reachable UNWIND_INFO.
Extra operand slots are not opcodes. Chained records are traversed as well.
"""
import collections
import json
import sys
from rtlunwind_ref import Image, load_pdata, read_uinfo


def census(path):
    image = Image(path)
    entries = load_pdata(image)
    versions = collections.Counter()
    unique_versions = collections.Counter()
    ops = collections.Counter()
    chains = 0
    epilog_entries = 0
    seen = set()

    def visit(rva):
        if rva in seen:
            return
        seen.add(rva)
        u = read_uinfo(image, rva)
        unique_versions[u.ver] += 1
        j = 0
        while j < u.count:
            w = u.codes[j]
            kind, info = (w >> 8) & 15, w >> 12
            ops[kind] += 1
            n = (2 if info == 0 else 3) if kind == 1 else (2 if kind in (4, 8) else (3 if kind in (5, 9) else 1))
            if j + n > u.count:
                raise ValueError('truncated unwind operands')
            j += n
        if u.chain:
            visit(u.chain[2])

    for b, e, rva in entries:
        u = read_uinfo(image, rva)
        versions[u.ver] += 1
        chains += bool(u.flags & 4)
        j = 0
        has_epilog = False
        while j < u.count:
            w = u.codes[j]
            kind, info = (w >> 8) & 15, w >> 12
            has_epilog |= kind == 6
            j += (2 if info == 0 else 3) if kind == 1 else (2 if kind in (4, 8) else (3 if kind in (5, 9) else 1))
        epilog_entries += has_epilog
        visit(rva)
    return dict(runtime_functions=len(entries), versions=dict(versions),
                uwop_epilog_entries=epilog_entries, chained_entries=chains,
                unique_reachable_unwind_info=len(seen),
                unique_versions=dict(unique_versions),
                unique_opcode_counts=dict(sorted(ops.items())))


if __name__ == '__main__':
    # Explicit name=private-path inputs avoid exposing source paths in reports.
    print(json.dumps({name: census(path) for name, path in
                      (arg.split('=', 1) for arg in sys.argv[1:])}, indent=2))
