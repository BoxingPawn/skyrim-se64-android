"""Opt-in middle-unwind link layout for large ARM64 C bundles.

Keep every input section. Moving .eh_frame and its search table between two text
sections keeps signed 32-bit native unwind offsets representable. This changes
native placement only; it does not change compilation or guest instructions.
"""
import argparse
import hashlib
import json
import mmap
from pathlib import Path
import re
import struct


def require(ok, why):
    if not ok:
        raise ValueError(why)


def sections(data):
    require(data[:6] == b'\x7fELF\x02\x01', 'expected ELF64 little endian')
    require(struct.unpack_from('<H', data, 18)[0] == 183, 'expected AArch64')
    off = struct.unpack_from('<Q', data, 40)[0]
    stride, count, strings = struct.unpack_from('<HHH', data, 58)
    require(stride == 64 and count > 0, 'section table')
    rows = [struct.unpack_from('<IIQQQQIIQQ', data, off+i*stride) for i in range(count)]
    names = rows[strings]
    result = {}
    for row in rows:
        start = names[4]+row[0]
        end = data.find(b'\0', start)
        require(end >= start, 'unterminated section name')
        result[data[start:end].decode()] = row
    return result


def object_text_bytes(path):
    with Path(path).open('rb') as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        return sum(row[5] for row in sections(data).values() if row[2] & 4)


def middle_script(objects):
    require(len({o['path'] for o in objects}) == len(objects), 'duplicate object')
    ordered = sorted(objects, key=lambda o: o['source'])
    sizes = [object_text_bytes(o['path']) for o in ordered]
    total = sum(sizes)
    require(total > 0, 'empty text')
    selected = []
    used = 0
    for obj, size in zip(ordered, sizes):
        if used >= total//2:
            break
        # Response files and linker scripts have different quoting grammars.
        # Fail closed for unusual paths rather than accidentally select inputs.
        require(re.fullmatch(r'[A-Za-z0-9_./-]+', obj['path']) is not None, 'unsafe linker input path')
        selected.append(obj)
        used += size
    require(0 < len(selected) < len(objects) and 0 < used < total, 'need two nonempty text groups')
    script = ('SECTIONS {\n .text.se64_low : {\n' + ''.join(
        '  '+o['path']+'(.text .text.*)\n' for o in selected) +
        ' }\n .eh_frame_hdr : { *(.eh_frame_hdr) }\n'
        ' .eh_frame : { KEEP(*(.eh_frame)) }\n}\nINSERT BEFORE .text;\n')
    return script, dict(text_input_bytes=total, low_input_text_bytes=used,
                        low_objects=len(selected), objects=len(objects))


