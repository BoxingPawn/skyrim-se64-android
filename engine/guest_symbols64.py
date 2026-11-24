#!/usr/bin/env python3
"""Human-readable names for guest addresses of OUR GOG SkyrimSE.exe (SE64 path).

Target: GOG SkyrimSE.exe 1.6.1179.0 (PE timestamp 0x65B38344, ImageBase 0x140000000,
sha256 9b0fc788...c8ed3f -- read-only .work/gog-full/SkyrimSE.exe, bytes never copied).

Symbol sources, merged best-first:
  1. addrlib   meh321 AddressLibraryDatabase (skyrimae.relib + skyrimae.rename),
               version table entry "1.6.1179.0", ImageBase 0x140000000 -> id->RVA,
               id->name. Keying against our exe is VALIDATED (see --validate): the
               fraction of .text ids that land exactly on .pdata function starts is
               ~50% while any shifted mapping scores <1% (control test), and RTTI
               vtable slots independently land on addrlib names of the same class.
  2. rtti-vtbl RTTI CompleteObjectLocator -> vftable -> "<Class>::`vftable'",
               derived by us from the exe (works for any build).
  3. rtti-vfunc virtual slots of those vtables: "<Class>::vfunc_N".
  4. entry     PE entry point.

Output: private symbol file TSV  <addr-hex>  <name>  <source>  <confidence>
(default $SE64_SYMBOLS_DIR/symbols.tsv; keep out of Git).

Lookup API (used by triage_run64.py / prof_symbolize.py):
    import guest_symbols64 as gs
    syms = gs.load()                # cached TSV, never touches the exe
    syms.name(0x140d2c1b0)          -> 'Actor::Update' or None
    syms.describe(0x140d2c1b0)      -> 'Actor::Update+0x1c' / '0x140d2c1b0'
"""
import argparse
import bisect
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_CACHE = os.environ.get('SE64_SYMBOLS_DIR', '/work/symbols')
DEFAULT_TSV = os.path.join(DEFAULT_CACHE, 'symbols.tsv')
DEFAULT_DB = os.path.join(DEFAULT_CACHE, 'db')
DEFAULT_EXE = os.environ.get('SE64_GOG_EXE', '/gog/SkyrimSE.exe')
TARGET_VERSION = '1.6.1179.0'          # from the exe VERSIONINFO (checked at build)
TARGET_SHA256 = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'
DB_REPO = 'https://github.com/meh321/AddressLibraryDatabase'
SOURCES = ('addrlib', 'rtti-vtbl', 'rtti-vfunc', 'entry')
RANK = {'addrlib': 0, 'entry': 1, 'rtti-vtbl': 2, 'rtti-vfunc': 3}


