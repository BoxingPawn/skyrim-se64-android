#!/usr/bin/env python3
"""Authenticate missing interior switch roots against a paired actual AOT ELF.

Consume a whole-image discovery report; independently repeat its original-byte
proof before admitting any roots. Trap edges stay in the proof but never become
body proposals. Outputs (including original-derived manifests) must be private.
No execution, device action, guest control-flow alteration or coverage claim.
"""
import argparse
import bisect
import hashlib
import json
from pathlib import Path

from pe64 import Image
from body_bundle64 import MAIN_SHA, chain_limit_for, indirect_validator_for, lift_target
from bundle_case_validate64 import prove_switch
from bundle_frontier_elf64 import load_bundle
from postcart_switches64 import recover_switches


def digest(path):
    with Path(path).open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def recover_gap_switches(image, graph, roots, proven_sites):
    """Try authenticated existing bundle roots inside executable unwind gaps.

    Sweeping a gap from its preceding unwind end can start in INT3 padding.
    A known bundle entry supplies an independent candidate start, never a
    guessed skip over padding. The full original proof must still succeed.
    No alternate root is invented inside a RUNTIME_FUNCTION interval.
    """
    ranges = sorted(image.unwind_ranges())
    starts = [a for a, _, _ in ranges]
    roots = sorted(roots)
    proofs, attempts, rejected = [], [], []
    for row in graph['unresolved_indirect']:
        if row['kind'] != 'jmp' or row['site'] in proven_sites:
            continue
        jump = image.decode(int(row['site'], 0))
        from capstone import x86
        if not jump.operands or jump.operands[0].type != x86.X86_OP_REG or jump.operands[0].size != 8:
            continue
        from switch_interval_proof64 import shape
        try:
            shape(image, int(row['site'], 0))
        except (AssertionError, ValueError, StopIteration):
            continue
        site = int(row['site'], 0)
        k = bisect.bisect_right(starts, site)
        if k and site < ranges[k-1][1]:
            continue
        low = ranges[k-1][1] if k else min(a for a, _ in image.code)
        candidates = roots[bisect.bisect_left(roots, max(low, site-65536)):bisect.bisect_right(roots, site)]
        for root in reversed(candidates):
            if k >= len(ranges) or ranges[k][0]-root > 8192:
                continue
            hint = dict(row, function=hex(root))
            result = recover_switches(image, {'unresolved_indirect': [hint]},
                                      separate_terminal_cases=True, allow_wide_guard=True)
            attempts.append(dict(site=row['site'], candidate_root=hex(root)))
            rejected.extend(result['rejected_shape_candidates'])
            if result['proven_switches']:
                proof = result['proven_switches'][0]
                proof['discovery_entry'] = 'authenticated_bundle_root_in_unwind_gap'
                proofs.append(proof)
                proven_sites.add(row['site'])
                break
    return proofs, dict(attempts=attempts, rejected_shape_candidates=rejected)


def recover_cfg_switches(image, graph, roots, known):
    """Close bounded selector proofs to a fixed point across known switches."""
    from switch_interval_proof64 import shape, infer_interval_bound, prove_interval_switch
    ranges = sorted(image.unwind_ranges());starts = [r[0] for r in ranges]
    roots = sorted(roots);proven = {r['site'] for r in known};candidates = []
    for row in graph['unresolved_indirect']:
        if row['kind'] != 'jmp' or row['site'] in proven:continue
        try:shape(image,int(row['site'],0))
        except (AssertionError,ValueError,StopIteration):continue
        candidates.append(row)
    result,rejections,rounds = [],[],[]
    while True:
        added = 0
        for row in candidates:
            if row['site'] in proven:continue
            site = int(row['site'],0);k = bisect.bisect_right(starts,site)
            if k and site < ranges[k-1][1]:
                entries = [ranges[k-1][0]]
            else:
                low = ranges[k-1][1] if k else min(a for a,_ in image.code)
                entries = [r for r in reversed(roots[bisect.bisect_left(roots,max(low,site-8192)):bisect.bisect_right(roots,site)])
                           if k < len(ranges) and ranges[k][0]-r <= 8192]
            for root in entries:
                try:
                    bound = infer_interval_bound(image,root,site,known+result)
                    for retry in range(64):
                        try:
                            proof = prove_interval_switch(image,root,site,bound,known+result)
                            break
                        except AssertionError as error:
                            detail = error.args[0] if error.args else None
                            if (isinstance(detail,tuple) and detail[0] == 'selector not bounded on every CFG path'
                                    and bound < detail[1][1] < 4096):
                                bound = detail[1][1]
                                continue
                            raise
                    else:raise ValueError('selector bound exceeded 64 monotone retries')
                except (AssertionError,ValueError,KeyError,StopIteration) as error:
                    rejections.append(dict(site=row['site'],root=hex(root),reason=str(error)))
                    continue
                proof['discovery_entry'] = 'authenticated_entry_and_original_selector_dataflow'
                result.append(proof);proven.add(row['site']);added += 1
                break
        rounds.append(added)
        if not added:break
    return result,dict(round_additions=rounds,shape_candidates=len(candidates),
                       remaining_sites=[r['site'] for r in candidates if r['site'] not in proven],
                       rejected_attempts=rejections)


