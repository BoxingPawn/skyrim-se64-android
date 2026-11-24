/* Differential harness for check_nt_tsoacq64.py (--tso atomic-acqrel). Synthetic fixture only
 * (nt_tsoacq_fixture64.py, no game bytes).
 *   -DNT_TSOACQ_NATIVE (x86-64 HOST): runs the fixture's REAL bytes through nt_leaf_native64.S
 *                                     and prints "N" digests (ground truth)
 *   default (x86-64 HOST or aarch64 under qemu): runs the generated NT function
 *                                     se64_nt_lookup64(entry)(C) and prints "T" digests
 * Digest per case = rc/error/rip/rsp + rax/rcx/rdx + FNV-1a64 of the 256-byte IN and OUT
 * blocks (IN is written by F3). check_nt_tsoacq64.py compares the lines across builds. */
#define _GNU_SOURCE
#include "runtime.h"
#include "native_tier64.h"
#include "nt_tsoacq_cfg64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <sys/mman.h>
#include <unistd.h>
#include <fcntl.h>

extern SeNtFn64 se64_nt_lookup64(uint64_t entry);
#ifdef NT_TSOACQ_NATIVE
extern void nt_leaf_native64(const void *code, uint64_t *io);
#endif

static uint8_t *g_mem;

static int no_dispatch(SeCpu *C, uint64_t target) { (void)C; (void)target; abort(); }

static uint64_t fnv(const uint8_t *p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

static void fill(uint64_t seed)
{
    uint8_t *in = g_mem + NT_TSOACQ_IN_VA64, *out = g_mem + NT_TSOACQ_OUT_VA64;
    uint64_t x = seed * 0x9E3779B97F4A7C15ull + 1;
    for (int i = 0; i < 256; ++i) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; in[i] = (uint8_t)x; }
    memset(out, 0xA5, 256);
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: %s IMAGE\n", argv[0]); return 2; }
    int prot = PROT_READ | PROT_WRITE;
#ifdef NT_TSOACQ_NATIVE
    prot |= PROT_EXEC;
#endif
    g_mem = mmap((void *)(uintptr_t)NT_TSOACQ_BASE64, NT_TSOACQ_MEM64, prot,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (g_mem == MAP_FAILED) { perror("mmap"); return 3; }
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0) { perror("open"); return 3; }
    static uint8_t buf[0x2000];
    if (read(fd, buf, sizeof buf) < (ssize_t)(NT_TSOACQ_TEXT_RAW64 + NT_TSOACQ_TEXT_SZ64)) { fprintf(stderr, "short\n"); return 3; }
    close(fd);
    memcpy(g_mem + NT_TSOACQ_TEXT_VA64, buf + NT_TSOACQ_TEXT_RAW64, NT_TSOACQ_TEXT_SZ64);
    static const struct { const char *n; uint64_t e; } fns[] = {
        {"F1", NT_TSOACQ_FN_F164}, {"F2", NT_TSOACQ_FN_F264}, {"F3", NT_TSOACQ_FN_F364}};
    static const uint64_t seeds[] = {1, 0x8000000000000001ull, 0xffffffffffffffffull, 0x123456789abcdefull};
    int cases = 0;
    for (unsigned f = 0; f < 3; ++f)
        for (uint64_t rcx = 0; rcx < 16; ++rcx)
            for (unsigned s = 0; s < 4; ++s) {
                uint64_t rdx = seeds[s];
                uint64_t ra = NT_TSOACQ_BASE64 + 0x5000;
                fill(rdx ^ (rcx << 8) ^ f);
                uint64_t rax, orcx, ordx; int rc = 0, err = 0; uint64_t rip = ra, rsp = NT_TSOACQ_BASE64 + NT_TSOACQ_STACK_VA64 + 8;
#ifdef NT_TSOACQ_NATIVE
                uint64_t io[8] = {NT_TSOACQ_BASE64 + NT_TSOACQ_IN_VA64, NT_TSOACQ_BASE64 + NT_TSOACQ_OUT_VA64, rcx, rdx, 0, 0, 0, 0};
                nt_leaf_native64((const void *)(uintptr_t)fns[f].e, io);
                rax = io[4]; orcx = io[5]; ordx = io[6];
                const char *tag = "N";
#else
                SeCpu C;
                memset(&C, 0, sizeof C);
                static SeRegion region = {0, 0, 0, 1};
                region.base = NT_TSOACQ_BASE64; region.size = NT_TSOACQ_MEM64; region.data = g_mem;
                C.regions = &region; C.region_count = 1;
                C.dispatch = no_dispatch; C.call_limit = 64; C.step_limit = UINT64_MAX;
                C.mxcsr = 0x1f80;
                C.r[1] = rcx; C.r[2] = rdx;
                C.r[4] = NT_TSOACQ_BASE64 + NT_TSOACQ_STACK_VA64;
                C.r[6] = NT_TSOACQ_BASE64 + NT_TSOACQ_IN_VA64;
                C.r[7] = NT_TSOACQ_BASE64 + NT_TSOACQ_OUT_VA64;
                *(uint64_t *)(g_mem + NT_TSOACQ_STACK_VA64) = ra;
                SeNtFn64 fn = se64_nt_lookup64(fns[f].e);
                if (!fn) { printf("FAIL no NT function for %s\n", fns[f].n); return 1; }
                rc = fn(&C); err = C.error; rip = C.rip; rsp = C.r[4];
                rax = C.r[0]; orcx = C.r[1]; ordx = C.r[2];
                const char *tag = "T";
#endif
                printf("%s %s rcx=%2" PRIu64 " seed=%u rc=%d err=%d rip=%" PRIx64 " rsp=%" PRIx64
                       " rax=%016" PRIx64 " rcx=%016" PRIx64 " rdx=%016" PRIx64 " in=%016" PRIx64 " out=%016" PRIx64 "\n",
                       tag, fns[f].n, rcx, s, rc, err, rip, rsp, rax, orcx, ordx,
                       fnv(g_mem + NT_TSOACQ_IN_VA64, 256), fnv(g_mem + NT_TSOACQ_OUT_VA64, 256));
                ++cases;
            }
    printf("CASES %d\n", cases);
    return 0;
}
