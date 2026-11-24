#!/usr/bin/env python3
"""ctdfixes_driver_patch64.py: fail-closed driver text patch for SaveGameMaxSize (driver-side,
no NT rebuild required).

Hooks `child_virtual_alloc` in a generated SE64 driver C source so that when GOG 1.6.1179.0
BSWin32SaveDataSystemUtility::vfunc_5 (0x141530df0, return PC 0x141531011, SHA-256 verified)
reserves the 64 MiB uncompressed save buffer via VirtualAlloc(NULL, 0x4000000, MEM_RESERVE,
PAGE_READWRITE), the reservation is raised to 128 MiB (0x8000000) unless opted out via
SE64_CTDFIXES=0.

Works identically for BOTH Tier-0 and NT without rebuilding libse64native.so (pair with
`native_tier64.py --ctdfixes` to also raise the 64 MiB write cap inside Win32FileType::Write
at 0x141532080 and enable the other 5 NT-side Engine Fixes stability/gameplay fixes).

usage: ctdfixes_driver_patch64.py <in.c> <out.c>
"""
import sys

INC_ANCHOR = '#include "vm64.h"\n'
INC_ADD = '#include "se64_ctdfixes64.h"\n'

CALL_OLD = (
    ' uint64_t address=se_winarg(c,0),size=se_winarg(c,1);uint32_t flags=(uint32_t)se_winarg(c,2);if(c->error)return c->error;\n'
    ' /* The VM provider charges exact newly committed pages under its gate.\n'
    '  * Recommit preserves contents and costs zero; never rewrite the caller RIP. */\n'
    ' int rc=se_vm_alloc_import(c,child_process_vm);\n'
)
CALL_NEW = (
    ' (void)se64_ctdfix_virtual_alloc_reserve64(c);\n'
    ' uint64_t address=se_winarg(c,0),size=se_winarg(c,1);uint32_t flags=(uint32_t)se_winarg(c,2);if(c->error)return c->error;\n'
    ' /* The VM provider charges exact newly committed pages under its gate.\n'
    '  * Recommit preserves contents and costs zero; never rewrite the caller RIP. */\n'
    ' int rc=se_vm_alloc_import(c,child_process_vm);\n'
)


def patch(text: str) -> str:
    for needle, want in (
        (INC_ANCHOR, 1),
        (CALL_OLD, 1),
        ('se64_ctdfixes64.h', 0),
        ('se64_ctdfix_virtual_alloc_reserve64', 0),
    ):
        got = text.count(needle)
        if got != want:
            raise SystemExit(
                f'ctdfixes_driver_patch64: anchor count {got} != {want}: {needle[:64]!r}'
            )
    text = text.replace(INC_ANCHOR, INC_ANCHOR + INC_ADD, 1)
    text = text.replace(CALL_OLD, CALL_NEW, 1)
    return text


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit('usage: ctdfixes_driver_patch64.py <in.c> <out.c>')
    src = open(sys.argv[1], 'r', encoding='utf-8').read()
    out = patch(src)
    open(sys.argv[2], 'w', encoding='utf-8').write(out)
    print('ctdfixes_driver_patch64: OK')
