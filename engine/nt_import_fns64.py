#!/usr/bin/env python3
"""SE64_IMPORT_FNS_BUILD: one function per routed import + one import table (plan 4.6).

Post-processing recipe for the generated child driver (same layer style as
nt_driver_patch64.py). Default OFF: with the build option unset the driver text is
returned BYTE-IDENTICAL, so nothing changes unless a builder opts in.

Layer order: nt_driver_patch64.py FIRST (the handoff is anchored on the se64_nt_arm64
call site that patch inserts), then this recipe, then managed_identity_recipe64.py.

  nt_import_fns64.py DRIVER_IN.c --thunks thunks.txt --output DRIVER_OUT.c [--enabled 0|1]
      --enabled defaults to $SE64_IMPORT_FNS_BUILD (unset = 0 = byte-identical).

What the enabled recipe emits:

  1. #include "nt_import_table64.h" (shared with the native library).
  2. One `static int se_imp_<thunk>(SeCpu *c)` per import thunk the dispatch switch
     routes. The function body is the EXACT generated case text (copied, never retyped);
     the switch case becomes `return se_imp_<thunk>(c);`. Imports served by a pre-switch
     gate keep the whole chain and get no function (their table slot stays NULL).
  3. For the 6 se_time_query_target64 imports the wrapper provides the time-query duty
     itself (the one per-dispatch duty an import can need that is not already inside the
     import), so they stay eligible for direct NT calls; the 2 of them that the perf gate
     shadows post-prefix reproduce both routes (perf first, then the case body, exactly
     like the gate chain order).
  4. `const SeImportEntry64 se64_import_table64[]` + count + lookup, visibility default,
     in the canonical order of the pinned image import list: index i <-> thunk
     0x7001000000+16*i (asserted against thunks.txt, the loader's assignment order).
  5. se64_import_iat_intact64(): the IAT is read-only after loading - assert every slot
     still holds the thunk the table was built for (identity memory: plain loads).
  6. se64_import_handoff64() right after se64_nt_arm64(&heap): dlsym
     se64_nt_set_imports64 from the native library and hand it the table (only if the
     IAT is intact; a missing symbol or a modified IAT leaves the native library on
     se_call, i.e. the Tier-0 route).

Duty derivation (which per-dispatch duties an import REALLY needs - full table in
RESULT.md): front_cache/fast_thunks/quiet_prelude are caches and diagnostic brackets in
front of the switch, not import duties; eh_boundary only for imports that can
raise/unwind/callback (those keep the chain and are never handed out as direct);
exit_check is provided once per guest-thread poll, not per dispatch; tail_loop only
lifted bodies can need (an import body never returns SE_TAIL_PENDING); time_query is
provided inside the wrapper for the 6 clock targets; script_observe/mixer_poll/perf are
diagnostic observers (documented deviation, same as SE64_FAST_THUNKS).

Read-only tool: no game bytes in, none out. Fails closed on any anchor or shape drift.
"""
import argparse
import hashlib
import json
import os
import re
import sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

MARKER = '/* SE64_IMPORT_FNS64'
IMPORT_BASE = 0x7001000000
# nt_driver_patch64.py output anchors (both must be present - fail closed otherwise).
INCLUDE_ANCHOR = '#include "heap64.h"\n#include "nt_driver64.h"\n#define se_heap_map se64_nt_heap_map64\n'
ARM_CALL = 'se64_nt_arm64(&heap);'
# The dispatcher whose switch holds the import cases; every helper a case body calls is
# declared before this point (the same text compiles inside the switch today).
DEF_HEAD = 'static int child_eh_dispatch_inner64(SeCpu *c,uint64_t target){'
SWITCH = 'switch(target){'
# se_time_query_target64 (time_query_yield64.h): these imports need the time-query duty.
TIME_TARGETS = (0x70010003b0, 0x7001001540, 0x7001000830, 0x7001000670, 0x70010024f0, 0x7001000870)
# The perf gate serves these post-prefix and the switch pre-prefix: both routes stay.
PERF_GATE = (0x70010003b0, 0x7001000110, 0x7001001540, 0x7001001550)

# ---- phase 5.2 steps 2/3 (R21 se64-glm-par3): turn-free BLOCKING class + eager errno page ----
# The internally-locked blocking primitives (plan 4.10: "blocking imports never block while
# holding a lock") graduate turn-free through a dedicated wrapper tf branch: when
# se64_nt_tf_ctx64(c) holds (parallel NT armed + inside an NT activation + NOT inside a guest
# call-out - nt_turnfree_block64.h), the wrapper calls the turn-free variant instead of the
# Tier-0 body. Each variant is the pre-arm UNARMED native protocol of the same import plus the
# tf block protocol for the waits: a lazily-held turn is dropped before any block
# (se64_nt_tf_block64) and re-taken after (se64_nt_tf_unblock64) - never hold the turn while
# blocking, never drop it at call-out nesting > 0. Serial/Tier-0/call-out frames never enter
# the tf branch, so their text and behavior are unchanged. Alertable waits
# (WaitForSingleObjectEx/SleepEx), SRW locks, lazy-init creators and SleepConditionVariableCS
# stay turn-bound - see RESULT.md for the per-primitive argument.
#   name, exact case-body anchor (fail closed on drift), tf call text, 5.1 class
BLOCKFREE_SPECS = (
    ('EnterCriticalSection', 'return child_win_enter(c);', 'se64_tf_enter_cs64(c)', 'locked'),
    ('LeaveCriticalSection', 'return child_win_leave(c);', 'se64_tf_leave_cs64(c)', 'locked'),
    ('SetEvent', 'return child_event_logged(c,SE_EVENT_SET);', 'se64_tf_event64(c,SE_EVENT_SET)', 'locked'),
    ('ResetEvent', 'return child_event_logged(c,SE_EVENT_RESET);', 'se64_tf_event64(c,SE_EVENT_RESET)', 'locked'),
    ('ReleaseSemaphore', 'return child_sem_release(c);', 'se64_tf_sem_release64(c)', 'locked'),
    ('ReleaseMutex', 'if(child_dispatch_armed)return child_mutex_call(c,SE_MUTEX_RELEASE64);c->rip=target;return c->error=SE_TARGET;',
     'se64_tf_mutex_release64(c)', 'locked'),
    ('WaitForSingleObject', 'return child_wait_object(c);', 'se64_tf_wait_single64(c)', 'blocking'),
    ('WaitForMultipleObjects', 'return child_wait_multi(c);', 'se64_tf_wait_multi64(c)', 'blocking'),
    ('Sleep', 'return child_sleep_gate(c,target,SE_SLEEP64_SLEEP);', 'se64_tf_sleep64(c,SE_SLEEP64_SLEEP)', 'blocking'),
    ('SwitchToThread', 'return child_sleep_gate(c,target,SE_SLEEP64_SWITCH);', 'se64_tf_sleep64(c,SE_SLEEP64_SWITCH)', 'blocking'),
)
TF_VARIANTS_C = '''/* SE64_IMPORT_FNS64 (R21 par3 step 2): turn-free variants of the internally-locked
 * blocking class. Reachable ONLY through the wrapper tf branch (se64_nt_tf_ctx64: parallel
 * NT armed, inside an NT activation, call-out nesting 0), so serial NT, Tier-0 dispatch and
 * guest callbacks keep the original bodies. Lock order everywhere: the primitive's own leaf
 * gate is taken AFTER a lazily-held turn is dropped and released BEFORE the turn is re-taken,
 * and no gate is held across a blocking call (threadsafe2 4.4). Deviations, documented:
 * no time-scale dilatation (the unarmed pre-arm paths are unscaled too), and the sync/log
 * diagnostics of the Tier-0 wrappers (se64_sync_record_at / hot logs / handoff hint) stay on
 * the turn-bound path - a turn-free lane holds nothing to hand off. */
/* EnterCriticalSection, turn-free (arm N3i deadlock 2026-11-14: the par3 version called se_win_import, which
 * blocks on the native CS mutex while a LAZILY held turn stays held - the CS owner then needed the turn to reach
 * LeaveCriticalSection through a tail-jump call-out). Exactly se_win_import(SE_WIN_ENTER_CS) = se_win_enter(..,0)
 * + se_crt_return(c,0), except that a CONTENDED acquisition drops the lazy turn before it blocks (trylock first:
 * uncontended/recursive entries keep the turn, trylock+lock == lock). */
static int se64_tf_enter_cs64(SeCpu*c){
 uint64_t a=se_winarg(c,0);if(c->error)return c->error;
 SeWinCs*p=se_win_cs_pin(&win,a);if(!p)return c->error=SE_TARGET;
 int rc=pthread_mutex_trylock(&p->mutex);
 if(rc==EBUSY){
  int dropped=se64_nt_tf_block64(c);
  rc=pthread_mutex_lock(&p->mutex);
  if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;
 }
 if(rc){se_win_cs_unpin(&win,p);return c->error=SE_TARGET;}
 pthread_mutex_lock(&win.gate);p->owner=pthread_self();p->guest_owner=(uint32_t)(win.thread_id?win.thread_id(win.context):se_win_tid());++p->depth;se_win_cs_fields(c,p);--p->inflight;pthread_mutex_unlock(&win.gate);
 if(c->error)return c->error;return se_crt_return(c,0);
}
static int se64_tf_leave_cs64(SeCpu*c){return se_win_import(c,&win,SE_WIN_LEAVE_CS);}
static int se64_tf_event64(SeCpu*c,unsigned api){return se_event_import(c,&events,api);}
static int se64_tf_sem_release64(SeCpu*c){return se_sem_import(c,&semaphores,SE_SEM_RELEASE);}
static int se64_tf_mutex_release64(SeCpu*c){return se_mutex_import64(c,&child_mutexes,SE_MUTEX_RELEASE64);}
static int se64_tf_wait_single64(SeCpu*c){
 SeExecutionTurn*turn=c->execution_context;
 if(!child_dispatch_armed||!turn)return se_waitable_import(c,&events,&semaphores,1);
 if(se_mutex_range64(se_winarg(c,0)))return se_mutex_wait_tf64(c,&child_mutexes);
 return se_wait_import_tf64(c,turn,&events,&semaphores,&guest_threads.native);
}
static int se64_tf_wait_multi64(SeCpu*c){
 SeExecutionTurn*turn=c->execution_context;
 if(!child_dispatch_armed||!turn)return se_waitable_import(c,&events,&semaphores,1);
 return se_wait_multi_tf64(c,turn,&events,&semaphores,&guest_threads.native,&child_mutexes);
}
static int se64_tf_sleep64(SeCpu*c,unsigned api){
 SeExecutionTurn*turn=c->execution_context;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 if(api==SE_SLEEP64_SWITCH){
  /* R21 se64-opus-jobspin: opt-in adaptive backoff for sustained SwitchToThread spin storms. */
  unsigned nap_us=se64_jobspin_nap_us64();
  if(nap_us){
   int dropped=se64_nt_tf_block64(c);
   int rc=se64_jobspin_sleep_us64(nap_us);
   if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;
   if(rc)return c->error=SE_TARGET;
   return se_crt_return(c,0);
  }
  /* R21 loadfast1 token 'stt' in se64.jobwake: SwitchToThread gets the Sleep(0) shape - offer the
   * lazily held turn only when another guest thread waits for it (the JobThread job-runner spin
   * 0x140cf9510 yields ~1800x/s each during a save load); uncontended the turn stays held. Off =
   * the unconditional drop below (unchanged). */
  int dropped=0;
  if(!__atomic_load_n(&se64_jobwake_stt64,__ATOMIC_RELAXED)||(turn&&turn->process&&__atomic_load_n(&turn->process->waiters,__ATOMIC_SEQ_CST)))
   dropped=se64_nt_tf_block64(c);
  sched_yield();
  if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;
  return se_crt_return(c,0); /* FALSE: the generation observer needs the turn; never invent success */
 }
 uint32_t ms=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 if(ms==UINT32_MAX)return c->error=SE_TARGET; /* INFINITE: stop, exactly like the armed serial path */
 if(ms){
  se64_jobspin_reset_tls64();
  int dropped=se64_nt_tf_block64(c);
  struct timespec remaining={(time_t)(ms/1000),(long)(ms%1000)*1000000};
  while(nanosleep(&remaining,&remaining))if(errno!=EINTR)return c->error=SE_TARGET;
  if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;
 }else{
  /* Sleep(0) = yield (arm N3g: the loading loop spins PeekMessageA + Sleep(0) while it waits for
   * another guest thread; a yield that keeps the LAZILY held turn starves that thread until the
   * 262,144-step quantum -> boot 3x slower). Offer the turn exactly when someone waits for it;
   * uncontended it stays held (no handoff churn). */
  int dropped=0;
  if(se64_limsleep_should_sleep64(c)){ /*JOBSPIN:LIMSLEEP_FIRST*/
   /* limsleep (default ON, byte-verified): original frame limiter Sleep(0) -> drop the turn, sleep 250 us, retake (Sleep(ms) shape) */
   dropped=se64_nt_tf_block64(c);
   struct timespec q={0,SE64_LIMSLEEP_SLEEP_NS64};
   while(nanosleep(&q,&q))if(errno!=EINTR)return c->error=SE_TARGET;
   if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;
   return se_crt_return(c,0);
  }
  unsigned nap_us=se64_jobspin_nap_us64();
  if(nap_us){
   dropped=se64_nt_tf_block64(c);
   int rc=se64_jobspin_sleep_us64(nap_us);
   if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;
   if(rc)return c->error=SE_TARGET;
   return se_crt_return(c,0);
  }
  if(turn&&turn->process&&__atomic_load_n(&turn->process->waiters,__ATOMIC_SEQ_CST))dropped=se64_nt_tf_block64(c);
  sched_yield();
  if(se64_nt_tf_unblock64(c,dropped)&&!c->error)c->error=SE_TARGET;
 }
 return se_crt_return(c,0);
}'''
# Step 3: the shared per-thread errno page is mapped ONCE at NT arming (main holds the turn;
# every guest turn shares guest_threads.space - guest_threads.h binds slot turns to p->space),
# so se_errno_crt_pick64's ready path never needs the lazy turn-held map again and the 32
# se_errno_lazy_page rows (calloc included) graduate turn-free. Emitted right after the
# se64_nt_arm64 call, BEFORE se64_import_handoff64: turn-free calls exist only after the NT
# library receives the import table, so ready==1 is already published for every tf caller.
ERRNO_ARM_C = '''static void se64_import_errno_arm64(SeCpu *c) {
    /* SE64_IMPORT_FNS64 (R21 par3 step 3): map the shared errno page eagerly at NT arming.
     * The lazy branch of se_errno_crt_pick64 needs the held turn; with the page mapped here
     * the pick's ready path is pure (slot-table pointer identity + caller-local state) and
     * the turn-free wrappers can serve the errno family. Fail-closed no-op: if anything is
     * missing the lazy path still works exactly as before (serial callers hold the turn). */
    if (child_errno_ready) return;
    SeErrnoCrt64 s = CHILD_ERRNO_STATE;
    if (!s.main_turn || !s.main_turn->held || !s.main_turn->space) return;
    if (se_heap_map(c, s.main_turn->space, s.page_base, s.cells_bytes, s.cells, 0)) return;
    child_errno_ready = 1;
}'''

