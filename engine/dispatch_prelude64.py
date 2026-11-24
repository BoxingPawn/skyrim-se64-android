"""SE64_QUIET_PRELUDE64 build option: one fused dispatch-diagnostic word.

Every guest call edge that enters the driver pays the same chain of independently
cached diagnostic gates in `dispatch_all_inner64` (471 k dispatches/frame
in-world, se64-ds-rtdiet2 item 5):

  1. `SeStopCall64 stopcall` initialisation (5 stores),
  2. the stop-dump pair `child_stop_before64` / `child_stop_result64`,
  3. the contention-scope pair `se_ct_begin64` / `se_ct_end64` (imports only),
  4. the perf-timing pair `se64_perf_dispatch_time_enter64` / `_end64` plus the
     per-thread `Se64PerfFrame`,
  5. `child_script_handler_observe64(target)` (a 4-entry target compare that
     initialises a per-thread env cache),
  6. `se_cartpose_enabled64()` (per-thread env cache).

All six are pure HOST-side bookkeeping: with the facility disarmed they touch no
guest state, no `SeCpu` field, no guest memory and no return status. This option
computes one monotonic word from the environment (plus the live perf timing bit)
ONCE per process and inserts a slim prologue that, when that word is zero and the
parallel lane bracket of execution.h is provably closed (`turn->parallel == 0`),
runs `dispatch_impl` and returns directly:

  * success (`rc == 0 && c->error == 0`) returns 0 exactly like the unchanged
    `child_stop_result64` early-out does for the closed stop-dump gate,
  * `SE_PROCESS_EXIT` keeps the unchanged host-finish route,
  * every other status returns through the unchanged `child_stop_result64`
    (with no recorded call frame, which the closed gate never reads).

Everything else (any armed facility, any parallel turn, and the whole unchanged
body of the function) is byte-identical to the pre-option driver, so the option
degenerates to one relaxed load plus two tests when it cannot help.

The switch is a BUILD option (the driver text is generated): unset/0 leaves the
generated driver byte-identical. Set `SE64_QUIET_PRELUDE=1` for the generation
step (prepare_pool_probe.py) to emit the fused prologue.
"""
import os

MARKER = '/* SE64_QUIET_PRELUDE64'

INCLUDE_ANCHOR = '#include "perfstats64.h"'

# The one frame-initialisation line of the generated prelude (there is exactly
# one per driver: the cold cart-pose/script paths take the frame by pointer).
STOPCALL = (' SeStopCall64 stopcall;stopcall.count=0;stopcall.valid=0;'
            'stopcall.target=target;stopcall.pc=c->rip;stopcall.rsp=c->r[4];')

FAST = ''' SeStopCall64 stopcall;
 /* SE64_QUIET_PRELUDE64: no diagnostic facility armed and no parallel lane
  * bracket -> the unchanged success path returns before any of the per-facility
  * checks, the SeStopCall64 stores, or the Se64PerfFrame TLS frame. */
 SeExecutionTurn*qturn=c?(SeExecutionTurn*)c->execution_context:NULL;
 if(__builtin_expect(!(qturn&&qturn->parallel)&&child_dispatch_quiet64(),1)){
  int qrc=dispatch_impl(c,target);
  if(__builtin_expect(!qrc&&!c->error,1))return 0;
  if(child_dispatch_armed&&qrc==SE_PROCESS_EXIT)return se_process_host_finish64(&child_crt_exit,qrc);
  return child_stop_result64(c,target,qrc,NULL);
 }
 se_dq_miss64(&child_dispatch_quiet64_state);
 stopcall.count=0;stopcall.valid=0;stopcall.target=target;stopcall.pc=c->rip;stopcall.rsp=c->r[4];'''

