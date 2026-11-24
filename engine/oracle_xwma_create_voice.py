#!/usr/bin/env python3
"""Run CreateSourceVoice's format-validation wrapper in the pinned retail DLL.

The original internal source initializer is replaced only after the wrapper
has accepted the format, so results describe retail CreateSourceVoice format
acceptance, not native endpoint or DSP behavior. DLL bytes remain private.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from unicorn import Uc, UC_ARCH_X86, UC_MODE_64, UC_HOOK_CODE
from unicorn.x86_const import *

DLL_SHA256 = "f8636ccc37bbfc84107992b60e4226eb7237417112267ed64b08f72983ac4314"
BASE = 0x180000000
DATA = 0x20000000
STACK = 0x30000000
HEAP = 0x40000000
RET = 0x50000000
STUB = 0x60000000
ENGINE = DATA
FORMAT = DATA + 0x2000
OUT = DATA + 0x2100
LOCKVT = DATA + 0x3000
CREATE = BASE + 0x267e4
INIT = BASE + 0x2a3c0
ALLOC = BASE + 0x246e4
MEMCPY_STUB = STUB + 0x10


class Image:
    """Minimal PE32+ image mapper for the pinned DLL, without third-party PE tools."""
    def __init__(self, path):
        raw = Path(path).read_bytes()
        self.sha256 = hashlib.sha256(raw).hexdigest()
        if raw[:2] != b"MZ":
            raise ValueError("not a PE image")
        nt = struct.unpack_from("<I", raw, 0x3c)[0]
        if raw[nt:nt+4] != b"PE\0\0":
            raise ValueError("bad PE signature")
        machine, nsections, _, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", raw, nt+4)
        opt = nt + 24
        magic = struct.unpack_from("<H", raw, opt)[0]
        if machine != 0x8664 or magic != 0x20b:
            raise ValueError("expected AMD64 PE32+")
        image_base = struct.unpack_from("<Q", raw, opt+24)[0]
        image_size = struct.unpack_from("<I", raw, opt+56)[0]
        headers_size = struct.unpack_from("<I", raw, opt+60)[0]
        image = bytearray(image_size)
        image[:headers_size] = raw[:headers_size]
        sec = opt + opt_size
        for i in range(nsections):
            sh = sec + i*40
            virtual_size, virtual_address, raw_size, raw_offset = struct.unpack_from("<IIII", raw, sh+8)
            copy_n = min(raw_size, image_size-virtual_address)
            if copy_n > 0:
                image[virtual_address:virtual_address+copy_n] = raw[raw_offset:raw_offset+copy_n]
        self.base = image_base
        self.data = bytes(image)
        self.import_name_rvas = {}
        self.import_iat_rvas = {}
        import_rva = struct.unpack_from("<I", raw, opt+120)[0]
        def u32(rva): return struct.unpack_from("<I", self.data, rva)[0]
        def u64(rva): return struct.unpack_from("<Q", self.data, rva)[0]
        def cstr(rva):
            end = self.data.find(b"\0", rva)
            return self.data[rva:end].decode("ascii", "replace")
        if import_rva:
            desc = import_rva
            while True:
                oft, stamp, chain, dll_rva, iat = struct.unpack_from("<IIIII", self.data, desc)
                if not (oft or stamp or chain or dll_rva or iat): break
                dll = cstr(dll_rva)
                thunk_rva = oft or iat
                n = 0
                while True:
                    thunk = u64(thunk_rva + n*8)
                    if not thunk: break
                    if thunk & (1 << 63):
                        symbol = f"ordinal#{thunk & 0xffff}"
                    else:
                        name_rva = thunk & 0x7fffffffffffffff
                        symbol = cstr(name_rva + 2)
                        self.import_name_rvas[name_rva] = f"{dll}!{symbol}"
                    self.import_iat_rvas[iat + n*8] = f"{dll}!{symbol}"
                    n += 1
                desc += 20

    def import_at_rva(self, rva):
        return self.import_name_rvas.get(rva) or self.import_iat_rvas.get(rva)


def call_create(image, fmt, flags=0x10):
    u = Uc(UC_ARCH_X86, UC_MODE_64)
    u.mem_map(BASE, (len(image.data) + 4095) & -4096)
    u.mem_write(BASE, image.data)
    for addr, size in ((DATA, 0x10000), (STACK, 0x10000),
                       (HEAP, 0x100000), (RET, 0x1000), (STUB, 0x1000)):
        u.mem_map(addr, size)
    for iat_rva, symbol in image.import_iat_rvas.items():
        if symbol.lower() == "msvcrt.dll!memcpy":
            u.mem_write(BASE + iat_rva, MEMCPY_STUB.to_bytes(8, "little"))

    def q(addr):
        return struct.unpack("<Q", u.mem_read(addr, 8))[0]

    def put(addr, value, size=8):
        u.mem_write(addr, int(value).to_bytes(size, "little"))

    def done(value=0):
        sp = u.reg_read(UC_X86_REG_RSP)
        u.reg_write(UC_X86_REG_RAX, value)
        u.reg_write(UC_X86_REG_RSP, sp + 8)
        u.reg_write(UC_X86_REG_RIP, q(sp))

    put(ENGINE + 0x40, LOCKVT)
    put(LOCKVT + 0x10, STUB)
    put(LOCKVT + 0x28, STUB)
    u.mem_write(FORMAT, struct.pack("<HHIIHHH", *fmt))
    bump = 0
    entered_init = False
    recent = []

    def hook(uc, pc, size, _):
        nonlocal bump, entered_init, recent
        recent.append(pc)
        if len(recent) > 12:
            recent.pop(0)
        if pc == STUB:
            done()
            return
        if pc == MEMCPY_STUB:
            dst = uc.reg_read(UC_X86_REG_RCX)
            src = uc.reg_read(UC_X86_REG_RDX)
            n = uc.reg_read(UC_X86_REG_R8)
            if n > 0x100000:
                raise RuntimeError("bounded memcpy stub rejected a large request")
            uc.mem_write(dst, bytes(uc.mem_read(src, n)))
            done(dst)
            return
        if pc == ALLOC:
            n = uc.reg_read(UC_X86_REG_RCX)
            ptr = HEAP + bump
            bump += (n + 15) & -16
            if bump >= 0x100000:
                raise RuntimeError("oracle heap exhausted")
            done(ptr)
            return
        if pc == INIT:
            entered_init = True
            if fmt[0] == 0x0161:
                # WMA creation continues inside the original native voice
                # initializer. Stop here rather than invent a result from an
                # unconstructed WMA voice object.
                uc.emu_stop()
                return
            # The wrapper has completed its validation and is now handing the
            # accepted format to the original native voice initializer.
            done()

    u.hook_add(UC_HOOK_CODE, hook)
    sp = STACK + 0x8008
    put(sp, RET)
    args = [ENGINE, OUT, FORMAT, flags, 0x40000000, 0, 0, 0]
    regs = (UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8, UC_X86_REG_R9)
    for reg, value in zip(regs, args[:4]):
        u.reg_write(reg, value)
    for i, value in enumerate(args[4:]):
        put(sp + 0x28 + 8 * i, value)
    u.reg_write(UC_X86_REG_RSP, sp)
    u.reg_write(UC_X86_REG_EFLAGS, 2)
    u.reg_write(UC_X86_REG_MXCSR, 0x1f80)
    error = None
    try:
        u.emu_start(CREATE, RET, count=200000)
    except Exception as exc:
        error = type(exc).__name__ + ": " + str(exc)
    at_initializer = entered_init and u.reg_read(UC_X86_REG_RIP) == INIT
    hr = None if at_initializer else f"0x{u.reg_read(UC_X86_REG_RAX) & 0xffffffff:08x}"
    out_voice = q(OUT)
    return {"wrapper_hr": hr, "format_validation_passed": entered_init,
            "initializer_reached": entered_init, "wrapper_returned": not at_initializer and error is None,
            "voice_returned": bool(out_voice), "emulator_error": error,
            "fault_pc": hex(u.reg_read(UC_X86_REG_RIP)),
            "fault_target_import": image.import_at_rva(u.reg_read(UC_X86_REG_RIP)),
            "recent_pcs": [hex(x) for x in recent]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dll", type=Path)
    ap.add_argument("inventory", type=Path)
    ap.add_argument("output", type=Path)
    args = ap.parse_args()
    image = Image(args.dll)
    if image.sha256 != DLL_SHA256:
        raise SystemExit("private XAudio2_7.dll SHA mismatch")
    inv = json.loads(args.inventory.read_text())
    formats = []
    seen = set()
    for row in inv["format_tuples"]:
        fmt = tuple(row["tuple"])
        if fmt not in seen:
            seen.add(fmt)
            formats.append((fmt, row["files"]))
    rows = []
    for fmt, count in formats:
        result = call_create(image, fmt, 0x10)
        rows.append({"tuple": list(fmt), "files": count,
                     "music_flag": "0x10", **result})
    out = {"dll_sha256": DLL_SHA256,
        "method": "retail CreateSourceVoice wrapper via Unicorn; PCM initializer substituted, WMA stopped at original initializer entry",
        "limitations": ["No native Windows endpoint/DSP initialization claim.",
                        "Null callback, null send list, null effects, max frequency ratio 2.0.",
                        "WMA HRESULT after native initialization is not observed."],
        "distinct_format_tuples": len(rows), "rows": rows}
    args.output.write_text(json.dumps(out, indent=2) + "\n")
    print(json.dumps({"cases": len(rows), "init_accepted": sum(r["initializer_reached"] for r in rows),
        "errors": sum(bool(r["emulator_error"]) for r in rows), "output": str(args.output)}))


if __name__ == "__main__":
    main()
