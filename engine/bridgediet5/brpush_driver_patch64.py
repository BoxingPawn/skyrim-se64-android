#!/usr/bin/env python3
"""bridgediet5 brpush: route the NT bridge-bank CALL entry's return-address push (se64_ntbridge_call64,
routefast path) through brpush64.h se64_brpush_store64 (direct identity store with a validated per-thread
stack-region cache; exact se_store otherwise). Usage: brpush_driver_patch64.py <in.c> <out.c>
Applied after ptrfast2/gatefirst_driver_patch64.py (region_gates64.h must already be first)."""
import sys
src, dst = sys.argv[1], sys.argv[2]
s = open(src).read()
head = 'static inline __attribute__((always_inline)) int se64_ntbridge_call64(SeCpu*c,uint64_t target,uint64_t resume){\n'
assert s.count(head) == 1, ('call64 head', s.count(head))
i = s.index(head)
j = s.index('\n}\n', i)
body = s[i:j]
old = '  se_store(c,rsp_before-8,resume,8);\n'
assert body.count(old) == 1, ('push site', body.count(old))
body = body.replace(old, '  se64_brpush_store64(c,rsp_before-8,resume); /* bridgediet5 brpush (exact se_store fallback) */\n')
assert '#include "brpush64.h"' not in s
s = s[:i] + '#include "brpush64.h" /* R21 se64-bridgediet5 */\n' + body + s[j:]
# the gate header must precede: brpush64.h uses se_region_gates64 / se_region_gate_slot_of64 / se64_nt_armed64
assert s.index('region_gates64.h') < s.index('#include "brpush64.h"')
assert s.index('#include "nt_driver64.h"') < s.index('#include "brpush64.h"')
open(dst, 'w').write(s)
print('bridgediet5 brpush patch applied')
