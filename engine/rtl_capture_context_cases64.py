#!/usr/bin/env python3
"""RtlCaptureContext oracle: hand-transcribed x64 capture model under Unicorn.

The model is a separately written transcription of the x64 RtlCaptureContext
semantics declared for this runtime (CONTEXT_FULL|CONTEXT_FLOATING_POINT =
0x10000b, Rip = [rsp], Rsp = rsp+8, Rcx = record pointer, standard user-mode
selectors 33/2b/2b/53/2b/2b, EFlags via pushfq, MxCsr via stmxcsr) extended
with the declared XMM0-15 capture (movdqu stores). It executes as real x86-64
code on Unicorn; the full 0x4d0 guest CONTEXT record it produces is the
expected byte image for check_rtl_capture_context64.c. Synthetic data only,
no original game bytes.
"""
import json
import random
from pathlib import Path

import unicorn
from unicorn import x86_const as ux

IMAGE = 0x10000000
STACK = 0x20000000
PAGE = 0x8000
CTX = STACK + 0x1000
CTX_SIZE = 0x4d0
STOP = IMAGE + 0x800

# x64 capture model (hand-encoded, ntdll RtlCaptureContext transcription
# plus the declared XMM0-15 stores):
#   mov [rcx+0x78],rax            48 89 41 78
#   mov [rcx+0x80],rcx            48 89 89 80 00 00 00
#   mov [rcx+0x88],rdx            48 89 91 88 00 00 00
#   mov [rcx+0x90],rbx            48 89 99 90 00 00 00
#   lea rax,[rsp+8]               48 8D 44 24 08
#   mov [rcx+0x98],rax            48 89 81 98 00 00 00
#   mov [rcx+0xa0],rbp            48 89 A9 A0 00 00 00
#   mov [rcx+0xa8],rsi            48 89 B1 A8 00 00 00
#   mov [rcx+0xb0],rdi            48 89 B9 B0 00 00 00
#   mov [rcx+0xb8],r8             4C 89 81 B8 00 00 00
#   mov [rcx+0xc0],r9             4C 89 89 C0 00 00 00
#   mov [rcx+0xc8],r10            4C 89 91 C8 00 00 00
#   mov [rcx+0xd0],r11            4C 89 99 D0 00 00 00
#   mov [rcx+0xd8],r12            4C 89 A1 D8 00 00 00
#   mov [rcx+0xe0],r13            4C 89 A9 E0 00 00 00
#   mov [rcx+0xe8],r14            4C 89 B1 E8 00 00 00
#   mov [rcx+0xf0],r15            4C 89 B9 F0 00 00 00
#   mov rax,[rsp]                 48 8B 04 24
#   mov [rcx+0xf8],rax            48 89 81 F8 00 00 00
#   mov dword [rcx+0x30],10000Bh  C7 81 30 00 00 00 0B 00 10 00
#   stmxcsr [rcx+0x34]            0F AE 99 34 00 00 00
#   pushfq; pop rax               9C 58
#   mov [rcx+0x44],eax            89 81 44 00 00 00
#   mov word [rcx+0x38],33h       66 C7 81 38 00 00 00 33 00
#   mov word [rcx+0x3a],2Bh       66 C7 81 3A 00 00 00 2B 00
#   mov word [rcx+0x3c],2Bh       66 C7 81 3C 00 00 00 2B 00
#   mov word [rcx+0x3e],53h       66 C7 81 3E 00 00 00 53 00
#   mov word [rcx+0x40],2Bh       66 C7 81 40 00 00 00 2B 00
#   mov word [rcx+0x42],2Bh       66 C7 81 42 00 00 00 2B 00
#   movdqu [rcx+0x1a0+16*k],xmmk  F3 [44] 0F 7F /r
#   ret                           C3
MODEL = bytes.fromhex(
    '48894178'
    '48898980000000'
    '48899188000000'
    '48899990000000'
    '488d442408'
    '48898198000000'
    '4889a9a0000000'
    '4889b1a8000000'
    '4889b9b0000000'
    '4c8981b8000000'
    '4c8989c0000000'
    '4c8991c8000000'
    '4c8999d0000000'
    '4c89a1d8000000'
    '4c89a9e0000000'
    '4c89b1e8000000'
    '4c89b9f0000000'
    '488b0424'
    '488981f8000000'
    'c781300000000b001000'
    '0fae9934000000'
    '9c58'
    '898144000000'
    '66c781380000003300'
    '66c7813a0000002b00'
    '66c7813c0000002b00'
    '66c7813e0000005300'
    '66c781400000002b00'
    '66c781420000002b00'
    'f30f7f81a0010000'
    'f30f7f89b0010000'
    'f30f7f91c0010000'
    'f30f7f99d0010000'
    'f30f7fa1e0010000'
    'f30f7fa9f0010000'
    'f30f7fb100020000'
    'f30f7fb910020000'
    'f3440f7f8120020000'
    'f3440f7f8930020000'
    'f3440f7f9140020000'
    'f3440f7f9950020000'
    'f3440f7fa160020000'
    'f3440f7fa970020000'
    'f3440f7fb180020000'
    'f3440f7fb990020000'
    'c3'
)
GPRS = [ux.UC_X86_REG_RAX, ux.UC_X86_REG_RCX, ux.UC_X86_REG_RDX, ux.UC_X86_REG_RBX,
        ux.UC_X86_REG_RSP, ux.UC_X86_REG_RBP, ux.UC_X86_REG_RSI, ux.UC_X86_REG_RDI,
        ux.UC_X86_REG_R8, ux.UC_X86_REG_R9, ux.UC_X86_REG_R10, ux.UC_X86_REG_R11,
        ux.UC_X86_REG_R12, ux.UC_X86_REG_R13, ux.UC_X86_REG_R14, ux.UC_X86_REG_R15]
