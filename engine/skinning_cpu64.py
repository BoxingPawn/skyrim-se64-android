#!/usr/bin/env python3
"""Generate two authored SSE matrix kernels; no original Havok/game bytes.

Checks composition/aliasing of the existing lifter, not original animation
graph execution or hkQsTransform equivalence. Native references are separately
assembled SSE in check_skinning_cpu64.c.
"""
import argparse
from pathlib import Path
import capstone
import lift


class Image:
    def __init__(self, data, base):
        self.data, self.base = data, base
        self.decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.decoder.detail = True

    def decode(self, address):
        return next(self.decoder.disasm(self.data[address - self.base:address - self.base + 15], address, count=1))


def generate(out):
    # 4x4 transpose: interleave rows, then combine their low/high halves.
    transpose = bytes.fromhex('0f28e0 0f14c1 0f15e1 0f28ea 0f14d3 0f15eb '
                              '0f28c8 0f16c2 0f12d1 0f28dc 0f16dd 0f12ec c3')
    # Blend four float4 rows by four splatted weights; legacy SSE, no FMA.
    blend = bytes.fromhex('0f28ec 0fc6ed00 0f59c5 '
                          '0f28ec 0fc6ed55 0f59cd 0f58c1 '
                          '0f28ec 0fc6edaa 0f59d5 0f58c2 '
                          '0f28ec 0fc6edff 0f59dd 0f58c3 c3')
    functions = []
    for base, data in ((0x1000, transpose), (0x2000, blend)):
        fn = lift.Function(Image(data, base), base)
        assert not fn.untranslated
        functions.append(fn)
    text = '#include "runtime.h"\n' + '\n'.join(f.emit(block_safepoint=False) for f in functions)
    text += '\nint(*se_skinning_cpu_kernels[])(SeCpu*)={' + ','.join(f.name for f in functions) + '};\n'
    text += 'static const unsigned instruction_counts[]={' + ','.join(str(len(f.instructions)) for f in functions) + '};\n'
    out.mkdir(parents=True, exist_ok=True)
    (out / 'skinning_cpu_generated.h').write_text(text)
    # Every mutant is compiled with the unchanged independently assembled
    # native oracle. One changes a transpose lane, one changes multiplication.
    for name, old, new in (('transpose_lane', 'vb+0,4', 'vb+4,4'),
                           ('blend_arithmetic', 'se_fp_scalar(c,SE_FP_MUL32,a,b,&t)', 'se_fp_scalar(c,SE_FP_ADD32,a,b,&t)')):
        assert old in text, name
        (out / ('skinning_cpu_' + name + '.h')).write_text(text.replace(old, new, 1))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    generate(parser.parse_args().output)
