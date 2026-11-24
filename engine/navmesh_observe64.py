"""Passive NVNM-array capture with function-local bookkeeping.

The caller supplies guarded O_RDONLY guest-byte and original form-table readers;
no guest function is invoked. Never inline this loop into a form-table reader's
exec namespace: shadowing its bucket capacity corrupts subsequent observations.
Layout hints: CommonLibSSE-NG BSNavmesh + complete-object offset0x28. COL and
form identity are checked in captured bytes. Repeated reads remain racy and do
not constitute a coherent process snapshot or absence/unloaded proof.
Returned raw fields contain private game data and must stay outside Git.
"""
import hashlib
import struct


def capture_meshes(guest, lookup, rtti, forms, *, image_base=0x140000000,
                   max_items=100000):
    def read(address, size):
        value = guest(address, size)
        if len(value) != size:
            raise ValueError('short observer read')
        return value

    def u64(address):
        return struct.unpack('<Q', read(address,8))[0]

    def array(address, stride):
        header = read(address,24)
        pointer, capacity, _pad0, count, _pad1 = struct.unpack('<Q4I',header)
        if not 0 <= count <= capacity <= max_items:
            raise ValueError('live array count/capacity outside observer bounds')
        raw = read(pointer,count*stride) if count else b''
        again = read(pointer,count*stride) if count else b''
        return {'pointer':hex(pointer),'capacity':capacity,'count':count,
                'stride':stride,'stable_header':header==read(address,24),
                'stable_payload':raw==again,'raw_private':raw.hex(),
                'sha256':hashlib.sha256(raw).hexdigest()}

    rows = []
    for form in forms:
        address = lookup(form)
        row = {'form':hex(form),'present':bool(address)}
        rows.append(row)
        if not address:
            continue
        header = read(address,0x140)
        if struct.unpack_from('<I',header,0x14)[0] != form or header[0x1a] != 73:
            raise ValueError('NavMesh complete-object form/type identity mismatch')
        vtable = u64(address+0x28)
        locator = u64(vtable-8)
        signature, offset, _ctor, _td, _chd, self_rva = struct.unpack('<6I',read(locator,24))
        if signature != 1 or offset != 0x28 or locator != image_base+self_rva:
            raise ValueError('BSNavmesh COL/subobject identity mismatch')
        row.update(address=hex(address),rtti=rtti(address),header_private=header.hex(),
                   arrays={},counts={})
        for name, field, stride in [('vertices',0x38,12),('triangles',0x50,16),
                                    ('edge_links',0x68,12),('door_links',0x80,16),
                                    ('closed_doors',0x98,16),('cover',0xb0,8),
                                    ('obstacles',0xf8,8)]:
            captured = array(address+field,stride)
            row['arrays'][name] = captured
            row['counts'][name] = captured['count']
        row['grid_raw_private'] = read(address+0xc8,0x30).hex()
        divisor = struct.unpack('<I',read(address+0xc8,4))[0]
        if divisor > 128:
            raise ValueError('grid divisor outside observer profile')
        grid_data = u64(address+0xf0)
        grid_count = u64(grid_data-8) if grid_data else 0
        if grid_count != divisor*divisor:
            raise ValueError('grid SimpleArray allocation count mismatch')
        row['grid'] = {'divisor':divisor,'cells':[],'stable':True,
                       'simple_array_header_count':grid_count}
        for index in range(grid_count):
            cell = array(grid_data+index*24,2)
            row['grid']['cells'].append(list(struct.unpack('<'+str(cell['count'])+'H',bytes.fromhex(cell['raw_private']))))
            row['grid']['stable'] &= cell['stable_header'] and cell['stable_payload']
    return rows