XMM = [getattr(ux, 'UC_X86_REG_XMM%d' % i) for i in range(16)]

RSP_OFFSETS = (0x808, 0x908, 0xa08, 0x1880, 0x1988, 0x2a08, 0x3f08, 0x58,
               0x868, 0xf08, 0x2508, 0x3880)
RETS = (0x7001000780, 0x14153cba0, 0x14153cc10, 0x14153cba5, 0x140000000,
        0x14153cba0, 0x7001000788, 0x14153cc10, 0x140cf90d0, 0x1412b3ec0,
        0x141326900, 0x7001000780)
FLAG_SEEDS = (0x246, 0x002, 0x897, 0x044, 0x213, 0x0C5, 0x802, 0x244, 0x066,
              0x093, 0x247, 0x042)
MXCSR_SEEDS = (0x1f80, 0x1f81, 0x1f80, 0x0940, 0x1f80, 0x1f84, 0x8040, 0x1f80,
               0x1f82, 0x1f80, 0x0000, 0x1f88)


def run_case(uc, regs, flags, mxcsr, xmm, rsp, ret):
    uc.mem_write(IMAGE, MODEL)
    uc.mem_write(CTX, bytes([0x5a]) * CTX_SIZE)
    uc.mem_write(rsp, ret.to_bytes(8, 'little'))
    uc.reg_write(ux.UC_X86_REG_MXCSR, mxcsr)
    for reg, v in zip(GPRS, regs):
        uc.reg_write(reg, v)
    uc.reg_write(ux.UC_X86_REG_RSP, rsp)
    uc.reg_write(ux.UC_X86_REG_RFLAGS, flags)
    for reg, v in zip(XMM, xmm):
        uc.reg_write(reg, int.from_bytes(v, 'little'))
    # The model's trailing `ret` would jump into the unmapped guest return
    # address; stop right before it (count=46 executes every store) and
    # verify RIP sits on the ret opcode.
    uc.emu_start(IMAGE, STOP, count=46)
    assert uc.reg_read(ux.UC_X86_REG_RIP) == IMAGE + len(MODEL) - 1
    return uc.mem_read(CTX, CTX_SIZE)


