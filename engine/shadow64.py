#!/usr/bin/env python3
"""Replay an SE64 v2 shadow capture in Unicorn and compare its boundary state.

The capture is private game-derived data. Keep it under an out-of-tree build or
private worker directory; this tool only reads the capture and original PE.
"""
import argparse
import ctypes as C
import json
import struct
import sys
from pathlib import Path

import pefile
import unicorn
from unicorn import x86_const as ux


class Region(C.Structure):
    _fields_ = [("base", C.c_uint64), ("size", C.c_uint64), ("data", C.c_void_p), ("writable", C.c_int)]


class Cpu(C.Structure):
    _fields_ = [("r", C.c_uint64 * 16), ("rip", C.c_uint64), ("flags", C.c_uint64),
                ("defined_flags", C.c_uint64), ("xmm", (C.c_uint8 * 16) * 16),
                ("regions", C.POINTER(Region)), ("region_count", C.c_size_t), ("steps", C.c_uint64),
                ("step_limit", C.c_uint64), ("error", C.c_int), ("dispatch", C.c_void_p),
                ("call_depth", C.c_uint), ("call_limit", C.c_uint), ("gs_base", C.c_uint64),
                ("platform_context", C.c_void_p), ("cpuid", C.c_void_p), ("xgetbv", C.c_void_p),
                ("last_error", C.c_uint32), ("mxcsr", C.c_uint32), ("execution_context", C.c_void_p),
                ("safepoint", C.c_void_p)]


HEADER = struct.Struct("<8sIIIIIII4xQ")
PAGE_HEADER = struct.Struct("<QII")
GPR_UC = [ux.UC_X86_REG_RAX, ux.UC_X86_REG_RCX, ux.UC_X86_REG_RDX, ux.UC_X86_REG_RBX,
          ux.UC_X86_REG_RSP, ux.UC_X86_REG_RBP, ux.UC_X86_REG_RSI, ux.UC_X86_REG_RDI,
          ux.UC_X86_REG_R8, ux.UC_X86_REG_R9, ux.UC_X86_REG_R10, ux.UC_X86_REG_R11,
          ux.UC_X86_REG_R12, ux.UC_X86_REG_R13, ux.UC_X86_REG_R14, ux.UC_X86_REG_R15]


def read_exact(f, n):
    b = f.read(n)
    if len(b) != n:
        raise ValueError(f"truncated capture: wanted {n} bytes, got {len(b)}")
    return b


def cpu_read(f):
    return Cpu.from_buffer_copy(read_exact(f, C.sizeof(Cpu)))


def apply_cpu(uc, c):
    for reg, val in zip(GPR_UC, c.r):
        uc.reg_write(reg, val)
    uc.reg_write(ux.UC_X86_REG_RIP, c.rip)
    uc.reg_write(ux.UC_X86_REG_EFLAGS, c.flags)
    uc.reg_write(ux.UC_X86_REG_MXCSR, c.mxcsr)
    for i in range(16):
        uc.reg_write(getattr(ux, f"UC_X86_REG_XMM{i}"), int.from_bytes(bytes(c.xmm[i]), "little"))


def compare_cpu(uc, expected):
    for i, reg in enumerate(GPR_UC):
        got = uc.reg_read(reg) & ((1 << 64) - 1)
        if got != expected.r[i]:
            return f"GPR[{i}] expected=0x{expected.r[i]:016x} replay=0x{got:016x}"
    for name, reg, exp in (("RIP", ux.UC_X86_REG_RIP, expected.rip),
                           ("RFLAGS", ux.UC_X86_REG_EFLAGS, expected.flags),
                           ("MXCSR", ux.UC_X86_REG_MXCSR, expected.mxcsr)):
        got = uc.reg_read(reg) & ((1 << 64) - 1)
        if got != exp:
            return f"{name} expected=0x{exp:x} replay=0x{got:x}"
    for i in range(16):
        got = int(uc.reg_read(getattr(ux, f"UC_X86_REG_XMM{i}"))).to_bytes(16, "little")
        exp = bytes(expected.xmm[i])
        if got != exp:
            return f"XMM{i} expected={exp.hex()} replay={got.hex()}"
    return None


