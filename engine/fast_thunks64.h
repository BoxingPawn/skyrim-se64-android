/* SE64_FAST_THUNKS=1: pre-dispatch fast table for pure LEAF imports.
 *
 * Why this exists (measured, docs/SE64-30FPS-CHUNKS.md + se64-ds-mainbound2):
 * every guest call to a Win32/provider thunk enters `dispatch()` and then
 * `dispatch_impl()` -> `se_eh_dispatch_enter64` -> `child_eh_dispatch_inner64`,
 * a 1,667-case switch behind ~10 range gates, the SEH boundary, the stop-dump
 * ring/argument capture and the perf observers. On the Tab S8 run X3a that
 * `child_eh_dispatch_inner64` alone is 29.7 ms of a 957 ms frame for the
 * top-10 imports (62,000 calls/frame => ~0.48 us per import call), and
 * TlsGetValue (31,600/frame) + GetCurrentThreadId (14,760/frame) are ~75 % of
 * it. Those two imports touch no guest memory except the 8-byte return slot,
 * cannot block, cannot raise and cannot fail in the play profile.
 *
 * The table below serves the imports whose whole effect is one of
 *   - this thread's dynamic-TLS row (TlsGetValue/TlsSetValue),
 *   - a constant / CPU-local value (GetCurrentThreadId/GetCurrentProcessId),
 *   - the caller's LastError cell (GetLastError),
 *   - a native recursive mutex owned by this thread (Enter/Leave/TryEnter CS),
 * with the UNCHANGED provider functions; only the shared dispatch layers that
 * these imports cannot need are skipped.
 *
 * Layer-by-layer justification (per skipped layer, why the leaf cannot need it)
 * 1. tail trampoline (`SE_TAIL_PENDING` loop): only a lifted BODY can return
 *    SE_TAIL_PENDING; these are provider imports and never return it.
 * 2. process-exit / host-finish (`SE_PROCESS_EXIT`): only the CRT exit routes
 *    return it; none of the covered imports can. The pending flag itself IS
 *    checked here, so "every guest thread stops at its next dispatch" and the
 *    next safepoint still hold (a pending exit falls through to the full path).
 * 3. EH boundary (`se_eh_dispatch_enter64`/`se_eh_transfer64`): establishes a
 *    setjmp target for a C++ throw or a guest SEH fault raised inside the
 *    dispatch. None of the covered imports raises, longjmps or calls guest
 *    handlers; guest memory is only read through the validating se_load/se_ptr
 *    helpers, which report SE_MEMORY instead of faulting.
 * 4. `se_time_query_point64` preemption: only clock targets (QPC/QPF/GetTickCount/
 *    timeGetTime/GetSystemTimeAsFileTime, see time_query_yield64.h) — a
 *    disjoint target set, so no clock sample can be reordered here.
 * 5. `child_script_observe`, `se64_perf_dispatch64`, cartpose/route tracing,
 *    `se_body_bundle_*`: script/menu events, counters and traces for other
 *    targets; observers only, no guest-visible effect. They are skipped, which
 *    is a documented DIAGNOSTIC deviation, not a semantic one.
 * 6. the 1,667-case switch: replaced by an 8-entry table whose case bodies are
 *    the SAME generated `return <expr>;` text (the generator copies them and
 *    fails the build if the case text changes).
 * 7. the stop-dump ring/argument capture: the ring record is KEPT (a few
 *    stores) so a later stop report still shows fast imports; the eager
 *    argument capture is skipped exactly like SE64_STOP_ARGS=0 and a failing
 *    fast import re-captures the frozen pre-call frame before the report (on a
 *    stop the contract is that registers/flags/LastError are unchanged, so the
 *    deferred frame equals the eager one).
 * 8. parallel import bracket (`se_execution_import_begin/end`): the fast table
 *    is DISABLED for a parallel turn (that bracket owns the lane/epoch
 *    protocol); serial is the shipped profile.
 * 9. Perf/GUEST-TURN: a fast import neither leaves nor needs the guest turn;
 *    EnterCriticalSection's contention/retain protocol is inside
 *    se_execution_enter_cs and unchanged (an uncontended acquisition keeps the
 *    turn, a contended one performs the real release/block/reacquire).
 *
 * A stop/yield request that arrives while a fast import runs is honoured at the
 * next safepoint/next full dispatch — exactly as for any other import.
 *
 * VM-view freshness (execution.h: "refresh BEFORE any resumed guest access"):
 * c->regions may only change while this CPU is NOT running (publishers hold the
 * same turn), and every path that stops running refreshes on return - the
 * safepoint/yield (se_execution_yield_cpu), the turn re-acquire
 * (se_execution_enter_cs both branches, se_execution_handoff) and the blocking
 * imports. None of the skipped dispatch layers contains a refresh, so a fast
 * leaf sees the same region view the full path would.
 * Default OFF: without SE64_FAST_THUNKS=1 every call takes the unchanged path.
 */