SUPPORT = '''/* SE64_QUIET_PRELUDE64: fused dispatch-diagnostic word (dispatch_prelude64.h).
 * The probes read the SAME environment variables the individual gates read, and
 * they are evaluated once per process, so the word can never hide a facility
 * that a later thread initialises lazily: the bits are a pure function of the
 * environment, not of per-thread cache state. The only bit that can be armed
 * later is the perf timing frame (the perf sampler is monotonic 0 -> 1), which
 * is folded in from the live atomics on every call. */
/* The word starts as the UNSET sentinel (never quiet), so a driver whose probe
 * has not run yet can only take the slow path. */
static SeDispatchQuiet64 child_dispatch_quiet64_state={.word=SE64_DQ_UNSET};
static uint64_t child_dispatch_quiet_probe64(void){
 const char*sd=getenv("SE64_STOPDUMP");int stopdump=!(sd&&!strcmp(sd,"0"));
 const char*sc=getenv("SE64_SCRIPT_INPUT_DIAG");int script=sc&&!strcmp(sc,"1");
 const char*cp=getenv("SE64_CARTPOSE_DIAG");int cartpose=cp&&!strcmp(cp,"1");
 const char*ct=getenv("SE64_CONTENTION");int contention=ct&&!strcmp(ct,"1");
 const char*tm=getenv("SE64_PERF_TIMING");int timing=tm&&tm[0]=='1'&&!tm[1];
 return se_dq_compose64(stopdump,script,cartpose,contention,timing);
}
static inline int child_dispatch_quiet64(void){
 return se_dq_word64(&child_dispatch_quiet64_state,child_dispatch_quiet_probe64,
                     se64_perf_timing_on64()?SE64_DQ_TIMING:0)==0;
}
'''


def prelude_enabled64(environ=None):
    env = os.environ if environ is None else environ
    return env.get('SE64_QUIET_PRELUDE') == '1'


def _once(text, old, new, what):
    if text.count(old) != 1:
        raise ValueError('SE64_QUIET_PRELUDE anchor not unique (%s): %r'
                         % (what, old[:70]))
    return text.replace(old, new, 1)


def _function_start(text, at):
    """Index of the definition line that owns the statement at `at`."""
    start = text.rindex('\nstatic int ', 0, at) + 1
    head = text[start:text.index('{', start) + 1]
    if head.count('(SeCpu') != 1:
        raise ValueError('unexpected dispatch owner: %r' % head[:80])
    return start


def patch_dispatch_prelude64(driver, enabled=None):
    """Insert the fused quiet prologue. Returns (text, metadata).

    Default (unset/0): the text is returned unchanged, byte for byte.
    """
    if enabled is None:
        enabled = prelude_enabled64()
    if not enabled:
        return driver, None
    if MARKER in driver:
        raise ValueError('SE64_QUIET_PRELUDE already applied')
    # The prologue header is not read by any other transformer, but it must come
    # after perfstats64.h (the support text uses se64_perf_timing_on64).
    driver = _once(driver, INCLUDE_ANCHOR,
                   INCLUDE_ANCHOR + '\n#include "dispatch_prelude64.h"', 'include')
    at = driver.index(STOPCALL)
    start = _function_start(driver, at)
    driver = driver[:start] + SUPPORT + driver[start:]
    at = driver.index(STOPCALL)
    driver = driver.replace(STOPCALL, FAST, 1)
    if driver.count('child_dispatch_quiet64()') != 1:
        raise ValueError('SE64_QUIET_PRELUDE prologue not emitted exactly once')
    return driver, {
        'build_option': 'SE64_QUIET_PRELUDE=1',
        'folded': ['SeStopCall64 initialisation (5 stores)',
                   'stop-dump pair (gated by the fused stopdump bit)',
                   'contention-scope pair (fused contention bit)',
                   'perf-timing pair and Se64PerfFrame TLS frame (fused timing bit)',
                   'script-handler target scan (fused script bit)',
                   'cart-pose env gate (fused cartpose bit)'],
        'kept': ['the parallel lane bracket (turn->parallel stays at the call site)',
                 'SE_PROCESS_EXIT host-finish route',
                 'child_stop_result64 for every non-zero status',
                 'the whole unchanged body for any armed facility'],
        'shared_library': 'dispatch_prelude64.h',
        'default': 'unset/0 leaves the generated driver byte-identical',
    }
