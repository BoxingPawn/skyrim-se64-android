#!/usr/bin/env python3
"""List HOST-compiled body targets absent from an Android bundle snapshot.

This is compilation evidence, never execution/coverage. Read only manifests and
bundle label metadata. --config-out emits additional roots for a relift build.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re


def compiled_targets(paths):
    targets = {}
    for path in paths:
        for row in json.loads(Path(path).read_text()):
            if row.get('phase') != 'compiled_NOT_execution':
                continue
            request = row.get('request', '')
            match = re.fullmatch(r'[0-9a-f]{16}-([0-9a-f]{16})', request)
            if not match:
                raise ValueError(f'{path}: malformed compiled request')
            target = int(match[1], 16)
            if 'target' in row and int(row['target'], 0) != target:
                raise ValueError(f'{path}: request/target mismatch')
            targets.setdefault(target, []).append(str(path))
    return targets


def compare(bundle, manifests, table=None):
    metadata = json.loads(Path(bundle).read_text())
    roots = {int(row['target'], 0) for row in metadata['entries']}
    labels = set()
    if table:
        from bundle_label_index64 import scan_label_table64
        labels, _ = scan_label_table64(table, metadata['entries'])
    profiles=[]
    for path in manifests:
        setup=next((row for row in json.loads(Path(path).read_text()) if row.get('phase')=='setup'), {})
        profiles.append({'manifest':str(path),'runtime_sha256':setup.get('runtime_sha256'),
                         'image_sha256':setup.get('image_sha256')})
    runtime_known=bool(metadata.get('runtime_sha256')) and all(row['runtime_sha256'] for row in profiles)
    runtime_compatible=all(row['runtime_sha256']==metadata['runtime_sha256'] for row in profiles) if runtime_known else None
    observed = compiled_targets(manifests)
    missing = sorted(observed.keys() - roots - labels)
    return {'scope': 'HOST compiled_NOT_execution; no execution or gameplay coverage claim',
            'bundle_manifest': str(bundle),
            'bundle_manifest_sha256': hashlib.sha256(Path(bundle).read_bytes()).hexdigest(),
            'bundle_id': metadata.get('bundle_id_sha256', 'legacy-no-bundle-id'),
            'bundle_runtime_sha256': metadata.get('runtime_sha256'),
            'run_profiles': profiles, 'runtime_compatible': runtime_compatible,
            'bundle_table': str(table) if table else None,
            'comparison': 'roots_and_instruction_labels' if table else 'root_only_candidates',
            'manifests': [str(x) for x in manifests],
            'compiled_targets': len(observed), 'bundle_roots': len(roots),
            'covered_interior_targets': len(observed.keys() & (labels - roots)),
            'missing_count': len(missing),
            'missing': [{'target': hex(t), 'manifests': observed[t]} for t in missing]}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--bundle', type=Path, required=True, help='bundle manifest.json')
    p.add_argument('--bundle-table', type=Path, help='matching src/bundle_table.c (auto-detected)')
    p.add_argument('--root', type=Path, help='root15 run directory; reads latest N run manifests')
    p.add_argument('--runs', type=int, default=8)
    p.add_argument('--manifest', type=Path, action='append', default=[])
    p.add_argument('--json-out', type=Path)
    p.add_argument('--config-out', type=Path, help='additional_roots config, merge into existing local-indirect config')
    a = p.parse_args()
    manifests = list(a.manifest)
    if a.root:
        if a.runs < 1:
            p.error('--runs must be positive')
        manifests += sorted(a.root.glob('asset-local-*/bodies/manifest.json'),
                            key=lambda x: x.stat().st_mtime, reverse=True)[:a.runs]
    if not manifests:
        p.error('no run manifests found; supply --root or --manifest')
    table = a.bundle_table
    if table is None:
        candidate = a.bundle.parent / 'src/bundle_table.c'
        if candidate.is_file():
            table = candidate
    result = compare(a.bundle, manifests, table)
    if a.json_out:
        a.json_out.write_text(json.dumps(result, indent=2) + '\n')
    if a.config_out:
        if not table:
            p.error('--config-out requires the matching label table to exclude interior targets')
        a.config_out.write_text(json.dumps({'additional_roots': [x['target'] for x in result['missing']]}, indent=2) + '\n')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
