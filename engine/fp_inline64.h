/* Opt-in inline FP fast path for generated bodies (--fp-inline). Included by a body only
 * when the generator pass rewrote its se_fp_scalar(c,SE_FP_<KIND>,...) sites to
 * se_fpi(c,SE_FP_<KIND>,...). With a constant kind the always_inline function folds to
 * one case of the shared fast-path core (fp_fast_core64.h, the same code the out-of-line
 * SE_FP_NATIVE_FAST helper runs); everything outside the proven domain calls the exact
 * helper se_fp_scalar unchanged. Default runtime tokens/runtime.h are untouched.
 * Optional same-process A/B control (tests/measurements only): compile the bodies with
 * -DSE_FPI_CONTROL=1; the inline path is then taken only while the driver-exported
 * `int se_fpi_mode64` is non-zero (otherwise every site calls the exact helper). */
#ifndef SE64_FP_INLINE64_H
#define SE64_FP_INLINE64_H
#include "runtime.h"
#include "fp_fast_core64.h"
#if defined(SE_FPI_CONTROL) && SE_FPI_CONTROL
extern int se_fpi_mode64;
#define SE_FPI_ENABLED64() (__atomic_load_n(&se_fpi_mode64,__ATOMIC_RELAXED))
#else
#define SE_FPI_ENABLED64() 1
#endif
static inline __attribute__((always_inline)) int se_fpi(SeCpu*c,unsigned op,uint64_t a,uint64_t b,uint64_t*out){
    if(c->error)return c->error;
    if(SE_FPI_ENABLED64()&&se_fpc_try(c,op,a,b,out))return SE_OK;
    return se_fp_scalar(c,op,a,b,out);
}
#endif
