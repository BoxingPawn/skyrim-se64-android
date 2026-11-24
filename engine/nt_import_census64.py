#!/usr/bin/env python3
"""SE64 import census (R21 se64-glm-impfn1 step 1, docs/PLAN-SE64-NATIVE-TIER.md 4.6).

Static census of every import thunk the generated child driver routes, taken from the
generated driver TEXT plus the pinned import list (thunks.txt: thunk dll name iat_slot).

For every import: which route serves it (one of the pre-switch range gates, in source
order, or the dispatch switch), which per-dispatch duties precede that route, the exact
case body (size / statements / callees / forward-only), and a classification
(pure | provider-call | stateful | blocking | eh-callback | clock | stop | unrouted).

The classification reuses the ONE proven source of truth for "cannot raise/unwind/call
back" (eh_boundary_set64.FAMILIES + RAISING_TOKENS) and adds a blocking/turn release and
a clock (se_time_query_point64) dimension. Output: imports.tsv + summary.json.

  nt_import_census64.py --driver CHILD-LOCALE-DRIVER.c --thunks thunks.txt --out DIR

Read-only; no game bytes are written anywhere.
"""
import argparse
import json
import os
import re
import sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

DISPATCH_HEAD = 'static int child_eh_dispatch_inner64(SeCpu *c,uint64_t target){'
SWITCH = 'switch(target){'

# Per-dispatch duties of the generated chain, in execution order, with the guard that
# makes each one a no-op for a random import. Everything up to the first gate runs for
# EVERY dispatch (import or body); the gates run until one matches.
DUTIES = (
    ('front_cache', 'dispatch(): se64_front_try64 (bundle/swap-served targets only)'),
    ('fast_thunks', 'dispatch(): child_fast_thunk64 (SE64_FAST_THUNKS pure-leaf table)'),
    ('quiet_prelude', 'dispatch_all_inner64(): fused diagnostic word (else stopcall/'
                      'contention/perf-frame/cartpose/script-handler bracket)'),
    ('eh_boundary', 'dispatch_impl(): child_eh_adopt_filter64 + se_eh_dispatch_enter64 '
                    '(outermost EH setjmp boundary)'),
    ('exit_check', 'inner: se_process_exit_pending64 -> SE_PROCESS_EXIT'),
    ('tail_loop', 'inner: SE_TAIL_PENDING tail trampoline loop'),
    ('time_query', 'inner: se_time_query_point64 (clock targets + opt-in yield only)'),
    ('script_observe', 'inner: child_script_observe (diagnostic observer)'),
    ('mixer_poll', 'inner: XAudio mixer worker route + se64_perf_dispatch64 + mixer poll'),
)

# Range gates between the duties and the switch, in source order. Each entry:
# name, predicate kind, parameters, the action the gate performs, and whether the
# gate's own action can raise/unwind/call guest code (-> needs the EH boundary).
GATES = (
    ('audio', 'bank', ('xaudio27',), 'return child_audio_call(c,target);', True),
    ('dxgi', 'range', (0x7006000000, 0x7006004000), 'return child_dxgi_call(c,target);', True),
    ('input', 'range', (0x7008000000, 0x7008001200), 'return child_input_call(c,target);', True),
    ('uncaught_exception', 'exact', (0x70010014b0,),
     'return child_dispatch_armed?se_eh_uncaught_exception_import64(c):child_uncaught_exception(c);', True),
    ('msvcp', 'msvcp', (0x7001001000, 0x7001001640),
     '{uint64_t route=child_msvcp_route_cold64(c,target);if(route)return (route>>63)?-1-(int)((~(route>>32))&UINT32_MAX):(int)(route>>32);}', True),
    ('d3d11', 'd3d11', (), 'return child_d3d11_call(c,target);', True),
    ('redist', 'redist', (), 'return child_redist_jump(c,target);', True),
    ('perf', 'exact_or', (0x70010003b0, 0x7001000110, 0x7001001540, 0x7001001550),
     'return child_perf(c,target);', True),
    ('istream', 'bank', ('istream',), 'return child_istream_call(c,target);', True),
    ('wic', 'bank', ('wic',), 'return child_wic_call64(c,target);', True),
    ('postswap', 'postswap', (), 'return postswap_status;', True),
)

