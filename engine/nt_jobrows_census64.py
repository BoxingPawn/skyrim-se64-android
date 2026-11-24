#!/usr/bin/env python3
"""R21 par6 step 3: JobThread import-row call-site census (original image, read-only).

For every target import of the N3m imp tops (fmodf, rand/srand, SetEvent/ResetEvent,
QueryPerformanceCounter, GetTickCount/-64, powf, _isnan, and the two artefact rows
TlsGetValue/GetCurrentThreadId): where and HOW the original code reaches its IAT slot -

  iat_icall   `call qword ptr [rip+disp]` straight to the IAT slot. The NT generator marks
              exactly this form I.imp (native_tier64.py icall rule) and emits the Tier-1
              direct call for a DIRECT|TURNFREE64 row: NO turn (se64_nt_import64).
  stub_call   `call rel32` to an import stub (a function that is exactly `jmp [rip+disp]`
              to the IAT slot). NOT I.imp-marked: the emitted route is se_call, which
              always runs under the turn (nt_se_call64 takes it) - a genuinely turn-bound
              NT call site.
  reg_call    `call reg` / `call [mem]` - unattributable statically, same se_call route.

Per site the census records whether its containing function is NT-eligible today
(native_tier64._analyse_one: lift+analyse+emit with the same iat map the build uses), so
the verdict per row is: which call sites on NT lanes are Tier-1 turn-free and which are
still turn-bound (stub/reg inside NT functions), vs Tier-0 (serialized by design).

  --image SkyrimSE.exe [--out TSV] [--emit DIR] [--funcs LIST]
No game bytes are emitted anywhere; only addresses, counts and generated C.
"""
import argparse
import sys
from collections import Counter, defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

