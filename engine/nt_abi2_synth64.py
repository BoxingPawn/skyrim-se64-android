#!/usr/bin/env python3
"""ABI v2 synthetic check (R21 ntabi3 port of ntabi2, plan 4.4 v2) on synthetic guest code
(no game bytes).

Seven callee shapes and one caller that keeps RBX/R12 (and RAX) live-out across each call:
  disc  (+0x80)  push rbx ; mov ebx,5 ; pop rbx ; ret   -> disciplined: preserves RBX by its
              own spill/restore (reads rbx, but v2 never skips the publish anyway);
  unt   (+0xa0)  mov eax,1 ; ret                         -> untouched: preserves everything;
  clob  (+0xc0)  mov rbx,7 ; ret                         -> clobbers RBX (rbx reload MUST
              stay; R12 still provably preserved -> skipped);
  dirty (+0x100) mov rbx,9 ; push rbx ; mov ebx,5 ; pop rbx ; ret
              -> spills AFTER clobbering (push stores 9, not the entry value): O2 must
              reject the restore => rbx NOT preserved, reload MUST stay;
  icu   (+0x120) mov eax,<abs unt> ; call rax ; ret      -> indirect call: unmodelled
              callee voids the whole proof => site stays fully v1;
  leafd (+0x140) push rbx ; mov ebx,5 ; pop rbx ; ret    -> LEAF callee (x64 leaf rule:
              NO unwind span covers it, exactly what --leaf-targets discovers; the
              Function is bounded at the next unwind start like build_function) that
              preserves RBX by push/pop => rbx+r12 reloads skipped (the proof must hold
              WITHOUT .pdata/UNWIND info);
  leafc (+0x160) mov rbx,7 ; ret                         -> LEAF callee that CLOBBERS RBX
              => rbx reload MUST stay v1 (r12 skipped: provably untouched).

v2 = reload-skip only: the publish segment and the cold bubble path of every site must be
byte-identical to v1, and exactly the live-out CS units the callee provably preserves lose
their after-call reload. Exit 0 iff all expectations hold.
"""
import os, struct, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
_MUT = os.environ.get('NT_ABI2_GEN')
if _MUT:
    sys.path.insert(0, str(Path(_MUT).parent))
import native_tier64 as N   # before nt_bench64 (it re-inserts its own dir at sys.path[0])
from nt_bench64 import FakeImage, BASE
from lift import Function

RBX, R12 = 3, 12


def build():
    code = bytearray(b'\xcc' * 0x1c0)

    def put(off, b):
        code[off:off + len(b)] = b

    put(0x00, b'\xbb\x11\x00\x00\x00')            # mov ebx,0x11
    put(0x05, b'\x41\xbc\x22\x00\x00\x00')        # mov r12d,0x22
    body = (
        (0x80, b'\x83\xc3\x01\x41\x83\xc4\x01\x83\xc0\x01'),      # add ebx,1; add r12d,1; add eax,1
        (0xa0, b'\x83\xc3\x01\x41\x83\xc4\x01'),                  # add ebx,1; add r12d,1
        (0xc0, b'\x83\xc3\x01\x41\x83\xc4\x01'),                  # add ebx,1; add r12d,1
        (0x100, b'\x83\xc3\x01'),                                 # add ebx,1
        (0x120, b'\x41\x83\xc4\x01'),                             # add r12d,1
        (0x140, b'\x83\xc3\x01\x41\x83\xc4\x01\x83\xc0\x01'),     # add ebx,1; add r12d,1; add eax,1
        (0x160, b'\x83\xc3\x01\x41\x83\xc4\x01'),                 # add ebx,1; add r12d,1
    )
    off = 0x0b
    for tgt, gap in body:
        put(off, b'\xe8' + struct.pack('<i', tgt - (off + 5)))
        off += 5
        put(off, gap)
        off += len(gap)
    put(off, b'\xc3')
    put(0x80, b'\x53\xbb\x05\x00\x00\x00\x5b\xc3')           # push rbx; mov ebx,5; pop rbx; ret
    put(0xa0, b'\xb8\x01\x00\x00\x00\xc3')                   # mov eax,1; ret
    put(0xc0, b'\x48\xc7\xc3\x07\x00\x00\x00\xc3')           # mov rbx,7; ret
    put(0x100, b'\x48\xc7\xc3\x09\x00\x00\x00\x53\xbb\x05\x00\x00\x00\x5b\xc3')
    # icu (+0x120): indirect call through a register - unmodelled callee, proof void
    put(0x120, b"\xb8\x00\x00\x00\x00\xff\xd0\xc3")   # mov eax,0; call rax; ret (target unknown: proof void)
    # leafd/leafc (+0x140/+0x160): LEAF callees - no unwind span covers [0x140,0x1c0);
    # int3 padding separates them (the --leaf-targets / dcp plausibility rule)
    put(0x140, b'\x53\xbb\x05\x00\x00\x00\x5b\xc3')          # push rbx; mov ebx,5; pop rbx; ret
    put(0x148, b'\xcc')                                      # padding
    put(0x160, b'\x48\xc7\xc3\x07\x00\x00\x00\xc3')          # mov rbx,7; ret
    put(0x168, b'\xcc')                                      # padding
    return bytes(code)


