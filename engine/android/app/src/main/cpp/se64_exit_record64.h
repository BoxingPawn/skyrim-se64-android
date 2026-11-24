#pragma once

/* Driver exit decoding + bounded record line for unattended device runs.
 *
 * Pure C, no Android/SDL dependency. Kinds are a stable cross-language enum:
 * the Java mirror is com.plum.se64.Se64DriverExit (UNKNOWN=0, NORMAL=1,
 * SIGNAL=2, STOP=3). Semantics pinned by the independent HOST contract
 * android/host-check/check_se64_exit_record64.c (real fork/waitpid statuses
 * plus constructed Linux status words) and by the ARM64 NDK compile check.
 *
 * The record line format (no trailing newline, one line, keys never change):
 *   time=<epoch_s> kind=<exit|signal|stop|unknown> code=<n|-1> signal=<n|-1>
 *   core=<0|1> pid=<n> runtime_ms=<n> last_frame=<n> reason=<token>
 * `reason` is a fixed internal token without spaces (driver-self-exit,
 * app-quit-kill, ...); callers must never pass free-form text. */

#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>
#include <sys/wait.h>

#ifndef WCOREDUMP
#define WCOREDUMP(status) ((status) & 0x80) /* Linux wait status core flag */
#endif

enum {
    SE64_EXIT_UNKNOWN = 0,
    SE64_EXIT_NORMAL  = 1,
    SE64_EXIT_SIGNAL  = 2,
    SE64_EXIT_STOP    = 3,
};

/* Decodes a raw waitpid status word. Returns one of the SE64_EXIT_* kinds and
 * fills buf with a bounded human description, e.g. "exit code 42",
 * "killed by signal 11 (core dumped)", "stopped by signal 19",
 * "undecodable wait status 0x2f". Writes at most cap bytes including NUL.
 * Returns SE64_EXIT_UNKNOWN for a null/too-small buffer. */
static inline int se64_exit_describe(int status, char *buf, size_t cap)
{
    int n;
    if (!buf || cap == 0) return SE64_EXIT_UNKNOWN;
    if (WIFEXITED(status)) {
        n = snprintf(buf, cap, "exit code %d", WEXITSTATUS(status));
        return n < 0 || (size_t)n >= cap ? SE64_EXIT_UNKNOWN : SE64_EXIT_NORMAL;
    }
    if (WIFSIGNALED(status)) {
        n = snprintf(buf, cap, "killed by signal %d%s", WTERMSIG(status),
                     WCOREDUMP(status) ? " (core dumped)" : "");
        return n < 0 || (size_t)n >= cap ? SE64_EXIT_UNKNOWN : SE64_EXIT_SIGNAL;
    }
    if (WIFSTOPPED(status)) {
        n = snprintf(buf, cap, "stopped by signal %d", WSTOPSIG(status));
        return n < 0 || (size_t)n >= cap ? SE64_EXIT_UNKNOWN : SE64_EXIT_STOP;
    }
    n = snprintf(buf, cap, "undecodable wait status 0x%x", (unsigned)status);
    return n < 0 || (size_t)n >= cap ? SE64_EXIT_UNKNOWN : SE64_EXIT_UNKNOWN;
}

/* Builds one bounded key=value record line (no trailing newline).
 * Returns the number of bytes written excluding NUL, or -1 when cap is too
 * small / the output would truncate. cap >= 192 is always sufficient for
 * 64-bit values. */
static inline int se64_exit_record_line(char *buf, size_t cap, long long epoch_s,
                                         pid_t pid, int status,
                                         long long runtime_ms,
                                         unsigned long long last_frame,
                                         const char *reason)
{
    const char *kind;
    int code = -1, sig = -1, core = 0;
    int n;
    if (!buf || cap == 0 || !reason) return -1;
    if (WIFEXITED(status)) {
        kind = "exit";
        code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        kind = "signal";
        sig = WTERMSIG(status);
        core = WCOREDUMP(status) ? 1 : 0;
    } else if (WIFSTOPPED(status)) {
        kind = "stop";
        sig = WSTOPSIG(status);
    } else {
        kind = "unknown";
    }
    n = snprintf(buf, cap,
                "time=%lld kind=%s code=%d signal=%d core=%d pid=%ld "
                "runtime_ms=%lld last_frame=%llu reason=%s",
                epoch_s, kind, code, sig, core, (long)pid,
                runtime_ms, last_frame, reason);
    return n < 0 || (size_t)n >= cap ? -1 : n;
}
