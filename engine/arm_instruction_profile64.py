#!/usr/bin/env python3
"""Offline cpu-clock leaf attribution to exact AArch64 ELF instructions.

No device, process attachment, caller inference or game bytes in public output.
The bounded perf subset is deliberately strict; different attrs must be reviewed.
"""
from __future__ import annotations
import argparse
import bisect
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import struct
from crossdso_elf64 import Elf64


def sha(path):
    with Path(path).open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def samples64(data):
    """Decode current simpleperf record's MMAP/MMAP2 and exact leaf periods.

    Sample type IP|TID|TIME|ID|CPU|PERIOD (0x1c7), no callchains. MMAP identity is
    resolved in record order, with newer mappings taking precedence. Non-sample
    records retain their type census; loss is an explicit error.
    """
    if len(data) < 104:
        raise ValueError('short perf header')
    h = struct.unpack_from('<8s12Q', data)
    if h[0] != b'PERFILE2' or h[1] != 104 or h[2] < 144 or h[4] != h[2]:
        raise ValueError('one little-endian perf attribute required')
    attr = h[3]
    if attr + h[2] > len(data):
        raise ValueError('attribute outside file')
    typ, size, config, frequency, sample_type = struct.unpack_from('<IIQQQ', data, attr)
    if (typ, config, sample_type) != (1, 0, 0x1c7) or size < 112:
        raise ValueError('requires cpu-clock IP/TID/TIME/ID/CPU/PERIOD profile')
    start, length = h[5:7]
    end = start + length
    if end > len(data):
        raise ValueError('record section outside file')
    mappings = defaultdict(list)
    samples, census = [], Counter()
    while start < end:
        if end - start < 8:
            raise ValueError('short record header')
        kind, misc, n = struct.unpack_from('<IHH', data, start)
        if n < 8 or start + n > end:
            raise ValueError('invalid record extent')
        b = data[start:start+n]
        census[kind] += 1
        if kind in (2, 13):
            raise ValueError('lost sample record')
        if kind in (1, 10):
            filename = 40 if kind == 1 else 72
            if n <= filename:
                raise ValueError('short mmap')
            pid, tid, addr, length, offset = struct.unpack_from('<IIQQQ', b, 8)
            name = b[filename:].split(b'\0', 1)[0].decode('utf-8')
            mappings[pid].append((addr, addr+length, offset, name))
        elif kind == 9:
            if n != 56:
                raise ValueError('unexpected sample layout')
            pc, pid, tid, time, identity, cpu, reserved, period = struct.unpack_from('<QIIQQIIQ', b, 8)
            if not period or reserved:
                raise ValueError('invalid sample period/cpu')
            mapping = next((m for m in reversed(mappings[pid]) if m[0] <= pc < m[1]), None)
            # Kernel uses pid=-1 mappings; unresolved kernel addresses are kept.
            if mapping is None and misc & 7 == 1:
                mapping = next((m for m in reversed(mappings[0xffffffff]) if m[0] <= pc < m[1]), None)
            samples.append(dict(pc=pc, pid=pid, tid=tid, cpu=cpu, period=period,
                                mode=misc & 7, mapping=mapping))
        start += n
    return samples, dict(record_counts=dict(census), sample_count=len(samples),
                         period_sum=sum(s['period'] for s in samples), frequency=frequency,
                         sample_type=hex(sample_type), callchains=False)


