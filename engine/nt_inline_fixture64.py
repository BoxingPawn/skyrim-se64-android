#!/usr/bin/env python3
"""Synthetic PE fixture for the NT --inline-leaves contract (ntinline1). Hand-encoded
x86-64, NO game bytes. Every function has a .pdata entry (all are --targets seeds).

Leaves (inlinable at budget 32):
  LA  mov eax,0x21; add rax,rcx; add rcx,7; ret                 (pure register arithmetic)
  LB  push rbx; xor eax,eax; L: add rax,rcx; dec rcx; jnz L;    (own frame, back-edge poll,
      mov rbx,rax; mov [rdi],rbx; pop rbx; ret                   memory store)
  LC  mov rax,[rsp]; ret                                        (reads its own return slot)
  LD  lea rax,[rip+LAND]; mov [rsp],rax; add rcx,5; ret         (OVERWRITES its return slot:
                                                                  mismatch -> nt_bubble64 path)
  LE  test rcx,rcx; jnz NZ; mov r10d,0x77; ret; NZ: add r8,rax; ret
                                                                (two rets; r10 written on ONE
                                                                 path only, never read)
Non-leaf:
  LN  call LA; add rax,1; ret                                   (has a call: never inlined)
  LAND add rdx,rcx; ret                                          (mismatch landing, NT entry)
Callers:
  F1  mov ebx,0x1234; mov r8d,5; call LA; add rax,rcx; call LA; mov [rdi+8],rcx; ret
  F2  mov ecx,10; call LB; add rax,0x100; ret
  F3  call LC; mov rcx,rax; call LC; ret
  F4  mov ebx,0x55; mov r8d,9; call LD; add rax,1; ret          (add rax,1 is skipped natively)
  F5  call LE; ret
  F6  call LN; ret
  F7  sub rsp,0x28; mov [rsp+8],rcx; call LA; add rsp,0x28; ret
"""
import struct

BASE = 0x140000000
TEXT_VA, TEXT_SZ, TEXT_RAW = 0x1000, 0x1000, 0x400
PD_VA, PD_RAW = 0x3000, 0x1400
RD_VA, RD_RAW = 0x4000, 0x1600
IN_VA, OUT_VA, STACK_VA = 0x5000, 0x5100, 0x6000      # in the mapped memory, not file-backed
MEM_SIZE = 0x8000
FILE_SIZE = RD_RAW + 0x200


def _rel32(cur, size, dst):
    return struct.pack('<i', dst - (cur + size))


def imm32(v):
    return struct.pack('<I', v & 0xffffffff)


