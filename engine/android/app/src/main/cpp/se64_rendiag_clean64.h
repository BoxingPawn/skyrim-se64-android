/* R21 rdclean1: remove leftover diagnostic frame-capture trees at app start.
 * The bridge frame capture (armed by <run>/se64.rendiag) writes
 * <run>/rendiag-<digits>-<digits>/ trees that can grow to tens of GB; on
 * Android 15 only the app process can delete them. If <run>/se64.rendiag is
 * absent, every DIRECTORY directly inside <run> whose name is exactly
 * rendiag-<digits>-<digits> is removed recursively. Never follows symlinks
 * (fstatat AT_SYMLINK_NOFOLLOW, openat O_NOFOLLOW; links are only unlinked),
 * never touches other entries (non-matching names, regular files, symlinks
 * named like a capture dir). Errors are only counted/reported. */
#ifndef SE64_RENDIAG_CLEAN64_H
#define SE64_RENDIAG_CLEAN64_H
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { unsigned dirs, files, errors; unsigned long long bytes; int skipped_armed; } se64_rdclean_stats64;

/* exactly "rendiag-" digits+ "-" digits+ */
static int se64_rdclean_match64(const char *n)
{
    size_t a = 0, b = 0;
    if (strncmp(n, "rendiag-", 8) != 0) return 0;
    n += 8;
    while (n[a] >= '0' && n[a] <= '9') ++a;
    if (a == 0 || n[a] != '-') return 0;
    n += a + 1;
    while (n[b] >= '0' && n[b] <= '9') ++b;
    return b != 0 && n[b] == 0;
}

static int se64_rdclean_tree64(int fd, int depth, se64_rdclean_stats64 *s)
{
    DIR *d;
    struct dirent *de;
    int rc = 0;
    if (depth > 64) { close(fd); return -1; }
    d = fdopendir(fd);
    if (!d) { close(fd); return -1; }
    while ((de = readdir(d)) != NULL) {
        struct stat st;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) { rc = -1; continue; }
        if (S_ISDIR(st.st_mode)) {
            int sub = openat(dirfd(d), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub < 0 || se64_rdclean_tree64(sub, depth + 1, s) != 0) rc = -1;
            if (unlinkat(dirfd(d), de->d_name, AT_REMOVEDIR) != 0) rc = -1; else ++s->dirs;
        } else if (unlinkat(dirfd(d), de->d_name, 0) != 0) {
            rc = -1;
        } else {
            ++s->files; s->bytes += (unsigned long long)st.st_size;
        }
    }
    closedir(d);
    return rc;
}

/* Returns 0, or -1 if run_dir could not be scanned. warn(name, err) for errors. */
static int se64_rendiag_clean64(const char *run_dir, se64_rdclean_stats64 *s,
                                void (*warn)(const char *name, int err))
{
    struct stat st;
    struct dirent *de;
    DIR *d;
    int root;
    memset(s, 0, sizeof *s);
    root = open(run_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (root < 0) { if (warn) warn(run_dir, errno); return -1; }
    if (fstatat(root, "se64.rendiag", &st, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT) {
        s->skipped_armed = 1; close(root); return 0;
    }
    d = fdopendir(dup(root));
    if (!d) { if (warn) warn(run_dir, errno); close(root); return -1; }
    while ((de = readdir(d)) != NULL) {
        int fd;
        if (!se64_rdclean_match64(de->d_name)) continue;
        if (fstatat(root, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode)) continue;
        fd = openat(root, de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0 || se64_rdclean_tree64(fd, 0, s) != 0) { ++s->errors; if (warn) warn(de->d_name, errno); }
        if (unlinkat(root, de->d_name, AT_REMOVEDIR) != 0) { ++s->errors; if (warn) warn(de->d_name, errno); }
        else ++s->dirs;
    }
    closedir(d);
    close(root);
    return 0;
}
#endif
