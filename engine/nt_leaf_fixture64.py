#!/usr/bin/env python3
"""Synthetic PE fixture for the NT --leaf-targets / --itail-fast contract (R21 ntleaf1).

Hand-built PE32+ layout, NO game bytes. .text holds a leaf region without any .pdata
coverage below and above the .pdata functions; the generator fixpoint must discover the
leaves reached by direct call / direct tail jump and bound them at the next unwind start.

  P0  .text start, tiny .pdata seed (anchors text_lo at the first leaf)
  L4  leaf (reached only by L3's tail)
  L3  leaf, `jmp L4` backward = a real tail (outside its own extent)
  L1  leaf reached by A1's call
  L2  leaf reached by A1's call; L2b is ADJACENT (starts at L2's last byte + 1) and never
      called: never discovered, never emitted, and L2's body must not contain it
  L5  leaf with no ret falling into ADJACENT L5b (inside the leaf extent: the body must
      INCLUDE L5b, faithful to hardware)
  L6  leaf ending in `jmp P2`: P2 is the next unwind start -> a tail to a NON-NT target
      (must keep the nt_tail_dispatch64 route)
  A1  .pdata root: calls L1, L2, L5, L6, L7 and midA4 (an address INSIDE A4's .pdata
      range: the fixpoint must filter it; the site keeps se_call)
  A2  .pdata: `jmp rcx` indirect tail host -- rcx = A4 (NT entry, fast path) or P2
  A4  .pdata NT-entry itail target; midA4 = A4+5 is a valid instruction boundary
  P3  .pdata seed: `jmp L3` backward tail into a leaf (the census's hot direct tail case)
  L7  leaf with no ret immediately before P2 (control flow leaves the extent at the next
      unwind start: must be INELIGIBLE, never emitted)
  P2  .pdata function far away, NOT a target (non-NT itail/tail target)

step 2 (--data-code-pointers): .rdata/.data code pointers seed the leaf fixpoint
  L9   leaf, 16-byte aligned, reached ONLY through a .rdata code pointer (vtable style)
  L10  leaf at 0x1125 (NOT 16-aligned), preceded by int3 padding -> accepted by the
       padding rule; reached only through a .rdata code pointer
  L11  leaf, 16-byte aligned, reached only through a .DATA code pointer
  T    FALSE candidate: 0x1150 is 16-byte aligned and pointed at by .rdata, but it is a
       mid-instruction address (inside L8's movabs imm64). It MUST be added (plausible
       start) and entering it MUST still be exact: it decodes `mov eax,5; ret` -- the
       same bytes hardware would run -- and nothing dispatches to it unless something
       jumps exactly there
  L8   container leaf hosting T inside its movabs immediate; never called, never pointed
       at -> never emitted
  X46  0x1146: inside L8, NOT 16-aligned, preceded by a 0x90 nop (not int3/ret padding)
       -> REJECTED by the plausibility filter even though a .rdata slot points at it
  V1   .pdata seed: `mov rax,[rip+slotA]; call rax; ret` -- the virtual-call case: with
       --data-code-pointers L9 is an NT entry and the icall binds through
       nt_lookup_fast64 (0 dispatches); without it the call keeps se_call (1 dispatch)
"""
import struct

BASE = 0x140000000
TEXT_VA, TEXT_SZ, TEXT_RAW = 0x1000, 0x7000, 0x400
PD_VA, PD_RAW = 0x9000, 0x7600
RD_VA, RD_RAW = 0xA000, 0x7800          # UNWIND_INFO blobs (+ step-2 code pointers)
DA_VA, DA_RAW = 0xB000, 0x7A00          # .data (step-2 code pointers)
IN_VA, OUT_VA, STACK_VA = 0x8000, 0x8100, 0x9000
MEM_SIZE = 0x10000


def _rel32(cur, size, dst):
    d = dst - (cur + size)
    assert -0x80000000 <= d < 0x80000000
    return struct.pack('<i', d)