# ---- R21 se64-glm-par4: hot NON-DIRECT pure CRT imports become DIRECT (+TURNFREE) ----------
# par3's ranking showed the biggest remaining turn-bound rates are pure CRT imports the census
# cannot even route DIRECT (no import family -> Tier-0 se_call + the whole dispatch chain).
# par4 adds the families (rtti-cast, fp-classify; memory-block widened: strcat_s/strcpy_s/
# strtok_s/memchr/__stdio_common_vsscanf) so the census direct rule routes them, plus the
# par3-precedent explicit graduations below. The se_imp body is ALWAYS the exact generated
# case text (never retyped); the direct flag only changes WHO calls it (NT without the chain).
#   memchr: the case body is the armed-guard shape `if(child_dispatch_armed)return <pure
#     helper>; <stop>` - the census RAISING_TOKENS sees `child_dispatch` in the guard, so no
#     family can make it direct. The guarded helper is a pure host memchr over a validated
#     guest range; child_dispatch_armed is set during driver init (before the NT import
#     handoff), and a call before arming keeps the SE_TARGET stop - fail closed.
#   QueryPerformanceCounter: census family time-counter (CLOCK_FAMILY => direct=False) and
#     post-prefix served by the perf range gate. The se_imp wrapper ALREADY reproduces the
#     whole chain route for it (time-query duty first, then the perf branch, then the case
#     body - exactly the chain order), so the direct call runs the same code as the chain.
# Rows that become DIRECT but must STAY turn-bound (wrapper closure NOT clean - recorded):
#   strtok_s: fixture_platform_token bumps the ungated platform_token_count/rows and appends
#     to the original-token-trace.bin capture - serialized by the turn today, stays so.
#   __stdio_common_vsscanf: child_scan/fixture_scan_float record into the shared
#     native_scan_float_calls rows indexed by a plain counter, and the narrow-format paths
#     fprintf per call - serialized by the turn today, stays so.
#   name, exact case-body anchor (fail closed on any drift)
PAR4_DIRECT_SPECS = (
    ('memchr', 0x70010016b0,
     'if(child_dispatch_armed)return se_memchr_import(c);c->rip=target;return c->error=SE_TARGET;'),
    ('QueryPerformanceCounter', 0x70010003b0, 'return child_startup_cold64(c,3);'),
)
PAR4_TURNBOUND = {
    'strtok_s': 'fixture_platform_token: ungated platform_token_count/platform_tokens rows +'
                ' se_trace_append64 file capture (turn-serialized recording)',
    '__stdio_common_vsscanf': 'child_scan/fixture_scan_float: shared native_scan_float_calls'
                              ' rows indexed by a plain counter (turn-serialized recording)',
}
# TURNFREE extra proofs for the par4 rows the generic one-level scan cannot see: extra driver
# closure fns to check AND put into the surgery set, plus header helpers (any depth) whose
# texts must be free of turn/callback/errno-lazy tokens. QPC leaf-lock law: child_perf takes
# exactly child_perf_counter.gate (leaf pthread_mutex: lock -> clock_gettime sample -> unlock;
# no second lock, never held across a block), child_time_scale_once is a pthread_once leaf,
# fixture[] is _Thread_local, and the hot-log `logs` counter is atomized by the surgery.
PAR4_TURNFREE_EXTRA = {
    'QueryPerformanceCounter': {
        'extra_fns': ('child_perf',),
        'helpers': ('se_kernel_perf_import64', 'se_msvcp_perf_import64',
                    'se_advancing_counter64_scaled', 'se_time_scale_elapsed_ns64'),
        'leaf': 'child_perf_counter.gate: leaf pthread mutex (lock/sample/unlock, no second '
                'lock, no block under it); child_time_scale_once: pthread_once leaf; '
                'fixture[]: _Thread_local; logs counter atomized by the surgery',
    },
    '__RTDynamicCast': {
        'extra_fns': (),
        'helpers': ('se_rtdynamiccast_import64', 'se_rtdynamiccast_image64',
                    'se_rtti_name_eq64', 'se_rtti_pmd64', 'se_rtti_s32'),
        'leaf': 'image RTTI read-only walk through se_load/se_ptr (validated guest reads);'
                ' the failing reference cast and virtual inheritance stop SE_TARGET',
    },
    '_finite': {'extra_fns': (), 'helpers': (), 'leaf': 'XMM0 lane bit classification'},
    '_isnan': {'extra_fns': (), 'helpers': (), 'leaf': 'XMM0 lane bit classification'},
    'strcat_s': {'extra_fns': (), 'helpers': ('se_strcat_s_import',),
                 'leaf': 'bounded copy into a validated guest buffer'},
    'strcpy_s': {'extra_fns': (), 'helpers': ('se_crt_copy_s', 'se_crt_constraint'),
                 'leaf': 'bounded copy; the invalid-parameter branch stops SE_TRAP turn-free'
                         ' (no handler is registered in this profile - same closure as the'
                         ' already-turnfree strncpy_s)'},
    'memchr': {'extra_fns': (), 'helpers': ('se_memchr_import',),
               'leaf': 'host memchr over a validated guest range'},
}

# R21 par5 step 3: the next two turn-bound families after par4, each with its own proof.
#   name, exact case-body anchor, tf call, 5.1 class, extra wrapper-guard text, arm key
# PeekMessageA (callback class): the ONLY guest-code dispatch reachable from the body is the
# player focus transition (child_player_events -> se_window_message64 -> se_crt_callback runs
# the ORIGINAL guest wndproc - lane_peek64.h documents the same split for the all-v2 lane).
# The dinput pump is idempotent and main-thread-only (SDL owner), the focus snapshot is an
# atomic shm read, and se_peek_message_main_import/windowless synthesize the MSG into caller
# memory without ever calling a wndproc - so with no transition pending the whole call is
# guest-code-free and needs no turn; a pending transition (or any pump/focus error) declines
# to the turn-bound body through the driver's own enter/leave impls (no re-entry of the tf
# branch: the body runs with the turn held, exactly the serial protocol).
# ReadFile (legacy class): child_writer_files/child_file_fast lazy init plus the lazy
# fast-layer attach (heap map = turn op) are retired by an EAGER arm at NT arming
# (se64_import_files_arm64, emitted only when this row graduates and only when
# child_fast_reads() - capture profiles keep the fixture_file_call route turn-bound). The
# tf body never attaches: a token not yet in the fast table is served by the syscall layer
# (same bytes, SeFile64 leaf gate), and the next turn-bound route attaches it as before.
PAR5_SPECS = (
    ('PeekMessageA', 'return child_peek_message(c);', 'se64_tf_peek_message64(c)', 'callback', '', None,
     ('child_peek_message', 'se64_nt_turn_enter_impl64', 'se64_nt_turn_leave_impl64')),
    ('ReadFile',
     'return child_dispatch_armed&&(child_writer_token(se_winarg(c,0))||child_fast_reads())?child_file_read(c):fixture_file_call(c,2);',
     'se64_tf_read_file64(c)', 'legacy', '&&child_file_tf_ready', 'files',
     ('child_writer_setup', 'child_file_fast_setup', 'child_fast_reads', 'child_file_read', 'child_writer_token')),
)
PAR5_VARIANTS_C = '''/* SE64_IMPORT_FNS64 (R21 par5 step 3): turn-free variants of the two families par4 left
 * turn-bound. Reachable ONLY through the wrapper tf branch (se64_nt_tf_ctx64: parallel NT
 * armed, inside an NT activation, call-out nesting 0 - ReadFile additionally gated on the
 * eager arm's child_file_tf_ready), so serial NT, Tier-0 dispatch and guest callbacks keep
 * the original bodies. Every decline path re-enters the ORIGINAL body under the turn
 * through the driver's own turn impls (the pump is idempotent - lane_peek64.h - so the
 * repeat is safe), never through the tf branch (the turn is held there). */
static int se64_tf_peek_message64(SeCpu*c){
 SeExecutionTurn*turn=c->execution_context;
 if(!child_dispatch_armed||!turn){c->rip=UINT64_C(0x70010008a0);return c->error=SE_TARGET;}
 int main_thread=turn==&main_guest_turn;
 uint64_t pc=c->rip,window=se_winarg(c,1),remove=se_winarg(c,4);if(c->error)return c->error;
 if(main_thread&&child_queue.hwnd){
  /* player transition check = child_player_events' own predicates, read-only: any error
   * or a real focus change declines (the 4 original wndproc messages need the turn) */
  if(!(child_player_delivering||!child_input||child_window_phase!=2)){
   if(se_dinput8_pump(child_input)<0){c->error=0;return se64_tf_peek_decline64(c);}
   int focus=0,transport=se_native_sdl_player_focus(&focus);
   if(transport<0){c->error=0;return se64_tf_peek_decline64(c);}
   if(transport){
    if(child_player_active<0)child_player_active=focus; /* first observation: no delivery, record exactly like the exclusive path */
    else if(child_player_active!=focus)return se64_tf_peek_decline64(c); /* wndproc activation delivery needs the turn */
   }
  }
  child_queue.pending_input=child_headless_profile()?child_headless_no_input:se_native_sdl_pending_input;child_queue.cursor=child_headless_profile()?child_headless_cursor:se_native_sdl_cursor_position;child_queue.tick=se_scaled_tickcount64;child_queue.tick_context=&child_guest_ticks;
  int paint=child_queue.paint_pending;uint32_t msg_min=(uint32_t)c->r[8],msg_max=(uint32_t)c->r[9];int rc=se_peek_message_main_import(c,&child_queue);static unsigned logged;
  if(logged++<16||rc){int input=-1;(child_headless_profile()?child_headless_no_input:se_native_sdl_pending_input)(&input);fprintf(stderr,"original_PeekMessageA callsite=0x%llx window=0x%llx min=0x%x max=0x%x remove=0x%llx main=1 result=%llu status=%d paint_pending=%d queued_input=%d main_queue_profile=1 tf=1\\n",(unsigned long long)pc,(unsigned long long)window,(unsigned)msg_min,(unsigned)msg_max,(unsigned long long)remove,(unsigned long long)c->r[0],rc,paint,input);}
  if(rc==SE_TARGET)c->rip=UINT64_C(0x70010008a0);return rc;
 }
 int rc=se_peek_message_windowless_import(c,main_thread);
 fprintf(stderr,"original_PeekMessageA callsite=0x%llx window=0x%llx remove=0x%llx main=%d result=%llu status=%d windowless_empty_queue_profile=1 tf=1\\n",(unsigned long long)pc,(unsigned long long)window,(unsigned long long)remove,main_thread,(unsigned long long)c->r[0],rc);
 if(rc==SE_TARGET)c->rip=UINT64_C(0x70010008a0);return rc;
}
/* Decline: run the ORIGINAL body under the turn (the wrapper's serial route). enter 1 =
 * acquired (leave releases), 0 = already held (leave no-op), -1 = error stop. */
static int se64_tf_peek_decline64(SeCpu*c){
 int entered=se64_nt_turn_enter_impl64(c);
 if(entered<0)return c->error?c->error:(c->error=SE_TARGET);
 int rc=child_peek_message(c);
 se64_nt_turn_leave_impl64(c);
 return rc;
}
static int se64_tf_read_file64(SeCpu*c){
 if(!child_dispatch_armed||!child_file_tf_ready){c->rip=UINT64_C(0x70010003d0);return c->error=SE_TARGET;}
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 int writer=child_writer_token(token); /* pure predicate: registry live (eager arm) */
 /* NO lazy attach here: attaching maps guest memory (a turn op). A token not yet in the
  * fast table is served by the syscall layer - same bytes through the SeFile64 leaf gate;
  * the next turn-bound route attaches it exactly as before. */
 uint64_t pc=c->rip;uint32_t count=(uint32_t)se_winarg(c,2);
 int fast=child_file_fast_ready&&se_file_fast_index(&child_file_fast,token)>=0;
 static unsigned logs;
 int rc=fast?se_file_fast_read_import(c,&child_file_fast):se_read_file_import(c,writer?&child_writer_files:&native_files);
 if(__atomic_fetch_add(&logs,1,__ATOMIC_RELAXED)<16||rc)fprintf(stderr,"original_ReadFile callsite=0x%llx handle=0x%llx requested=%u result=%llu LastError=%u status=%d layer=%s tf=1\\n",(unsigned long long)pc,(unsigned long long)token,count,(unsigned long long)c->r[0],c->last_error,rc,fast?"mmap":"syscall");
 if(rc&&c->rip==pc)c->rip=UINT64_C(0x70010003d0);return rc;
}
/* Eager files arm, emitted right after se64_nt_arm64 (before the import handoff) when the
 * ReadFile row graduates: both lazy layers come up once, under the turn the arming path
 * already holds, so the tf wrapper guard (child_file_tf_ready) can admit turn-free reads.
 * Capture profiles (child_fast_reads()==0) never arm: they keep the fixture route, and the
 * guard fails closed to the turn-bound wrapper. */
static void se64_import_files_arm64(SeCpu *c) {
    (void)c;
    if (child_file_tf_ready) return;
    if (!child_dispatch_armed || !child_fast_reads()) return;
    if (child_writer_setup() || child_file_fast_setup()) return;
    child_file_tf_ready = 1;
}'''

