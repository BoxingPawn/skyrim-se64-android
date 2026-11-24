/* Global guest memory-map epoch (opt-in --region-epoch profile support).
 *
 * Any change that can alter what a guest address resolves to, or whether an
 * access must be observed, bumps this counter: region table add/remove/replace,
 * VirtualAlloc/Free/Protect/Decommit span rebuilds, stack/identity replacement,
 * CPU region binding/gate changes and observer/trace arming. Native function
 * locals may cache a validated (base,size,permission,host delta) window and
 * reuse it only while the epoch is unchanged. The counter never decreases and
 * starts at 1 so a zero-initialised window is always invalid.
 * Exactly one instance is shared through weak default-visibility linkage.
 */
#ifndef SE64_REGION_EPOCH64_H
#define SE64_REGION_EPOCH64_H
#include <stdint.h>
/* Stable bump causes: what a long-lived cached window must not outlive. */
enum {SE_EPOCH_CAUSE_OTHER=0,SE_EPOCH_CAUSE_MAP=1,SE_EPOCH_CAUSE_FREE=2,SE_EPOCH_CAUSE_VM=3,
      SE_EPOCH_CAUSE_OBSERVER=4,SE_EPOCH_CAUSE_BIND=5,SE_EPOCH_CAUSE_STACK=6,SE_EPOCH_CAUSE_LANE=7,
      SE_EPOCH_CAUSE_N=8};
#ifdef __cplusplus
extern "C" {
#endif
extern uint64_t se_mem_epoch64 __attribute__((weak));
uint64_t se_mem_epoch64 __attribute__((weak))=1;
/* Optional hardware-checked-memory revalidation hook (hwmem64). Called after
 * the epoch bump of every memory-map mutation, still inside the mutator's
 * critical section. NULL (default) = no work. Weak default-visibility so one
 * instance is shared through the driver export. */
extern void (*se_hw_hook64)(void) __attribute__((weak,visibility("default")));
void (*se_hw_hook64)(void) __attribute__((weak,visibility("default")))=0;
#ifdef __cplusplus
}
#endif
/* OPT-IN diagnostic (compile-time -DSE64_REGION_STATS64, absent from every shipped build):
 * per-cause epoch-bump counters. A bump invalidates every cached native window of every
 * thread, so the bump RATE and its causes decide whether window misses are a churn problem
 * (mapping churn) or a locality problem (sites touching several regions). Counting is one
 * relaxed add in the mutator and never changes what is invalidated. */
#ifdef SE64_REGION_STATS64
extern uint64_t se_epoch_cause64[SE_EPOCH_CAUSE_N] __attribute__((weak,visibility("default")));
uint64_t se_epoch_cause64[SE_EPOCH_CAUSE_N] __attribute__((weak,visibility("default")));
extern uint64_t se_epoch_map_ok64 __attribute__((weak,visibility("default")));
uint64_t se_epoch_map_ok64 __attribute__((weak,visibility("default")));
extern uint64_t se_epoch_free_ok64 __attribute__((weak,visibility("default")));
uint64_t se_epoch_free_ok64 __attribute__((weak,visibility("default")));
extern uint64_t se_epoch_regions_max64 __attribute__((weak,visibility("default")));
uint64_t se_epoch_regions_max64 __attribute__((weak,visibility("default")));
#define SE_EPOCH_CAUSE64(cause) __atomic_add_fetch(&se_epoch_cause64[(cause)&7],1,__ATOMIC_RELAXED)
#else
#define SE_EPOCH_CAUSE64(cause) ((void)0)
#endif
static inline void se_mem_epoch_bump_cause64(int cause){(void)cause;SE_EPOCH_CAUSE64(cause);
    __atomic_add_fetch(&se_mem_epoch64,1,__ATOMIC_SEQ_CST);
    void (*hook)(void)=__atomic_load_n(&se_hw_hook64,__ATOMIC_ACQUIRE);if(__builtin_expect(hook!=0,0))hook();}
static inline void se_mem_epoch_bump64(void){se_mem_epoch_bump_cause64(SE_EPOCH_CAUSE_OTHER);}
static inline uint64_t se_mem_epoch_load64(void){return __atomic_load_n(&se_mem_epoch64,__ATOMIC_ACQUIRE);}
#endif
