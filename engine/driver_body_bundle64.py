"""SE64_DRIVER_BODY_BUNDLE build option: route a driver-resident original body to
the bundle's copy of the SAME root after the strict prefix.

Why these bodies are in the driver at all: `prepare_pool_probe.prepare()` writes
the pool `translated.c` (one `int se_f_<addr>(SeCpu*c)` per lifted root) and
`child-locale-driver.c` includes it, so every body of that file is compiled with
the DRIVER flags (the legacy per-instruction shape). The body bundle compiles the
same roots with the play shape into hot units. A driver-resident body therefore
costs the cold shape on every post-prefix execution of that root.

This option adds an ARMED-ONLY reroute: the existing dispatch case keeps its
unchanged legacy call (so the strict prefix, which runs before
`child_after_strict_prefix` is set, is byte-identical), and after the prefix the
same case jumps into the dispatch switch's existing bundle default path, which
resolves the root in the bundle (hot unit) instead of calling the driver copy.

Invariant, proven at BUILD time for every routed address (any failure refuses the
generation):

  1. the address is a case label of the one EH dispatch switch whose body is
     exactly `return child_parallel_legacy64(c,se_f_<addr>);`,
  2. the driver text carries NO `se_current_f_<addr>` (a refreshed body
     deliberately replaces the bundle copy - those must stay in the driver),
  3. the bundle manifest records the address as a root of the pinned image,
  4. the bundle's published per-root source (`<bundle-src>/body_%016x.c`) contains
     exactly one `int se_f_<addr>(SeCpu *c) {` whose complete function text is
     BYTE-IDENTICAL to the driver's copy of that function.

Condition 4 is the load-bearing one: the two copies must execute the same
statements, otherwise routing to the bundle would change post-prefix behaviour.

    SE64_DRIVER_BODY_BUNDLE=0x140d28f60,0x140cef900
    SE64_DRIVER_BODY_BUNDLE_SRC=<bundle publication dir with src/body_*.c>
    SE64_DRIVER_BODY_BUNDLE_MANIFEST=<bundle/manifest.json>
    SE64_DRIVER_BODY_OMIT=<proof.json>   # optional: write the proof rows here

Unset = byte-identical generated driver.
"""
import hashlib
import json
import os
import re
from pathlib import Path

MARKER = '/* SE64_DRIVER_BODY_BUNDLE'
DEFAULT_ANCHOR = 'default:{'
CASE_FMT = 'case UINT64_C({addr}):return child_parallel_legacy64(c,se_f_{bare});'


def enabled64(environ=None):
    env = os.environ if environ is None else environ
    return bool(env.get('SE64_DRIVER_BODY_BUNDLE', '').strip())


def addresses64(environ=None):
    env = os.environ if environ is None else environ
    text = env.get('SE64_DRIVER_BODY_BUNDLE', '')
    out = []
    for item in text.split(','):
        item = item.strip()
        if not item:
            continue
        address = int(item, 0)
        if not 0x140000000 <= address < 0x150000000:
            raise ValueError('driver body bundle: address outside the main image: ' + item)
        out.append(address)
    return out


def function_text64(text, address):
    """Complete `int se_f_<addr>(SeCpu *c) {` ... `}` text, or None."""
    head = 'int se_f_%x(SeCpu *c) {' % address
    if text.count(head) != 1:
        return None
    start = text.index(head)
    depth = 0
    for i in range(start, len(text)):
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
    return None


def bundle_source64(src_dir, address):
    path = Path(src_dir) / ('body_%016x.c' % address)
    if not path.exists():
        return None, str(path)
    return path.read_text(), str(path)


def manifest_roots64(manifest_path):
    data = json.loads(Path(manifest_path).read_text())
    roots = {}
    for entry in data.get('entries', []):
        roots[int(entry['target'], 16)] = entry
    return roots, data.get('main_image_sha256')


