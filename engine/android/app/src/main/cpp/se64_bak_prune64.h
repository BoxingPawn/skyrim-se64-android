/* R21 libmainh1: prune rotated transient fixture backups.
 * se64_driver_reset_run_state() renames <files>/Documents and
 * <files>/LocalAppData to "<name>.bak-<digits>[-<digits>]" on every launch.
 * These are the strict-prefix fixture dirs only; the persistent save profile
 * lives under se64_profile_dir (android_save_profile64.h) and is never here.
 * Keep the newest SE64_BAK_KEEP64 per name, ordered by numeric suffix (not
 * mtime). Only exact-pattern entries directly inside files_dir are touched;
 * deletion never follows symlinks (openat/unlinkat, O_NOFOLLOW, and a
 * symlinked backup entry itself is only unlinked). Errors are only reported. */
#ifndef SE64_BAK_PRUNE64_H
#define SE64_BAK_PRUNE64_H
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SE64_BAK_KEEP64
#define SE64_BAK_KEEP64 3u
#endif

typedef void (*se64_bak_log64)(const char *what, const char *name, int err);

typedef struct { char name[256]; char main[32]; unsigned long long sub; int has_sub; } se64_bak_ent64;

/* "<base>.bak-<digits>[-<digits>]" -> main digits (<=31), optional sub. */
static int se64_bak_parse64(const char *name, const char *base, se64_bak_ent64 *e)
{
    size_t bl = strlen(base), n = 0;
    const char *p;
    if (strncmp(name, base, bl) != 0 || strncmp(name + bl, ".bak-", 5) != 0)
        return 0;
    p = name + bl + 5;
    while (p[n] >= '0' && p[n] <= '9') ++n;
    if (n == 0 || n >= sizeof e->main) return 0;
    memcpy(e->main, p, n); e->main[n] = 0;
    p += n; e->sub = 0; e->has_sub = 0;
    if (*p == '-') {
        size_t m = 0;
        ++p;
        while (p[m] >= '0' && p[m] <= '9') {
            if (m >= 9) return 0;
            e->sub = e->sub * 10u + (unsigned)(p[m] - '0'); ++m;
        }
        if (m == 0) return 0;
        p += m; e->has_sub = 1;
    }
    if (*p) return 0;
    if (strlen(name) >= sizeof e->name) return 0;
    strcpy(e->name, name);
    return 1;
}

static int se64_bak_cmp64(const void *a, const void *b)
{
    const se64_bak_ent64 *x = a, *y = b;
    const char *xm = x->main, *ym = y->main;
    size_t xl, yl;
    int c;
    while (*xm == '0' && xm[1]) ++xm;
    while (*ym == '0' && ym[1]) ++ym;
    xl = strlen(xm); yl = strlen(ym);
    if (xl != yl) return xl < yl ? -1 : 1;
    if ((c = strcmp(xm, ym)) != 0) return c;
    if (x->sub != y->sub) return x->sub < y->sub ? -1 : 1;
    return 0;
}

/* Recursively remove the contents of directory fd (consumed), no symlink follow. */
static int se64_bak_rm_tree64(int fd, int depth)
{
    DIR *d;
    struct dirent *de;
    int rc = 0;
    if (depth > 64) { close(fd); errno = ELOOP; return -1; }
    d = fdopendir(fd);
    if (!d) { close(fd); return -1; }
    while ((de = readdir(d)) != NULL) {
        struct stat st;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) { rc = -1; continue; }
        if (S_ISDIR(st.st_mode)) {
            int sub = openat(dirfd(d), de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub < 0 || se64_bak_rm_tree64(sub, depth + 1) != 0) rc = -1;
            if (unlinkat(dirfd(d), de->d_name, AT_REMOVEDIR) != 0) rc = -1;
        } else if (unlinkat(dirfd(d), de->d_name, 0) != 0) {
            rc = -1;
        }
    }
    closedir(d);
    return rc;
}

static void se64_bak_remove64(int root, const char *name, se64_bak_log64 log)
{
    struct stat st;
    if (fstatat(root, name, &st, AT_SYMLINK_NOFOLLOW) != 0) { if (log) log("stat", name, errno); return; }
    if (S_ISDIR(st.st_mode)) {
        int fd = openat(root, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0 || se64_bak_rm_tree64(fd, 0) != 0) { if (log) log("rmtree", name, errno); }
        if (unlinkat(root, name, AT_REMOVEDIR) != 0) { if (log) log("rmdir", name, errno); return; }
    } else if (unlinkat(root, name, 0) != 0) {
        if (log) log("unlink", name, errno);
        return;
    }
    if (log) log("pruned", name, 0);
}

/* Returns number of removed entries, -1 if files_dir could not be scanned. */
static int se64_bak_prune64(const char *files_dir, const char *base, unsigned keep, se64_bak_log64 log)
{
    se64_bak_ent64 *v = NULL, *nv;
    size_t n = 0, cap = 0, i;
    int root, removed = 0;
    DIR *d;
    struct dirent *de;
    root = open(files_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (root < 0) { if (log) log("open", files_dir, errno); return -1; }
    d = fdopendir(dup(root));
    if (!d) { if (log) log("opendir", files_dir, errno); close(root); return -1; }
    while ((de = readdir(d)) != NULL) {
        se64_bak_ent64 e;
        if (!se64_bak_parse64(de->d_name, base, &e)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            nv = realloc(v, cap * sizeof *v);
            if (!nv) { if (log) log("realloc", base, ENOMEM); n = 0; break; }
            v = nv;
        }
        v[n++] = e;
    }
    closedir(d);
    if (n > keep) {
        qsort(v, n, sizeof *v, se64_bak_cmp64);
        for (i = 0; i + keep < n; ++i) { se64_bak_remove64(root, v[i].name, log); ++removed; }
    }
    free(v);
    close(root);
    return removed;
}
#endif
