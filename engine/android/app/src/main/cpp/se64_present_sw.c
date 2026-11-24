#include "se64_present_sw.h"
#include "se64_present_row.h"
#include "se64_diagnostics.h"

#include <android/log.h>
#include <android/native_window.h>

#include <stddef.h>

#define LOGI(...) ((void)__android_log_print(ANDROID_LOG_INFO, "se64-present-sw", __VA_ARGS__))
#define LOGE(...) ((void)__android_log_print(ANDROID_LOG_ERROR, "se64-present-sw", __VA_ARGS__))

int se64_sw_present_frame(void *window_raw, unsigned frame)
{
    ANativeWindow *window = (ANativeWindow *)window_raw;
    ANativeWindow_Buffer buffer;
    ARect bounds;
    int32_t width, height;
    int y, rc;

    if (!window)
        return 0;
    ANativeWindow_acquire(window);
    width = ANativeWindow_getWidth(window);
    height = ANativeWindow_getHeight(window);
    if (width <= 0 || height <= 0) {
        LOGE("bad window size %ldx%ld", (long)width, (long)height);
        ANativeWindow_release(window);
        return 0;
    }
    rc = ANativeWindow_setBuffersGeometry(window, width, height, WINDOW_FORMAT_RGBA_8888);
    if (rc != 0) {
        LOGE("setBuffersGeometry rc=%d", rc);
        ANativeWindow_release(window);
        return 0;
    }
    rc = ANativeWindow_lock(window, &buffer, &bounds);
    if (rc != 0) {
        LOGE("lock rc=%d", rc);
        ANativeWindow_release(window);
        return 0;
    }
    if (buffer.format == WINDOW_FORMAT_RGBX_8888 || buffer.format == WINDOW_FORMAT_RGBA_8888) {
        unsigned *bits = (unsigned *)buffer.bits;
        /* buffer.stride is in pixels; fill the logical width only. */
        for (y = 0; y < buffer.height; ++y)
            se64_sw_fill_row(bits + (size_t)y * (size_t)buffer.stride, buffer.width, frame + (unsigned)y);
        se64_diag_presented();
        se64_diag_capture_rgba(buffer.bits, (unsigned)buffer.width, (unsigned)buffer.height,
                               (size_t)buffer.stride * 4u);
    } else {
        LOGE("unexpected format %d after setBuffersGeometry", buffer.format);
    }
    ANativeWindow_unlockAndPost(window);
    ANativeWindow_release(window);
    return 1;
}