#ifndef SE64_FAST_THUNKS64_H
#define SE64_FAST_THUNKS64_H
#include "abi.h"
#include "execution.h"
#include "win64.h"
#include "dynamic_tls.h"
#include "crtexit64.h"
#include "stopdump64.h"

/* thunks.txt (dll name IAT slot): the addresses the generated switch uses.
 *
 * round21 se64-ds-rtdiet2 added the second family (RTDIET2_LEAF, generated):
 * every one-argument/binary native-libm import the frame dispatches
 * (`se_native_libm1_import64` family + atan2/atan2f), the four VCRUNTIME
 * memory/setjmp leaf imports and `rand`, all with the UNCHANGED case body
 * text. They are leaves for the same reason as the first family: the body
 * only reads/writes guest memory through the validating se_load/se_store
 * helpers and calls native libm/libc - no guest callback, no host longjmp,
 * no turn release.
 */
#define SE_FAST_THUNK_TLS_GET     UINT64_C(0x70010007f0) /* KERNEL32!TlsGetValue 1417504f0 */
#define SE_FAST_THUNK_TLS_SET     UINT64_C(0x70010007e0) /* KERNEL32!TlsSetValue 1417504e8 */
#define SE_FAST_THUNK_THREAD_ID   UINT64_C(0x7001000840) /* KERNEL32!GetCurrentThreadId 141750518 */
#define SE_FAST_THUNK_PROCESS_ID  UINT64_C(0x7001000860) /* KERNEL32!GetCurrentProcessId 141750528 */
#define SE_FAST_THUNK_LAST_ERROR  UINT64_C(0x7001000390) /* KERNEL32!GetLastError 1417502c0 */
#define SE_FAST_THUNK_ENTER_CS    UINT64_C(0x7001000260) /* KERNEL32!EnterCriticalSection 141750228 */
#define SE_FAST_THUNK_LEAVE_CS    UINT64_C(0x7001000250) /* KERNEL32!LeaveCriticalSection 141750220 */
#define SE_FAST_THUNK_TRY_CS      UINT64_C(0x7001000100) /* KERNEL32!TryEnterCriticalSection 141750178 */
/* SE64_FAST_THUNK_TABLE64(X): one row per covered import. The generated driver
 * switch (fastthunks64.py) and the slot resolver below are both derived from
 * this single list, so a slot can never be resolved without its body. */
