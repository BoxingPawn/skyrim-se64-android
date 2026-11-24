#!/usr/bin/env python3
"""Audit the ARM64 driver executable's START path (the dynamic-linker constructor pass).

input78b/input78s crashed on the Tab 411 ms after exec:
    Fatal signal 11 (SEGV_MAPERR) fault addr 0x0  libse64_driver_exec.so (se64_direct_lane_init64+16)
because an ELF constructor stored through the GOT slot of a WEAK-UNDEFINED data symbol
(se64_direct_lane_publish64 resolves to 0 under BIND_NOW; nothing defines it in the
executable). HOST builds and every static gate missed it: only the real bionic start
path runs .init_array before main.

Pure ELF analysis (llvm-readelf/llvm-objdump), no execution. Part of the candidate gates:

  1. every .init_array entry is resolved (R_AARCH64_RELATIVE addend) to its constructor;
  2. each constructor is disassembled; every GOT-relative load (adrp+ldr / adrp+add+ldr)
     is resolved to a dynamic relocation offset;
  3. REJECT if such a slot belongs to a WEAK-UNDEFINED symbol and the loaded register is
     then used as a store base or an indirect-branch target before it is redefined
     (exactly the input78b fault: ldr x8,[x8,#0xf50] ; str x9,[x8]);
  4. REJECT if a constructor CALLS a weak-undefined symbol (the PLT of an unbound weak
     symbol is 0 under BIND_NOW too);
  5. REJECT if the direct-call lane is inconsistent: the driver owns the lane record
     (se64_direct_lane64 DEFINED here) but the publish hook it must install is not
     defined in this ELF (se64_direct_lane_publish64 UND).

Usage: driver_start_audit64.py --driver libse64_driver_exec.so [--readelf R] [--objdump O]
                              [--json out.json]
Exit 0 = PASS, 3 = FAIL (reasons printed), 2 = tool/usage error.
"""
import argparse, json, re, subprocess, sys

def run(cmd):
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        raise SystemExit('command failed (%d): %s\n%s' % (p.returncode, ' '.join(cmd), p.stderr[-1500:]))
    return p.stdout

def dyn_symbols(readelf, path):
    """{name: {'bind','defined'}} from the dynamic symbol table."""
    out = run([readelf, '--dyn-syms', '--wide', path])
    rows = {}
    for line in out.splitlines():
        m = re.match(r'\s*\d+:\s+([0-9a-f]+)\s+(\d+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)(?:\s+(\S+))?', line)
        if not m:
            continue
        # Num: Value Size Type Bind Vis Ndx Name [Version]  -> 7=Name, 6=Ndx, 4=Bind
        name = m.group(7)
        if not name:
            continue
        name = name.split('@')[0]
        rows.setdefault(name, {'bind': m.group(4), 'defined': m.group(6) != 'UND'})
    return rows

def relocations(readelf, path):
    """[(offset, type, symbol-or-addend-text)] over .rela.dyn/.rela.plt."""
    out = run([readelf, '-rW', path])
    rel = []
    for line in out.splitlines():
        m = re.match(r'([0-9a-f]{16})\s+([0-9a-f]{16})\s+(\S+)\s+([0-9a-f]{16})?\s+(\S+)(?:\s+\+\s*(-?\w+))?', line)
        if not m:
            continue
        rel.append((int(m.group(1), 16), m.group(3), m.group(5)))
    return rel

def init_array_entries(readelf, path, rel, objdump=None):
    """[(slot, constructor)] from .init_array and its R_AARCH64_RELATIVE addends."""
    out = run([readelf, '-SW', path])
    lo = hi = None
    for line in out.splitlines():
        m = re.match(r'\s*\[\s*\d+\]\s+(\S+)\s+(\S+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)', line)
        if m and m.group(1) == '.init_array':
            lo, hi = int(m.group(3), 16), int(m.group(3), 16) + int(m.group(5), 16)
    entries = []
    if lo is None:
        return entries
    addend = {}
    for off, typ, sym in rel:
        if typ == 'R_AARCH64_RELATIVE':
            addend[off] = sym          # readelf prints the addend in the symbol-name field
    for a in range(lo, hi, 8):
        if a in addend:
            try:
                entries.append((a, int(addend[a], 16)))
            except ValueError:
                pass
    if not entries and lo is not None:
        # static executable: the addends are baked into the section data already
        raw = run([objdump, '-s', '-j', '.init_array', path]) if objdump else ''
        for line in raw.splitlines():
            m = re.match(r'\s*([0-9a-f]+)\s+((?:[0-9a-f]{2,8}\s*)+)', line)
            if not m:
                continue
            a0, data = int(m.group(1), 16), m.group(2).split()
            blob = ''.join(data)
            if len(blob) % 16:
                continue
            for i in range(0, len(blob), 16):
                addr = int.from_bytes(bytes.fromhex(blob[i:i + 16]), 'little')
                if addr:
                    entries.append((a0, addr))
                a0 += 8
    return entries

def parse_imm(tok):
    tok = tok.strip().lstrip('#').strip()
    neg = tok.startswith('-')
    if neg:
        tok = tok[1:]
    if not tok:
        raise ValueError('empty')
    v = int(tok, 16) if tok.lower().startswith('0x') else int(tok)
    return -v if neg else v