class NativeIndex:
    def __init__(self, path):
        self.elf = Elf64(path)
        e = self.elf
        h = e.header
        self.loads = [struct.unpack_from('<IIQQQQQQ', e.data, h[5]+h[9]*i)
                      for i in range(h[10])]
        self.functions = sorted((s for s in e.symbols() if s['type'] == 2 and s['size']
                                 and 0 < s['section'] < len(e.sections)),
                                key=lambda s: (s['address'], s['size'], s['name']))
        if not self.functions:
            self.functions = sorted((s for s in e.symbols(11) if s['type'] == 2 and s['size']
                                     and 0 < s['section'] < len(e.sections)),
                                    key=lambda s: (s['address'], s['size'], s['name']))
        self.starts = [s['address'] for s in self.functions]
        self.exec_sections = [(n, s[3], s[3]+s[5]) for n, s in zip(e.section_names, e.sections)
                              if s[2] & 4]

    def from_offset(self, offset):
        matches = [p for p in self.loads if p[0] == 1 and p[1] & 1
                   and p[2] <= offset < p[2]+p[5]]
        if len(matches) != 1:
            raise ValueError('sample outside unique executable PT_LOAD')
        p = matches[0]
        return p[3] + offset - p[2]

    def function(self, pc):
        i = bisect.bisect_right(self.starts, pc)-1
        if i >= 0:
            f = self.functions[i]
            if pc < f['address']+f['size']:
                return f
        return None

    def instruction(self, pc, decoder):
        offset = self.elf.offset(pc)
        if pc % 4:
            raise ValueError('unaligned AArch64 PC')
        raw = self.elf.data[offset:offset+4]
        instructions = list(decoder.disasm(raw, pc))
        if len(instructions) != 1 or instructions[0].size != 4:
            raise ValueError('undecodable sampled instruction')
        i = instructions[0]
        return i.mnemonic, i.op_str, raw.hex()

    def close(self):
        self.elf.close()


def opcode_class(mnemonic, operands):
    """Syntactic cost, separate from helper semantic ownership."""
    if mnemonic.startswith(('ldar', 'ldapr', 'stlr', 'ldax', 'stlx')) or mnemonic in ('dmb', 'dsb', 'isb'):
        return 'barrier_or_ordered_memory'
    if mnemonic.startswith(('cas', 'swp', 'ldadd', 'ldclr', 'ldset')):
        return 'atomic_rmw'
    if mnemonic == 'mrs' and 'tpidr_el0' in operands.lower():
        return 'TLS_thread_pointer'
    if mnemonic in ('bl', 'blr'):
        return 'call'
    if mnemonic in ('ret', 'br', 'b') or mnemonic.startswith(('b.', 'cb', 'tb')):
        return 'branch_or_return'
    if mnemonic.startswith(('ld', 'st')):
        if '[sp' in operands or '[x29' in operands:
            return 'stack_spill_reload'
        return 'load_store'
    if any(t in operands for t in ('.16b', '.8h', '.4s', '.2d')):
        return 'SIMD'
    if mnemonic.startswith(('f', 'scvtf', 'ucvtf')):
        return 'native_FP'
    if mnemonic in ('cmp', 'cmn', 'tst', 'ccmp', 'ccmn') or mnemonic.startswith(('cset', 'csel', 'csinc', 'csinv', 'csneg')):
        return 'compare_condition'
    return 'integer_address_bit_work'


def owner_class(symbol, section):
    if section == '.plt' or 'Thunk_' in symbol:
        return 'PLT_or_range_thunk'
    if any(n in symbol for n in ('se_ptr', 'se_region')):
        return 'memory_translation_checks'
    if any(n in symbol for n in ('se_load', 'se_store', 'se_vload', 'se_vstore', 'se_scalar_load', 'se_scalar_store')):
        return 'guest_memory_access'
    if any(n in symbol for n in ('softfloat', 'f32_', 'f64_', 'se_fp_', 'se_mxcsr', 'se_x87', 'extF80', 'f128_',
                                '_to_f32', '_to_f64', 'se_minmaxss', 'se_divss', 'se_ucomis', 'se_comis')):
        return 'softfloat_SSE_x87'
    if symbol in ('se_lane', 'se_setlane') or 'se_simd' in symbol:
        return 'SIMD_lane_emulation'
    if any(n in symbol for n in ('se_szp', 'se_add', 'se_sub', 'se_logic', 'se_shift', 'se_cond', 'se_imul', 'se_mul',
                                'se_mask', 'se_incdec', 'se_rotate', 'se_carry', 'se_bsr', 'se_bsf')):
        return 'integer_flags'
    if any(n in symbol for n in ('se_step', 'se_shadow', 'se_memory_observe', 'se_instruction_observe', 'se_execution_', 'se_safepoint')):
        return 'instruction_boundary_observer_turn'
    if any(n in symbol for n in ('dispatch', 'se_body_bundle_', 'child_stop', 'child_try_original', 'se_return_host', 'se_call', 'se_ret', 'se_tail')):
        return 'dispatch_lookup_diagnostics'
    if symbol in ('se_reg', 'se_put'):
        return 'guest_register_access'
    if symbol.startswith(('se_f_', 'se_current_f_', 'se_body_entry_')):
        return 'guest_body_including_inlined_helpers'
    if symbol.startswith('OUTLINED_FUNCTION_'):
        return 'compiler_outlined_unknown_caller'
    return 'other_native'


