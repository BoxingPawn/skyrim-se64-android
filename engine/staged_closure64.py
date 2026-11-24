"""Source-first quoted-include closure for generated native driver inputs.

Scan both sides of preprocessor conditionals (HOST and Android). Immutable
translated seeds and generated declarations have explicit ownership; a file
with a current source counterpart can never be accepted as a baseline seed.
"""
import hashlib
import json
import posixpath
from pathlib import Path
import re

GENERATED = frozenset(('translated.c', 'translated-declarations.h',
    'worker-locale.c', 'worker-locale-declarations.h', 'child-locale-driver.c',
    'baseline-driver.c', 'observed_thread_name_scope.h',
    'postprefix-swap-roots.h', 'nt_diag_names64.h'))
ALIASES = {'xinput_shm64.h': 'input/xinput_shm64.h'}
# Only the accepted SoftFloat include directory is supplied separately by builds.
EXTERNAL = frozenset(('softfloat.h', 'softfloat_types.h', 'internals.h',
                      'primitiveTypes.h', 'primitives.h', 'specialize.h', 'opts-GCC.h'))

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def includes(text):
    # Honor line splices; ignore comments, retaining newlines for directive anchors.
    text = re.sub(r'\\\r?\n', '', text)
    tokens = r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*'
    text = re.sub(tokens, lambda m: ('\n' * m[0].count('\n'))
                  if m[0].startswith(('/*', '//')) else m[0], text, flags=re.S)
    for directive in re.findall(r'^\s*#\s*include\s+([^\n]+)', text, re.M):
        if not directive.lstrip().startswith(('"', '<')):
            raise ValueError('macro include requires explicit resolution: ' + directive)
    return re.findall(r'^\s*#\s*include\s*"([^"\n]+)"', text, re.M)

def relative(name):
    name = posixpath.normpath(name)
    if name.startswith('/') or name == '..' or name.startswith('../'):
        raise ValueError('include escapes staging root: ' + name)
    return name

def closure(directory, source, roots=('child-locale-driver.c', 'worker-locale.c'), *, refresh=False):
    """Refresh source-owned closure or verify exact staged bytes; fail closed.

    Existing unknown headers are rejected: only GENERATED seeds may originate
    outside source. Source-first selection applies recursively, including files
    inherited from the old baseline and headers beneath subdirectories.
    """
    directory, source = Path(directory), Path(source)
    pending, seen, records, external = list(roots), set(), {}, set()
    while pending:
        name = relative(pending.pop())
        if name in seen:
            continue
        seen.add(name)
        target = directory / name
        origin = source / ALIASES.get(name, name)
        if name not in GENERATED and origin.is_file():
            expected = digest(origin)
            if refresh:
                target.parent.mkdir(parents=True, exist_ok=True)
                if not target.parent.resolve().is_relative_to(directory.resolve()):
                    raise ValueError('staging destination escapes owned directory: ' + name)
                if target.is_symlink():
                    target.unlink()  # replace the owned link; never write into a borrowed seed
                target.write_bytes(origin.read_bytes())
            if not target.is_file() or digest(target) != expected:
                raise ValueError('unstaged/stale source include: ' + name)
            records[name] = {'source': ALIASES.get(name, name), 'sha256': expected}
        elif name not in GENERATED:
            raise ValueError('include has no declared source/seed owner: ' + name)
        elif not target.is_file():
            raise ValueError('missing generated/immutable seed: ' + name)
        for inc in includes(target.read_text(errors='strict')):
            candidate = relative(posixpath.join(posixpath.dirname(name), inc))
            # Mirror quoted include search: beside includer, then staging root.
            choices = [candidate]
            if not inc.startswith(('../', '/')):
                choices = list(dict.fromkeys((candidate, relative(inc))))
            chosen = None
            for candidate_name in choices:
                if (candidate_name in GENERATED or
                        (source / ALIASES.get(candidate_name, candidate_name)).is_file()):
                    chosen = candidate_name
                    break
                if (directory/candidate_name).exists():
                    raise ValueError('undeclared staged include shadows source: ' + candidate_name)
            if chosen is None:
                if inc in EXTERNAL:
                    external.add(inc)
                    continue
                raise ValueError('unresolved quoted include: ' + name + ' -> ' + inc)
            pending.append(chosen)
    return {'schema': 1, 'roots': list(roots), 'source_headers': dict(sorted(records.items())),
            'generated_seeds': {x: digest(directory/x) for x in sorted(seen & GENERATED)},
            'external_softfloat_includes': sorted(external)}

def stage(directory, source, roots=('child-locale-driver.c', 'worker-locale.c')):
    report = closure(directory, source, roots, refresh=True)
    # Verify independently after all copies so missing/stale destinations fail now.
    checked = closure(directory, source, roots)
    if report != checked:
        raise ValueError('staging closure changed during preparation')
    (Path(directory)/'staged-include-closure.json').write_text(json.dumps(checked, indent=2)+'\n')
    return checked

if __name__ == '__main__':
    import argparse
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('directory', type=Path)
    p.add_argument('--source', type=Path, default=Path(__file__).resolve().parent)
    p.add_argument('--refresh', action='store_true')
    p.add_argument('--root', action='append')
    a = p.parse_args()
    roots = tuple(a.root or ('child-locale-driver.c', 'worker-locale.c'))
    report = stage(a.directory, a.source, roots) if a.refresh else closure(a.directory, a.source, roots)
    print(json.dumps({'source_headers': len(report['source_headers']), 'generated_seeds': len(report['generated_seeds']), 'verified': True}))
