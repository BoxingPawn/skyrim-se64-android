"""Minimal read-only ELF64 (aarch64) accessor for bundle/overlay admission smoke tests.

mmap-based: the 1.6 GB body baseline is never copied. Only the pieces the runtime
loader (body_bundle64.h / checksum_overlay64.py) actually resolves are read:
dynamic symbols, the mapped file ranges of a few exported functions and the
little-endian constants/strings they return.
"""
import struct
from pathlib import Path

PT_LOAD = 1
SHT_DYNSYM = 11
STT_FUNC = 2
STT_OBJECT = 1


class Elf64:
    def __init__(self, path):
        self.path = Path(path)
        self.size = self.path.stat().st_size
        f = open(self.path, 'rb')
        self.buf = mmap_read(f)
        self.fd = f
        if self.buf[0:4] != b'\x7fELF':
            raise ValueError('not an ELF: %s' % path)
        if self.buf[4] != 2 or self.buf[5] != 1:
            raise ValueError('not ELF64 little-endian: %s' % path)
        self.e_type, = struct.unpack_from('<H', self.buf, 16)
        self.e_machine, = struct.unpack_from('<H', self.buf, 18)
        e_phoff, e_shoff = struct.unpack_from('<QQ', self.buf, 32)
        self.e_phnum, = struct.unpack_from('<H', self.buf, 56)
        self.e_shnum, = struct.unpack_from('<H', self.buf, 60)
        self.e_phoff, self.e_shoff = e_phoff, e_shoff
        self.phdrs = self._phdrs()
        self.shdrs = self._shdrs()
        self._dynsym = None

    # ---- headers -------------------------------------------------------
    def _phdrs(self):
        out = []
        for i in range(self.e_phnum):
            o = self.e_phoff + i * 56
            p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = \
                struct.unpack_from('<IIQQQQQQ', self.buf, o)
            out.append(dict(type=p_type, flags=p_flags, offset=p_offset, vaddr=p_vaddr,
                            filesz=p_filesz, memsz=p_memsz))
        return out

    def _shdrs(self):
        out = []
        for i in range(self.e_shnum):
            o = self.e_shoff + i * 64
            sh = struct.unpack_from('<IIQQQQIIQQ', self.buf, o)
            out.append(dict(name=sh[0], type=sh[1], flags=sh[2], addr=sh[3], offset=sh[4],
                            size=sh[5], link=sh[6], info=sh[7], addralign=sh[8], entsize=sh[9]))
        return out

    # ---- address helpers ----------------------------------------------
    def offset_of(self, vaddr):
        """File offset of a virtual address, or None. Mirrors the ELF loader:
        the first PT_LOAD whose [vaddr, vaddr+filesz) contains the address."""
        if vaddr < 0x1000:  # ordinary vaddr; offset 0 area means absolute file offset
            pass
        for p in self.phdrs:
            if p['type'] == PT_LOAD and p['vaddr'] <= vaddr < p['vaddr'] + p['filesz']:
                return p['offset'] + (vaddr - p['vaddr'])
        return None

    def read_at(self, vaddr, n):
        o = self.offset_of(vaddr)
        if o is None:
            return None
        return self.buf[o:o + n]

    def cstring_at(self, vaddr):
        raw = self.read_at(vaddr, 4096)
        if raw is None:
            return None
        z = raw.find(b'\0')
        return raw[:z if z >= 0 else len(raw)].decode('latin-1')

    # ---- dynamic symbol table -----------------------------------------
    def dynsym(self):
        if self._dynsym is not None:
            return self._dynsym
        sym, strtab = [], None
        for sh in self.shdrs:
            if sh['type'] == SHT_DYNSYM:
                strtab = self.shdrs[sh['link']]
                n = sh['size'] // 24 if sh['entsize'] == 0 else sh['size'] // sh['entsize']
                for i in range(n):
                    o = sh['offset'] + i * 24
                    st_name, st_info, st_other, st_shndx, st_value, st_size = \
                        struct.unpack_from('<IBBHQQ', self.buf, o)
                    sym.append(dict(name_off=st_name, info=st_info, value=st_value,
                                    size=st_size, shndx=st_shndx))
                break
        if strtab is None:
            # fall back to PT_DYNAMIC DT_SYMTAB/DT_STRTAB
            self._dynsym = self._dyn_from_dynamic()
            return self._dynsym
        out = {}
        base = strtab['offset']
        for s in sym:
            if not s['name_off']:
                continue
            z = self.buf.find(b'\0', base + s['name_off'])
            name = self.buf[base + s['name_off']:z].decode('latin-1')
            s['name'] = name
            out.setdefault(name, []).append(s)
        self._dynsym = out
        return out

    def _dyn_from_dynamic(self):
        dyn = None
        for p in self.phdrs:
            if p['type'] == 2:  # PT_DYNAMIC
                dyn = p
        if dyn is None:
            return {}
        tags = {}
        for o in range(dyn['offset'], dyn['offset'] + dyn['filesz'], 16):
            tag, val = struct.unpack_from('<qQ', self.buf, o)
            if tag == 0:
                break
            tags[tag] = val
        symtab_v = tags.get(6)
        strtab_v = tags.get(5)
        strsz = tags.get(10, 1 << 20)
        if symtab_v is None or strtab_v is None:
            return {}
        so = self.offset_of(strtab_v)
        strtab = self.buf[so:so + strsz]
        # count symbols by walking until a zeroed entry after the largest used offset
        out = {}
        i = 0
        o = self.offset_of(symtab_v)
        while True:
            st_name, st_info, st_other, st_shndx, st_value, st_size = \
                struct.unpack_from('<IBBHQQ', self.buf, o + i * 24)
            if st_name == 0 and st_value == 0 and st_size == 0 and i > 0:
                break
            if st_name < len(strtab):
                z = strtab.find(b'\0', st_name)
                name = strtab[st_name:z].decode('latin-1')
                out.setdefault(name, []).append(dict(name=name, value=st_value, size=st_size,
                                                     info=st_info, shndx=st_shndx))
            i += 1
            if i > 400000:
                break
        return out

    def funcs(self, name):
        return [s for s in self.dynsym().get(name, []) if (s['info'] & 0xf) == STT_FUNC] or \
               self.dynsym().get(name, [])

    def code(self, name, maxlen=256):
        fs = self.funcs(name)
        if not fs:
            return None, None
        s = fs[0]
        n = s['size'] or maxlen
        return s['value'], self.read_at(s['value'], min(n, maxlen))

    def needed(self):
        """DT_NEEDED sonames (dependency availability is part of dlopen)."""
        out = []
        for p in self.phdrs:
            if p['type'] != 2:
                continue
            o = p['offset']
            tags = {}
            while True:
                tag, val = struct.unpack_from('<qQ', self.buf, o)
                if tag == 0:
                    break
                if tag == 1:
                    tags.setdefault('needed', []).append(val)
                elif tag == 14:
                    tags['soname'] = val
                elif tag == 5:
                    tags['strtab'] = val
                o += 16
            so = self.offset_of(tags.get('strtab', 0))
            if so is None:
                continue
            for v in tags.get('needed', []):
                z = self.buf.find(b'\0', so + v)
                out.append(self.buf[so + v:z].decode('latin-1'))
        return out

    def soname(self):
        for p in self.phdrs:
            if p['type'] != 2:
                continue
            o = p['offset']
            tags = {}
            while True:
                tag, val = struct.unpack_from('<qQ', self.buf, o)
                if tag == 0:
                    break
                tags[tag] = val
                o += 16
            if 14 in tags and 5 in tags:
                so = self.offset_of(tags[5])
                z = self.buf.find(b'\0', so + tags[14])
                return self.buf[so + tags[14]:z].decode('latin-1')
        return None


def mmap_read(f):
    import mmap
    return mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
