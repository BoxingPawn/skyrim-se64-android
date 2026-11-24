#!/usr/bin/env python3
"""Summarize one simpleperf *self* CPU-clock CSV; never infer elapsed load time.

Produce the CSV with: simpleperf report -i profile.data --csv --sort dso,symbol
    -n --print-event-count --percent-limit 0 > report.csv
The input and raw perf.data can contain private paths/stack bytes. Keep them
private; output retains basenames and native symbols/original guest addresses.
No device access, game bytes, disassembly or default runtime changes.
"""
import argparse
from collections import Counter
import csv
import io
import json
from pathlib import Path
import re

GUEST = re.compile(r'^(?:se_f_|se_body_entry_body_|se_body_(?:entry|root)_)([0-9a-fA-F]{9,16})(?:\b|_)')


def category(dso, symbol):
    """Exclusive *native self* buckets; inlined helper cost stays with its body."""
    dso, low = Path(dso).name.lower(), symbol.lower()
    if any(x in dso for x in ('d3d11', 'dxgi', 'adreno', 'vulkan', 'gsl', 'egl', 'gles')):
        return 'graphics'
    if any(x in low for x in ('inflate', 'deflate', 'lz4', 'zstd', 'uncompress')) or 'libz.so' == dso:
        return 'native_decompression'
    if any(x in dso for x in ('aaudio', 'xaudio', 'opensles', 'audioclient', 'original_reverb')) or any(x in low for x in ('se_audio', 'se_xaudio', 'se_native_audio')):
        return 'audio'
    if GUEST.match(symbol):
        return 'guest_body_including_inlined_helpers'
    if low in ('getenv', '__getenv'):
        return 'runtime_environment_lookup'
    if any(x in low for x in ('se_instruction_observe', 'se_shadow_platform')):
        return 'runtime_observer_hooks'
    if any(x in low for x in ('se_ptr', 'se_load', 'se_store', 'se_vload', 'se_vstore', 'se_scalar_load', 'se_scalar_store', 'se_region')):
        return 'runtime_guest_memory'
    if any(x in low for x in ('se_body_bundle_', 'child_eh_dispatch', 'child_try_original_body', 'se_crt_callback')) or low in ('dispatch', 'dispatch_impl'):
        return 'runtime_dispatch_bundle'
    if any(x in low for x in ('se_execution_', 'se_safepoint', 'se_step', 'se_turn_')):
        return 'runtime_safepoint_turn'
    if any(x in low for x in ('se_file', 'child_file', 'se_folder', 'se_directory', 'se_find_', 'original_file')) or low in ('read', 'pread', 'pread64', 'readv', 'open', 'openat', 'close', 'fstat', 'fstatat', 'lseek', 'readdir', 'getdents64', '__read_chk'):
        return 'file_io_and_path_cpu'
    if any(x in low for x in ('pthread_mutex', 'pthread_cond', 'futex', 'nanosleep', 'se_ct_')):
        return 'native_sync_cpu'
    if 'linker' in dso or any(x in low for x in ('__tls_get_addr', 'tlsdesc', 'dlsym', 'dlopen', 'gnu_hash')):
        return 'dynamic_linker_tls'
    if dso == '[unknown]' or symbol == '[unknown]' or symbol.startswith('0x'):
        return 'unresolved'
    return 'other_native_cpu'


def parse(text):
    lines = text.splitlines()
    events = [x for x in lines if x.startswith('Event:')]
    totals = [int(x.split(':', 1)[1].strip()) for x in lines if x.startswith('Event count:')]
    if len(events) != 1 or not re.match(r'^Event: cpu-clock:u \(', events[0]) or len(totals) != 1 or totals[0] <= 0:
        raise ValueError('exactly one positive CPU-clock event total required')
    start = next((i for i, x in enumerate(lines) if x.startswith('Overhead,')), None)
    if start is None:
        raise ValueError('self-only CSV header required (children reports are overlapping)')
    reader = csv.DictReader(io.StringIO('\n'.join(lines[start:])))
    required = {'Overhead', 'Sample', 'EventCount', 'Shared Object', 'Symbol'}
    if set(reader.fieldnames or ()) != required:
        raise ValueError('unexpected CSV columns; require dso,symbol self report')
    rows = []
    for item in reader:
        if None in item or any(item[k] is None for k in required):
            raise ValueError('malformed CSV row')
        period, samples = int(item['EventCount']), int(item['Sample'])
        if period < 0 or samples < 0 or not re.fullmatch(r'\d+(?:\.\d+)?%', item['Overhead']):
            raise ValueError('invalid event/sample/percentage row')
        symbol, dso = item['Symbol'], Path(item['Shared Object']).name
        m = GUEST.match(symbol)
        rows.append(dict(dso=dso, symbol=symbol, period_ns=period, samples=samples,
                         category=category(dso, symbol), guest_address=hex(int(m[1], 16)) if m else None))
    if sum(x['period_ns'] for x in rows) != totals[0]:
        raise ValueError('self periods do not equal event total; filtered/incomplete report')
    samples = [int(x.split(':', 1)[1].strip()) for x in lines if x.startswith('Samples:')]
    if len(samples) != 1 or sum(x['samples'] for x in rows) != samples[0]:
        raise ValueError('sample count does not match complete self report')
    return totals[0], rows