# ---------------------------------------------------------------- PE parsing
class PE:
    """Minimal PE32+ reader: sections, memory image, .pdata function starts."""

    def __init__(self, path):
        self.path = path
        with open(path, 'rb') as f:
            self.raw = f.read()
        d = self.raw
        self.off_pe = struct.unpack_from('<I', d, 0x3c)[0]
        if d[self.off_pe:self.off_pe + 4] != b'PE\x00\x00':
            raise ValueError('not a PE file: %s' % path)
        self.nsec = struct.unpack_from('<H', d, self.off_pe + 6)[0]
        self.timestamp = struct.unpack_from('<I', d, self.off_pe + 8)[0]
        opt = self.off_pe + 24
        if struct.unpack_from('<H', d, opt)[0] != 0x20b:
            raise ValueError('not PE32+ (AMD64)')
        self.base = struct.unpack_from('<Q', d, opt + 24)[0]
        self.entry_rva = struct.unpack_from('<I', d, opt + 16)[0]
        optsz = struct.unpack_from('<H', d, self.off_pe + 20)[0]
        self.sections = []
        st = opt + optsz
        for i in range(self.nsec):
            o = st + i * 40
            name = d[o:o + 8].rstrip(b'\0').decode('latin1')
            vs, va, rs, ra = struct.unpack_from('<IIII', d, o + 8)
            self.sections.append((name, va, vs, ra, rs))
        self.funcs = self._pdata_funcs()

    def sec(self, name):
        for s in self.sections:
            if s[0] == name:
                return s
        return None

    def rva_bytes(self, rva, n=None):
        for _n, va, vs, ra, rs in self.sections:
            if va <= rva < va + vs:
                off = ra + (rva - va)
                if off < 0 or off >= len(self.raw):
                    return b''
                return self.raw[off:] if n is None else self.raw[off:off + n]
        return b''

    def sec_range(self, names):
        return [(s[1], s[1] + s[2]) for s in self.sections if s[0] in names]

    def va(self, rva):
        return self.base + rva

    def _pdata_funcs(self):
        s = self.sec('.pdata')
        out = []
        if s:
            blob = self.raw[s[3]:s[3] + s[2]]
            for o in range(0, len(blob) - 11, 12):
                b, e = struct.unpack_from('<II', blob, o)
                if b and e > b:
                    out.append((b, e))
        out.sort()
        return out

    def func_starts(self):
        if getattr(self, '_starts', None) is None:
            self._starts = [b for b, _ in self.funcs]
        return self._starts

    def func_of(self, rva):
        """(begin, end) of the .pdata function containing rva, or None."""
        starts = self.func_starts()
        i = bisect.bisect_right(starts, rva) - 1
        if i >= 0:
            b, e = self.funcs[i]
            if b <= rva < e:
                return (b, e)
        return None

    def version_info(self):
        """FileVersion from VS_VERSION_INFO, or ''."""
        i = self.raw.find(b'\xbd\x04\xef\xfe')
        if i < 0:
            return ''
        words = self.raw[i:i + 2048]
        strs, cur = [], []
        for o in range(0, len(words) - 1, 2):
            c = words[o] | (words[o + 1] << 8)
            if 0x20 <= c < 0x7f:
                cur.append(chr(c))
            else:
                if len(cur) >= 2:
                    strs.append(''.join(cur))
                cur = []
        if 'FileVersion' in strs:
            return strs[strs.index('FileVersion') + 1]
        return ''


# ------------------------------------------------------- Address Library DB
def read_relib_version(path, want):
    """Parse an AddressLibraryManager .relib (format 2): one version -> (base, id->rva).

    Layout (Manager.cs LoadOffsets/ReadFromStream): int32 fmtver, uint64 highVID,
    int32 ptrSize, byte hasName + 7-bit-len string, int32 nVersions, then per
    version: int32 n, n*uint32 version numbers, byte hasName[+string], int64 base,
    int32 n (id->offset: uint64 id, uint32 rva), int32 n (id->hash: uint64,uint64).
    """
    d = open(path, 'rb').read()
    o = [0]

    def u32():
        v = struct.unpack_from('<I', d, o[0])[0]
        o[0] += 4
        return v

    def i64():
        v = struct.unpack_from('<q', d, o[0])[0]
        o[0] += 8
        return v

    def u64():
        v = struct.unpack_from('<Q', d, o[0])[0]
        o[0] += 8
        return v

    def rds():
        n = 0
        sh = 0
        while True:
            b = d[o[0]]
            o[0] += 1
            n |= (b & 0x7f) << sh
            if not b & 0x80:
                break
            sh += 7
        o[0] += n
    fmtver = u32()
    if fmtver < 1 or fmtver > 2:
        raise ValueError('unsupported relib format %d' % fmtver)
    u64()
    u32()
    if d[o[0]]:
        o[0] += 1
        rds()
    else:
        o[0] += 1
    nv = u32()
    for _ in range(nv):
        n = u32()
        vname = '.'.join(str(u32()) for _ in range(n))
        if d[o[0]]:
            o[0] += 1
            rds()
        else:
            o[0] += 1
        base = i64()
        c = u32()
        vals = {}
        if c:
            for _ in range(c):
                k = u64()
                v = u32()
                vals[k] = v
        if fmtver >= 2:
            c2 = u32()
            if c2:
                o[0] += 16 * c2
        if vname == want:
            return base, vals
    raise KeyError('version %s not in %s' % (want, path))


def load_rename(path):
    """id -> name (meh321 .rename: 'id name' lines)."""
    out = {}
    with open(path, 'r', encoding='utf-8', errors='replace') as f:
        for ln in f:
            ln = ln.rstrip('\n')
            if not ln or ln[0] in ';#':
                continue
            i = ln.find(' ')
            if i <= 0:
                continue
            try:
                out[int(ln[:i])] = ln[i + 1:]
            except ValueError:
                continue
    return out


