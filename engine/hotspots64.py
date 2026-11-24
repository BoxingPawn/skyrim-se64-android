#!/usr/bin/env python3
"""Top guest-function hotspots from an old-format SE64 run (turn_hot + driver symtab).

prof_symbolize.py resolves the old sampler's unnamed off_XXXX buckets against the
unstripped driver .symtab; this tool takes the resolved guest bodies (se_f_<target>),
lifts each address from the ORIGINAL PE with lift.py Function to get the guest size
and instruction mix, classifies the loop kind (memcpy/memset/strlen-like, hashing,
string compare, allocator, FP math, switch dispatch) and writes a markdown table
plus machine-readable JSON with the recommended codegen change.

Evidence only; reads the original executable, never writes game bytes anywhere.
"""
import argparse
import json
import re
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from prof_symbolize import Elf, parse_old, resolve_old  # noqa: E402

BYTEY = re.compile(r'^(mov|cmp|test|add|sub|xor|and|or).*\b(al|bl|cl|dl|sil|dil|r\d+b|ah|bh|ch|dh)\b')
STRING_OPS = ('movsb', 'stosb', 'movsd', 'stosd', 'movsq', 'stosq', 'movsw', 'stosw', 'lodsb', 'scasb', 'lodsd', 'scasd')
FP = re.compile(r'(ss|sd|ps|pd)$')


def strip_suffix(name):
    return name[5:].split('_after_prefix')[0]


def classify(mix, n_ins, calls, span):
    """Best-effort loop-kind classification from the instruction mix."""
    rep = sum(v for k, v in mix.items() if k.startswith('rep '))
    jcc = sum(v for k, v in mix.items() if k.startswith('j'))
    cmp_ = mix.get('cmp', 0) + mix.get('test', 0)
    byteish = sum(v for k, v in mix.items() if k in ('mov', 'movzx', 'cmp', 'test') and v)
    shifts = sum(v for k, v in mix.items() if k in ('shr', 'shl', 'sar', 'ror', 'rol'))
    imul = mix.get('imul', 0) + mix.get('mul', 0)
    fp = sum(v for k, v in mix.items() if FP.search(k))
    div_mod = mix.get('div', 0) + mix.get('idiv', 0)
    if rep / max(1, n_ins) > 0.3:
        return 'rep movs/stos bulk copy/fill (memcpy/memset-like)'
    if jcc + cmp_ > n_ins * 0.55 and shifts < n_ins * 0.2 and span <= 0x400:
        return 'tight byte/word compare loop (strlen/strcmp/hash probe-like)'
    if imul + shifts > n_ins * 0.35 and fp < n_ins * 0.05:
        return 'integer multiply/shift heavy (hashing/checksum/scramble)'
    if div_mod and div_mod > n_ins * 0.05:
        return 'integer division/modulo loop'
    if fp > n_ins * 0.4:
        return 'scalar float math'
    if len(calls) > 12:
        return 'call-heavy dispatcher (many small guest callees)'
    if n_ins > 400 and jcc > n_ins * 0.3:
        return 'large multi-branch decision code (switch/parse)'
    if byteish > n_ins * 0.5:
        return 'byte-shuffling data movement'
    return 'general integer code'