def disas(objdump, path, start, stop):
    out = run([objdump, '-d', '--start-address=0x%x' % start, '--stop-address=0x%x' % stop, path])
    ins = []
    for line in out.splitlines():
        m = re.match(r'\s*([0-9a-f]+):\s+([0-9a-f ]+?)\s+([a-z0-9.]+)\s*(.*)', line)
        if m:
            ins.append((int(m.group(1), 16), m.group(3).strip(), m.group(4).strip()))
    return ins

def audit(path, readelf, objdump):
    problems, notes = [], []
    syms = dyn_symbols(readelf, path)
    rel = relocations(readelf, path)
    weak_und = {n for n, r in syms.items() if not r['defined'] and r['bind'] == 'WEAK'}
    got_weak = {off: s for off, t, s in rel
                if t in ('R_AARCH64_GLOB_DAT', 'R_AARCH64_JUMP_SLOT') and s in weak_und}
    lane = syms.get('se64_direct_lane64')
    hook = syms.get('se64_direct_lane_publish64')
    if lane and lane['defined'] and (not hook or not hook['defined']):
        problems.append('direct-call lane: se64_direct_lane64 is DEFINED here but the publish hook '
                        'se64_direct_lane_publish64 is %s - a driver site that stores or calls through '
                        'it faults at load time'
                        % ('missing' if not hook else 'UNDEFINED (%s)' % hook['bind']))
    entries = init_array_entries(readelf, path, rel, objdump)
    notes.append('init_array entries: %d%s' % (len(entries),
                ''.join(' 0x%x' % a for a, _ in entries) if entries else ''))
    if not entries:
        notes.append('no .init_array entries (constructor pass is empty)')
    for slot, ctor in entries:
        ins = disas(objdump, path, ctor, ctor + 0x1000)
        adrp, poisoned = {}, {}
        for addr, op, args in ins:
            base = args.split('<')[0].strip()
            parts = [x.strip() for x in base.split(',')] if base else []
            dst = parts[0] if parts else ''
            if op == 'adrp' and len(parts) >= 2:
                adrp[dst] = int(parts[1].split('<')[0].strip(), 16)
                poisoned.pop(dst, None)
                continue
            if op == 'add' and len(parts) == 3 and parts[0] == parts[1] and parts[0] in adrp \
                    and parts[2].lstrip('#').strip():
                try:
                    adrp[parts[0]] += parse_imm(parts[2])
                except ValueError:
                    adrp.pop(parts[0], None)
                continue
            if op.startswith('ldr') and '[' in base:
                m3 = re.match(r'([^,\[]+),\s*\[(x\d+)(?:,([^\]]+))?\]', base)
                if m3:
                    d, breg, imm = m3.group(1).strip(), m3.group(2), m3.group(3)
                    slot_addr = None
                    if breg in adrp:
                        try:
                            slot_addr = adrp[breg] + (parse_imm(imm) if imm else 0)
                        except ValueError:
                            slot_addr = None
                    if slot_addr is not None and slot_addr in got_weak:
                        poisoned[d] = (got_weak[slot_addr], slot_addr)
                    else:
                        poisoned.pop(d, None)
                    continue
            if op.startswith('st') and '[' in base:          # str/stur/stp ... [base, ...]
                m4 = re.search(r'\[(x\d+)', base)
                if m4 and m4.group(1) in poisoned:
                    sym, slot_addr = poisoned[m4.group(1)]
                    problems.append('constructor 0x%x (init_array slot 0x%x) STORES through GOT slot '
                                    '0x%x of the weak-UNDEFINED symbol %s (base register %s)'
                                    % (ctor, slot, slot_addr, sym, m4.group(1)))
            if op in ('blr', 'br'):
                tgt = base
                if tgt in poisoned:
                    sym, slot_addr = poisoned[tgt]
                    problems.append('constructor 0x%x (init_array slot 0x%x) BRANCHES through GOT slot '
                                    '0x%x of the weak-UNDEFINED symbol %s' % (ctor, slot, slot_addr, sym))
            if op in ('bl', 'b') and '<' in args:
                target = args.split('<')[-1].split('>')[0].split('+')[0].split('@')[0].strip()
                if target in weak_und:
                    problems.append('constructor 0x%x (init_array slot 0x%x) CALLS the weak-UNDEFINED '
                                    'symbol %s (the PLT of an unbound weak symbol is 0 under BIND_NOW)'
                                    % (ctor, slot, target))
            if dst and dst in poisoned and not op.startswith('st'):
                poisoned.pop(dst, None)
    return problems, notes

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--driver', required=True)
    ap.add_argument('--readelf', default='llvm-readelf')
    ap.add_argument('--objdump', default='llvm-objdump')
    ap.add_argument('--json')
    ns = ap.parse_args()
    problems, notes = audit(ns.driver, ns.readelf, ns.objdump)
    for n in notes:
        print('note: ' + n)
    for p in problems:
        print('DRIVER_START_AUDIT_FAIL: ' + p)
    verdict = 'DRIVER_START_AUDIT_PASS' if not problems else 'DRIVER_START_AUDIT_FAIL'
    print(verdict)
    if ns.json:
        open(ns.json, 'w').write(json.dumps({'driver': ns.driver, 'verdict': verdict,
                                             'notes': notes, 'problems': problems}, indent=2) + '\n')
    return 0 if not problems else 3

if __name__ == '__main__':
    sys.exit(main())
