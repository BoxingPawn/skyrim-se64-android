#include "se64_present_row.h"

/* Deterministic moving gradient, RGBA8888 little-endian (a<<24|b<<16|g<<8|r).
 * Left-to-right red ramp per row, green marches with the frame, blue constant:
 * makes stride/pitch bugs and stale buffers immediately visible. The HOST
 * check re-derives every channel independently. */
void se64_sw_fill_row(unsigned *dst, int width, unsigned frame)
{
    unsigned denom;
    int x;
    if (!dst || width <= 0)
        return;
    denom = width > 1 ? (unsigned)(width - 1) : 1u;
    for (x = 0; x < width; ++x) {
        unsigned r = (unsigned)x * 255u / denom;
        unsigned g = (frame * 3u) & 255u;
        unsigned b = 0x80u;
        dst[x] = 0xff000000u | (b << 16) | (g << 8) | r;
    }
}
