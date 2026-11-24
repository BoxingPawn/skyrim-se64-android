#ifndef SE64_PAPYRUS_PROFILE_H
#define SE64_PAPYRUS_PROFILE_H

/* Opt-in original Papyrus VM time budgets (the original [Papyrus] INI keys
 * fUpdateBudgetMS, fExtraTaskletBudgetMS, fPostLoadUpdateTimeMS).
 *
 * The original game copies Skyrim_default.ini (staged as ./source-file.bin) to
 * Documents\Skyrim.INI and parses that copy.  The generated driver pins the
 * staged file's exact SIZE, so the overlay keeps the byte length: the three keys
 * are replaced/added inside [Papyrus]; to make room, only the diagnostic keys
 * bEnableLogging/bEnableTrace/bLoadDebugInformation whose value is exactly 0
 * (their compiled default) may be dropped, and any surplus becomes CRLF blank
 * lines.  Everything else stays byte-identical.  No game bytes are embedded.
 *
 * The original is kept as source-file.default (a verified COPY made via temp file,
 * fsync, read-back compare and atomic rename -- hard links fail with EACCES on the
 * FUSE OBB path; never modified afterwards); unset or 0 restores it.  The overlay is
 * OPTIONAL: se64_papyrus_profile_apply() never asks the caller to stop the game.  A selected profile is a DISTINCT startup profile: the INI
 * bytes are part of the serialized startup prefix, so the default strict-prefix
 * SHA is not claimed for it.  Call BEFORE executing the driver. */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* Fault-injection points (the contract overrides them; production uses libc). */
#ifndef SE64_PAPYRUS_WRITE
#define SE64_PAPYRUS_WRITE write
#endif
#ifndef SE64_PAPYRUS_FSYNC
#define SE64_PAPYRUS_FSYNC fsync
#endif
#ifndef SE64_PAPYRUS_RENAMEAT
#define SE64_PAPYRUS_RENAMEAT renameat
#endif

enum { SE64_PAPYRUS_MAX_BYTES = 65536, SE64_PAPYRUS_MAX_LINES = 256 };

typedef struct { const char *p; size_t n; int droppable; } Se64PapyrusLine;

static inline int se64_papyrus_decimal(const char *s, unsigned long min, unsigned long max, char out[8])
{
    size_t n = s ? strlen(s) : 0;
    unsigned long v = 0;
    if (!n || n > 5 || (n > 1 && s[0] == '0')) return 0;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return 0;
        v = v * 10 + (unsigned long)(s[i] - '0');
    }
    if (v < min || v > max) return 0;
    memcpy(out, s, n + 1);
    return 1;
}