def audit(path, repair_search_order=False):
    """Validate linked C zR/sdata4 FDEs and every binary-search-table entry.

    Other encodings stop explicitly. This is a static metadata check, not native
    exception/unwind execution or a guest-code correctness/performance oracle.
    """
    with Path(path).open('rb') as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        sec = sections(data)
        frame, hdr = sec['.eh_frame'], sec['.eh_frame_hdr']
        executable = [(r[3], r[3]+r[5]) for r in sec.values() if r[2] & 4]
        def uleb(pos, limit):
            value = shift = 0
            while pos < limit and shift < 64:
                byte = data[pos]; pos += 1
                value |= (byte & 127) << shift
                if byte < 128:
                    return value, pos
                shift += 7
            raise ValueError('unterminated LEB')
        pos, end = frame[4], frame[4]+frame[5]
        cies, fdes = {}, {}
        while pos < end:
            length = struct.unpack_from('<I', data, pos)[0]
            if not length:
                require(not any(data[pos:end]), 'nonzero unwind terminator tail')
                break
            require(length != 0xffffffff and length >= 8 and pos+4+length <= end, 'FDE length')
            limit = pos+4+length
            identity = struct.unpack_from('<I', data, pos+4)[0]
            if not identity:
                require(data[pos+8] == 1 and data[pos+9:pos+12] == b'zR\0', 'CIE version/augmentation profile')
                cursor = pos+12
                _, cursor = uleb(cursor, limit)  # code alignment
                _, cursor = uleb(cursor, limit)  # signed data alignment has the same byte termination
                _, cursor = uleb(cursor, limit)  # return register
                size, cursor = uleb(cursor, limit)
                require(size == 1 and cursor+size <= limit and data[cursor] == 0x1b, 'CIE pointer encoding profile')
                cies[pos] = 0x1b
            else:
                require(pos+4-identity in cies, 'FDE CIE pointer')
                pc = frame[3]+pos+8-frame[4]+struct.unpack_from('<i', data, pos+8)[0]
                size = struct.unpack_from('<i', data, pos+12)[0]
                require(size >= 0 and any(lo <= pc and pc+size <= hi for lo, hi in executable), 'FDE text range')
                fdes[frame[3]+pos-frame[4]] = pc
            pos = limit
        require(fdes and cies, 'missing native unwind records')
        start = hdr[4]
        require(data[start:start+4] == b'\x01\x1b\x03\x3b', 'unwind search header encoding')
        pointer = hdr[3]+4+struct.unpack_from('<i', data, start+4)[0]
        require(pointer == frame[3], 'unwind search frame pointer')
        count = struct.unpack_from('<I', data, start+8)[0]
        require(count == len(fdes) and 12+8*count == hdr[5], 'unwind search count/size')
        seen = set(); table = []
        for i in range(count):
            pc_offset, fde_offset = struct.unpack_from('<ii', data, start+12+8*i)
            pc, fde = pc_offset+hdr[3], fde_offset+hdr[3]
            require(fde not in seen and fdes.get(fde) == pc, 'unwind search entry')
            seen.add(fde); table.append((pc_offset, fde_offset))
        require(seen == fdes.keys(), 'unwind search partition')
        ordered = sorted(table)
        changed = table != ordered
        require(not changed or repair_search_order, 'unwind search order')
        result = dict(pass_static=True, cies=len(cies), fdes=len(fdes), search_entries=count,
                      all_ranges_executable=True, all_search_entries_match=True,
                      search_table_reordered=changed,
                      scope='static native C unwind metadata; no unwind or guest execution claim')
        if changed:
            offset, size = start+12, count*8
            def outside_hash():
                value = hashlib.sha256()
                for begin, end in [(0, offset), (offset+size, len(data))]:
                    for chunk in range(begin, end, 1024*1024):
                        value.update(data[chunk:min(chunk+1024*1024, end)])
                return value.hexdigest()
            before = outside_hash()
            old_hash = hashlib.sha256(data[offset:offset+size]).hexdigest()
            payload = b''.join(struct.pack('<ii', *row) for row in ordered)
            # All entries were independently matched to retained FDEs before the
            # sole mutation: permutation of the existing search-table rows.
            with Path(path).open('r+b') as target:
                target.seek(offset)
                require(target.write(payload) == size, 'short search-table write')
                target.flush()
            require(outside_hash() == before, 'bytes outside search table changed')
            result.update(patched_offset=offset, patched_bytes=size,
                          outside_search_table_sha256=before,
                          previous_search_table_sha256=old_hash,
                          search_table_sha256=hashlib.sha256(payload).hexdigest(),
                          original_rows_permuted_only=True)
        return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--report', type=Path)
    parser.add_argument('--script', type=Path)
    parser.add_argument('--elf', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--repair-search-order', action='store_true')
    args = parser.parse_args()
    if args.elf:
        result = audit(args.elf, args.repair_search_order)
    else:
        require(args.report and args.script, 'provide --elf or --report and --script')
        script, result = middle_script(json.loads(args.report.read_text())['objects'])
        args.script.write_text(script)
    args.output.write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps(result))


if __name__ == '__main__':
    main()