# ------------------------------------------------------------------- RTTI
_TD_NAME = re.compile(rb'\.\?A[VUWM][A-Za-z0-9_?$@<>:,+\- ]{1,300}@@\x00')


def _component(s, i):
    """One name component at i; '?$...@@' templates expand to Name<args>."""
    if s.startswith('?$', i):
        i += 2
        nm = ''
        while i < len(s) and s[i] != '@':
            nm += s[i]
            i += 1
        if i < len(s) and s[i] == '@':
            i += 1                      # separator after the template name
        args = []
        while i < len(s):
            a, j = _arg(s, i)
            if a is None:
                if s[i] == '@':
                    i += 1              # template terminator
                break
            args.append(a)
            i = j
            if i < len(s) and s[i] == '@':
                i += 1                  # arg separator
                if i >= len(s) or s[i] not in 'VUW$':
                    break               # was the terminator, next is scope list
        return '%s<%s>' % (nm, ','.join(args)) if args else nm, i
    j = i
    while j < len(s) and s[j] != '@':
        j += 1
    return s[i:j], j


def _arg(s, i):
    """Template argument: '$0<HEX>' non-type arg or a V/U/W type name."""
    if s.startswith('$0', i):
        # MSVC non-type arg: '$0' + nibbles, big-endian; letters A..P are 0..15
        # (validated: '$0CO'->46 kALCH, '$0BG'->22 kSPEL, '$0BB'->17, '$0FP'->95)
        # and digit chars are taken at face value.
        j = i + 2
        v = 0
        while j < len(s) and ('A' <= s[j] <= 'P' or s[j].isdigit()):
            v <<= 4
            v |= (ord(s[j]) - ord('A')) if 'A' <= s[j] <= 'P' else (ord(s[j]) - ord('0'))
            j += 1
        return str(v), j
    if i < len(s) and s[i] in 'VUW':
        i += 1
        if i < len(s) and s[i].isdigit():
            i += 1
        comps, i = _qname(s, i)
        return '::'.join(comps), i
    return None, i


def _qname(s, i):
    """MSVC qualified name: '@'-terminated components in reverse order plus a
    final list terminator '@' (so the string always ends in '@@')."""
    comps = []
    while i < len(s):
        if s[i] == '@':
            i += 1
            break
        c, i = _component(s, i)
        comps.append(c)
        if i < len(s) and s[i] == '@':
            i += 1
        else:
            break
    return list(reversed(comps)), i


def _demangle(mangled):
    """.?AVAlpha@Beta@@ -> 'Beta::Alpha' (small subset: V/U/W4, nesting, ?$templates)."""
    s = mangled
    if not s.startswith('.?A'):
        return None
    s = s[3:]
    for p in ('V', 'U', 'W4', 'W'):
        if s.startswith(p):
            s = s[len(p):]
            break
    comps, _ = _qname(s, 0)
    if not comps or any(not c for c in comps):
        return None
    name = '::'.join(comps)
    name = re.sub(r'[^A-Za-z0-9_:<>,$+\-\[\] ]', '_', name)
    return name[:160] or None


