#!/usr/bin/env python3
"""Emit lifted one-instruction bodies for check_rotcarry64.c (RCL/RCR + STD/CLD).

Each encoding is lifted with lift.py (extensions included) as a one-instruction
function; the output is pasted verbatim into check_rotcarry64.c. No original game
bytes: every encoding below is a hand-written canonical form of the census shape."""
import sys
from pathlib import Path
import capstone
sys.path.insert(0, str(Path(__file__).resolve().parent))
import lift

# name, hex, kind  (kind mem => guest RAX is the window base)
FORMS = [
    ('rcl_al_1', 'd0d0', 0), ('rcl_al_cl', 'd2d0', 0), ('rcl_al_7', 'c0d007', 0),
    ('rcl_ax_1', '66d1d0', 0), ('rcl_ax_cl', '66d3d0', 0), ('rcl_ax_9', '66c1d009', 0),
    ('rcl_eax_1', 'd1d0', 0), ('rcl_eax_cl', 'd3d0', 0), ('rcl_eax_33', 'c1d021', 0),
    ('rcl_rax_1', '48d1d0', 0), ('rcl_rax_cl', '48d3d0', 0), ('rcl_rax_65', '48c1d041', 0),
    ('rcr_al_1', 'd0d8', 0), ('rcr_al_cl', 'd2d8', 0), ('rcr_al_9', 'c0d809', 0),
    ('rcr_ax_1', '66d1d8', 0), ('rcr_ax_cl', '66d3d8', 0), ('rcr_ax_17', '66c1d811', 0),
    ('rcr_eax_1', 'd1d8', 0), ('rcr_eax_cl', 'd3d8', 0), ('rcr_eax_33', 'c1d821', 0),
    ('rcr_rax_1', '48d1d8', 0), ('rcr_rax_cl', '48d3d8', 0), ('rcr_rax_65', '48c1d841', 0),
    ('std', 'fd', 0), ('cld', 'fc', 0),
    ('rcl_bptr_rax_cl', 'd310', 1), ('rcr_dptr_rax8_cl', 'd35808', 1),
]


class Image:
    def __init__(self, data, base=0x1000):
        self.data = data; self.base = base
        d = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); d.detail = True
        self.decoder = d

    def decode(self, a):
        return next(self.decoder.disasm(self.data[a - self.base:a - self.base + 15], a, count=1))

    def executable(self, a):
        return self.base <= a < self.base + len(self.data)


def main():
    data = bytearray(len(FORMS) * 32)
    for i, (_n, h, _k) in enumerate(FORMS):
        b = bytes.fromhex(h) + b'\xc3'
        data[i * 32:i * 32 + len(b)] = b
    im = Image(bytes(data))
    emitted = []
    for i, (name, h, _k) in enumerate(FORMS):
        f = lift.Function(im, 0x1000 + i * 32)
        emitted.append(f.emit().replace(f'int {f.name}(SeCpu *c) {{', f'int se_rotc_{name}(SeCpu *c) {{', 1))
    print('\n'.join(emitted))


if __name__ == '__main__':
    main()
