"""REP MOVSW/MOVSD/MOVSQ with 64-bit addressing (exact encodings only), rep_movs64.h.
Root 2026-11-01: the original copies with F3 48 A5 at 0x1402aff73 during the new-game load."""

HEADERS = {'rep_movs64.h': ('se_rep_movs64(',)}
_FORMS = {b'\x66\xf3\xa5': 2, b'\xf3\xa5': 4, b'\xf3\x48\xa5': 8}


def statement(fn, ins):
    size = _FORMS.get(bytes(ins.bytes))
    if size is None or ins.addr_size != 8 or not ins.mnemonic.startswith('rep movs'):
        return None
    return f'if(se_rep_movs64(c,{size}))return c->error;'