#define SE64_FAST_THUNK_TABLE64(X) \
 X(SE_FAST_SLOT_TLS_GET,     SE_FAST_THUNK_TLS_GET) \
 X(SE_FAST_SLOT_TLS_SET,     SE_FAST_THUNK_TLS_SET) \
 X(SE_FAST_SLOT_THREAD_ID,   SE_FAST_THUNK_THREAD_ID) \
 X(SE_FAST_SLOT_PROCESS_ID,  SE_FAST_THUNK_PROCESS_ID) \
 X(SE_FAST_SLOT_LAST_ERROR,  SE_FAST_THUNK_LAST_ERROR) \
 X(SE_FAST_SLOT_ENTER_CS,    SE_FAST_THUNK_ENTER_CS) \
 X(SE_FAST_SLOT_LEAVE_CS,    SE_FAST_THUNK_LEAVE_CS) \
 X(SE_FAST_SLOT_TRY_CS,      SE_FAST_THUNK_TRY_CS) \
 X(SE_FAST_SLOT_SQRTF,       SE_FAST_THUNK_SQRTF) \
 X(SE_FAST_SLOT_SQRT,        SE_FAST_THUNK_SQRT) \
 X(SE_FAST_SLOT_SINF,        SE_FAST_THUNK_SINF) \
 X(SE_FAST_SLOT_COSF,        SE_FAST_THUNK_COSF) \
 X(SE_FAST_SLOT_TANF,        SE_FAST_THUNK_TANF) \
 X(SE_FAST_SLOT_FLOORF,      SE_FAST_THUNK_FLOORF) \
 X(SE_FAST_SLOT_CEILF,       SE_FAST_THUNK_CEILF) \
 X(SE_FAST_SLOT_LOGF,        SE_FAST_THUNK_LOGF) \
 X(SE_FAST_SLOT_SIN,         SE_FAST_THUNK_SIN) \
 X(SE_FAST_SLOT_COS,         SE_FAST_THUNK_COS) \
 X(SE_FAST_SLOT_TAN,         SE_FAST_THUNK_TAN) \
 X(SE_FAST_SLOT_ASIN,        SE_FAST_THUNK_ASIN) \
 X(SE_FAST_SLOT_ACOS,        SE_FAST_THUNK_ACOS) \
 X(SE_FAST_SLOT_ATAN,        SE_FAST_THUNK_ATAN) \
 X(SE_FAST_SLOT_ASINF,       SE_FAST_THUNK_ASINF) \
 X(SE_FAST_SLOT_ACOSF,       SE_FAST_THUNK_ACOSF) \
 X(SE_FAST_SLOT_ATANF,       SE_FAST_THUNK_ATANF) \
 X(SE_FAST_SLOT_EXP,         SE_FAST_THUNK_EXP) \
 X(SE_FAST_SLOT_EXPF,        SE_FAST_THUNK_EXPF) \
 X(SE_FAST_SLOT_LOG,         SE_FAST_THUNK_LOG) \
 X(SE_FAST_SLOT_LOG2,        SE_FAST_THUNK_LOG2) \
 X(SE_FAST_SLOT_LOG10F,      SE_FAST_THUNK_LOG10F) \
 X(SE_FAST_SLOT_CEIL,        SE_FAST_THUNK_CEIL) \
 X(SE_FAST_SLOT_FLOOR,       SE_FAST_THUNK_FLOOR) \
 X(SE_FAST_SLOT_ATAN2,       SE_FAST_THUNK_ATAN2) \
 X(SE_FAST_SLOT_ATAN2F,      SE_FAST_THUNK_ATAN2F) \
 X(SE_FAST_SLOT_SETJMP,      SE_FAST_THUNK_SETJMP) \
 X(SE_FAST_SLOT_LONGJMP,     SE_FAST_THUNK_LONGJMP) \
 X(SE_FAST_SLOT_MEMCPY,      SE_FAST_THUNK_MEMCPY) \
 X(SE_FAST_SLOT_MEMSET,      SE_FAST_THUNK_MEMSET) \
 X(SE_FAST_SLOT_RAND,        SE_FAST_THUNK_RAND)
enum { SE_FAST_SLOT_TLS_GET, SE_FAST_SLOT_TLS_SET, SE_FAST_SLOT_THREAD_ID,
       SE_FAST_SLOT_PROCESS_ID, SE_FAST_SLOT_LAST_ERROR, SE_FAST_SLOT_ENTER_CS,
       SE_FAST_SLOT_LEAVE_CS, SE_FAST_SLOT_TRY_CS,
       SE_FAST_SLOT_SQRTF, SE_FAST_SLOT_SQRT, SE_FAST_SLOT_SINF, SE_FAST_SLOT_COSF,
       SE_FAST_SLOT_TANF, SE_FAST_SLOT_FLOORF, SE_FAST_SLOT_CEILF, SE_FAST_SLOT_LOGF,
       SE_FAST_SLOT_SIN, SE_FAST_SLOT_COS, SE_FAST_SLOT_TAN, SE_FAST_SLOT_ASIN,
       SE_FAST_SLOT_ACOS, SE_FAST_SLOT_ATAN, SE_FAST_SLOT_ASINF, SE_FAST_SLOT_ACOSF,
       SE_FAST_SLOT_ATANF, SE_FAST_SLOT_EXP, SE_FAST_SLOT_EXPF, SE_FAST_SLOT_LOG,
       SE_FAST_SLOT_LOG2, SE_FAST_SLOT_LOG10F, SE_FAST_SLOT_CEIL, SE_FAST_SLOT_FLOOR,
       SE_FAST_SLOT_ATAN2, SE_FAST_SLOT_ATAN2F, SE_FAST_SLOT_SETJMP,
       SE_FAST_SLOT_LONGJMP, SE_FAST_SLOT_MEMCPY, SE_FAST_SLOT_MEMSET,
       SE_FAST_SLOT_RAND, SE_FAST_SLOT_COUNT };
