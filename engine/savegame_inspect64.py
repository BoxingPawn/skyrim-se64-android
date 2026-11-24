#!/usr/bin/env python3
"""Read-only structural audit of Skyrim SE .ess files, independent of the guest.

Format reference: Mark Fairchild's Apache-2.0 FallrimTools, commit
61bb57d895f023617cb55045a4907849fd1ff566, resaver/ess/{Header,ESS,
PluginInfo,FileLocationTable,ChangeForm,ChangeFormACHR,ChangeFormInitialData,
RefID}.java. https://github.com/mdfairch/FallrimTools/tree/61bb57d895f023617cb55045a4907849fd1ff566
This separately written reader does not import or execute their code. It checks
record framing, not the semantics of opaque Papyrus/actor/other record payloads.
Passing this audit does not attest that the original game successfully loaded.
No game/save bytes belong in the source repository.
"""
from __future__ import annotations

import argparse
import ctypes
import ctypes.util
import hashlib
import json
import math
from pathlib import Path
import struct
import zlib

MAGIC = b'TESV_SAVEGAME'
MAX_BYTES = 512 * 1024 * 1024


class SaveFormatError(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise SaveFormatError(message)


class Reader:
    def __init__(self, data, start=0, end=None):
        self.data = data
        self.pos = start
        self.end = len(data) if end is None else end
        require(0 <= self.pos <= self.end <= len(data), 'invalid section bounds')

    def take(self, length):
        require(0 <= length <= self.end - self.pos, f'truncated field at {self.pos:#x}, size {length}')
        result = self.data[self.pos:self.pos + length]
        self.pos += length
        return result

    def number(self, fmt):
        return struct.unpack('<' + fmt, self.take(struct.calcsize('<' + fmt)))[0]

    def text(self):
        # Bethesda WString is a byte string with a uint16 byte length.
        raw = self.take(self.number('H'))
        require(b'\0' not in raw, 'embedded NUL in header/plugin string')
        return raw.decode('utf-8', errors='replace')

    def done(self):
        require(self.pos == self.end, f'unconsumed section at {self.pos:#x}, end {self.end:#x}')


def lz4_block_decode(data, expected):
    """Bounded LZ4 block decoder; overlapping backreferences expand bytewise."""
    require(0 <= expected <= MAX_BYTES, 'LZ4 output exceeds audit bound')
    source = Reader(data)
    out = bytearray()

    def length(base):
        if base == 15:
            while True:
                extra = source.number('B')
                base += extra
                require(base <= expected, 'LZ4 length exceeds declared output')
                if extra != 255:
                    break
        return base

    while source.pos < source.end:
        token = source.number('B')
        literal = length(token >> 4)
        require(literal <= expected - len(out), 'LZ4 literal output overflow')
        out.extend(source.take(literal))
        if source.pos == source.end:
            require((token & 15) == 0, 'LZ4 terminal literal sequence has match bits')
            break
        distance = source.number('H')
        require(0 < distance <= len(out), 'invalid LZ4 backreference')
        match = length(token & 15) + 4
        require(match <= expected - len(out), 'LZ4 match output overflow')
        # Chunked expansion retains overlap semantics, avoiding one Python
        # iteration per byte for long distances and large original saves.
        while match:
            count = min(match, distance)
            out.extend(out[-distance:][:count])
            match -= count
    require(len(out) == expected, 'LZ4 decompressed size mismatch')
    return bytes(out)


def native_lz4_decode(data, expected):
    library = ctypes.util.find_library('lz4')
    require(library is not None, 'native liblz4 unavailable for independent cross-decode')
    lib = ctypes.CDLL(library)
    decoder = lib.LZ4_decompress_safe
    decoder.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int)
    decoder.restype = ctypes.c_int
    source = ctypes.create_string_buffer(data)
    target = ctypes.create_string_buffer(expected)
    size = decoder(source, target, len(data), expected)
    require(size == expected, f'native liblz4 rejected block ({size}, expected {expected})')
    return target.raw[:size]


def inflate_exact(data, expected):
    require(0 <= expected <= MAX_BYTES, 'zlib output exceeds audit bound')
    decoder = zlib.decompressobj()
    result = decoder.decompress(data, expected + 1)
    require(len(result) == expected and decoder.eof and not decoder.unused_data
            and not decoder.unconsumed_tail, 'zlib framing/decompressed size mismatch')
    return result


