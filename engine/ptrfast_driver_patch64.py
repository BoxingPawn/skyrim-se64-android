#!/usr/bin/env python3
"""ptrfast (R21 se64-opus-ptrfast): hand the driver's region-gate reader ops (region_gates64.h
se_region_gate_rdlock_ext64/unlock_ext64 = gatecheap owner reader) to the d3d11 guest bridge DSO
from a load-time constructor, so the bridge's gate scope / per-access readers on the main thread use
the Dekker owner flag instead of bionic rdlock/unlock. Requires a bridge exporting
se64_d3d11_bridge_set_gate_ops64 (agent/se64-opus-ptrfast-bridge). Fail-closed text patch.
usage: ptrfast_driver_patch64.py <in.c> <out.c>"""
import sys
ANCHOR = '#include "d3d11/guest_bridge_api.h"\n'
GLUE = r'''/* R21 ptrfast: bridge gate readers = driver gatecheap readers (installed before any guest thread). */
extern int se64_d3d11_bridge_set_gate_ops64(int (*)(pthread_rwlock_t *), int (*)(pthread_rwlock_t *));
__attribute__((constructor)) static void se64_ptrfast_install64(void) {
    int rc = se64_d3d11_bridge_set_gate_ops64(se_region_gate_rdlock_ext64, se_region_gate_unlock_ext64);
    fprintf(stderr, "nt64 ptrfast bridge_gate_ops=%d\n", rc);
}
'''
def patch(text):
    for k, n in ((ANCHOR, 1), ('se64_ptrfast_install64', 0), ('#include "region_gates64.h"', 1)):
        if text.count(k) != n:
            raise SystemExit('ptrfast_driver_patch64: anchor count %d != %d: %r' % (text.count(k), n, k[:60]))
    if not text.startswith('#include "region_gates64.h"'):
        raise SystemExit('ptrfast_driver_patch64: region_gates64.h must be the first directive')
    return text.replace(ANCHOR, ANCHOR + GLUE, 1)
if __name__ == '__main__':
    src = open(sys.argv[1]).read()
    open(sys.argv[2], 'w').write(patch(src))
    print('ptrfast_driver_patch64: OK')
