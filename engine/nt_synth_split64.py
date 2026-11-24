"""Synthetic chained-fragment split function for --merge-fragments verification (no game bytes).

Builds a minimal PE32+ whose only function is split hot/cold MSVC-style:

    parent  (VA 0x140001100): switch on cl -> cases 0/1 local, cases 2/3 reached by direct
                              conditional jumps into a chained fragment 20 KiB away
    fragment(VA 0x140006000): the two cold case blocks + ret, .pdata RUNTIME_FUNCTION with
                              UNW_FLAG_CHAININFO whose chaininfo slot holds the INLINE parent
                              RUNTIME_FUNCTION (the real Skyrim layout, verified 27,991x)

Distance 0x4f00 > 16 KiB: the UNMERGED window cannot reach the fragment, so the two jumps
compile to nt_tail_dispatch64 (channel C); --merge-fragments must turn them into local gotos
inside one nt_ function that computes eax = 0x11110000 + 5 + cl for cl = 0..3.

Usage: nt_synth_split64.py <out.exe>
"""
import struct, sys

BASE = 0x140000000


def build(path):
    P_VA, F_VA = BASE + 0x1100, BASE + 0x6000
    parent = bytearray(b'\xB8' + struct.pack('<I', 0x11110000))       # mov eax, 0x11110000
    je = {}
    for imm in (2, 3):
        parent += bytes([0x80, 0xF9, imm])                            # cmp cl, imm
        je[imm] = len(parent) + 2
        parent += b'\x0F\x84\x00\x00\x00\x00'                         # je rel32 (patched)
    parent += bytes([0x80, 0xF9, 0x01])                               # cmp cl, 1
    jz = len(parent) + 1
    parent += b'\x74\x00'                                             # jz rel8 (patched)
    case0 = len(parent); parent += bytes([0x83, 0xC0, 0x05, 0xC3])    # add eax,5; ret
    case1 = len(parent); parent += bytes([0x83, 0xC0, 0x06, 0xC3])    # add eax,6; ret
    struct.pack_into('<i', parent, je[2], F_VA - (P_VA + je[2] + 4))
    struct.pack_into('<i', parent, je[3], (F_VA + 4) - (P_VA + je[3] + 4))
    struct.pack_into('<b', parent, jz, case1 - (jz + 1))
    frag = bytes([0x83, 0xC0, 0x07, 0xC3,                             # case2: add eax,7; ret
                  0x83, 0xC0, 0x08, 0xC3])                            # case3: add eax,8; ret
    P_END, F_END = P_VA + len(parent), F_VA + len(frag)
    U1, U2, PD = 0x9000, 0x9010, 0xA000                               # RVAs inside .text
    u1 = bytes([1, 0, 0, 0])                                          # ver 1, no flags, 0 codes
    u2 = bytes([0x21, 0, 0, 0]) + struct.pack('<III', 0x1100, P_END - BASE, U1)  # chaininfo parent
    pdata = struct.pack('<IIIIII', 0x1100, P_END - BASE, U1, 0x6000, F_END - BASE, U2)

    vsize = 0xB200
    text = bytearray(vsize)
    def put(rva, b): text[rva - 0x1000:rva - 0x1000 + len(b)] = b
    put(0x1100, bytes(parent)); put(0x6000, frag); put(U1, u1); put(U2, u2); put(PD, pdata)

    salign, falign = 0x1000, 0x200
    size_hdr, raw_ptr = 0x400, 0x400
    size_img = 0x1000 + ((vsize + salign - 1) & ~(salign - 1))
    dos = bytearray(0x80)
    dos[0:2] = b'MZ'
    struct.pack_into('<I', dos, 0x3C, 0x80)
    coff = struct.pack('<HHIIIHH', 0x8664, 1, 0, 0, 0, 240, 0x22)
    oh = struct.pack('<HBBIIIII', 0x20B, 14, 0, len(text), 0, 0, 0x1100, 0x1000)
    oh += struct.pack('<Q', BASE)
    oh += struct.pack('<II', salign, falign)
    oh += struct.pack('<HHHH', 6, 0, 0, 0)
    oh += struct.pack('<HHI', 6, 0, 0)
    oh += struct.pack('<III', size_img, size_hdr, 0)
    oh += struct.pack('<HH', 3, 0)
    oh += struct.pack('<QQQQ', 0x100000, 0x1000, 0x100000, 0x1000)
    oh += struct.pack('<II', 0, 16)
    dirs = [(0, 0)] * 16
    dirs[3] = (PD, 2 * 12)                                            # IMAGE_DIRECTORY_ENTRY_EXCEPTION
    for rva, size in dirs:
        oh += struct.pack('<II', rva, size)
    sec = struct.pack('<8sIIIIIIHHI', b'.text\0\0\0', vsize, 0x1000, vsize, raw_ptr, 0, 0, 0, 0, 0x60000020)
    img = bytes(dos) + b'PE\0\0' + coff + oh + sec
    img += b'\0' * (size_hdr - len(img)) + bytes(text)
    open(path, 'wb').write(img)
    print('wrote %s (%d bytes): parent %#x..%#x fragment %#x..%#x distance %#x'
          % (path, len(img), P_VA, P_END, F_VA, F_END, F_VA - P_VA))


if __name__ == '__main__':
    build(sys.argv[1] if len(sys.argv) > 1 else 'synth-split.exe')