def recommend(kind, mix, n_ins, calls):
    rep = sum(v for k, v in mix.items() if k.startswith('rep '))
    jcc = sum(v for k, v in mix.items() if k.startswith('j'))
    out = []
    if 'memcpy/memset-like' in kind or rep:
        out.append('recognize rep movs/stos and small copy loops and emit a host memcpy/memset call (direct calls) instead of per-byte guest turns')
    if 'compare loop' in kind or jcc > n_ins * 0.45:
        out.append('flag liveness: skip recomputing full x86 flags between a cmp/test and its jcc, and cache the operand pair in locals inside the loop')
    if 'hashing' in kind:
        out.append('register caching of the rolling state plus direct memory for the byte loads; consider a word-at-a-time variant only if the oracle proves equality')
    if 'division' in kind:
        out.append('route to a helper (div already exists) but avoid full-state round trip per guest div')
    if 'call-heavy' in kind or len(calls) > 8:
        out.append('direct calls: known direct guest callees should become native calls into the callee body, not registry lookups')
    if not out:
        out.append('direct memory (guest regions -> host pointers for the turn) and register caching of hot SeCpu fields would cut per-instruction overhead')
    out.append('self time is dominated by per-instruction bookkeeping (rip store, error checks, bounds-checked loads/stores), so any of direct memory / register caching helps before instruction-count tricks')
    return '; '.join(out[:3])


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('run', help='run directory containing driver.log')
    ap.add_argument('--driver', required=True, help='driver ELF built for THAT run (unstripped .symtab)')
    ap.add_argument('--image', required=True, help='original AMD64 PE32+ (read-only)')
    ap.add_argument('--top', type=int, default=40)
    ap.add_argument('--md', default=None)
    ap.add_argument('--json', default=None)
    args = ap.parse_args()

    from pe64 import Image
    from lift import Function, Unsupported
    image = Image(args.image)
    bounds = {lo: hi for lo, hi, _ in image.unwind_ranges()}
    driver_elf = Elf(args.driver)
    log = (Path(args.run) / 'driver.log').read_text(errors='replace').splitlines()
    hot, merged, turn, bodies, requests, torn = parse_old(log)
    final, resolved = resolve_old(merged, driver_elf)
    guest = {k: v for k, v in final.items() if k.startswith('se_f_')}
    runtime = {k: v for k, v in final.items() if not k.startswith('se_f_')}
    total = sum(final.values())
    gtotal = sum(guest.values())

    rows = []
    for label, n in sorted(guest.items(), key=lambda kv: -kv[1])[:args.top]:
        addr = int(strip_suffix(label), 16)
        end = bounds.get(addr)
        span = (end - addr) if end else 0
        mix = Counter()
        calls = set()
        method = 'lift.py Function (CFG)'
        try:
            fn = Function(image, addr, end, max_instructions=2048, max_span=max(0x4000, span or 0x4000),
                          allow_calls=True, allow_indirect_calls=True, allow_untranslated=True)
            for ins in fn.instructions.values():
                mix[ins.mnemonic] += 1
            calls = fn.calls
            n_ins = len(fn.instructions)
        except Unsupported as e:
            method = 'linear capstone fallback (%s)' % e
            pc = addr
            while pc < (end or addr + 0x1000) and len(mix) < 4000:
                try:
                    ins = image.decode(pc)
                except ValueError:
                    break
                mix[ins.mnemonic] += 1
                if ins.mnemonic == 'call' and ins.operands and ins.operands[0].type == 2:
                    calls.add(ins.operands[0].imm)
                pc += ins.size
            n_ins = sum(mix.values())
        kind = classify(mix, n_ins, calls, span)
        rows.append({
            'guest': hex(addr), 'samples': n, 'self_pct_of_lifted': round(100.0 * n / max(1, gtotal), 2),
            'self_pct_of_all': round(100.0 * n / max(1, total), 2),
            'guest_size_bytes': span, 'instructions_decoded': n_ins, 'lift_method': method,
            'top_mix': mix.most_common(8), 'guest_calls': len(calls), 'kind': kind,
            'recommendation': recommend(kind, mix, n_ins, calls),
        })

    out = []
    w = out.append
    w('# SE64 guest hotspots — %s' % Path(args.run).name)
    w('')
    w('Old-format sampler (turn_hot, cumulative; the run was still appending at analysis time).')
    w('Samples total=%d, driver-symtab-resolved=%d, attributed to lifted guest code=%d (%.1f%% of samples).'
      % (total, resolved, gtotal, 100.0 * gtotal / max(1, total)))
    w('clock_nanosleep (%d samples) is the known old-sampler artifact: it keeps blaming the last turn holder; ignore it.' % runtime.get('clock_nanosleep', 0))
    w('')
    w('## Top %d guest functions by self time' % len(rows))
    w('')
    w('| # | guest addr | samples | %lifted | %all | guest size | decoded ins | kind |')
    w('|---|-----------|---------|---------|------|-----------|-------------|------|')
    for i, r in enumerate(rows, 1):
        w('| %d | %s | %d | %.1f | %.1f | %s | %d | %s |' % (
            i, r['guest'], r['samples'], r['self_pct_of_lifted'], r['self_pct_of_all'],
            r['guest_size_bytes'] or '?', r['instructions_decoded'], r['kind']))
    w('')
    w('## Per-function detail')
    for i, r in enumerate(rows, 1):
        w('')
        w('### %d. %s — %d samples (%.1f%% of lifted, %.1f%% of all)' % (
            i, r['guest'], r['samples'], r['self_pct_of_lifted'], r['self_pct_of_all']))
        w('- guest size: %s bytes; decoded %d instructions via %s' % (r['guest_size_bytes'] or '?', r['instructions_decoded'], r['lift_method']))
        w('- instruction mix (top): %s' % ', '.join('%s=%d' % kv for kv in r['top_mix']))
        w('- direct guest callees: %d; classification: %s' % (r['guest_calls'], r['kind']))
        w('- codegen change that would help most: %s' % r['recommendation'])
    w('')
    w('## Runtime (non-guest) hotspots, for context')
    w('')
    w('| label | samples | %all |')
    w('|-------|---------|------|')
    for label, n in sorted(runtime.items(), key=lambda kv: -kv[1])[:25]:
        w('| %s | %d | %.1f |' % (label, n, 100.0 * n / max(1, total)))
    w('')
    w('## Ambiguous low offsets (candidate attribution only)')
    w('')
    w('off_XXXX below 0x10000 may belong to driver early text OR to body DSOs (their text also starts low);')
    w('the old sampler recorded no module identity, so these are driver-symtab CANDIDATES, not attributions.')
    w('')
    w('| bucket | samples | %all | driver symtab candidate |')
    w('|--------|---------|------|-------------------------|')
    for label, n in sorted(runtime.items(), key=lambda kv: -kv[1]):
        if not label.startswith('off_'):
            continue
        off = int(label[4:], 16)
        cand = driver_elf.inside(off) or driver_elf.lookup(off) or '?'
        if cand and not (cand.startswith('se_') or cand.startswith('child_')):
            # zero-size markers like __abi_tag are not real text candidates; the bucket
            # is far more likely body-DSO internals (their text also starts near 0x1000)
            cand = '?'
        w('| %s | %d | %.1f | %s |' % (label, n, 100.0 * n / max(1, total), cand))
    w('')
    w('Old-format limits: no per-thread held/idle split for turn_hot, off_XXXX below 0x10000 stayed')
    w('unattributed (driver early text vs body DSOs is ambiguous without module identity), and')
    w('turn_hot_callers was mostly `?`. The merged SE64_TURN_PROFILE=2 sampler fixes all three.')

    md = '\n'.join(out) + '\n'
    if args.md:
        Path(args.md).write_text(md)
    else:
        sys.stdout.write(md)
    if args.json:
        Path(args.json).write_text(json.dumps({
            'run': str(args.run), 'samples_total': total, 'resolved_off_buckets': resolved,
            'lifted_samples': gtotal, 'torn_turn_hot_lines': torn,
            'guest_top': rows,
            'runtime_top': sorted(runtime.items(), key=lambda kv: -kv[1])[:25],
        }, indent=2) + '\n')


if __name__ == '__main__':
    main()
