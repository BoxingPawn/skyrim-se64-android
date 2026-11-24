"""Verify passive TESFile record-header samples against an explicit source file.

The caller supplies the independently identified guest object address. Sampling
is non-atomic: a mismatch is reported, never interpreted as a guest defect.
Distinct matching cursors show observed record positions, not a completed load,
an instruction oracle, unique processing, or an unwound guest call stack.
No guest memory or original file is modified.
"""
from collections import Counter
from pathlib import Path
import argparse
import json
import mmap
import struct


def record_boundaries(source, requested):
    """Walk original TES4/GRUP framing without reading/decompressing payloads."""
    hits = set()
    groups = records = 0
    with Path(source).open('rb') as stream:
        size = stream.seek(0, 2)
        if not size:
            raise ValueError('empty plugin')
        with mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
            ends = [size]
            pos = 0
            while ends:
                if pos == ends[-1]:
                    ends.pop()
                    continue
                if pos + 24 > ends[-1]:
                    raise ValueError('truncated record header')
                kind, length = struct.unpack_from('<4sI', data, pos)
                group = kind == b'GRUP'
                end = pos + length if group else pos + 24 + length
                if end > ends[-1] or (group and length < 24):
                    raise ValueError('record/group extends outside enclosing range')
                if pos in requested:
                    hits.add(pos)
                if group:
                    groups += 1
                    ends.append(end)
                    pos += 24
                else:
                    records += 1
                    pos = end
    return hits, dict(records=records, groups=groups, source_bytes=size)


def verify_record_cursors(rows, source, object_address, parameter=0x300001ec0):
    source = Path(source)
    result = []
    requested = set()
    for row in rows:
        for snapshot in row.get('sample', {}).get('samples', []):
            for thread in snapshot.get('threads', []):
                if int(thread['parameter'], 16) == parameter:
                    for obj in thread.get('file_object_candidates', []):
                        if int(obj['address'], 16) == object_address:
                            try:
                                requested.add(int(obj['fields']['0x2a8'], 16))
                            except (KeyError, ValueError):
                                pass
    boundaries, framing = record_boundaries(source, requested)
    with source.open('rb') as stream:
        stream.seek(0, 2)
        source_size = stream.tell()
        for row in rows:
            observations = []
            malformed = 0
            sample = row.get('sample', {})
            for snapshot in sample.get('samples', []):
                for thread in snapshot.get('threads', []):
                    if int(thread['parameter'], 16) != parameter:
                        continue
                    for obj in thread.get('file_object_candidates', []):
                        if int(obj['address'], 16) != object_address:
                            continue
                        try:
                            fields = obj['fields']
                            words = [int(fields[hex(i)], 16) for i in range(0x284, 0x29c, 4)]
                            cursor = int(fields['0x2a8'], 16)
                            expected = struct.pack('<6I', *words)
                            if not 0 <= cursor <= 0xffffffff:
                                raise ValueError('TESFile DWORD cursor outside profile')
                        except (KeyError, ValueError, struct.error):
                            malformed += 1
                            continue
                        within_source = cursor + 24 <= source_size
                        stream.seek(cursor)
                        actual = stream.read(24) if within_source else b''
                        observations.append(dict(epoch=snapshot['epoch'], steps=thread['steps'],
                                                 cursor=cursor, type=expected[:4].decode('ascii', 'replace'),
                                                 header_equal=actual == expected,
                                                 record_boundary=cursor in boundaries,
                                                 source_bounds=within_source,
                                                 cpu_error=thread['cpu_error'],
                                                 finished=thread['finished'],
                                                 running_byte=thread.get('running_byte')))
            matches = [o for o in observations if o['header_equal'] and o['record_boundary']]
            cursors = Counter(o['cursor'] for o in matches)
            elapsed = observations[-1]['epoch'] - observations[0]['epoch'] if len(observations) > 1 else 0
            result.append(dict(slot=row['slot'], source_bytes=source_size,
                               object_address=hex(object_address), observations=observations,
                               observed_headers=len(observations), matching_headers=len(matches),
                               mismatching_headers=len(observations)-len(matches),
                               malformed_samples=malformed, unique_matching_cursors=len(cursors),
                               first=observations[0] if observations else None,
                               last=observations[-1] if observations else None,
                               sample_seconds=elapsed,
                               source_framing=framing,
                               status='observed' if matches else 'inconclusive',
                               sampling_error=sample.get('error'),
                               snapshot_non_atomic=True, load_completion_proved=False,
                               call_stack_unwound=False))
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--samples', type=Path, required=True)
    p.add_argument('--source', type=Path, required=True)
    p.add_argument('--object-address', type=lambda s: int(s, 0), required=True)
    p.add_argument('--output', type=Path, required=True)
    a = p.parse_args()
    result = verify_record_cursors(json.loads(a.samples.read_text()), a.source, a.object_address)
    a.output.write_text(json.dumps(result, indent=2)+'\n')
    for row in result:
        print(row['slot'], row['status'], 'matched='+str(row['matching_headers'])+'/'+str(row['observed_headers']),
              'distinct_cursors='+str(row['unique_matching_cursors']))


if __name__ == '__main__':
    main()
