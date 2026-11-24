"""Independent loading I/O equivalence: preserve handle lifetimes, allow interleaving.

Payload verification stays in check_read_trace. This adds handle/open identity and
ordered seek/read events; numeric handles and global cross-handle order are not
identities. A deadline without a matched guest stop prevents equivalence.
"""
from collections import Counter
import hashlib
import json
from pathlib import PureWindowsPath
import re
from check_read_trace import check


def normalize_file_log(raw):
    markers = list(re.finditer(r'original_file_(?:call |result |path path=|seek )', raw))
    rows = []
    def one_field(chunk, name, required=False):
        pattern = r'\b'+name+r'=(native-read-[0-9]+\.bin)' if name == 'capture' else r'\b'+name+r'=(0x[0-9a-fA-F]+|-?[0-9]+)'
        values = re.findall(pattern, chunk)
        if len(values) > 1:
            raise ValueError('duplicate provider field: '+name)
        if required and not values:
            raise ValueError('missing provider field: '+name)
        return ' '+name+'='+values[0] if values else ''
    for i, marker in enumerate(markers):
        chunk = raw[marker.start():markers[i+1].start() if i+1 < len(markers) else len(raw)]
        line = chunk.splitlines()[0]
        if line.startswith('original_file_path path='):
            rows.append(line)
            continue
        # Every core header is one fprintf. The following argument/payload
        # fields use separate calls; profiler records can be inserted without
        # even a separating space (e.g. operation=2prof_agg). Never retain that
        # suffix, or scan later unrelated imports for result/status fields.
        if line.startswith('original_file_call '):
            core = re.match(r'original_file_call operation=([0-9]+)', chunk)
            if not core:
                raise ValueError('invalid provider call header')
            line = core[0]
            for name in ['arg'+str(i) for i in range(7)]:
                line += one_field(chunk, name)
        elif line.startswith('original_file_result '):
            core = re.match(r'original_file_result operation=([0-9]+) result=(0x[0-9a-fA-F]+|[0-9]+)(?: LastError=([0-9]+))? status=(-?[0-9]+)', chunk)
            if not core:
                raise ValueError('invalid provider result header')
            line = core[0]
            if int(core[1]) == 2 and int(core[2], 0) and int(core[4]) == 0:
                # The capture terminates this provider record. Later imports
                # before the next file marker may also log bytes/result.
                captures = list(re.finditer(r'\bcapture=native-read-[0-9]+\.bin', chunk[core.end():]))
                if not captures:
                    raise ValueError('successful read has no capture')
                if len(captures) != 1:
                    raise ValueError('successful read has duplicate captures')
                capture = captures[0]
                payload = chunk[core.end():core.end()+capture.end()]
                line += one_field(payload, 'bytes', True)+one_field(payload, 'capture', True)
        else:
            core = re.match(r'original_file_seek handle=(0x[0-9a-fA-F]+) distance=(0x[0-9a-fA-F]+) method=([0-9]+) result=([0-9]+)(?: LastError=([0-9]+))? status=(-?[0-9]+)', chunk)
            if not core:
                raise ValueError('invalid provider seek header')
            line = core[0]
            for name in ('position', 'returned'):
                line += one_field(chunk[core.end():], name)
        rows.append(line)
    return '\n'.join(rows)+'\n'


class NormalizedRun:
    def __init__(self, run, trace):
        self.run, self.trace = run, trace
    def __truediv__(self, name):
        return self.trace if name == 'driver.log' else self.run/name
    def __str__(self):
        return str(self.run)


def audit(run, game_root):
    raw = (run/'driver.log').read_text()
    trace = run/'loading-file-trace.log'
    trace.write_text(normalize_file_log(raw))
    result = check(NormalizedRun(run, trace), game_root)
    captures = {row['capture']: row for row in result['reads']}
    actual_captures = {p.name for p in run.glob('native-read-*.bin')}
    if len(captures) != len(result['reads']) or set(captures) != actual_captures:
        raise ValueError('captured reads missing or duplicated in trace')
    result.update(lifetimes=handle_lifetimes(trace.read_text(), captures), raw_log_sha256=hashlib.sha256(raw.encode()).hexdigest())
    return result


