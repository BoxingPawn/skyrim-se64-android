"""Read-only PE32+ input and honest discovery seeds for the SE recompiler.

No original executable bytes are checked in. Addresses in JSON are hexadecimal
strings so consumers cannot silently narrow them to 32-bit values.
"""
from __future__ import annotations

import hashlib
from pathlib import Path

import capstone
import pefile


class Image:
    def __init__(self, path):
        self.path = Path(path)
        self.sha256 = hashlib.sha256(self.path.read_bytes()).hexdigest()
        self.pe = pefile.PE(str(self.path))
        if self.pe.FILE_HEADER.Machine != 0x8664 or self.pe.OPTIONAL_HEADER.Magic != 0x20B:
            raise ValueError(
                f"expected AMD64 PE32+ for {self.path}, got Machine={self.pe.FILE_HEADER.Machine:#x} "
                f"Magic={self.pe.OPTIONAL_HEADER.Magic:#x} (x86-32 binary?)"
            )
        self.base = self.pe.OPTIONAL_HEADER.ImageBase
        self.entry = self.base + self.pe.OPTIONAL_HEADER.AddressOfEntryPoint
        self.data = self.pe.get_memory_mapped_image()
        self.code = [(self.base + s.VirtualAddress,
                      self.base + s.VirtualAddress + s.Misc_VirtualSize)
                     for s in self.pe.sections if s.Characteristics & 0x20000000]
        self.decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.decoder.detail = True

    def executable(self, address):
        return any(lo <= address < hi for lo, hi in self.code)

    def read(self, address, size):
        off = address - self.base
        if off < 0 or size < 0 or off + size > len(self.data):
            raise ValueError(f"outside PE image: {address:#x}+{size:#x}")
        return self.data[off:off + size]

    def decode(self, address):
        if not self.executable(address):
            raise ValueError(f"non-executable address: {address:#x}")
        result = next(self.decoder.disasm(self.read(address, 15), address, count=1), None)
        if result is None:
            raise ValueError(f"cannot decode {address:#x}")
        return result

    def unwind_ranges(self):
        return [(self.base + e.struct.BeginAddress, self.base + e.struct.EndAddress,
                 self.base + e.struct.UnwindData)
                for e in getattr(self.pe, "DIRECTORY_ENTRY_EXCEPTION", [])]

    def imports(self):
        return [{"dll": d.dll.decode("ascii"), "symbols": [
            {"name": e.name.decode("ascii") if e.name else f"#{e.ordinal}",
             "iat": hex(e.address)} for e in d.imports]}
            for d in getattr(self.pe, "DIRECTORY_ENTRY_IMPORT", [])]

    def inventory(self):
        relocs = {}
        for block in getattr(self.pe, "DIRECTORY_ENTRY_BASERELOC", []):
            for entry in block.entries:
                relocs[str(entry.type)] = relocs.get(str(entry.type), 0) + 1
        tls = getattr(self.pe, "DIRECTORY_ENTRY_TLS", None)
        return {
            "input_sha256": self.sha256, "machine": "AMD64", "format": "PE32+",
            "image_base": hex(self.base), "entry": hex(self.entry),
            "image_size": self.pe.OPTIONAL_HEADER.SizeOfImage,
            "sections": [{"name": s.Name.rstrip(b"\0").decode("ascii"),
                          "address": hex(self.base + s.VirtualAddress),
                          "virtual_size": s.Misc_VirtualSize,
                          "raw_size": s.SizeOfRawData,
                          "executable": bool(s.Characteristics & 0x20000000),
                          "writable": bool(s.Characteristics & 0x80000000)}
                         for s in self.pe.sections],
            "unwind_range_count": len(self.unwind_ranges()),
            "unwind_count_is_not_function_coverage": True,
            "imports": self.imports(), "relocation_types": relocs,
            "tls": None if tls is None else {
                "start": hex(tls.struct.StartAddressOfRawData),
                "end": hex(tls.struct.EndAddressOfRawData),
                "index": hex(tls.struct.AddressOfIndex),
                "callbacks": hex(tls.struct.AddressOfCallBacks)},
            "limitations": ["unwind entries include fragments and omit some leaf functions",
                            "not a gameplay or ARM64 execution proof"],
        }

    def direct_call_seeds(self):
        """Linear sweep provides candidate roots, never a proof of code/data separation."""
        decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        decoder.skipdata = True
        seeds = {self.entry}
        for lo, hi in self.code:
            for addr, size, mnemonic, operands in decoder.disasm_lite(self.read(lo, hi-lo), lo):
                if mnemonic == "call" and operands.startswith("0x"):
                    target = int(operands, 16)
                    if self.executable(target):
                        seeds.add(target)
        return seeds
