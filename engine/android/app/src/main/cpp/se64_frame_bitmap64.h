/* Frame-ring -> Android bitmap upload, shared verbatim by the JNI frame reader
 * in se64_main.c (Java_com_plum_se64_Se64FrameView_nativeCopyFrame) and the HOST
 * contract check_se64_frame_bitmap64.c, so the channel order is written down and
 * tested exactly once.
 *
 * Channel contract (fixed 2026-11-14; found on the Tab S8 where the frame-shm
 * presenter showed red and blue swapped while the AHB presenter was correct):
 *
 *   ring bytes   RGBA8, R in byte 0. d3d11/frame_shm.h documents "Pixel slots
 *                are RGBA8"; the producer (Se64OffscreenSwapChain::publish_frame)
 *                staging-reads the guest DXGI_FORMAT_R8G8B8A8_UNORM backbuffer,
 *                whose Map bytes are R,G,B,A (proved on the guest bridge by
 *                d3d11/check_swapchain_guest.c:65 clear red -> {255,0,0,255},
 *                and on device by the AHB path, which blits the same backbuffer
 *                into a VK_FORMAT/AHARDWAREBUFFER_FORMAT R8G8B8A8_UNORM buffer
 *                and shows correct colours through SurfaceFlinger).
 *
 *   bitmap bytes Java Bitmap.Config.ARGB_8888 is the native
 *                ANDROID_BITMAP_FORMAT_RGBA_8888 (NDK android/bitmap.h:
 *                "Red: 8 bits, Green: 8 bits, Blue: 8 bits, Alpha: 8 bits"),
 *                i.e. R in byte 0 as well. Se64FrameView.java allocates that
 *                config and feeds the buffer to copyPixelsFromBuffer().
 *
 * Both ends are R first, so the upload keeps every byte. The historical code
 * swapped red and blue here ("Android ARGB_8888 native pixel order on ARM64 is
 * BGRA" - wrong for Java bitmaps), which is the only channel flip in the whole
 * frame-shm chain and produced the swapped device screenshots.
 *
 * Source and destination must not overlap: the reader copies between two
 * distinct buffers (the reader-owned scratch and the Java direct buffer). */
#ifndef SE64_FRAME_BITMAP64_H
#define SE64_FRAME_BITMAP64_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline void se64_frame_bitmap_rgba8888(const uint8_t *ring, uint8_t *bitmap, size_t bytes)
{
    memcpy(bitmap, ring, bytes);
}

#endif /* SE64_FRAME_BITMAP64_H */
