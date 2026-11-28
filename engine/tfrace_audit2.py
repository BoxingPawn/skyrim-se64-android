#!/usr/bin/env python3
"""R21 se64-glm-tfaudit1 step 4: DRIVER-level tfrace law (beyond import rows).

tfrace2 (+ step-2 H1) proves at nt_import_fns64 build time that no TURNFREE import row
reaches a region-registry write.  The O5c device evidence (ROOT NOTE 2026-11-16 11:30)
asks the same question for EVERY other turn-free context of the derived driver: the
d3dtf 'b' route (se64_bridge_tf_route64, served under bridge_lock with the turn dropped),
the turn-free import wrapper bodies (se64_tf_*), and any burst context.  This script
re-derives that proof TEXTUALLY on the FINAL driver text (post d3dtf patch), so a future
graduation that publishes cannot pass silently - the import-side net's fail-closed
shape, extended to the whole translation unit.  It also pins the READER side of the same
invariant (the tfrace1 view law): a CPU that re-takes the turn must refresh before its
next guest access, and a raw leave may only be followed by wait/native-only work.

Laws (rc!=0 on any violation; every excuse is an exact anchored text shape):
  W1  turn-free reachability: from the turn-free ENTRY set (the 'b' route + every se64_tf_
      wrapper body + the bridge gate), following direct calls and the known function-
      pointer bindings, cutting every edge at a TURN-TAKING call, no REGISTRY-WRITE ROOT
      may be reached unless an anchored held-turn guard precedes the write in that
      function (the tfrace2 lazy-map excuse shape: a turn-free caller STOPS first).
  V1  view law, leaves: every raw se_execution_leave( site must sit in a function that
      either (a) is a turn impl (view_shared precedes), (b) re-enters + refreshes in the
      same function (the wait/native-only shape: no guest memory between), or (c) is one
      of the anchored cross-function pairs (body release->reacquire, the audio worker/
      suspend passes, the Present pacer hooks whose CALLER refreshes on return).
  V2  view law, enters: every raw se_execution_enter( outside the impls must be followed
      in the same function by se_execution_refresh( - except the anchored body-resolution
      shape (the resolution's own se_heap_map sets c->region_count, the publish IS the
      refresh) and the pacer enter hook (the caller refreshes).
  P1  publish hook guard parity: child_d3d11_map_publish must carry the same held-turn
      guard child_d3d11_map_revoke has, BEFORE its se_heap_map call (the asymmetry is
      exactly what a future turn-free publisher needs; revoke has had it since tfrace2).
  G1  REGISTRY GATE LAW (R21 se64-glm-viewlaw1, Odin O6..O9 / nt/v1 9b1d763c): every mutation of
      the SHARED region registry - X->count, X->regions[..] (whole descriptor OR a field through
      the index), X->owned[..], or a field store through a SeRegion* alias of X->regions[..] -
      must sit inside a regions_gate wrlock section of the SAME registry object, opened by
      pthread_rwlock_wrlock(&X->regions_gate) and closed by se_regions_unlock*(&X->regions_gate).
      The process turn does NOT exclude turn-free readers: a parallel-NT CPU with the LIVE shared
      view (region_gate + region_count_shared, the tfrace1 law) scans under the RDLOCK and reads
      the live count, so an unlocked swap-remove hides the span moved from the end of the table
      for the whole [count store .. descriptor copy] window => SE_MEMORY for a valid address
      (c15: the miss was transient), and a half-copied descriptor hands out a wrong host pointer.
      Fail closed: only the anchored excuses below are accepted, each limited to its mutation
      classes; a drifting excuse anchor is itself a violation. Registry objects are discovered
      per file (&X->regions_gate / &X.regions_gate), so private region arrays without a gate
      (harness fixtures, stack_profile64.h's owner-phase table) are out of scope by construction.

  G2  PER-CPU READER GATE LAW (R21 se64-opus-gatebr1, se64.gatebr): with region_gates64.h a turn-free CPU
      may read under its OWN registered gate, so a registry writer is only exclusive if it takes the
      redirected pthread_rwlock_wrlock (shared gate + every registered per-CPU gate). Required when the
      text includes region_gates64.h (or --gatebr is given): the include is the FIRST directive of the
      text (before any other #include/#define), and no macro-bypassing form of the writer calls on a
      regions_gate exists: (pthread_rwlock_wrlock)( / (pthread_rwlock_trywrlock)( / (pthread_rwlock_unlock)(
      on &X->regions_gate, nor #undef of the three redirect macros. G1's openers stay the textual
      pthread_rwlock_wrlock(&X->regions_gate) - under the redirect that IS the full writer helper.

Usage: tfrace_audit2.py DRIVER.c [--summary] [--bridge HPP] [--gates FILE ...]
       --gatebr forces the G2 law (auto when the text includes region_gates64.h).
       gatecheap1 (se64.gatecheap): G2 also forbids a macro-bypassing (pthread_rwlock_rdlock/unlock)(..region_gate),
       a tryrdlock of a reader gate and #undef pthread_rwlock_rdlock (cheap owner sections need LIFO redirected pairs).
       --gates runs ONLY the G1 law over the given headers/fixture texts (the driver text is
       always audited for all laws, G1 included).
"""
import re, sys, json, collections