# R21 par6 step 2: the SRW family graduates. srwlock64.h is now internally locked (one
# registry node per guest address: pthread mutex + condvar; the guest word keeps the model
# states 0/1/2n and every transition happens under the node gate), so the seven rows need
# neither the process turn nor the dispatch chain. The tf variant lands in the ONE unified
# implementation: uncontended ops decide under the node gate with the authority kept
# (effect first), contended acquires drop a lazily-held turn for the wait (tf block
# protocol) and re-take it before the mutating decision - never block holding the turn.
# Serial Tier-0 (child_srwlock) keeps its exact body and behavior through the same entry.
#   name, exact case-body anchor (fail closed on drift), tf call, 5.1 class
PAR6_SPECS = (
    ('InitializeSRWLock', 'return child_srwlock(c,0);', 'se64_tf_srwlock64(c,0)', 'legacy'),
    ('ReleaseSRWLockExclusive', 'return child_srwlock(c,1);', 'se64_tf_srwlock64(c,1)', 'legacy'),
    ('ReleaseSRWLockShared', 'return child_srwlock(c,2);', 'se64_tf_srwlock64(c,2)', 'legacy'),
    ('AcquireSRWLockExclusive', 'return child_srwlock(c,3);', 'se64_tf_srwlock64(c,3)', 'blocking'),
    ('AcquireSRWLockShared', 'return child_srwlock(c,4);', 'se64_tf_srwlock64(c,4)', 'blocking'),
    ('TryAcquireSRWLockExclusive', 'return child_srwlock(c,5);', 'se64_tf_srwlock64(c,5)', 'legacy'),
    ('TryAcquireSRWLockShared', 'return child_srwlock(c,6);', 'se64_tf_srwlock64(c,6)', 'legacy'),
)
# ---- R21 se64-glm-tfrace2: registry PUBLISHER rows stay turn-bound -----------------------
# The tfrace1 view law (nt_turnfree_block64.h) keeps a turn holder on the LOCK-FREE snapshot
# (regions + region_count, region_gate NULL), safe only under se_execution_refresh's invariant
# "All publishers must hold the same process turn": while a CPU holds (or lazily holds) the turn
# no publisher can run, so its snapshot cannot go stale and no descriptor read can tear. The
# phase-5.2 turn-free graduation admitted 9 allocator/VM rows whose only shared state is "behind
# their own gate" (5.1 class locked) - but their effect is to REWRITE the shared region registry
# in place under regions_gate (append, or swap-with-last + re-append), updating ONLY the calling
# CPU's snapshot. A turn-free publisher breaks the premise for EVERY snapshot reader:
#   R1 a turn holder (main Tier-0 / a turn-bound import / the D3D11 bridge se_call) scans a
#      stale prefix -> a span appended or moved beyond its count is invisible -> SE_MEMORY for
#      an address valid process-wide (arm O2b Map / O2d main bridge + ReadFileEx), and worse a
#      swap-with-last can TEAR a descriptor read (base from the old region, size/data from the
#      new) -> a wrong host pointer, silent corruption;
#   R2 a CPU with the turn LAZILY held inside a turn-free import body (an uncontended tf
#      EnterCriticalSection never drops the turn) - the same stale prefix (arm O2c EnterCS on
#      0xa0401ffa8, the N3z site class AFTER the tfrace1 fix, which only covers the turn-free
#      window R3).
# The d3dtf 'b' bridge already keeps exactly this law for its own publishers (Map/Unmap are
# classify==3 "keeps the process turn" because they publish/revoke regions), so the import table
# is the only hole. Fix: the publisher rows leave the turn-free set and stay DIRECT (tier 2 =
# se64_nt_import_turn_call64 -> nt_turn_in64/nt_turn_out64), i.e. the publish happens under the
# turn; every snapshot reader is exclusive again, the 107 non-publishing turn-free rows keep
# their route, and Tier-0 keeps the unlocked fast path. Cost is bounded: the device logs show
# these rows at single-digit Hz (O2d: VirtualFree 3747 calls / 26 min, free 16, calloc/malloc/
# HeapAlloc/_aligned 21 - the game's hot allocator is the in-guest arena).
# Mechanical proof (both directions, fail closed):
#   - every name below must STILL reach a registry write from its driver case body (else the
#     audit is stale and the row may be re-graduated deliberately);
#   - after the policy runs, NO remaining turn-free row may reach one (publisher_scan below) -
#     a future graduation that publishes cannot pass silently.
# The single documented exception is se_errno_crt_pick64's lazy page map, which is guarded by
# `if(!turn->held)return c->error=SE_TARGET;` (and retired by the eager errno arm anyway).
REGISTRY_WRITE_ROOTS = ('se_heap_attach', 'se_heap_free_unlocked', 'se_heap_map_unlocked',
                        'se_heap_remove64', 'se_vm_commit_unlocked', 'se_vm_decommit_unlocked',
                        'se_vm_release_unlocked', 'se_vm_remove_view', 'se_vm_reserve_unlocked')
TF_REGISTRY_WRITE = re.compile(
    r'\bh->regions\[[^]]*\]\s*=[^=]|\bh->count\+\+|--\w*h->count\b|\bh->count\s*=[^=]')
TF_ERRNO_LAZY_GUARD = ('if(!turn->held)return c->error=SE_TARGET;', 'if(se_heap_map(')
# The ONLY registry writes a turn-free row may reach: one-shot lazy page maps whose statement
# is dominated by an explicit turn-held guard in the SAME function (they need the turn, so they
# cannot publish turn-free; both are cold first-call setups). Each excuse is verified by its
# exact anchors on every build - drift fails closed into "publisher" and stops the build.
#   (owner fn, the turn-held guard, the guarded map call)
TF_LAZY_MAP_EXCUSES = (
    ('se_errno_crt_pick64(', 'if(!turn->held)return c->error=SE_TARGET;', 'if(se_heap_map('),
    ('child_kernel_misc_setup(', 'if(!turn||!turn->held||!turn->space)return c->error=SE_TARGET;', 'if(se_heap_map('),
)
# Fns whose EVERY registry write sits behind a top-of-function turn-held rejection (the whole
# body is turn-guarded: turn-free callers stop with SE_TARGET before any publish). Anchored to
# the exact guard text; drift drops the excuse and fails the build.
TF_TURN_GUARDED_FNS = (
    ('se_guest_thread_create_kind(', 'if(!turn->held||turn->process!=p->execution||turn->space!=p->space||security||'),
)
# the gate-taking wrappers whose bodies reach a root (stripped inside an excused fn so the
# transitive header resolution cannot flag the guarded call sites)
TF_PUBLISH_WRAPPERS = ('se_heap_map(', 'se_heap_free(', 'se_heap_remove64(', 'se_vm_reserve(',
                       'se_vm_commit(', 'se_vm_decommit(', 'se_vm_release(', 'se_heap_attach(')
_header_pub_cache = {}


def header_pub_text(name):
    """Body of a `static inline` header fn with ANY return type (the publisher helpers return
    int/uint64_t/void/pointers; header_fn_text's narrower index misses half of them)."""
    if not _header_pub_cache:
        for p in sorted(HERE.glob('*.h')):
            try:
                text = p.read_text()
            except OSError:
                continue
            for m in re.finditer(r'^static inline [\w ]*?\**(se_\w+)\s*\(', text, re.M):
                fn = m.group(1)
                if fn in _header_pub_cache:
                    continue
                i = text.find('{', m.end())
                semi = text.find(';', m.end())
                if i < 0 or (semi >= 0 and semi < i):
                    continue
                depth, j = 0, i
                try:
                    while True:
                        ch = text[j]
                        if ch == '{':
                            depth += 1
                        elif ch == '}':
                            depth -= 1
                            if depth == 0:
                                break
                        j += 1
                except IndexError:
                    continue
                _header_pub_cache[fn] = text[m.start():j + 1]
    return _header_pub_cache.get(name)


def driver_closure_texts(driver, body, defs):
    """Case body + every driver-internal child_* fn text it reaches, TRANSITIVELY, matching a
    bare NAME (not only a call): the heap rows pass their helper as a function-pointer argument
    (`child_crtheap(c,target,"HeapAlloc",child_heap_alloc)`), which tf_closure's call-site
    matcher misses. Order-independent, each fn included once."""
    out, seen, work = [body], set(), [body]
    while work:
        text = work.pop()
        for n in defs:
            if n in seen:
                continue
            if re.search(r'\b' + n + r'\b', text):
                seen.add(n)
                s, e = defs[n]
                piece = driver[s:e]
                out.append(piece)
                work.append(piece)
    return out


def publisher_scan(texts, name):
    """True when any of `texts` (driver closure bodies of one import) reaches a shared region
    registry WRITE, transitively through the static-inline header helpers (bounded depth).
    Names are matched bare (function-pointer arguments included)."""
    seen, work = {}, [t for t in texts if t]
    for _ in range(16):
        nxt = []
        for t in work:
            if id(t) in seen:
                continue
            seen[id(t)] = 1
            body = t
            # anchor-verified lazy-map excuses: the map needs the turn, so it cannot publish
            # turn-free. Any drift (guard reworded, second call added) drops the excuse and
            # the row is treated as a publisher -> build refuses (re-audit).
            for owner, guard, call in TF_LAZY_MAP_EXCUSES:
                if owner in body.split('\n', 1)[0] and guard in body and body.count(call) == 1:
                    body = body.replace(call, 'if(se64_lazy_guarded_map(', 1)
            # anchor-verified whole-body turn guards: every registry write in the fn is behind
            # the guard (a turn-free caller stops before reaching it).
            for owner, guard in TF_TURN_GUARDED_FNS:
                if owner in body.split('\n', 1)[0] and guard in body:
                    at = body.find(guard)
                    first_write = min([body.find(r + '(') for r in REGISTRY_WRITE_ROOTS
                                       if (r + '(') in body and body.find(r + '(') > 0] or [-1])
                    if 0 <= at < first_write:
                        for r in REGISTRY_WRITE_ROOTS + TF_PUBLISH_WRAPPERS:
                            body = body.replace(r, 'se64_turn_guarded_(')
            if TF_REGISTRY_WRITE.search(body):
                return True
            if any((r + '(') in body for r in REGISTRY_WRITE_ROOTS if r != name):
                return True
            nxt += [m.group(1) for m in re.finditer(r'\b(se_\w+)\b\s*[(;,&]', body)]
            nxt += [m.group(1) for m in re.finditer(r'\b(se_\w+)\b(?=\s*[,;)])', body)]
        resolved = []
        for fn in nxt:
            body = header_pub_text(fn)
            if body is not None:
                resolved.append(body)
            elif fn in REGISTRY_WRITE_ROOTS:
                return True  # root without a parseable body: treat as a publisher (fail closed)
        work = resolved
        if not work:
            break
    return False


PAR_PUBLISHER_TURNBOUND = {
    'VirtualAlloc': 'child_virtual_alloc -> se_vm_alloc_import -> se_vm_reserve_unlocked/'
                    'se_vm_commit_unlocked: swap-with-last rewrite of every span of the '
                    'reservation + append of the merged set (vm64.h)',
    'VirtualFree': 'child_virtual_free -> se_vm_free_import -> se_vm_decommit_unlocked/'
                   'se_vm_release_unlocked: the same rewrite (arm O2d streaming loop)',
    'HeapAlloc': 'child_crtheap -> child_heap_alloc -> se_heap_alloc_import -> '
                 'se_heap_map_unlocked: append (heap64.h)',
    'HeapFree': 'child_heaponly -> child_heap_free -> se_heap_free_import -> '
                'se_heap_free_unlocked: swap-with-last removal',
    'malloc': 'child_malloc -> se_heap_malloc -> se_heap_map_unlocked (non-arena blocks)',
    'free': 'child_free -> se_heap_free_import64 -> se_heap_free_unlocked',
    'calloc': 'child_calloc -> se_heap_calloc_import64 -> se_heap_map_unlocked',
    '_aligned_malloc': 'child_crtheap -> se_aligned_malloc_import -> se_heap_map_unlocked',
    '_aligned_free': 'child_heaponly -> se_aligned_free_import -> se_heap_free_unlocked',
    'CreateThread': 'child_create_thread -> se_guest_thread_create_import -> '
                    'se_guest_thread_create_kind (+se_guest_stack_reserve64): guest-stack VM '
                    'reserve/commit/release. The whole body sits behind a top !turn->held guard, '
                    'so turn-free it STOPS SE_TARGET today (latent boot/load stop) instead of '
                    'publishing; kept turn-bound the tier-2 acquire makes the guard pass and the '
                    'publish runs under the turn',
    'FormatMessageA': 'child_crtheap -> se_format_message_a_import: FORMAT_MESSAGE_'
                      'ALLOCATE_BUFFER allocates the out buffer with se_heap_malloc -> '
                      'se_heap_map_unlocked (a registry publish behind the family gate)',
    'LocalFree': 'child_heapfree family -> se_local_free_import: frees an owned heap block '
                 '-> se_heap_free_unlocked swap-with-last removal (registry publish)',
    'CoTaskMemAlloc': 'se_co_task_mem_alloc_import -> se_heap_map_unlocked (registry publish)',
    'CoTaskMemFree': 'se_co_task_mem_free_import -> se_heap_free_unlocked (registry publish)',
    '__std_exception_copy': 'se__std_exception_copy_import64: an owned message is duplicated '
                            'with se_heap_malloc -> se_heap_map_unlocked (registry publish)',
    '__std_exception_destroy': 'se__std_exception_destroy_import64: the owned message block is '
                               'released -> se_heap_free_unlocked (registry publish)',
    '_beginthread': 'se_guest_beginthread_import -> se_guest_thread_create_kind: guest-stack '
                    'VM reserve/commit (registry publish behind the top !turn->held guard; '
                    'turn-free it stops SE_TARGET today - same shape as CreateThread)',
    '_beginthreadex': 'se_guest_beginthreadex_import64 -> se_guest_thread_create_kind: the '
                      'same guest-stack VM reserve/commit publish',
    'localeconv': 'child_localeconv: the FIRST call allocates the lconv/scratch blocks with '
                  'se_heap_malloc -> se_heap_map_unlocked (unguarded lazy registry publish)',
}
PAR6_VARIANTS_C = '''/* SE64_IMPORT_FNS64 (R21 par6 step 2): turn-free variants of the SRW family. Reachable
 * ONLY through the wrapper tf branch (se64_nt_tf_ctx64: parallel NT armed, inside an NT
 * activation, call-out nesting 0), so serial NT, Tier-0 dispatch and guest callbacks keep
 * the original child_srwlock bodies. The whole protocol lives in srwlock64.h's ONE
 * implementation (registry node per guest address): uncontended ops keep the authority,
 * contended acquires drop a lazily-held turn before the condvar wait and re-take it
 * before the mutating decision (no guest access with an invalid view, nothing mutated on
 * a failed re-take). The wrapper's sync/log diagnostics and the release-op handoff hint
 * stay on the turn-bound path (documented deviation, same law as par3); the armed guard
 * and the stop/rip shape mirror child_srwlock exactly. */
static int se64_tf_srwlock64(SeCpu*c,unsigned index){
 static const unsigned ops[7]={SE_SRW_INIT64,SE_SRW_RELEASE_EXCLUSIVE64,SE_SRW_RELEASE_SHARED64,SE_SRW_ACQUIRE_EXCLUSIVE64,SE_SRW_ACQUIRE_SHARED64,SE_SRW_TRY_EXCLUSIVE64,SE_SRW_TRY_SHARED64};
 uint64_t thunk=UINT64_C(0x70010006c0)+16*index;
 if(!child_dispatch_armed||index>6){c->rip=thunk;return c->error=SE_TARGET;}
 uint64_t pc=c->rip;int rc=se_srwlock_import64(c,c->execution_context,ops[index]);
 if(rc&&!c->error)c->error=rc;
 if(rc&&c->rip==pc)c->rip=thunk;
 return rc;
}'''

