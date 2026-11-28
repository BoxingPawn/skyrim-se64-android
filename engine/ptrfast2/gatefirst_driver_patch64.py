#!/usr/bin/env python3
"""ptrfast2 (R21 se64-ptrfast): put region_gates64.h back IN FRONT of managed_identity64.h.

Root cause (nt84..nt88 drivers): managed_identity_recipe64.driver64 PREPENDS
'#include "managed_identity64.h"' (which includes runtime.h) to a text whose first directive was the
gatebr header. runtime.h's se_ptr - the reader of every driver-TU se_load/se_store - was therefore
compiled BEFORE the pthread_rwlock_rdlock/unlock redirect macros existed, so it called the real bionic
rwlock on the per-CPU slot (pthread_rwlock_rdlock@plt straight from se_ptr in the shipped e534d003
driver) and the gatecheap owner reader (default ON since nt69) never ran for driver se_ptr. Semantics
were still exact (writers take every real slot wrlock), only the cost was the full rwlock pair per
guest access (~5 % of every JobThread, ~6-7 % of main). tfrace_audit2's G2 exempted that include
because it only checked WRITERS ('runtime.h only: readers'); gatecheap made the reader redirect matter.

After this patch the whole closure of managed_identity64.h/runtime.h sees the redirect macros. The
only pthread_rwlock_* calls in that closure are runtime.h se_ptr's rdlock/unlock pair (same function,
LIFO) - exactly the reader shape check_gatecheap64/check_ptrfast64 prove. Run-time A/B is the existing
switch: run-dir se64.ptrlockoff (env SE64_PTRLOCK_OFF=1) -> every reader takes the real rdlock again.

Fail-closed: exact anchors, each exactly once, both must be the first two lines.
usage: gatefirst_driver_patch64.py <in.c> <out.c>"""
import sys
MI = '#include "managed_identity64.h"\n'
GATE = '#include "region_gates64.h" /* R21 gatebr1: per-CPU reader gates, must stay the first directive */\n'
NOTE = '#define SE64_REGION_GATES_BEFORE_RUNTIME64 1 /* R21 ptrfast2: runtime.h se_ptr must see the reader redirect */\n'
def patch(text):
    for k in (MI, GATE):
        if text.count(k) != 1:
            raise SystemExit('gatefirst_driver_patch64: anchor count %d != 1: %r' % (text.count(k), k[:50]))
    if 'SE64_REGION_GATES_BEFORE_RUNTIME64' in text:
        raise SystemExit('gatefirst_driver_patch64: already applied')
    if not text.startswith(MI + GATE):
        raise SystemExit('gatefirst_driver_patch64: text does not start with managed_identity64.h + region_gates64.h')
    return GATE + NOTE + MI + text[len(MI + GATE):]
if __name__ == '__main__':
    src = open(sys.argv[1]).read()
    out = patch(src)
    assert out.count('{') == src.count('{') and len(out) == len(src) + len(NOTE)
    open(sys.argv[2], 'w').write(out)
    print('gatefirst_driver_patch64: OK')
