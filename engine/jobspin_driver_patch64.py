#!/usr/bin/env python3
"""R21 se64-opus-jobspin: fail-closed text patch for an existing derived driver
(e.g. driver-ptrfast.c, pre- or post-qolfix):
  Wires se64_jobspin_nap_us64() / se64_jobspin_sleep_us64() / se64_jobspin_reset_tls64()
  into se64_tf_sleep64() for both SwitchToThread and non-limiter Sleep(0), while keeping
  limsleep (0x140e46258) first and completely intact.

usage: jobspin_driver_patch64.py <in.c> <out.c>
"""
import sys

MARKER = 'se64_jobspin_nap_us64()'

SWITCH_OLD = (
    ' if(api==SE_SLEEP64_SWITCH){\n'
    '  /* R21 loadfast1 token \'stt\' in se64.jobwake: SwitchToThread gets the Sleep(0) shape - offer the\n'
)
SWITCH_NEW = (
    ' if(api==SE_SLEEP64_SWITCH){\n'
    '  /* R21 se64-opus-jobspin: opt-in adaptive backoff for sustained SwitchToThread spin storms. */\n'
    '  unsigned nap_us=se64_jobspin_nap_us64();\n'
    '  if(nap_us){\n'
    '   int dropped=se64_nt_tf_block64(c);\n'
    '   int rc=se64_jobspin_sleep_us64(nap_us);\n'
    '   if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;\n'
    '   if(rc)return c->error=SE_TARGET;\n'
    '   return se_crt_return(c,0);\n'
    '  }\n'
    '  /* R21 loadfast1 token \'stt\' in se64.jobwake: SwitchToThread gets the Sleep(0) shape - offer the\n'
)

MS_OLD = (
    ' if(ms){\n'
    '  int dropped=se64_nt_tf_block64(c);\n'
)
MS_NEW = (
    ' if(ms){\n'
    '  se64_jobspin_reset_tls64();\n'
    '  int dropped=se64_nt_tf_block64(c);\n'
)

SLEEP0_TAIL_OLD = (
    '  if(turn&&turn->process&&__atomic_load_n(&turn->process->waiters,__ATOMIC_SEQ_CST))dropped=se64_nt_tf_block64(c);\n'
    '  sched_yield();\n'
    '  if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;\n'
    ' }\n'
    ' return se_crt_return(c,0);\n'
    '}'
)
SLEEP0_TAIL_NEW = (
    '  unsigned nap_us=se64_jobspin_nap_us64();\n'
    '  if(nap_us){\n'
    '   dropped=se64_nt_tf_block64(c);\n'
    '   int rc=se64_jobspin_sleep_us64(nap_us);\n'
    '   if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;\n'
    '   if(rc)return c->error=SE_TARGET;\n'
    '   return se_crt_return(c,0);\n'
    '  }\n'
    '  if(turn&&turn->process&&__atomic_load_n(&turn->process->waiters,__ATOMIC_SEQ_CST))dropped=se64_nt_tf_block64(c);\n'
    '  sched_yield();\n'
    '  if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;\n'
    ' }\n'
    ' return se_crt_return(c,0);\n'
    '}'
)


def once(text, old, new, label):
    n = text.count(old)
    if n != 1:
        raise ValueError(f'jobspin_driver_patch64: {label} anchor count {n} != 1')
    return text.replace(old, new, 1)


def patch(text):
    if MARKER in text:
        raise ValueError('jobspin_driver_patch64: already patched (se64_jobspin_nap_us64 present)')
    if '#include "events.h"' not in text:
        raise ValueError('jobspin_driver_patch64: events.h include missing')
    text = once(text, SWITCH_OLD, SWITCH_NEW, 'SwitchToThread branch')
    text = once(text, MS_OLD, MS_NEW, 'Sleep(ms>0) branch')
    text = once(text, SLEEP0_TAIL_OLD, SLEEP0_TAIL_NEW, 'Sleep(0) tail branch')
    return text


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit('usage: jobspin_driver_patch64.py <in.c> <out.c>')
    src = open(sys.argv[1]).read()
    out = patch(src)
    open(sys.argv[2], 'w').write(out)
    print('jobspin_driver_patch64: OK')