def summarize(text, top=20):
    total, rows = parse(text)
    rows.sort(key=lambda x: (-x['period_ns'], x['dso'], x['symbol']))
    buckets = Counter()
    guests = Counter()
    for row in rows:
        row['cpu_percent'] = row['period_ns'] * 100 / total
        buckets[row['category']] += row['period_ns']
        if row['guest_address']:
            guests[row['guest_address']] += row['period_ns']
    return dict(event='cpu-clock:u', sampled_cpu_ns=total,
                samples=sum(x['samples'] for x in rows), symbols=len(rows),
                categories=[dict(category=k, period_ns=n, cpu_percent=n * 100 / total)
                            for k, n in buckets.most_common()], top_native=rows[:top],
                top_guest=[dict(address=k, period_ns=n, cpu_percent=n * 100 / total)
                           for k, n in guests.most_common(top)],
                limitations=[
                    'CPU-clock sampled periods are user CPU estimates, not loading wall time or disk wait.',
                    'A guest body includes its inlined helpers and any original guest decompression.',
                    'Native synchronization self CPU does not identify the lock/caller or off-CPU wait.',
                    'Bucket labels are symbol/module heuristics; native symbols are retained for review.',
                    'A generated wrapper address is an entry target, not automatically a pdata function root.'
                ])


def guest_inclusive(text, total, top=20):
    """Rank guest symbol call chains; their costs overlap and MUST NOT be summed."""
    lines = text.splitlines()
    if [int(x.split(':', 1)[1]) for x in lines if x.startswith('Event count:')] != [total]:
        raise ValueError('children report total differs from self report')
    events = [x for x in lines if x.startswith('Event:')]
    if len(events) != 1 or not re.match(r'^Event: cpu-clock:u \(', events[0]):
        raise ValueError('children report event differs')
    i = next((i for i, x in enumerate(lines) if x.startswith('Children,Self,')), None)
    if i is None:
        raise ValueError('children CSV header required')
    reader = csv.DictReader(lines[i:])
    if set(reader.fieldnames or ()) != {'Children', 'Self', 'Sample', 'AccEventCount', 'SelfEventCount', 'Shared Object', 'Symbol'}:
        raise ValueError('unexpected children CSV columns')
    rows, self_total = [], 0
    for r in reader:
        if None in r or any(v is None for v in r.values()):
            raise ValueError('malformed children CSV row')
        acc, own = int(r['AccEventCount']), int(r['SelfEventCount'])
        if own < 0 or acc < own:
            raise ValueError('invalid inclusive/self event counts')
        self_total += own
        m = GUEST.match(r['Symbol'])
        if m:
            rows.append(dict(address=hex(int(m[1], 16)), dso=Path(r['Shared Object']).name,
                             symbol=r['Symbol'], inclusive_cpu_percent=acc * 100 / total,
                             self_cpu_percent=own * 100 / total))
    if self_total != total:
        raise ValueError('children report omits self periods')
    return sorted(rows, key=lambda r: -r['inclusive_cpu_percent'])[:top]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('csv', type=Path)
    p.add_argument('--output', required=True, type=Path)
    p.add_argument('--top', type=int, default=20)
    p.add_argument('--children-csv', type=Path, help='optional full matching --children CSV; ranks overlap')
    a = p.parse_args()
    if not 1 <= a.top <= 100:
        p.error('--top must be 1..100')
    result = summarize(a.csv.read_text(), a.top)
    if a.children_csv:
        result['top_guest_inclusive'] = guest_inclusive(a.children_csv.read_text(), result['sampled_cpu_ns'], a.top)
        result['limitations'].append('Inclusive guest rows overlap through nested calls/wrappers; never sum them.')
    a.output.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({k: result[k] for k in ('samples', 'symbols', 'sampled_cpu_ns', 'categories')}))


if __name__ == '__main__':
    main()
