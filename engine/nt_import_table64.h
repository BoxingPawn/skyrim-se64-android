/* One import table for the SE64 driver and the native tier (docs/PLAN-SE64-NATIVE-TIER.md 4.6).
 *
 * The generated driver (nt_import_fns64.py, build option SE64_IMPORT_FNS_BUILD=1) turns every
 * switch-routed import case into `static int se_imp_<thunk>(SeCpu*)` with the EXACT generated case
 * body, calls those functions from the unchanged switch, and exports this table in the canonical
 * order of the pinned image's import list: index i <-> thunk 0x7001000000+16*i (the loader's own
 * assignment, verified 1:1 against thunks.txt). The native library installs it at arming with
 * se64_nt_set_imports64(); entries without SE_IMP_DIRECT64 (or without a function) stay NULL and
 * every NT call site falls back to se_call, i.e. the unchanged dispatch chain.
 *
 * Without the build option the driver does not define the table and the NT library keeps se_call
 * for every import: no guest-visible change. */
#ifndef SE64_NT_IMPORT_TABLE64_H
#define SE64_NT_IMPORT_TABLE64_H
#include "runtime.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef int (*SeImpFn64)(SeCpu *);
typedef struct { uint64_t thunk;   /* guest thunk address the IAT slot is filled with */
                 SeImpFn64 fn;     /* se_imp_<thunk> (0 = not switch-routed in this driver) */
                 uint32_t flags; } SeImportEntry64;
#define SE_IMP_DIRECT64 1u   /* provably cannot raise/unwind/callback and needs no per-dispatch
                              * duty the wrapper does not provide itself: NT may call fn directly */
#define SE_IMP_TIME64   2u   /* the wrapper provides the se_time_query_point64 duty itself */
#define SE_IMP_TURNFREE64 4u /* phase 5.2 (parallel NT): pure/internally-locked per the thread-safety
                              * classification, wrapper guards made parallel-aware, diagnostic counters
                              * atomic - NT calls fn WITHOUT the legacy turn. Only meaningful together
                              * with SE_IMP_DIRECT64; a direct row without it is called under the turn. */
/* Defined by the generated driver (visibility default, dlsym-able). */
extern const SeImportEntry64 se64_import_table64[];
extern const unsigned se64_import_table_count64;
extern const unsigned se64_import_direct_count64;
/* thunk -> table row (canonical index law above), or 0 when out of band / not filled. */
const SeImportEntry64 *se64_import_lookup64(uint64_t thunk);
/* Defined by the native library (libse64native.so): install the driver's table once at arming.
 * Only entries with SE_IMP_DIRECT64 and a function become callable; the rest stay NULL. Returns
 * the number of callable entries, or a negative error (table refused, nothing installed). */
int se64_nt_set_imports64(const SeImportEntry64 *entries, unsigned count);
/* The driver's process-exit check (se64_import_exit_pending64): the native tier runs it once
 * per back-edge poll instead of once per dispatch. The callback returns 0 or the status to
 * raise (the driver owns SE_PROCESS_EXIT). NULL (or never called) = no exit poll. */
void se64_nt_set_exit_poll64(int (*pending)(void));
/* Callable import for canonical index i, or 0: keep se_call. Since phase 5.2 this lookup serves
 * exactly the rows that carry SE_IMP_DIRECT64 AND SE_IMP_TURNFREE64: in parallel NT mode those
 * imports run WITHOUT the legacy turn (pure/internally locked, wrapper guards parallel-aware).
 * In serial NT mode turn hooks are unbound, so this and the turn lookup below behave identically
 * for the caller (both are the plain direct call of the pre-5.2 library). */
SeImpFn64 se64_nt_import64(unsigned index);
/* Rows with SE_IMP_DIRECT64 but WITHOUT SE_IMP_TURNFREE64: parallel NT calls these under the
 * legacy turn (nt_turn_in64 ... fn ... nt_turn_out64 keeps the driver's call-out nesting
 * balanced), serial NT calls them directly as before. 0 = keep se_call. */
SeImpFn64 se64_nt_import_turn64(unsigned index);
/* Direct rows without SE_IMP_TURNFREE64 are invoked through this: enter the legacy turn (a no-op
 * without installed turn hooks), call the import, leave. Returns the import's rc, or the turn
 * error. Declared here so driver, library and harness agree on the prototype. */
int se64_nt_import_turn_call64(SeCpu *C, SeImpFn64 fn);
/* Number of installed table entries (0 = not installed: every call site keeps se_call). */
unsigned se64_nt_import_count64(void);
#ifdef __cplusplus
}
#endif
#endif
