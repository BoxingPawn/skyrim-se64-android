"""Transfer only compile-unit membership when original instruction identities match.

The result is a complete partition plan, explicitly not a compilation report.
It contains no inherited object paths, object hashes, binary hashes or timings.
The ordinary compiler still preprocesses/compiles every selected current source.
"""
from copy import deepcopy
from hot_units64 import unit_members

def derive_partition_plan64(reference, old_manifest, current_manifest, *,
                            reference_sha256, old_manifest_sha256,
                            current_manifest_sha256):
    for key in ('count','main_image_sha256','entries'):
        if old_manifest.get(key)!=current_manifest.get(key):
            raise ValueError('canonical original instruction identities differ: '+key)
    entries=current_manifest['entries'];roots={int(e['target'],16) for e in entries}
    if len(roots)!=current_manifest['count'] or len(entries)!=len(roots):
        raise ValueError('duplicate/missing canonical root')
    members,ownership=unit_members(reference)
    if set(ownership)!=roots:
        raise ValueError('partition closure differs from manifest')
    if reference['manifest_sha256']!=old_manifest_sha256 or reference['runtime_sha256']!=old_manifest['runtime_sha256']:
        raise ValueError('reference report/manifest identity mismatch')
    objects=[{k:deepcopy(row[k]) for k in ('source','targets','optimization','flags')}
             for row in reference['objects']]
    return dict(format=1,kind='authenticated_compile_partition_plan',complete=True,
                not_compilation_evidence=True,errors=[],
                manifest_sha256=current_manifest_sha256,
                runtime_sha256=current_manifest['runtime_sha256'],
                flags=deepcopy(reference['flags']),objects=objects,
                derived_from=dict(compile_report_sha256=reference_sha256,
                                  manifest_sha256=old_manifest_sha256,
                                  runtime_sha256=old_manifest['runtime_sha256']),
                transfer_proof='Exact root/image/canonical instruction-body SHA equality; membership/flags only. Runtime snapshot, ABI admission and new objects need independent checks.')