/* Leaf-import targets (thunks.txt name of each is re-verified by the
 * generator against the generated dispatch switch before it is emitted). */
#define SE_FAST_THUNK_SQRTF       UINT64_C(0x7001001fb0) /* ucrtbase!sqrtf */
#define SE_FAST_THUNK_SQRT        UINT64_C(0x7001001ff0) /* ucrtbase!sqrt */
#define SE_FAST_THUNK_SINF        UINT64_C(0x7001001f60) /* ucrtbase!sinf */
#define SE_FAST_THUNK_COSF        UINT64_C(0x7001001f70) /* ucrtbase!cosf */
#define SE_FAST_THUNK_TANF        UINT64_C(0x7001001e50) /* ucrtbase!tanf */
#define SE_FAST_THUNK_FLOORF      UINT64_C(0x7001001f10) /* ucrtbase!floorf */
#define SE_FAST_THUNK_CEILF       UINT64_C(0x7001002030) /* ucrtbase!ceilf */
#define SE_FAST_THUNK_LOGF        UINT64_C(0x7001001e70) /* ucrtbase!logf */
#define SE_FAST_THUNK_SIN         UINT64_C(0x7001001f00) /* ucrtbase!sin */
#define SE_FAST_THUNK_COS         UINT64_C(0x7001002020) /* ucrtbase!cos */
#define SE_FAST_THUNK_TAN         UINT64_C(0x7001001f20) /* ucrtbase!tan */
#define SE_FAST_THUNK_ASIN        UINT64_C(0x7001002050) /* ucrtbase!asin */
#define SE_FAST_THUNK_ACOS        UINT64_C(0x7001002040) /* ucrtbase!acos */
#define SE_FAST_THUNK_ATAN        UINT64_C(0x7001002060) /* ucrtbase!atan */
#define SE_FAST_THUNK_ASINF       UINT64_C(0x7001001ef0) /* ucrtbase!asinf */
#define SE_FAST_THUNK_ACOSF       UINT64_C(0x7001001f40) /* ucrtbase!acosf */
#define SE_FAST_THUNK_ATANF       UINT64_C(0x7001001f30) /* ucrtbase!atanf */
#define SE_FAST_THUNK_EXP         UINT64_C(0x7001001e90) /* ucrtbase!exp */
#define SE_FAST_THUNK_EXPF        UINT64_C(0x7001001e30) /* ucrtbase!expf */
#define SE_FAST_THUNK_LOG         UINT64_C(0x7001001ea0) /* ucrtbase!log */
#define SE_FAST_THUNK_LOG2        UINT64_C(0x7001001e60) /* ucrtbase!log2 */
#define SE_FAST_THUNK_LOG10F      UINT64_C(0x7001001ed0) /* ucrtbase!log10f */
#define SE_FAST_THUNK_CEIL        UINT64_C(0x7001001e80) /* ucrtbase!ceil */
#define SE_FAST_THUNK_FLOOR       UINT64_C(0x7001001f90) /* ucrtbase!floor */
#define SE_FAST_THUNK_ATAN2       UINT64_C(0x7001002000) /* ucrtbase!atan2 */
#define SE_FAST_THUNK_ATAN2F      UINT64_C(0x7001001e20) /* ucrtbase!atan2f */
#define SE_FAST_THUNK_SETJMP      UINT64_C(0x7001001750) /* VCRUNTIME140!__intrinsic_setjmp */
#define SE_FAST_THUNK_LONGJMP     UINT64_C(0x70010016c0) /* VCRUNTIME140!__intrinsic_longjmp */
#define SE_FAST_THUNK_MEMCPY      UINT64_C(0x7001001730) /* VCRUNTIME140!memcpy */
#define SE_FAST_THUNK_MEMSET      UINT64_C(0x70010017c0) /* VCRUNTIME140!memset */
#define SE_FAST_THUNK_RAND        UINT64_C(0x7001002230) /* ucrtbase!rand */