REGISTRY_WRITE_ROOTS = ['se_heap_map', 'se_heap_attach', 'se64_nt_supersede64', 'se_heap_remove64']
RAW_WRITE_PATTERNS = [re.compile(r'--\w+->count;\w+->regions\['), re.compile(r'\w+->regions\[\w+->count\+\+\]=')]
GUARD = re.compile(r'if\(\s*[^;]{0,200}->held[^;]{0,200}\)\s*(?:return|goto|\{|_exit|c->error)')
NEGATED_GUARD = re.compile(r'if\(\s*[^;]{0,200}![\w\-]+->held[^;]{0,200}\)\s*(?:return|goto|\{|_exit|c->error)')
# the W1 excuse list: functions whose ONLY registry writes sit behind an anchored,
# hand-verified "!...->held -> stop" head guard (the tfrace2 TF_LAZY_MAP_EXCUSES shape).
# BOTH the name and the negated guard before the first write are required - a publish
# anywhere else in a turn-free-reachable function refuses the build (fail closed).
W1_EXCUSED_FNS = {'child_kernel_misc_setup', 'child_crt_time_state', 'child_ws2_state', 'se64_import_errno_arm64'}

TF_ENTRIES = ['se64_bridge_tf_route64', 'se64_bridge_tf_gate64']
TURN_CUTTERS = {'se64_nt_turn_acquire_fn64', 'se64_nt_turn_enter_impl64', 'se64_bridge_burst_fix64',
                'se64_bridge_tf_burst_retake64', 'se64_nt_callout_enter64', 'nt_turn_in64',
                'se64_nt_tf_unblock64', 'se_xaudio_worker_enter64', 'seam_turn_in64',
                'se_execution_enter', 'se64_nt_turn_try64', 'child_body_reacquire64'}
FP_EDGES = {
    'mapping.publish': 'child_d3d11_map_publish', 'mapping.revoke': 'child_d3d11_map_revoke',
    'mapping.check': 'child_d3d11_map_check', 'mapping.view': 'child_d3d11_view_live64',
}
# V1/V2 anchored excuses: fn -> why the shape is safe (verified by hand on the merged text)
V1_EXCUSED = {  # leaves without an in-function enter+refresh
    'se64_nt_turn_leave_impl64': 'turn impl: view_shared precedes the release',
    'se64_nt_turn_quantum_impl64': 'turn impl: view_shared precedes the release',
    'child_body_release64': 'cross-function pair: the loader waits, child_body_reacquire64 enters+refreshes',
    'se_xaudio_worker_leave64': "the 'a' pass between leave and enter mixes native snapshots only (audiotf1/2 P0-P3)",
    'se_xaudio_native_suspend64': 'the CPU waits for audio_lock; resume enters + refreshes',
    'se_pacing_turn_leave64': 'pacer wait hook sleeps; the caller refreshes after the pacer returns',
    'se64_nt_defer_leave_impl64': 'R21 jobloop1 cross-function pair: se64_nt_defer64 only sleeps on the arm flag (no guest memory), se64_nt_defer_enter_impl64 enters+refreshes',
}
V2_EXCUSED = {  # enters not followed by an in-function refresh
    'se_pacing_turn_enter64': 'the caller (child_d3d11_call vsync profile) refreshes right after the pacer returns',
    'child_try_original_body64': 'body resolution: its own se_heap_map publish sets c->region_count (the publish IS the refresh); no guest access between enter and publish',
    'initialize': 'single-threaded boot: the enter precedes guest-thread setup whose se_heap_map/se_heap_attach publishes set c->region_count; no other CPU exists before parallel arming',
}
V1_EXCUSED['child_try_original_body64']='body resolution leave: the resolution published under the enter (publish sets c->region_count); nothing guest runs between the leave and the next dispatcher enter+refresh'