# ---- R21 se64-opus-drvsmall step 1: the MSVCP clock/sleep rows (_Xtime_get_ticks, _Thrd_sleep) ----
# Device O13c: ~1.0k/s + ~0.9k/s turn-taking call-outs from low-rate sleeper threads. Both rows are
# SWITCH-routed in this driver (their mp_export indices 0x53/0x56 are not in msvcp140_64.h, so the
# pre-switch msvcp gate never serves them); 5.1 classes them 'legacy' for exactly ONE reason:
# the lazily-anchored advancing UTC clock (child_xtime_clock.ready, xtime64.h). The chain also
# runs the msvcp range gate in front of them, whose only effect for these two thunks is the lazy
# child_msvcp setup (child_msvcp_call: handled=0 for non-export indices).
# Graduation = freeze both lazy readinesses at NT arming (se64_import_msvcp_arm64, main holds the
# turn, BEFORE the import handoff: no turn-free caller exists yet), then:
#   _Xtime_get_ticks: DIRECT|TURNFREE through a tf branch that is the case body minus its
#     diagnostic log (child_utc_clock == the case's own clock call: same SeAdvancingClock64, same
#     scale, same anchor constant - anchored below), i.e. FILETIME-_Epoch in 100 ns ticks in RAX.
#   _Thrd_sleep: DIRECT|TURNFREE through a tf branch = se_thrd_sleep_import64_scaled (same xtime
#     validation, same ms rounding, same scale, same return slot/RAX) with the tf block protocol
#     instead of se_execution_leave/enter (the BLOCKFREE Sleep shape).
# Once ready, the clock is read-only (anchor fields never written again): concurrent readers race
# nothing. If either readiness is missing the tf branch STOPS (fail closed) - never a lazy write.
# Serial/Tier-0/call-out frames never enter the tf branch: their text and behavior are unchanged.
#   name, thunk, exact case-body anchor, tf call
MSVCP_CLOCK_SPECS = (
    ('_Xtime_get_ticks', 0x7001001530, 'return child_xtime_ticks(c);', 'se64_tf_xtime64(c)'),
    ('_Thrd_sleep', 0x7001001560, 'return child_thrd_sleep(c);', 'se64_tf_thrd_sleep64(c)'),
)
MSVCP_CLOCK_CLASS = ('legacy', 'unprotected lazy-init: ready@xtime64.h')
# Driver texts the variants and the arm rely on (any drift drops the rows: re-audit).
MSVCP_CLOCK_DRIVER_ANCHORS = (
    'static int child_msvcp_ready;',  # (the NT patch aligns the child_msvcp instance)
    'if(!child_msvcp_ready){if(se_msvcp64_setup(c,&child_msvcp,main_guest_turn.space,&crt))return c->error;'
    'child_msvcp_ready=1;se_execution_refresh(c,turn);}',
    '#define CHILD_DECLARED_UTC_FILETIME ((UINT64_C(1793113200)+UINT64_C(11644473600))*UINT64_C(10000000))',
    'static int child_utc_clock(void*p,uint64_t*out){(void)p;return se_advancing_filetime64_scaled('
    '&child_xtime_clock,child_time_scale(),CHILD_DECLARED_UTC_FILETIME,out);}',
    'uint64_t ft;if(se_advancing_filetime64_scaled(&child_xtime_clock,child_time_scale(),((UINT64_C(1793113200)'
    '+UINT64_C(11644473600))*UINT64_C(10000000)),&ft))return c->error=SE_TARGET;\n'
    ' uint64_t pc=c->rip;int rc=se_xtime_get_ticks_import64(c,ft);',
    'int rc=se_thrd_sleep_import64_scaled(c,c->execution_context,child_utc_clock,NULL,child_time_scale());',
)
# ---- R21 se64-opus-drvsmall step 2: two TURNFREE-proved rows the census cannot route DIRECT ----
# Both rows ALREADY pass the generic turn-free proof (5.1 class pure, clean wrapper closure, CRT arm
# narrowed, surgery: parallel-aware guard + atomic log counters) but have no census import family,
# so classify() leaves them on the dispatch chain (direct=False => the TURNFREE flag is never
# emitted). Explicit graduation, par4 style: anchored on thunk + exact case body, and REQUIRED to
# be in the proved turn-free set (no direct-but-turn-bound fallback: refuse the build instead).
#   mbsrtowcs_s: child_typed_crt(id 60, not a terminal id) -> se_mbsrtowcs_s_import64 = only
#     se_load/se_store/se_ptr on caller-supplied guest ranges + RAX/RIP/RSP of this CPU.
#   __stdio_common_vsprintf: child_plain_format64 -> se_crt_import(SE_CRT_VSPRINTF) ->
#     se_crt_vsprintf(secure=0): per-call SeFmtBuffer64 (malloc/realloc/free), guest reads via
#     se_load, ONE se_ptr write of the destination; no se_crt_constraint (secure only: the
#     non-secure misuse paths STOP); floats via se_fmt_float64: thread-local fenv
#     (feholdexcept/fesetenv) + errno saved/restored + localeconv() read of the host C locale
#     (no setlocale anywhere in the driver/headers; a non-'.' decimal point STOPS).
#   name, thunk, exact case-body anchor, header helpers whose texts must stay token-clean
DRVSMALL_DIRECT_SPECS = (
    ('mbsrtowcs_s', 0x7001002190,
     'return child_typed_crt(c,target,se_mbsrtowcs_s_import64,"mbsrtowcs_s",60);',
     ('se_mbsrtowcs_s_import64',)),
    ('__stdio_common_vsprintf', 0x7001001b90, 'return child_plain_format64(c);',
     ('se_crt_vsprintf', 'se_fmt_float64', 'se_fmt_append64', 'se_crt_import')),
)
DRVSMALL_DIRECT_FORBIDDEN = re.compile(r'\bsetlocale\b|se_heap_map|se_heap_malloc|se_heap_free|pthread_mutex_lock')
MSVCP_CLOCK_C = '''/* SE64_IMPORT_FNS64 (R21 se64-opus-drvsmall step 1): MSVCP clock rows. Reachable ONLY through the
 * wrapper tf branch (se64_nt_tf_ctx64: parallel NT armed, inside an NT activation, call-out nesting
 * 0). Deviation, documented: the first-8/16-calls diagnostic lines of the Tier-0 wrappers stay on the
 * turn-bound path (as for every tf variant). */
static void se64_import_msvcp_arm64(SeCpu *c) {
    /* Freeze the two lazy readinesses at NT arming (main holds the turn; runs before the import
     * handoff, so no turn-free caller exists yet). msvcp: exactly child_msvcp_call's lazy setup
     * (fixed SE_MSVCP64_DATA/IDCELL pages, same content) - after this the chain's msvcp range gate
     * is a pure no-op for the clock thunks, so the direct call runs what the chain runs. clock: the
     * first child_utc_clock read sets the anchor (wall value = the declared constant either way).
     * Fail-closed no-op: a failed setup leaves the lazy path exactly as before. */
    if (!child_dispatch_armed || !main_guest_turn.held || !main_guest_turn.space || c->error) return;
    if (!child_msvcp_ready) {
        if (se_msvcp64_setup(c, &child_msvcp, main_guest_turn.space, &crt)) return;
        child_msvcp_ready = 1;
        se_execution_refresh(c, &main_guest_turn);
    }
    if (!child_xtime_clock.ready) { uint64_t ft; (void)child_utc_clock(NULL, &ft); }
}
static int se64_tf_xtime64(SeCpu*c){
 if(!child_dispatch_armed||!__atomic_load_n(&child_xtime_clock.ready,__ATOMIC_ACQUIRE)){c->rip=UINT64_C(0x7001001530);return c->error=SE_TARGET;}
 uint64_t ft;if(child_utc_clock(NULL,&ft))return c->error=SE_TARGET;
 return se_xtime_get_ticks_import64(c,ft);
}
static int se64_tf_thrd_sleep_body64(SeCpu*c){
 const SeTimeScale64*scale=child_time_scale();
 uint64_t xt=se_winarg(c,0);if(c->error)return c->error;if(!xt)return c->error=SE_TARGET;
 int64_t sec=(int64_t)se_load(c,xt,8);int32_t nsec=(int32_t)(uint32_t)se_load(c,xt+8,4);if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error; /* genuine return slot before native effects */
 if(sec<0||nsec<0||nsec>=1000000000||sec>(INT64_MAX-SE_XTIME_EPOCH64)/10000000-1)return c->error=SE_TARGET;
 uint64_t target=(uint64_t)sec*10000000u+(uint64_t)nsec/100u+(uint64_t)SE_XTIME_EPOCH64,result=c->r[0];
 for(unsigned rounds=0;;++rounds){
  uint64_t now;if(child_utc_clock(NULL,&now))return c->error=SE_TARGET;
  if(now>=target)break;
  if(rounds>=1000000)return c->error=SE_TARGET;
  uint64_t ticks=target-now,ms=(ticks+9999)/10000; /* 100ns ticks -> ms, rounded up */
  if(ms>UINT32_MAX-1)ms=UINT32_MAX-1;
  ms=se_time_scale_timeout_dword64(scale,(uint32_t)ms);
  int dropped=se64_nt_tf_block64(c);
  struct timespec remaining={(time_t)(ms/1000),(long)(ms%1000)*1000000};int rc=0;
  while(nanosleep(&remaining,&remaining))if(errno!=EINTR){rc=-1;break;}
  if(se64_nt_tf_unblock64(c,dropped))return c->error=SE_TARGET;
  if(rc)return c->error=SE_TARGET;
 }
 return se_crt_return(c,result);
}
static int se64_tf_thrd_sleep64(SeCpu*c){
 if(!child_dispatch_armed||!c->execution_context||!__atomic_load_n(&child_xtime_clock.ready,__ATOMIC_ACQUIRE)){c->rip=UINT64_C(0x7001001560);return c->error=SE_TARGET;}
 uint64_t pc=c->rip;int rc=se64_tf_thrd_sleep_body64(c);
 if(rc&&c->rip==pc)c->rip=UINT64_C(0x7001001560);return rc;
}'''


# ---- R21 se64-glm-tsoimp1: x86-TSO bracket for DIRECT rows with PLAIN guest accesses --------
# Facts (agent table direct_rows_tso.tsv, c10 pipeline): the row bodies below move guest bytes
# with plain loads/stores (libc bulk / byte loops over se_ptr pointers) while the NT caller
# maps guest accesses LDAPR/STLR (--tso ldapr-stlr) and the DIRECT call site adds no barrier
# (native_tier64.py _imp_tail64/_import_chain: rc = imp(C); tier-2's turn enter is a no-op
# while the turn is lazily held). The exhaustive model check (tso/tso_imp_model64.c) proves
# the store-side pairs diverge from x86-TSO (NT STLR -> row plain STR, row -> next row); the
# minimal bracket per class lives in nt_import_tso64.h (dmb ishst before + dmb ishld after
# plain-STORE rows, dmb ishld after plain-LOAD-only rows; ordered-helper/kernel/no-guest rows
# need nothing - SE_GUEST_*_ORDER is at or above the NT mapping). --tso-bracket (default OFF:
# the driver text stays byte-identical) wraps exactly these rows' emitted functions so EVERY
# route of the row (turn-free NT site, tier-2 turn call, Tier-0 dispatch chain, tf branch)
# runs bracketed. Each row is re-proven on every bracketed build: it must still be routed,
# still be DIRECT, and its body closure must still show the plain-access evidence of its
# class (fail closed on drift).
TSO_BRACKET_SPECS = {
    'memcpy': 'stores', 'memmove': 'stores', 'memset': 'stores',          # CRT arms: libc bulk
    'strcpy_s': 'stores', 'strcat_s': 'stores',                            # se_ptr out + byte-loop stores
    'ReadFile': 'stores',      # tf fast path memcpy(output, e->map+cursor, n)
    'RegQueryValueExA': 'stores',  # memcpy(out, value->data, value->size)
    'memchr': 'loads', 'memcmp': 'loads',                                  # se_ptr + libc read pass
    'strchr': 'loads', 'strstr': 'loads', 'strcmp': 'loads',               # ordered scan + plain pass
}
TSO_STORE_EV = re.compile(r'\b(?:memcpy|memmove|memset)\s*\(')
TSO_STORE_EV2 = re.compile(r'out\[[A-Za-z_0-9+ ]*\]\s*=(?!=)')
TSO_LOAD_EV = re.compile(r'\b(?:memchr|memcmp|strchr|strstr)\s*\(')
TSO_LOAD_EV2 = re.compile(r'\b[ab]\[i\]\s*(?:==|!=|&&|\)|-|;)')
_TSO_HELPER_CAP = 96


def _plain_guest_evidence(driver, body, defs):
    """(has_plain_stores, has_plain_loads) of one row: case body + driver child_* closure +
    bounded transitive static-inline header helpers (se_crt_import CONST uses resolved to
    their arms). PLAIN STORES must appear in ONE resolved function text together with a
    se_ptr guest pointer (the store targets guest bytes). Plain LOADS may split across the
    closure (se_search_string validates via se_ptr, the caller's strchr/strstr/byte-loop
    pass reads the returned raw pointer), so the load evidence is closure-wide: a plain
    read pass AND a se_ptr validation somewhere in the same closure."""
    # closure over ALL driver statics (child_* AND fixture_*-style wrappers): bare-name
    # matching, each fn once - the same law as driver_closure_texts, widened because the
    # plain str* rows reach their helpers through fixture_* wrappers, not child_*.
    all_defs = {}
    for m in re.finditer(r'^static [^\n=;]*?\b([A-Za-z_]\w*)\s*\(', driver, re.M):
        fn = m.group(1)
        if fn in ('if', 'for', 'while', 'switch'):
            continue
        i = driver.find('{', m.end())
        semi = driver.find(';', m.end())
        if i < 0 or (semi >= 0 and semi < i):
            continue
        if fn in all_defs:
            continue
        depth, j = 0, i
        try:
            while True:
                ch = driver[j]
                if ch == '{':
                    depth += 1
                elif ch == '}':
                    depth -= 1
                    if depth == 0:
                        break
                j += 1
        except IndexError:
            continue
        all_defs[fn] = driver[m.start():j + 1]
    texts, seen_fn, work = [body], set(), [body]
    while work:
        t = work.pop()
        for n, piece in all_defs.items():
            if n in seen_fn:
                continue
            if re.search(r'\b' + n + r'\b', t):
                seen_fn.add(n)
                texts.append(piece)
                work.append(piece)
    arms, vals = crt_import_arms()
    work, seen, count = list(texts), set(), 0
    while work and count < _TSO_HELPER_CAP:
        t = work.pop(0)
        for const in re.findall(r'se_crt_import\([^;()]*?,\s*([A-Za-z0-9_]+)\s*\)', t):
            arm = arms.get(const)
            if arm is None and const.isdigit():
                for nm, v in vals.items():
                    if v == int(const):
                        arm = arms.get(nm)
                        break
            if arm is not None:
                texts.append(arm)
                work.append(arm)
        for n in set(re.findall(r'\b(se_\w+)\s*\(', t)):
            if n in seen:
                continue
            h = header_pub_text(n)
            if h is None:
                continue
            seen.add(n)
            count += 1
            texts.append(h)
            work.append(h)
            if count >= _TSO_HELPER_CAP:
                break
    stores = any(('se_ptr(' in t) and (TSO_STORE_EV.search(t) or TSO_STORE_EV2.search(t))
                 for t in texts)
    loads = (any(TSO_LOAD_EV.search(t) or TSO_LOAD_EV2.search(t) for t in texts)
             and any('se_ptr(' in t for t in texts))
    return stores, loads