TARGETS = ('fmodf', 'rand', 'srand', 'SetEvent', 'ResetEvent', 'QueryPerformanceCounter',
           'GetTickCount', 'GetTickCount64', 'powf', '_isnan', 'GetCurrentThreadId',
           'TlsGetValue', 'SwitchToThread', 'Sleep')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--image', required=True)
    ap.add_argument('--out', default=None)
    ap.add_argument('--emit', default=None, help='write NT source of eligible site functions into DIR')
    ap.add_argument('--funcs', default=None, help='extra function addresses (hex, comma sep) to eligibility-check')
    args = ap.parse_args()

    import capstone
    import capstone.x86_const as x86
    from pe64 import Image
    im = Image(args.image)

    # IAT map exactly like the build (native_tier64.iat_slots + names from the PE table)
    iat = {}  # slot -> (rank, thunk, name)
    rank = 0
    for dll in im.imports():
        for sym in dll['symbols']:
            iat[int(sym['iat'], 16)] = (rank, 0x7001000000 + 16 * rank, sym['name'])
            rank += 1
    want = {n for n in TARGETS}
    name_of_slot = {s: v[2] for s, v in iat.items()}
    slots_wanted = {s for s, v in iat.items() if v[2] in want}
    print('imports %d, target rows %d' % (len(iat), len({v[2] for v in iat.values() if v[2] in want})))

    fast = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    fast.detail = True

    # 1) import stubs: executable bytes 'ff 25 rel32' whose rip target is an IAT slot.
    stubs = {}  # stub addr -> (slot, name)
    for s in im.pe.sections:
        if not (s.Characteristics & 0x20000000):
            continue
        base_va = im.base + s.VirtualAddress
        blob = im.data[s.VirtualAddress:s.VirtualAddress + s.SizeOfRawData]
        at = blob.find(b'\xff\x25')
        while at != -1:
            if at + 6 <= len(blob):
                rel = int.from_bytes(blob[at + 2:at + 6], 'little', signed=True)
                slot = base_va + at + 6 + rel
                if slot in iat:
                    stubs[base_va + at] = slot
            at = blob.find(b'\xff\x25', at + 1)
    print('import stubs found %d (%d target-name)' % (len(stubs), sum(1 for a in stubs if name_of_slot[stubs[a]] in want)))

    # 2) per-function census over unwind ranges
    sites = []  # (name, form, func_start, pc, thunk)
    funcs_with = defaultdict(set)
    ends = {a: b for a, b, _ in im.unwind_ranges()}
    other_indirect_funcs = Counter()
    for a, b, _u in im.unwind_ranges():
        if b <= a or b - a > (1 << 20) or not im.executable(a):
            continue
        off = a - im.base
        for ins in fast.disasm(im.data[off:off + (b - a)], a):
            if ins.mnemonic not in ('call', 'jmp'):
                continue
            op = ins.operands[0]
            form_tail = '' if ins.mnemonic == 'call' else 'tail_'
            if op.type == x86.X86_OP_IMM:
                t = op.imm
                if t in stubs and name_of_slot[stubs[t]] in want:
                    sites.append((name_of_slot[stubs[t]], form_tail + 'stub_call', a, ins.address, 0x7001000000 + 16 * iat[stubs[t]][0]))
                    funcs_with[a].add(name_of_slot[stubs[t]])
            elif op.type == x86.X86_OP_MEM:
                m = op.mem
                if m.base and ins.reg_name(m.base) == 'rip' and not m.index:
                    slot = ins.address + ins.size + m.disp
                    if slot in iat and iat[slot][2] in want:
                        sites.append((iat[slot][2], form_tail + 'iat_icall', a, ins.address, iat[slot][1]))
                        funcs_with[a].add(iat[slot][2])
            elif ins.mnemonic == 'call':
                other_indirect_funcs[a] += 1

    # 2b) byte-exact sweep of EVERY executable byte range: every rip-relative touch of a
    # target slot - FF15 call [rip+X], FF25 jmp [rip+X] (tail call), REX.W mov/lea of the
    # slot (loading the thunk into a register -> computed call) - plus raw 8-byte slot VAs
    # in any section (function-pointer tables). Linear disassembly cannot do this (it stops
    # at data-in-code); these patterns are exact encodings, so each hit is a real reference.
    import struct
    sweep = Counter()   # (name, kind) -> count; kind in call/jmp/lea/mov/other
    MODRM05 = {0x05, 0x0d, 0x15, 0x1d, 0x25, 0x2d, 0x35, 0x3d}
    for s in im.pe.sections:
        base_va = im.base + s.VirtualAddress
        blob = im.data[s.VirtualAddress:s.VirtualAddress + s.SizeOfRawData]
        if s.Characteristics & 0x20000000:
            for pat, kind, dlen in ((b'\xff\x15', 'call', 6), (b'\xff\x25', 'jmp', 6)):
                at = blob.find(pat)
                while at != -1:
                    if at + dlen <= len(blob):
                        rel = int.from_bytes(blob[at + 2:at + 6], 'little', signed=True)
                        slot = base_va + at + dlen + rel
                        if slot in iat and iat[slot][2] in want:
                            sweep[(iat[slot][2], kind)] += 1
                    at = blob.find(pat, at + 1)
            for rexop, kind in ((b'\x48\x8b', 'mov'), (b'\x4c\x8b', 'mov'), (b'\x48\x8d', 'lea'), (b'\x4c\x8d', 'lea')):
                at = blob.find(rexop)
                while at != -1:
                    if at + 7 <= len(blob) and blob[at + 2] in MODRM05:
                        rel = int.from_bytes(blob[at + 3:at + 7], 'little', signed=True)
                        slot = base_va + at + 7 + rel
                        if slot in iat and iat[slot][2] in want:
                            sweep[(iat[slot][2], kind)] += 1
                    at = blob.find(rexop, at + 1)
        # raw slot VA as data (function-pointer tables referencing the import)
        for slot in slots_wanted:
            pat = struct.pack('<Q', slot)
            at = blob.find(pat)
            n = 0
            while at != -1:
                n += 1
                at = blob.find(pat, at + 1)
            if n:
                sweep[(name_of_slot[slot], 'data')] += n
        if s.Characteristics & 0x20000000:
            # conditional tail calls to an import stub (jcc rel32 -> `jmp [rip+slot]`):
            # lift kind jcc_tail -> nt_tail_dispatch64 (turn route, documented open)
            wanted_stubs = {a for a, sl in stubs.items() if name_of_slot[sl] in want}
            if wanted_stubs:
                for at in range(len(blob) - 6):
                    b = blob[at]
                    if b == 0x0f and 0x80 <= blob[at + 1] <= 0x8f:
                        rel = int.from_bytes(blob[at + 2:at + 6], 'little', signed=True)
                        tgt = base_va + at + 6 + rel
                    elif 0x70 <= b <= 0x7f:
                        tgt = base_va + at + 2 + int.from_bytes(blob[at + 1:at + 2], 'little', signed=True)
                    else:
                        continue
                    if tgt in wanted_stubs:
                        sweep[(name_of_slot[stubs[tgt]], 'jcc_stub')] += 1

    # 3) NT eligibility of every function that contains a target site (or --funcs extras)
    import native_tier64 as nt
    nt.G['max'] = 6000
    nt.G['iat'] = {s: (v[0], v[1]) for s, v in iat.items()}
    nt.G['import_stubs'] = nt.import_stubs(im, nt.G['iat'])  # R21 par6 stub ladder live
    nt.G['vector_fp'] = True
    nt.G['vfp_stats'] = None
    nt._init(args.image, None)
    chained = set()
    for a, _b, unwind in im.unwind_ranges():
        try:
            flags = im.pe.get_data(unwind - im.base, 1)[0] >> 3
        except Exception:
            continue
        if flags & 4:
            chained.add(a)
    todo = sorted(set(funcs_with) | {int(x, 16) for x in (args.funcs or '').split(',') if x.strip()})
    eligibility, reasons = {}, {}
    for fa in todo:
        if fa in chained:
            eligibility[fa] = False; reasons[fa] = 'chained-unwind'; continue
        _t, ok, why, _n = nt._analyse_one(fa)
        eligibility[fa] = bool(ok)
        reasons[fa] = why or ('eligible' if ok else 'unknown')

    # 4) TSV out + summary
    per = defaultdict(lambda: defaultdict(Counter))  # name -> route -> nt-status -> count
    for name, form, fa, pc, thunk in sites:
        route = 'tier1_icall' if form == 'iat_icall' else 'turnbound_' + form  # tail/se_call routes take the turn
        per[name][route]['nt_eligible' if eligibility.get(fa) else 'tier0'] += 1
    thunk_of_name = {v[2]: v[1] for v in iat.values()}
    print('byte-exact sweep (call/jmp/mov/lea [rip+slot] anywhere executable + slot VA as data + jcc->stub):')
    for name in TARGETS:
        c = {k: sweep.get((name, k), 0) for k in ('call', 'jmp', 'mov', 'lea', 'data', 'jcc_stub')}
        if any(c.values()):
            print('  %-24s call=%-5d jmp=%-4d mov=%-4d lea=%-4d data=%-3d jcc_stub=%d' % (name, c['call'], c['jmp'], c['mov'], c['lea'], c['data'], c['jcc_stub']))
    rows = ['name\tthunk\ttier1_icall_nt\ttier1_icall_tier0\tturnbound_nt\tturnbound_tier0\tfuncs_nt\tfuncs_tier0']
    for name in TARGETS:
        if name not in per:
            rows.append('%s\t0x%x\t0\t0\t0\t0\t0\t0' % (name, thunk_of_name.get(name, 0)))
            continue
        p = per[name]
        fns = [fa for fa in funcs_with if name in funcs_with[fa]]
        fnt = sum(1 for fa in fns if eligibility.get(fa))
        tb_nt = sum(p[r]['nt_eligible'] for r in p if r.startswith('turnbound'))
        tb_t0 = sum(p[r]['tier0'] for r in p if r.startswith('turnbound'))
        rows.append('%s\t0x%x\t%d\t%d\t%d\t%d\t%d\t%d' % (
            name, thunk_of_name.get(name, 0), p['tier1_icall']['nt_eligible'], p['tier1_icall']['tier0'],
            tb_nt, tb_t0, fnt, len(fns) - fnt))
    text = '\n'.join(rows) + '\n'
    print(text)
    if args.out:
        Path(args.out).write_text(text)

    # site detail for the turn-bound proof + emit NT source of eligible containers
    detail = []
    for name, form, fa, pc, thunk in sorted(sites, key=lambda s: (s[0], s[1], s[3])):
        st = 'nt_eligible' if eligibility.get(fa) else 'tier0'
        detail.append('%s %s func=0x%x pc=0x%x %s %s' % (name, form, fa, pc, st, reasons.get(fa, '')[:44]))
    dt = '\n'.join(detail) + '\n'
    if args.out:
        Path(args.out + '.sites').write_text(dt)

    if args.emit:
        nt.G['nt_set'] = set()  # one-shot emit outside generate(): no NT callee set here
        outdir = Path(args.emit); outdir.mkdir(parents=True, exist_ok=True)
        extras = {int(x, 16) for x in (args.funcs or '').split(',') if x.strip()}
        for fa in sorted(({fa for _n, _f, fa, _pc, _t in sites if eligibility.get(fa)} | extras) & set(eligibility)):
            try:
                _t, text, why, callees, extras = nt._emit_one(fa)
            except Exception as e:
                text, why = None, 'emit: ' + type(e).__name__ + ' ' + str(e)[:60]
            if text is None:
                (outdir / ('nt_%x.UNELIGIBLE.txt' % fa)).write_text(why + '\n')
            else:
                (outdir / ('nt_%x.c' % fa)).write_text(text)
        print('emitted NT sources into %s' % outdir)
    return 0


if __name__ == '__main__':
    sys.exit(main())