# ---- G1: the registry gate law (see the docstring). Anchored excuses ONLY; each names the
# mutation classes it may cover. The anchor text must still be present (fail closed on drift).
G1_EXCUSED = {
    'se_heap_keep_retire64': ('Caller holds <gate> and <regions_gate> for writing', ('count', 'desc'),
                              'the caller (se_heap_keep_drain64 / se_heap_free_unlocked) holds the wrlock'),
    'se_heap_attach': ('Owner must destroy allocations before attaching this heap again', ('count', 'desc'),
                       'owner-phase init of a FRESH heap: no other CPU can see it yet'),
    'se64_nt_arm64': ('Called once after the strict prefix', ('field',),
                      'pre-parallel-arming retro-alias under h->gate: lanes are parked (the turn holder takes '
                      'the epoch-exclusive role), Tier-0 CPUs block on the turn, turn-free imports do not exist yet'),
    'se64_nt_arm_body64': ('Retro-alias every band published before this point', ('field',),
                           'the body of se64_nt_arm64 split out by R21 jobloop1 (se64_nt_arm64 = front-decline env read + '
                           'this body + the deferral finish); same single pre-parallel-arming call under h->gate as above'),
    'se_d3d11_pw_publish64': ('SE_EPOCH_CAUSE_LANE', ('field',),
                              'the LANE branch only: atomic field stores, the entry is never removed, count and '
                              'order unchanged (the documented honest-limit race); the exclusive branch takes the wrlock'),
    'se_d3d11_pw_revoke64': ('SE_EPOCH_CAUSE_LANE', ('field',),
                             'same lane contract: size=0 keeps the entry in the table, data is never cleared'),
}
G1_GATE_OPEN = re.compile(r'pthread_rwlock_wrlock\(&([\w\->]+)->regions_gate\)|pthread_rwlock_wrlock\(&([\w\->]+)\.regions_gate\)')
G1_GATE_CLOSE = re.compile(r'(?:se_regions_unlock_cause64|se_regions_unlock_append64|se_regions_unlock64|pthread_rwlock_unlock)\(&([\w\->]+)->regions_gate\)|(?:se_regions_unlock_cause64|se_regions_unlock_append64|se_regions_unlock64|pthread_rwlock_unlock)\(&([\w\->]+)\.regions_gate\)')
G1_FIELD = r'(?:base|size|data|writable)'

def functions(text):
    lines = text.split('\n')
    starts = []
    ctrl = re.compile(r'(if|for|while|switch|return|else|do|sizeof)\s*\(')
    for i, l in enumerate(lines):
        if ctrl.match(l):
            continue
        m = re.match(r'(?:static\s+)?(?:inline\s+)?[A-Za-z_][\w\s\*]*?\**([A-Za-z_]\w*)\s*\(', l)
        if m and l[0] not in ' \t#}' :
            if '{' in l or (i + 1 < len(lines) and lines[i + 1].lstrip().startswith('{')):
                starts.append((i, m.group(1)))
    out = {}
    for k, (i, n) in enumerate(starts):
        end = starts[k + 1][0] if k + 1 < len(starts) else len(lines)
        out.setdefault(n, []).append((i, end))
    return out, lines

def call_edges(body):
    edges = set()
    for m in re.finditer(r'([A-Za-z_]\w*)\s*\(', body):
        edges.add(m.group(1))
    for fp, tgt in FP_EDGES.items():
        if re.search(re.escape(fp) + r'\s*\(', body):
            edges.add(tgt)
    return edges