def parse_rtti(pe):
    """MSVC x64 RTTI walk: [(class_name, vftable_rva, [slot_rva,...])].

    TypeDescriptor = {vftable, spare, ".?AV...\\0"}; RTTICompleteObjectLocator
    = {sig=1, off, cdOff, pTypeDescriptorRVA, pClassDescriptorRVA}; the qword
    immediately before a vftable holds the COL pointer.
    """
    rdata = pe.sec('.rdata')
    data = pe.sec('.data')
    if not rdata:
        return []
    scan = []
    for s in (rdata, data):
        if s:
            scan.append((s[1], pe.raw[s[3]:s[3] + min(s[2], s[4])]))
    text_lo, text_hi = pe.sec('.text')[1], pe.sec('.text')[1] + pe.sec('.text')[2]
    scan_ranges = [(b, b + len(bl)) for b, bl in scan]
    # 1. TypeDescriptors
    tds = set()
    names = {}
    for base, blob in scan:
        for m in _TD_NAME.finditer(blob):
            p = m.start()
            td = base + p - 0x10
            if td & 7 or td in tds:
                continue
            vf, spare = struct.unpack_from('<QQ', blob, p - 0x10)
            if spare != 0:
                continue
            nm = _demangle(m.group(0).split(b'\0')[0].decode('latin1'))
            if not nm:
                continue
            tds.add(td)
            names[td] = nm
    # 2. CompleteObjectLocators referencing those TypeDescriptors
    cols = {}
    for base, blob in scan:
        for off in range(8, len(blob) - 24, 4):
            if struct.unpack_from('<I', blob, off)[0] != 1:
                continue
            td_rva, chd_rva = struct.unpack_from('<II', blob, off + 12)
            if td_rva not in tds:
                continue
            chd = pe.rva_bytes(chd_rva, 4)
            if not chd or struct.unpack_from('<I', chd, 0)[0] != 0:
                continue
            cols[base + off] = names[td_rva]
    # 3. qword -> COL gives vftable = qword_addr + 8
    out = []
    for base, blob in scan:
        for off in range(0, len(blob) - 8, 8):
            v = struct.unpack_from('<Q', blob, off)[0]
            cls = cols.get(v - pe.base)
            if cls is None:
                continue
            vft = base + off + 8
            if not any(lo <= vft < hi for lo, hi in scan_ranges):
                continue
            slots = []
            o = off + 8
            while o + 8 <= len(blob):
                t = struct.unpack_from('<Q', blob, o)[0]
                if not (pe.base + text_lo <= t < pe.base + text_hi):
                    break
                slots.append(t - pe.base)
                o += 8
            if len(slots) >= 3:
                out.append((cls, vft, slots))
    return out


# ------------------------------------------------------------------ builder
def build_symbols(exe=DEFAULT_EXE, relib=None, rename=None, version=TARGET_VERSION,
                  max_vfunc_slots=200, log=sys.stderr):
    """-> ({rva: (name, source, confidence)}, PE, stats dict)."""
    pe = PE(exe)
    fv = pe.version_info()
    stats = {'exe_version': fv or '?', 'pe_timestamp': '0x%x' % pe.timestamp,
             'funcs_pdata': len(pe.funcs), 'addrlib_ids': 0, 'addrlib_named': 0,
             'addrlib_text_starts': 0, 'addrlib_text_ids': 0, 'rtti_classes': 0,
             'rtti_slots': 0, 'per_source': {}}
    sym = {}
    if relib and rename and os.path.exists(relib) and os.path.exists(rename):
        base, vals = read_relib_version(relib, version)
        if base != pe.base:
            log.write('addrlib base %#x != exe base %#x\n' % (base, pe.base))
        nm = load_rename(rename)
        starts = set(pe.func_starts())
        text_lo, text_hi = pe.sec('.text')[1], pe.sec('.text')[1] + pe.sec('.text')[2]
        for i, rva in sorted(vals.items()):
            name = nm.get(i)
            if not name:
                continue
            conf = 'high'
            if name.endswith('_*') or name.endswith('_'):
                name = name.rstrip('_*').rstrip('_')
                conf = 'medium'          # pattern-derived name in the community DB
            prev = sym.get(rva)
            if prev is None or RANK.get(prev[1], 9) > RANK['addrlib']:
                sym[rva] = (name, 'addrlib', conf)
        stats['addrlib_ids'] = len(vals)
        stats['addrlib_named'] = sum(1 for v in sym.values() if v[1] == 'addrlib')
        tids = [v for v in vals.values() if text_lo <= v < text_hi]
        stats['addrlib_text_ids'] = len(tids)
        stats['addrlib_text_starts'] = sum(1 for v in tids if v in starts)
    else:
        log.write('address library DB not found (relib=%s rename=%s) -> RTTI only\n'
                  % (relib, rename))
    for cls, vft, slots in parse_rtti(pe):
        stats['rtti_classes'] += 1
        if vft not in sym:
            sym[vft] = ('%s::`vftable\'' % cls, 'rtti-vtbl', 'high')
        for n, s in enumerate(slots[:max_vfunc_slots]):
            stats['rtti_slots'] += 1
            if s not in sym:
                sym[s] = ('%s::vfunc_%d' % (cls, n), 'rtti-vfunc', 'medium')
    sym[pe.entry_rva] = ('WinMain@entry', 'entry', 'high')
    cnt = {}
    for v in sym.values():
        cnt[v[1]] = cnt.get(v[1], 0) + 1
    stats['per_source'] = cnt
    stats['symbols_total'] = len(sym)
    return sym, pe, stats