def enabled64(environ=None):
    env = os.environ if environ is None else environ
    return env.get('SE64_IMPORT_FNS_BUILD') == '1'


def tso_bracket_enabled64(environ=None):
    env = os.environ if environ is None else environ
    return env.get('SE64_IMPORT_TSO_BRACKET') == '1'


def once(text, old, new, what):
    n = text.count(old)
    if n != 1:
        raise ValueError('SE64_IMPORT_FNS64 anchor %s: count %d != 1' % (what, n))
    return text.replace(old, new, 1)


def read_thunks(path):
    """thunks.txt -> {thunk: (dll, name, iat_slot)}; also asserts the canonical order."""
    out = {}
    for line in Path(path).read_text().splitlines():
        f = line.split()
        if len(f) == 4:
            out[int(f[0], 16)] = (f[1], f[2], int(f[3], 16))
    return check_canonical(out)


def thunks_from_image(path):
    """{thunk: (dll, name, iat_slot)} straight from the pinned image: PE order (dll order,
    symbol order) defines rank i <-> thunk 0x7001000000+16*i. Verified 1:1 against the
    driver-side thunks.txt of the current pinned build (596/596), so image and driver
    agree without any coordination."""
    from pe64 import Image
    out = {}
    rank = 0
    for dll in Image(path).imports():
        for sym in dll['symbols']:
            out[IMPORT_BASE + 16 * rank] = (dll['dll'], sym['name'], int(sym['iat'], 16))
            rank += 1
    return check_canonical(out)


def check_canonical(out):
    for i, thunk in enumerate(sorted(out)):
        if thunk != IMPORT_BASE + 16 * i:
            raise ValueError('import list breaks the canonical order at rank %d: 0x%x' % (i, thunk))
    if not out:
        raise ValueError('empty import list')
    return out


def imp_name(addr):
    return 'se_imp_%x' % addr


HANDOFF_FN = '''
/* SE64_IMPORT_FNS64: hand the import table to the native library at arming time (plan 4.6).
 * The library was dlopened by se64_nt_arm64 above; the same name yields the same handle.
 * A missing se64_nt_set_imports64 (older library) or a modified IAT leaves the library on
 * se_call: the Tier-0 route, unchanged. The exit-state poll replaces the per-dispatch
 * process-exit check for direct import calls (once per NT back-edge poll instead). */
static void se64_import_handoff64(void) {
    if (!__atomic_load_n(&se64_nt_ready64, __ATOMIC_ACQUIRE)) return;
    { const char *e = getenv("SE64_NT_DIRECT_IMPORTS"); /* run profile A/B: 0 = every import stays on se_call */
      if (e && e[0] == '0' && !e[1]) { fprintf(stderr, "nt64 imports=off reason=env\\n"); return; } }
    if (se64_nt_imports_disabled64()) { fprintf(stderr, "nt64 imports=off reason=switch\\n"); return; }
    const char *name = getenv("SE64_NT_LIB");
    void *lib = dlopen(name && *name ? name : "libse64native.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib && (!name || !*name)) lib = dlopen("libse64jit.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) { fprintf(stderr, "nt64 imports=off reason=dlopen\\n"); return; }
    int (*set_imports64)(const SeImportEntry64 *, unsigned) =
        (int (*)(const SeImportEntry64 *, unsigned))dlsym(lib, "se64_nt_set_imports64");
    if (!set_imports64) { fprintf(stderr, "nt64 imports=off reason=symbols\\n"); dlclose(lib); return; }
    if (!se64_import_iat_intact64()) { fprintf(stderr, "nt64 imports=off reason=iat_modified\\n"); dlclose(lib); return; }
    void (*set_exit_poll64)(int (*)(void)) = (void (*)(int (*)(void)))dlsym(lib, "se64_nt_set_exit_poll64");
    if (set_exit_poll64) set_exit_poll64(se64_import_exit_pending64);
    int n = set_imports64(se64_import_table64, se64_import_table_count64);
    fprintf(stderr, "nt64 imports=%d direct=%u turnfree=%u iat=ok exit_poll=%d\\n", n, se64_import_direct_count64,
            se64_import_turnfree_count64, set_exit_poll64 != 0);
    dlclose(lib); /* se64_nt_arm64 still holds its own reference: no unload */
}'''


def ordered_cases(driver):
    """(switch_start, default_at, parts, ordered) of the dispatch switch, where ordered is
    [(case_addr, raw_body_text)] in switch order. Shared by build() and the contract check."""
    switch_start = driver.index(SWITCH, driver.index(DEF_HEAD))
    default_at = driver.index('default:', switch_start)
    parts = re.split(r'(case UINT64_C\(0x[0-9a-f]+\):)', driver[switch_start:default_at])
    ordered = [(int(re.fullmatch(r'case UINT64_C\((0x[0-9a-f]+)\):', parts[i]).group(1), 16), parts[i + 1])
               for i in range(1, len(parts), 2)]
    if not ordered or len(ordered) != len({a for a, _ in ordered}):
        raise ValueError('dispatch switch parse drift (duplicate case label)')
    return switch_start, default_at, parts, ordered


# tokens that mean "this helper can run guest code or touch the turn protocol" (header-side)
TF_CB_TOKENS = re.compile(r'se_crt_callback|se_call\(|->dispatch\b|\.dispatch\b|se_execution_\w|'
                          r'se_window_message64|\blongjmp\b|se_eh_\w+_import64')

_header_cache = {}


def header_fn_text(name):
    """`static inline int <name>(...)` body from the runtime headers next to this tool (one
    level, no recursion). None when the name is not a header fn of that shape."""
    if not _header_cache:
        for p in sorted(HERE.glob('*.h')):
            try:
                text = p.read_text()
            except OSError:
                continue
            for m in re.finditer(r'^static inline (?:int|int64_t|uint64_t) (se_\w+)\(', text, re.M):
                fn = m.group(1)
                if fn in _header_cache:
                    continue
                i = text.find('{', m.end())
                semi = text.find(';', m.end())
                if i < 0 or (semi >= 0 and semi < i):
                    continue
                depth, j = 0, i
                try:
                    while True:
                        ch = text[j]
                        if ch == '{':
                            depth += 1
                        elif ch == '}':
                            depth -= 1
                            if depth == 0:
                                break
                        j += 1
                except IndexError:
                    continue
                _header_cache[fn] = text[m.start():j + 1]
    return _header_cache.get(name)


def crt_import_arms():
    """{constant-or-int: arm text} of the se_crt_import router (crt.h), fall-through aware,
    plus the SE_CRT_* enum values (implicit sequential order) used to resolve numeric args."""
    src = (HERE / 'crt.h').read_text()
    m = re.search(r'static inline int se_crt_import\(', src)
    if not m:
        raise ValueError('crt.h: se_crt_import not found')
    i = src.index('{', m.end())
    depth, j = 0, i
    while True:
        ch = src[j]
        if ch == '{':
            depth += 1
        elif ch == '}':
            depth -= 1
            if depth == 0:
                break
        j += 1
    router = src[i:j]
    vals, v = {}, 0
    for em in re.finditer(r'\b(SE_CRT_\w+)', src[:m.start()]):
        if em.group(1) not in vals:
            vals[em.group(1)] = v
            v += 1
    parts = re.split(r'(case ([A-Za-z0-9_]+):)', router)
    arms, pend = {}, []
    for k in range(1, len(parts), 3):
        label, body = parts[k + 1], parts[k + 2]
        pend.append(label)
        if body.strip():
            for p in pend:
                arms[p] = body
            pend = []
    return arms, vals


_CRT_ARMS = None


def crt_arm_clean(const, arms, vals):
    """True when the CONST-narrowed se_crt_import arm cannot reach guest code / the turn."""
    arm = arms.get(const)
    if arm is None and const.isdigit():
        for name, v in vals.items():
            if v == int(const):
                arm = arms.get(name)
                break
    if arm is None:
        return False  # unknown service constant: fail closed
    return not TF_CB_TOKENS.search(arm) and not TF_ERRNO.search(arm) and not TF_EXEC.search(arm)
# Inputs: the thread-safety classification of nt_import_classify64.py (step 5.1: exactly one of
# pure/locked/legacy/blocking/callback per import, every non-pure row with evidence) plus the
# driver text itself. An import is TURNFREE iff
#   (a) class pure|locked (its shared state is none or behind its own gate),
#   (b) the classification closure has NO execution-turn token (imports that take/release/refresh
#       the turn - SetEvent/ResetEvent/CS/waits - keep the turn: they are the turn protocol) and
#       NO guest-callback token,
#   (c) its driver wrapper closure passes the mechanical checks below (the classification is
#       trusted for header code, the driver text is re-verified here because this recipe rewrites
#       it): no se_execution_* call, no se_errno lazy-page use, no stop-guard that requires the
#       main-thread identity (turn/execution_context ==/&= main_guest_turn), and
#   (d) the census direct rules hold (a raising/unwinding/callback import keeps the chain).
# For every flagged import the wrappers in its closure get two provably-serial-identical edits:
#   - turn-identity guards `!turn->held` -> `!(turn->held||se64_nt_turnfree_ctx64(c))`
#     (nt_turnfree_ctx64.h; the flag is 0 unless parallel NT is armed, and the only turn-free
#     callers are exactly the TURNFREE import calls the NT library makes), and
#   - diagnostic counters `logs++`-style -> __atomic_fetch_add (P1: hot-import trace counters).
TF_MAINSTOP = re.compile(r'main_guest_turn')          # statement-level check below pairs it with a stop
TF_EXEC = re.compile(r'se_execution_\w')
TF_ERRNO = re.compile(r'se_errno')
TF_GUARD_OLD = '!turn->held'
TF_GUARD_NEW = '!(turn->held||se64_nt_turnfree_ctx64(c))'
TF_DIAG_COUNTER = re.compile(  # file-scope diagnostic counters (5.1 DIAG_RE names) touched turn-free
    r'(?<![\w.>])([A-Za-z_][A-Za-z_0-9]*(?:_count_unrecorded|_count|_calls|_queries|_searches|'
    r'_lowers|_splits|_compares|_tokens|_trace|_logged))(?=\+\+|--)')
TF_LOGS_INC = re.compile(r'\blogs\+\+|\blogs\[([A-Za-z_0-9]+)\]\+\+')


def driver_fn_defs(driver):
    """{name: (start, end, text)} of the driver-internal `static ... child_<name>(...)` function
    definitions (line-start anchors, brace-matched). Fail closed on redefinitions."""
    defs, order = {}, []
    for m in re.finditer(r'^static [^\n=;]*?\b(child_\w+)\s*\(', driver, re.M):
        name = m.group(1)
        # a forward declaration (`...);`) is not a definition: the next ';' must not precede '{'
        i = driver.find('{', m.end())
        semi = driver.find(';', m.end())
        if i < 0 or (semi >= 0 and semi < i):
            continue
        if name in defs:
            raise ValueError('driver fn %s defined twice' % name)
        depth, j = 0, i
        while True:
            ch = driver[j]
            if ch == '{':
                depth += 1
            elif ch == '}':
                depth -= 1
                if depth == 0:
                    break
            j += 1
        defs[name] = (m.start(), j + 1)
        order.append(name)
    return defs, order


def tf_closure(driver, body, defs):
    """driver-internal callees (transitive) of a case body, as {name: text}."""
    out, work = {}, [n for n in defs if re.search(r'\b' + n + r'\s*\(', body)]
    while work:
        n = work.pop()
        if n in out:
            continue
        s, e = defs[n]
        out[n] = driver[s:e]
        work += [m for m in defs if m not in out and re.search(r'\b' + m + r'\s*\(', out[n])]
    return out


