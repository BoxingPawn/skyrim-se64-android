#!/usr/bin/env python3
"""Bounded save/screenshot/codec dependency and actual-bundle availability audit.

Authenticated entry roots and vtable registrations are static candidates, never
resolved dynamic calls or coverage. All unresolved sites, scan limits, import
profiles and deliberate traps remain in the private report. Empty root output
means only that this bounded scan discovered no missing declared case.
"""
from __future__ import annotations
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path

from frontier_scan64 import checked_vtables, declared_tables, inspect
from frontier_bundle_gaps64 import compare, candidate_config
from newgame_closure64 import MAIN_SHA
from pe64 import Image
from vtarget_harvest64 import harvest_vtables

ENTRY_ROOTS = (
    0x140611fa0, 0x140615310, 0x1406197b0, 0x140619a80,
    0x140607ae0, 0x14060e240, 0x14060eb70, 0x140608c80,
    0x140611d60, 0x140615b00, 0x140651fa0, 0x140651fc0,
    0x140655570, 0x1406556f0, 0x1406557c0, 0x140655800,
    0x140e4b1e0, 0x140e4a0f0, 0x140e4a6a0, 0x140e4a6f0,
    0x14152f010, 0x141531180, 0x14152fbf0, 0x14152fde0,
    0x141543240, 0x1415483e0,
    0x141482c20, 0x141483090, 0x1414e9a30, 0x1414e9130,
)
TYPE_TERMS = ('BGSSaveLoadManager', 'BGSSaveGameBuffer', 'BGSSaveFormBuffer',
              'LZ4Compression', 'ZLibCompression', 'BSWin32SaveDataSystemUtility',
              'BSSaveDataSystemUtilityFile')


def write(path, data):
    path.write_text(json.dumps(data, indent=2)+'\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, required=True)
    parser.add_argument('--tables', type=Path, required=True)
    parser.add_argument('--vtables', type=Path)
    parser.add_argument('--bundle', type=Path, required=True)
    parser.add_argument('--bundle-manifest', type=Path, required=True)
    parser.add_argument('--baseline-driver', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    source = Path(__file__).resolve().parent
    if args.output.resolve() == source or source in args.output.resolve().parents:
        raise ValueError('private audit output must be outside the source tree')
    image = Image(args.image)
    if image.sha256 != MAIN_SHA:
        raise ValueError('pinned original GOG image required')
    all_vtables = (json.loads(args.vtables.read_text()) if args.vtables else
                  dict(image_sha256=image.sha256, vtables=harvest_vtables(image)))
    inventory = dict(image_sha256=all_vtables['image_sha256'],
        vtables=[v for v in all_vtables['vtables'] if any(t in v['type'] for t in TYPE_TERMS)])
    vtables = checked_vtables(image, inventory)
    roots = sorted(set(ENTRY_ROOTS) | {int(t, 0) for v in inventory['vtables'] for t in v['slots']})
    tables = declared_tables(json.loads(args.tables.read_text()), image.sha256)
    graph = inspect(image, roots, tables, max_functions=20000, depth_limit=8,
                    max_ins=8192, virtual_tables=vtables)
    graph['image_sha256'] = image.sha256
    args.output.mkdir(parents=True, exist_ok=True)
    write(args.output/'graph.json', graph)
    write(args.output/'seed-vtables.json', inventory)
    # ELF records/label arrays are authenticated against the exact manifest;
    # function-root counts alone cannot show local case availability.
    from tools.se64.bundle_audit_frontier64 import load_bundle
    index = load_bundle(args.bundle, args.bundle_manifest)
    manifest = json.loads(args.bundle_manifest.read_text())
    if manifest['main_image_sha256'] != image.sha256:
        raise ValueError('bundle original-image mismatch')
    gaps = compare(graph, {hex(t) for t in set(index['roots']) | set(index['labels'])})
    write(args.output/'bundle-gaps.json', gaps)
    write(args.output/'roots.json', candidate_config(gaps, image.sha256))
    # Use the same generated driver transforms as the required compile gate.
    from child_pool_probe import patch_driver
    from eh_driver64 import patch_eh_dispatch64
    from legacy_body64 import patch_legacy_body_entries64
    from importcensus_routes64 import patch_importcensus_routes64
    from port.import_inventory64 import inventory as import_inventory
    driver = patch_importcensus_routes64(patch_legacy_body_entries64(
        patch_eh_dispatch64(patch_driver(args.baseline_driver.read_text()), image)))
    thunks = '\n'.join(f'{0x7001000000+16*i:#x} {library} {symbol["name"]} {symbol["iat"]}'
        for i, (library, symbol) in enumerate((d['dll'], s) for d in image.imports() for s in d['symbols']))
    whole_imports = import_inventory(driver, thunks, source)
    used = {row['name'].split('!', 1)[1] for row in graph['import_sites']}
    selected = [r for r in whole_imports['rows'] if r['name'] in used]
    imports = dict(scope='selected bounded save-graph import dependencies; not execution',
        generated_driver_sha256=whole_imports['driver_sha256'],
        whole_driver_totals={k: whole_imports[k] for k in
            ('imports', 'routed', 'callable_routed', 'imported_data', 'statuses')},
        imports=len(selected), routed=sum(r['routed'] for r in selected),
        statuses=dict(Counter(r['status'] for r in selected)), rows=selected)
    write(args.output/'imports.json', imports)
    result = dict(image_sha256=image.sha256, static_prediction_only=True,
        bundle_id=manifest['bundle_id_sha256'],
        bundle_manifest_sha256=hashlib.sha256(args.bundle_manifest.read_bytes()).hexdigest(),
        tables_sha256=hashlib.sha256(args.tables.read_bytes()).hexdigest(),
        generated_driver_sha256=hashlib.sha256(driver.encode()).hexdigest(),
        roots=len(roots), functions=graph['scanned_functions'],
        instructions=graph['unique_instruction_sites'],
        unresolved_indirect_calls_or_jumps=len(graph['unresolved_indirect']),
        pending_candidates=graph['pending_candidates'], depth_limited_functions=graph['depth_limited_functions'],
        scan_limits=graph['limits'], lifter_stops=graph['lifter_sites'],
        import_statuses=dict(Counter(r['status'] for r in imports['rows'])),
        import_count=len(imports['rows']),
        missing_function_roots=len(gaps['missing_function_roots']),
        missing_case_targets=len(gaps['missing_case_targets']),
        complete_save_graph=False, original_save_verified=False, android_verified=False)
    write(args.output/'summary.json', result)
    print(json.dumps({k: v for k, v in result.items() if k not in ('scan_limits', 'lifter_stops')}))


if __name__ == '__main__':
    main()