def g1_registry_objects(text):
    """Base expressions E of the shared registry in this text: either the gate is taken on them
    (&E->regions_gate / &E.regions_gate), or they are SeHeap-typed (a file that mutates the
    registry while never mentioning the gate at all - exactly the O6..O9 shape - must still be
    audited). Returns {(expr, separator)}."""
    out = set()
    for m in re.finditer(r'&([\w\->]+)->regions_gate', text):
        out.add((m.group(1), '->'))
    for m in re.finditer(r'&([\w\->]+)\.regions_gate', text):
        out.add((m.group(1), '.'))
    for m in re.finditer(r'\bSeHeap\s*\*\s*(\w+)', text):
        out.add((m.group(1), '->'))
    for m in re.finditer(r'\bSeHeap\s+(\w+)\s*[;,)]', text):
        out.add((m.group(1), '.'))
    return out

G1_EXIT_TAIL = re.compile(r'\b(return|abort|_exit|exit|goto)\b')

def audit_gates(text, name):
    """G1 over one C text (driver or header). Returns (problems, meta).

    Protection model: a wrlock section OPENED at brace depth d protects mutations at depth >= d
    until a CLOSE of the same registry object at depth <= d. An error-path unlock (heap64.h /
    vm64.h unlock inside `if(...){ ... return; }`) sits at a DEEPER depth than the open, so the
    fall-through path correctly stays protected; the final unlock at the open's own depth ends
    the section. A compound literal's braces are balanced within a statement, so they do not
    shift any event's relative depth."""
    problems, meta = [], collections.Counter()
    fns, lines = functions(text)
    objs = g1_registry_objects(text)
    meta['g1_registry_objects'] = sorted(set(e for e, _ in objs))
    if not objs:
        return problems, meta   # no shared-registry object in this text: nothing to check
    pats = []
    for e, sep in objs:
        E = re.escape(e + sep)
        pats.append(('count', re.compile(r'--' + E + r'count\b|\+\+' + E + r'count\b|' + E + r'count\s*(?:\+\+|--|=[^=]|\+=|-=)')))
        pats.append(('desc', re.compile(E + r'regions\[[^\]]*\]\s*=[^=]')))
        pats.append(('desc', re.compile(r'mem(?:set|cpy)\(\s*' + E + r'regions\b')))
        pats.append(('desc', re.compile(E + r'owned\[[^\]]*\]\s*=[^=]')))
        pats.append(('field', re.compile(E + r'regions\[[^\]]*\]\.' + G1_FIELD + r'\s*=[^=]')))
    alias_bind = re.compile(r'SeRegion\s*\*\s*(\w+)\s*=\s*&\s*([\w\->]+)(?:->|\.)regions\[')
    for fname, spans in fns.items():
        for a, b in spans:
            body_lines = lines[a:b]
            opens = []         # [(expr, sep, depth)] open wrlock sections
            aliases = {}       # local SeRegion* alias -> (expr, sep) it indexes
            head = '\n'.join(lines[max(0, a - 6):b])
            exc = G1_EXCUSED.get(fname)
            if exc and exc[0] not in head:
                problems.append('G1: excuse anchor drifted in %s (%r no longer present)' % (fname, exc[0]))
            depth = 0
            for ln in body_lines:
                marks = []     # (pos, kind, payload)
                # bindings first: a write through an alias bound on the SAME line must already count
                for m in alias_bind.finditer(ln):
                    aliases[m.group(1)] = None
                    for e, sep in objs:
                        if m.group(2) == e:
                            aliases[m.group(1)] = (e, sep)
                for m in G1_GATE_OPEN.finditer(ln):
                    marks.append((m.start(), 'open', (m.group(1) or m.group(2), '->' if m.group(1) else '.')))
                for m in G1_GATE_CLOSE.finditer(ln):
                    marks.append((m.start(), 'close', (m.group(1) or m.group(2), '->' if m.group(1) else '.')))
                for cls, rx in pats:
                    for m in rx.finditer(ln):
                        marks.append((m.start(), 'mut', cls))
                for alias, obj in list(aliases.items()):
                    if obj is None:
                        continue
                    for rx in (re.compile(r'(?<![\w>])' + re.escape(alias) + r'->' + G1_FIELD + r'\s*=[^=]'),
                               re.compile(r'__atomic_store_n\(&' + re.escape(alias) + r'->' + G1_FIELD)):
                        for m in rx.finditer(ln):
                            marks.append((m.start(), 'mut', 'field'))
                marks.sort(key=lambda x: x[0])
                mi = 0
                for pos, ch in enumerate(ln):
                    while mi < len(marks) and marks[mi][0] == pos:
                        _, kind, payload = marks[mi]
                        if kind == 'open':
                            opens.append((payload[0], payload[1], depth))
                        elif kind == 'close':
                            opens = [o for o in opens if not (o[0] == payload[0] and o[1] == payload[1] and o[2] >= depth)]
                        else:
                            if not any(o[2] <= depth for o in opens):
                                if not (exc and payload in exc[1]):
                                    problems.append('G1: %s mutates the shared region registry (%s) outside a '
                                                    'regions_gate wrlock section in %s' % (name, payload, fname))
                                    meta['g1_violations'] += 1
                        mi += 1
                    if ch == '{':
                        depth += 1
                    elif ch == '}':
                        depth -= 1
                while mi < len(marks):   # events at the line end
                    _, kind, payload = marks[mi]
                    if kind == 'mut' and not any(o[2] <= depth for o in opens):
                        if not (exc and payload in exc[1]):
                            problems.append('G1: %s mutates the shared region registry (%s) outside a '
                                            'regions_gate wrlock section in %s' % (name, payload, fname))
                            meta['g1_violations'] += 1
                    elif kind == 'open':
                        opens.append((payload[0], payload[1], depth))
                    elif kind == 'close':
                        opens = [o for o in opens if not (o[0] == payload[0] and o[1] == payload[1] and o[2] >= depth)]
                    mi += 1
    return problems, meta

