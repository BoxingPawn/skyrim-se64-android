#ifndef SE64_CAPTURE_PROFILE_H
#define SE64_CAPTURE_PROFILE_H
#include "se64_env_override.h"
#include <sys/stat.h>

/* Android has no writable /tmp. Restrict the existing opt-in bridge capture
 * to the app's own run/captures, never a path supplied in se64.env. The bridge
 * creates its per-PID/per-frame child there. No mkdir or environment change
 * occurs in the default profile. */
static inline int se64_capture_profile_setup(const char *run_root)
{
    const char *frame = getenv("SE64_D3D11_CAPTURE_FRAME");
    const char *geometry = getenv("SE64_D3D11_CAPTURE_GEOMETRY");
    char path[1024];
    struct stat st;
    if (!frame) return geometry && strcmp(geometry, "0") ? -1 : 0;
    if (!se64_env_override_valid("SE64_D3D11_CAPTURE_FRAME", frame) ||
        (geometry && !se64_env_override_valid("SE64_D3D11_CAPTURE_GEOMETRY", geometry)) ||
        !run_root || !*run_root) return -1;
    int n = snprintf(path, sizeof path, "%s/captures", run_root);
    if (n < 0 || (size_t)n >= sizeof path) return -1;
    if (mkdir(path, 0700) && errno != EEXIST) return -1;
    if (lstat(path, &st) || !S_ISDIR(st.st_mode)) return -1;
    return setenv("SE64_D3D11_CAPTURE_DIR", path, 1);
}
#endif
