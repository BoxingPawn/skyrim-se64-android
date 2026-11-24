#!/usr/bin/env python3
"""Run only the pinned original LZ4 encoder under independent x86 Unicorn.

Synthetic data, a private mapped image and stack/TEB, and separately modeled
standard memory imports. Never starts the game or accesses its save files.
Only synthetic compressed blocks and a metadata receipt leave the oracle.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct

from pe64 import Image
from newgame_closure64 import MAIN_SHA
from unicorn import Uc, UC_ARCH_X86, UC_MODE_64, UC_HOOK_CODE
from unicorn.x86_const import (UC_X86_REG_RIP, UC_X86_REG_RSP, UC_X86_REG_RAX,
    UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8, UC_X86_REG_R9,
    UC_X86_REG_GS_BASE, UC_X86_REG_EFLAGS, UC_X86_REG_MXCSR)

STACK, SOURCE, PACKED, RET, TEB = (0x920000000, 0x930000000, 0x940000000, 0x960000000, 0x980000000)
THUNK = 0x7001000000
SIZES = (0, 1, 4, 12, 13, 31, 255, 1024, 4096, 65535, 65536, 131073, 2097275)


def payload(pattern, size):
    rng, result = 0x12345678, bytearray(size)
    for i in range(size):
        rng = (rng ^ (rng << 13)) & 0xffffffff
        rng = (rng ^ (rng >> 17)) & 0xffffffff
        rng = (rng ^ (rng << 5)) & 0xffffffff
        result[i] = (0 if pattern == 0 else i % 251 if pattern == 1 else
                     rng & 255 if pattern == 2 else (i % 17 if i//4096 % 3 else rng & 255))
    return bytes(result)


def run(image, output):
    if image.sha256 != MAIN_SHA:
        raise ValueError('pinned original GOG image required')
    source = Path(__file__).resolve().parent
    if output.resolve() == source or source in output.resolve().parents:
        raise ValueError('oracle output must be outside source tree')
    data, imports = bytearray(image.data), {}
    for dll in image.imports():
        for symbol in dll['symbols']:
            target = THUNK+16*len(imports)
            imports[target] = symbol['name']
            struct.pack_into('<Q', data, int(symbol['iat'], 0)-image.base, target)
    u = Uc(UC_ARCH_X86, UC_MODE_64)
    u.mem_map(image.base, (len(data)+4095)&~4095)
    u.mem_write(image.base, bytes(data))
    for address, size in ((STACK, 0x200000), (SOURCE, 0x300000), (PACKED, 0x300000),
                          (RET, 0x1000), (TEB, 0x1000), (THUNK, 0x3000)):
        u.mem_map(address, size)
    u.mem_write(TEB+8, struct.pack('<QQ', STACK+0x200000, STACK))
    row_source_size, row_bound, memory_calls = 0, 0, 0

    def memory_hook(uc, address, size, context):
        nonlocal memory_calls
        name = imports.get(address)
        dst, arg, length = (uc.reg_read(r) for r in (UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_R8))
        if name not in ('memcpy', 'memmove', 'memset') or length > 0x300000:
            raise ValueError('out-of-profile original codec import '+str(name))
        def readable(ptr, count):
            return ((SOURCE <= ptr <= SOURCE+row_source_size and count <= SOURCE+row_source_size-ptr) or
                    (STACK <= ptr <= STACK+0x200000 and count <= STACK+0x200000-ptr) or
                    (PACKED <= ptr <= PACKED+row_bound and count <= PACKED+row_bound-ptr))
        def writable(ptr, count):
            return ((STACK <= ptr <= STACK+0x200000 and count <= STACK+0x200000-ptr) or
                    (PACKED <= ptr <= PACKED+row_bound and count <= PACKED+row_bound-ptr))
        if not writable(dst, length) or name != 'memset' and not readable(arg, length):
            raise ValueError('original codec memory import outside declared buffers')
        if name == 'memcpy' and length and dst < arg+length and arg < dst+length:
            raise ValueError('unexpected memcpy overlap')
        if length:
            uc.mem_write(dst, bytes([arg & 255])*length if name == 'memset' else bytes(uc.mem_read(arg, length)))
        rsp = uc.reg_read(UC_X86_REG_RSP)
        resume = struct.unpack('<Q', uc.mem_read(rsp, 8))[0]
        uc.reg_write(UC_X86_REG_RAX, dst)
        uc.reg_write(UC_X86_REG_RSP, rsp+8)
        uc.reg_write(UC_X86_REG_RIP, resume)
        memory_calls += 1

    def finish(uc, address, size, context):
        uc.emu_stop()

    u.hook_add(UC_HOOK_CODE, memory_hook, begin=THUNK, end=THUNK+0x2fff)
    u.hook_add(UC_HOOK_CODE, finish, begin=RET, end=RET)
    blocks = bytearray(struct.pack('<II', 0x344c5345, 52))
    for pattern in range(4):
        for size in SIZES:
            row_source_size, row_bound = size, size+size//255+16
            u.mem_write(STACK, bytes(0x200000))
            if size:
                u.mem_write(SOURCE, payload(pattern, size))
            u.mem_write(PACKED, b'\xa5'*(row_bound+64))
            rsp = STACK+0x200000-0x108
            u.mem_write(rsp, struct.pack('<Q', RET))
            u.mem_write(rsp+0x28, struct.pack('<Q', row_bound))
            for reg, value in ((UC_X86_REG_GS_BASE, TEB), (UC_X86_REG_RSP, rsp),
                    (UC_X86_REG_RCX, 0x970000000), (UC_X86_REG_RDX, SOURCE),
                    (UC_X86_REG_R8, size), (UC_X86_REG_R9, PACKED),
                    (UC_X86_REG_EFLAGS, 2), (UC_X86_REG_MXCSR, 0x1f80)):
                u.reg_write(reg, value)
            u.emu_start(0x1415300f0, RET, count=500000000)
            count = u.reg_read(UC_X86_REG_RAX)
            if (u.reg_read(UC_X86_REG_RIP) != RET or u.reg_read(UC_X86_REG_RSP) != rsp+8 or
                    not 0 < count <= row_bound or bytes(u.mem_read(PACKED+row_bound, 64)) != b'\xa5'*64):
                raise ValueError('original encoder did not return inside its declared profile')
            blocks.extend(struct.pack('<III', pattern, size, count))
            blocks.extend(u.mem_read(PACKED, count))
    output.write_bytes(blocks)
    receipt = dict(image_sha256=image.sha256, original_entry='0x1415300f0',
                   oracle='original x86-64 instructions under Unicorn', rows=52,
                   standard_memory_import_calls=memory_calls,
                   output_sha256=hashlib.sha256(blocks).hexdigest(),
                   original_game_or_save_executed=False)
    output.with_suffix('.json').write_text(json.dumps(receipt, indent=2)+'\n')
    return receipt


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--image', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    args = p.parse_args()
    print(json.dumps(run(Image(args.image), args.output)))


if __name__ == '__main__':
    main()