G2_INCLUDE = re.compile(r'^\s*#\s*include\s+"region_gates64\.h"')
G2_BYPASS = re.compile(r'\(\s*pthread_rwlock_(?:wrlock|trywrlock|unlock)\s*\)\s*\(\s*&[\w\->.]+regions_gate\s*\)|#\s*undef\s+pthread_rwlock_(?:wrlock|trywrlock|unlock|rdlock)\b'
                       # gatecheap1: a reader gate rdlock/unlock must stay redirected (cheap sections are released
                       # only by the redirected unlock, LIFO in the same TU)
                       r'|\(\s*pthread_rwlock_(?:rdlock|tryrdlock|unlock)\s*\)\s*\(\s*[\w\->.]*region_gate\s*\)|pthread_rwlock_tryrdlock\s*\(\s*[\w\->.]*region_gate\s*\)')
def audit_gatebr(text, force=False):
    """G2: per-CPU reader gate law (see the module doc)."""
    problems = []
    lines = text.split('\n')
    has = any(G2_INCLUDE.match(l) for l in lines)
    if not has and not force:
        return problems, 0
    # R21 ptrfast2: NO exemption any more. managed_identity64.h pulls runtime.h, whose se_ptr is the READER of
    # every se_load/se_store; in front of the gate header it keeps the real bionic rdlock/unlock (gatecheap
    # dead for driver se_ptr, nt84..nt88). managed_identity_recipe64 now inserts it after the gate header.
    first = next((i for i, l in enumerate(lines) if re.match(r'\s*#\s*(?:include|define)\b', l)), None)
    if first is None or not G2_INCLUDE.match(lines[first]):
        problems.append('G2: region_gates64.h is not the first directive of the text (line %s: %r) - writers before it '
                        'would take only the shared gate' % (None if first is None else first + 1, None if first is None else lines[first][:80]))
    for i, l in enumerate(lines):
        if G2_BYPASS.search(l):
            problems.append('G2: macro-bypassing registry writer call at line %d: %s' % (i + 1, l.strip()[:160]))
    return problems, 1

