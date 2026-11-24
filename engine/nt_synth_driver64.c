/* Synthetic split-function driver: run the nt_ function of a candidate .so built from
 * nt_synth_split64.py output and verify the --merge-fragments contract end to end.
 *
 *   merged candidate:  rc==0, eax==0x11110000+5+cl for cl=0..3, ZERO dispatches (the two
 *                      je-into-fragment transfers are local gotos), frag counters {0,0}
 *   plain candidate (positive control, --expect-dispatch): dispatch targets are exactly the
 *                      two fragment case VAs, frag counters {2,2}
 *
 * exit 0 = expectations met; nonzero = failure (used by the killed-mutant check).
 * usage: nt_synth_driver64 <lib.so> [--expect-dispatch] [--expect-fragcount]
 */
#include "runtime.h"
#include "native_tier64.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int (*SeNtFn64)(SeCpu*);
extern SeNtFn64 se64_nt_lookup64(uint64_t);        /* native_tier_rt64.c (default visibility) */

static uint64_t dispatch_targets[16];
static unsigned dispatch_count;

static int dispatch_stub(SeCpu *C, uint64_t target) {
    (void)C;
    if (dispatch_count < 16) dispatch_targets[dispatch_count] = target;
    ++dispatch_count;
    return SE_TARGET;                              /* stop the activation: recorded is enough */
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <lib.so> [--expect-dispatch]\n", argv[0]); return 2; }
    int expect_dispatch = argc > 2 && strcmp(argv[2], "--expect-dispatch") == 0;
    setenv("SE64_NT_FRAGCOUNT", "1", 1);           /* arm the diagnostic counter before first use */
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "FAIL dlopen: %s\n", dlerror()); return 2; }
    SeNtFn64 (*lookup)(uint64_t) = (SeNtFn64(*)(uint64_t))dlsym(h, "se64_nt_lookup64");
    void (*fragstats)(uint64_t *) = (void (*)(uint64_t *))dlsym(h, "se64_nt_frag_stats64");
    if (!lookup || !fragstats) { fprintf(stderr, "FAIL dlsym\n"); return 2; }
    SeNtFn64 fn = lookup(UINT64_C(0x140001100));
    if (!fn) { fprintf(stderr, "FAIL: no nt entry for the split function root\n"); return 1; }
    SeNtFn64 frag_entry = lookup(UINT64_C(0x140006000));
    if (frag_entry) { fprintf(stderr, "FAIL: fragment became an NT entry (9098f19d violated)\n"); return 1; }

    static uint64_t stack[64];
    int failures = 0;
    for (unsigned cl = 0; cl < 4; ++cl) {
        SeCpu C; memset(&C, 0, sizeof C);
        stack[60] = UINT64_C(0x7ffffffff000);      /* sentinel return address */
        C.r[1] = cl;                               /* rcx: the switch selector (cl) */
        C.r[4] = (uint64_t)(uintptr_t)&stack[60];  /* rsp -> sentinel */
        C.step_limit = 100000;
        C.dispatch = dispatch_stub;
        int rc = fn(&C);
        uint64_t want = UINT64_C(0x11110000) + 5 + cl;
        if (!expect_dispatch) {
            if (rc != 0) { fprintf(stderr, "FAIL cl=%u rc=%d error=%d (dispatch broke the activation)\n", cl, rc, C.error); ++failures; }
            else if ((uint32_t)C.r[0] != (uint32_t)want) { fprintf(stderr, "FAIL cl=%u eax=%#llx want %#llx\n", cl, (unsigned long long)C.r[0], (unsigned long long)want); ++failures; }
            else if (C.r[4] != (uint64_t)(uintptr_t)&stack[61]) { fprintf(stderr, "FAIL cl=%u rsp %#llx (ret did not pop)\n", cl, (unsigned long long)C.r[4]); ++failures; }
        }
    }
    uint64_t stats[2] = {0, 0};
    fragstats(stats);
    if (!expect_dispatch) {
        if (dispatch_count != 0) { fprintf(stderr, "FAIL %u tail dispatches (fragment jump still dispatched):", dispatch_count);
            for (unsigned i = 0; i < dispatch_count && i < 16; ++i) fprintf(stderr, " %#llx", (unsigned long long)dispatch_targets[i]);
            fprintf(stderr, "\n"); ++failures; }
        if (stats[0] || stats[1]) { fprintf(stderr, "FAIL frag counters {%llu,%llu} not zero\n", (unsigned long long)stats[0], (unsigned long long)stats[1]); ++failures; }
    } else {
        if (dispatch_count != 2 || dispatch_targets[0] != UINT64_C(0x140006000) || dispatch_targets[1] != UINT64_C(0x140006004)) {
            fprintf(stderr, "FAIL positive control: %u dispatches (want 2 fragment targets):", dispatch_count);
            for (unsigned i = 0; i < dispatch_count && i < 16; ++i) fprintf(stderr, " %#llx", (unsigned long long)dispatch_targets[i]);
            fprintf(stderr, "\n"); ++failures;
        }
        if (stats[1] != 2) { fprintf(stderr, "FAIL positive control: fragment-target counter %llu (want 2)\n", (unsigned long long)stats[1]); ++failures; }
    }
    if (failures) return 1;
    printf("PASS %s: dispatches=%u frag_counters={%llu,%llu}\n", expect_dispatch ? "control" : "merged",
           dispatch_count, (unsigned long long)stats[0], (unsigned long long)stats[1]);
    return 0;
}
