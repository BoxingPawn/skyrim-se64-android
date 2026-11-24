"""PUSHFQ/POPFQ for the declared long-mode Windows user profile (CPL=3,
IOPL=0, IF=1, VM=VIF=VIP=0). Runtime arithmetic flags may omit fixed bits;
PUSHFQ materializes a complete canonical RFLAGS image, not just ARITH.

Intel SDM Vol 2, PUSHF/PUSHFD/PUSHFQ and POPF/POPFD/POPFQ:
* PUSHFQ clears RF/VM in the image, bit 1 is 1, reserved bits read as zero.
* POPFQ cannot change IF/IOPL at CPL3/IOPL0, ignores RF/VM/VIF/VIP and
  reserved source bits, and writes status flags, DF, NT, ID (also TF/AC in
  hardware). RF is cleared on completion.
* TF or AC in the current context, or requested by POPFQ, is an explicit
  pre-effect SE_TARGET boundary: single-step/#AC delivery is not implemented.
  Nonzero IOPL or virtual interrupt state in the CURRENT context also stops.
  Source IF/IOPL/VM/VIF/VIP are ignored, not privilege faults.

Both stack accesses fault before register/flag changes. Only canonical 9C/9D
are claimed; 16-bit and prefixed forms stay rejected. No SeCpu ABI change.
Native x86 reference and synthetic production-body checks: check_flagstack64.c.
"""

# CF PF AF ZF SF OF DF NT ID; fixed IF and reserved bit1 are supplied on read.
_IMAGE = 'UINT64_C(0x204cd5)'
_FIXED = 'UINT64_C(0x202)'
# TF, IOPL, VM, AC, VIF, VIP are outside the declared current-state profile.
_OUTSIDE = 'UINT64_C(0x1e3100)'


def statement(fn, ins):
    raw = bytes(ins.bytes)
    if ins.operands or raw not in (b'\x9c', b'\x9d'):
        return None
    if ins.mnemonic not in ('pushfq', 'popfq'):
        return None
    preflight = f'if(c->flags&{_OUTSIDE})return c->error=SE_TARGET;'
    if ins.mnemonic == 'pushfq':
        return (preflight + f'a=c->r[4]-UINT64_C(8);'
                f'se_store(c,a,(c->flags&{_IMAGE})|{_FIXED},8);'
                'if(c->error)return c->error;c->r[4]=a;')
    return (preflight + 't=se_load(c,c->r[4],8);if(c->error)return c->error;'
            'if(t&UINT64_C(0x40100))return c->error=SE_TARGET; /* TF/AC delivery */'
            f'c->flags=(t&{_IMAGE})|{_FIXED};'
            f'c->defined_flags|={_IMAGE}|{_FIXED};c->r[4]+=UINT64_C(8);')
