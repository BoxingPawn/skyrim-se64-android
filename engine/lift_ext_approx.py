"""round21:se64-glm-approx RSQRTSS/RCPSS/RSQRTPS/RCPPS statement extension.

APPROXIMATION, declared profile bit-exact with the HOST AMD Ryzen 7 8745HS
(Zen4): these instructions are CPU-specific 12-bit table lookups whose exact
result bits are not architecturally defined. The exact table is derived from
that host CPU and proven equal to the native instructions over ALL 2^32
input patterns by check_approx.c --exhaustive (see approx_zen4_table64.h,
emitted by derive_approx_table.c). Intel CPUs return different bits for
some inputs; do not claim this profile for them.

Guest MXCSR: host probes (rcpprobe/rcpprobe2, o/probe) and the extended
check_approx.c --exhaustive/--generate prove the Zen4 instructions are
completely MXCSR-independent: no sticky flag is ever written (not even for
zero/NaN/Inf/denormal inputs), unmasked exceptions never fault (rcp(+0)
with ZE unmasked survives), DAZ/FTZ never change the output (denormal
inputs are treated as signed zeros regardless of DAZ: rcp -> +-Inf,
rsqrt -> +-Inf; the quantized results are never denormal, so FTZ is a
no-op), and the rounding mode is irrelevant. Therefore no guard: the
table lookup runs for every guest MXCSR state, exactly like native.
rsqrtps/rcpps m128 operands are legacy SSE non-'u' forms: 16-byte aligned
or SE_ALIGNMENT, exactly like addps in lift.py. Scalar m32 sources follow
the base lifter's addss/minss policy (4-byte load, no 16-byte requirement).
"""
from capstone import x86
from lift import Unsupported


def _source_lane0(ins, fn, operand):
    reg = fn.xmm(ins, operand)
    if reg:
        return f'se_lane({reg},0,4)'
    if operand.type == x86.X86_OP_MEM and operand.size in (4, 16):
        # F3 0F 52/53 always consumes m32; some capstone builds label it 16B.
        return f'se_load(c,{fn.addr(ins, operand)},4)'
    raise Unsupported('RSQRTSS/RCPSS source')


def statement(fn, ins):
    n = ins.mnemonic
    if n not in ('rsqrtss', 'rcpss', 'rsqrtps', 'rcpps') or len(ins.operands) != 2:
        return None
    ops = ins.operands
    dst = fn.xmm(ins, ops[0])
    if not dst:
        raise Unsupported('approx SSE destination')
    helper = 'se_zen4_rsqrt' if n.startswith('rsqrt') else 'se_zen4_rcp'
    if n in ('rsqrtss', 'rcpss'):
        right = _source_lane0(ins, fn, ops[1])
        return (f'a={right};{{uint32_t se_r={helper}((uint32_t)a);'
                f'se_setlane({dst},0,4,se_r);}}')
    src = fn.xmm(ins, ops[1])
    if src:
        read = f'memcpy(vb,{src},16);'
    elif ops[1].type == x86.X86_OP_MEM and ops[1].size in (4, 16):
        alignment = f'if(({fn.addr(ins, ops[1])})&15)return c->error=SE_ALIGNMENT;'
        read = alignment + fn.vector_read(ins, ops[1], 'vb', 16)
    else:
        raise Unsupported('RSQRTPS/RCPPS source')
    return (read +
            f'for(unsigned j=0;j<4;++j)se_setlane({dst},j,4,'
            f'{helper}((uint32_t)se_lane(vb,j,4)));')

# Generated code calls se_zen4_rcp/se_zen4_rsqrt from this table header.
HEADERS={'approx_zen4_table64.h':('se_zen4_',)}
