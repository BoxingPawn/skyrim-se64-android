/* Opt-in dispatch memoization switch (SE64_DISPATCH_FAST=1).
 *
 * The driver resolves a guest transfer into a bundle body through the bundle
 * record index (229,338 records + the per-record ABI manifest) and the 64-byte
 * runtime pin. Both are published once and never mutated afterwards, so a
 * per-thread memo of a resolved (handle,target -> record) pair is a pure
 * cache: a hit skips only the lookup, never a check whose result could
 * differ. Misses and negatives run the unchanged code path. (The post-prefix
 * swap table was measured in the same harness and NOT memoized: its 65,536
 * slot probe is 1.4-3.5 ns/call when hot, so a memo was a 0.61-0.88x loss.)
 *
 * Default off: without the variable every caller takes the pre-existing path
 * byte for byte. The flag is parsed once per translation unit and cached in a
 * relaxed atomic int; it is never read from guest state and never written to
 * it. See docs/SE64-DISPATCH-PATH.md. */
#ifndef SE64_DISPATCH_FAST64_H
#define SE64_DISPATCH_FAST64_H
#include <stdlib.h>

static inline int se_dispatch_fast64(void){
 static int enabled=-1;
 int value=__atomic_load_n(&enabled,__ATOMIC_RELAXED);
 if(value<0){
  const char *e=getenv("SE64_DISPATCH_FAST");
  value=e&&e[0]=='1'&&!e[1];
  __atomic_store_n(&enabled,value,__ATOMIC_RELAXED);
 }
 return value;
}
#endif
