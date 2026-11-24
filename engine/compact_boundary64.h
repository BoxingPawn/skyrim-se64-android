/* Compiler-only boundary profile. Force-include before a captured runtime:
 * its bytes, manifest identity, CPU ABI and canonical bodies stay unchanged.
 * One complete boundary per TU replaces the repeated inline expansion. */
#ifndef SE64_COMPACT_BOUNDARY64_H
#define SE64_COMPACT_BOUNDARY64_H
#if !defined(SE64_LEGACY_BOUNDARIES64)
#ifdef SE64_RUNTIME_H
#error "compact_boundary64.h must precede the captured runtime (use -include)"
#endif
/* Keep the captured implementation available under a private name. Other
 * runtime helpers retain exactly the definitions from their pinned header. */
#define se_step se_captured_step64
#include <runtime.h>
#undef se_step
#include "execution_state64.h"
#ifdef __cplusplus
extern "C" {
#endif
int se_execution_safepoint_dispatch64(SeCpu*) __attribute__((weak));
#ifdef __cplusplus
}
#endif
static inline __attribute__((always_inline)) int se_compact_safepoint_fast64(SeCpu*c){
    if(c->safepoint!=se_execution_safepoint_dispatch64)return 0;
    SeExecutionTurn*t=(SeExecutionTurn*)c->execution_context;
    return t&&(t->parallel||
        (t->held&&t->quantum&&c->steps<t->next_yield));
}
/* Unknown hooks, expired/invalid turns and epoch callbacks retain the exact
 * ordinary callback. Keep its native clobbers off the common helper frame. */
static __attribute__((noinline)) int se_step_callback_slow64(SeCpu*c){
    int rc=c->safepoint(c);if(rc)return c->error=rc;
    return c->error;
}
static __attribute__((noinline)) int se_step(SeCpu*c){
    if(c->error)return c->error;
    if(++c->steps>c->step_limit)return c->error=SE_STEPS;
    if(c->safepoint&&!se_compact_safepoint_fast64(c))return se_step_callback_slow64(c);
    return c->error;
}
#else
#include <runtime.h>
#endif
#endif