def load_capture(path):
    with open(path, "rb") as f:
        magic, version, page_size, page_count, import_count, trace_count, trace_stride, trace_truncated, target = HEADER.unpack(read_exact(f, HEADER.size))
        if magic != b"SE64SHDW" or version != 3 or page_size != 4096:
            raise ValueError(f"unsupported capture header: magic={magic!r}, version={version}, page={page_size}")
        before, after = cpu_read(f), cpu_read(f)
        pages = []
        for _ in range(page_count):
            address, size, write_seen = PAGE_HEADER.unpack(read_exact(f, PAGE_HEADER.size))
            pre = read_exact(f, size)
            post = read_exact(f, size)
            written = read_exact(f, size)
            pages.append((address, write_seen, pre, post, written))
        calls = []
        for _ in range(import_count):
            call_target = struct.unpack("<Q", read_exact(f, 8))[0]
            call_before, call_after = cpu_read(f), cpu_read(f)
            page_count, _ = struct.unpack("<II", read_exact(f, 8))
            call_pages = []
            for _ in range(page_count):
                address, size, _ = PAGE_HEADER.unpack(read_exact(f, PAGE_HEADER.size))
                call_pages.append((address, read_exact(f, size), read_exact(f, size), read_exact(f, size)))
            calls.append((call_target, call_before, call_after, call_pages))
        trace = [struct.unpack("<QQ", read_exact(f, 16)) for _ in range(trace_count)]
        if f.read(1):
            raise ValueError("trailing bytes after capture records")
    return target, before, after, pages, calls, trace, trace_stride, bool(trace_truncated)


def state_hash(uc):
    import struct
    blob = b"".join(struct.pack("<Q", uc.reg_read(reg) & ((1 << 64) - 1)) for reg in GPR_UC)
    blob += struct.pack("<Q", uc.reg_read(ux.UC_X86_REG_EFLAGS))
    blob += b"".join(int(uc.reg_read(getattr(ux, f"UC_X86_REG_XMM{i}"))).to_bytes(16, "little") for i in range(16))
    blob += struct.pack("<I", uc.reg_read(ux.UC_X86_REG_MXCSR))
    h = 1469598103934665603
    for b in blob:
        h = ((h ^ b) * 1099511628211) & ((1 << 64) - 1)
    return h


