#!/usr/bin/env python3
"""Compare a static frontier graph to an actual AOT ELF root/label index.

Function-root availability alone misses local indirect case targets. A retained
body can tail-dispatch to an address absent from both lookup tables. This tool
reports such candidates and can emit additional empty root maps; it never edits
an existing bundle, branch map, guest register or runtime. Keep outputs private.
"""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
from frontier_scan64 import chain, distances

DIRECT = {'direct_call', 'direct_tail', 'conditional_tail',
          'boundary_fallthrough', 'declared_jump_table'}
CANDIDATE = DIRECT | {'address_take_candidate', 'vtable_registration_candidate'}


def compare(graph, available, roots=None):
    roots = list(roots or graph['roots'])
    direct = distances(roots, graph['edges'], DIRECT)
    candidate = distances(roots, graph['edges'], CANDIDATE)
    missing_functions = sorted(set(graph['functions'])-available, key=lambda t: int(t, 0))
    rows = []
    seen = set()
    for switch in graph['declared_switch_sites']:
        missing = sorted(set(switch['targets'])-available, key=lambda t: int(t, 0))
        key = (switch['function'], switch['site'])
        if not missing or key in seen:
            continue
        seen.add(key)
        function = switch['function']
        path = direct if function in direct else candidate
        rows.append({'function': function, 'site': switch['site'], 'missing_targets': missing,
                     'reachability': 'direct_static' if function in direct else 'conditional_candidate',
                     'chain': chain(path, function), 'observed_execution': False})
    rows.sort(key=lambda r: (r['reachability'] != 'direct_static', len(r['chain']), int(r['site'], 0)))
    targets = sorted({t for r in rows for t in r['missing_targets']}, key=lambda t: int(t, 0))
    return {'scope': 'static prediction; unknown dynamic selection; no execution or gameplay coverage',
            'roots': roots, 'scanned_function_roots': len(graph['functions']),
            'missing_function_roots': missing_functions,
            'missing_case_targets': targets, 'affected_switches': len(rows), 'rows': rows}


def candidate_config(report, image_sha):
    return {'image_sha256': image_sha,
            'functions': {t: {} for t in report['missing_case_targets']},
            'scope': 'additional candidate roots only; normal admission/relift/prefix gates required'}


def classify_seeds(graph, index):
    """Classify every seeded entry using the paired actual ELF, not manifests."""
    roots, labels = set(index['roots']), set(index['labels'])
    return {target: ('root_entry' if int(target, 0) in roots else
                     'label_only' if int(target, 0) in labels else 'missing')
            for target in graph['roots']}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--graph', type=Path, required=True)
    p.add_argument('--bundle', type=Path, required=True, help='actual unstripped bundle ELF')
    p.add_argument('--manifest', type=Path, required=True)
    p.add_argument('--root', action='append', help='rank direct paths from this 0x-address')
    p.add_argument('--out', type=Path, required=True)
    p.add_argument('--config-out', type=Path)
    a = p.parse_args()
    graph = json.loads(a.graph.read_text())
    manifest = json.loads(a.manifest.read_text())
    if graph['image_sha256'] != manifest['main_image_sha256']:
        raise ValueError('graph/bundle main image SHA mismatch')
    # Reuse the ELF parser which independently requires exact record/manifest
    # agreement, sorted unique labels, valid owners, and every root in labels.
    path = Path(__file__).parent/'tools/se64/bundle_audit_frontier64.py'
    spec = importlib.util.spec_from_file_location('se64_frontier_elf', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    index = module.load_bundle(a.bundle, a.manifest)
    report = compare(graph, {hex(t) for t in set(index['roots']) | set(index['labels'])}, a.root)
    report.update(image_sha256=graph['image_sha256'],
                  graph_sha256=hashlib.sha256(a.graph.read_bytes()).hexdigest(),
                  manifest_sha256=hashlib.sha256(a.manifest.read_bytes()).hexdigest(),
                  bundle_id=manifest.get('bundle_id_sha256'),
                  bundle_runtime_sha256=manifest.get('runtime_sha256'),
                  bundle_roots=len(index['roots']), bundle_labels=len(index['labels']),
                  seed_classification=classify_seeds(graph, index))
    a.out.write_text(json.dumps(report, indent=2)+'\n')
    if a.config_out:
        a.config_out.write_text(json.dumps(candidate_config(report, graph['image_sha256']), indent=2)+'\n')
    print(json.dumps({'missing_function_roots': len(report['missing_function_roots']),
                      'affected_switches': report['affected_switches'],
                      'missing_case_targets': len(report['missing_case_targets']),
                      'static_only': True}))


if __name__ == '__main__':
    main()