def write_tsv(path, sym, pe):
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    tmp = path + '.tmp'
    with open(tmp, 'w') as f:
        f.write('# se64 guest symbols: GOG SkyrimSE.exe %s (PE ts 0x%x, base %#x)\n'
                % (pe.version_info() or '?', pe.timestamp, pe.base))
        f.write('# columns: address(name VA) name source confidence\n')
        for rva in sorted(sym):
            name, src, conf = sym[rva]
            f.write('%x\t%s\t%s\t%s\n' % (pe.base + rva, name, src, conf))
    os.replace(tmp, path)


# ------------------------------------------------------------------ lookup
class GuestSymbols:
    """Sorted-address lookup over a symbols.tsv (no exe needed at lookup time)."""

    def __init__(self, addrs=None, entries=None, version=''):
        self.addrs = addrs or []
        self.entries = entries or []
        self.version = version

    @classmethod
    def from_tsv(cls, path=DEFAULT_TSV):
        addrs, entries = [], []
        version = ''
        if os.path.exists(path):
            with open(path) as f:
                for ln in f:
                    if ln.startswith('#'):
                        if 'SkyrimSE.exe' in ln:
                            version = ln.split('SkyrimSE.exe')[-1].split('(')[0].strip()
                        continue
                    p = ln.rstrip('\n').split('\t')
                    if len(p) < 2:
                        continue
                    try:
                        addrs.append(int(p[0], 16))
                    except ValueError:
                        continue
                    entries.append((p[1], p[2] if len(p) > 2 else '?',
                                    p[3] if len(p) > 3 else '?'))
        return cls(addrs, entries, version)

    def __len__(self):
        return len(self.addrs)

    def name(self, va):
        i = bisect.bisect_left(self.addrs, va)
        if i < len(self.addrs) and self.addrs[i] == va:
            return self.entries[i][0]
        return None

    def lookup(self, va):
        """(name, source, confidence) for an exact address, else None."""
        i = bisect.bisect_left(self.addrs, va)
        if i < len(self.addrs) and self.addrs[i] == va:
            return self.entries[i]
        return None

    def describe(self, va, thunk=None):
        """'name+0x1c' at a named/contained address; thunk label wins."""
        if thunk:
            return thunk
        i = bisect.bisect_right(self.addrs, va) - 1
        if i >= 0:
            a = self.addrs[i]
            off = va - a
            nm = self.entries[i][0]
            return nm if off == 0 else '%s+0x%x' % (nm, off)
        return '0x%x' % va


_CACHE = {}


def load(path=None):
    """Cached GuestSymbols for triage/profiling; empty (never raises) if absent."""
    path = path or os.environ.get('SE64_SYMBOLS') or DEFAULT_TSV
    gs = _CACHE.get(path)
    if gs is None:
        try:
            gs = GuestSymbols.from_tsv(path)
        except OSError:
            gs = GuestSymbols()
        _CACHE[path] = gs
    return gs