/* Provider state the covered imports read: the driver's dynamic-TLS registry,
 * its SeWin (guest CS/Lasterror registry) and the SePlatform providers that
 * child_startup_cold64 uses (fixture/posix time, thread, process, counter).
 * Bound once at driver start; no shared mutable state of its own. */
typedef struct SeFastThunkProviders64 {
    SeDynamicTls *tls;
    SeWin *win;
    uint64_t (*filetime)(void *);
    uint64_t (*thread_id)(void *);
    uint64_t (*process_id)(void *);
    uint64_t (*counter)(void *);
} SeFastThunkProviders64;

static inline int se_fast_thunks_enabled64(void){
    static int enabled=-1;
    int v=__atomic_load_n(&enabled,__ATOMIC_RELAXED);
    if(v<0){
        const char*e=getenv("SE64_FAST_THUNKS");
        v=e&&e[0]=='1'&&!e[1];
        __atomic_store_n(&enabled,v,__ATOMIC_RELAXED);
        v=__atomic_load_n(&enabled,__ATOMIC_RELAXED);
    }
    return v;
}
static inline int se_fast_thunk_slot64(uint64_t target){
    switch(target){
#define SE_FAST_SLOT_CASE64(slot,thunk) case thunk:return slot;
    SE64_FAST_THUNK_TABLE64(SE_FAST_SLOT_CASE64)
#undef SE_FAST_SLOT_CASE64
    default:return -1;
    }
}
/* The generated case bodies (`child_fast_thunk_body64`) are produced by
 * fastthunks64.py from the dispatch switch itself, so the two can never drift. */

/* Serve one covered import without the shared dispatch layers.
 * Returns 1 when the import was completed (*out is the guest status), 0 when
 * the caller must continue with the unchanged dispatch path (not a covered
 * import, diagnostics/prefix unarmed, a parallel turn, or a pending process
 * exit). `report64` is the driver's `child_stop_result64`, used verbatim when
 * the import did not succeed; `ring` may be NULL (diagnostics off). */
static inline int se_fast_thunk64(SeCpu*c,uint64_t target,int after_prefix,int armed,
        const SeCrtExit64*exit_state,const SeFastThunkProviders64*providers,
        SeStopRing64*ring,int(*body)(SeCpu*,uint64_t,unsigned),
        int(*report64)(SeCpu*,uint64_t,int,const SeStopCall64*),int*out){
    if(!after_prefix||!armed||!c||c->error)return 0;
    if(!se_fast_thunks_enabled64())return 0;
    int slot=se_fast_thunk_slot64(target);
    if(slot<0)return 0;
    /* Serial turns only: the parallel import bracket (import_begin/end) owns
     * the lane/epoch protocol and stays on the unchanged path. */
    const SeExecutionTurn*turn=c->execution_context;
    if(turn&&turn->parallel)return 0;
    /* "Every guest thread stops at its next dispatch": a pending process exit
     * (and every other whole-CPU stop request) is still visible here, and the
     * unchanged path produces the same stop. */
    if(exit_state&&se_process_exit_pending64(exit_state))return 0;
    /* Diagnostics history stays complete: the ring record is kept, the eager
     * argument capture of SE64_STOP_ARGS is not (see the file comment). */
    if(ring)se_stop_ring_record64(ring,c,target);
    uint64_t pc=c->rip,rsp=c->r[4];
    int rc=body(c,target,(unsigned)slot);
    if(!rc&&!c->error){*out=0;return 1;}
    /* Cold: the unchanged fault/lane report, with the frame the eager capture
     * would have taken (registers are unchanged on a stop). */
    SeStopCall64 call;
    call.target=target;call.pc=pc;call.rsp=rsp;call.valid=0;call.count=0;
    *out=report64?report64(c,target,rc,&call):rc;
    return 1;
}
#endif
