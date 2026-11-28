#!/usr/bin/env python3
"""R21 se64-opus-jobpath: insert the jpwait hook into the generated turn-free SwitchToThread variant
(se64_tf_sleep64, SWITCH branch) of the driver text. Fail-closed anchors; exactly one insertion.
The hook mirrors the stt-off SwitchToThread path (drop the lazily held turn, [wait], re-take, FALSE)
with sched_yield() replaced by the bounded native wait of jobpath64.h - only at the verified BSJobs site.
usage: jobpath_driver_patch64.py <in.c> <out.c>"""
import sys
src, dst = sys.argv[1], sys.argv[2]
s = open(src).read()
anchor = (' if(api==SE_SLEEP64_SWITCH){\n'
          '  /* R21 se64-opus-jobspin: opt-in adaptive backoff for sustained SwitchToThread spin storms. */\n'
          '  unsigned nap_us=se64_jobspin_nap_us64();\n')
assert s.count(anchor) == 1, ('se64_tf_sleep64 SWITCH anchor', s.count(anchor))
fn = s.index('static int se64_tf_sleep64(SeCpu*c,unsigned api){')
assert 0 <= fn < s.index(anchor) < fn + 600, 'anchor not inside se64_tf_sleep64'
# the stt-off path we mirror must be unchanged
mirror = ('  int dropped=0;\n'
          '  if(!__atomic_load_n(&se64_jobwake_stt64,__ATOMIC_RELAXED)||(turn&&turn->process&&__atomic_load_n(&turn->process->waiters,__ATOMIC_SEQ_CST)))\n'
          '   dropped=se64_nt_tf_block64(c);\n'
          '  sched_yield();\n'
          '  if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;\n'
          '  return se_crt_return(c,0); /* FALSE: the generation observer needs the turn; never invent success */\n')
assert s.count(mirror) == 1, ('stt-off SwitchToThread path', s.count(mirror))
assert 'se64_jp_bsjobs' not in s, 'already patched'
hook = (' if(api==SE_SLEEP64_SWITCH){\n'
        '  /* R21 jobpath jpwait: BSJobs main wait 0x140cf916d - same turn drop/re-take/FALSE as below, the yield\n'
        '   * becomes a bounded native wait for the guest loop\'s own exit condition (jobpath64.h). */\n'
        '  if(__builtin_expect(__atomic_load_n(&se64_jp_wait64,__ATOMIC_RELAXED),0)){\n'
        '   Se64JpBsjobs64 jpb;\n'
        '   if(se64_jp_bsjobs_probe64(c,&jpb)){\n'
        '    int dropped=se64_nt_tf_block64(c);\n'
        '    se64_jp_bsjobs_wait64(&jpb);\n'
        '    if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;\n'
        '    return se_crt_return(c,0);\n'
        '   }\n'
        '  }\n'
        '  /* R21 se64-opus-jobspin: opt-in adaptive backoff for sustained SwitchToThread spin storms. */\n'
        '  unsigned nap_us=se64_jobspin_nap_us64();\n')
s = s.replace(anchor, hook)
open(dst, 'w').write(s)
print('jobpath jpwait hook applied')
