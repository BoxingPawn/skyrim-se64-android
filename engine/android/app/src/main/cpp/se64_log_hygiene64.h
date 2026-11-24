#ifndef SE64_LOG_HYGIENE64_H
#define SE64_LOG_HYGIENE64_H

/* Bounded log/storage hygiene for persistent Android run directories:
 * 1. Startup rotation for append-only diagnostic logs (diagnostics/run.log,
 *    logs/driver-exit.txt) to a single .prev backup so crash backtraces and
 *    recent exit records survive while total disk footprint stays bounded.
 * 2. Hard per-session byte cap on logs/driver.log so a runaway stderr/log
 *    storm cannot fill /storage/emulated/0 FUSE OBB storage, while keeping
 *    pipe draining and the 200-line in-memory tail ring alive.
 * Never follows symlinks (lstat + O_NOFOLLOW). Pure C11, HOST-testable. */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SE64_LOG_WRITE64
#define SE64_LOG_WRITE64 write
#endif

#define SE64_DIAG_RUN_LOG_MAX_BYTES  (1024ULL * 1024ULL)       /* 1 MiB (+ .prev <= 2 MiB) */
#define SE64_EXIT_RECORD_MAX_BYTES   (256ULL * 1024ULL)        /* 256 KiB (+ .prev <= 512 KiB) */
#define SE64_DRIVER_LOG_MAX_BYTES    (64ULL * 1024ULL * 1024ULL) /* 64 MiB per session */

/* If `path` is a regular file (never following symlinks) of size >= max_bytes,
 * rename it to `<path>.prev` (refusing if `<path>.prev` is a directory).
 * Returns 1 if rotated, 0 if no rotation needed, -1 on error (errno set). */
static inline int se64_log_rotate_if_large64(const char *path, unsigned long long max_bytes)
{
    struct stat st, prev_st;
    char prev[1024];
    int n;
    if (!path || !*path || !max_bytes) { errno = EINVAL; return -1; }
    if (lstat(path, &st) != 0)
        return errno == ENOENT ? 0 : -1;
    if (!S_ISREG(st.st_mode))
        return 0;
    if (st.st_size < 0 || (unsigned long long)st.st_size < max_bytes)
        return 0;
    n = snprintf(prev, sizeof prev, "%s.prev", path);
    if (n < 0 || (size_t)n >= sizeof prev) { errno = ENAMETOOLONG; return -1; }
    if (lstat(prev, &prev_st) == 0 && S_ISDIR(prev_st.st_mode)) {
        errno = EISDIR;
        return -1;
    }
    if (rename(path, prev) != 0)
        return -1;
    return 1;
}

static inline int se64_log_write_all64(int fd, const char *buf, size_t len)
{
    size_t at = 0;
    while (at < len) {
        ssize_t n = SE64_LOG_WRITE64(fd, buf + at, len - at);
        if (n > 0) {
            at += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            if (n == 0) errno = EIO;
            return -1;
        }
    }
    return 0;
}

/* Bounded write of driver stdout/stderr pipe bytes to *log_fd.
 * - Returns 0 when data was written normally (or *log_fd < 0 / size == 0).
 * - Returns 1 (and sets *hit_cap = 1) when max_bytes is reached: writes the
 *   remaining prefix up to max_bytes plus a short cap notice, then closes
 *   *log_fd and sets it to -1 so future calls are no-ops while pipe draining
 *   continues.
 * - Returns -1 on I/O error (closes *log_fd, preserves errno). */
static inline int se64_driver_log_write_capped64(int *log_fd,
                                                 unsigned long long *written_bytes,
                                                 unsigned long long max_bytes,
                                                 const char *data, size_t size,
                                                 int *hit_cap)
{
    static const char notice[] =
        "\n[se64] driver.log reached size cap; further file output omitted (last 200 lines kept in memory/logcat)\n";
    unsigned long long rem;
    size_t to_write;
    int saved;
    if (hit_cap) *hit_cap = 0;
    if (!log_fd || !written_bytes) { errno = EINVAL; return -1; }
    if (*log_fd < 0 || !data || size == 0) return 0;
    if (max_bytes == 0 || *written_bytes >= max_bytes) {
        (void)close(*log_fd);
        *log_fd = -1;
        if (hit_cap) *hit_cap = 1;
        return 1;
    }
    rem = max_bytes - *written_bytes;
    to_write = (unsigned long long)size <= rem ? size : (size_t)rem;
    if (se64_log_write_all64(*log_fd, data, to_write) != 0) {
        saved = errno;
        (void)close(*log_fd);
        *log_fd = -1;
        errno = saved;
        return -1;
    }
    *written_bytes += (unsigned long long)to_write;
    if ((unsigned long long)size > rem) {
        (void)se64_log_write_all64(*log_fd, notice, sizeof notice - 1);
        (void)close(*log_fd);
        *log_fd = -1;
        if (hit_cap) *hit_cap = 1;
        return 1;
    }
    return 0;
}

#endif
