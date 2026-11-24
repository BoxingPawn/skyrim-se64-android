#!/usr/bin/env python3
"""Pinned save-path identities and bounded original descriptor evaluation.

No game, asset, native graphics call, filesystem write or save is executed.
Reports contain addresses/typed descriptors, never original bytes/disassembly.
Dynamic save kind, serializer receiver, rendered pixels and .ess payloads still
need a separate original run. The frame/screenshot producer is not simulated.
"""
from __future__ import annotations
import argparse
import json
from pathlib import Path
import struct

from capstone import x86
from newgame_closure64 import MAIN_SHA as PIN
from pe64 import Image
from vtarget_harvest64 import col_info


def direct_call(image, site, target):
    ins = image.decode(site)
    if (ins.mnemonic != 'call' or len(ins.operands) != 1 or
            ins.operands[0].type != x86.X86_OP_IMM or ins.operands[0].imm != target):
        raise ValueError('original direct-call mismatch at '+hex(site))
    return {'site': hex(site), 'target': hex(target), 'kind': 'direct_call',
            'static_only': True}


def rip_reference(image, site, mnemonic, destination):
    ins = image.decode(site)
    if (ins.mnemonic != mnemonic or len(ins.operands) != 2 or
            ins.operands[destination].type != x86.X86_OP_MEM or
            ins.operands[destination].mem.base != x86.X86_REG_RIP or
            ins.operands[destination].mem.index):
        raise ValueError('original RIP-reference mismatch at '+hex(site))
    return ins.address+ins.size+ins.operands[destination].mem.disp


def indirect_slot(image, site, base, slot, tail=False):
    ins = image.decode(site)
    if (ins.mnemonic != ('jmp' if tail else 'call') or len(ins.operands) != 1 or
            ins.operands[0].type != x86.X86_OP_MEM or
            ins.operands[0].mem.base != base or ins.operands[0].mem.index or
            ins.operands[0].mem.disp != slot*8):
        raise ValueError('original indirect-slot mismatch at '+hex(site))
    return {'site': hex(site), 'slot': slot, 'kind': 'indirect_tail' if tail else 'indirect_call',
            'static_only': True}


def named_vtable(image, address, expected_type, slots):
    col = struct.unpack('<Q', image.read(address-8, 8))[0]
    info = col_info(image, col)
    if not info or info['type'] != expected_type or info['offset']:
        raise ValueError('original vtable RTTI mismatch at '+hex(address))
    for slot, target in slots.items():
        if struct.unpack('<Q', image.read(address+8*slot, 8))[0] != target:
            raise ValueError('original vtable target mismatch at '+hex(address))
    return dict(address=hex(address), type=expected_type, col=hex(col),
                slots={str(k): hex(v) for k, v in slots.items()})


def save_target_identity(image):
    """The singleton initializer stores the exact path-builder vtable.

    This authenticates the original initialized receiver and corrects the old
    'unresolved serializer' label; it does not assert a runtime invocation.
    """
    get = direct_call(image, 0x140611dc7, 0x14152f010)
    cell = rip_reference(image, 0x14152f042, 'lea', 1)
    table = rip_reference(image, 0x14152f073, 'lea', 1)
    stored = rip_reference(image, 0x14152f07a, 'mov', 0)
    if cell != stored:
        raise ValueError('singleton return/store identity mismatch')
    for site in (0x14152f042, 0x14152f073):
        if image.decode(site).operands[0].reg != x86.X86_REG_RAX:
            raise ValueError('singleton address/value register mismatch')
    if image.decode(0x14152f07a).operands[1].reg != x86.X86_REG_RAX:
        raise ValueError('singleton initializer store register mismatch')
    receiver = image.decode(0x140611ddb)
    if (receiver.mnemonic != 'mov' or receiver.operands[0].reg != x86.X86_REG_RCX or
            receiver.operands[1].reg != x86.X86_REG_RAX):
        raise ValueError('singleton this-argument mismatch')
    load = image.decode(0x140611de5)
    if (load.mnemonic != 'mov' or load.operands[0].reg != x86.X86_REG_R10 or
            load.operands[1].type != x86.X86_OP_MEM or
            load.operands[1].mem.base != x86.X86_REG_RAX or
            load.operands[1].mem.index or load.operands[1].mem.disp):
        raise ValueError('singleton vtable receiver mismatch')
    call = indirect_slot(image, 0x140611de8, x86.X86_REG_R10, 2)
    vtable = named_vtable(image, table, '.?AVBSWin32SaveDataSystemUtility@@',
                         {2: 0x141531180, 7: 0x141530c40})
    # Independent continuation: target constructs .ess and appends .tmp.
    name = direct_call(image, 0x14153119c, 0x14152f150)
    suffix_address = rip_reference(image, 0x141531218, 'lea', 1)
    if image.read(suffix_address, 5) != b'.tmp\0':
        raise ValueError('save target suffix mismatch')
    return dict(call=call, getter=get, singleton_cell=hex(cell), vtable=vtable,
                target='0x141531180', role='save filename/directory builder; NOT serializer',
                suffix='.tmp', filename_call=name, original_invocation_verified=False)