def turnfree_policy(driver, imports, classes):
    """(turnfree:set(thunk), surgery:set(fn), evidence:list, dropped:Counter, tf_calls:dict).
    `imports` = {thunk: case body}; `classes` = {thunk: row dict} (import_classes.tsv).
    Decision = (a) 5.1 class pure|locked, (b) no execution-turn token in the 5.1 closure,
    (c) driver-wrapper closure free of turn ops / lazy errno page / main-turn identity stops,
    (d) header-side verification: every se_crt_import(...) use narrowed to its service arm and
    every directly referenced se_*_import64 helper checked one level; callback-token noise of
    the shared router is excused exactly when the narrowed route is clean (the 5.1 curated
    class already reviewed the family, this re-proves the specific route in this driver).
    R21 par3 step 2: the curated BLOCKFREE blocking set bypasses (a)-(d) for a dedicated
    wrapper tf branch (each variant is the import's unarmed native protocol + the tf block
    protocol; the Tier-0 body is untouched), gated on the exact case-body anchor, the 5.1
    class and the census eh-boundary set. Step 3 excuses: the shared errno-CRT helper
    (page mapped eagerly at arming) and bare se_execution_refresh statements (rewritten
    held-conditional: serial value-identical).
    R21 par4: rows in PAR4_TURNBOUND become DIRECT but stay turn-bound (wrapper closure not
    clean - recorded reason); rows in PAR4_TURNFREE_EXTRA additionally prove their deeper
    helper closure (any depth, explicit list) and extra driver fns (checked + surgery).
    R21 par5: rows in PAR5_SPECS (PeekMessageA/ReadFile) - each with its own anchored proof
    (see PAR5_SPECS above); ReadFile additionally requires the eager files arm and emits an
    extra wrapper guard (child_file_tf_ready) plus the arm call at NT arming."""
    global _CRT_ARMS
    from eh_boundary_set64 import REQUIRED_BOUNDARY64
    defs, _ = driver_fn_defs(driver)
    _CRT_ARMS = crt_import_arms()
    boundary = dict(REQUIRED_BOUNDARY64)
    blockfree = {s[0]: s for s in BLOCKFREE_SPECS}
    msvcp_clock = {s[0]: s for s in MSVCP_CLOCK_SPECS}
    msvcp_clock_ok = all(a in driver for a in MSVCP_CLOCK_DRIVER_ANCHORS)
    par5 = {s[0]: s for s in PAR5_SPECS}
    par6 = {s[0]: s for s in PAR6_SPECS}
    par5_guards, par5_arms = {}, set()
    par6_used = False
    par4_tb = {}  # name -> (thunk, reason) resolved against the thunk table below
    errno_arm_ok = 'CHILD_ERRNO_STATE' in driver and 'child_errno_ready' in driver
    turnfree, surgery, ev, dropped, tf_calls = set(), set(), [], Counter(), {}
    errno_direct = set()  # step 3: imports served by the shared errno route (page armed eagerly)
    par4_evidence = []
    for addr in sorted(imports):
        row = classes.get(addr)
        if row is None:
            dropped['no_class_row'] += 1
            continue
        name = row['name']
        if name in PAR4_TURNBOUND:
            # par4: DIRECT (family/graduation) but the wrapper closure is NOT clean - the
            # turn serializes the recording it does, so it must keep the turn.
            dropped['par4_turnbound_wrapper'] += 1
            par4_evidence.append({'thunk': '0x%x' % addr, 'name': name, 'class': row['class'],
                                  'turnfree': 0, 'direct': 1,
                                  'evidence': 'DIRECT but turn-bound: ' + PAR4_TURNBOUND[name]})
            continue
        if name in PAR_PUBLISHER_TURNBOUND:
            # tfrace2: DIRECT but turn-bound because the import PUBLISHES the shared region
            # registry (append / swap-with-last rewrite), which only the process turn may
            # serialize against the lock-free snapshot readers (tfrace1 law premise).
            # Anchored both ways: the closure must still reach a registry write.
            pub_closure = driver_closure_texts(driver, imports[addr], defs)
            if not publisher_scan(pub_closure, name):
                raise ValueError('tfrace2 publisher row %s no longer reaches a registry write '
                                 '(stale audit: re-graduate it deliberately)' % name)
            dropped['registry_publisher'] += 1
            par4_evidence.append({'thunk': '0x%x' % addr, 'name': name, 'class': row['class'],
                                  'turnfree': 0, 'direct': 1,
                                  'evidence': 'DIRECT but turn-bound (registry publisher): ' +
                                              PAR_PUBLISHER_TURNBOUND[name] +
                                              ' - a turn-free publish breaks the tfrace1 '
                                              'snapshot-reader invariant (arms O2b/O2c/O2d)'})
            continue
        if name in msvcp_clock:
            # R21 se64-opus-drvsmall step 1 (see MSVCP_CLOCK_SPECS): anchored on thunk, case
            # body, the exact 5.1 class+evidence (the lazy clock anchor is the ONLY reason) and
            # the driver texts the variants/arm rely on; the eh-boundary gate as everywhere.
            _, want_addr, anchor, tf_call = msvcp_clock[name]
            why = None
            if addr != want_addr:
                why = 'msvcp_clock_thunk'
            elif addr in boundary:
                why = 'msvcp_clock_eh_boundary'
            elif (row['class'], (row['evidence'] or '').strip()) != MSVCP_CLOCK_CLASS:
                why = 'msvcp_clock_class_' + row['class']
            elif imports[addr].strip() != anchor:
                why = 'msvcp_clock_body_drift'
            elif not msvcp_clock_ok:
                why = 'msvcp_clock_driver_anchor'
            if why:
                dropped[why] += 1
                continue
            turnfree.add(addr)
            tf_calls[addr] = tf_call
            ev.append({'thunk': '0x%x' % addr, 'name': name, 'class': row['class'],
                       'evidence': 'msvcp clock tf branch: lazy clock anchor + lazy msvcp setup frozen at '
                                   'NT arming (se64_import_msvcp_arm64); read-only advancing clock after; '
                                   'sleep = tf block protocol; anchor %r' % anchor,
                       'wrappers': ['<tf branch>'], 'crt_arms': [], 'helpers': []})
            continue
        if name in blockfree:
            _, anchor, tf_call, want_class = blockfree[name]
            why = None
            if addr in boundary:
                why = 'blockfree_eh_boundary'
            elif row['class'] != want_class:
                why = 'blockfree_class_' + row['class']
            elif imports[addr].strip() != anchor:
                why = 'blockfree_body_drift'
            elif not errno_arm_ok and 'errno' in name.lower():
                why = 'blockfree_errno_state_missing'
            if why:
                dropped[why] += 1
                continue
            turnfree.add(addr)
            tf_calls[addr] = tf_call
            ev.append({'thunk': '0x%x' % addr, 'name': name, 'class': row['class'],
                       'evidence': 'blockfree tf branch (%s): unarmed native protocol + tf '
                                   'block protocol; leaf gate only; anchor %r' % (row['evidence'] or 'internally locked', anchor[:44]),
                       'wrappers': ['<tf branch>'], 'crt_arms': [], 'helpers': []})
            continue
        if name in par5:
            _, anchor, tf_call, want_class, guard, arm, need_fns = par5[name]
            why = None
            if addr in boundary:
                why = 'par5_eh_boundary'
            elif row['class'] != want_class:
                why = 'par5_class_' + row['class']
            elif imports[addr].strip() != anchor:
                why = 'par5_body_drift'
            else:
                for fn in need_fns:
                    # driver_fn_defs indexes the child_* definitions; the driver's own turn
                    # impls (se64_nt_turn_*_impl64) are plain statics - presence check
                    if fn in defs:
                        continue
                    if fn.startswith('child_') or ('static int %s(' % fn) not in driver:
                        why = 'par5_fn_missing@' + fn
                        break
            if why:
                dropped[why] += 1
                continue
            turnfree.add(addr)
            tf_calls[addr] = tf_call
            if guard:
                par5_guards[addr] = guard
            if arm:
                par5_arms.add(arm)
            ev.append({'thunk': '0x%x' % addr, 'name': name, 'class': row['class'],
                       'evidence': 'par5 tf branch: ' + PAR5_SPECS[[s[0] for s in PAR5_SPECS].index(name)][0] +
                                   ' - no guest-code route without the turn (peek: player transition declines; '
                                   'read: no lazy attach, syscall layer serves unattached tokens); anchor %r' % anchor[:44],
                       'wrappers': ['<tf branch>'], 'crt_arms': [], 'helpers': []})
            continue
        if name in par6:
            # R21 par6: the SRW family - one anchored proof per row. srwlock64.h is
            # internally locked (registry node per guest address: leaf pthread mutex +
            # condvar; guest word mirrors the model states under the node gate; the block
            # protocol drops a lazily-held turn around the contended wait and re-takes it
            # before the mutating decision), so the row needs neither the turn nor the
            # chain. The 5.1 class gates the family knowledge (legacy = old plain-store
            # model, blocking = the two contended acquires), the anchor pins the exact
            # child_srwlock call, and the eh-boundary gate ran above.
            _, anchor, tf_call, want_class = par6[name]
            why = None
            if addr in boundary:
                why = 'par6_eh_boundary'
            elif row['class'] != want_class:
                why = 'par6_class_' + row['class']
            elif imports[addr].strip() != anchor:
                why = 'par6_body_drift'
            if why:
                dropped[why] += 1
                continue
            turnfree.add(addr)
            tf_calls[addr] = tf_call
            par6_used = True
            ev.append({'thunk': '0x%x' % addr, 'name': name, 'class': row['class'],
                       'evidence': 'par6 tf branch: internally-locked SRW registry node '
                                   '(leaf mutex+cond keyed by guest address; guest word mirrors 0/1/2n '
                                   'under the node gate; tf block protocol around the contended wait, '
                                   're-take before the mutating decision); anchor %r' % anchor[:44],
                       'wrappers': ['<tf branch>'], 'crt_arms': [], 'helpers': []})
            continue
        if row['class'] not in ('pure', 'locked'):
            dropped['class_' + row['class']] += 1
            continue
        # step 3 excuse: a 5.1 closure whose ONLY turn token is the post-call region-view
        # refresh - it is rewritten held-conditional (serial value-identical: held==1 there).
        tokens = [t for t in row['turn_tokens'].split(';') if t.strip()]
        if tokens and set(tokens) != {'se_execution_refresh'}:
            dropped['turn_tokens(5.1 closure)'] += 1
            continue
        refresh_excused = bool(tokens)
        closure = tf_closure(driver, imports[addr], defs)
        texts = [imports[addr]] + [closure[n] for n in sorted(closure)]
        why = None
        for n in sorted(closure):
            text = closure[n]
            if TF_ERRNO.search(text) and 'CHILD_ERRNO_STATE' not in text:
                why = 'se_errno_lazy_page@' + n
                break
            if TF_ERRNO.search(text) and not errno_arm_ok:
                why = 'se_errno_lazy_page@' + n
                break
            stmts = [s for s in text.split(';') if TF_EXEC.search(s)]
            bad = [s for s in stmts if s.strip() not in ('se_execution_refresh(c,turn)', 'if(!rc)se_execution_refresh(c,turn)')]
            if bad:
                why = 'se_execution_token@' + n
                break
            for stmt in text.split(';'):
                if TF_MAINSTOP.search(stmt) and ('SE_TARGET' in stmt or 'return c->error=' in stmt):
                    why = 'main_turn_identity_stop@' + n
                    break
            if why:
                break
        if why:
            dropped[why.split('@')[0]] += 1
            continue
        helpers = sorted({h for t in texts for h in re.findall(r'\b(se_\w+_import64)\b', t)})
        for h in helpers:
            ht = header_fn_text(h)
            if ht is not None and TF_CB_TOKENS.search(ht):
                why = 'helper_token@' + h
                break
        if why:
            dropped[why.split('@')[0]] += 1
            continue
        crt_uses = [c for t in texts for c in re.findall(r'se_crt_import\([^;()]*?,\s*([A-Za-z0-9_]+)\s*\)', t)]
        for c in crt_uses:
            if not crt_arm_clean(c, *_CRT_ARMS):
                why = 'crt_service_arm@' + c
                break
        if why:
            dropped[why.split('@')[0]] += 1
            continue
        if row['callback_tokens'].strip() and not crt_uses:
            # 5.1 saw a guest-code token somewhere deeper: not attributable to the shared
            # CRT router we just narrowed -> fail closed, keep the turn for this import.
            dropped['callback_tokens_unattributed'] += 1
            continue
        # R21 par4: the par4 rows prove MORE than the one-level scan sees - the deeper
        # header helper closure (explicit list, any depth) and extra driver fns (the
        # QPC wrapper's recipe-emitted post-prefix route child_perf included).
        if name in PAR4_TURNFREE_EXTRA:
            spec = PAR4_TURNFREE_EXTRA[name]
            if addr in boundary:
                dropped['par4_eh_boundary'] += 1
                continue
            bad = None
            for h in spec['helpers']:
                ht = header_fn_text(h)
                if ht is None:
                    bad = 'par4_helper_missing@' + h
                    break
                if TF_CB_TOKENS.search(ht) or TF_EXEC.search(ht) or TF_ERRNO.search(ht):
                    bad = 'par4_helper_token@' + h
                    break
            for fn in spec['extra_fns']:
                if fn not in defs:
                    bad = 'par4_extra_fn_missing@' + fn
                    break
                text = driver[defs[fn][0]:defs[fn][1]]
                if TF_CB_TOKENS.search(text) or TF_EXEC.search(text) or TF_ERRNO.search(text):
                    bad = 'par4_extra_fn_token@' + fn
                    break
                if re.search(r'main_guest_turn', text):
                    bad = 'par4_extra_fn_main_turn@' + fn
                    break
            if bad:
                dropped[bad.split('@')[0]] += 1
                continue
            surgery.update(spec['extra_fns'])
            ev.append({'thunk': '0x%x' % addr, 'name': name, 'class': row['class'],
                       'evidence': (row['evidence'] or 'pure per 5.1 closure') +
                                   ' + par4 helper/leaf proof: ' + spec['leaf'],
                       'wrappers': sorted(closure) + list(spec['extra_fns']),
                       'crt_arms': crt_uses, 'helpers': helpers + list(spec['helpers'])})
            turnfree.add(addr)
            continue
        turnfree.add(addr)
        surgery.update(closure)
        if refresh_excused:
            surgery.update(n for n in closure if 'se_execution_refresh(c,turn)' in closure[n])
        ev.append({'thunk': '0x%x' % addr, 'name': row['name'], 'class': row['class'],
                   'evidence': row['evidence'] or 'pure per 5.1 closure',
                   'wrappers': sorted(closure),
                   'crt_arms': crt_uses, 'helpers': helpers})
    # step 3 graduation: the _errno thunk itself. Its case body is the shared errno-CRT
    # import helper; the ONLY turn dependency left is the lazy page map inside
    # se_errno_crt_pick64, which se64_import_errno_arm64 retires at NT arming (the pick's
    # ready path is slot-pointer identity + caller-local state, and its lazy branch still
    # fails closed turn-free - proven by the S5 negative). The census direct rule cannot
    # see this (family None => eh artifact), so the recipe records the graduation explicitly.
    for addr in sorted(imports):
        row = classes.get(addr)
        if row is None or row['name'] != '_errno':
            continue
        if addr in boundary:
            dropped['errno_eh_boundary'] += 1
            continue
        body = imports[addr].strip()
        closure = tf_closure(driver, body, defs)
        shape = errno_arm_ok and body == 'return child_errno_import(c);' and bool(closure)
        for n in sorted(closure):
            text = closure[n]
            if 'CHILD_ERRNO_STATE' not in text or not TF_ERRNO.search(text):
                shape = False
            if TF_CB_TOKENS.search(text) or TF_EXEC.search(text.replace('se_errno', 'X')):
                shape = False
        if not shape:
            dropped['errno_family_shape'] += 1
            continue
        turnfree.add(addr)
        errno_direct.add(addr)
        ev.append({'thunk': '0x%x' % addr, 'name': '_errno', 'class': row['class'],
                   'evidence': 'step 3 eager errno arm: page mapped at NT arming '
                               '(se64_import_errno_arm64), pick ready path pure, lazy branch '
                               'fails closed; body is the shared errno-CRT helper',
                   'wrappers': sorted(closure), 'crt_arms': [], 'helpers': []})
    ev += par4_evidence  # par4 DIRECT-but-turnbound rows, with the recorded reason
    # tfrace2 SAFETY NET: no remaining turn-free row may reach a shared region registry write.
    # This is the load-bearing half of the fix: a future graduation that publishes cannot pass
    # silently - the build refuses instead of shipping the O2b/O2c/O2d race.
    for addr in sorted(turnfree):
        row = classes.get(addr)
        closure = driver_closure_texts(driver, imports[addr], defs)
        if publisher_scan(closure, row['name'] if row else hex(addr)):
            raise ValueError('turn-free row 0x%x (%s) publishes the region registry: the '
                             'tfrace1 snapshot-reader invariant needs the turn for it'
                             % (addr, row['name'] if row else '?'))
    return turnfree, surgery, ev, dropped, tf_calls, errno_direct, par5_guards, par5_arms, par6_used


TF_REFRESH_FORMS = (('se_execution_refresh(c,turn);', 'if(turn->held)se_execution_refresh(c,turn);'),)
# (the bare statement form only: an `if(!rc)` prefix stays a compound `if(!rc)if(turn->held)`,
#  never re-matched - the old two-form order rewrote the tail twice into `if(..)if(..)`)


