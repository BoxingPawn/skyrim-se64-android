#ifndef SE64_PREFS_WINDOW_PROFILE64_H
#define SE64_PREFS_WINDOW_PROFILE64_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Opt-in internal render resolution override (SE64_RENDER_RES=<W>x<H>, e.g.
 * 1536x864 or 1440x810 for FSR1 upscaling). Strict decimal WxH, no leading
 * zeros, bounds 320..3840 x 200..2160. Unset/empty preserves the exact
 * SE64_PREFS_PROFILE table unchanged; malformed value fails closed (0). */
static inline int se_prefs_parse_res64(const char *text, int *width, int *height)
{
    unsigned long w = 0, h = 0;
    const char *p = text;
    if (!p || !*p || !width || !height) return 0;
    if (*p < '1' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        w = w * 10u + (unsigned long)(*p++ - '0');
        if (w > 3840u) return 0;
    }
    if (*p++ != 'x' || *p < '1' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        h = h * 10u + (unsigned long)(*p++ - '0');
        if (h > 2160u) return 0;
    }
    if (*p || w < 320u || h < 200u) return 0;
    *width = (int)w;
    *height = (int)h;
    return 1;
}

/* Dimensions of the one declared headless client surface. The native shell
 * owns fullscreen/borderless presentation; these are internal render sizes.
 * Invalid selectors and null outputs leave the caller's values unchanged. */
static inline int se_prefs_window_size64(const char *profile, int *width, int *height)
{
    int w, h;
    const char *res;
    if (!width || !height) return 0;
    res = getenv("SE64_RENDER_RES");
    if (res && *res) return se_prefs_parse_res64(res, width, height);
    if (!profile || !*profile || !strcmp(profile, "default")) { w = 1920; h = 1080; }
    else if (!strcmp(profile, "low-1280x800")) { w = 1280; h = 800; }
    else if (!strcmp(profile, "low-1600x1000")) { w = 1600; h = 1000; }
    else return 0;
    *width = w; *height = h;
    return 1;
}

static inline int se_prefs_window_matches64(const char *profile, int64_t width, int64_t height)
{
    int w, h;
    return se_prefs_window_size64(profile, &w, &h) && width == w && height == h;
}
#endif
