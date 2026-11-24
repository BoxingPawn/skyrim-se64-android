/* R21 se64-opus-qolfix: non-fatal diagnostic main-continuation.json writer.
 *
 * When the main guest continuation loop returns (including normal game quit via
 * Quit/Back), writing main-continuation.json is purely diagnostic. If the file
 * is unwritable (e.g. stale shell-owned file on Android), log a clear warning
 * on stderr and continue normal exit instead of aborting with _exit(11).
 * Real startup/guard/runtime failures keep their own non-zero exit codes. */
#ifndef SE64_MAIN_REPORT64_H
#define SE64_MAIN_REPORT64_H

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static inline int se64_write_main_continuation_report64(
    const char *path,
    uint64_t target,
    uint64_t rip,
    int status,
    unsigned fragments,
    uint64_t rcx,
    uint64_t rdx,
    uint64_t r8,
    uint64_t r9,
    uint64_t rsp,
    unsigned readiness_semaphores)
{
    FILE *report = fopen(path, "w");
    if (!report) {
        int e = errno;
        fprintf(stderr, "main-continuation.json write failed: errno=%d (%s) stage=open path=%s\n",
                e, strerror(e), path);
        fflush(stderr);
        return -1;
    }
    int wrc = fprintf(
        report,
        "{\"scope\":\"native diagnostic only; no original concurrent oracle\","
        "\"start\":\"0x140d02bd7\",\"last_target\":\"0x%llx\",\"rip\":\"0x%llx\","
        "\"status\":%d,\"completed_return_fragments\":%u,\"rcx\":\"0x%llx\","
        "\"rdx\":\"0x%llx\",\"r8\":\"0x%llx\",\"r9\":\"0x%llx\",\"rsp\":\"0x%llx\","
        "\"readiness_semaphore_count\":%u}\n",
        (unsigned long long)target,
        (unsigned long long)rip,
        status,
        fragments,
        (unsigned long long)rcx,
        (unsigned long long)rdx,
        (unsigned long long)r8,
        (unsigned long long)r9,
        (unsigned long long)rsp,
        readiness_semaphores);
    int werr = (wrc < 0 || ferror(report)) ? (errno ? errno : EIO) : 0;
    int crc = fclose(report);
    int cerr = crc ? (errno ? errno : EIO) : 0;
    if (werr || cerr) {
        int e = werr ? werr : cerr;
        fprintf(stderr, "main-continuation.json write failed: errno=%d (%s) stage=%s path=%s\n",
                e, strerror(e), werr ? "write" : "close", path);
        fflush(stderr);
        return -1;
    }
    return 0;
}

#endif
