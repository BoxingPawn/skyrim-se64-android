"""SE64_DISPATCH_DIET build option: one inlined gate for the stop-dump pair.

The generated dispatch path calls two out-of-line diagnostic functions per
dispatch: `child_stop_before64` (ring record + optional eager argument capture)
and `child_stop_result64` (the lane-bracketing fault wrapper added by
parallel_hot64, which then calls `child_stop_result_hot_inner64`). Both begin
with the same early-out `if(!child_after_strict_prefix||!child_stop_enabled_now64())`,
so with the stop-dump diagnostics off (SE64_STOPDUMP=0, the play profile) every
successful dispatch pays three call/return pairs, three prologues and three
repeated flag loads to reach the same `return rc`.

This option evaluates that gate once, inline, and keeps the unchanged armed and
fault paths:

  * `child_stop_before64` is skipped when the gate is closed (it is a no-op
    then: the ring record and the capture are both behind the gate),
  * `child_stop_result64` is skipped only when the gate is closed AND the
    dispatch succeeded (rc==0 && c->error==0). Any status keeps the unchanged
    wrapper, including its turn acquisition before a fault report.

Guest-visible semantics are unchanged: the gate is exactly the callee's own
early-out, evaluated at the same point of the same thread, and the cached
SE64_STOPDUMP value is set on first use exactly as before.

The switch is a BUILD option (the driver text is generated): unset/0 leaves the
generated driver byte-identical. Set `SE64_DISPATCH_DIET=1` for the generation
step (prepare_pool_probe.py) to emit the folded form.
"""
import os

MARKER = '/* SE64_DISPATCH_DIET64'

GATE = '''/* SE64_DISPATCH_DIET64: one inlined gate for the whole stop-dump diagnostic
 * pair. child_stop_before64/child_stop_result64 are out-of-line because their
 * armed bodies are large; with the diagnostics off (SE64_STOPDUMP=0, the play
 * profile) the calls and their prologues disappear from the successful
 * dispatch path. The armed path is the unchanged code and every non-zero
 * status keeps the unchanged lane-bracketing wrapper. */
static int child_stop_enabled_now64(void); /* defined below the dispatch pair */
static inline int child_stop_diag_armed64(void){return child_after_strict_prefix&&child_stop_enabled_now64();}
'''

ANCHOR = 'static int dispatch_all_inner64(SeCpu *c,uint64_t target){'
RC_OLD = ' int rc;\n if(child_script_handler_observe64(target))'
RC_NEW = ' int rc;int diag=child_stop_diag_armed64();\n if(child_script_handler_observe64(target))'
BEFORE_OLD = ' else{child_stop_before64(c,target,&stopcall);rc=dispatch_impl(c,target);}}'
BEFORE_NEW = ' else{if(diag)child_stop_before64(c,target,&stopcall);rc=dispatch_impl(c,target);}}'
RESULT_OLD = ' return child_stop_result64(c,target,rc,&stopcall);\n}'
RESULT_NEW = ' if(!diag&&!rc&&!c->error)return rc;\n return child_stop_result64(c,target,rc,&stopcall);\n}'


def _once(text, old, new, what):
    if text.count(old) != 1:
        raise ValueError('SE64_DISPATCH_DIET anchor not unique (%s): %r' % (what, old[:80]))
    return text.replace(old, new, 1)


def diet_enabled64(environ=None):
    env = os.environ if environ is None else environ
    return env.get('SE64_DISPATCH_DIET') == '1'


def patch_dispatch_diet64(driver, enabled=None):
    """Fold the stop-dump gate. Returns (text, metadata). Default: unchanged."""
    if enabled is None:
        enabled = diet_enabled64()
    if not enabled:
        return driver, None
    if MARKER in driver:
        raise ValueError('SE64_DISPATCH_DIET already applied')
    driver = _once(driver, ANCHOR, GATE + ANCHOR, 'dispatch_all_inner64')
    driver = _once(driver, RC_OLD, RC_NEW, 'diag declaration')
    driver = _once(driver, BEFORE_OLD, BEFORE_NEW, 'pre-call gate')
    driver = _once(driver, RESULT_OLD, RESULT_NEW, 'result gate')
    return driver, {'build_option': 'SE64_DISPATCH_DIET=1',
                    'folded': ['child_stop_before64 (gate closed)',
                               'child_stop_result64 (gate closed and rc==0 && c->error==0)'],
                    'unchanged': ['armed diagnostics', 'every non-zero status (lane bracket)',
                                  'cartpose/script-handler cold paths'],
                    'default': 'unset/0 leaves the generated driver byte-identical'}
