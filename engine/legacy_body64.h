/* Immutable prefix bodies predate return-prediction hints. Their nested CALLs
 * are genuine guest frames but do not publish hint records. Drop speculative
 * outer hints at this boundary so a current bundle's RET cannot mistake a
 * return through such a frame for a nonlocal guest transfer. Guest state and
 * the architectural stack are untouched; ordinary CALL resume checks remain. */
#ifndef SE64_LEGACY_BODY64_H
#define SE64_LEGACY_BODY64_H
#include "runtime.h"
static inline int se_legacy_body_call64(SeCpu*c,int(*entry)(SeCpu*)){
 se_return_prediction_clear64(c);
 return entry(c);
}
#endif
