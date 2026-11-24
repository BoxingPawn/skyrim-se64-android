"""Plain and REPE/REPNE SCAS at widths 1/2/4/8, 64-bit addressing (exact
encodings only, house style of lift_ext_strloops/lift_ext_repmovs), scas64.h.

Retained bundle27 lift-stop audit (se64-vb-liftstops): the scasd stop group
(sites 0x140708ec4 root 0x140708e91, 0x14160dce0 root 0x14160dce0) was the
only architecturally valid user-mode form among the 87 retained stops with no
lifter claim. Only the fixed-register canonical forms are claimed: addr_size==8,
segment-free, displacement-free [RDI], no extra prefixes beyond the exact
REP/REPNE/operand-size bytes listed below, so no operand shape can be
misclaimed."""

HEADERS = {'scas64.h': ('se_scas64(', 'se_rep_scas64(')}

_PLAIN = {
    b'\xae': 1, b'\x66\xaf': 2, b'\xaf': 4, b'\x48\xaf': 8,
}
_REP = {
    b'\xf3\xae': (1, 1), b'\xf2\xae': (1, 0),
    b'\x66\xf3\xaf': (2, 1), b'\x66\xf2\xaf': (2, 0),
    b'\xf3\xaf': (4, 1), b'\xf2\xaf': (4, 0),
    b'\xf3\x48\xaf': (8, 1), b'\xf2\x48\xaf': (8, 0),
}
_NAMES = {1: 'scasb', 2: 'scasw', 4: 'scasd', 8: 'scasq'}


def statement(fn, ins):
    raw = bytes(ins.bytes)
    if ins.addr_size != 8:
        return None
    size = _PLAIN.get(raw)
    if size is not None:
        if ins.mnemonic != _NAMES[size]:
            return None
        return f'if(se_scas64(c,{size}))return c->error;'
    form = _REP.get(raw)
    if form is not None:
        size, repe = form
        if ins.mnemonic != ('repe ' if repe else 'repne ') + _NAMES[size]:
            return None
        return f'if(se_rep_scas64(c,{size},{1 if repe else 0}))return c->error;'
    return None