def handle_lifetimes(trace, captures):
    active, lifetimes, call = {}, [], None
    root = PureWindowsPath('Z:/SE64/Game')
    for line in trace.splitlines():
        if line.startswith('original_file_call '):
            if call is not None:
                raise ValueError('unpaired file call')
            call = dict(re.findall(r'(operation|arg[0-9]+)=([^ ]+)', line))
        elif line.startswith('original_file_path path='):
            call['path'] = line.split('path=', 1)[1]
        elif line.startswith('original_file_seek '):
            fields = dict(re.findall(r'(handle|distance|method|result|status|position|returned)=([^ ]+)', line))
            if int(fields['status']):
                raise ValueError('unsupported seek')
            event = ['seek', int(fields['distance'], 0), int(fields['method']), int(fields['result'], 0)]
            if int(fields['result'], 0):
                event.append(int(fields['position'], 0))
            active[int(fields['handle'], 0)]['events'].append(event)
        elif line.startswith('original_file_result '):
            fields = dict(re.findall(r'(operation|result|status|bytes|capture)=([^ ]+)', line))
            if call is None or fields['operation'] != call['operation'] or int(fields['status']):
                raise ValueError('unpaired/unsupported file result')
            operation, value = int(fields['operation']), int(fields['result'], 0)
            if operation == 0 and value != 0xffffffffffffffff:
                if value in active:
                    raise ValueError('open reuses live handle')
                path = PureWindowsPath(call['path'])
                if not path.drive:
                    path = root/path
                path = path.relative_to(root)
                item = {'path': path.as_posix().casefold(), 'open_args': [int(call.get('arg'+str(i), '0'), 0) for i in (1,2,4,5)], 'events': [], 'closed': False}
                lifetimes.append(item)
                active[value] = item
            elif operation == 2:
                item = active[int(call['arg0'], 0)]
                if value:
                    read = captures[fields['capture']]
                    item['events'].append(['read', int(call['arg2'], 0)&0xffffffff, read['offset'], read['bytes'], read['sha256']])
                else:
                    item['events'].append(['read-failed', int(call['arg2'], 0)&0xffffffff])
            elif operation == 3 and value:
                item = active.pop(int(call['arg0'], 0))
                item['closed'] = True
            call = None
    return lifetimes


def sequence_counter(lifetimes):
    return Counter(json.dumps(item, sort_keys=True, separators=(',', ':')) for item in lifetimes)


def compare(a, b, *, same_terminal_stop=False):
    # Exact matching deliberately does NOT treat a shorter unfinished handle as
    # equal to a completed one, even if all its observed reads are a prefix.
    handles_equal = sequence_counter(a['lifetimes']) == sequence_counter(b['lifetimes'])
    def payloads(proof):
        return Counter((r['source'].casefold(), r['offset'], r['bytes'], r['sha256']) for r in proof['reads'])
    payload_equal = payloads(a) == payloads(b)
    unfinished = any(not row['closed'] for proof in (a,b) for row in proof['lifetimes'])
    incomplete = a.get('incomplete_final_call') is not None or b.get('incomplete_final_call') is not None
    return {'per_handle_sequences_equal': handles_equal, 'file_payload_multisets_equal': payload_equal,
            'unfinished_handles': unfinished, 'incomplete_final_call': incomplete,
            'same_terminal_stop': same_terminal_stop,
            'complete_equivalence': handles_equal and payload_equal and not incomplete and same_terminal_stop}


def loading_progress(a, b):
    """Compare verified reads at two checkpoints without claiming equivalence.

    Capture filenames are provider ordinals, not successful-read counts. Payload
    identity includes source, offset, size and hash; cross-handle order may vary.
    A subset does not establish future progress or a matching terminal state.
    """
    def identities(proof):
        return Counter((r['source'].casefold(), r['offset'], r['bytes'], r['sha256']) for r in proof['reads'])
    def checkpoint(proof):
        ordinals = []
        for row in proof['reads']:
            match = re.fullmatch(r'native-read-([0-9]+)\.bin', row['capture'])
            if not match:
                raise ValueError('invalid capture name')
            ordinals.append(int(match[1]))
        if len(set(ordinals)) != len(ordinals):
            raise ValueError('duplicate capture name')
        return {'successful_reads': len(ordinals), 'last_capture_ordinal': max(ordinals, default=None)}
    left, right = identities(a), identities(b)
    return {'a': checkpoint(a), 'b': checkpoint(b),
            'reads_only_in_a': sum((left-right).values()),
            'reads_only_in_b': sum((right-left).values()),
            'a_is_payload_subset_of_b': not bool(left-right),
            'terminal_or_cpu_equivalence_claimed': False}
