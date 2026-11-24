#!/usr/bin/env python3
"""Private generated-bundle comparison; emitted report contains hashes, never game C.

The deliberately narrow normalizer selects the disabled emitted safepoint profile
without expanding headers. Unexpected conditional syntax is rejected. This is a
text comparison, not an instruction-equivalence or execution-coverage oracle.
"""
import argparse
import collections
import hashlib
import json
from pathlib import Path
import re
import tarfile


def sha(data):
    return hashlib.sha256(data).hexdigest()


def disabled_guard(data):
    output = []
    stack = []
    for line in data.decode().splitlines(keepends=True):
        text = line.strip()
        if text.startswith(('#if ', '#ifdef ', '#ifndef ')):
            if text not in (
                '#if defined(SE64_INLINE_SAFEPOINT) && defined(SE64_BLOCK_OBSERVER_GUARD)',
                '#ifdef SE64_BLOCK_OBSERVER_GUARD', '#ifdef SE64_INLINE_SAFEPOINT',
                '#if defined(SE64_INLINE_SAFEPOINT)',
            ):
                raise ValueError('unrecognized generated conditional: ' + text)
            stack.append(False)
        elif text == '#else':
            if not stack:
                raise ValueError('unmatched else')
            stack[-1] = not stack[-1]
        elif text == '#endif':
            if not stack:
                raise ValueError('unmatched endif')
            stack.pop()
        elif not all(stack):
            continue
        elif text == '#include "block_observer64.h"':
            continue
        else:
            # The last ABI argument authenticates the raw emitted body. It must
            # differ when optional text differs; image/runtime remain compared.
            line = re.sub(r'(SE_BODY_ABI_INIT64\([^\n]*,)"[0-9a-f]{64}"\);',
                          r'\1"BODY_DIGEST");', line)
            output.append(line)
    if stack:
        raise ValueError('unclosed conditional')
    return ''.join(output).encode()


def compare(old_archive, new_bundle, report, expected_index=None):
    new_bundle = Path(new_bundle)
    expected = json.loads(Path(expected_index).read_text()) if expected_index else None
    rows = []
    old_names = set()
    totals = collections.Counter()
    old_manifest = None
    with Path(old_archive).open('rb', buffering=8 << 20) as stream, \
            tarfile.open(fileobj=stream, mode='r|*', bufsize=1 << 20) as archive:
        for member in archive:
            if not member.isfile():
                continue
            rel = member.name.removeprefix('bundle/')
            old_names.add(rel)
            before = archive.extractfile(member).read()
            if rel == 'manifest.json':
                old_manifest = json.loads(before)
            if expected is not None and sha(before) != expected[rel]:
                raise ValueError('old archive/index mismatch: ' + rel)
            after = (new_bundle / rel).read_bytes()
            is_body = bool(re.fullmatch(r'src/body_[0-9a-f]{16}\.c', rel))
            if before == after:
                totals['unchanged_bodies' if is_body else 'unchanged_metadata_files'] += 1
                continue
            row = dict(path=rel, old_sha256=sha(before), new_sha256=sha(after),
                       old_bytes=len(before), new_bytes=len(after))
            if is_body:
                same = disabled_guard(before) == disabled_guard(after)
                row.update(target=hex(int(Path(rel).stem[5:], 16)),
                           disabled_guard_text_equal=same,
                           reason=('optional_observer_block_guards_and_authenticated_body_digest'
                                   if same else 'other_generated_change_requires_review'))
                totals['changed_bodies'] += 1
                totals[row['reason']] += 1
            else:
                row['reason'] = ('manifest_and_lookup_identity_rebuilt_from_new_body_digests'
                                 if rel in ('manifest.json', 'src/bundle_table.c', 'build-report.json')
                                 else 'support_header_or_build_metadata_change')
                totals['changed_metadata_files'] += 1
            rows.append(row)
    if expected is not None and set(expected) != old_names:
        raise ValueError('archive file set differs from authenticated index')
    new_names = {str(p.relative_to(new_bundle)) for p in new_bundle.rglob('*') if p.is_file()}
    additions = sorted(new_names - old_names)
    # Roots/image identities are checked independently of text normalization.
    if old_manifest is None:
        raise ValueError('old archive has no bundle manifest')
    new_manifest = json.loads((new_bundle / 'manifest.json').read_text())
    identity = lambda m: [(e['target'], e['image_sha256']) for e in m['entries']]
    roots_equal = identity(old_manifest) == identity(new_manifest)
    runtime_equal = old_manifest['runtime_sha256'] == new_manifest['runtime_sha256']
    result = dict(pass_=roots_equal and runtime_equal and not totals['other_generated_change_requires_review'],
                  roots_and_images_equal=roots_equal, runtime_equal=runtime_equal,
                  old_count=old_manifest['count'], new_count=new_manifest['count'],
                  totals=dict(totals), additions=additions, changed_files=rows,
                  scope='raw file hashes and disabled optional-guard text comparison; no execution claim')
    Path(report).write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({k: v for k, v in result.items() if k != 'changed_files'}), flush=True)
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--old-archive', required=True)
    parser.add_argument('--new-bundle', required=True)
    parser.add_argument('--old-index')
    parser.add_argument('--report', required=True)
    args = parser.parse_args()
    if not compare(args.old_archive, args.new_bundle, args.report, args.old_index)['pass_']:
        raise SystemExit(1)
