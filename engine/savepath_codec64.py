#!/usr/bin/env python3
"""Generate an isolated private original LZ4 codec contract, never a game run.

Uses the production lift ladder and authenticates the pinned original class
slots. Generated original code and the bound memory image stay outside Git.
The companion authored C contract independently cross-decodes with liblz4.
"""
from __future__ import annotations
import argparse
from collections import deque
import hashlib
import json
from pathlib import Path
import struct

from body_bundle64 import chain_limit_for, lift_target
from lift import EXTENSION_HEADERS
from newgame_closure64 import MAIN_SHA
from pe64 import Image
from savepath_original64 import named_vtable

ROOTS = (0x1415300f0, 0x1415301b0)


def generate(image, output):
    source = Path(__file__).resolve().parent
    if image.sha256 != MAIN_SHA:
        raise ValueError('pinned original GOG image required')
    if output.resolve() == source or source in output.resolve().parents:
        raise ValueError('private generated output must be outside the source tree')
    identity = named_vtable(image, 0x141ac9ed0,
        '.?AVLZ4Compression@?A0xa1d9a395@@', {2: ROOTS[0], 3: ROOTS[1]})
    ends = {lo: hi for lo, hi, _ in image.unwind_ranges()}
    starts = sorted(ends)
    chain = chain_limit_for(image, (ends, starts))
    pending, functions, bodies, headers, metadata = deque(ROOTS), {}, [], set(), []
    while pending:
        target = pending.popleft()
        if target in functions:
            continue
        if len(functions) >= 150:
            raise ValueError('isolated codec closure budget exhausted')
        fn = lift_target(image, target, None, (ends, starts), chain)
        if fn.untranslated:
            raise ValueError('untranslated original codec instructions')
        functions[target] = fn
        body = fn.emit(multi_entry=True)
        bodies.append(body)
        headers.update(h for h, markers in EXTENSION_HEADERS.items()
                       if any(marker in body for marker in markers))
        metadata.append(dict(target=hex(target), instructions=len(fn.instructions),
                             calls=[hex(x) for x in sorted(fn.calls)],
                             tails=[hex(x) for x in sorted(fn.tails)],
                             unresolved_indirect=fn.indirect_calls))
        pending.extend(sorted(x for x in fn.calls | fn.tails if image.executable(x)))
    bound = bytearray(image.data)
    imports = []
    for library in image.imports():
        for symbol in library['symbols']:
            thunk = 0x7001000000+16*len(imports)
            imports.append(dict(name=symbol['name'], thunk=hex(thunk)))
            struct.pack_into('<Q', bound, int(symbol['iat'], 0)-image.base, thunk)
    # This contract admits only the existing three CRT memory providers. All
    # other original imports/exception paths stop through its dispatch default.
    expected = {'memmove': 0x7001001720, 'memcpy': 0x7001001730, 'memset': 0x70010017c0}
    for name, thunk in expected.items():
        if [r['thunk'] for r in imports if r['name'] == name] != [hex(thunk)]:
            raise ValueError('codec contract memory-provider identity mismatch')
    labels = {}
    for target, fn in sorted(functions.items(), reverse=True):
        for pc in fn.instructions:
            labels[pc] = target
    text = '#include "body_abi64.h"\n'
    text += ''.join(f'#include "{h}"\n' for h in sorted(headers))
    text += '\n'.join(bodies)
    text += '\nint savepath_codec_dispatch64(SeCpu*c,uint64_t target){switch(target){\n'
    for target in sorted(functions):
        text += ''.join(f'case UINT64_C({pc:#x}):\n' for pc in sorted(labels)
                        if labels[pc] == target)
        text += f'return se_f_{target:x}(c);\n'
    text += 'default:return c->error=SE_TARGET;}}\n'
    output.mkdir(parents=True, exist_ok=True)
    (output/'image.bin').write_bytes(bound)
    (output/'codec.c').write_text(text)
    result = dict(image_sha256=image.sha256, roots=[hex(x) for x in ROOTS],
                  vtable=identity, functions=metadata, imports=imports,
                  generated_C_sha256=hashlib.sha256(text.encode()).hexdigest(),
                  bound_image_sha256=hashlib.sha256(bound).hexdigest(),
                  source_sha256={p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                      for p in [source/'runtime.h', source/'body_abi64.h',
                                source/'lift.py', source/'body_bundle64.py',
                                source/'check_savepath_codec64.c',
                                *(source/h for h in sorted(headers))]},
                  original_game_or_save_executed=False)
    (output/'manifest.json').write_text(json.dumps(result, indent=2)+'\n')
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    result = generate(Image(args.image), args.output)
    print(json.dumps(dict(functions=len(result['functions']),
                          instructions=sum(r['instructions'] for r in result['functions']),
                          generated_C_sha256=result['generated_C_sha256'],
                          original_save_executed=False)))


if __name__ == '__main__':
    main()
