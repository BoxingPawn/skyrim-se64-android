#!/usr/bin/env python3
"""Strict, read-only TES5 NAVM/NVNM audit; never invokes or changes guest state.

NVNM v12 layout: xEdit Core/wbDefinitionsTES5.pas (wbNVNM). Runtime layout
hints: CommonLibSSE-NG BSNavmesh/NavMesh. Runtime changes are reported, not
silently classified as corruption. CLI geometry output is PRIVATE game data.
"""
import argparse
import hashlib
import json
import math
import mmap
from pathlib import Path
import struct
import zlib

MAX_ITEMS = 1_000_000


class Cursor:
    def __init__(self, data):
        self.data, self.pos = data, 0

    def take(self, n):
        if n < 0 or n > len(self.data) - self.pos:
            raise ValueError('truncated NAVM field')
        result = self.data[self.pos:self.pos+n]
        self.pos += n
        return result

    def unpack(self, fmt):
        return struct.unpack(fmt, self.take(struct.calcsize(fmt)))

    def array(self, stride):
        n, = self.unpack('<I')
        if n > MAX_ITEMS:
            raise ValueError('NAVM count outside audit limit')
        return n, self.take(n*stride)


def strict_inflate(raw):
    if len(raw) < 4:
        raise ValueError('missing compressed size')
    expected, = struct.unpack_from('<I', raw)
    # Bound decompression even for malformed private fixtures.
    if expected > 128*1024*1024:
        raise ValueError('compressed record outside audit limit')
    d = zlib.decompressobj()
    result = d.decompress(raw[4:], expected+1)
    if (len(result) != expected or not d.eof or d.unused_data or
            d.unconsumed_tail):
        raise ValueError('compressed record length/termination mismatch')
    return result


def plugin_records(path):
    """Yield record metadata/payload with exact offsets and enclosing CELL group."""
    with Path(path).open('rb') as stream:
        with mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
            def walk(begin, end, parents=(), depth=0):
                if depth > 64:
                    raise ValueError('plugin group depth exceeds audit limit')
                at = begin
                while at < end:
                    if end-at < 24:
                        raise ValueError('truncated plugin header')
                    kind, n, flags, form = struct.unpack_from('<4sIII', data, at)
                    if kind == b'GRUP':
                        label, group_type = struct.unpack_from('<Ii', data, at+8)
                        if n < 24 or n > end-at:
                            raise ValueError('invalid plugin group extent')
                        yield from walk(at+24, at+n, parents+((group_type, label),), depth+1)
                        at += n
                        continue
                    if n > end-at-24:
                        raise ValueError('record exceeds parent group')
                    raw = data[at+24:at+24+n]
                    payload = strict_inflate(raw) if flags & 0x40000 else raw
                    yield {'kind': kind.decode('ascii'), 'form': form, 'flags': flags,
                           'offset': at, 'stored_bytes': n, 'payload_bytes': len(payload),
                           'stored_sha256': hashlib.sha256(raw).hexdigest(),
                           'payload_sha256': hashlib.sha256(payload).hexdigest(),
                           'cell': next((label for gt,label in reversed(parents) if gt == 6), None),
                           'groups': parents, 'payload': payload}
                    at += n+24
            yield from walk(0, len(data))


def subrecords(data):
    c = Cursor(data)
    extended = None
    while c.pos < len(data):
        kind, n = c.unpack('<4sH')
        if kind == b'XXXX':
            if n != 4 or extended is not None:
                raise ValueError('invalid extended subrecord marker')
            extended, = c.unpack('<I')
            continue
        n = extended if extended is not None else n
        extended = None
        yield kind, c.take(n)
    if extended is not None:
        raise ValueError('unterminated extended subrecord')


def decode_nvnm(data):
    c = Cursor(data)
    version, crc, world, parent = c.unpack('<4I')
    if version != 12:
        raise ValueError('NVNM version outside declared v12 profile')
    arrays = {}
    for name, stride in [('vertices',12), ('triangles',16), ('edge_links',10),
                         ('door_links',10), ('cover_triangles',2)]:
        n, raw = c.array(stride)
        arrays[name] = {'count':n, 'stride':stride, 'raw_private':raw.hex(),
                        'sha256':hashlib.sha256(raw).hexdigest()}
    grid_start = c.pos
    divisor, = c.unpack('<I')
    if divisor > 1024:
        raise ValueError('NVNM grid divisor outside audit limit')
    grid_values = c.unpack('<8f')
    grid_cells = []
    for _ in range(divisor*divisor):
        n, raw = c.array(2)
        grid_cells.append(list(struct.unpack('<'+str(n)+'H', raw)))
    if c.pos != len(data):
        raise ValueError('unparsed NVNM trailing bytes')
    vertices = list(struct.iter_unpack('<3f', bytes.fromhex(arrays['vertices']['raw_private'])))
    triangles = list(struct.iter_unpack('<8H', bytes.fromhex(arrays['triangles']['raw_private'])))
    if any(not all(math.isfinite(x) for x in v) for v in vertices) or not all(map(math.isfinite,grid_values)):
        raise ValueError('nonfinite NAVM coordinates')
    edges = list(struct.iter_unpack('<IIH', bytes.fromhex(arrays['edge_links']['raw_private'])))
    doors = list(struct.iter_unpack('<HII', bytes.fromhex(arrays['door_links']['raw_private'])))
    for t in triangles:
        if any(v >= len(vertices) for v in t[:3]):
            raise ValueError('NAVM triangle vertex index outside vertices')
        for k in range(3):
            target = t[3+k]
            limit = len(edges) if t[6] & (1 << k) else len(triangles)
            if target != 0xffff and target >= limit:
                raise ValueError('NAVM edge index outside selected table')
    if any(t >= len(triangles) for t,crc,door in doors):
        raise ValueError('NAVM door triangle outside triangles')
    cover = list(struct.iter_unpack('<H',bytes.fromhex(arrays['cover_triangles']['raw_private'])))
    if any(t >= len(triangles) for t, in cover) or any(t >= len(triangles) for cell in grid_cells for t in cell):
        raise ValueError('NAVM cover/grid triangle outside triangles')
    return {'version':version, 'crc':crc, 'world':world, 'parent_raw':parent,
            'grid_yx':list(struct.unpack('<2h',struct.pack('<I',parent))) if world else None,
            'arrays':arrays, 'grid':{'divisor':divisor,'values':grid_values,
            'cells':grid_cells,'raw_private':data[grid_start:].hex()},
            'nvnm_bytes':len(data), 'nvnm_sha256':hashlib.sha256(data).hexdigest()}