def audit(text):
    problems = []
    meta = collections.Counter()
    fns, lines = functions(text)
    spans = {n: sp for n, sp in fns.items()}
    text_by_fn = {}
    for n, sp in fns.items():
        for a, b in sp:
            text_by_fn.setdefault(n, []).append('\n'.join(lines[a:b]))
    def fn_name_at(lineno):
        for n, sp in spans.items():
            for a, b in sp:
                if a <= lineno < b:
                    return n
        return None
    # ---- W1: turn-free reachability of registry write roots
    entries = set(TF_ENTRIES) | {n for n in fns if re.match(r'se64_tf_\w+64$', n)}
    meta['tf_entries'] = len(entries)
    reach, frontier = set(), list(entries)
    while frontier:
        cur = frontier.pop()
        if cur in reach:
            continue
        reach.add(cur)
        for body in text_by_fn.get(cur, []):
            for e in call_edges(body):
                if e in TURN_CUTTERS:
                    continue
                if e in spans or e in FP_EDGES.values():
                    frontier.append(e)
    meta['tf_reach'] = len(reach)
    excused = {}
    for root in REGISTRY_WRITE_ROOTS:
        rx = re.compile(r'\b' + root + r'\s*\(')
        for i, l in enumerate(lines):
            if not rx.search(l):
                continue
            f = fn_name_at(i)
            if f is None or f not in reach:
                continue
            head = '\n'.join(lines[spans[f][0][0]:i])
            if f in W1_EXCUSED_FNS and NEGATED_GUARD.search(head):
                excused.setdefault(f, root)
                continue
            problems.append(f'W1: turn-free reachable {f} calls registry write root {root} with no held-turn guard before it')
    for n in reach:
        for body in text_by_fn.get(n, []):
            for pat in RAW_WRITE_PATTERNS:
                if pat.search(body):
                    problems.append(f'W1: turn-free reachable {n} contains a raw registry write')
    meta['w1_excused'] = sorted(excused)
    # ---- V1/V2
    for i, l in enumerate(lines):
        f = fn_name_at(i)
        if f is None:
            continue
        if re.search(r'\bse_execution_leave\s*\(', l) and f not in V1_EXCUSED:
            body = text_by_fn[f][0]
            if 'se_execution_enter' in body and 'se_execution_refresh' in body:
                continue
            problems.append(f'V1: raw se_execution_leave in {f} without the enter+refresh shape')
        if re.search(r'\bse_execution_enter\s*\(', l) and f not in V2_EXCUSED and not f.startswith('se64_nt_turn_'):
            after = None
            for a, b in spans[f]:
                seg = '\n'.join(lines[a:b])
                if 'se_execution_enter' in seg:
                    after = seg.split('se_execution_enter', 1)[-1]
                    break
            if after is None or 'se_execution_refresh' not in after:
                problems.append(f'V2: se_execution_enter in {f} not followed by a refresh')
    # ---- P1: publish guard parity (the guard must precede the se_heap_map call)
    m = re.search(r'static int child_d3d11_map_publish\(SeCpu\*c,void\*context,uint64_t guest,uint8_t\*native,uint64_t bytes\)\{', text)
    if not m:
        problems.append('P1: child_d3d11_map_publish head anchor not found')
    else:
        seg = text[m.end():m.end() + 4000]
        k = seg.find('se_heap_map(')
        head = seg[:k if k >= 0 else len(seg)]
        if not NEGATED_GUARD.search(head):
            problems.append('P1: child_d3d11_map_publish has no held-turn guard before its se_heap_map call (revoke has one)')
        else:
            meta['publish_guard'] = 1
    # ---- G1: the registry gate law over this same text
    g1, g1meta = audit_gates(text, 'driver')
    problems += g1
    for k, v in g1meta.items():
        meta['g1_' + k] = v
    return problems, meta

# ---- B1: the BRIDGE TU law (d3d11/guest_bridge.hpp is a separate TU the driver-text scan
# cannot see; the 'b' route serves it turn-free).  The turn-free serve functions must stay
# registry-clean; the only turn-free-context publish allowed is tf_map_complete, whose driver
# caller must have re-taken the turn first (law P2 below pins that side).
TF_SERVE_FNS = ['int tf_probe(', 'int tf_admit(', 'int tf_unmap(', 'int tf_map(', 'int tf_lean(', 'int tf_admit_fused(', 'int tf_map_lean(', 'int tf_admit_fused2(', 'int tf_map_lean2(']