def apply_turnfree_surgery(driver, surgery):
    """Rewrite the closure fn texts in place: parallel-aware turn guards + atomic diagnostic
    counters + held-conditional post-call region refreshes (R21 par3 step 3: serial callers
    hold the turn, so `if(turn->held)` is value-identical there; a turn-free caller skips the
    refresh - its region view is only ever moved by the turn protocol it never left).
    Returns (driver, counts). Fail closed if a rewrite pattern is absent everywhere
    while the surgery set is non-empty only when that is expected (all patterns are optional
    per fn). Serial-mode identity: every rewrite is a value-identical expression when
    se64_nt_turnfree_flag64 == 0 (see nt_turnfree_ctx64.h)."""
    if not surgery:
        return driver, {'guards': 0, 'logs': 0, 'counters': 0, 'refreshes': 0, 'fns': 0, 'guard_frozen': 0}
    defs, _ = driver_fn_defs(driver)
    # R21 tfaudit1 (H1): a fn whose '!turn->held' guard IS a publisher-excuse anchor
    # (TF_LAZY_MAP_EXCUSES / TF_TURN_GUARDED_FNS) must NOT have that guard weakened - the
    # excuse means "a turn-free caller of this body STOPS before any registry write", and
    # the tfrace2 safety net validates exactly that text. Weakening it would let a turn-free
    # caller publish the region registry without the turn (the O2b/O2c/O2d class) while the
    # net, which scans the PRE-surgery driver, still believes the excuse. Fail closed.
    guard_frozen = set()
    for n in surgery:
        if n not in defs:
            raise ValueError('turnfree surgery fn %s not found' % n)
        head = driver[defs[n][0]:defs[n][1]].split('\n', 1)[0]
        for owner, _g, _c in TF_LAZY_MAP_EXCUSES:
            if owner in head:
                guard_frozen.add(n)
        for owner, _g in TF_TURN_GUARDED_FNS:
            if owner in head:
                guard_frozen.add(n)
    spans = []
    guards = logs = counters = refreshes = 0
    for n in surgery:
        s, e = defs[n]
        text = driver[s:e]
        if n in guard_frozen:
            new, k = text, 0  # the guard is the fail-closed anchor: keep it verbatim
        else:
            new, k = text.replace(TF_GUARD_OLD, TF_GUARD_NEW), text.count(TF_GUARD_OLD)
        guards += k
        for old, newf in TF_REFRESH_FORMS:  # longest form first: the if(!rc) wrapper stays intact
            k2 = new.count(old)
            if k2:
                new = new.replace(old, newf)
                refreshes += k2

        def logs_sub(m):
            nonlocal logs
            logs += 1
            if m.group(1):
                return '__atomic_fetch_add(&logs[%s],1,__ATOMIC_RELAXED)' % m.group(1)
            return '__atomic_fetch_add(&logs,1,__ATOMIC_RELAXED)'

        new = TF_LOGS_INC.sub(logs_sub, new)
        diag = sorted(set(TF_DIAG_COUNTER.findall(new)))

        def diag_sub(m):
            nonlocal counters
            counters += 1
            return '__atomic_fetch_add(&%s,1,__ATOMIC_RELAXED)' % name

        for name in diag:
            new = re.sub(r'(?<![\w.])' + re.escape(name) + r'\+\+', diag_sub, new)
        if new != text:
            spans.append((s, e, new))
    if not spans:
        return driver, {'guards': 0, 'logs': 0, 'counters': 0, 'refreshes': 0, 'fns': 0}
    spans.sort()
    for (s1, e1, _), (s2, _, _) in zip(spans, spans[1:]):
        if e1 > s2:
            raise ValueError('turnfree surgery spans overlap')
    out, pos = [], 0
    for s, e, new in spans:
        out.append(driver[pos:s])
        out.append(new)
        pos = e
    out.append(driver[pos:])
    return ''.join(out), {'guards': guards, 'logs': logs, 'counters': counters, 'refreshes': refreshes, 'fns': len(spans), 'guard_frozen': len(guard_frozen)}


def build(driver, thunks, classes=None, ntdiag_stamp=False, tso_bracket=False):
    """(patched driver, metadata). Raises on any drift from the generated shapes.
    With `classes` (import_classes.tsv rows, phase 5.1) the recipe additionally computes the
    per-import turn policy: SE_IMP_TURNFREE64 rows + the two serial-identical wrapper edits
    (parallel-aware turn guards, atomic diagnostic counters). Without it the output is exactly
    the pre-5.2 recipe. `ntdiag_stamp` (R21 par5, --ntdiag-stamp: the diagnostic candidate
    build only, OFF by default so the accepted candidate text stays byte-identical) prefixes
    every se_imp_<thunk> wrapper with se_ntdiag_stamp_imp64(target): under the ntdiag2
    acquisition-reason law (nt_diag64.h) that line records the thunk as this thread's tfu key
    and classifies ONLY a still-awaiting call-out acquisition - i.e. the turn-bound DIRECT
    import's own acquire (se64_nt_import_turn_call64 -> call-out enter -> wrapper entry) gets
    kind=imp under its own thunk key. A TURN-FREE call can never re-label: it holds nothing
    (no open segment) or runs inside a live era (kind != CO_WAIT), so it merely refreshes the
    tfu key (02:58 N3r: turn-free TlsGetValue/GetCurrentThreadId/SRW stamps used to re-label
    lazily held segments)."""
    from eh_boundary_set64 import FAMILIES, RAISING_TOKENS
    from nt_import_census64 import split_switch, family_of, classify

    if MARKER in driver:
        raise ValueError('SE64_IMPORT_FNS64 already applied')
    if INCLUDE_ANCHOR not in driver:
        raise ValueError('apply nt_driver_patch64.py first (include anchor missing)')
    prelude, bodies, _ = split_switch(driver)
    if len(bodies) < 2:
        raise ValueError('dispatch switch parse drift')
    # ordered case labels + bodies; fall-through groups (empty bodies) resolve to the
    # body of the next non-empty case - the shared text every label of the group runs.
    switch_start, default_at, parts, ordered = ordered_cases(driver)
    if len(ordered) != len(bodies) or {a for a, _ in ordered} != set(bodies):
        raise ValueError('dispatch switch parse drift (ordered vs dict)')
    eff, pending = {}, []
    for addr, body in ordered:
        pending.append(addr)
        if body.strip():
            for p in pending:
                eff[p] = body
            pending = []
    if pending:
        raise ValueError('fall-through group without a body before default: %s' % [hex(a) for a in pending])
    imports = {a: eff[a] for a in eff if IMPORT_BASE <= a < IMPORT_BASE + 0x1000000}
    if not imports:
        raise ValueError('no import cases in the dispatch switch')

    # ---- phase 5.2 turn policy (opt-in via --turnfree): flags + wrapper surgery -------------
    turnfree, surgery_meta, tf_evidence, tf_dropped, tf_calls, errno_direct = set(), {}, [], Counter(), {}, set()
    par5_guards, par5_arms = {}, set()
    par6_used = False
    par4_direct = {}
    if classes is not None:
        turnfree, surgery, tf_evidence, tf_dropped, tf_calls, errno_direct, par5_guards, par5_arms, par6_used = turnfree_policy(driver, imports, classes)
        driver, surgery_meta = apply_turnfree_surgery(driver, surgery)
        # fresh offsets after the (pure-text) wrapper edits
        switch_start, default_at, parts, ordered = ordered_cases(driver)
        # R21 tfaudit1 (H1 belt-and-braces): the tfrace2 safety net must hold on the text
        # that actually SHIPS. turnfree_policy scanned the PRE-surgery driver; the surgery
        # rewrites guards/counters/refreshes inside closure fns, so re-derive the case
        # bodies from the patched driver and re-run publisher_scan with the excuses
        # evaluated against the POST-surgery fn texts (a weakened excuse guard drops the
        # excuse and must fail the build here, not on a device arm).
        eff_post = {}
        pending_post = []
        for addr, body in ordered:
            pending_post.append(addr)
            if body.strip():
                for p in pending_post:
                    eff_post[p] = body
                pending_post = []
        if pending_post:
            raise ValueError('fall-through group without a body before default: %s' % [hex(a) for a in pending_post])
        defs_post, _ = driver_fn_defs(driver)
        for addr in sorted(turnfree):
            row = classes.get(addr)
            closure = driver_closure_texts(driver, eff_post[addr], defs_post)
            if publisher_scan(closure, row['name'] if row else hex(addr)):
                raise ValueError('turn-free row 0x%x (%s) reaches a region registry write in the '
                                 'POST-surgery driver (a weakened excuse guard or a new publish '
                                 'path: re-audit the row)' % (addr, row['name'] if row else '?'))
    # R21 par4 explicit DIRECT graduations (the census direct rule cannot see these two rows:
    # memchr's armed-guard body, QPC's clock family + perf-gate dual route). Anchored on the
    # exact case text; any drift of body, thunk or name refuses the build.
    for name, addr, anchor in PAR4_DIRECT_SPECS:
        if thunks.get(addr, ('', '', 0))[1] != name:
            raise ValueError('par4 direct spec 0x%x is not %s in the thunk table' % (addr, name))
        if addr not in imports:
            raise ValueError('par4 direct spec 0x%x (%s) is not switch-routed' % (addr, name))
        if imports[addr].strip() != anchor:
            raise ValueError('par4 direct spec %s: case body drifted - re-audit the graduation' % name)
        par4_direct[addr] = name
    # R21 se64-opus-drvsmall step 2 (DRVSMALL_DIRECT_SPECS): explicit DIRECT for two proved
    # TURNFREE rows. Only applies with the turn policy on (classes given); fail closed on drift.
    drvsmall_direct = {}
    if classes is not None:
        for name, addr, anchor, helpers in DRVSMALL_DIRECT_SPECS:
            if thunks.get(addr, ('', '', 0))[1] != name:
                raise ValueError('drvsmall direct spec 0x%x is not %s in the thunk table' % (addr, name))
            if addr not in imports:
                raise ValueError('drvsmall direct spec 0x%x (%s) is not switch-routed' % (addr, name))
            if imports[addr].strip() != anchor:
                raise ValueError('drvsmall direct spec %s: case body drifted - re-audit the graduation' % name)
            if addr not in turnfree:
                raise ValueError('drvsmall direct spec %s: no longer in the proved turn-free set' % name)
            for h in helpers:
                ht = header_fn_text(h)
                if ht is None:
                    raise ValueError('drvsmall direct spec %s: helper %s missing' % (name, h))
                if h == 'se_crt_import':
                    continue  # the shared router: its VSPRINTF arm is narrowed by crt_arm_clean in the policy
                if TF_CB_TOKENS.search(ht) or TF_EXEC.search(ht) or TF_ERRNO.search(ht) or DRVSMALL_DIRECT_FORBIDDEN.search(ht):
                    raise ValueError('drvsmall direct spec %s: helper %s reaches a turn/callback/registry/'
                                     'global-lock token' % (name, h))
            drvsmall_direct[addr] = name

    fns, entries, stats, fallthrough = [], {}, Counter(), 0
    # R21 tsoimp1: name->thunk must be unique for the bracket spec lookup (fail closed).
    name_count = Counter(t[1] for t in thunks.values())
    tso_bracket_rows, tso_absent, tso_evidence = {}, [], {}
    for spec_name in sorted(TSO_BRACKET_SPECS):
        if name_count[spec_name] > 1:
            raise ValueError('tso bracket spec %s: import name not unique in the thunk table' % spec_name)
        addrs = [a for a, t in thunks.items() if t[1] == spec_name]
        if not addrs or addrs[0] not in imports:
            tso_absent.append(spec_name)  # not switch-routed in this build: no row to bracket
            continue
        tso_bracket_rows[addrs[0]] = TSO_BRACKET_SPECS[spec_name]
    tso_defs, _ = driver_fn_defs(driver)
    for addr in sorted(imports):
        body = imports[addr].strip()
        if not re.search(r'\breturn\b', body):
            raise ValueError('import case 0x%x does not end in a return' % addr)
        if re.search(r'\bbreak;', body):
            raise ValueError('import case 0x%x contains a break (cannot become a function)' % addr)
        if not bodies[addr].strip():
            fallthrough += 1  # label of a fall-through group: same shared text, own function
        name = thunks[addr][1] if addr in thunks else '?'
        fam = family_of(name, FAMILIES) if addr in thunks else None
        cls, eh, blocking, clock, direct = classify(body, fam, RAISING_TOKENS, name)
        if addr in tf_calls:
            # R21 par3 step 2: the curated blocking class is served by its tf variant when
            # the tf context holds (the census direct rule has no family for waits/sleeps;
            # the eh-boundary gate ran in turnfree_policy). Tier-0 keeps the original body.
            direct = True
        if addr in errno_direct:
            # R21 par3 step 3: the errno family's only turn dependency (the lazy page map)
            # is retired by the eager arm at NT arming; the census direct rule has no
            # family for _errno (eh artifact), so the graduation is recorded explicitly.
            direct = True
        bracket_cls = tso_bracket_rows.get(addr)
        fn_name = imp_name(addr)
        if bracket_cls is not None and tso_bracket:
            # R21 tsoimp1: the verbatim generated text becomes se_imp_<thunk>_raw; the
            # wrapper appended below is the only new code and brackets EVERY route of the
            # row (tf branch, time/perf duty, case body) - turn-free site, tier-2 turn
            # call and Tier-0 dispatch chain all enter through it.
            fn_name = imp_name(addr) + '_raw'
        text = ['static int %s(SeCpu *c){uint64_t target=UINT64_C(0x%x);(void)target;' % (fn_name, addr)]
        if ntdiag_stamp:
            # R21 ntdiag2: the wrapper records its thunk (the tfu key) and classifies only a
            # still-awaiting call-out acquisition - the turn-bound DIRECT import's own
            # acquire. A no-op on every other route: dispatch-chain acquisitions were already
            # classified by their own first transfer, turn-free calls hold nothing, and calls
            # inside a live era find kind != CO_WAIT. OFF by default - the accepted candidate
            # text must not change.
            text.append('se_ntdiag_stamp_imp64(target);')
        if addr in tf_calls:
            # par5 rows may carry an extra wrapper guard (ReadFile: the eager arm's readiness)
            text.append('if(se64_nt_tf_ctx64(c)%s)return %s;' % (par5_guards.get(addr, ''), tf_calls[addr]))
        if addr in TIME_TARGETS:
            # the wrapper provides the time-query duty itself (a no-op unless enabled)
            clock = True
            direct = not eh and not blocking and addr not in PERF_GATE
            text.append('if(se_time_query_point64(c,child_after_strict_prefix,target))return c->error;')
        if addr in PERF_GATE:
            # post-prefix the perf gate serves this thunk (chain order: gate after duties)
            text.append('if(child_after_strict_prefix)return child_perf(c,target);')
            direct = False
        if addr in drvsmall_direct:
            direct = True  # R21 se64-opus-drvsmall step 2 (anchored + proved in build())
        if addr in par4_direct:
            # R21 par4 (LAST, after the clock/perf rules): memchr (armed-guard body) /
            # QPC (clock family + perf-gate dual route) - the wrapper above reproduces
            # every route the chain takes (QPC: the time-query duty, then the perf
            # branch, then the case body), so the direct call is the same code the
            # dispatcher runs today. Anchored in build(); the turn-free policy proved
            # the wrapper closure (QPC: leaf clock lock child_perf_counter.gate).
            direct = True
        if bracket_cls is not None and tso_bracket:
            # R21 tsoimp1: re-prove the row on every bracketed build (fail closed on drift):
            # still DIRECT, and the body closure still shows the plain-access evidence of
            # its class (plain stores/loads over se_ptr-derived guest pointers).
            if not direct:
                raise ValueError('tso bracket row %s (0x%x) is no longer DIRECT - re-audit the '
                                 'bracket spec' % (name, addr))
            ev_stores, ev_loads = _plain_guest_evidence(driver, imports[addr], tso_defs)
            tso_evidence['0x%x' % addr] = {'stores': int(ev_stores), 'loads': int(ev_loads)}
            if not (ev_stores if bracket_cls == 'stores' else ev_loads):
                raise ValueError('tso bracket row %s (0x%x): plain-%s evidence missing - the '
                                 'body closure no longer matches the bracket class'
                                 % (name, addr, bracket_cls))
        text.append(body)
        text.append('}')
        fns.append(''.join(text))
        if bracket_cls is not None and tso_bracket:
            pre = 'se64_import_tso_pre64();' if bracket_cls == 'stores' else ''
            fns.append('static int %s(SeCpu *c){%sint rc=%s(c);se64_import_tso_post64();'
                       'return rc;}' % (imp_name(addr), pre, fn_name))
        entries[addr] = {'fn': imp_name(addr), 'direct': int(direct), 'time': int(addr in TIME_TARGETS),
                         'class': cls, 'family': fam or '-', 'name': name, 'gate': 'perf' if addr in PERF_GATE else '',
                         'turnfree': int(addr in turnfree and direct)}
        stats[cls] += 1
        if direct:
            stats['direct'] += 1
        if addr in turnfree and direct:
            stats['turnfree'] += 1
    in_iat = sorted(set(entries) & set(thunks))
    not_in_iat = sorted(set(entries) - set(thunks))
    direct_count = sum(e['direct'] for e in entries.values())
    turnfree_count = sum(e['turnfree'] for e in entries.values())

    # the switch calls the same functions (guest-body cases and fall-through groups keep
    # their behavior: every label of a group now returns into the same shared body text)
    head, switch, tail = driver[:switch_start], driver[switch_start:default_at], driver[default_at:]
    out = [parts[0]]
    for i in range(1, len(parts), 2):
        label, body = parts[i], parts[i + 1]
        addr = int(re.fullmatch(r'case UINT64_C\((0x[0-9a-f]+)\):', label).group(1), 16)
        if addr in imports:
            body = 'return %s(c);' % imp_name(addr)
        out.append(label + body)
    driver = head + ''.join(out) + tail

    # canonical table: index i <-> thunk 0x7001000000+16*i (the loader's assignment order)
    rows = []
    for i in range(len(thunks)):
        addr = IMPORT_BASE + 16 * i
        e = entries.get(addr)
        if e is None:
            rows.append('{UINT64_C(0x%x),0,0}' % addr)
            continue
        flags = '|'.join([f for f, on in (('SE_IMP_DIRECT64', e['direct']), ('SE_IMP_TIME64', e['time']),
                                          ('SE_IMP_TURNFREE64', e['turnfree'])) if on]) or '0'
        rows.append('{UINT64_C(0x%x),%s,%s}' % (addr, e['fn'], flags))

    iat = sorted((t[2], a) for a, t in thunks.items() if t[2])
    exit_calls = set(re.findall(r'se_process_exit_pending64\(&([A-Za-z_][A-Za-z_0-9]*)\)', prelude))
    if len(exit_calls) != 1:
        raise ValueError('process-exit state of the inner dispatcher not unique: %r' % sorted(exit_calls))
    exit_state = exit_calls.pop()
    block = [MARKER + ': one function per routed import + one import table (plan 4.6).',
             ' * The function bodies are the generated dispatch case texts (copied, not retyped);',
             ' * the switch calls the same functions, so Tier-0 keeps its routes and bodies.',
             ' * Table order = the pinned image import order (index i <-> thunk 0x7001000000+16*i,',
             ' * asserted against thunks.txt). NULL fn = not switch-routed: keep se_call. */']
    if tf_calls:
        # forward declarations: the wrappers above reference the tf variants, which are
        # defined with the rest of the emitted block BELOW them (C99/clang reject the
        # implicit declaration, gcc only warns - the NDK build must stay clean)
        import re as _re
        decls = ''.join('static int %s(%s);\n' % m
                        for m in _re.findall(r'static int (se64_tf_\w+)\(([^)]*)\)\{', TF_VARIANTS_C + PAR5_VARIANTS_C + PAR6_VARIANTS_C + MSVCP_CLOCK_C))
        assert decls, 'no tf variants found for forward declarations'
        block.append(decls)
        if par5_arms & {'files'}:
            # the ReadFile wrapper guard + tf variant reference the eager-arm readiness
            # flag; defined with the emitted block below, declared here for the wrappers
            block.append('static int child_file_tf_ready;\n')
    block += fns
    block.append('/* The IAT is filled once by the loader and is read-only after loading: assert every')
    block.append(' * slot still holds the thunk this table was built for (identity memory: plain load). */')
    block.append('static const struct{uint64_t slot;uint64_t thunk;}se64_import_iat64[]={')
    block.append(',\n'.join('{UINT64_C(0x%x),UINT64_C(0x%x)}' % p for p in iat))
    block.append('};')
    block.append('static int se64_import_iat_intact64(void){')
    block.append(' for(unsigned i=0;i<sizeof se64_import_iat64/sizeof se64_import_iat64[0];++i)')
    block.append('  if(*(const uint64_t*)(uintptr_t)se64_import_iat64[i].slot!=se64_import_iat64[i].thunk)return 0;')
    block.append(' return 1;}')
    block.append('__attribute__((visibility("default"))) const SeImportEntry64 se64_import_table64[]={')
    block.append(',\n'.join(rows))
    block.append('};')
    block.append('__attribute__((visibility("default"))) const unsigned se64_import_table_count64=%uu;' % len(thunks))
    block.append('__attribute__((visibility("default"))) const unsigned se64_import_direct_count64=%uu;' % direct_count)
    block.append('__attribute__((visibility("default"))) const unsigned se64_import_turnfree_count64=%uu;' % turnfree_count)
    block.append('__attribute__((visibility("default"))) const SeImportEntry64 *se64_import_lookup64(uint64_t thunk){')
    block.append(' if(thunk<UINT64_C(0x%x)||thunk>=UINT64_C(0x%x)+((uint64_t)se64_import_table_count64<<4))return 0;' % (IMPORT_BASE, IMPORT_BASE))
    block.append(' const SeImportEntry64*e=&se64_import_table64[(thunk-UINT64_C(0x%x))>>4];' % IMPORT_BASE)
    block.append(' return e->thunk==thunk?e:0;}')
    block.append('/* The process-exit duty for direct import calls: the same check the per-dispatch')
    block.append(' * chain runs before the switch, provided once per NT back-edge poll instead.')
    block.append(' * Returns 0 or the raise status (SE_PROCESS_EXIT); the driver owns the constant. */')
    block.append('__attribute__((visibility("default"))) int se64_import_exit_pending64(void){')
    block.append(' return se_process_exit_pending64(&%s)?SE_PROCESS_EXIT:0;}' % exit_state)
    block.append(HANDOFF_FN)
    if tf_calls:
        block.append(TF_VARIANTS_C)
        block.append(ERRNO_ARM_C)
    msvcp_clock_used = sorted(a for a in tf_calls if a in {s[1] for s in MSVCP_CLOCK_SPECS})
    if msvcp_clock_used:
        block.append(MSVCP_CLOCK_C)
    if par5_arms & {'files'}:
        block.append(PAR5_VARIANTS_C)
    if par6_used:
        # R21 par6: the SRW tf variant (se64_tf_srwlock64). srwlock64.h is on the driver's
        # include list (child_pool_probe.py), so the variant only needs the registry entry.
        block.append(PAR6_VARIANTS_C)
    driver = once(driver, DEF_HEAD, '\n'.join(block) + '\n' + DEF_HEAD, 'inner dispatcher definition')
    inc = '#include "nt_import_table64.h"\n'
    if tso_bracket and any(a in tso_bracket_rows for a in imports):
        inc += '#include "nt_import_tso64.h" /* plain-guest-access rows: dmb bracket (R21 tsoimp1) */\n'
    if turnfree_count:
        inc += '#include "nt_turnfree_ctx64.h" /* parallel-aware wrapper guards (phase 5.2) */\n'
    if tf_calls:
        inc += '#include "nt_turnfree_block64.h" /* tf context + block protocol (par3 steps 2-3) */\n'
    driver = once(driver, INCLUDE_ANCHOR, INCLUDE_ANCHOR + inc, 'include anchor')
    arm = ARM_CALL + ('se64_import_errno_arm64(&c);' if (tf_calls or errno_direct) else '') \
        + ('se64_import_msvcp_arm64(&c);' if msvcp_clock_used else '') \
        + ('se64_import_files_arm64(&c);' if (par5_arms & {'files'}) else '') + 'se64_import_handoff64();'
    driver = once(driver, ARM_CALL, arm, 'se64_nt_arm64 call site')

    meta = {'functions': len(fns), 'functions_iat': len(in_iat), 'functions_extra': [hex(a) for a in not_in_iat],
            'blockfree': sorted('0x%x' % a for a in tf_calls), 'errno_arm': int(bool(tf_calls)),
            'par4_direct': {hex(a): n for a, n in sorted(par4_direct.items())},
            'par4_turnbound': dict(PAR4_TURNBOUND),
            'publisher_turnbound': {hex(a): classes[a]['name'] for a in sorted(imports)
                                    if classes and classes.get(a)
                                    and classes[a]['name'] in PAR_PUBLISHER_TURNBOUND},
            'par6_srw': int(par6_used),
            'msvcp_clock': ['0x%x' % a for a in msvcp_clock_used],
            'drvsmall_direct': {hex(a): n for a, n in sorted(drvsmall_direct.items())},
            'table_entries': len(thunks), 'table_filled': len(in_iat), 'direct': direct_count,
            'turnfree': turnfree_count, 'turnfree_candidates': len(turnfree),
            'turnfree_dropped': dict(tf_dropped), 'turnfree_surgery': surgery_meta,
            'time_wrappers': sum(1 for a in imports if a in TIME_TARGETS),
            'perf_dual_route': [hex(a) for a in sorted(imports) if a in PERF_GATE],
            'guest_body_cases_untouched': len(bodies) - len(imports),
            'fallthrough_labels': fallthrough,
            'classes': dict(stats), 'iat_slots': len(iat),
            'turnfree_evidence': tf_evidence,
            'tso_bracket': {'enabled': int(bool(tso_bracket)),
                            'rows': {'0x%x' % a: cls for a, cls in sorted(tso_bracket_rows.items())
                                     if a in imports},
                            'wrapped': {'0x%x' % a: cls for a, cls in sorted(tso_bracket_rows.items())
                                        if a in imports} if tso_bracket else {},
                            'absent': sorted(tso_absent),
                            'evidence': tso_evidence}}
    return driver, meta