def screenshot_descriptor(image, width=320, height=192):
    """Evaluate the original helper through its descriptor construction only.

    A synthetic TLS block supplies its ordinary bookkeeping. Its real format
    switch executes; evaluation stops BEFORE reading the native device. No
    COM method, allocation, renderer or original frame is executed or stubbed.
    """
    from unicorn import Uc, UC_ARCH_X86, UC_MODE_64, UC_HOOK_CODE
    from unicorn.x86_const import (UC_X86_REG_RIP, UC_X86_REG_RSP, UC_X86_REG_RCX,
        UC_X86_REG_RDX, UC_X86_REG_R8, UC_X86_REG_R9, UC_X86_REG_RBP,
        UC_X86_REG_GS_BASE, UC_X86_REG_EFLAGS, UC_X86_REG_MXCSR)
    if not 1 <= width <= 8192 or not 1 <= height <= 8192:
        raise ValueError('bounded synthetic dimensions required')
    start, stop = 0x140e4a0f0, 0x140e4a1df
    call = direct_call(image, 0x140e4a156, 0x140e4df00)
    tls_index_cell = rip_reference(image, 0x140e4a120, 'mov', 1)
    tls_index = struct.unpack('<I', image.read(tls_index_cell, 4))[0]
    if tls_index >= 1024:
        raise ValueError('unexpected pinned initial TLS index')
    stack, tls, vector = 0xa00000000, 0xa10000000, 0xa20000000
    u = Uc(UC_ARCH_X86, UC_MODE_64)
    u.mem_map(image.base, (len(image.data)+4095)&~4095)
    u.mem_write(image.base, image.data)
    for base, size in ((0, 4096), (stack, 0x20000), (tls, 0x10000), (vector, 0x10000)):
        u.mem_map(base, size)
    u.mem_write(0x58, struct.pack('<Q', vector))
    u.mem_write(vector+tls_index*8, struct.pack('<Q', tls))
    rsp = stack+0x18008
    u.mem_write(rsp+0x28, struct.pack('<QQQ', 3, 28, 0))
    for reg, value in ((UC_X86_REG_GS_BASE, 0), (UC_X86_REG_RSP, rsp),
                       (UC_X86_REG_RCX, 0), (UC_X86_REG_RDX, width),
                       (UC_X86_REG_R8, height), (UC_X86_REG_R9, 0),
                       (UC_X86_REG_EFLAGS, 2), (UC_X86_REG_MXCSR, 0x1f80)):
        u.reg_write(reg, value)
    visited = []

    def hook(uc, address, size, context):
        if address == stop:
            uc.emu_stop()
            return
        if not (start <= address < stop or 0x140e4df00 <= address < 0x140e4df59):
            raise ValueError('descriptor evaluation escaped at '+hex(address))
        visited.append(address)

    u.hook_add(UC_HOOK_CODE, hook)
    u.emu_start(start, stop, count=1000)
    if u.reg_read(UC_X86_REG_RIP) != stop:
        raise ValueError('descriptor instruction budget exhausted')
    values = struct.unpack('<11I', u.mem_read(u.reg_read(UC_X86_REG_RBP)-0x29, 44))
    expected = (width, height, 1, 1, 28, 1, 0, 3, 0, 0x30000, 0)
    if values != expected:
        raise ValueError('original descriptor differs from independent profile')
    keys = ('Width', 'Height', 'MipLevels', 'ArraySize', 'Format', 'SampleCount',
            'SampleQuality', 'Usage', 'BindFlags', 'CPUAccessFlags', 'MiscFlags')
    return dict(descriptor=dict(zip(keys, values)), format_helper=call,
                original_instructions=len(visited), start=hex(start), stop_before=hex(stop),
                synthetic_TLS=True, synthetic_dimensions=True, intercepted_native_calls=0,
                original_runtime_texture_verified=False)