def prove64(driver_text, addresses, src_dir, manifest_path, body_source=None):
    """Build-time proof rows. Raises ValueError on the first failed invariant."""
    roots, image_sha = manifest_roots64(manifest_path)
    rows = []
    for address in addresses:
        bare = '%x' % address
        entry = roots.get(address)
        if entry is None:
            raise ValueError('driver body bundle 0x%x: not a root of the bundle manifest'
                             % address)
        if image_sha and entry.get('image_sha256') not in (None, image_sha):
            raise ValueError('driver body bundle 0x%x: manifest root belongs to another image'
                             % address)
        expected = CASE_FMT.format(addr=hex(address), bare=bare)
        if driver_text.count(expected) != 1:
            raise ValueError('driver body bundle 0x%x: dispatch case is not the exact '
                             'legacy form (refreshed or hand-routed body?)' % address)
        if 'se_current_f_' + bare in driver_text:
            raise ValueError('driver body bundle 0x%x: address is a refreshed body '
                             '(se_current_f_%s) and must stay in the driver'
                             % (address, bare))
        driver_fn = function_text64(driver_text if body_source is None else body_source,
                                    address)
        if driver_fn is None:
            raise ValueError('driver body bundle 0x%x: driver body not found exactly once'
                             % address)
        bundle_text, bundle_path = bundle_source64(src_dir, address)
        if bundle_text is None:
            raise ValueError('driver body bundle 0x%x: bundle per-root source missing: %s'
                             % (address, bundle_path))
        bundle_fn = function_text64(bundle_text, address)
        if bundle_fn is None:
            raise ValueError('driver body bundle 0x%x: bundle source has no single body' % address)
        driver_sha = hashlib.sha256(driver_fn.encode()).hexdigest()
        bundle_sha = hashlib.sha256(bundle_fn.encode()).hexdigest()
        row = {'address': hex(address), 'case': expected,
               'driver_bytes': len(driver_fn), 'bundle_bytes': len(bundle_fn),
               'driver_sha256': driver_sha, 'bundle_sha256': bundle_sha,
               'bundle_source': bundle_path, 'identical': driver_sha == bundle_sha}
        if not row['identical']:
            first = 0
            for first in range(min(len(driver_fn), len(bundle_fn))):
                if driver_fn[first] != bundle_fn[first]:
                    break
            row['first_difference_at'] = first
            row['driver_head'] = driver_fn[max(0, first - 60):first + 60]
            row['bundle_head'] = bundle_fn[max(0, first - 60):first + 60]
            raise ValueError('driver body bundle 0x%x: driver body text is NOT identical to '
                             'the bundle copy (driver %s %dB vs bundle %s %dB, first difference '
                             'at byte %d) - the stated invariant does not hold, refusing'
                             % (address, driver_sha[:12], len(driver_fn), bundle_sha[:12],
                                len(bundle_fn), first))
        rows.append(row)
    return rows


def patch_driver_body_bundle64(driver, src_dir=None, manifest_path=None,
                               addresses=None, enabled=None, body_source=None):
    """Insert the armed-only reroute. Returns (text, metadata). Default: unchanged.

    `body_source` is the generated body text (translated.c plus the generated
    worker-locale.c) - the driver file itself only includes it. The proof reads
    the driver copies from there and the reroute is inserted into `driver`.
    """
    if enabled is None:
        enabled = enabled64()
    if not enabled:
        return driver, None
    if MARKER in driver:
        raise ValueError('SE64_DRIVER_BODY_BUNDLE already applied')
    if addresses is None:
        addresses = addresses64()
    src_dir = src_dir or os.environ.get('SE64_DRIVER_BODY_BUNDLE_SRC')
    manifest_path = manifest_path or os.environ.get('SE64_DRIVER_BODY_BUNDLE_MANIFEST')
    if not src_dir or not manifest_path:
        raise ValueError('SE64_DRIVER_BODY_BUNDLE needs _SRC (bundle src/body_*.c) and '
                         '_MANIFEST (bundle manifest.json) for the text-identity proof')
    bodies = driver if body_source is None else body_source
    rows = prove64(driver, addresses, src_dir, manifest_path, body_source=bodies)
    proof_path = os.environ.get('SE64_DRIVER_BODY_OMIT')
    if proof_path:
        Path(proof_path).write_text(json.dumps(
            {'option': 'SE64_DRIVER_BODY_BUNDLE', 'invariant': 'driver body text byte-identical '
             'to the bundle per-root source', 'rows': rows}, indent=2) + '\n')
    # the dispatch switch's own bundle default becomes a goto target
    start = driver.index('static int child_eh_dispatch_inner64(SeCpu *c,uint64_t target){')
    switch = driver.index('switch(target){', start)
    default = driver.index('default:', switch)
    if driver[default:default + len(DEFAULT_ANCHOR)] != DEFAULT_ANCHOR:
        raise ValueError('unexpected bundle default anchor in the dispatch switch')
    driver = (driver[:default] + 'default: child_driver_bundle64:{'
              + driver[default + len(DEFAULT_ANCHOR):])
    for address in addresses:
        bare = '%x' % address
        old = CASE_FMT.format(addr=hex(address), bare=bare)
        new = ('case UINT64_C(%s):if(child_dispatch_armed&&child_after_strict_prefix)'
               'goto child_driver_bundle64;return child_parallel_legacy64(c,se_f_%s); %s: '
               'armed-only reroute to the bundle copy */' % (hex(address), bare, MARKER))
        driver = driver.replace(old, new, 1)
    if driver.count('goto child_driver_bundle64;') != len(addresses):
        raise ValueError('reroute not emitted exactly once per address')
    return driver, {
        'build_option': 'SE64_DRIVER_BODY_BUNDLE',
        'addresses': [hex(a) for a in addresses],
        'proof': rows,
        'route': 'after the strict prefix the case jumps to the dispatch switch bundle '
                 'default (bundle lookup by target); before/without the prefix the '
                 'unchanged legacy driver call runs, so the prefix is untouched',
        'proof_json': proof_path,
        'default': 'unset leaves the generated driver byte-identical',
    }
