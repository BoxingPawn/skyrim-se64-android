#!/usr/bin/env python3
"""Synthetic PE fixture for check_nt_tsoacq64.py (--tso atomic-acqrel). Hand-built PE32+,
NO game bytes: three .pdata leaf functions whose only purpose is guest memory traffic of
every width/alignment class the TSO accessors handle (inputs rsi=IN, rdi=OUT, rcx=offset
0..15 so aligned AND misaligned/cold paths run, rdx=seed).

  F1  scalar 1/2/4/8-byte loads+stores, naturally aligned and [base+rcx] misaligned
  F2  16-byte movups/movdqa loads+stores (aligned halves path, misaligned cold path)
  F3  RMW add, XCHG, LOCK XADD, MFENCE, push/pop, INC byte, SUB dword in IN,
      LOCK CMPXCHG (the seq_cst / full-barrier mappings must be untouched by the mode)
Bytes = `gcc -c` of the intel-syntax listing kept next to each blob (assembled once).
"""
import struct

BASE = 0x140000000
TEXT_VA, TEXT_SZ, TEXT_RAW = 0x1000, 0x1000, 0x400
PD_VA, PD_RAW = 0x3000, 0x1400
RD_VA, RD_RAW = 0x4000, 0x1600
IN_VA, OUT_VA, STACK_VA = 0x6000, 0x6200, 0x7000
MEM_SIZE = 0x8000

FUNCS = [
    # F1: mov al,[rsi]; mov [rdi],al; mov ax,[rsi+1]; mov [rdi+1],ax; mov eax,[rsi+3];
    #     mov [rdi+3],eax; mov rax,[rsi+8]; mov [rdi+16],rax; mov rdx,[rsi+rcx];
    #     mov [rdi+rcx+32],rdx; mov edx,[rsi+rcx+1]; mov [rdi+rcx+41],edx;
    #     mov [rdi+rcx+50],dx; movzx eax,word [rsi+rcx+5]; add rax,rdx; ret
    ('F1', 0x1000, '8a068807668b4601668947018b4603894703488b460848894710488b140e4889540f20'
                   '8b540e0189540f296689540f320fb7440e054801d0c3'),
    # F2: movups xmm0,[rsi+rcx]; movups [rdi+rcx+64],xmm0; movdqa xmm1,[rsi+16];
    #     movdqa [rdi+96],xmm1; movq rax,xmm0; movups xmm2,[rsi+rcx+7];
    #     movups [rdi+rcx+113],xmm2; movq rdx,xmm2; ret
    ('F2', 0x1040, '0f10040e0f11440f40660f6f4e10660f7f4f6066480f7ec00f10540e070f11540f71'
                   '66480f7ed2c3'),
    # F3: mov rax,rdx; add [rdi+128],rax; xchg [rdi+136],rax; lock xadd [rdi+144],rdx;
    #     mfence; push rax; mov rax,[rdi+136]; pop r8; add rax,r8;
    #     inc byte [rdi+rcx+150]; sub dword [rsi+rcx+40],7; mov edx,[rsi+rcx+40];
    #     lock cmpxchg [rdi+152],rdx; ret
    ('F3', 0x1080, '4889d04801878000000048878788000000f0480fc197900000000faef050488b8788'
                   '00000041584c01c0fe840f96000000836c0e28078b540e28f0480fb19798000000c3'),
]


def build():
    text = bytearray(b'\xcc' * TEXT_SZ)
    info, ranges = {}, []
    for name, rva, hx in FUNCS:
        b = bytes.fromhex(hx)
        text[rva - TEXT_VA:rva - TEXT_VA + len(b)] = b
        info[name] = {'rva': rva, 'size': len(b)}
        ranges.append((rva, rva + len(b)))
    pdata = b''.join(struct.pack('<III', b, e, RD_VA) for b, e in ranges)
    dos = bytearray(0x40)
    dos[:2] = b'MZ'
    struct.pack_into('<I', dos, 0x3c, 0x40)
    peh = b'PE\0\0' + struct.pack('<HHIIIHH', 0x8664, 3, 0, 0, 0, 0xF0, 0)
    opt = bytearray(0xF0)
    struct.pack_into('<H', opt, 0, 0x20b)
    struct.pack_into('<I', opt, 16, ranges[0][0])
    struct.pack_into('<Q', opt, 24, BASE)
    struct.pack_into('<I', opt, 32, 0x1000)
    struct.pack_into('<I', opt, 36, 0x200)
    struct.pack_into('<I', opt, 56, RD_VA + 0x1000)
    struct.pack_into('<I', opt, 60, 0x200)
    struct.pack_into('<I', opt, 108, 16)
    struct.pack_into('<II', opt, 112 + 3 * 8, PD_VA, len(pdata))
    sec = bytearray()
    sec += b'.text\0\0\0' + struct.pack('<IIIIIIHHI', TEXT_SZ, TEXT_VA, TEXT_SZ, TEXT_RAW, 0, 0, 0, 0, 0x60000020)
    sec += b'.pdata\0\0' + struct.pack('<IIIIIIHHI', 0x200, PD_VA, 0x200, PD_RAW, 0, 0, 0, 0, 0x40000040)
    sec += b'.rdata\0\0' + struct.pack('<IIIIIIHHI', 0x200, RD_VA, 0x200, RD_RAW, 0, 0, 0, 0, 0x40000040)
    hdr = bytes(dos + peh + opt + sec)
    assert len(hdr) <= 0x200
    buf = bytearray(b'\0' * (RD_RAW + 0x200))
    buf[:len(hdr)] = hdr
    buf[TEXT_RAW:TEXT_RAW + TEXT_SZ] = text
    buf[PD_RAW:PD_RAW + len(pdata)] = pdata
    buf[RD_RAW] = 0x01                                    # UNWIND_INFO v1, no codes
    return bytes(buf), info


def cfg_header():
    return ''.join('#define NT_TSOACQ_%s64 UINT64_C(0x%x)\n' % (k, v) for k, v in (
        ('BASE', BASE), ('MEM', MEM_SIZE), ('TEXT_RAW', TEXT_RAW), ('TEXT_VA', TEXT_VA),
        ('TEXT_SZ', TEXT_SZ), ('IN_VA', IN_VA), ('OUT_VA', OUT_VA), ('STACK_VA', STACK_VA))) + \
        ''.join('#define NT_TSOACQ_FN_%s64 UINT64_C(0x%x)\n' % (n, BASE + r) for n, r, _ in FUNCS)