GATE_ANCHORS = {
    'audio': 'if(se_xaudio27_is_thunk64(target))return child_audio_call(c,target);',
    'dxgi': 'if(target>=UINT64_C(0x7006000000)&&target<UINT64_C(0x7006004000))return child_dxgi_call(c,target);',
    'input': 'if(target>=UINT64_C(0x7008000000)&&target<UINT64_C(0x7008001200))return child_input_call(c,target);',
    'uncaught_exception': 'if(target==UINT64_C(0x70010014b0))return child_dispatch_armed?se_eh_uncaught_exception_import64(c):child_uncaught_exception(c);',
    'msvcp': 'if((target>=UINT64_C(0x7001001000)&&target<UINT64_C(0x7001001640))||(target>=SE_MSVCP64_VTHUNK&&target<SE_MSVCP64_VTHUNK+UINT64_C(0x100000)))',
    'd3d11': 'return child_d3d11_call(c,target);',
    'redist': 'if(child_redist_has_thunk_cold64(target))return child_redist_jump(c,target);',
    'perf': 'if(child_after_strict_prefix&&(target==UINT64_C(0x70010003b0)||target==UINT64_C(0x7001000110)||target==UINT64_C(0x7001001540)||target==UINT64_C(0x7001001550)))return child_perf(c,target);',
    'istream': 'if(se_istream_is_thunk64(target))return child_istream_call(c,target);',
    'wic': 'if(se_wic_is_thunk64(target))return child_wic_call64(c,target);',
    'postswap': 'if(se_postswap_try64(&se_postswap_state64,',
}

CALL_RE = re.compile(r'\b([A-Za-z_][A-Za-z_0-9]*)\s*\(')
KEYWORDS = {'if', 'return', 'switch', 'while', 'for', 'sizeof', 'do'}
# Duties of the shared chain OUTSIDE the inner dispatcher (dispatch() + dispatch_all_inner64
# + dispatch_impl): they run for every dispatched target before the inner duties.
OUTER_DUTIES = ('front_cache', 'fast_thunks', 'quiet_prelude', 'eh_boundary')

# Blocking / turn-releasing / state-mutating callees (beyond RAISING_TOKENS): the import
# may release the guest turn or wait, i.e. its own body owns scheduling (safe to call
# directly only if it cannot also run guest code).
BLOCKING_TOKENS = (
    'wait', 'sleep', 'suspend', 'resume', 'exit_thread', 'thread_exit', 'terminate',
    'cancel', 'join', 'pulse', 'handoff', 'yield',
)
# Clock imports: se_time_query_point64 must run before them (opt-in time-query yield).
CLOCK_FAMILY = 'time-counter'


def strip_comments(text):
    return re.sub(r'/\*.*?\*/', '', text, flags=re.S)


def split_switch(driver):
    """(prelude_text, {addr: body}, default_text) of the one dispatch switch."""
    if driver.count(DISPATCH_HEAD) != 1:
        raise ValueError('child_eh_dispatch_inner64 not unique')
    start = driver.index(DISPATCH_HEAD)
    switch = driver.index(SWITCH, start)
    default = driver.index('default:', switch)
    prelude = driver[start:switch]
    parts = re.split(r'case UINT64_C\((0x[0-9a-f]+)\):', driver[switch:default])
    it = iter(parts[1:])
    bodies = {int(a, 16): b for a, b in zip(it, it)}
    if len(bodies) != len(parts) // 2:
        raise ValueError('duplicate case label in the dispatch switch')
    return prelude, bodies, driver[default:default + 400]