def main():
    uc = unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_64)
    uc.mem_map(IMAGE, PAGE)
    uc.mem_map(STACK, 0x4000)
    rng = random.Random(0x53453634524C4341)
    gprs, xs, expected, effective_flags, effective_mxcsr = [], [], [], [], []
    for k in range(12):
        regs = [rng.getrandbits(64) | 1 for _ in range(16)]
        regs[1] = CTX
        regs[4] = STACK + RSP_OFFSETS[k]
        xmm = [bytes(rng.getrandbits(8) for _ in range(16)) for _ in range(16)]
        uc.reg_write(ux.UC_X86_REG_MXCSR, MXCSR_SEEDS[k])
        uc.reg_write(ux.UC_X86_REG_RFLAGS, FLAG_SEEDS[k])
        # Unicorn normalizes RFLAGS (bit 1 is fixed); seed the C contract with
        # the effective emulated values so byte equality stays exact.
        eff_flags = uc.reg_read(ux.UC_X86_REG_RFLAGS) & 0xffffffff
        eff_mxcsr = uc.reg_read(ux.UC_X86_REG_MXCSR)
        record = run_case(uc, regs, eff_flags, eff_mxcsr, xmm,
                          STACK + RSP_OFFSETS[k], RETS[k])
        gprs.append(regs)
        xs.append(b''.join(xmm))
        effective_flags.append(eff_flags)
        effective_mxcsr.append(eff_mxcsr)
        expected.append(bytes(record))
        assert record[0x30:0x34] == (0x10000b).to_bytes(4, 'little')
        assert record[0xf8:0x100] == RETS[k].to_bytes(8, 'little')
        assert record[0x98:0xa0] == (STACK + RSP_OFFSETS[k] + 8).to_bytes(8, 'little')
        assert record[0x80:0x88] == CTX.to_bytes(8, 'little')
        assert record[0x44:0x48] == eff_flags.to_bytes(4, 'little')
        assert record[0x34:0x38] == eff_mxcsr.to_bytes(4, 'little')
    lines = [
        '/* Generated by rtl_capture_context_cases64.py: Unicorn x64 capture-model',
        ' * oracle cases. Synthetic data only; no original game bytes. */',
        '#ifndef SE64_RTL_CAPTURE_CONTEXT_CASES64_H',
        '#define SE64_RTL_CAPTURE_CONTEXT_CASES64_H',
        '#define SE_RTL_CC_CASES 12',
        'static const uint64_t se_rtl_cc_gpr[SE_RTL_CC_CASES][16] = {',
    ]
    for regs in gprs:
        lines.append('{' + ','.join('UINT64_C(0x%x)' % v for v in regs) + '},')
    lines.append('};')
    lines.append('static const uint32_t se_rtl_cc_flags[SE_RTL_CC_CASES] = {' +
                 ','.join('UINT32_C(0x%x)' % v for v in effective_flags) + '};')
    lines.append('static const uint32_t se_rtl_cc_mxcsr[SE_RTL_CC_CASES] = {' +
                 ','.join('UINT32_C(0x%x)' % v for v in effective_mxcsr) + '};')
    lines.append('static const uint64_t se_rtl_cc_ret[SE_RTL_CC_CASES] = {' +
                 ','.join('UINT64_C(0x%x)' % v for v in RETS) + '};')
    lines.append('static const uint8_t se_rtl_cc_xmm[SE_RTL_CC_CASES][256] = {')
    for blob in xs:
        lines.append('{' + ','.join('0x%02x' % b for b in blob) + '},')
    lines.append('};')
    lines.append('static const uint8_t se_rtl_cc_expected[SE_RTL_CC_CASES][1232] = {')
    for blob in expected:
        lines.append('{' + ','.join('0x%02x' % b for b in blob) + '},')
    lines.append('};')
    lines.append('#endif')
    out = Path(__file__).with_name('rtl_capture_context_cases64.h')
    out.write_text('\n'.join(lines) + '\n')
    import hashlib
    print(json.dumps({'cases': 12, 'oracle': 'unicorn x64 hand-transcribed RtlCaptureContext model',
                      'model_bytes': len(MODEL), 'expected_sha256': hashlib.sha256(
                          b''.join(expected)).hexdigest(),
                      'cases_header': out.name}))


if __name__ == '__main__':
    main()
