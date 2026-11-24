/* Isolated HOST diagnostic candidate. No registry, guest-state patching,
 * compiler spawning, active-run hook or shipping JIT implementation. */
#ifndef SE64_BODY_ABI64_H
#define SE64_BODY_ABI64_H
#include "runtime.h"
#define SE_BODY_CPU_FIELDS64(X) X(r) X(rip) X(flags) X(defined_flags) X(xmm) X(regions) X(region_count) X(steps) X(step_limit) X(error) X(dispatch) X(call_depth) X(call_limit) X(gs_base) X(platform_context) X(cpuid) X(xgetbv) X(last_error) X(mxcsr) X(execution_context) X(safepoint) X(return_predictions) X(return_prediction_depth) X(return_prediction_overflow) X(return_prediction_hits) X(return_prediction_misses) X(region_gate) X(region_count_shared)
#define SE_BODY_COUNT64(name) +1
enum{SE_BODY_FIELD_COUNT64=0 SE_BODY_CPU_FIELDS64(SE_BODY_COUNT64)};
#undef SE_BODY_COUNT64
typedef struct{
 uint32_t version,cpu_size,pointer_size,fields;
 size_t offsets[SE_BODY_FIELD_COUNT64];
 uint64_t original_target;
 char image_sha256[65],runtime_sha256[65],source_sha256[65];
}SeBodyAbi64;
#define SE_BODY_OFFSET64(name) offsetof(SeCpu,name),
#define SE_BODY_ABI_INIT64(target,image,runtime,source) {1,sizeof(SeCpu),sizeof(void*),SE_BODY_FIELD_COUNT64,{SE_BODY_CPU_FIELDS64(SE_BODY_OFFSET64)},target,image,runtime,source}
typedef int(*SeBodyEntry64)(SeCpu*);
typedef const SeBodyAbi64*(*SeBodyAbiEntry64)(void);
/* Optional owner dispatcher: immutable prefix/runtime tokens are unchanged.
 * A provider callback retains exclusivity; only an eligible guest body drops
 * the native dispatch scope. An older driver safely invokes the body directly. */
#ifdef __cplusplus
extern "C" {
#endif
int se_execution_guest_call_dispatch64(SeCpu*,SeBodyEntry64) __attribute__((weak));
#ifdef __cplusplus
}
#endif
static inline int se_body_guest_invoke64(SeCpu*c,SeBodyEntry64 entry){
 if(!entry)return SE_TARGET;
 return se_execution_guest_call_dispatch64?se_execution_guest_call_dispatch64(c,entry):entry(c);
}
#endif
