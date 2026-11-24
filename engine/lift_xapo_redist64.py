"""Lift the pinned original reverb closure to a PRIVATE output directory.

No DLL or generated proprietary code belongs in this repository. Seeds may be
augmented by actual Unicorn traces; a seed count is never execution coverage.
"""
import argparse
import bisect
import json
import os
import struct
from pathlib import Path

from pe64 import Image
from lift import Function
import lift

SHA256 = 'f8636ccc37bbfc84107992b60e4226eb7237417112267ed64b08f72983ac4314'
PRIVATE = Path(os.environ.get('SE64_PRIVATE_OUT', '/work/reverb'))

def generate(dll, seeds, output):
    output = Path(output).resolve()
    if output.is_relative_to(Path(__file__).resolve().parent):
        raise ValueError('generated redist code must stay outside source tree')
    image = Image(dll)
    if image.sha256 != SHA256:
        raise ValueError('XAudio2_7.dll pin mismatch')
    ends = {a: b for a, b, _ in image.unwind_ranges()}
    starts = sorted(ends)
    todo = list(seeds)
    seen, headers, failures = {}, set(), {}
    while todo:
        target = todo.pop()
        if target in seen or target in failures:
            continue
        span = max(0, ends.get(target, target) - target)
        bound = None
        if target not in ends:
            k = bisect.bisect_right(starts, target)
            if k < len(starts):
                bound = starts[k]
        try:
            fn = Function(image, target, bound,
                          max_instructions=max(2048, min(16384, span)),
                          max_span=max(16384, min(131072, span)),
                          allow_calls=True, allow_tail=True,
                          allow_indirect_calls=True, allow_untranslated=True)
            body = fn.emit()
        except Exception as error:
            failures[target] = str(error)
            continue
        if fn.untranslated:
            failures[target] = {hex(a): str(v) for a, v in fn.untranslated.items()}
        seen[target] = (fn.name, body)
        headers |= {h for h, markers in lift.EXTENSION_HEADERS.items()
                    if any(marker in body for marker in markers)}
        for ins in fn.instructions.values():
            if ins.mnemonic in ('call', 'jmp') and ins.op_str.startswith('0x'):
                address = int(ins.op_str, 16)
                if image.executable(address) and address not in fn.instructions:
                    todo.append(address)
    text = ['#include "runtime.h"']
    text += ['#include "%s"' % h for h in sorted(headers)]
    text += ['int %s(SeCpu*);' % n for n, _ in seen.values()]
    text += [b for _, b in seen.values()]
    text += ['int xapo_redist_dispatch64(SeCpu*c,uint64_t t){switch(t){' +
             ''.join('case UINT64_C(%#x):return %s(c);' % (a, n)
                     for a, (n, _) in sorted(seen.items())) +
             'default:c->rip=t;return c->error=SE_TARGET;}}']
    output.write_text('\n'.join(text) + '\n')
    # Isolated original-reverb DSO input: initial image + typed IAT identity
    # metadata. Both generated C files contain private original bytes.
    mapped = bytearray(image.data)
    mapped += bytes(image.pe.OPTIONAL_HEADER.SizeOfImage - len(mapped))
    imports = []
    for descriptor in image.pe.DIRECTORY_ENTRY_IMPORT:
        for symbol in descriptor.imports:
            name = symbol.name.decode('ascii') if symbol.name else '#'+str(symbol.ordinal)
            address = 0x7100000000 + 16*len(imports)
            struct.pack_into('<Q', mapped, symbol.address-image.base, address)
            imports.append((address,name))
    image_c = ['#include <stddef.h>', '#include <stdint.h>',
               'typedef struct {uint64_t address;char name[32];}SeOriginalImport64;',
               'const uint8_t se_original_reverb_image64[0x8b000]={']
    image_c += [','.join('0x%02x'%b for b in mapped[i:i+32])+',' for i in range(0,len(mapped),32)]
    image_c += ['};','const SeOriginalImport64 se_original_reverb_imports64[]={']
    image_c += ['{UINT64_C(%#x),"%s"},'%(address,name) for address,name in imports]
    image_c += ['};','const size_t se_original_reverb_import_count64=%d;'%len(imports)]
    output.with_suffix('.image.c').write_text('\n'.join(image_c)+'\n')
    report = {'sha256': image.sha256, 'generated_bodies_NOT_coverage': len(seen),
              'failures': {hex(a): v for a, v in failures.items()},
              'headers': sorted(headers), 'targets': [hex(a) for a in sorted(seen)]}
    output.with_suffix('.json').write_text(json.dumps(report, indent=2)+'\n')
    print(json.dumps({k: v for k, v in report.items() if k != 'targets'}))
    return not failures

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--dll', default=str(PRIVATE/'XAudio2_7.dll'))
    parser.add_argument('--seeds', default=str(PRIVATE/'executed-functions.json'))
    parser.add_argument('--output', default=str(PRIVATE/'lifted.c'))
    args = parser.parse_args()
    seeds = [int(a, 0) for a in json.loads(Path(args.seeds).read_text())]
    raise SystemExit(0 if generate(args.dll, seeds, args.output) else 1)