def collect(image):
    if image.sha256 != PIN:
        raise ValueError('pinned original GOG image required')
    edges = [direct_call(image, s, t) for s, t in (
        (0x140612240, 0x14060e240), (0x140612253, 0x140607ae0),
        (0x14060e56a, 0x140655570), (0x14060e58e, 0x1414d1560),
        (0x14060e643, 0x1406556f0), (0x1406555fc, 0x140e4b1e0),
        (0x140e4b234, 0x140e4a0f0), (0x14065573c, 0x140e4a6a0),
        (0x140655775, 0x140e4a6f0), (0x140612593, 0x14152fbf0),
        (0x141482ebe, 0x141483090), (0x141483126, 0x1414e9a30),
        (0x141530114, 0x141543240), (0x1415301d4, 0x1415483e0))]
    com = []
    for site, base, slot, method, tail in (
        (0x140e4a1ff, x86.X86_REG_RAX, 5, 'ID3D11Device::CreateTexture2D', False),
        (0x140e4b298, x86.X86_REG_RAX, 47, 'ID3D11DeviceContext::CopyResource', False),
        (0x140e4a6c9, x86.X86_REG_RAX, 14, 'ID3D11DeviceContext::Map', False),
        (0x140e4a705, x86.X86_REG_RAX, 15, 'ID3D11DeviceContext::Unmap', True)):
        com.append(dict(indirect_slot(image, site, base, slot, tail), method=method))
    # Map type READ supplied by the screenshot writer, copied to R9 by Map wrapper.
    kind = image.decode(0x140655730)
    if (kind.mnemonic != 'mov' or kind.operands[0].reg != x86.X86_REG_R8D or
            kind.operands[1].type != x86.X86_OP_IMM or kind.operands[1].imm != 1):
        raise ValueError('save screenshot Map(READ) argument mismatch')
    staging = image.decode(0x1406555f1)
    capture = image.decode(0x14060e560)
    if (staging.mnemonic != 'mov' or staging.operands[0].reg != x86.X86_REG_R8D or
            staging.operands[1].type != x86.X86_OP_IMM or staging.operands[1].imm != 3 or
            capture.mnemonic != 'mov' or capture.operands[0].reg != x86.X86_REG_EDX or
            capture.operands[1].type != x86.X86_OP_IMM or capture.operands[1].imm != 75):
        raise ValueError('save screenshot staging/target selection mismatch')
    codecs = [named_vtable(image, 0x141ac9ed0,
                          '.?AVLZ4Compression@?A0xa1d9a395@@',
                          {1: 0x141530240, 2: 0x1415300f0, 3: 0x1415301b0}),
              named_vtable(image, 0x141ac9ef8,
                          '.?AVZLibCompression@?A0xa1d9a395@@',
                          {1: 0x141530260, 2: 0x141530120, 3: 0x1415301e0})]
    selected = rip_reference(image, 0x14152fc22, 'lea', 1)
    if selected != 0x141ac9ed0:
        raise ValueError('save compression factory LZ4 table mismatch')
    # The earlier image-space pass selects output target 75 and effect 34;
    # its source index is held in ESI and its Render receiver stays dynamic.
    target75 = image.decode(0x141482ea5)
    effect34 = image.decode(0x141482eba)
    if (target75.mnemonic != 'mov' or target75.operands[0].reg != x86.X86_REG_R9D or
            target75.operands[1].type != x86.X86_OP_IMM or target75.operands[1].imm != 75 or
            effect34.mnemonic != 'lea' or effect34.operands[0].reg != x86.X86_REG_EDX or
            effect34.operands[1].type != x86.X86_OP_MEM or
            effect34.operands[1].mem.base != x86.X86_REG_R9 or
            effect34.operands[1].mem.disp != -41):
        raise ValueError('original image-space target/effect selection mismatch')
    return dict(image_sha256=image.sha256, static_relationships_only=True,
                isolated_original_descriptor_instructions_evaluated=True, direct_edges=edges,
                save_target=save_target_identity(image), screenshot_com_calls=com,
                screenshot_map_type=1, screenshot_descriptor=screenshot_descriptor(image),
                compression_vtables=codecs,
                compression_call=indirect_slot(image, 0x14152fcca, x86.X86_REG_RBP, 2),
                thumbnail_producer=dict(entry='0x141482c20', effect_index=34,
                    output_render_target_index=75, source_render_target_runtime_dependent=True,
                    render_call=indirect_slot(image, 0x141483188, x86.X86_REG_RAX, 1),
                    dynamic_receiver_resolved=False, shader_scaling_pixels_verified=False),
                compression_selection_runtime_dependent=True,
                complete_save_graph=False, original_autosave_verified=False,
                original_save_payload_verified=False, android_verified=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    result = collect(Image(args.image))
    args.output.write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps(dict(passed=True, path_builder=result['save_target']['target'],
                         screenshot=result['screenshot_descriptor']['descriptor'],
                         native_calls_executed=0, original_save_verified=False)))


if __name__ == '__main__':
    main()
