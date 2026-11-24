#ifndef SE64_LIVECTL_SWITCH64_H
#define SE64_LIVECTL_SWITCH64_H
/* Live-control switch overrides (see livectl64.h and docs/SE64-LIVECTL.md).
 *
 * Each value is -1 while the ONE-SHOT boot-time env decision stands, and 0/1
 * after a live control apply overrode the switch. One weak, default-visibility
 * object per switch is unified across every TU and DSO by the dynamic linker,
 * exactly like se_core_state64; readers that printed the env cache once keep
 * working unchanged. Gate readers consult the override AFTER their cached env
 * decision, before deciding:
 *
 *   return se64_livectl_switch_read64(&se64_livectl_<name>64, env_decision);
 *
 * Safe to flip at a turn boundary: these gates are consulted per call
 * (per import dispatch, per ReleaseSemaphore, per Sleep(0), per stats
 * record), never cross-call, so a flip can only change WHICH of the two
 * correct paths (lane vs exclusive fallback, signal vs broadcast, plain vs
 * backed-off Sleep(0)) serves a single call. The applier stores all switch
 * overrides of one control request under the SeExecution admission queue,
 * between turns.
 *
 * NOT switchable live (the control parser refuses them): SE64_PARALLEL_EPOCH,
 * SE64_PARALLEL_THREADS, SE64_PARALLEL_IMPORTS, SE64_PARALLEL_DISPATCH (the
 * epoch/safepoint admission protocol is armed once in se_execution_setup;
 * flipping it would change safepoint identity for lanes that are live epoch
 * readers), SE64_SPINWAIT_YIELD and SE64_TURN_PRIORITY (turn admission
 * protocol changes for waiters that are already queued with the old
 * protocol's expectations). SE64_D3D11_PERMANENT_WINDOWS is refused as a KEY
 * (guest window region-table lifetime invariant: entries created under the
 * remove-on-unmap mode must keep that mode), but a SE64_LANE_D3D11_MAP=1
 * apply forces it on, mirroring the gate derivation of parturn6. */
#include <stdint.h>
#ifdef __cplusplus
extern "C"
{
#endif
__attribute__((weak,visibility("default"))) int se64_livectl_wake_one64=-1;
__attribute__((weak,visibility("default"))) int se64_livectl_lane_imports64=-1;
__attribute__((weak,visibility("default"))) int se64_livectl_lane_v364=-1;
__attribute__((weak,visibility("default"))) int se64_livectl_lane_d3d1164=-1;
__attribute__((weak,visibility("default"))) int se64_livectl_lane_d3d11_map64=-1;
__attribute__((weak,visibility("default"))) int se64_livectl_d3d11_pw64=-1;
__attribute__((weak,visibility("default"))) int se64_livectl_lane_stats64=-1;
__attribute__((weak,visibility("default"))) int se64_livectl_sleep0_backoff64=-1;
/* yieldpolicy round: SwitchToThread poll backoff (SE64_STT_BACKOFF) and the
 * yield-to-preempted admission preference (SE64_TURN_PREEMPT_FIRST). Both are
 * per-call/per-admission decisions (which correct path serves this call),
 * flipped under the admission queue exactly like the switches above. */
__attribute__((weak,visibility("default"))) int se64_livectl_stt_backoff64=-1;
__attribute__((weak,visibility("default"))) int se64_livectl_preempt_first64=-1;
#ifdef __cplusplus
}
#endif
static inline int se64_livectl_switch_read64(const int*live,int env_decision){
 int o=__atomic_load_n(live,__ATOMIC_ACQUIRE);
 return o<0?env_decision:o;
}
static inline void se64_livectl_switch_store64(int*live,int value){
 __atomic_store_n(live,value,__ATOMIC_RELEASE);
}
#endif