def audit_bridge(text):
    problems = []
    m = re.search(r'/\*__D3DTF2_BRIDGE_BEGIN__\*/(.*)/\*__D3DTF2_BRIDGE_END__\*/', text, re.S)
    if not m:
        return ['B1: the d3dtf2 bridge block markers not found in guest_bridge.hpp']
    block = m.group(1)
    # function-body extraction inside the C++ block: ' <ret> name(' at 1-space indent
    bodies = {}
    for fm in re.finditer(r'\n (?:[\w:\*]+\s+)+(tf_\w+|dispatch|reclaim_window|release_mapping_refs)\s*\(', block):
        name = fm.group(1)
        start = block.find('{', fm.end())
        depth, i = 0, start
        while i < len(block):
            if block[i] == '{': depth += 1
            elif block[i] == '}':
                depth -= 1
                if depth == 0: break
            i += 1
        bodies.setdefault(name, []).append(block[start:i])
    for name in ('tf_probe', 'tf_admit', 'tf_unmap', 'tf_map', 'tf_lean', 'tf_admit_fused', 'tf_map_lean', 'tf_admit_fused2', 'tf_map_lean2'):
        for body in bodies.get(name, []):
            if re.search(r'mapping\.(publish|revoke)\s*\(|se_gate_yield64\(\s*mapping\.(publish|revoke)\s*,', body):
                problems.append(f'B1: turn-free serve fn {name} calls mapping.publish/revoke')
        if name not in bodies:
            problems.append(f'B1: serve fn {name} not found in the bridge block')
    comp = bodies.get('tf_map_complete', [''])[0]
    # R21 d3map1: the completion may publish through the bridge's publish_for wrapper (the
    # chunk-first publish/revoke pair whose OFF arm is the direct mapping.publish call); the law
    # still requires the completion to PUBLISH something - a dropped call fails closed.
    if 'mapping.publish' not in comp and 'publish_for' not in comp:
        problems.append('B1: tf_map_complete lost its (turn-held-caller) publish')
    # outside the tf block: publish/revoke only in the turn-bound dispatch bodies and teardown
    outside = text.replace(block, '')
    # libcdiet gate scope: publishes/revokes may go through se_gate_yield64(mapping.publish|revoke, ...)
    n_pub = len(re.findall(r'mapping\.publish\s*\(|se_gate_yield64\(\s*mapping\.publish\s*,', outside))
    n_rev = len(re.findall(r'mapping\.revoke\s*\(|se_gate_yield64\(\s*mapping\.revoke\s*,', outside))
    if not (1 <= n_pub <= 12) or not (1 <= n_rev <= 12):
        problems.append(f'B1: unexpected mapping.publish/revoke census outside the tf block (pub={n_pub} rev={n_rev})')
    return problems

def main():
    if '--gates' in sys.argv:
        i = sys.argv.index('--gates')
        files = sys.argv[i + 1:]
        if not files:
            print('tfrace_audit2 --gates: no files'); sys.exit(2)
        problems, meta = [], collections.Counter()
        for f in files:
            p, m = audit_gates(open(f).read(), f)
            problems += p
            meta.update(m)
        for p in problems:
            print(p)
        print('tfrace_audit2 --gates: %d problems (objects=%s)' % (len(problems), meta.get('g1_registry_objects')))
        sys.exit(1 if problems else 0)
    path = sys.argv[1]
    text = open(path).read()
    problems, meta = audit(text)
    g2, g2on = audit_gatebr(text, '--gatebr' in sys.argv)
    problems += g2
    meta['g2_gatebr'] = g2on
    # P2: the parked-Map completion runs only after its caller re-took the turn
    mm = re.search(r'se64_bridge_tf_burst_retake64\(c\)[^;]*;[\s\S]{0,400}?se_d3d11_tf_map_complete64\s*\(', text)
    if not mm:
        problems.append('P2: no burst-retake before the se_d3d11_tf_map_complete64 call in the route')
    else:
        meta['p2_retake'] = 1
    bridge = None
    for i, a in enumerate(sys.argv):
        if a == '--bridge':
            bridge = open(sys.argv[i + 1]).read()
    if bridge is not None:
        problems += audit_bridge(bridge)
    if '--summary' in sys.argv:
        print(json.dumps({'meta': dict(meta), 'problems': problems}, indent=1))
    else:
        for p in problems:
            print(p)
        print('tfrace_audit2: %d problems (entries=%d reach=%d)' % (len(problems), meta['tf_entries'], meta['tf_reach']))
    sys.exit(1 if problems else 0)

if __name__ == '__main__':
    main()
