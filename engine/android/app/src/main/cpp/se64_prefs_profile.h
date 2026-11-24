#ifndef SE64_PREFS_PROFILE_H
#define SE64_PREFS_PROFILE_H

/* Copy an explicitly selected, privately generated preferences file into the
 * fresh run's Documents tree. No game settings are embedded in the shell.
 * Call AFTER preserving/resetting Documents, BEFORE executing the driver.
 * The selected profile changes early guest initialization: it is a distinct
 * prefix profile, never evidence for the default prefix SHA. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static inline int se64_prefs_profile_valid(const char *name)
{
    return name && (!strcmp(name, "default") ||
                    !strcmp(name, "low-1280x800") ||
                    !strcmp(name, "low-1600x1000"));
}

static inline int se64_prefs_child_dir(int parent, const char *name, int create)
{
    if (create && mkdirat(parent, name, 0700) && errno != EEXIST) return -1;
    return openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

/* Returns 0 for unchanged default, 1 for installed profile, -1 on failure.
 * Existing destination files are never overwritten. All child path components
 * are opened relative to directory descriptors and reject symlinks. */
static inline int se64_prefs_profile_setup(const char *root, const char *name,
                                           size_t *installed_bytes)
{
    int base = -1, dir = -1, next = -1, input = -1, output = -1;
    int result = -1, saved, created = 0;
    struct stat st;
    unsigned char *data = NULL;
    size_t size = 0, offset;
    if (installed_bytes) *installed_bytes = 0;
    if (!name || !*name || !strcmp(name, "default")) return 0;
    if (!se64_prefs_profile_valid(name) || !root || root[0] != '/') {
        errno = EINVAL; return -1;
    }
    base = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (base < 0) goto done;
    dir = se64_prefs_child_dir(base, "profiles", 0);
    if (dir < 0) goto done;
    next = se64_prefs_child_dir(dir, name, 0);
    if (next < 0) goto done;
    close(dir); dir = next; next = -1;
    input = openat(dir, "SkyrimPrefs.ini", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (input < 0) goto done;
    if (fstat(input, &st)) goto done;
    if (!S_ISREG(st.st_mode) || st.st_size < 1 || st.st_size > 65536) {
        errno = EINVAL; goto done;
    }
    size = (size_t)st.st_size;
    data = malloc(size);
    if (!data) goto done;
    for (offset = 0; offset < size;) {
        ssize_t n = read(input, data + offset, size - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { errno = EIO; goto done; }
        offset += (size_t)n;
    }
    {
        unsigned char extra;
        ssize_t n;
        do { n = read(input, &extra, 1); } while (n < 0 && errno == EINTR);
        if (n != 0 || memchr(data, 0, size)) { errno = EINVAL; goto done; }
    }
    close(dir); dir = -1;
    /* Documents must already be fresh. Never create or replace its root. */
    dir = se64_prefs_child_dir(base, "Documents", 0);
    if (dir < 0) goto done;
    next = se64_prefs_child_dir(dir, "My Games", 1);
    if (next < 0) goto done;
    close(dir); dir = next; next = -1;
    next = se64_prefs_child_dir(dir, "Skyrim Special Edition GOG", 1);
    if (next < 0) goto done;
    close(dir); dir = next; next = -1;
    output = openat(dir, "SkyrimPrefs.ini",
                    O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (output < 0) goto done;
    created = 1;
    for (offset = 0; offset < size;) {
        ssize_t n = write(output, data + offset, size - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { errno = EIO; goto done; }
        offset += (size_t)n;
    }
    if (close(output)) { output = -1; goto done; }
    output = -1;
    if (installed_bytes) *installed_bytes = size;
    result = 1;
done:
    saved = errno;
    if (output >= 0) close(output);
    if (created && result < 0) unlinkat(dir, "SkyrimPrefs.ini", 0);
    if (next >= 0) close(next);
    if (dir >= 0) close(dir);
    if (input >= 0) close(input);
    if (base >= 0) close(base);
    free(data);
    errno = saved;
    return result;
}

#endif
