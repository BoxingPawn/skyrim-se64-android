#!/usr/bin/env python3
"""Depth-limited direct-call closure census of the static NEW-game path.

Roots: StartNewGame 0x1409446e0 plus its caller chain (the main-menu NEW
handler chain, discovered by direct-call and pointer xrefs). Static candidate
graph only: no execution, no coverage claim, no import implemented here.
A vtable slot hit is NOT proof of the dynamic receiver type; only seeded
receiver globals attribute a D3D11/DXGI family (same seed cells as
graphics_census64.py, this exact GOG PE). Reports contain addresses and
API names only; no original code bytes.
"""
import argparse
import hashlib
import json
import re
import struct
from collections import Counter, deque
from pathlib import Path
import capstone
from capstone.x86_const import X86_OP_IMM, X86_OP_MEM, X86_OP_REG
from pe64 import Image

MAIN_SHA = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
START_NEW_GAME = 0x1409446e0
# Seed cells shared with graphics_census64.py for this image.
RECEIVERS = {0x143287e10: 'ID3D11Device', 0x143289bb0: 'ID3D11DeviceContext',
             0x143289b98: 'IDXGISwapChain'}
ALIASES = {'eax': 'rax', 'ax': 'rax', 'al': 'rax', 'ah': 'rax',
           'ebx': 'rbx', 'bx': 'rbx', 'bl': 'rbx', 'bh': 'rbx',
           'ecx': 'rcx', 'cx': 'rcx', 'cl': 'rcx', 'ch': 'rcx',
           'edx': 'rdx', 'dx': 'rdx', 'dl': 'rdx', 'dh': 'rdx',
           'esi': 'rsi', 'si': 'rsi', 'sil': 'rsi',
           'edi': 'rdi', 'di': 'rdi', 'dil': 'rdi',
           'ebp': 'rbp', 'bp': 'rbp', 'bpl': 'rbp',
           'esp': 'rsp', 'sp': 'rsp', 'spl': 'rsp'}
VOLATILE = ('rax', 'rcx', 'rdx', 'r8', 'r9', 'r10', 'r11')


def canon(name):
    return ALIASES.get(name, re.sub(r'^(r\d+)[dwb]$', r'\1', name))


def load_inventory(path):
    methods = {}
    if not path:
        return methods
    family = None
    for line in path.read_text(errors='replace').splitlines():
        head = re.match(r'## (ID\w+) vtable', line)
        if head:
            family = head.group(1)
            methods[family] = {}
            continue
        if family and line.startswith('|') and not set(line) <= set('|- '):
            parts = [p.strip() for p in line.strip('|').split('|')]
            if len(parts) >= 3:
                try:
                    slot = int(parts[0])
                except ValueError:
                    continue
                methods[family][slot] = (parts[1].split(' (')[0], parts[2])
    return methods


def executable_sections(im):
    for s in im.pe.sections:
        lo = im.base + s.VirtualAddress
        size = min(s.Misc_VirtualSize, s.SizeOfRawData)
        if s.Characteristics & 0x20000000 and size > 0:
            yield lo, im.read(lo, size)


def data_sections(im):
    for s in im.pe.sections:
        lo = im.base + s.VirtualAddress
        size = min(s.Misc_VirtualSize, s.SizeOfRawData)
        if not (s.Characteristics & 0x20000000) and size > 0:
            yield lo, im.read(lo, size), lo, lo + size


def call_xrefs(im, target):
    """Direct E8 call sites and 8-byte pointer references to target."""
    calls = []
    for lo, data in executable_sections(im):
        off = 0
        while True:
            off = data.find(b'\xe8', off)
            if off < 0:
                break
            rel = struct.unpack_from('<i', data, off + 1)[0] if off + 5 <= len(data) else 0
            if lo + off + 5 + rel == target:
                calls.append(lo + off)
            off += 1
    pointers = []
    want = struct.pack('<Q', target)
    for lo, data, slo, shi in data_sections(im):
        off = 0
        while True:
            off = data.find(want, off)
            if off < 0:
                break
            if (lo + off) % 8 == 0:
                pointers.append(lo + off)
            off += 1
    return sorted(calls), sorted(pointers)


LEA_RE = re.compile(rb'[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d](....)', re.S)


