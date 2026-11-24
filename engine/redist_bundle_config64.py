#!/usr/bin/env python3
"""Generate pinned redist roots for the next AOT bundle's --include-bundle-manifest.

Starts at every typed original-redist import in redist64.py and follows only
statically decoded direct calls/tails. Counts are not execution coverage, and
indirect-only targets remain an explicit open limitation.
"""
from __future__ import annotations
import argparse
import hashlib
import json
import re
from pathlib import Path


def required_roots64(specs, image_factory, lift_function):
    roots, reports = {}, []
    for spec in specs:
        im = image_factory(spec['private_path'])
        if im.sha256 != spec['sha256'] or im.base != spec['image_base']:
            raise ValueError('redistributable pin mismatch: '+spec['name'])
        declared = {target: name for target, name in spec['thunks'].values()}
        pending, visited, indirect = list(sorted(declared)), set(), []
        while pending:
            target = pending.pop()
            if target in visited:
                continue
            if not im.executable(target):
                raise ValueError(f'{spec["name"]}: non-executable direct edge {target:#x}')
            visited.add(target)
            function = lift_function(im, target)
            if function.untranslated:
                raise ValueError(f'{spec["name"]}: unsupported instruction in required root {target:#x}: {function.untranslated}')
            body = function.emit(multi_entry=True)
            if target in roots and roots[target]['image_sha256'] != im.sha256:
                raise ValueError('redist target image collision')
            roots[target] = {'target':hex(target), 'image_sha256':im.sha256,
                             'source_sha256':hashlib.sha256(body.encode()).hexdigest()}
            pending.extend(sorted((function.calls | function.tails)-visited))
            if function.indirect_calls:
                indirect.append(hex(target))
        reports.append({'name':spec['name'], 'image_sha256':im.sha256,
                        'import_targets':{hex(t):n for t,n in sorted(declared.items())},
                        'static_closure_roots':len(visited), 'indirect_call_roots':sorted(indirect)})
    return [roots[t] for t in sorted(roots)], reports


def validate_import_roots64(manifest, specs=None):
    """Require every typed redist import in a distributable AOT manifest.

    This needs no original DLL bytes. It is an availability gate; execution,
    direct-call closure and indirect-only targets require separate evidence.
    """
    if specs is None:
        from redist64 import REDIST
        specs = REDIST
    entries = {}
    for entry in manifest['entries']:
        target = int(entry['target'], 16)
        if not 0 <= target < 1 << 64 or target in entries:
            raise ValueError('invalid or duplicate bundle root: '+entry['target'])
        entries[target] = entry
    missing = []
    checked = 0
    for spec in specs:
        for target, name in sorted(spec['thunks'].values()):
            if target not in entries:
                missing.append(f'{spec["name"]}!{name}@{target:#x}')
                continue
            entry = entries[target]
            if entry.get('image_sha256') != spec['sha256']:
                raise ValueError(f'redist import image pin mismatch: {name}@{target:#x}')
            source = entry.get('source_sha256')
            if not isinstance(source, str) or not re.fullmatch('[0-9a-f]{64}', source):
                raise ValueError(f'redist import lacks emitted source pin: {name}@{target:#x}')
            checked += 1
    if missing:
        raise ValueError('bundle omits pinned redist import roots: '+', '.join(missing))
    return {'pass': True, 'typed_import_roots': checked,
            'scope': 'AOT availability only; no original execution or indirect-target completeness'}


def generate64(prior):
    from pe64 import Image
    from body_bundle64 import MAIN_SHA, chain_limit_for, lift_target
    from redist64 import REDIST
    if prior.get('main_image_sha256') != MAIN_SHA or not re.fullmatch('[0-9a-f]{64}',prior.get('runtime_sha256','')):
        raise ValueError('prior bundle main/runtime pin missing')
    cache = {}
    def lift(im, target):
        if im.sha256 not in cache:
            ends = {a:b for a,b,_ in im.unwind_ranges()}
            unwind = (ends, sorted(ends))
            cache[im.sha256] = (unwind, chain_limit_for(im, unwind))
        unwind, chain = cache[im.sha256]
        return lift_target(im, target, None, unwind, chain)
    entries, reports = required_roots64(REDIST, Image, lift)
    existing = {(int(e['target'],16),e['image_sha256']) for e in prior['entries']}
    missing = [e for e in entries if (int(e['target'],16),e['image_sha256']) not in existing]
    manifest = {'format':prior['format'], 'main_image_sha256':MAIN_SHA,
                'runtime_sha256':prior['runtime_sha256'], 'count':len(entries), 'entries':entries}
    return manifest, {'pass':True, 'prior_root_count':len(existing), 'required_roots':len(entries),
                      'missing_roots':len(missing), 'missing_entries':missing, 'modules':reports,
                      'scope':'original import roots plus decoded direct-call/tail closure; indirect-only targets and execution remain open'}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--prior-manifest', required=True, type=Path)
    p.add_argument('--output', required=True, type=Path)
    p.add_argument('--report', required=True, type=Path)
    a = p.parse_args()
    manifest, report = generate64(json.loads(a.prior_manifest.read_text()))
    a.output.write_text(json.dumps(manifest,indent=2)+'\n')
    a.report.write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps({k:v for k,v in report.items() if k not in ('missing_entries','modules')}))

if __name__ == '__main__':
    main()