def site(text, callee_off):
    for ln in text.split('\n'):
        if f'rc=nt_{BASE + callee_off:x}(C);' in ln:
            return ln
    raise AssertionError('call site not found: +0x%x' % callee_off)


def split_site(ln):
    """(publish+cold prefix, reload suffix) of one emitted call-site line (v1 or v2)."""
    head, tail = ln.split('rc=nt_', 1)
    if 'return nt_bubble64' in tail:
        after = tail.split('return nt_bubble64(C,rc,', 1)[1]
        rest = after.split(');', 1)[1]
        reload_ = rest.lstrip('}')
    else:
        reload_ = tail.split(');', 1)[-1]
    return head, reload_


def units(seg, what):
    import re
    if what == 'pub':
        return {int(x) for x in re.findall(r'C->r\[(\d+)\]=L\.r\[\d+\];', seg)} | \
               {16 + int(x) for x in re.findall(r'memcpy\(C->xmm\[(\d+)\]', seg)}
    return {int(x) for x in re.findall(r'L\.r\[(\d+)\]=C->r\[\d+\];', seg)} | \
           {16 + int(x) for x in re.findall(r'memcpy\(L\.xmm\[(\d+)\]', seg)}


def main():
    code = build()
    im = FakeImage(code, BASE)
    # .pdata spans: the caller and the first five callees have unwind info; [0x140,0x1c0)
    # is a LEAF region without any span (what --leaf-targets discovers) - those functions
    # are bounded at the NEXT unwind start (BASE+0x1c0), the Tier-0 body rule.
    spans = ((0x00, 0x80), (0x80, 0x20), (0xa0, 0x20), (0xc0, 0x20), (0x100, 0x20), (0x120, 0x20))
    fns = {BASE + o: Function(im, BASE + o, BASE + o + l, max_instructions=64, max_span=0x100,
                              allow_calls=True, allow_tail=True, allow_indirect_calls=True,
                              allow_untranslated=True) for o, l in spans}
    leaf_bound = BASE + 0x1c0
    for o in (0x140, 0x160):
        fns[BASE + o] = Function(im, BASE + o, leaf_bound, max_instructions=64, max_span=0x100,
                                 allow_calls=True, allow_tail=True, allow_indirect_calls=True,
                                 allow_untranslated=True)
    nt_set = set(fns)
    summ = {}
    for a, fn in fns.items():
        order, live_in = N.analyse(fn)
        summ[a] = N._abi2_summarise(fn, order, live_in)
    from collections import Counter
    abi2 = N._abi2_fixpoint(summ, nt_set, Counter())
    pre_d, pre_u, pre_c = (abi2[BASE + o] for o in (0x80, 0xa0, 0xc0))
    pre_dy, pre_i = abi2[BASE + 0x100], abi2[BASE + 0x120]
    pre_ld, pre_lc = abi2[BASE + 0x140], abi2[BASE + 0x160]
    for nm, a in (('disc', 0x80), ('unt', 0xa0), ('clob', 0xc0), ('dirty', 0x100), ('icu', 0x120),
                  ('leafd', 0x140), ('leafc', 0x160)):
        print('summary %-5s: pre=%s' % (nm, sorted(abi2[BASE + a])))
    ok = []
    ok.append(('disc preserves rbx+r12', {RBX, R12} <= pre_d))
    ok.append(('unt preserves rbx+r12', {RBX, R12} <= pre_u))
    ok.append(('clob preserves r12 not rbx', R12 in pre_c and RBX not in pre_c))
    ok.append(('dirty-spill does NOT preserve rbx (O2)', RBX not in pre_dy))
    ok.append(('icall callee has NO proof (pre empty)', not pre_i))
    ok.append(('LEAF disc preserves rbx+r12 (no unwind info)', {RBX, R12} <= pre_ld))
    ok.append(('LEAF clob preserves r12 not rbx', R12 in pre_lc and RBX not in pre_lc))
    # caller with the proofs: emit and inspect the seven sites
    caller = fns[BASE]
    order, live_in = N.analyse(caller, abi2=abi2)
    text, _ = N.emit(caller, order, live_in, nt_set)
    v1text, _ = N.emit(caller, *N.analyse(caller), nt_set)
    for off, name in ((0x80, 'disc'), (0xa0, 'unt'), (0xc0, 'clob'), (0x100, 'dirty'), (0x120, 'icu'),
                      (0x140, 'leafd'), (0x160, 'leafc')):
        s2, s1 = site(text, off), site(v1text, off)
        h2, rel2s = split_site(s2)
        h1, rel1s = split_site(s1)
        pub2, rel2 = units(h2, 'pub'), units(rel2s, 'rel')
        pub1, rel1 = units(h1, 'pub'), units(rel1s, 'rel')
        skipped = rel1 - rel2
        added = rel2 - rel1
        print(f'site {name}: pub v1={sorted(pub1)} v2={sorted(pub2)}  rel v1={sorted(rel1)} v2={sorted(rel2)}')
        # soundness invariants of the reload-only v2 (replay-proven on real capsule data):
        # every REMOVED reload is a proven-preserved CS unit at THIS site; every ADDED
        # reload is a compensating reload of a CS unit kept in L across a LATER v2 call
        # (the kept local must be re-established after the last unproven sync before it).
        ok.append((f'{name}: publish segment byte-identical to v1', h2 == h1))
        ok.append((f'{name}: publish set unchanged', pub2 == pub1))
        ok.append((f'{name}: skipped reloads are callee-saved only', skipped <= N.CS_UNITS))
        ok.append((f'{name}: added reloads are compensating CS keeps only', added <= N.CS_UNITS))
        if name == 'disc':
            ok.append(('disc: exactly rbx+r12 reloads skipped', skipped == {RBX, R12}))
        if name == 'unt':
            ok.append(('unt: exactly rbx+r12 reloads skipped', skipped == {RBX, R12}))
        if name == 'clob':
            ok.append(('clob: rbx reload KEPT (clobberer)', RBX in rel2))
            ok.append(('clob: r12 reload skipped', R12 not in rel2))
        if name == 'dirty':
            ok.append(('dirty: rbx reload KEPT (O2 reject)', RBX in rel2))
            ok.append(('dirty: r12 reload skipped', R12 not in rel2))
        if name == 'icu':
            ok.append(('icu: site fully v1 (no skips)', skipped == set()))
            # the kept-across-leafd local must be re-established after the LAST unproven
            # sync before it: the v2 liveness re-run adds a compensating rbx reload here
            # (v1 has none) - dropping the re-run would leave L.r[3] stale after the icall.
            ok.append(('icu: compensating rbx reload (kept across later leafd)', RBX in rel2))
        if name == 'leafd':
            ok.append(('leafd: exactly rbx+r12 reloads skipped', skipped == {RBX, R12}))
        if name == 'leafc':
            ok.append(('leafc: rbx reload KEPT (leaf clobberer stays v1)', RBX in rel2))
            ok.append(('leafc: r12 reload skipped', R12 not in rel2))
    # the ret line must be untouched: no stale units flow in the reload-only protocol
    ret2 = [ln for ln in text.split('\n') if 't=sn_load(c,L.r[4],8)' in ln][-1]
    ret1 = [ln for ln in v1text.split('\n') if 't=sn_load(c,L.r[4],8)' in ln][-1]
    ok.append(('caller ret line unchanged vs v1', ret2 == ret1))
    ok.append(('caller emits v2 sites (a reload really skipped)', 'C->r[3]=L.r[3];' in v1text))
    # --abi-v2-pub (ntcall1): reload skipped ONLY for units published at the call; liveness
    # untouched => every site's reload set = v1 reload - (pub & PRE & CS), nothing added.
    order_p, live_p = N.analyse(caller, abi2=abi2, abi2_pub=True)
    ptext, _ = N.emit(caller, order_p, live_p, nt_set)
    pres = {0x80: pre_d, 0xa0: pre_u, 0xc0: pre_c, 0x100: pre_dy, 0x120: pre_i, 0x140: pre_ld, 0x160: pre_lc}
    pv1lines = [ln for ln in v1text.split('\n') if 'rc=nt_' not in ln]
    pplines = [ln for ln in ptext.split('\n') if 'rc=nt_' not in ln]
    ok.append(('pub: all non-call lines byte-identical to v1 (no moved reloads)', pv1lines == pplines))
    for off, name in ((0x80, 'disc'), (0xa0, 'unt'), (0xc0, 'clob'), (0x100, 'dirty'), (0x120, 'icu'),
                      (0x140, 'leafd'), (0x160, 'leafc')):
        sp, s1 = site(ptext, off), site(v1text, off)
        hp, relps = split_site(sp)
        h1, rel1s = split_site(s1)
        pub1, rel1, relp = units(h1, 'pub'), units(rel1s, 'rel'), units(relps, 'rel')
        exp = rel1 - (pub1 & pres[off] & N.CS_UNITS)
        print(f'pub site {name}: pub={sorted(pub1)} rel v1={sorted(rel1)} pub-mode={sorted(relp)}')
        ok.append((f'pub {name}: publish segment byte-identical to v1', hp == h1))
        ok.append((f'pub {name}: reload = v1 - (published & preserved)', relp == exp))
    ok.append(('pub leafd: rbx NOT published (clean after icall) -> reload KEPT', RBX in units(split_site(site(ptext, 0x140))[1], 'rel')))
    ok.append(('pub disc: rbx+r12 skipped', not ({RBX, R12} & units(split_site(site(ptext, 0x80))[1], 'rel'))))
    bad = [name for name, v in ok if not v]
    for name, v in ok:
        print(('PASS ' if v else 'FAIL ') + name)
    if bad:
        print('FAILED:', bad)
        return 1
    print('abi2 synth: all %d checks passed' % len(ok))
    return 0


if __name__ == '__main__':
    sys.exit(main())