def replay(capture, image_path, max_instructions, synthetic=False, synthetic_corrupt=False):
    target, before, after, pages, calls, lifted_trace, trace_stride, trace_truncated = load_capture(capture)
    uc = unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_64)
    if synthetic:
        base = 0x140001000
        code = (b"\x48\xb8\x00\x01\x00\x00\x70\x00\x00\x00"  # movabs rax, import
                b"\xff\xd0"  # call rax
                b"\x48\xbb\x0e\x10\x00\x00\x03\x00\x00\x00"  # movabs rbx, data+4110
                b"\x48\x8d\x40\x09"  # lea rax, [rax+9], without changing flags
                b"\x48\x89\x03"  # mov [rbx], rax
                b"\xbb\x00\x00\x00\x00"  # restore contract's initial rbx without changing flags
                b"\xc3")
        if synthetic_corrupt:
            code = code[:25] + b"\x08" + code[26:]
        uc.mem_map(base, 4096, unicorn.UC_PROT_ALL)
        uc.mem_write(base, code)
    else:
        pe = pefile.PE(str(image_path), fast_load=True)
        pe.parse_data_directories(directories=[])
        image = pe.get_memory_mapped_image()
        base = pe.OPTIONAL_HEADER.ImageBase
        image_size = (len(image) + 0xFFF) & ~0xFFF
        uc.mem_map(base, image_size, unicorn.UC_PROT_ALL)
        uc.mem_write(base, image)
    for address, _, pre, _, _ in pages:
        try:
            uc.mem_map(address, 4096, unicorn.UC_PROT_ALL)
        except unicorn.UcError:
            pass
        uc.mem_write(address, pre)
    for call_target, _, _, _ in calls:
        page = call_target & ~0xFFF
        try:
            uc.mem_map(page, 4096, unicorn.UC_PROT_ALL)
        except unicorn.UcError:
            pass
    apply_cpu(uc, before)
    next_call = [0]
    next_trace = [0]
    pc_trace = []
    stopped = [False]
    first_divergence = [None]
    import_memory_differences = []

    def hook(emu, address, size, _):
        pc_trace.append(address)
        if address == after.rip:
            stopped[0] = True
            emu.emu_stop()
            return
        if next_call[0] < len(calls) and address == calls[next_call[0]][0]:
            _, _, call_after, call_pages = calls[next_call[0]]
            for page_address, page_before, page_after, page_written in call_pages:
                got_before = bytes(emu.mem_read(page_address, len(page_before)))
                if any(page_written[i] and got_before[i] != page_before[i] for i in range(len(page_written))):
                    ix = next(i for i in range(len(page_written)) if page_written[i] and got_before[i] != page_before[i])
                    import_memory_differences.append({"address": hex(page_address + ix), "call_target": hex(address)})
                    if first_divergence[0] is None:
                        first_divergence[0] = {"pc": hex(address), "reason": "import input memory differs",
                                               "address": hex(page_address + ix)}
                i = 0
                while i < len(page_written):
                    if not page_written[i]:
                        i += 1
                        continue
                    j = i + 1
                    while j < len(page_written) and page_written[j]:
                        j += 1
                    emu.mem_write(page_address + i, page_after[i:j])
                    i = j
            apply_cpu(emu, call_after)
            next_call[0] += 1
            return
        if next_trace[0] < len(lifted_trace):
            expected_pc, expected_hash = lifted_trace[next_trace[0]]
            if address == expected_pc:
                got_hash = state_hash(emu)
                if got_hash != expected_hash:
                    first_divergence[0] = {"pc": hex(address), "sample": next_trace[0],
                                           "expected_state_hash": f"0x{expected_hash:016x}",
                                           "replay_state_hash": f"0x{got_hash:016x}"}
                    emu.emu_stop()
                    return
                next_trace[0] += 1
            elif trace_stride == 1:
                first_divergence[0] = {"pc": hex(address), "expected_pc": hex(expected_pc),
                                       "sample": next_trace[0], "reason": "instruction path diverged"}
                emu.emu_stop()
                return

    uc.hook_add(unicorn.UC_HOOK_CODE, hook)
    error = None
    try:
        uc.emu_start(before.rip, 0, count=max_instructions)
    except unicorn.UcError as e:
        error = str(e)
    state_diff = compare_cpu(uc, after)
    memory_diffs = []
    for address, written, _, post, write_mask in pages:
        if written:
            got = bytes(uc.mem_read(address, len(post)))
            if any(write_mask[i] and got[i] != post[i] for i in range(len(write_mask))):
                ix = next(i for i in range(len(write_mask)) if write_mask[i] and got[i] != post[i])
                memory_diffs.append({"address": hex(address + ix), "expected": post[ix:ix+16].hex(),
                                     "replay": got[ix:ix+16].hex()})
    result = {"capture": str(capture), "target": hex(target), "replay_instructions": len(pc_trace),
              "last_pc": hex(pc_trace[-1]) if pc_trace else None, "imports_stubbed": next_call[0],
              "imports_recorded": len(calls), "stopped_at_return": stopped[0], "unicorn_error": error,
              "lifted_trace_samples": len(lifted_trace), "lifted_trace_stride": trace_stride,
              "lifted_trace_truncated": trace_truncated, "trace_samples_compared": next_trace[0],
              "state_difference": state_diff, "written_memory_differences": memory_diffs,
              "import_memory_differences": import_memory_differences}
    if state_diff or memory_diffs or error or not stopped[0] or next_call[0] != len(calls) or first_divergence[0]:
        result["status"] = "DIVERGED"
        result["first_divergence"] = first_divergence[0]
        result["diagnostic_frontier"] = {"last_guest_pc": hex(pc_trace[-1]) if pc_trace else None}
    else:
        result["status"] = "MATCH"
        result["first_divergence"] = None if not trace_truncated and next_trace[0] == len(lifted_trace) else "not observed within recorded trace"
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("capture", type=Path)
    p.add_argument("--image", type=Path, default=Path(".work/gog-full/SkyrimSE.exe"))
    p.add_argument("--max-instructions", type=int, default=100_000_000)
    p.add_argument("--synthetic", action="store_true", help="use the contract's paired synthetic x86-64 body")
    p.add_argument("--synthetic-corrupt", action="store_true", help="flip the synthetic LEA immediate to verify first-divergence reporting")
    a = p.parse_args()
    result = replay(a.capture, a.image, a.max_instructions, a.synthetic or a.synthetic_corrupt, a.synthetic_corrupt)
    print(json.dumps(result, indent=2))
    return 0 if result["status"] == "MATCH" else 1


if __name__ == "__main__":
    sys.exit(main())