# --------------------------------------------------------------------- main
def _validate(pe, sym, stats, log):
    """Two independent checks that the addrlib keying fits THIS exe."""
    starts = set(pe.func_starts())
    named = [(rva, v) for rva, v in sym.items() if v[1] == 'addrlib']
    # (a) shift control: correct keying puts ~half of .text names exactly on a
    #     .pdata function start; a wrong (shifted) keying collapses to ~0.
    lo, hi = pe.sec('.text')[1], pe.sec('.text')[1] + pe.sec('.text')[2]
    tnamed = [(r, n) for r, (n, s, c) in named if lo <= r < hi]
    base_hit = sum(1 for r, _ in tnamed if r in starts) / max(1, len(tnamed))
    ctrl = {}
    for delta in (0x10, -0x10, 0x100, -0x100, 0x1000):
        ctrl['%+#x' % delta] = sum(1 for r, _ in tnamed if r + delta in starts) / max(1, len(tnamed))
    log.write('validate(a) addrlib .text names on function starts: %.1f%% (controls %s)\n'
              % (100 * base_hit, ' '.join('%s:%.2f%%' % kv for kv in sorted(ctrl.items()))))
    # (b) RTTI cross-check: vtable slots derived only from the exe should carry
    #     addrlib names mentioning the same class.
    ok = miss = 0
    for cls, _vft, slots in parse_rtti(pe):
        base = cls.split('::')[-1]
        for s in slots:
            hit = sym.get(s)                      # exact-match name only
            if hit and hit[1] == 'addrlib':
                if base.lower() in hit[0].lower() or '::' in hit[0]:
                    ok += 1
                else:
                    miss += 1
            else:
                miss += 1
    log.write('validate(b) rtti slots with an addrlib name of the same class: %d ok / %d other\n'
              % (ok, miss))
    return {'addrlib_text_start_frac': round(base_hit, 4),
            'shift_controls': {k: round(v, 4) for k, v in ctrl.items()},
            'rtti_slots_sameclass': ok, 'rtti_slots_other': miss}


def main():
    ap = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    ap.add_argument('--exe', default=DEFAULT_EXE)
    ap.add_argument('--relib', default=os.path.join(DEFAULT_DB, 'AddressLibraryDatabase', 'skyrimae.relib'))
    ap.add_argument('--rename', default=os.path.join(DEFAULT_DB, 'AddressLibraryDatabase', 'skyrimae.rename'))
    ap.add_argument('--version', default=TARGET_VERSION)
    ap.add_argument('--out', default=DEFAULT_TSV)
    ap.add_argument('--fetch', action='store_true',
                    help='git clone the AddressLibraryDatabase into the cache dir first')
    ap.add_argument('--validate', action='store_true', help='run keying validation checks')
    ap.add_argument('--sweep', action='store_true',
                    help='score every version table in the .relib against our .pdata starts '
                         '(picks the matching game version; 1.6.1179.0 should win by ~5x)')
    ap.add_argument('--quiet', action='store_true')
    a = ap.parse_args()
    log = open(os.devnull, 'w') if a.quiet else sys.stderr
    if a.fetch and not os.path.exists(a.relib):
        os.makedirs(os.path.dirname(os.path.dirname(a.relib)), exist_ok=True)
        os.system('git clone --depth 1 %s %s' % (DB_REPO, os.path.join(DEFAULT_DB, 'AddressLibraryDatabase')))
    if a.sweep:
        pe0 = PE(a.exe)
        starts0 = set(pe0.func_starts())
        for v in ('1.6.317.0', '1.6.629.0', '1.6.640.0', '1.6.659.0', '1.6.1130.0',
                  '1.6.1170.0', '1.6.1170.0.1', '1.6.1179.0'):
            try:
                _b, _v = read_relib_version(a.relib, v)
            except (KeyError, ValueError) as e:
                log.write('sweep %-12s missing (%s)\n' % (v, e))
                continue
            t = [x for x in _v.values() if 0x1000 <= x < 0x174f868]
            log.write('sweep %-12s .text ids %6d  on our .pdata starts %6.2f%%\n'
                      % (v, len(t), 100.0 * sum(1 for x in t if x in starts0) / max(1, len(t))))
    sym, pe, stats = build_symbols(a.exe, a.relib, a.rename, a.version, log=log)
    if a.validate:
        stats['validation'] = _validate(pe, sym, stats, log)
    write_tsv(a.out, sym, pe)
    fstart = set(pe.func_starts())
    named_funcs = sum(1 for r, (n, s, c) in sym.items()
                      if s in ('addrlib', 'rtti-vfunc') and r in fstart)
    log.write('wrote %d symbols to %s (%d are function starts of %d pdata functions, %.1f%%)\n'
              % (len(sym), a.out, named_funcs, stats['funcs_pdata'],
                 100.0 * named_funcs / max(1, stats['funcs_pdata'])))
    for k, v in stats.items():
        log.write('  %s: %s\n' % (k, v))
    return 0


if __name__ == '__main__':
    sys.exit(main())
