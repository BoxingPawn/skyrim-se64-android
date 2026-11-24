/* HOST contract harness for the NT --leaf-targets / --itail-fast flags (R21 ntleaf1).
 *
 * Executes the SYNTHETIC fixture (nt_leaf_fixture64.py; hand-built PE bytes, no game data)
 * two ways per case and compares:
 *   native  - the fixture's real x86-64 bytes at the entry, through nt_leaf_native64.S
 *   NT      - se64_nt_lookup64(entry)(C) from the generated candidate linked into this
 *             binary; C->dispatch is a Tier-0 stub that executes the target's real bytes
 *             natively and then performs the guest RET (pop rip, rsp += 8)
 * Compared per case: rc, C->error, C->rip == the pushed return address, C->r[4] == rsp0+8,
 * rax/rcx/rdx, and the 8-byte OUT block the fixture writes through rdi.
 * Also asserts the dispatch bookkeeping (how many Tier-0 dispatches happened), which is
 * what proves the --itail-fast fast path is taken for an NT entry and NOT for a non-NT
 * target. Every case runs in a fork()ed child so a crashing candidate (mutant) is a
 * failing case instead of a lost run.
 *
 * usage: nt_leaf_harness64 IMAGE
 * The case table comes from nt_leaf_cases64.h next to this file's build directory.
 */
#define _GNU_SOURCE
#include "runtime.h"
#include "native_tier64.h"          /* SeNtFn64 (the repo header; out/src shadows it only under variant flags) */
#include "nt_leaf_fixture_cfg64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>

extern SeNtFn64 se64_nt_lookup64(uint64_t entry);   /* native_tier_rt64.c */
extern void nt_leaf_native64(const void *code, uint64_t *io);

static uint64_t g_dispatch_calls;
static uint64_t g_dispatch_targets[16];

static int tier0_dispatch(SeCpu *C, uint64_t target)
{
    uint64_t io[8] = {C->r[6], C->r[7], C->r[1], C->r[2], 0, 0, 0, C->r[0]};
    if (g_dispatch_calls < 16) g_dispatch_targets[g_dispatch_calls] = target;
    ++g_dispatch_calls;
    nt_leaf_native64((const void *)(uintptr_t)target, io);   /* the real fixture bytes */
    C->r[0] = io[4]; C->r[1] = io[5]; C->r[2] = io[6];
    C->rip = *(const uint64_t *)(uintptr_t)C->r[4];          /* guest RET */
    C->r[4] += 8;
    return 0;
}

static uint8_t *g_mem;