def build():
    text = bytearray(b'\xcc' * TEXT_SZ)
    info = {}
    fix = []

    def put(name, rva, *chunks):
        off = 0
        for c in chunks:
            if isinstance(c, tuple):            # ('call', target) / ('lea', target), patched later
                fix.append((rva + off, c))
                c = (b'\xe8' if c[0] == 'call' else b'\x48\x8d\x05') + b'\0' * 4
            text[rva - TEXT_VA + off:rva - TEXT_VA + off + len(c)] = c
            off += len(c)
        info[name] = {'rva': rva, 'size': off}

    put('LA', 0x1000, b'\xb8' + imm32(0x21), b'\x48\x01\xc8', b'\x48\x83\xc1\x07', b'\xc3')
    put('LB', 0x1020, b'\x53', b'\x31\xc0',
        b'\x48\x01\xc8', b'\x48\xff\xc9', b'\x75\xf8',          # L: add rax,rcx; dec rcx; jnz L
        b'\x48\x89\xc3', b'\x48\x89\x1f', b'\x5b', b'\xc3')
    put('LC', 0x1040, b'\x48\x8b\x04\x24', b'\xc3')
    put('LD', 0x1060, ('lea', 'LAND'), b'\x48\x89\x04\x24', b'\x48\x83\xc1\x05', b'\xc3')
    put('LE', 0x1080, b'\x48\x85\xc9', b'\x75\x07', b'\x41\xba' + imm32(0x77), b'\xc3',
        b'\x49\x01\xc0', b'\xc3')
    put('LN', 0x10a0, ('call', 'LA'), b'\x48\x83\xc0\x01', b'\xc3')
    put('LAND', 0x10c0, b'\x48\x01\xca', b'\xc3')
    put('F1', 0x1100, b'\xbb' + imm32(0x1234), b'\x41\xb8' + imm32(5), ('call', 'LA'),
        b'\x48\x01\xc8', ('call', 'LA'), b'\x48\x89\x4f\x08', b'\xc3')
    put('F2', 0x1140, b'\xb9' + imm32(10), ('call', 'LB'), b'\x48\x05' + imm32(0x100), b'\xc3')
    put('F3', 0x1160, ('call', 'LC'), b'\x48\x89\xc1', ('call', 'LC'), b'\xc3')
    put('F4', 0x1180, b'\xbb' + imm32(0x55), b'\x41\xb8' + imm32(9), ('call', 'LD'),
        b'\x48\x83\xc0\x01', b'\xc3')
    put('F5', 0x11c0, ('call', 'LE'), b'\xc3')
    put('F6', 0x11e0, ('call', 'LN'), b'\xc3')
    put('F7', 0x1200, b'\x48\x83\xec\x28', b'\x48\x89\x4c\x24\x08', ('call', 'LA'),
        b'\x48\x83\xc4\x28', b'\xc3')
    for at, (kind, tgt) in fix:
        if kind == 'call':
            text[at - TEXT_VA + 1:at - TEXT_VA + 5] = _rel32(at, 5, info[tgt]['rva'])
        else:
            text[at - TEXT_VA + 3:at - TEXT_VA + 7] = _rel32(at, 7, info[tgt]['rva'])
    ranges = sorted((v['rva'], v['rva'] + v['size']) for v in info.values())
    pdata = b''.join(struct.pack('<III', b, e, RD_VA) for b, e in ranges)

    dos = bytearray(0x40)
    dos[:2] = b'MZ'
    struct.pack_into('<I', dos, 0x3c, 0x40)
    peh = b'PE\0\0' + struct.pack('<HHIIIHH', 0x8664, 3, 0, 0, 0, 0xF0, 0)
    opt = bytearray(0xF0)
    struct.pack_into('<H', opt, 0, 0x20b)
    struct.pack_into('<I', opt, 16, info['F1']['rva'])
    struct.pack_into('<Q', opt, 24, BASE)
    struct.pack_into('<I', opt, 32, 0x1000)
    struct.pack_into('<I', opt, 36, 0x200)
    struct.pack_into('<I', opt, 56, MEM_SIZE)
    struct.pack_into('<I', opt, 60, 0x200)
    struct.pack_into('<I', opt, 108, 16)
    struct.pack_into('<II', opt, 112 + 3 * 8, PD_VA, len(pdata))
    sec = bytearray()
    sec += b'.text\0\0\0' + struct.pack('<IIIIIIHHI', TEXT_SZ, TEXT_VA, TEXT_SZ, TEXT_RAW, 0, 0, 0, 0, 0x60000020)
    sec += b'.pdata\0\0' + struct.pack('<IIIIIIHHI', 0x200, PD_VA, 0x200, PD_RAW, 0, 0, 0, 0, 0x40000040)
    sec += b'.rdata\0\0' + struct.pack('<IIIIIIHHI', 0x200, RD_VA, 0x200, RD_RAW, 0, 0, 0, 0, 0x40000040)
    hdr = bytes(dos + peh + opt + sec)
    buf = bytearray(FILE_SIZE)
    buf[:len(hdr)] = hdr
    buf[TEXT_RAW:TEXT_RAW + TEXT_SZ] = text
    buf[PD_RAW:PD_RAW + len(pdata)] = pdata
    buf[RD_RAW] = 0x01                                   # UNWIND_INFO v1, no codes
    return bytes(buf), info


LEAVES = ('LA', 'LB', 'LC', 'LD', 'LE')
INLINED_IN = {'F1': ('LA',), 'F2': ('LB',), 'F3': ('LC',), 'F4': ('LD',), 'F5': ('LE',), 'F7': ('LA',),
              'LN': ('LA',)}


def cases(info):
    """(name, fn, rcx, expect_bubble_when_inlined)"""
    return [('F1', 'F1', 3, 0), ('F2', 'F2', 0, 0), ('F3', 'F3', 0, 0), ('F4', 'F4', 2, 1),
            ('F5z', 'F5', 0, 0), ('F5nz', 'F5', 4, 0), ('F6', 'F6', 6, 0), ('F7', 'F7', 9, 0)]