def analyze(perf, elfs, decoder):
    samples, meta = samples64(Path(perf).read_bytes())
    indexes = {name: NativeIndex(p) for name, p in elfs.items()}
    counts, unresolved, dso_counts = Counter(), Counter(), Counter()
    cpu_counts, thread_counts = Counter(), Counter()
    try:
        for s in samples:
            m, period = s['mapping'], s['period']
            name = Path(m[3]).name if m else ('[kernel]' if s['mode'] == 1 else '[unmapped]')
            dso_counts[name] += period
            cpu_counts[s['cpu']] += period
            thread_counts[s['tid']] += period
            if name not in indexes:
                unresolved[name] += period
                continue
            e = indexes[name]
            pc = e.from_offset(s['pc']-m[0]+m[2])
            f = e.function(pc)
            symbol = f['name'] if f else '[no-sized-symbol]'
            section = next((n for n, lo, hi in e.exec_sections if lo <= pc < hi), None)
            if section is None:
                raise ValueError('sample outside executable section')
            mnemonic, operands, raw = e.instruction(pc, decoder)
            # Keep raw instructions private. Public evidence may retain offsets and mnemonic classes.
            counts[(name, pc, symbol, section, mnemonic, operands, raw)] += period
        rows = [dict(dso=d, pc=hex(pc), symbol=symbol, section=section,
                     mnemonic=mnemonic, operands=operands, instruction_hex=raw,
                     owner=owner_class(symbol, section), opcode_class=opcode_class(mnemonic, operands),
                     period=period, percent=100*period/meta['period_sum'])
                for (d, pc, symbol, section, mnemonic, operands, raw), period in counts.most_common()]
        def aggregate(keys):
            c = Counter()
            for r in rows:
                c[tuple(r[k] for k in keys)] += r['period']
            return [dict(zip(keys, key), period=p, percent=100*p/meta['period_sum'])
                    for key, p in c.most_common()]
        resolved = sum(r['period'] for r in rows)
        assert resolved+sum(unresolved.values()) == meta['period_sum']
        return dict(perf_sha256=sha(perf), **meta, resolved_period=resolved,
                    resolved_percent=100*resolved/meta['period_sum'],
                    dso_periods=dict(dso_counts), cpu_periods=dict(cpu_counts),
                    thread_periods=dict(thread_counts), outside_requested_elfs=dict(unresolved),
                    elf_sha256={n: sha(p) for n, p in elfs.items()},
                    owners=aggregate(('owner',)), opcodes=aggregate(('opcode_class',)),
                    patterns=aggregate(('owner', 'opcode_class')),
                    symbols=aggregate(('dso', 'symbol', 'owner')),
                    rows=rows, scope='Exact leaf PC periods only. No callers, instruction latency, '
                    'retired counts, elapsed-time attribution, Android speedup or FPS inferred.')
    finally:
        for e in indexes.values():
            e.close()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--perf', type=Path, required=True)
    p.add_argument('--elf', action='append', required=True, help='mapped basename=exact retained ELF')
    p.add_argument('--elf-sha256', action='append', required=True, help='mapped basename=expected retained SHA256')
    p.add_argument('--output', type=Path, required=True)
    a = p.parse_args()
    # Capstone is a read-only decoder; independently verify top PCs with llvm-objdump.
    import capstone
    decoder = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_LITTLE_ENDIAN)
    elfs = dict(arg.split('=', 1) for arg in a.elf)
    expected = dict(arg.split('=', 1) for arg in a.elf_sha256)
    if len(elfs) != len(a.elf) or set(elfs) != set(expected):
        p.error('one unique expected hash per mapped ELF required')
    for name, path in elfs.items():
        if sha(path) != expected[name]:
            p.error('retained ELF hash mismatch: '+name)
    r = analyze(a.perf, elfs, decoder)
    a.output.write_text(json.dumps(r, indent=2)+'\n')
    print(json.dumps({k: r[k] for k in ('sample_count', 'period_sum', 'resolved_percent')}))


if __name__ == '__main__':
    main()
