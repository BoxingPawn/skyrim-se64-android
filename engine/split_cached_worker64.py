#!/usr/bin/env python3
"""Split emitter-generated worker C without rewriting any function definition.

HOST full ASan/UBSan diagnostics for the complete immutable refresh need bounded
compiler units. Compile each output with -I ORIGINAL_SOURCE_PARENT; link those
objects instead of worker-locale.o. On x86 full sanitizers, also use
-Wl,-T,SOURCE/host_sanitizer_layout64.ld. Android/ordinary FAST builds do not
need that HOST diagnostic layout. Inputs and outputs remain private.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re

FUNCTION = re.compile(r'^int (se_[a-zA-Z0-9_]+)\(SeCpu \*c\) \{$', re.M)


def split_worker64(source, output, per_unit=256):
    if not 1 <= per_unit <= 4096:
        raise ValueError('functions per unit must be in 1..4096')
    data = source.read_text()
    matches = list(FUNCTION.finditer(data))
    if not matches or len({m[1] for m in matches}) != len(matches):
        raise ValueError('unique emitter-generated worker functions required')
    header = data[:matches[0].start()]
    if any(line.strip() and not line.startswith('#include ') for line in header.splitlines()):
        raise ValueError('only emitter include directives may precede worker bodies')
    bodies = [data[m.start():matches[i+1].start() if i+1 < len(matches) else len(data)]
              for i, m in enumerate(matches)]
    # A fresh output directory cannot overwrite a frozen active build.
    output.mkdir(parents=True, exist_ok=False)
    units = []
    for i in range(0, len(bodies), per_unit):
        name = f'worker-{i//per_unit:03d}.c'
        text = header + ''.join(bodies[i:i+per_unit])
        (output/name).write_text(text)
        units.append({'file': name, 'functions': len(bodies[i:i+per_unit]),
                      'sha256': hashlib.sha256(text.encode()).hexdigest()})
    result = {'functions': len(bodies), 'units': units, 'unchanged_function_source': True,
              'source_sha256': hashlib.sha256(data.encode()).hexdigest(),
              'include_directory': str(source.resolve().parent)}
    (output/'manifest.json').write_text(json.dumps(result, indent=2)+'\n')
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--source', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--functions-per-unit', type=int, default=256)
    a = p.parse_args()
    result = split_worker64(a.source, a.output, a.functions_per_unit)
    print(json.dumps({'functions': result['functions'], 'units': len(result['units']),
                      'source_sha256': result['source_sha256']}))


if __name__ == '__main__':
    main()
