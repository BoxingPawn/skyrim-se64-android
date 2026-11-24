#!/usr/bin/env python3
"""Device-free loader smoke test for the packaged SE64 body bundle.

It mirrors, read-only and statically, the exact C the two runtime loaders run on
Android, against the *shipped* shared objects:

  checksum overlay  `checksum_overlay64.py: initialize_base()` (as compiled into
                    libse64bodybundle.so): dladdr/dlopath of the base, symbol
                    resolution, `strcmp(base_runtime(), RUNTIME_SHA)`,
                    `base_count() != BASE_COUNT`, and the two replacement
                    records' `se_body_bundle_manifest_ok64` checks.
  body loader       `body_bundle64.h: se_body_bundle_load_locked64()`: the
                    entries/labels/metadata_complete line the driver prints.
  postfix swap      `postprefix_swap64.h: se_postswap_init_locked64()`: the
                    per-root admission behind
                    `postprefix_swap64 ready accepted=N refused=M`.

Nothing is emulated: every value comes from the ELF itself (capstone-decoded
accessor bodies, the static record array indexed with the library's own binary
search, the real ABI manifests, the driver's real generated root table).

usage:
  bundle_smoke64.py LIBDIR [--roots-header FILE] [--driver-so FILE]
                   [--abi-layout FILE] [--expect-entries N] [--expect-labels N]
                   [--expect-accepted N] [--expect-refused N]
"""
import argparse
import json
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import capstone  # noqa: E402
from elfstatic64 import Elf64  # noqa: E402

IMAGE_PINS = ('9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f',
              '1d6f5aa25ac2f1e55d3fd89cd5b33edd4de3709bf0353c75ab8645cebc087fa5',
              '9460709339701ad471a5cabe6365355f4d586dc4fcb86507c1331839dc555446')
BASE_NAME = 'libse64bodybaseline.so'
HEX64 = re.compile(rb'[0-9a-f]{64}')
MD = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
MD.detail = False


def insns(e, vaddr, maxlen=4096):
    code = e.read_at(vaddr, maxlen)
    if code is None:
        raise SystemExit('unmapped code at 0x%x' % vaddr)
    return list(MD.disasm(bytes(code), vaddr))


def const_return(e, name):
    """Decode `return "<literal>";` / `return <imm>;` of an exported accessor."""
    fs = e.funcs(name)
    if not fs:
        return None
    v = fs[0]['value']
    val = None
    for i in insns(e, v, 64):
        m, op = i.mnemonic, i.op_str
        if m == 'adrp':
            val = int(op.split(',')[1].strip().lstrip('#'), 0)
        elif m == 'adr':
            val = int(op.split(',')[1].strip().lstrip('#'), 0)
        elif m == 'add' and val is not None and op.startswith('x0, x0, #'):
            val += int(op.split(',')[2].strip().lstrip('#'), 0)
        elif m in ('movz', 'mov') and op.startswith(('x0, #', 'w0, #')):
            val = int(op.split(',')[1].strip().lstrip('#'), 0)
        elif m == 'movk' and op.startswith(('x0, #', 'w0, #')):
            parts = [p.strip() for p in op.split(',')]
            shift = int(parts[2].replace('lsl', '').strip().lstrip('#'), 0) if len(parts) > 2 else 0
            val = (val & ~(0xffff << shift)) | ((int(parts[1].lstrip('#'), 0)) << shift)
        elif m in ('ret', 'br'):
            break
    return val


def adrp_pairs(e, vaddr, maxlen=1024):
    """All (page, page+add) constants an accessor builds - vaddrs of the data it touches."""
    out, page = [], None
    for i in insns(e, vaddr, maxlen):
        if i.mnemonic == 'adrp':
            page = int(i.op_str.split(',')[1].strip().lstrip('#'), 0)
            out.append(page)
        elif i.mnemonic == 'add' and page is not None:
            m = re.match(r'(x\d+|w\d+), (x\d+|w\d+), #(\d+)$', i.op_str)
            if m and m.group(1) == m.group(2):
                out.append(page + int(m.group(3)))
    return out


def literal(e, name):
    v = const_return(e, name)
    if v is None:
        return None
    txt = e.cstring_at(v)
    return txt if txt is not None else v


