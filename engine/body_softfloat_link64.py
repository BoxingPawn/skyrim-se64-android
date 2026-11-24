"""Conditional SoftFloat link support for x87 body DSOs."""
from __future__ import annotations

import shlex


def needs_x87_softfloat(source: str) -> bool:
    return '#include "x87_64.h"' in source or 'se_x87_' in source


def x87_softfloat_link_args(source: str, archive: str | None) -> list[str]:
    """Return private static-archive link flags only for x87-using bodies."""
    if not needs_x87_softfloat(source):
        return []
    if not archive:
        raise ValueError('x87 body requires a PIC SoftFloat archive')
    return [archive, '-Wl,--exclude-libs,ALL']


def make_x87_softfloat_link(source: str, archive: str | None) -> str:
    """Shell-quote x87 archive flags for generated Makefiles."""
    return shlex.join(x87_softfloat_link_args(source, archive))
