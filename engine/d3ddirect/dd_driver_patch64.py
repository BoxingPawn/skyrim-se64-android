#!/usr/bin/env python3
"""R21 se64-d3ddirect: derive the dd driver text from the integ60 driver text (after gate-first, brpush, bfe,
jobpath, ultratf). Exact anchors, fail closed.
  1. #include "dd_driver64.h" right before se64_ntbridge_tail64 (after the routefast CALL bracket
     se64_ntbridge_call64, which the lane uses as its out-of-line fallback).
  2. se64_nt_bridge_entry64 CALL form: switch on (se64_dd_on64, per-thread re-poll) and a covered kind-1 slot
     -> se64_dd_call64 (which falls back to the unchanged bracket itself); otherwise the unchanged bracket.
Switch off (default): the entry runs one relaxed load + per-thread poll counter more, then the identical
bracket; every guest-visible effect is unchanged.
  dd_driver_patch64.py DRIVER_IN.c DRIVER_OUT.c
"""
import hashlib, sys

def once(text, old, new):
    n = text.count(old)
    if n != 1:
        raise SystemExit(f'anchor count {n} != 1: {old[:90]!r}')
    return text.replace(old, new, 1)

def patch(text):
    if 'dd_driver64.h' in text:
        raise SystemExit('already patched')
    if '#include "brpush64.h"' not in text:
        raise SystemExit('input lacks brpush (integ60 recipe order: gate-first, brpush, bfe, jobpath, ultratf)')
    old = ('static int se64_nt_bridge_entry64(SeCpu*c,uint64_t target,uint64_t resume,uint64_t rsp0){\n'
           ' if(__builtin_expect(resume!=0,1))return se64_ntbridge_call64(c,target,resume);\n'
           ' return se64_ntbridge_tail64(c,target,rsp0);\n}')
    new = ('#define SE64_DD_HAVE_TAIL64 1\n'
           '#include "dd_driver64.h" /* R21 se64-d3ddirect: direct D3D11 lane (call + tail + batch, se64.d3ddirect) */\n'
           'static int se64_nt_bridge_entry64(SeCpu*c,uint64_t target,uint64_t resume,uint64_t rsp0){\n'
           ' /* Wave 39: fused multi-call D3D11 batching (1 brlock + 1 bridge call for 2..16 ops; fail-closed c->r[0]=0). */\n'
           ' if(__builtin_expect(target==SE64_DD_BATCH_THUNK64,0)){\n'
           '  if(__builtin_expect(__atomic_load_n(&se64_dd_state64,__ATOMIC_RELAXED)>0&&resume!=0,1))\n'
           '   return se64_dd_batch_call64(c,resume);\n'
           '  c->r[0]=0;c->rip=resume;return SE_OK;\n'
           ' }\n'
           ' /* Wave 10: frameless leaf tail-branch (0 spills, 0 frame); 2^18 poll runs inside se64_dd_call64/tail64/old_*. */\n'
           ' if(__builtin_expect(__atomic_load_n(&se64_dd_state64,__ATOMIC_RELAXED)>0,1)&&se64_dd_covered64(target)){\n'
           '  if(__builtin_expect(resume!=0,1))return se64_dd_call64(c,target,resume);\n'
           '  return se64_dd_tail64(c,target,rsp0);\n'
           ' }\n'
           ' if(__builtin_expect(resume!=0,1))return se64_dd_old_call64(c,target,resume);\n'
           ' return se64_dd_old_tail64(c,target,rsp0);\n}')
    text = once(text, old, new)
    # Wave 52 (dd23): avoid se_ptr_slow64 + noinline child_startup_cold64 on GetCurrentThreadId (0.55% Workers!)
    old_tid = 'static uint64_t child_fixture_thread(void*raw){SeCpu*c=raw;if(child_dispatch_armed&&c&&c->execution_context&&c->execution_context!=&main_guest_turn)return se_load(c,c->gs_base+0x48,8);return fixture_thread(NULL);}'
    new_tid = 'static inline uint64_t child_fixture_thread(void*raw){SeCpu*c=raw;if(child_dispatch_armed&&c&&c->execution_context&&c->execution_context!=&main_guest_turn)return se_crt_load8_fast64(c,c->gs_base+0x48);return fixture_thread(NULL);}'
    if old_tid in text:
        text = once(text, old_tid, new_tid)
    old_840 = 'return child_startup_cold64(c,1);}'
    new_840 = '{uint32_t tid=(uint32_t)child_fixture_thread(c);if(c->error)return c->error;return se_crt_return(c,tid);}}'
    if old_840 in text:
        text = once(text, old_840, new_840)
    if text.count('{') != text.count('}') or text.count('(') != text.count(')'):
        raise SystemExit('derived driver not balanced')
    return text

if __name__ == '__main__':
    src, dst = sys.argv[1], sys.argv[2]
    out = patch(open(src).read())
    open(dst, 'w').write(out)
    print('d3ddirect driver patch applied sha=%s bytes=%d' % (hashlib.sha256(out.encode()).hexdigest()[:16], len(out)))