def read_thunks(path):
    out = {}
    for line in Path(path).read_text().splitlines():
        f = line.split()
        if len(f) == 4:
            out[int(f[0], 16)] = {'dll': f[1], 'name': f[2], 'iat': int(f[3], 16)}
    return out


def stop_symbols(driver):
    return {int(a, 16): n for a, n in
            re.findall(r'\{UINT64_C\((0x[0-9a-f]+)\),"([^"]+)"\}', driver)}


def msvcp_export_indices():
    """mp_export case indices of msvcp140_64.h (the gate's own membership test)."""
    text = (HERE / 'msvcp140_64.h').read_text()
    a = text.index('static inline int mp_export(')
    b = text.index('static inline', a + 10)
    return set(int(x, 16) for x in re.findall(r'case (0x[0-9a-fA-F]+):', text[a:b]))


def redist_thunks(driver):
    """{thunk: (image, impl, name)} from the generated child_redist_thunk table."""
    head = 'child_redist_thunk(uint64_t target,unsigned*image,uint64_t*impl){'
    if driver.count(head) != 1:
        raise ValueError('child_redist_thunk table not found')
    i = driver.index(head)
    seg = driver[i:driver.index(' default:', i)]
    rows = re.findall(r'case UINT64_C\((0x[0-9a-f]+)\):\*image=(\d+);\*impl=UINT64_C\((0x[0-9a-f]+)\);return "([^"]*)"', seg)
    out = {int(a, 16): (int(im), int(impl, 16), n) for a, im, impl, n in rows}
    if not out:
        raise ValueError('child_redist_thunk table empty')
    return out


def _define(path, name):
    text = Path(path).read_text()
    m = re.search(r'#define\s+' + name + r'\s+\(?(?:UINT64_C\()?(0x[0-9a-fA-F]+|\d+)', text)
    if not m:
        raise ValueError('missing define ' + name)
    return int(m.group(1), 0)


def bank_ranges():
    """Address ranges of the provider banks a gate can serve (dxgi/input/d3d11/xaudio)."""
    g = HERE / 'd3d11' / 'guest_slots.h'
    d3d = _define(g, 'SE_D3D11_GUEST_THUNKS')
    d3d_bytes = _define(g, 'SE_D3D11_GUEST_THUNK_BANK_BYTES')
    d3dov = _define(g, 'SE_D3D11_GUEST_OVERFLOW_THUNKS')
    d3dov_bytes = ((_define(g, 'SE_D3D11_GUEST_CAPACITY') - _define(g, 'SE_D3D11_GUEST_LEGACY_CAPACITY')) * 4096)
    x = HERE / 'xaudio27_api.h'
    xa = _define(x, 'SE_XAUDIO27_THUNK')
    xv = _define(x, 'SE_XAUDIO27_VOICE_THUNK')
    xn = _define(x, 'SE_XAUDIO27_THUNK_SLOTS')
    return {'d3d11': [(d3d, d3d + d3d_bytes), (d3dov, d3dov + d3dov_bytes)],
            'audio': [(xa, xa + 16 * xn), (xv, xv + 16 * xn)],
            'dxgi': [(0x7006000000, 0x7006004000)],
            'input': [(0x7008000000, 0x7008001200)]}


def gate_for(addr, mp_idx, redist, ranges):
    """Name of the first pre-switch gate that serves addr (None = the switch)."""
    if any(lo <= addr < hi for lo, hi in ranges['audio']):
        return 'audio'
    if any(lo <= addr < hi for lo, hi in ranges['dxgi']):
        return 'dxgi'
    if any(lo <= addr < hi for lo, hi in ranges['input']):
        return 'input'
    if addr == 0x70010014b0:
        return 'uncaught_exception'
    if 0x7001001000 <= addr < 0x7001001640 and ((addr - 0x7001001000) >> 4) in mp_idx:
        return 'msvcp'
    if any(lo <= addr < hi for lo, hi in ranges['d3d11']):
        return 'd3d11'
    if addr in redist:
        return 'redist'
    if addr in (0x70010003b0, 0x7001000110, 0x7001001540, 0x7001001550):
        return 'perf'
    return None


