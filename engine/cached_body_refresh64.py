"""Audit all immutable AOT bodies and re-lift after serialization.

Only the pinned cache is accepted. Every old instruction label must remain in
its re-lifted CFG, including labels beyond a split .pdata extent. The old source
and unarmed/prefix routes stay intact; no stopped instruction is retried.
"""
from collections import Counter
import hashlib
import re
from cached_body_semantics64 import relift_cached_cfg64, compare_cached_statements64

PINNED_CACHE_SHA256 = '50920d725286a603f45f367ee6f789ef03f338c7fcb38951d74993f9d029c65a'
PINNED_IMAGE_SHA256 = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
_FUNCTION = re.compile(rb'^int se_f_([0-9a-f]+)\(SeCpu \*c\) \{', re.M)
_LABEL = re.compile(rb'^L_([0-9a-f]+):$', re.M)
_STOP = re.compile(rb'L_([0-9a-f]+):\nc->rip=UINT64_C\((0x[0-9a-f]+)\);\n'
                   rb'if\(se_step\(c\)\)return c->error;\n'
                   rb'return c->error=SE_TARGET; /\* untranslated instruction \*/')


def audit_cached_bodies64(data, image, existing, ends):
    """Return private per-body analysis and refreshed source (never game bytes in Git).

    `ends` remains in the API for prepare compatibility. The immutable body's
    exact label set is the bound/proof here: some old bodies cross split unwind
    fragments, so using ends[root] would silently discard reachable old blocks.
    """
    if getattr(image, 'sha256', None) != PINNED_IMAGE_SHA256:
        raise ValueError('immutable cached image SHA256 changed')
    if hashlib.sha256(data).hexdigest() != PINNED_CACHE_SHA256:
        raise ValueError('immutable cached source SHA256 changed; inspect before refresh')
    matches = list(_FUNCTION.finditer(data))
    roots = [int(m[1], 16) for m in matches]
    if len(set(roots)) != len(roots) or set(roots) != set(existing):
        raise ValueError('immutable cached function index changed')
    result = []
    counted = 0
    for i, match in enumerate(matches):
        body = data[match.start():matches[i+1].start() if i+1 < len(matches) else len(data)]
        stops = list(_STOP.finditer(body))
        if len(stops) != body.count(b'/* untranslated instruction */'):
            raise ValueError('immutable cached stop anchor changed')
        counted += len(stops)
        address = roots[i]
        labels = [int(v, 16) for v in _LABEL.findall(body)]
        old_stops = [int(s[1], 16) for s in stops]
        if (len(set(labels)) != len(labels) or not labels or min(labels) != address or
                any(int(s[1], 16) != int(s[2], 16) for s in stops) or
                len(set(old_stops)) != len(old_stops)):
            raise ValueError('immutable cached labels/stop PCs changed')
        function = relift_cached_cfg64(image, address, body.decode())
        if set(function.instructions) != set(labels):
            raise ValueError('current cached CFG differs from immutable instruction labels')
        # Do not introduce a new untranslated stop on a formerly supported site.
        if set(function.untranslated) - set(old_stops):
            raise ValueError('current emitter regressed a supported cached instruction')
        supported = [pc for pc in old_stops if pc not in function.untranslated]
        name = f'se_current_f_{address:x}'
        emitted = function.emit(block_safepoint=False)
        changes = compare_cached_statements64(body.decode(), emitted, function)
        # The strict-prefix wait owner already has a separately guarded current
        # continuation in pool_main_probe.restore_actual_wait. Keep that route.
        managed_boundary = bool(function.prefix_stops)
        # Recompile every other body with the current runtime: text equality
        # alone cannot establish semantics of helpers in immutable ELF objects.
        refresh = not managed_boundary and (not old_stops or supported or
                                            any(c['semantic'] for c in changes))
        source = function.emit().replace(f'int {function.name}(', f'int {name}(', 1)
        result.append({'address': hex(address), 'name': name,
                       'old_stops': [hex(pc) for pc in old_stops],
                       'now_supported_stops': [hex(pc) for pc in supported],
                       'old_stop_mnemonics': dict(Counter(image.decode(pc).mnemonic for pc in old_stops)),
                       'instructions': len(function.instructions),
                       'unchanged_instruction_labels': True,
                       'old_body_sha256': hashlib.sha256(body).hexdigest(),
                       'untranslated': {hex(k): str(v) for k, v in function.untranslated.items()},
                       'status': 'managed_prefix_boundary' if managed_boundary else 'refresh' if refresh else 'still_unsupported',
                       'changes': changes,
                       'change_classes': dict(Counter(c for change in changes for c in change['classes'])),
                       'current_runtime_rebind': refresh,
                       'cold_prefix_boundary': managed_boundary,
                       'source': source})
    if counted != data.count(b'/* untranslated instruction */'):
        raise ValueError('unowned immutable cached stop')
    return result


def refresh_observed_cached_bodies64(data, image, existing, ends):
    """Refresh all immutable bodies except the separately managed prefix boundary.

    When SE64_FRESH_PREFIX=1 is set during a from-scratch build, translated.c was
    just emitted by the current lifter (with zero untranslated stops), so no legacy
    cache refresh is needed.
    """
    import os
    if os.environ.get('SE64_FRESH_PREFIX') == '1':
        if getattr(image, 'sha256', None) != PINNED_IMAGE_SHA256:
            raise ValueError('immutable cached image SHA256 changed')
        if data.count(b'/* untranslated instruction */') == 0:
            return []
    return [item for item in audit_cached_bodies64(data, image, existing, ends)
            if item['status'] == 'refresh']


def patch_observed_cached_dispatch64(driver, refreshed):
    # One indexed pass: a full immutable refresh has over 14,000 routes. Repeated
    # whole-driver replacements made this quadratic in the number of bodies.
    by_address = {int(item['address'], 16): item for item in refreshed}
    if len(by_address) != len(refreshed):
        raise ValueError('duplicate cached refresh address')
    counts = Counter()
    def replace(match):
        address, symbol = int(match[1], 16), int(match[2], 16)
        if address not in by_address:
            return match[0]
        if address != symbol:
            raise ValueError('cached dispatch identity changed')
        counts[address] += 1
        item = by_address[address]
        return (f"case UINT64_C({item['address']}):return child_dispatch_armed&&child_after_strict_prefix?"
                f"{item['name']}(c):se_f_{address:x}(c);")
    patched = re.sub(r'case UINT64_C\((0x[0-9a-f]+)\):return se_f_([0-9a-f]+)\(c\);', replace, driver)
    if any(counts[address] != 1 for address in by_address):
        raise ValueError('cached dispatch anchor changed')
    return patched