static void map_image(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) { perror("open image"); exit(3); }
    g_mem = mmap((void *)(uintptr_t)NT_LEAF_BASE64, NT_LEAF_MEM64, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (g_mem == MAP_FAILED) { perror("mmap"); exit(3); }
    /* the fixture layout is fixed: raw offsets are FILE offsets < 0x8000, VAs are BASE+RVA;
     * read the whole image at offset 0 (the section table below uses file offsets).
     * The image is exactly 0x7C00 bytes: .text, .pdata, .rdata, .data headers+sections. */
    uint8_t buf[0x8000];
    ssize_t n = read(fd, buf, sizeof buf);
    if (n < 0x7A00) { fprintf(stderr, "short image\n"); exit(3); }
    close(fd);
    /* translate the four sections raw -> VA (same table the fixture builder writes) */
    static const struct { uint64_t raw, va, size; } sec[] = {
        {NT_LEAF_TEXT_RAW64, NT_LEAF_TEXT_VA64, NT_LEAF_TEXT_SZ64},
        {NT_LEAF_PD_RAW64, NT_LEAF_PD_VA64, 0x200},
        {NT_LEAF_RD_RAW64, NT_LEAF_RD_VA64, 0x200},
        {NT_LEAF_DA_RAW64, NT_LEAF_DA_VA64, 0x200},
    };
    for (unsigned i = 0; i < 4; ++i)
        memcpy(g_mem + sec[i].va, buf + sec[i].raw, sec[i].size);
    if (mprotect(g_mem, NT_LEAF_MEM64, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) { perror("mprotect"); exit(3); }
}

typedef struct { const char *name; uint64_t entry, rcx, rdx, in; int want_dispatch; } Case;

#include "nt_leaf_cases64.h"

static int run_case(const Case *c)
{
    uint64_t ra = NT_LEAF_BASE64 + 0xA000;           /* sentinel return address */
    uint8_t *in = g_mem + NT_LEAF_IN_VA64, *out = g_mem + NT_LEAF_OUT_VA64;
    uint64_t io[8] = {NT_LEAF_BASE64 + NT_LEAF_IN_VA64, NT_LEAF_BASE64 + NT_LEAF_OUT_VA64,
                      c->rcx, c->rdx, 0, 0, 0, 0};
    /* ---- native way (real bytes) ---- */
    *(uint64_t *)in = c->in;
    *(uint64_t *)out = 0;
    nt_leaf_native64((const void *)(uintptr_t)c->entry, io);
    uint64_t n_rax = io[4], n_rcx = io[5], n_rdx = io[6], n_out = *(uint64_t *)out;
    /* ---- NT way ---- */
    *(uint64_t *)in = c->in;
    *(uint64_t *)out = 0;
    SeCpu C;
    memset(&C, 0, sizeof C);
    static SeRegion region = {0, 0, 0, 1};
    region.base = NT_LEAF_BASE64; region.size = NT_LEAF_MEM64; region.data = g_mem;
    C.regions = &region; C.region_count = 1;
    C.dispatch = tier0_dispatch;
    C.call_limit = 64; C.step_limit = UINT64_MAX;
    C.r[0] = 0; C.r[1] = c->rcx; C.r[2] = c->rdx;
    C.r[4] = NT_LEAF_BASE64 + NT_LEAF_STACK_VA64;
    C.r[6] = NT_LEAF_BASE64 + NT_LEAF_IN_VA64;
    C.r[7] = NT_LEAF_BASE64 + NT_LEAF_OUT_VA64;
    *(uint64_t *)(g_mem + NT_LEAF_STACK_VA64) = ra;
    g_dispatch_calls = 0;
    SeNtFn64 f = se64_nt_lookup64(c->entry);
    if (!f) { printf("FAIL %-10s no NT function for entry\n", c->name); return 1; }
    int rc = f(&C);
    int fails = 0;
    if (rc != 0)                       { printf("FAIL %-10s rc=%d error=%d\n", c->name, rc, C.error); ++fails; }
    if (C.error != 0)                  { printf("FAIL %-10s C->error=%d\n", c->name, C.error); ++fails; }
    if (C.rip != ra)                   { printf("FAIL %-10s rip=%" PRIx64 " want ra\n", c->name, C.rip); ++fails; }
    if (C.r[4] != NT_LEAF_BASE64 + NT_LEAF_STACK_VA64 + 8)
                                       { printf("FAIL %-10s rsp=%" PRIx64 "\n", c->name, C.r[4]); ++fails; }
    if (C.r[0] != n_rax)               { printf("FAIL %-10s rax=%" PRIx64 " native=%" PRIx64 "\n", c->name, C.r[0], n_rax); ++fails; }
    if (C.r[1] != n_rcx)               { printf("FAIL %-10s rcx=%" PRIx64 " native=%" PRIx64 "\n", c->name, C.r[1], n_rcx); ++fails; }
    if (C.r[2] != n_rdx)               { printf("FAIL %-10s rdx=%" PRIx64 " native=%" PRIx64 "\n", c->name, C.r[2], n_rdx); ++fails; }
    if (*(uint64_t *)out != n_out)     { printf("FAIL %-10s out=%" PRIx64 " native=%" PRIx64 "\n", c->name, *(uint64_t *)out, n_out); ++fails; }
    if (c->want_dispatch >= 0 && (int)g_dispatch_calls != c->want_dispatch) {
        printf("FAIL %-10s dispatch=%" PRIu64 " want %d (targets:", c->name, g_dispatch_calls, c->want_dispatch);
        for (uint64_t i = 0; i < g_dispatch_calls && i < 16; ++i) printf(" %" PRIx64, g_dispatch_targets[i]);
        printf(")\n"); ++fails;
    }
    if (!fails) printf("PASS %-10s rax=%" PRIx64 " rcx=%" PRIx64 " rdx=%" PRIx64 " out=%" PRIx64 " dispatch=%" PRIu64 "\n",
                       c->name, C.r[0], C.r[1], C.r[2], *(uint64_t *)out, g_dispatch_calls);
    return fails;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: %s IMAGE\n", argv[0]); return 2; }
    map_image(argv[1]);
    int bad = 0;
    int nofork = getenv("NT_LEAF_NOFORK") != NULL;   /* debug: crash in-process */
    for (unsigned i = 0; i < NT_LEAF_CASE_COUNT64; ++i) {
        if (nofork) {
            bad += run_case(&nt_leaf_cases64[i]) ? 1 : 0;
            continue;
        }
        pid_t p = fork();
        if (p == 0) { int f = run_case(&nt_leaf_cases64[i]); fflush(stdout); _exit(f); }
        int st = 0;
        waitpid(p, &st, 0);
        if (WIFSIGNALED(st)) { printf("FAIL %-10s crashed (%s)\n", nt_leaf_cases64[i].name, strsignal(WTERMSIG(st))); ++bad; }
        else if (WEXITSTATUS(st) != 0) ++bad;
    }
    printf("%s: %d/%d cases pass\n", bad ? "LEAF-HARNESS FAIL" : "LEAF-HARNESS PASS",
           (int)NT_LEAF_CASE_COUNT64 - bad, (int)NT_LEAF_CASE_COUNT64);
    return bad ? 1 : 0;
}