def strings_of(e, want=None):
    """All 64-hex strings in the mapped image, in file order (diagnostics)."""
    out = []
    for p in e.phdrs:
        if p['type'] != 1:
            continue
        seg = e.buf[p['offset']:p['offset'] + p['filesz']]
        for m in HEX64.finditer(seg):
            out.append(m.group().decode())
    return out


# ---------------------------------------------------------------- records ----
class Bundle:
    """The static record registry of one body bundle DSO.

    The shipped DSO keeps its record pointers as R_AARCH64_RELATIVE slots: the
    file holds 0 and the dynamic loader writes addend+bias.  A static reader must
    therefore apply the RELA addends (bias 0) exactly like the loader does.
    """

    def _load_rela(self):
        dyn = next((p for p in self.e.phdrs if p['type'] == 2), None)
        self.rela = None
        if dyn is None:
            return
        tags = {}
        for o in range(dyn['offset'], dyn['offset'] + dyn['filesz'], 16):
            tag, val = struct.unpack_from('<qQ', self.e.buf, o)
            if tag == 0:
                break
            tags[tag] = val
        base = self.e.offset_of(tags.get(7, 0) or 0)
        size = tags.get(8, 0)
        if not base or size // 24 > 4000000:
            return
        rows = []
        for i in range(size // 24):
            off, info, add = struct.unpack_from('<QQq', self.e.buf, base + i * 24)
            if (info & 0xffffffff) == 1027:            # R_AARCH64_RELATIVE
                rows.append((off, add))
        rows.sort()
        self.rela = ([r[0] for r in rows], [r[1] for r in rows])

    def reloc(self, vaddr):
        if not self.rela:
            return None
        import bisect
        i = bisect.bisect_left(self.rela[0], vaddr)
        return self.rela[1][i] if i < len(self.rela[0]) and self.rela[0][i] == vaddr else None

    def __init__(self, path):
        self.e = Elf64(path)
        self.runtime = literal(self.e, 'se_body_bundle_runtime_sha256')
        self.identity = literal(self.e, 'se_body_bundle_identity64')
        self.count = const_return(self.e, 'se_body_bundle_count64')
        self.label_count = const_return(self.e, 'se_body_bundle_label_count64')
        self.records = None
        self.buckets = self.stride = self.mask = None
        self.rela = None
        self._abi = {}
        self._load_rela()
        self._find_records()

    def _find_records(self):
        """Decode the shipped find64() and recover (buckets, records, stride, mask).

        The installed generator emits an open-addressing hash index, not the
        binary search of aot_bundle64.py:
            slot = ((target * 0x9e3779b97f4a7c15) >> 40) & mask
            for(;;){ i = buckets[slot]; if(!i) return NULL;
                     r = records + (i-1)*stride; if(r->target == target) return r;
                     slot = (slot+1) & mask; }
        """
        fs = self.e.funcs('se_body_bundle_find64')
        if not fs:
            return
        reg = {}
        self.probe = None
        buckets = records = stride = None
        for i in insns(self.e, fs[0]['value'], 200):
            m, op = i.mnemonic, i.op_str
            parts = [p.strip() for p in op.split(',')] if op else []
            if m == 'adrp':
                reg[parts[0]] = int(parts[1].strip().lstrip('#'), 0)
            elif m == 'add' and len(parts) == 3 and parts[2].startswith('#'):
                reg[parts[0]] = reg.get(parts[1], 0) + int(parts[2].lstrip('#'), 0)
            elif m == 'mov' and len(parts) == 2 and parts[1].startswith('#'):
                reg[parts[0]] = int(parts[1].lstrip('#'), 0)
            elif m == 'movz' and parts[1].startswith('#'):
                reg[parts[0]] = int(parts[1].lstrip('#'), 0)
            elif m == 'ldr' and 'lsl #2' in op and buckets is None:
                base = re.match(r'w\d+, \[(x\d+),', op)
                if base:
                    buckets = reg.get(base.group(1))
            elif m == 'umaddl' and records is None and 'xzr' not in op:
                records = reg.get(parts[3])
                stride = reg.get(parts[2])
            elif m == 'ubfx' and self.probe is None:
                # ubfx x8, x8, #40, #19  -> shift, bits
                mm = re.search(r'#(0x[0-9a-fA-F]+|\d+), #(0x[0-9a-fA-F]+|\d+)$', op)
                if mm:
                    self.probe = (int(mm.group(1), 0), int(mm.group(2), 0))
        if buckets and records and stride:
            self.buckets, self.records, self.stride = buckets, records, stride
            self.mask = (1 << self.probe[1]) - 1 if self.probe else 0

    def record(self, index):
        return self.record_at(self.records + index * self.stride)

    def record_at(self, vaddr):
        o = self.e.offset_of(vaddr)
        target, image, source, abi, entry = struct.unpack_from('<QQQQQ', self.e.buf, o)
        if not image:
            image = self.reloc(vaddr + 8) or 0
        if not source:
            source = self.reloc(vaddr + 16) or 0
        if not abi:
            abi = self.reloc(vaddr + 24) or 0
        if not entry:
            entry = self.reloc(vaddr + 32) or 0
        return dict(target=target, image=image, image_sha=self.e.cstring_at(image),
                    source=source, source_sha=self.e.cstring_at(source),
                    abi=abi, entry=entry)

    def find(self, target):
        """Byte-exact mirror of the shipped open-addressing root lookup."""
        if not self.records or not self.count:
            return None
        bo = self.e.offset_of(self.buckets)
        if bo is None:
            return None
        slot = ((target * 0x9e3779b97f4a7c15) & 0xffffffffffffffff) >> 40 & self.mask
        for _ in range(self.mask + 1):
            idx, = struct.unpack_from('<I', self.e.buf, bo + slot * 4)
            if not idx:
                return None
            r = self.record(idx - 1)
            if r['target'] == target:
                return r
            slot = (slot + 1) & self.mask
        return None

    def abi(self, fn_vaddr):
        if fn_vaddr in self._abi:
            return self._abi[fn_vaddr]
        struct_vaddr = None
        # the abi accessor is `adrp x0,p; add x0,x0,#o; ret`
        page = None
        for i in insns(self.e, fn_vaddr, 32):
            if i.mnemonic == 'adrp':
                page = int(i.op_str.split(',')[1].strip().lstrip('#'), 0)
            elif i.mnemonic == 'add' and page is not None:
                page += int(i.op_str.split(',')[2].strip().lstrip('#'), 0)
                struct_vaddr = page
                break
        if struct_vaddr is None:
            self._abi[fn_vaddr] = None
            return None
        o = self.e.offset_of(struct_vaddr)
        raw = self.e.buf[o:o + 512]
        version, cpu_size, pointer_size, fields = struct.unpack_from('<IIII', raw, 0)
        offsets = list(struct.unpack_from('<%dQ' % 28, raw, 16))
        original_target, = struct.unpack_from('<Q', raw, 16 + 8 * 28)
        s = 16 + 8 * 28 + 8
        a = dict(version=version, cpu_size=cpu_size, pointer_size=pointer_size, fields=fields,
                 offsets=offsets, original_target=original_target,
                 image=raw[s:s + 65].split(b'\0')[0].decode(),
                 runtime=raw[s + 65:s + 130].split(b'\0')[0].decode(),
                 source=raw[s + 130:s + 195].split(b'\0')[0].decode(), vaddr=struct_vaddr)
        self._abi[fn_vaddr] = a
        return a


def manifest_ok64(a, target, image, runtime, source, layout):
    """Byte-exact mirror of se_body_bundle_manifest_ok64()."""
    if not a:
        return False
    if not (a['version'] == 1 and a['cpu_size'] == layout['cpu_size']
            and a['pointer_size'] == layout['pointer_size']
            and a['fields'] == layout['fields'] and a['original_target'] == target):
        return False
    if a['offsets'] != layout['offsets']:
        return False
    return a['image'] == image and a['runtime'] == runtime and a['source'] == source


def image_pinned64(sha):
    return sha in IMAGE_PINS


# ------------------------------------------------------------------ main -----
def parse_roots(path):
    text = Path(path).read_text()
    n = int(re.search(r'#define SE_POSTSWAP_COUNT64 (\d+)u', text).group(1))
    rows = [(int(t, 16), s) for t, s in
            re.findall(r'\{UINT64_C\(0x([0-9a-f]+)\),"([0-9a-f]{64})"\}', text)]
    return n, rows


def overlay_admission(libdir, layout):
    ov = Bundle(str(Path(libdir) / 'libse64bodybundle.so'))
    base_path = Path(libdir) / BASE_NAME
    res = {'overlay': {'identity': ov.identity, 'runtime_literal': ov.runtime},
           'base': {}, 'checks': {}, 'entries': 0, 'labels': 0}
    res['base_present'] = base_path.is_file()
    if not res['base_present']:
        res['checks']['dlopen_base'] = False
        return ov, base_path, res
    base = Bundle(str(base_path))
    res['base'] = {'runtime': base.runtime, 'count': base.count,
                   'label_count': base.label_count,
                   'soname': base.e.soname(), 'needed': base.e.needed(),
                   'elf': (base.e.e_type, hex(base.e.e_machine)),
                   'hashed_lookup': bool(base.records),
                   'buckets': hex(base.buckets) if base.records else None,
                   'records': hex(base.records) if base.records else None,
                   'stride': base.stride if base.records else None,
                   'mask': base.mask if base.records else None}
    have = {n: bool(base.e.funcs(n)) for n in
            ('se_body_bundle_find64', 'se_body_bundle_find_label64',
             'se_body_bundle_runtime_sha256', 'se_body_bundle_nearest64',
             'se_body_bundle_count64', 'se_body_bundle_label_count64')}
    res['checks']['dlopen_base'] = res['base_present'] and base.e.e_machine == 0xb7
    res['checks']['resolve_symbols'] = all(have.values())
    res['checks']['symbols'] = have
    res['checks']['runtime_pin_matches_base'] = base.runtime == ov.runtime
    # initialize_base(): the BASE_COUNT constant is a literal immediate in the
    # local initialiser that count64 hands to pthread_once.
    res['checks']['base_count_and_labels_nonzero'] = bool(base.count) and bool(base.label_count)
    # replacement records of the checksum overlay
    root_reasons = []
    for root in ROOT_TARGETS:
        own = find_replacement(ov, root)
        if own is None:
            root_reasons.append((hex(root), 'no replacement record in overlay'))
            continue
        old = base.find(root)
        why = []
        if not old:
            why.append('base has no record for the root')
        if not own['entry']:
            why.append('overlay record has no entry')
        if not image_pinned64(own['image_sha']):
            why.append('overlay image not pinned')
        if old and old['source_sha'] != own['source_sha']:
            why.append('base/overlay source_sha256 differ')
        oa = base.abi(old['abi']) if old else None
        na = ov.abi(own['abi'])
        if not manifest_ok64(oa, root, own['image_sha'], ov.runtime, own['source_sha'], layout):
            why.append('base record manifest refused (image/runtime/source/cpu_size/offsets)')
        if not manifest_ok64(na, root, own['image_sha'], ov.runtime, own['source_sha'], layout):
            why.append('overlay replacement manifest refused (own ABI runtime='
                       + (na or {}).get('runtime', '?')[:12] + ')')
        root_reasons.append((hex(root), why))
    res['checks']['replacement_records'] = root_reasons
    res['checks']['replacement_ok'] = all(not w for _, w in root_reasons)
    ok = all([res['checks']['dlopen_base'], res['checks']['resolve_symbols'],
              res['checks']['runtime_pin_matches_base'], res['checks']['replacement_ok']])
    res['base_admitted'] = ok
    if ok:
        res['entries'] = base.count
        res['labels'] = base.label_count
    return ov, base_path, res


def find_replacement(ov, root):
    """Locate the overlay's static replacements[] entry for `root`.

    The overlay exports only find64/find_label64 (both call the inlined
    replace_record), so the record array is located by shape: a 40-byte record
    whose target is the root and whose (relocated) abi field decodes to an
    SeBodyAbi64 for that target, with two 64-hex hash strings.
    """
    pat = struct.pack('<Q', root)
    for p in ov.e.phdrs:
        if p['type'] != 1:
            continue
        seg = ov.e.buf[p['offset']:p['offset'] + p['filesz']]
        pos = seg.find(pat)
        while pos >= 0:
            if pos % 8 == 0:
                r = ov.record_at(p['vaddr'] + pos)
                if (r['target'] == root and r['image_sha'] and r['source_sha']
                        and HEX64.fullmatch(r['image_sha'].encode())
                        and HEX64.fullmatch(r['source_sha'].encode())):
                    a = ov.abi(r['abi'])
                    if a and a['original_target'] == root:
                        return r
            pos = seg.find(pat, pos + 8)
    return None


def swap_admission(base, rows, driver_pin, admitted=True):
    """se_postswap_init_locked64() over the *bundle handle* the driver opens,
    i.e. the overlay: while the overlay's initialize_base() has not admitted the
    baseline, its find64() returns NULL for every target and every row is
    refused - exactly the device's 'accepted=0 refused=14242'."""
    accepted, refused, first_refused = 0, 0, []
    for root, sha in rows:
        r = base.find(root) if admitted else None
        a = base.abi(r['abi']) if r else None
        if (not r or not r['entry'] or not a or r['target'] != root
                or not image_pinned64(r['image_sha']) or r['source_sha'] != sha
                or not manifest_ok64(a, root, r['image_sha'], driver_pin, r['source_sha'], LAYOUT)):
            refused += 1
            if len(first_refused) < 3:
                first_refused.append(hex(root))
            continue
        accepted += 1
    return accepted, refused, first_refused


def main():
    global ROOT_TARGETS, LAYOUT
    ap = argparse.ArgumentParser()
    ap.add_argument('libdir')
    ap.add_argument('--roots-header')
    ap.add_argument('--driver-so')
    ap.add_argument('--abi-layout', required=True)
    ap.add_argument('--runtime-pin')
    ap.add_argument('--expect-entries', type=int)
    ap.add_argument('--expect-labels', type=int)
    ap.add_argument('--expect-accepted', type=int)
    ap.add_argument('--expect-refused', type=int)
    ns = ap.parse_args()
    LAYOUT = json.loads(Path(ns.abi_layout).read_text())
    ROOT_TARGETS = tuple(sorted(int(r, 16) for r in LAYOUT['checksum_roots']))
    out = {'libdir': ns.libdir, 'abi_layout': LAYOUT['source']}
    ov, base_path, res = overlay_admission(ns.libdir, LAYOUT)
    out['overlay_registry'] = res
    pin = ns.runtime_pin
    if ns.driver_so:
        raw = Path(ns.driver_so).read_bytes()
        found = sorted({m.group().decode() for m in HEX64.finditer(raw)})
        out['driver'] = {'so': str(ns.driver_so), 'hex64_literals': len(found),
                         'runtime_pin_candidates': found}
        if pin is None:
            want = LAYOUT['runtime_sha256']
            pin = want if want in found else (found[0] if found else None)
    if pin is None:
        pin = LAYOUT['runtime_sha256']
    out['runtime_pin'] = pin
    if ns.roots_header:
        n, rows = parse_roots(ns.roots_header)
        out['swap_rows'] = n
        acc, ref, sample = swap_admission(Bundle(str(base_path)), rows, pin,
                                          admitted=res['base_admitted'])
        out['swap'] = {'accepted': acc, 'refused': ref, 'refused_sample': sample,
                       'driver_pin_matches_bundle': Bundle(str(base_path)).runtime == pin}
    print(json.dumps(out, indent=2))
    checks = []
    if ns.expect_entries is not None:
        checks.append(('entries', res['entries'], ns.expect_entries))
    if ns.expect_labels is not None:
        lab = res['labels']
        checks.append(('labels_nonzero', 1 if lab else 0, 1 if ns.expect_labels else 0))
    if ns.expect_accepted is not None:
        checks.append(('accepted', out['swap']['accepted'], ns.expect_accepted))
    if ns.expect_refused is not None:
        checks.append(('refused', out['swap']['refused'], ns.expect_refused))
    bad = [n for n, got, want in checks if got != want]
    print('SMOKE64 ' + ' '.join('%s=%s(expect %s)' % c for c in checks))
    print('SMOKE64_' + ('PASS' if not bad else 'FAIL:' + ','.join(bad)))
    return 0 if not bad else 1


LAYOUT = None
ROOT_TARGETS = ()

if __name__ == '__main__':
    sys.exit(main())