def address_refs(im, target):
    """Code sites taking the target's address: LEA rip-relative or MOV imm64.

    An address take is registration evidence only; it proves neither a call
    nor which dynamic receiver eventually invokes the target."""
    refs = []
    want = struct.pack('<Q', target)
    for s in im.pe.sections:
        lo = im.base + s.VirtualAddress
        size = min(s.Misc_VirtualSize, s.SizeOfRawData)
        if size <= 0:
            continue
        data = im.read(lo, size)
        for m in LEA_RE.finditer(data):
            disp = struct.unpack('<i', m.group(1))[0]
            site = lo + m.start()
            if site + 7 + disp == target:
                refs.append((site, 'lea'))
        off = 0
        while True:
            off = data.find(want, off)
            if off < 0:
                break
            p = data[off - 2:off]
            if len(p) == 2 and p[0] in (0x48, 0x49) and 0xb8 <= p[1] <= 0xbf:
                refs.append((lo + off, 'mov-imm64'))
            off += 1
    return sorted(refs)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('exe', type=Path)
    ap.add_argument('--root', action='append', type=lambda x: int(x, 0), default=[])
    ap.add_argument('--depth', type=int, default=6)
    ap.add_argument('--chain-up', type=int, default=2)
    ap.add_argument('--import-census', type=Path)
    ap.add_argument('--inventory', type=Path,
                    default=Path(__file__).resolve().parent / 'd3d11/guest_bridge_inventory.md')
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--function-index', type=Path,
                    help='optional address/depth index for a separate instruction census')
    args = ap.parse_args()

    im = Image(args.exe)
    if im.sha256 != MAIN_SHA:
        raise SystemExit('pinned SkyrimSE.exe SHA-256 mismatch')
    imports = {int(s['iat'], 16): d['dll'] + '!' + s['name']
               for d in im.imports() for s in d['symbols']}
    bounds = {lo: hi for lo, hi, _ in im.unwind_ranges()}
    starts = sorted(bounds)
    methods = load_inventory(args.inventory)

    def func_start(addr):
        prev = None
        for lo in starts:
            if lo > addr:
                break
            prev = lo
        return prev if prev is not None and bounds[prev] > addr else None

    # NEW handler chain: E8 callers, pointer slots and address-take sites of
    # StartNewGame, then the same one level up from each discovered function.
    chain = []
    frontier = [START_NEW_GAME] + list(args.root)
    seen_chain = set(frontier)
    for _ in range(args.chain_up):
        nxt = []
        for f in frontier:
            calls, ptrs = call_xrefs(im, f)
            for site in calls:
                fs = func_start(site)
                if fs and fs not in seen_chain:
                    seen_chain.add(fs)
                    chain.append({'from_site': hex(site), 'function': hex(fs), 'callee': hex(f),
                                  'via': 'direct-call'})
                    nxt.append(fs)
            for p in ptrs:
                chain.append({'data_pointer_slot': hex(p), 'callee': hex(f), 'via': 'pointer-slot'})
            for site, kind in address_refs(im, f):
                fs = func_start(site)
                chain.append({'address_take_site': hex(site), 'kind': kind,
                              'callee': hex(f), 'via': 'address-take'})
                if fs and fs not in seen_chain:
                    seen_chain.add(fs)
                    chain.append({'address_take_site': hex(site), 'kind': kind,
                                  'function': hex(fs), 'callee': hex(f),
                                  'via': 'address-take-function'})
                    nxt.append(fs)
        frontier = nxt
    roots = [START_NEW_GAME] + list(args.root) + [f for f in frontier if f != START_NEW_GAME]
    # chain-up discovered immediate callers at level 1 too; keep all non-root chain entries:
    chain_funcs = set()
    for entry in chain:
        if 'function' in entry:
            chain_funcs.add(int(entry['function'], 16))
    roots = sorted(set(roots) | chain_funcs)

    pending = deque((r, 0) for r in roots)
    queued = set(roots)
    func_depth = {}
    func_parent = {}
    edges = []
    import_sites = {}
    indirect = []  # unattributed indirect call/tail sites
    com_calls = []
    visited_ins = Counter()
    depth_stats = Counter()

    def enqueue(target, depth):
        if depth >= args.depth:
            return False
        if target not in queued and im.executable(target):
            queued.add(target)
            pending.append((target, depth + 1))
            return True
        return False

    while pending:
        root, depth = pending.popleft()
        if root in func_depth:
            continue
        func_depth[root] = depth
        end = bounds.get(root, root + 8192)
        pc = root
        track = {}
        while pc < end and visited_ins[root] < 4096:
            try:
                ins = im.decode(pc)
            except Exception:
                break
            visited_ins[root] += 1
            nxt = pc + ins.size
            m, ops = ins.mnemonic, ins.operands

            def rip_target(op):
                return ins.address + ins.size + op.mem.disp

            def record_import(addr, key, depth, kind):
                slot = import_sites.setdefault(key, {'sites': []})
                slot['sites'].append({'site': hex(addr), 'depth': depth, 'function': hex(root), 'kind': kind})
                slot['sites'][-1]['min_depth'] = min(s['depth'] for s in slot['sites'])

            def indirect_site(ins, reason):
                indirect.append({'site': hex(ins.address), 'function': hex(root),
                                'depth': depth, 'form': reason})

            if m in ('call', 'jmp'):
                op = ops[0]
                is_call = m == 'call'
                if op.type == X86_OP_IMM:
                    t = op.imm & ((1 << 64) - 1)
                    thunk_import = None
                    if im.executable(t):
                        try:
                            tins = im.decode(t)
                        except Exception:
                            tins = None
                        if tins is not None and tins.mnemonic == 'jmp' and tins.operands \
                           and tins.operands[0].type == X86_OP_MEM \
                           and tins.operands[0].mem.base == capstone.x86_const.X86_REG_RIP:
                            tt = tins.address + tins.size + tins.operands[0].mem.disp
                            if tt in imports:
                                record_import(ins.address, imports[tt], depth,
                                              'thunk-' + ('call' if is_call else 'tail'))
                                thunk_import = tt
                    if thunk_import is None:
                        if is_call:
                            edges.append({'site': hex(ins.address), 'from': hex(root),
                                          'to': hex(t), 'depth': depth})
                            enqueue(t, depth)
                        else:
                            if not (root <= t < end):
                                if enqueue(t, depth):
                                    pass  # tail continuation, same depth
                elif op.type == X86_OP_MEM:
                    if op.mem.base == capstone.x86_const.X86_REG_RIP:
                        tt = rip_target(op)
                        if tt in imports:
                            record_import(ins.address, imports[tt], depth,
                                          'iat-' + ('call' if is_call else 'tail'))
                        else:
                            indirect_site(ins, 'rip-data-' + ('call' if is_call else 'tail'))
                    else:
                        reg = ins.reg_name(op.mem.base) if op.mem.base else None
                        base = canon(reg) if reg else None
                        disp = op.mem.disp
                        attributed = None
                        if base and track.get(base) and track[base][0] == 'vtbl':
                            fam = track[base][1]
                            slot = disp // 8 if disp % 8 == 0 else None
                            if slot is not None:
                                info = methods.get(fam, {}).get(slot)
                                attributed = {'site': hex(ins.address), 'family': fam,
                                             'slot': slot, 'function': hex(root), 'depth': depth,
                                             'method': info[0] if info else None,
                                             'bridge_status': info[1] if info else None}
                        if attributed and is_call:
                            com_calls.append(attributed)
                        else:
                            indirect_site(ins, ('call' if is_call else 'tail') +
                                           ('-mem' if op.mem.base else '-memidx'))
                else:  # register
                    base = canon(ins.reg_name(op.reg))
                    if track.get(base) and track[base][0] == 'vtbl' and is_call:
                        fam = track[base][1]
                        info = methods.get(fam, {}).get(0)
                        com_calls.append({'site': hex(ins.address), 'family': fam,
                                          'slot': 0, 'function': hex(root), 'depth': depth,
                                          'method': info[0] if info else None,
                                          'bridge_status': info[1] if info else None})
                    else:
                        indirect_site(ins, ('call' if is_call else 'tail') + '-reg')
                if is_call:
                    for v in VOLATILE:
                        track.pop(v, None)
            elif m == 'jcc' or m.startswith('j'):
                track.clear()
            elif m == 'mov' and len(ops) == 2 and ops[0].type == X86_OP_REG:
                dst = canon(ins.reg_name(ops[0].reg))
                src = ops[1]
                val = None
                if src.type == X86_OP_MEM and src.mem.base == capstone.x86_const.X86_REG_RIP:
                    addr = rip_target(src)
                    if addr in RECEIVERS:
                        val = ('iface', RECEIVERS[addr])
                elif src.type == X86_OP_MEM and src.mem.base and not src.mem.index and src.mem.disp == 0:
                    sbase = canon(ins.reg_name(src.mem.base))
                    if track.get(sbase) and track[sbase][0] == 'iface':
                        val = ('vtbl', track[sbase][1])
                elif src.type == X86_OP_REG:
                    sreg = canon(ins.reg_name(src.reg))
                    if sreg in track:
                        val = track[sreg]
                if val:
                    track[dst] = val
                else:
                    track.pop(dst, None)
            else:
                for op in ops:
                    if op.type == X86_OP_REG:
                        track.pop(canon(ins.reg_name(op.reg)), None)
            pc = nxt
        depth_stats[depth] += 1

    # routing cross: record WHICH census snapshot was used; routing state
    # moves fast (root merges), so the cross is only as current as this file.
    routed = {}
    census_meta = None
    if args.import_census and args.import_census.exists():
        raw = args.import_census.read_bytes()
        data = json.loads(raw)
        census_meta = {
            'path': str(args.import_census),
            'sha256': hashlib.sha256(raw).hexdigest(),
            'schema': data.get('schema'),
            'rows': len(data.get('rows', [])),
            'routed_rows': sum(1 for r in data.get('rows', []) if r.get('routed') is True),
            'note': 'routed means a dispatch case label / gate exists; it says '
                    'nothing about semantic completeness',
        }
        for row in data.get('rows', []):
            routed[(row['dll'].lower(), row['name'].lower())] = {
                'routed': row['routed'], 'via': row.get('via'), 'thunk': row['thunk']}
    import_rows = []
    for key, slot in import_sites.items():
        dll, name = key.split('!', 1)
        r = routed.get((dll.lower(), name.lower()), {})
        sites = sorted(slot['sites'], key=lambda s: s['depth'])
        import_rows.append({'dll': dll, 'name': name, 'routed': r.get('routed'),
                            'via': r.get('via'), 'thunk': r.get('thunk'),
                            'sites': sites[:64], 'sites_total': len(sites),
                            'sites_capped': len(sites) > 64,
                            'min_depth': min(s['depth'] for s in sites)})
    import_rows.sort(key=lambda r: (r['routed'] is True, r['min_depth'], r['dll'], r['name']))
    indirect_forms = Counter(e['form'] for e in indirect)
    MAX_INDIRECT_LISTED = 600

    result = {
        'image_sha256': im.sha256, 'roots': [hex(r) for r in roots],
        'start_new_game': hex(START_NEW_GAME),
        'handler_chain': chain, 'depth_limit': args.depth,
        'functions_visited': len(func_depth),
        'depth_stats': {str(k): v for k, v in sorted(depth_stats.items())},
        'direct_call_edges': len(edges),
        'imports_reachable': import_rows,
        'imports_reachable_count': len(import_rows),
        'imports_routed_count': sum(1 for r in import_rows if r['routed'] is True),
        'import_census_snapshot': census_meta,
        'imports_unrouted_count': sum(1 for r in import_rows if r['routed'] is False),
        'imports_routing_unknown_count': sum(1 for r in import_rows if r['routed'] is None),
        'com_vtable_calls_attributed': com_calls,
        'indirect_unattributed': indirect[:MAX_INDIRECT_LISTED],
        'indirect_unattributed_total': len(indirect),
        'indirect_unattributed_forms': dict(indirect_forms),
        'limits': ['depth-limited direct-call closure only; indirect and callback edges incomplete',
                   'vtable families attributed only via seeded receiver cells (D3D11/DXGI)',
                   'static reachability is not execution or coverage',
                   'XAudio2/DInput8 receiver cells are not seeded; their vtable calls stay unattributed'],
    }
    if args.function_index:
        args.function_index.write_text(json.dumps({hex(k): v for k, v in sorted(func_depth.items())}, indent=1) + '\n')
    args.out.write_text(json.dumps(result, indent=1) + '\n')
    print('functions=%d edges=%d imports=%d unrouted=%d com=%d indirect=%d'
          % (len(func_depth), len(edges), len(import_rows),
             result['imports_unrouted_count'], len(com_calls), len(indirect)))


if __name__ == '__main__':
    main()