def build():
    """Return (pe_bytes, info dict of function -> rva/size)."""
    text = bytearray(b'\xcc' * TEXT_SZ)
    info = {}

    def put(name, rva, *chunks):
        off = 0
        for c in chunks:
            text[rva - TEXT_VA + off:rva - TEXT_VA + off + len(c)] = c
            off += len(c)
        info[name] = {'rva': rva, 'size': off}
        return rva + off

    def imm32(v):
        return struct.pack('<I', v & 0xffffffff)

    # ---- leaf region below the .pdata seeds --------------------------------
    put('P0', 0x1000, b'\xb8' + imm32(0x99), b'\xc3')                       # mov eax,0x99; ret
    l4 = 0x1010
    put('L4', l4, b'\xb9' + imm32(0x54), b'\x48\x05' + imm32(0x40), b'\xc3')
    l3 = 0x1030
    put('L3', l3, b'\xba' + imm32(0x43), b'\xe9' + _rel32(l3 + 5, 5, l4))    # jmp L4 (backward tail)
    l1 = 0x1050
    put('L1', l1, b'\xb8' + imm32(0x21), b'\x48\x01\xc8', b'\xc3')           # mov eax; add rax,rcx; ret
    l2 = 0x1070
    l2_end = put('L2', l2, b'\xb9' + imm32(0x31), b'\x48\x31\xc0', b'\xc3')
    put('L2b', l2_end, b'\xb9' + imm32(0x32), b'\xc3')                       # ADJACENT, never called
    l5 = 0x1090
    l5_end = put('L5', l5, b'\xb8' + imm32(0x55), b'\x48\x01\xd0')           # NO ret
    put('L5b', l5_end, b'\xb9' + imm32(0x66), b'\xc3')                       # ADJACENT fall-through
    p2 = 0x6000
    l6 = 0x10B0
    put('L6', l6, b'\xb8' + imm32(0x56), b'\xe9' + _rel32(l6 + 5, 5, p2))    # jmp P2 (tail, non-NT)
    # ---- step 2: leaves reached only through .rdata/.data code pointers -----
    l9 = 0x10D0
    put('L9', l9, b'\xb8' + imm32(0x91), b'\xc3')                            # 16-aligned
    l10 = 0x1125
    assert text[l10 - TEXT_VA - 1] == 0xCC, 'L10 must be preceded by int3 padding'
    put('L10', l10, b'\xb8' + imm32(0xA0), b'\xc3')                          # padding rule
    l8 = 0x1140
    # movabs at 0x114B; imm i3 lands at T=0x1150 (16-aligned, mid-instruction)
    t_mid = 0x1150
    put('L8', l8, b'\xb8' + imm32(0x88), b'\x90' * 6,
        b'\x48\xb8' + bytes((0x90, 0x90, 0x90, 0xB8, 0x05, 0x00, 0x00, 0x00)), b'\xc3')
    assert l8 + 0xB == 0x114B and text[t_mid - TEXT_VA] == 0xB8, 'T must sit mid-movabs'
    assert text[t_mid - TEXT_VA + 5] == 0xC3
    info['T'] = {'rva': t_mid}
    info['X46'] = {'rva': 0x1146}                                            # rejected (see header)
    l11 = 0x1170
    put('L11', l11, b'\xb8' + imm32(0xB0), b'\xc3')                          # .data pointer only
    # ---- .pdata functions ---------------------------------------------------
    a1 = 0x1200
    a1_end = put('A1', a1,
                 b'\xb9' + imm32(0x11),                    # mov ecx,0x11
                 b'\x48\x8b\x06',                          # mov rax,[rsi]
                 b'\x48\x05' + imm32(0x100),               # add rax,0x100
                 b'\xe8' + _rel32(a1 + 14, 5, l1),         # call L1
                 b'\xe8' + _rel32(a1 + 19, 5, l2),         # call L2
                 b'\xe8' + _rel32(a1 + 24, 5, l5),         # call L5
                 b'\xe8' + _rel32(a1 + 29, 5, l6),         # call L6
                 b'\xe8' + _rel32(a1 + 34, 5, 0),          # call L7  (patched)
                 b'\xe8' + _rel32(a1 + 39, 5, 0),          # call midA4 (patched)
                 b'\x48\x89\x07',                          # mov [rdi],rax
                 b'\xb8' + imm32(0x77),                    # mov eax,0x77
                 b'\xc3')                                  # ret
    a2 = 0x1240
    a2_end = put('A2', a2, b'\x48\x8b\x06', b'\x48\x01\xc8', b'\xff\xe1')    # jmp rcx
    a4 = 0x1270
    a4_end = put('A4', a4, b'\xb9' + imm32(0x44), b'\x48\x05' + imm32(0x200), b'\xc3')
    p3 = 0x12A0
    p3_end = put('P3', p3, b'\xba' + imm32(0x33), b'\xe9' + _rel32(p3 + 5, 5, l3))  # jmp L3 (backward tail)
    v1 = 0x12E0
    rdata_slots = RD_VA + 0x40
    v1_end = put('V1', v1,
                 b'\x48\x8b\x05' + _rel32(v1, 7, rdata_slots),           # mov rax,[rip+slotA]
                 b'\xff\xd0',                                            # call rax (virtual call)
                 b'\xc3')
    l7 = p2 - 0x10
    l7_end = put('L7', l7, b'\xb8' + imm32(0x57), b'\x90' * (p2 - l7 - 5))   # NO ret -> falls into P2
    assert l7_end == p2, 'L7 must end exactly at P2'
    p2_end = put('P2', p2, b'\xb9' + imm32(0x42), b'\x48\x05' + imm32(0x400), b'\xc3')

    def patch(at, dst):
        text[at - TEXT_VA + 1:at - TEXT_VA + 5] = _rel32(at, 5, dst)
    patch(a1 + 34, l7)
    patch(a1 + 39, a4 + 5)
    info['midA4'] = {'rva': a4 + 5}

    ranges = [(info['P0']['rva'], info['P0']['rva'] + info['P0']['size']),
              (a1, a1_end), (a2, a2_end), (a4, a4_end), (p3, p3_end), (p2, p2_end),
              (v1, v1_end)]
    pdata = b''.join(struct.pack('<III', b, e, RD_VA) for b, e in ranges)

    dos = bytearray(0x40)
    dos[:2] = b'MZ'
    struct.pack_into('<I', dos, 0x3c, 0x40)
    peh = b'PE\0\0' + struct.pack('<HHIIIHH', 0x8664, 4, 0, 0, 0, 0xF0, 0)
    opt = bytearray(0xF0)
    struct.pack_into('<H', opt, 0, 0x20b)
    struct.pack_into('<I', opt, 16, a1)
    struct.pack_into('<Q', opt, 24, BASE)
    struct.pack_into('<I', opt, 32, 0x1000)
    struct.pack_into('<I', opt, 36, 0x200)
    struct.pack_into('<I', opt, 56, DA_VA + 0x200)
    struct.pack_into('<I', opt, 60, 0x200)
    struct.pack_into('<I', opt, 108, 16)
    struct.pack_into('<II', opt, 112 + 3 * 8, PD_VA, len(pdata))
    sec = bytearray()
    sec += b'.text\0\0\0' + struct.pack('<IIIIIIHHI', TEXT_SZ, TEXT_VA, TEXT_SZ, TEXT_RAW, 0, 0, 0, 0, 0x60000020)
    sec += b'.pdata\0\0' + struct.pack('<IIIIIIHHI', 0x200, PD_VA, 0x200, PD_RAW, 0, 0, 0, 0, 0x40000040)
    sec += b'.rdata\0\0' + struct.pack('<IIIIIIHHI', 0x200, RD_VA, 0x200, RD_RAW, 0, 0, 0, 0, 0x40000040)
    sec += b'.data\0\0\0' + struct.pack('<IIIIIIHHI', 0x200, DA_VA, 0x200, DA_RAW, 0, 0, 0, 0, 0xC0000040)
    hdr = bytes(dos + peh + opt + sec)
    assert len(hdr) <= 0x200
    buf = bytearray(b'\0' * (DA_RAW + 0x200))
    buf[:len(hdr)] = hdr
    buf[TEXT_RAW:TEXT_RAW + TEXT_SZ] = text
    buf[PD_RAW:PD_RAW + len(pdata)] = pdata
    buf[RD_RAW] = 0x01                                    # UNWIND_INFO v1, flags 0, 0 codes
    # .rdata/.data code-pointer slots (absolute VAs; slotA is V1's virtual-call target)
    slots_rdata = [(l9, True), (t_mid, True), (a4 + 5, False), (p2, False),
                   (0x99, False), (l10, True), (info['X46']['rva'], False)]
    slots_data = [(l11, True)]
    for i, (rva, _acc) in enumerate(slots_rdata):
        struct.pack_into('<Q', buf, RD_RAW + 0x40 + 8 * i, BASE + rva)
    for i, (rva, _acc) in enumerate(slots_data):
        struct.pack_into('<Q', buf, DA_RAW + 0x40 + 8 * i, BASE + rva)
    info['pdata'] = ranges
    return bytes(buf), info


def targets(info):
    """--targets seeds: the .pdata roots (midA4/P2 deliberately absent)."""
    return [info[k]['rva'] for k in ('P0', 'A1', 'A2', 'A4', 'P3', 'V1')]


if __name__ == '__main__':
    import sys
    from pathlib import Path
    d = Path(sys.argv[1] if len(sys.argv) > 1 else '.')
    d.mkdir(parents=True, exist_ok=True)
    pe, info = build()
    (d / 'leaf.exe').write_bytes(pe)
    (d / 'targets.txt').write_text(''.join('%x\n' % (BASE + t) for t in targets(info)))
    print('leaf.exe %d bytes; %s' % (len(pe), {k: hex(BASE + v['rva']) for k, v in info.items() if 'rva' in v}))
