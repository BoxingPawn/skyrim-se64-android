/* HOST differential harness for --inline-leaves (ntinline1). Synthetic fixture only.
 * Per case: native x86 (the fixture's real bytes, nt_inline_native64.S) vs the NT candidate
 * (se64_nt_lookup64(entry)(C), continuing at C->rip through further NT entries while the
 * result is SE_TAIL_PENDING - the dispatcher's job after an nt_bubble64 mismatch).
 * Compared: all 16 GPRs, final rip (== nt_inline_back64), OUT block, the whole guest stack
 * window [STACK-0x100, STACK+8) (pushed return addresses included), and the number of
 * SE_TAIL_PENDING continuations against the case's expectation. Each case runs fork()ed. */
#define _GNU_SOURCE
#include "runtime.h"
#include "native_tier64.h"
#include "nt_inline_cfg64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>

extern SeNtFn64 se64_nt_lookup64(uint64_t entry);
extern void nt_inline_native64(const void *entry, uint64_t *io);
extern char nt_inline_back64[];
typedef struct { const char *name; uint64_t entry, rcx; int want_bubbles; } Case;
#include "nt_inline_cases64.h"

static uint8_t *g_mem;
static uint8_t g_file[NTI_FILE64];

static void reset_mem(void)
{
    memset(g_mem, 0, NTI_MEM64);
    memcpy(g_mem + NTI_TEXT_VA64, g_file + NTI_TEXT_RAW64, NTI_TEXT_SZ64);
}

static int no_dispatch(SeCpu *C, uint64_t t) { (void)t; C->error = SE_TARGET; return SE_TARGET; }

static void init_regs(uint64_t *r, const Case *c, unsigned k)
{
    for (unsigned i = 0; i < 16; ++i) r[i] = UINT64_C(0x1111000000000000) * (i + 1) + 0x100 * k + i;
    r[1] = c->rcx;
    r[4] = NTI_BASE64 + NTI_STACK_VA64;
    r[6] = NTI_BASE64 + NTI_IN_VA64;
    r[7] = NTI_BASE64 + NTI_OUT_VA64;
}

static int run_case(const Case *c, unsigned k)
{
    uint64_t back = (uint64_t)(uintptr_t)nt_inline_back64;
    uint64_t io[17], nr[16];
    uint8_t nstack[0x108], nout[16];
    reset_mem();
    init_regs(io, c, k); io[16] = 0x202;
    *(uint64_t *)(g_mem + NTI_STACK_VA64) = back;
    nt_inline_native64((const void *)(uintptr_t)c->entry, io);
    memcpy(nr, io, sizeof nr);
    memcpy(nstack, g_mem + NTI_STACK_VA64 - 0x100, sizeof nstack);
    memcpy(nout, g_mem + NTI_OUT_VA64, sizeof nout);
    /* ---- NT ---- */
    reset_mem();
    *(uint64_t *)(g_mem + NTI_STACK_VA64) = back;
    SeCpu C; memset(&C, 0, sizeof C);
    static SeRegion region;
    region.base = NTI_BASE64; region.size = NTI_MEM64; region.data = g_mem; region.writable = 1;
    C.regions = &region; C.region_count = 1;
    C.dispatch = no_dispatch; C.call_limit = 64; C.step_limit = UINT64_MAX; C.mxcsr = 0x1f80;
    init_regs(C.r, c, k); C.flags = 0x202;
    C.rip = c->entry;
    int rc = SE_TAIL_PENDING, bubbles = -1, fails = 0;
    while (rc == SE_TAIL_PENDING && C.rip != back && bubbles < 8) {
        SeNtFn64 f = se64_nt_lookup64(C.rip);
        if (!f) { printf("FAIL %-6s no NT entry for rip=%" PRIx64 "\n", c->name, C.rip); return 1; }
        ++bubbles;
        rc = f(&C);
    }
    if (rc != 0 || C.error) { printf("FAIL %-6s rc=%d error=%d rip=%" PRIx64 "\n", c->name, rc, C.error, C.rip); ++fails; }
    if (C.rip != back) { printf("FAIL %-6s rip=%" PRIx64 " want back\n", c->name, C.rip); ++fails; }
    static const char *rn[16] = {"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi","r8","r9","r10","r11","r12","r13","r14","r15"};
    for (unsigned i = 0; i < 16; ++i)
        if (C.r[i] != nr[i]) { printf("FAIL %-6s %s=%" PRIx64 " native=%" PRIx64 "\n", c->name, rn[i], C.r[i], nr[i]); ++fails; }
    if (memcmp(nstack, g_mem + NTI_STACK_VA64 - 0x100, sizeof nstack)) {
        for (unsigned o = 0; o < sizeof nstack; o += 8)
            if (memcmp(nstack + o, g_mem + NTI_STACK_VA64 - 0x100 + o, 8))
                printf("FAIL %-6s stack[-0x%x] nt=%" PRIx64 " native=%" PRIx64 "\n", c->name, 0x100 - o,
                       *(uint64_t *)(g_mem + NTI_STACK_VA64 - 0x100 + o), *(uint64_t *)(nstack + o));
        ++fails;
    }
    if (memcmp(nout, g_mem + NTI_OUT_VA64, sizeof nout)) { printf("FAIL %-6s OUT differs\n", c->name); ++fails; }
    int want = c->want_bubbles;   /* LD's slot overwrite bubbles in BOTH builds (real call site / inlined ret) */
    if (bubbles != want) { printf("FAIL %-6s continuations=%d want %d\n", c->name, bubbles, want); ++fails; }
    if (!fails) printf("PASS %-6s rax=%" PRIx64 " rcx=%" PRIx64 " rdx=%" PRIx64 " continuations=%d\n",
                       c->name, C.r[0], C.r[1], C.r[2], bubbles);
    return fails;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0 || read(fd, g_file, sizeof g_file) != (ssize_t)sizeof g_file) { perror("image"); return 3; }
    close(fd);
    g_mem = mmap((void *)(uintptr_t)NTI_BASE64, NTI_MEM64, PROT_READ | PROT_WRITE | PROT_EXEC,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (g_mem == MAP_FAILED) { perror("mmap"); return 3; }
    int bad = 0;
    for (unsigned i = 0; i < NTI_CASES64; ++i) {
        pid_t p = fork();
        if (p == 0) { int f = run_case(&nti_cases64[i], i); fflush(stdout); _exit(f ? 1 : 0); }
        int st = 0; waitpid(p, &st, 0);
        if (WIFSIGNALED(st)) { printf("FAIL %-6s crashed (%s)\n", nti_cases64[i].name, strsignal(WTERMSIG(st))); ++bad; }
        else if (WEXITSTATUS(st)) ++bad;
    }
    printf("%s: %d/%d cases\n", bad ? "INLINE-HARNESS FAIL" : "INLINE-HARNESS PASS", (int)NTI_CASES64 - bad, (int)NTI_CASES64);
    return bad ? 1 : 0;
}