def family_of(name, families):
    for fam, _reason, names in families:
        if name in names:
            return fam
    return None


def classify(body, family, raising, name):
    """(class, needs_eh_boundary, blocking, clock, direct_eligible)."""
    text = strip_comments(body).lower()
    raising_hit = [t for t in raising if t in text]
    if 'se_target' in text and 'return' in text and not raising_hit and family is None:
        # unarmed/always stop (e.g. alertable waits, unprofiled APIs)
        stop_only = re.fullmatch(r'\s*(?:if\([^)]*\))?\s*\(?(?:c->rip=target,)?c->error=SE_TARGET\)?;?\s*'
                                 r'(?:return c->error;)?\s*', text) is not None
    else:
        stop_only = False
    clock = family == CLOCK_FAMILY
    blocking = any(t in text for t in BLOCKING_TOKENS)
    eh = bool(raising_hit) or family is None and not stop_only
    if stop_only and not raising_hit:
        cls = 'stop'
    elif raising_hit:
        cls = 'eh-callback'
    elif family in ('file-metadata',):
        cls = 'file-io'
    elif blocking:
        cls = 'blocking'
    elif family in ('heap', 'kernel-object-state', 'critical-section', 'dynamic-tls',
                    'registry-read'):
        cls = 'stateful'
    elif family in ('thread-identity', 'memory-block', 'math-leaf', 'string-conversion'):
        cls = 'pure'
    elif family == CLOCK_FAMILY:
        cls = 'clock'
    else:
        cls = 'stateful' if text else 'pure'
    # Direct NT call (skip the whole dispatch chain) is allowed exactly when the import
    # provably cannot raise/unwind/call back (eh_boundary families) and needs no
    # per-import time-query point: the turn, if it must move, moves INSIDE the import.
    # v1 additionally keeps file I/O on the chain (host reads while holding the turn are
    # unchanged, but the read paths are not needed on the NT hot path and stay audited).
    direct = ((not raising_hit) and family is not None and family != CLOCK_FAMILY
              and family != 'file-metadata' and not stop_only)
    return cls, eh, blocking, clock, direct


def statements(body):
    return max(1, strip_comments(body).count(';'))