/* Pure transformation (unit-testable). Returns new length (== size) or -1. */
static inline long se64_papyrus_overlay(const unsigned char *in, size_t size, const char *update,
                                        const char *tasklet, const char *postload, unsigned char *out)
{
    static const char *const names[3] = { "fUpdateBudgetMS", "fExtraTaskletBudgetMS", "fPostLoadUpdateTimeMS" };
    const char *values[3] = { update, tasklet, postload };
    Se64PapyrusLine lines[SE64_PAPYRUS_MAX_LINES + 3];
    char added[3][48];
    size_t nlines = 0, start = 0, end, pos, total = 0, section_len;
    int found = 0, done[3] = { 0, 0, 0 };
    if (!in || !out || !size || size > SE64_PAPYRUS_MAX_BYTES || memchr(in, 0, size)) return -1;
    for (size_t i = 0; i < size; ++i)
        if (in[i] == '\n' && (!i || in[i - 1] != '\r')) return -1;
    for (pos = 0; pos < size;) {
        const unsigned char *nl = memchr(in + pos, '\n', size - pos);
        size_t len = nl ? (size_t)(nl - in) + 1 - pos : size - pos;
        if (len >= 11 && !strncasecmp((const char *)in + pos, "[Papyrus]\r\n", 11) && len == 11) {
            if (found) return -1;
            found = 1; start = pos + len;
        }
        pos += len;
    }
    if (!found) return -1;
    for (end = start; end < size && in[end] != '['; ) {
        const unsigned char *nl = memchr(in + end, '\n', size - end);
        if (!nl) return -1;
        end = (size_t)(nl - in) + 1;
    }
    section_len = end - start;
    for (pos = start; pos < end;) {
        const unsigned char *nl = memchr(in + pos, '\n', end - pos);
        size_t len = (size_t)(nl - in) + 1 - pos;   /* includes CRLF */
        const char *line = (const char *)in + pos;
        size_t body = len - 2;
        const char *eq = memchr(line, '=', body);
        if (nlines >= SE64_PAPYRUS_MAX_LINES) return -1;
        lines[nlines].p = line; lines[nlines].n = len; lines[nlines].droppable = 0;
        if (eq) {
            size_t klen = (size_t)(eq - line);
            while (klen && isspace((unsigned char)line[klen - 1])) --klen;
            for (int k = 0; k < 3; ++k)
                if (klen == strlen(names[k]) && !strncasecmp(line, names[k], klen)) {
                    if (done[k]) return -1;
                    done[k] = 1;
                    if (!values[k]) break;
                    if (snprintf(added[k], sizeof added[k], "%.*s=%s\r\n", (int)klen, line, values[k]) >= (int)sizeof added[k]) return -1;
                    lines[nlines].p = added[k]; lines[nlines].n = strlen(added[k]);
                }
            if ((klen == 14 && !strncasecmp(line, "bEnableLogging", 14)) ||
                (klen == 12 && !strncasecmp(line, "bEnableTrace", 12)) ||
                (klen == 21 && !strncasecmp(line, "bLoadDebugInformation", 21))) {
                const char *v = eq + 1; size_t vl = (size_t)(line + body - v);
                while (vl && isspace((unsigned char)*v)) { ++v; --vl; }
                while (vl && isspace((unsigned char)v[vl - 1])) --vl;
                lines[nlines].droppable = (vl == 1 && v[0] == '0');
            }
        }
        ++nlines; pos += len;
    }
    for (int k = 0; k < 3; ++k) {
        if (done[k] || !values[k]) continue;
        if (nlines >= SE64_PAPYRUS_MAX_LINES + 3) return -1;
        if (snprintf(added[k], sizeof added[k], "%s=%s\r\n", names[k], values[k]) >= (int)sizeof added[k]) return -1;
        lines[nlines].p = added[k]; lines[nlines].n = strlen(added[k]); lines[nlines].droppable = 0; ++nlines;
    }
    for (size_t i = 0; i < nlines; ++i) total += lines[i].n;
    for (size_t i = 0; i < nlines && total > section_len; ++i)
        if (lines[i].droppable) { total -= lines[i].n; lines[i].n = 0; }
    if (total > section_len || ((section_len - total) & 1)) return -1;
    memcpy(out, in, start);
    pos = start;
    for (size_t i = 0; i < nlines; ++i) { memcpy(out + pos, lines[i].p, lines[i].n); pos += lines[i].n; }
    for (size_t pad = section_len - total; pad; pad -= 2) { out[pos++] = '\r'; out[pos++] = '\n'; }
    if (pos != end) return -1;
    memcpy(out + end, in + end, size - end);
    return (long)size;
}

static inline int se64_papyrus_read(int dir, const char *name, unsigned char **data, size_t *size)
{
    struct stat st; size_t off = 0; unsigned char *buf;
    int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 1 || st.st_size > SE64_PAPYRUS_MAX_BYTES) { close(fd); errno = EINVAL; return -1; }
    buf = malloc((size_t)st.st_size);
    if (!buf) { close(fd); return -1; }
    while (off < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + off, (size_t)st.st_size - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { free(buf); close(fd); errno = EIO; return -1; }
        off += (size_t)n;
    }
    close(fd); *data = buf; *size = off; return 0;
}

/* Write data to <tmp> in dir (fresh, 0600), fsync, read back and compare, then atomically
 * rename to <final>.  Directory fsync is best effort (FUSE/OBB may refuse it).  On any
 * failure the temp file is removed and <final> is untouched. */