def compare_mesh(source, live):
    """Compare storage without assuming dynamically cut arrays must be identical."""
    if not live.get('present'):
        return {'present':False, 'verdict':'not_observed_loaded; no_missing_geometry_claim'}
    result = {'present':True,'arrays':{}}
    for name in ('vertices','triangles','edge_links'):
        a,b = source['arrays'][name],live['arrays'][name]
        if not b.get('stable_header') or not b.get('stable_payload'):
            raise ValueError('unstable live array; no comparison admitted')
        original = bytes.fromhex(a['raw_private']); current = bytes.fromhex(b['raw_private'])
        if len(current) != b['count']*b['stride']:
            raise ValueError('live count/stride/payload mismatch')
        row = {'source_count':a['count'],'live_count':b['count'],
               'source_sha256':a['sha256'],'live_sha256':hashlib.sha256(current).hexdigest()}
        if name == 'vertices':
            row['original_prefix_exact'] = current[:len(original)] == original
            row['added_count'] = max(0,b['count']-a['count'])
            row['missing_original_count'] = max(0,a['count']-b['count'])
        elif name == 'triangles':
            old = list(struct.iter_unpack('<8H',original)); new = list(struct.iter_unpack('<8H',current))
            n = min(len(old),len(new))
            row['original_index_triples_exact'] = len(new)>=len(old) and all(old[i][:3] == new[i][:3] for i in range(n))
            row['field_difference_counts'] = [sum(old[i][k]!=new[i][k] for i in range(n)) for k in range(8)]
            row['added_count'] = max(0,len(new)-len(old));row['missing_original_count'] = max(0,len(old)-len(new))
            row['flag_changes'] = [{'triangle':i,'source':old[i][6],'live':new[i][6]} for i in range(n) if old[i][6]!=new[i][6]]
        else:
            old = list(struct.iter_unpack('<IIH',original));new = list(struct.iter_unpack('<IIHbB',current))
            row['normalized_live_links'] = [list(v[:3]) for v in new]
            row['source_links_retained_as_multiset'] = all(old.count(v)<=sum(q[:3]==v for q in new) for v in set(old))
        result['arrays'][name] = row
    return result


def scan(path, cells, forms):
    selected, cell_names, counts = [], {}, {'NAVM':0,'NAVM_compressed':0}
    for record in plugin_records(path):
        if record['kind'] == 'CELL':
            edids = [b.rstrip(b'\0').decode('utf-8','replace') for tag,b in subrecords(record['payload']) if tag==b'EDID']
            if edids and 'helgen' in edids[0].lower():
                cell_names[hex(record['form'])] = edids[0]
        if record['kind'] != 'NAVM':
            continue
        counts['NAVM']+=1
        counts['NAVM_compressed']+=bool(record['flags']&0x40000)
        if record['cell'] not in cells and record['form'] not in forms:
            continue
        payload = record.pop('payload')
        nvnm = [b for tag,b in subrecords(payload) if tag==b'NVNM']
        if len(nvnm)!=1:
            raise ValueError('NAVM must have one NVNM')
        selected.append({**record,'form':hex(record['form']),'cell':hex(record['cell']) if record['cell'] is not None else None,**decode_nvnm(nvnm[0])})
    return {'plugin':Path(path).name,'plugin_sha256':hashlib.file_digest(Path(path).open('rb'),'sha256').hexdigest(),
            'inspected':counts,'helgen_named_cells':cell_names,'meshes':selected}


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--esm',type=Path,required=True)
    p.add_argument('--cell',action='append',type=lambda s:int(s,0),default=[])
    p.add_argument('--form',action='append',type=lambda s:int(s,0),default=[])
    p.add_argument('--private-out',type=Path,required=True)
    a=p.parse_args();d=scan(a.esm,set(a.cell),set(a.form))
    a.private_out.write_text(json.dumps(d,indent=2)+'\n')
    print(json.dumps({'plugin_sha256':d['plugin_sha256'],'inspected':d['inspected'],'helgen_named_cells':d['helgen_named_cells'],
          'meshes':[{'form':m['form'],'cell':m['cell'],'counts':{k:v['count'] for k,v in m['arrays'].items()}} for m in d['meshes']]}))

if __name__=='__main__':
    main()
