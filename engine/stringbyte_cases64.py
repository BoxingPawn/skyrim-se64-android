#!/usr/bin/env python3
"""Unicorn x86-64 oracle for the lifted plain CMPSB/STOSB/LODSB forms.

Usage: stringbyte_cases64.py <directory> [--cases N]. Lifts the three canonical
synthetic encodings (a6/aa/ac + RET) with the production lifter of THIS
directory (asserting they translate with zero untranslated sites), runs each
block in Unicorn x86-64 over randomized full CPU state (16 GPRs, ARITH+DF
flags, 256-byte window, XMM0-15), and writes into the target directory:
bodies.c (generated lifted bodies), input.bin, expected.bin and oracle.json.
No original game bytes: the encodings are the canonical opcode forms matching
the census shapes of sites 0x140a656a2 (cmpsb), 0x140bfe029 (stosb) and
0x140bfe071 (lodsb)."""
import argparse, hashlib, json, random, struct, sys
from pathlib import Path
import capstone, unicorn
from unicorn import x86_const as ux
sys.path.insert(0, str(Path(__file__).resolve().parent))
import lift

BLOCKS = (('cmpsb', 'a6'), ('stosb', 'aa'), ('lodsb', 'ac'))
BASE = 0x1000
WINDOW = 0x200000000
STACK = 0x300000000
STOP = 0x140123456
ARITH = 2261  # CF|PF|AF|ZF|SF|OF, the same bit set as runtime.h
DF = 0x400
WSIZE = 256
INPUT_HEAD = struct.Struct('<I4xQ16Q')  # block index, (pad), seeded rflags, regs[16]
OUTPUT_HEAD = struct.Struct('<16QQ')    # final regs[16], final rflags
UC_REGS = [getattr(ux, 'UC_X86_REG_' + n) for n in
           ('RAX', 'RCX', 'RDX', 'RBX', 'RSP', 'RBP', 'RSI', 'RDI',
            'R8', 'R9', 'R10', 'R11', 'R12', 'R13', 'R14', 'R15')]


class SyntheticImage:
    def __init__(self, data, base=BASE):
        self.data, self.base = data, base
        d = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        d.detail = True
        self.decoder = d

    def decode(self, a):
        return next(self.decoder.disasm(self.data[a - self.base:a - self.base + 15], a, count=1))

    def executable(self, a):
        return self.base <= a < self.base + len(self.data)


def prepare(directory: Path, cases: int):
    directory.mkdir(parents=True, exist_ok=True)
    data = bytearray(16 * len(BLOCKS))
    for index, (_name, hexcode) in enumerate(BLOCKS):
        block = bytes.fromhex(hexcode) + b'\xc3'
        data[index * 16:index * 16 + len(block)] = block
    image = SyntheticImage(bytes(data))
    functions = []
    for index, (name, _hexcode) in enumerate(BLOCKS):
        fn = lift.Function(image, BASE + index * 16, max_span=64)
        if fn.untranslated:
            raise SystemExit('%s did not translate: %r' % (name, dict(fn.untranslated)))
        functions.append((name, fn))
    (directory / 'bodies.c').write_text(
        '#include "runtime.h"\n#include "string_byte64.h"\n'
        + '\n'.join(fn.emit().replace('int %s(SeCpu *c) {' % fn.name,
                                      'int se_strb_%s(SeCpu *c) {' % name, 1)
                    for name, fn in functions) + '\n')
    uc = unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_64)
    for address in (BASE, WINDOW, STACK):
        uc.mem_map(address, 4096)
    uc.mem_write(BASE, bytes(image.data))
    rng = random.Random(0x53545242455933)
    inputs, gold = bytearray(), bytearray()
    for index, (name, _hexcode) in enumerate(BLOCKS):
        for case in range(cases):
            regs = [rng.getrandbits(64) for _ in range(16)]
            regs[4] = STACK
            regs[6] = WINDOW + rng.randrange(1, WSIZE - 1)
            regs[7] = WINDOW + rng.randrange(1, WSIZE - 1)
            flags = 2 | (rng.getrandbits(12) & ARITH) | (DF if case % 2 else 0)
            window = rng.randbytes(WSIZE)
            vectors = rng.randbytes(16 * 16)
            uc.mem_write(WINDOW, window)
            uc.mem_write(STACK, struct.pack('<Q', STOP))
            for reg, value in zip(UC_REGS, regs):
                uc.reg_write(reg, value)
            uc.reg_write(ux.UC_X86_REG_RFLAGS, flags)
            for i in range(16):
                uc.reg_write(getattr(ux, 'UC_X86_REG_XMM%d' % i),
                             int.from_bytes(vectors[i * 16:i * 16 + 16], 'little'))
            uc.emu_start(BASE + index * 16, STOP, count=8)
            if uc.reg_read(ux.UC_X86_REG_RIP) != STOP:
                raise SystemExit('%s case %d did not return' % (name, case))
            inputs += INPUT_HEAD.pack(index, flags, *regs) + window + vectors
            final = [uc.reg_read(reg) for reg in UC_REGS]
            xmm = b''.join(uc.reg_read(getattr(ux, 'UC_X86_REG_XMM%d' % i)).to_bytes(16, 'little')
                           for i in range(16))
            gold += OUTPUT_HEAD.pack(*final, uc.reg_read(ux.UC_X86_REG_RFLAGS)) \
                + uc.mem_read(WINDOW, WSIZE) + xmm
    (directory / 'input.bin').write_bytes(inputs)
    (directory / 'expected.bin').write_bytes(gold)
    meta = {
        'oracle': 'Unicorn ' + unicorn.__version__ + ' x86-64, randomized whole-CPU state',
        'blocks': [{'name': name, 'encoding': hexcode, 'address': hex(BASE + i * 16)}
                   for i, (name, hexcode) in enumerate(BLOCKS)],
        'cases_per_block': cases, 'total_cases': cases * len(BLOCKS),
        'input_sha256': hashlib.sha256(inputs).hexdigest(),
        'expected_sha256': hashlib.sha256(gold).hexdigest(),
        'window': hex(WINDOW), 'window_bytes': WSIZE, 'stack': hex(STACK), 'stop': hex(STOP),
        'seeded_state': '16 GPRs random, RSP=STACK, RSI/RDI inside window, '
                        'rflags bit1|random ARITH|DF alternating, 256B window random, XMM0-15 random',
        'limitations': ['canonical synthetic encodings, not original Skyrim bytes',
                        'single-instruction state equivalence, not a REP/repeat or concurrency proof'],
    }
    (directory / 'oracle.json').write_text(json.dumps(meta, indent=1) + '\n')
    print(json.dumps({'cases': meta['total_cases'], 'oracle': meta['oracle'],
                      'dir': str(directory)}))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('--cases', type=int, default=2048)
    args = parser.parse_args()
    prepare(args.directory, args.cases)