static inline int se64_papyrus_install(int dir, const char *tmp, const char *final_name,
                                       const unsigned char *data, size_t size)
{
    int out, saved; unsigned char *back = NULL; size_t back_n = 0;
    (void)unlinkat(dir, tmp, 0);
    out = openat(dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out < 0) return -1;
    for (size_t off = 0; off < size;) {
        ssize_t n = SE64_PAPYRUS_WRITE(out, data + off, size - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { if (n == 0) errno = EIO; goto fail; }
        off += (size_t)n;
    }
    if (SE64_PAPYRUS_FSYNC(out)) goto fail;
    if (close(out)) { out = -1; goto fail; }
    out = -1;
    if (se64_papyrus_read(dir, tmp, &back, &back_n) < 0) goto fail;
    if (back_n != size || memcmp(back, data, size)) { errno = EIO; goto fail; }
    free(back); back = NULL;
    if (SE64_PAPYRUS_RENAMEAT(dir, tmp, dir, final_name)) goto fail;
    (void)SE64_PAPYRUS_FSYNC(dir);   /* directory fsync: EACCES/EINVAL/EPERM tolerated */
    return 0;
fail:
    saved = errno;
    if (out >= 0) close(out);
    free(back);
    (void)unlinkat(dir, tmp, 0);
    errno = saved;
    return -1;
}

/* Returns 0 unchanged/default, 1 overlay installed, -1 on failure (nothing replaced). */
static inline int se64_papyrus_profile_setup(const char *run_dir, const char *update_ms,
                                             const char *postload_ms, size_t *bytes)
{
    char u[8], p[8];
    int dir = -1, result = -1, saved, restore;
    unsigned char *orig = NULL, *neu = NULL; size_t size = 0;
    const char *uu = NULL, *pp = NULL;
    struct stat st;
    if (bytes) *bytes = 0;
    if (!run_dir || run_dir[0] != '/') { errno = EINVAL; return -1; }
    if (update_ms && *update_ms) { if (!se64_papyrus_decimal(update_ms, 1, 1000, u)) { errno = EINVAL; return -1; } uu = u; }
    if (postload_ms && *postload_ms) { if (!se64_papyrus_decimal(postload_ms, 1, 60000, p)) { errno = EINVAL; return -1; } pp = p; }
    restore = !uu && !pp;
    dir = open(run_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) return -1;
    if (restore) {
        /* Put the pristine staged original back, if an overlay was ever installed. */
        if (fstatat(dir, "source-file.default", &st, AT_SYMLINK_NOFOLLOW)) { result = errno == ENOENT ? 0 : -1; goto done; }
        if (!S_ISREG(st.st_mode)) { errno = EINVAL; goto done; }
        if (SE64_PAPYRUS_RENAMEAT(dir, "source-file.default", dir, "source-file.bin")) goto done;
        result = 0; goto done;
    }
    /* Always derive from the pristine original, never from a previous overlay. */
    if (se64_papyrus_read(dir, "source-file.default", &orig, &size) < 0) {
        if (errno != ENOENT) goto done;
        if (se64_papyrus_read(dir, "source-file.bin", &orig, &size) < 0) goto done;
        /* Keep the pristine original as a verified copy (no hard link: EACCES on FUSE OBB). */
        if (se64_papyrus_install(dir, "source-file.default.tmp", "source-file.default", orig, size)) goto done;
    }
    neu = malloc(size);
    if (!neu) goto done;
    if (se64_papyrus_overlay(orig, size, uu, uu, pp, neu) != (long)size) { errno = EINVAL; goto done; }
    if (se64_papyrus_install(dir, "source-file.tmp", "source-file.bin", neu, size)) goto done;
    if (bytes) *bytes = size;
    result = 1;
done:
    saved = errno;
    if (dir >= 0) close(dir);
    free(orig); free(neu);
    errno = saved;
    return result;
}

/* Optional-feature wrapper: never fatal.  Returns se64_papyrus_profile_setup()'s code; on -1
 * (errno preserved) it makes a best-effort restore of the pristine file so the game starts
 * with default budgets (*restored = 1 if the restore succeeded/was unnecessary). */
static inline int se64_papyrus_profile_apply(const char *run_dir, const char *update_ms,
                                             const char *postload_ms, size_t *bytes, int *restored)
{
    int rc = se64_papyrus_profile_setup(run_dir, update_ms, postload_ms, bytes), saved = errno;
    if (restored) *restored = 1;
    if (rc < 0) {
        if (bytes) *bytes = 0;
        if (run_dir && run_dir[0] == '/' && se64_papyrus_profile_setup(run_dir, NULL, NULL, NULL) < 0 && restored) *restored = 0;
        errno = saved;
    }
    return rc;
}

#endif