def admit(image, proofs, available):
    ends = {a: b for a, b, _ in image.unwind_ranges()}
    unwind = ends, sorted(ends)
    validate = indirect_validator_for(image, unwind)
    limit = chain_limit_for(image, unwind)
    authenticated, provenance = [], {}
    for row in proofs:
        targets = {int(t, 0) for t in row['targets']}
        terminal = {t for t in targets if image.decode(t).mnemonic in ('int3', 'ud2')}
        proposed = targets-terminal
        if row.get('proof_kind') == 'interval-selector-cfg':
            from switch_interval_proof64 import prove_interval_switch
            fresh = prove_interval_switch(image,int(row['fragment'],0),int(row['site'],0),
                                          row['bound_inclusive'],authenticated)
        else:
            fresh = prove_switch(image, int(row['fragment'], 0), int(row['site'], 0), sorted(proposed), allow_wide_guard=True)
        if set(map(lambda t: int(t, 0), fresh['targets'])) != targets:
            raise ValueError('discovery/original table disagreement')
        if {int(t, 0) for t in row.get('terminal_targets', [])} != terminal:
            raise ValueError('terminal classification disagreement')
        fresh['terminal_targets'] = [hex(t) for t in sorted(terminal)]
        fresh['admissible_targets'] = [hex(t) for t in sorted(proposed)]
        authenticated.append(fresh)
        for t in proposed-available:
            provenance.setdefault(t, []).append(dict(fragment=fresh['fragment'], site=fresh['site']))
    accepted, rejected = [], []
    for target in sorted(provenance):
        try:
            reason = validate(target)
            if reason is not None:
                raise ValueError(reason)
            fn = lift_target(image, target, None, unwind, limit)
            if fn.untranslated:
                raise ValueError('standalone case contains untranslated instructions')
            # Full standalone CFG intervals must be disjoint, not merely its
            # proposed entry. Function also rejects overlaps during discovery.
            high = target
            for pc, ins in sorted(fn.instructions.items()):
                if pc < high:
                    raise ValueError('overlapping standalone CFG')
                high = pc+ins.size
            accepted.append(dict(target=hex(target), image_sha256=image.sha256,
                                 source_sha256=hashlib.sha256(fn.emit(multi_entry=True).encode()).hexdigest(),
                                 instruction_sites=len(fn.instructions),
                                 tails=[hex(t) for t in sorted(fn.tails)],
                                 calls=[hex(t) for t in sorted(fn.calls)],
                                 switch_provenance=provenance[target]))
        except (ValueError, AssertionError) as error:
            rejected.append(dict(target=hex(target), reason=str(error), switch_provenance=provenance[target]))
    return authenticated, accepted, rejected


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ('image', 'proofs', 'bundle', 'manifest', 'output'):
        p.add_argument('--'+name, type=Path, required=True)
    p.add_argument('--graph', type=Path, help='whole-image jump census; also try wide guards and authenticated gap entries')
    p.add_argument('--interval-cfg',action='store_true',help='also authenticate finite selector ranges across original CFG joins (requires --graph)')
    a = p.parse_args()
    if Path(__file__).resolve().parent in a.output.resolve().parents:
        raise ValueError('reports must remain private outside source')
    im = Image(a.image)
    report = json.loads(a.proofs.read_text())
    manifest = json.loads(a.manifest.read_text())
    if im.sha256 != MAIN_SHA or report['image_sha256'] != MAIN_SHA or manifest['main_image_sha256'] != MAIN_SHA:
        raise ValueError('image pin mismatch')
    census = report['census']
    if census['swept_bytes'] != census['executable_bytes'] or census['executable_bytes'] != sum(b-a for a, b in im.code):
        raise ValueError('incomplete executable discovery sweep')
    index = load_bundle(a.bundle, a.manifest)
    discovery = report['proven_switches']
    extra_discovery = {}
    if a.graph:
        graph = json.loads(a.graph.read_text())
        if graph['image_sha256'] != MAIN_SHA or graph['census'] != census:
            raise ValueError('whole-image graph/report disagreement')
        expanded = recover_switches(im, graph, separate_terminal_cases=True, allow_wide_guard=True)
        discovery = expanded['proven_switches']
        main_roots = {int(e['target'], 0) for e in manifest['entries'] if e['image_sha256'] == MAIN_SHA}
        gap_proofs, extra_discovery = recover_gap_switches(im, graph, main_roots, {r['site'] for r in discovery})
        discovery += gap_proofs
        extra_discovery['graph_sha256'] = digest(a.graph)
        extra_discovery['expanded_primary_rejections'] = expanded['rejected_shape_candidates']
        if a.interval_cfg:
            cfg_proofs,cfg_report = recover_cfg_switches(im,graph,main_roots,discovery)
            discovery += cfg_proofs
            extra_discovery['interval_cfg'] = cfg_report
    elif a.interval_cfg:
        raise ValueError('--interval-cfg requires --graph')
    proofs, accepted, rejected = admit(im, discovery, set(index['labels']) | index['roots'])
    a.output.mkdir(parents=True, exist_ok=True)
    proposal = {k: manifest[k] for k in ('format', 'runtime_sha256', 'main_image_sha256')}
    proposal.update(count=len(accepted), entries=[{k: r[k] for k in ('target', 'image_sha256', 'source_sha256')} for r in accepted])
    result = dict(scope='static authenticated roots; no execution/coverage', image_sha256=im.sha256,
                  input_proofs_sha256=digest(a.proofs), bundle_sha256=digest(a.bundle),
                  manifest_sha256=digest(a.manifest), census=census,
                  proven_switches=len(proofs), accepted_count=len(accepted), rejected=rejected,
                  accepted=accepted, switch_proofs=proofs)
    result['additional_discovery'] = extra_discovery
    for name, data in [('validated-root-manifest.json', proposal), ('admission.json', result)]:
        (a.output/name).write_text(json.dumps(data, indent=2)+'\n')
    print(json.dumps(dict(proven_switches=len(proofs), accepted_count=len(accepted), rejected=len(rejected))), flush=True)


if __name__ == '__main__':
    main()
