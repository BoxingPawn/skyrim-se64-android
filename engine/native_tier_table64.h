/* Native tier entry table (generated nt_table.c) + lookup (native_tier_rt64.c). */
#ifndef SE64_NATIVE_TIER_TABLE64_H
#define SE64_NATIVE_TIER_TABLE64_H
#include "runtime.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef int (*SeNtFn64)(SeCpu *);
typedef struct { uint64_t entry; SeNtFn64 fn; } SeNtEntry64;
extern const SeNtEntry64 se_nt_entries64[];   /* sorted by entry */
extern const unsigned se_nt_entry_count64;
/* NULL when the native tier has no function for this exact entry address. */
SeNtFn64 se64_nt_lookup64(uint64_t entry);
/* Optional multi-image extension (native_tier64.py --extra-image, R21 se64-glm-ntredist1): a
 * library also generated for pinned redistributable guest images (tools/se64/redist64.py)
 * exports this sorted, non-overlapping descriptor next to the main table. The driver dlsym's
 * it at arming (nt_driver64.h se64_nt_load_extra64) and consults it in se64_nt_try64 only
 * after the main-image range misses, so exact-entry dispatch semantics are unchanged; a
 * library without the symbols (every library built before this extension) keeps exactly the
 * previous behaviour. lo/hi are the image's first/last entry (+1), the lookup is the same
 * exact-entry binary search as se64_nt_lookup64 (per-image table in nt_table_<tag>.c). */
typedef struct { uint64_t lo, hi; SeNtFn64 (*lookup)(uint64_t); } SeNtImage64;
extern const SeNtImage64 se_nt_extra_images64[];   /* sorted by lo, ranges disjoint */
extern const unsigned se_nt_extra_image_count64;
#ifdef __cplusplus
}
#endif
#endif