def read_classes(path):
    """import_classes.tsv (nt_import_classify64.py, phase 5.1) -> {thunk: row}."""
    import csv
    with open(path, newline='') as f:
        rows = list(csv.DictReader(f, delimiter='\t'))
    out = {int(r['thunk'], 16): r for r in rows}
    if not out:
        raise ValueError('empty classification table: %s' % path)
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('driver')
    ap.add_argument('--thunks', help='thunk list file (thunk dll name iat_slot)')
    ap.add_argument('--image', help='pinned SkyrimSE.exe: derive the thunk list from PE order')
    ap.add_argument('--output', required=True)
    ap.add_argument('--enabled', choices=('0', '1'), default=None)
    ap.add_argument('--turnfree', help='import_classes.tsv (phase 5.1 classification): emit the '
                                       'per-import turn policy (SE_IMP_TURNFREE64) + parallel-aware '
                                       'wrapper guards + atomic diagnostic counters')
    ap.add_argument('--ntdiag-stamp', action='store_true',
                    help='R21 diagnostic candidate: prefix every se_imp_<thunk> wrapper with '
                         'se_ntdiag_stamp_imp64(target) so the turn-bound DIRECT import call '
                         '(se64_nt_import_turn_call64) is attributed kind=imp under its own '
                         'thunk key by the ntdiag2 acquisition-reason diagnostic (nt_diag64.h); '
                         'turn-free calls never re-label. OFF keeps the text byte-identical')
    ap.add_argument('--tso-bracket', action='store_true',
                    help='R21 tsoimp1: wrap the plain-guest-access DIRECT rows (TSO_BRACKET_SPECS: '
                         'memcpy/memmove/memset/strcpy_s/strcat_s/ReadFile/RegQueryValueExA = '
                         'plain stores; memchr/memcmp/strchr/strstr/strcmp = plain loads) in the '
                         'x86-TSO bracket of nt_import_tso64.h (dmb ishst before + dmb ishld '
                         'after store rows, dmb ishld after load rows), so every route of the '
                         'row (turn-free NT site, tier-2 turn call, Tier-0 chain, tf branch) is '
                         'ordered against the NT LDAPR/STLR mapping. OFF (default) = byte-identical')
    a = ap.parse_args(argv)
    src, out = Path(a.driver), Path(a.output)
    if src.resolve() == out.resolve():
        raise ValueError('output must differ from input')
    if bool(a.thunks) == bool(a.image):
        raise ValueError('give exactly one of --thunks / --image')
    enabled = a.enabled == '1' if a.enabled is not None else enabled64()
    bracket = a.tso_bracket or tso_bracket_enabled64()
    text = src.read_text()
    thunks = read_thunks(a.thunks) if a.thunks else thunks_from_image(a.image)
    if not enabled:
        res, meta = text, {'enabled': 0, 'note': 'driver byte-identical (SE64_IMPORT_FNS_BUILD unset)'}
    else:
        classes = read_classes(a.turnfree) if a.turnfree else None
        res, meta = build(text, thunks, classes, ntdiag_stamp=bool(a.ntdiag_stamp),
                          tso_bracket=bracket)
        meta['enabled'] = 1
        meta['turnfree_input'] = bool(a.turnfree)
        meta['ntdiag_stamp'] = int(bool(a.ntdiag_stamp))
        meta['tso_bracket_flag'] = int(bool(bracket))
    out.write_text(res)
    meta.update({'input_sha256': hashlib.sha256(text.encode()).hexdigest(),
                 'output_sha256': hashlib.sha256(res.encode()).hexdigest(),
                 'input_bytes': len(text.encode()), 'output_bytes': len(res.encode())})
    print(json.dumps(meta, indent=1))
    return 0


if __name__ == '__main__':
    sys.exit(main())