def forward_only(body):
    """The body is exactly one 'return f(...);' (pure forward to a provider/helper)."""
    return re.fullmatch(r'\s*return [A-Za-z_][A-Za-z_0-9]*\([^;]*\);\s*', strip_comments(body)) is not None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--driver', required=True)
    ap.add_argument('--thunks', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--guest-bodies', action='store_true', help='also emit the guest-body case rows')
    a = ap.parse_args(argv)

    from eh_boundary_set64 import FAMILIES, RAISING_TOKENS
    driver = Path(a.driver).read_text()
    prelude, bodies, default = split_switch(driver)
    for name, anchor in GATE_ANCHORS.items():
        if anchor not in prelude:
            raise ValueError('gate anchor missing from the inner dispatch prelude: ' + name)
    thunks = read_thunks(a.thunks)
    symbols = stop_symbols(driver)
    mp_idx = msvcp_export_indices()
    redist = redist_thunks(driver)
    ranges = bank_ranges()

    all_addrs = sorted(set(thunks) | {x for x in bodies if 0x7000000000 <= x < 0x700b000000})
    rows = []
    per_class = Counter()
    for addr in all_addrs:
        info = thunks.get(addr, {'dll': '-', 'name': symbols.get(addr, '?'), 'iat': 0})
        name = info['name']
        gate = gate_for(addr, mp_idx, redist, ranges)
        if gate is not None:
            route = 'gate:' + gate
            body = ''
            duties = list(OUTER_DUTIES) + ['exit_check', 'tail_loop', 'time_query',
                                           'script_observe', 'mixer_poll']
            fam = family_of(name, FAMILIES) if addr in thunks else None
            cls, eh, blocking, clock, direct = classify('return 0;', fam, RAISING_TOKENS, name)
            direct = False  # bank/gate routes keep the chain in v1 (providers own guest state)
            if gate not in ('msvcp', 'redist', 'perf'):
                cls = 'provider-call'
        else:
            route = 'switch'
            body = bodies.get(addr)
            if body is None:
                route, cls, eh, blocking, clock, direct = 'unrouted', 'unrouted', True, False, False, False
                body = ''
                duties = []
            else:
                duties = list(OUTER_DUTIES) + ['exit_check', 'tail_loop', 'time_query',
                                               'script_observe', 'mixer_poll', 'gates(all 11)']
                fam = family_of(name, FAMILIES) if addr in thunks else None
                cls, eh, blocking, clock, direct = classify(body, fam, RAISING_TOKENS, name)
        rows.append({
            'thunk': '0x%x' % addr, 'name': name, 'dll': info['dll'],
            'iat': ('0x%x' % info['iat']) if info['iat'] else '-',
            'route': route, 'duties': ';'.join(duties),
            'body_bytes': len(body.strip()), 'stmts': statements(body) if body else 0,
            'forward_only': int(bool(body) and forward_only(body)),
            'callees': ','.join(sorted({x for x in CALL_RE.findall(body) if x not in KEYWORDS})),
            'class': cls, 'family': fam if fam else '-', 'eh_boundary': int(eh),
            'blocking': int(blocking), 'clock': int(clock), 'nt_direct': int(direct),
        })
        per_class[cls] += 1

    guest = [(addr, b) for addr, b in bodies.items() if not (0x7000000000 <= addr < 0x700b000000)]
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    cols = ['thunk', 'name', 'dll', 'iat', 'route', 'duties', 'body_bytes', 'stmts',
            'forward_only', 'callees', 'class', 'family', 'eh_boundary', 'blocking',
            'clock', 'nt_direct']
    with (out / 'imports.tsv').open('w') as f:
        f.write('\t'.join(cols) + '\n')
        for r in rows:
            f.write('\t'.join(str(r[c]) for c in cols) + '\n')
    if a.guest_bodies:
        with (out / 'guest_bodies.tsv').open('w') as f:
            f.write('thunk\tbody_bytes\tstmts\tforward_only\n')
            for addr, b in guest:
                f.write('0x%x\t%d\t%d\t%d\n' % (addr, len(b.strip()), statements(b),
                                                int(forward_only(b))))
    summary = {
        'driver': os.path.basename(a.driver),
        'iat_imports': len(thunks),
        'switch_cases_total': len(bodies),
        'switch_import_cases': sum(1 for x in bodies if 0x7000000000 <= x < 0x700b000000),
        'switch_guest_body_cases': len(guest),
        'gate_routed_iat_imports': sum(1 for r in rows if r['iat'] != '-' and r['route'].startswith('gate:')),
        'switch_routed_iat_imports': sum(1 for r in rows if r['iat'] != '-' and r['route'] == 'switch'),
        'unrouted_iat_imports': [r['thunk'] + ' ' + r['name'] for r in rows if r['route'] == 'unrouted'],
        'extra_switch_thunks_not_in_iat': [r['thunk'] + ' ' + r['name'] for r in rows
                                           if r['route'] == 'switch' and r['iat'] == '-'],
        'by_class': dict(per_class),
        'nt_direct': sum(1 for r in rows if r['nt_direct']),
        'nt_direct_by_class': dict(Counter(r['class'] for r in rows if r['nt_direct'])),
        'duties_per_dispatch': [d[0] for d in DUTIES],
        'gates_in_order': [g[0] for g in GATES],
        'forward_only_switch_imports': sum(1 for r in rows if r['route'] == 'switch' and r['forward_only']),
    }
    (out / 'summary.json').write_text(json.dumps(summary, indent=1) + '\n')
    print(json.dumps(summary, indent=1))
    return 0


if __name__ == '__main__':
    sys.exit(main())
