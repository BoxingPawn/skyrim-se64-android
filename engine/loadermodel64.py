"""Static mirror of the two runtime loaders for the AOT body bundle.

`body_bundle64.h: se_body_bundle_load_locked64()` and the checksum overlay's
`initialize_base()` (checksum_overlay64.py) are plain code: the only values they
consume are the exported functions' return values.  This module decodes exactly
those few accessor bodies with capstone (adrp/add/movz/movk, optional ldr of the
GOT/literal) so a shipped library can be admitted/refused *without a device*.
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from elfstatic64 import Elf64  # noqa: E402

import capstone  # noqa: E402

SYMS = ('se_body_bundle_find64', 'se_body_bundle_find_label64',
        'se_body_bundle_runtime_sha256', 'se_body_bundle_nearest64',
        'se_body_bundle_count64', 'se_body_bundle_label_count64',
        'se_body_bundle_identity64')


class Unresolved(Exception):
    pass


def _dis(e, name):
    addr, code = e.code(name, 64)
    if code is None:
        return None, []
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    md.detail = False
    return addr, list(md.disasm(bytes(code), addr))


def const_return(e, name):
    """Decode `return <imm>;` or `return "<literal>";` (and the two-instruction
    pointer forms) from an exported accessor.  Raises Unresolved otherwise."""
    addr, ins = _dis(e, name)
    if addr is None:
        raise Unresolved('%s: symbol missing' % name)
    x0 = 0
    x0_known = False
    for insn in ins:
        m = insn.mnemonic
        op = insn.op_str
        if m == 'adrp':
            dst, imm = [p.strip() for p in op.split(',')]
            if dst != 'x0':
                raise Unresolved('%s: adrp into %s' % (name, dst))
            x0 = int(imm.lstrip('#'), 0)
            x0_known = False
        elif m == 'add' and x0 is not None:
            parts = [p.strip() for p in op.split(',')]
            if parts[0] != 'x0' or parts[1] != 'x0':
                raise Unresolved('%s: add shape %s' % (name, op))
            x0 = (x0 + int(parts[2].lstrip('#'), 0)) & 0xffffffffffffffff
            x0_known = True
        elif m in ('movz', 'movn', 'mov') and op.startswith('x0, #'):
            x0 = int(op.split(',')[1].strip().lstrip('#'), 0)
            x0_known = True
        elif m == 'mov' and op.startswith('w0, #'):
            x0 = int(op.split(',')[1].strip().lstrip('#'), 0)
            x0_known = True
        elif m == 'movz' and op.startswith('w0, #'):
            x0 = int(op.split(',')[1].strip().lstrip('#'), 0)
            x0_known = True
        elif m == 'movk':
            parts = [p.strip() for p in op.split(',')]
            if parts[0] not in ('x0', 'w0'):
                raise Unresolved('%s: movk %s' % (name, op))
            imm = int(parts[1].lstrip('#'), 0)
            shift = int(parts[2].replace('lsl', '').strip().lstrip('#'), 0) if len(parts) > 2 else 0
            x0 = (x0 & ~(0xffff << shift)) | (imm << shift)
            x0_known = True
        elif m in ('ret', 'br'):
            break
        elif m == 'nop':
            continue
        else:
            raise Unresolved('%s: unhandled %s %s' % (name, m, op))
    if not x0_known and not ins:
        raise Unresolved('%s: no code' % name)
    # a pointer form is a rodata address in a PT_LOAD; verify and read as cstring
    txt = e.cstring_at(x0)
    if x0 and txt is not None and len(txt) == 64 and all(c in '0123456789abcdef' for c in txt):
        return txt
    return x0


def is_hex64(v):
    return isinstance(v, str) and len(v) == 64 and all(c in '0123456789abcdef' for c in v)