def resolve_ref(raw, form_ids):
    require(len(raw) == 3, 'RefID must have three bytes')
    wire = int.from_bytes(raw, 'big')
    kind, value = wire >> 22, wire & 0x3fffff
    if kind == 0:
        if not value:
            return 0
        require(value <= len(form_ids), 'RefID index outside form-ID array')
        return form_ids[value - 1]
    require(kind != 3, 'reserved RefID kind')
    return value if kind == 1 else 0xff000000 | value


def inspect_bytes(data, *, cross_decode=False):
    require(0 < len(data) <= MAX_BYTES, 'save exceeds bounded audit profile')
    source = Reader(data)
    require(source.take(len(MAGIC)) == MAGIC, 'missing TESV_SAVEGAME magic')
    header_size = source.number('I')
    require(0 < header_size < 65536, 'invalid header size')
    h = Reader(source.take(header_size))
    version = h.number('I')
    require(version == 12, 'only Skyrim SE version12 is supported')
    header = dict(version=version, save_number=h.number('I'), player_name=h.text(),
                  player_level=h.number('I'), player_location=h.text(), game_date=h.text(),
                  player_race=h.text(), player_sex=h.number('H'), current_xp=h.number('f'),
                  needed_xp=h.number('f'), filetime=h.number('Q'))
    width, height, compression = h.number('I'), h.number('I'), h.number('H')
    h.done()
    require(math.isfinite(header['current_xp']) and math.isfinite(header['needed_xp']), 'nonfinite header XP')
    require(0 < width <= 16384 and 0 < height <= 16384 and width * height * 4 <= MAX_BYTES,
            'invalid screenshot dimensions')
    screenshot_offset = source.pos
    screenshot = source.take(width * height * 4)
    body_base = source.pos  # offsets refer to the logical uncompressed save.
    if compression:
        require(compression in (1, 2), 'unknown compression mode')
        plain_size, packed_size = source.number('I'), source.number('I')
        require(0 < plain_size <= MAX_BYTES and packed_size == source.end - source.pos,
                'compressed body size/trailing-byte mismatch')
        packed = source.take(packed_size)
        body = inflate_exact(packed, plain_size) if compression == 1 else lz4_block_decode(packed, plain_size)
        if cross_decode and compression == 2:
            require(native_lz4_decode(packed, plain_size) == body, 'independent native LZ4 output mismatch')
    else:
        body = source.take(source.end - source.pos)
        plain_size, packed_size = len(body), len(body)
    source.done()
    r = Reader(body)
    form_version = r.number('B')
    require(form_version >= 77, 'unsupported Skyrim SE form version')
    plugin_size = r.number('I')
    plugins = Reader(r.take(plugin_size))
    full = [plugins.text() for _ in range(plugins.number('B'))]
    light = [plugins.text() for _ in range(plugins.number('H'))] if form_version >= 78 else []
    plugins.done()
    require(full and full[0].casefold() == 'skyrim.esm', 'missing first Skyrim.esm plugin')
    table_values = [r.number('I') for _ in range(25)]
    names = ('form_ids', 'unknown3', 'global1', 'global2', 'changeforms', 'global3')
    offsets = {name: value - body_base for name, value in zip(names, table_values[:6])}
    order = ['global1', 'global2', 'changeforms', 'global3', 'form_ids', 'unknown3']
    require(offsets['global1'] == r.pos, 'global1 offset does not follow file-location table')
    require(all(0 <= offsets[name] <= len(body) for name in order), 'file-location offset outside body')
    require(all(offsets[a] <= offsets[b] for a, b in zip(order, order[1:])), 'file-location offsets out of order')
    counts = dict(global1=table_values[6], global2=table_values[7],
                  global3=table_values[8] + 1, changeforms=table_values[9])
    require(all(count <= len(body) for count in counts.values()), 'record count exceeds file bound')
    ids = Reader(body, offsets['form_ids'], offsets['unknown3'])
    id_count = ids.number('I')
    require(id_count <= (ids.end - ids.pos) // 4, 'truncated form-ID array')
    form_ids = [ids.number('I') for _ in range(id_count)]
    visited_count = ids.number('I')
    require(visited_count <= (ids.end - ids.pos) // 4, 'truncated visited-worldspace array')
    visited = [ids.number('I') for _ in range(visited_count)]
    ids.done()
    globals_summary = {}
    for name, next_name, low, high in [('global1', 'global2', 0, 100),
                                      ('global2', 'changeforms', 100, 1000),
                                      ('global3', 'form_ids', 1000, 1100)]:
        section = Reader(body, offsets[name], offsets[next_name])
        kinds = []
        for _ in range(counts[name]):
            kind, size = section.number('I'), section.number('I')
            require(low <= kind <= high, 'global-data type outside section range')
            section.take(size)
            kinds.append(kind)
        section.done()
        globals_summary[name] = kinds
    changes = Reader(body, offsets['changeforms'], offsets['global3'])
    player = None
    compressed_records = 0
    for _ in range(counts['changeforms']):
        ref_wire = changes.take(3)
        flags = changes.number('I')
        type_field, change_version = changes.number('B'), changes.number('B')
        width_code = type_field >> 6
        require(width_code < 3, 'reserved changeform length width')
        size_fmt = ('B', 'H', 'I')[width_code]
        length, unpacked = changes.number(size_fmt), changes.number(size_fmt)
        payload = changes.take(length)
        if unpacked:
            payload = inflate_exact(payload, unpacked)
            compressed_records += 1
        form_id = resolve_ref(ref_wire, form_ids)
        if form_id == 0x14:
            require(player is None, 'duplicate player changeform')
            require(type_field & 0x3f == 1, 'player reference has non-ACHR type')
            initial_type = 5 if ref_wire[0] >> 6 == 2 else 6 if flags & ((1 << 25) | (1 << 3)) else 4 if flags & 6 else 0
            player = dict(form_id='0x00000014', changeflags=f'0x{flags:08x}',
                          change_version=change_version, payload_bytes=len(payload), initial_type=initial_type)
            if initial_type:
                p = Reader(payload)
                cell = resolve_ref(p.take(3), form_ids)
                position = [p.number('f') for _ in range(3)]
                rotation = [p.number('f') for _ in range(3)]
                require(all(math.isfinite(x) for x in position + rotation), 'nonfinite saved player transform')
                player.update(parent_form_id=f'0x{cell:08x}', position=position, rotation=rotation)
    changes.done()
    require(player is not None, 'player ACHR changeform missing')
    # Unknown3 is intentionally opaque. Account for every remaining byte;
    # structural framing cannot establish Papyrus/gameplay semantic validity.
    unknown3 = body[offsets['unknown3']:]
    return dict(schema='se64-save-structure-v1', structurally_complete=True,
                original_save_load_verified=False, bytes=len(data), sha256=hashlib.sha256(data).hexdigest(),
                header=header, screenshot=dict(width=width, height=height, format='RGBA8',
                offset=screenshot_offset, bytes=len(screenshot), sha256=hashlib.sha256(screenshot).hexdigest()),
                compression=dict(mode=compression, name=('none', 'zlib', 'LZ4')[compression],
                packed_bytes=packed_size, unpacked_bytes=plain_size,
                python_native_lz4_equal=True if compression == 2 and cross_decode else None,
                body_sha256=hashlib.sha256(body).hexdigest()), form_version=form_version,
                plugins=dict(full=full, light=light), record_counts=counts,
                global_record_types=globals_summary, compressed_changeforms=compressed_records,
                form_id_count=id_count, visited_worldspaces=[f'0x{x:08x}' for x in visited],
                unknown3_bytes=len(unknown3), player=player,
                opaque_payload_semantics_verified=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('save', type=Path)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--cross-decode-lz4', action='store_true')
    args = parser.parse_args()
    from save_resume64 import read_stable
    data, status = read_stable(args.save, save=True)
    receipt = inspect_bytes(data, cross_decode=args.cross_decode_lz4)
    receipt.update(path=str(args.save.absolute()), source_mtime_ns=status.st_mtime_ns)
    text = json.dumps(receipt, indent=2, allow_nan=False) + '\n'
    if args.output:
        # O_EXCL protects existing reports, the save itself and any aliases,
        # including a target substituted between checking and opening it.
        with args.output.open('x') as report:
            report.write(text)
    print(text, end='')


if __name__ == '__main__':
    main()
