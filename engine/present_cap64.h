#ifndef SE64_PRESENT_CAP64_H
#define SE64_PRESENT_CAP64_H
/* pace120: absolute-grid Present frame cap (opt-in SE64_PRESENT_FPS_CAP=<fps>, 1..240).
 *
 * The existing SE64_PRESENT_MIN_INTERVAL_MS floor measures from the previous pacer WAKE, so every
 * oversleep and every slightly late frame is added to the period: the cadence drifts against the
 * display vsync (40 fps at 120 Hz should be exactly 3 vsyncs = 25 ms). This cap keeps an absolute
 * grid deadline_k = base + k * 1e9 / fps (integer, no accumulated rounding), so wake jitter never
 * accumulates. A frame late by less than one interval keeps the phase (the next one catches up,
 * at most one immediate frame - never a burst); a frame late by a whole interval or more resyncs
 * the grid to now (no debt). Pure function of (state, now): the HOST contract drives it with a
 * deterministic fake clock. The caller sleeps with clock_nanosleep(TIMER_ABSTIME) holding no lock. */
#include <stdint.h>

typedef struct {
    uint32_t fps;          /* 0 = off */
    uint64_t base_ns;      /* grid origin, 0 = not anchored */
    uint64_t k;            /* index of the last granted slot */
    uint64_t frames, resyncs, late_kept, waits;
} Se64PresentCap64;

static inline uint64_t se64_present_cap_slot64(const Se64PresentCap64 *p, uint64_t k) {
    return p->base_ns + (k / p->fps) * 1000000000u + ((k % p->fps) * 1000000000u) / p->fps;
}

/* Called once per Present (after it returned) at time now. Returns the absolute monotonic time to
 * sleep until; a value <= now means do not sleep. */
static inline uint64_t se64_present_cap_deadline64(Se64PresentCap64 *p, uint64_t now) {
    uint64_t next;
    if (!p->fps) return now;
    ++p->frames;
    if (!p->base_ns) { p->base_ns = now ? now : 1; p->k = 0; return now; }
    next = se64_present_cap_slot64(p, p->k + 1);
    if (now >= next) {
        if (now >= se64_present_cap_slot64(p, p->k + 2)) { /* missed a whole slot: resync, no debt */
            ++p->resyncs; p->base_ns = now; p->k = 0; return now;
        }
        ++p->late_kept; ++p->k; return now; /* late < 1 interval: keep the phase */
    }
    ++p->waits; ++p->k;
    if (p->k >= (uint64_t)p->fps * 3600u) { /* rebase hourly: keeps k small, the grid is unchanged */
        p->base_ns = next; p->k = 0;
    }
    return next;
}

/* Strict parse: decimal 1..240, no sign/space/leading zero. Returns 0 on success, -1 malformed. */
static inline int se64_present_cap_parse64(const char *text, uint32_t *fps) {
    uint32_t v = 0; const char *s = text;
    *fps = 0;
    if (!s || !*s) return 0;
    if (*s == '0') return -1;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || s - text >= 3) return -1;
        v = v * 10 + (uint32_t)(*s - '0');
    }
    if (v < 1 || v > 240) return -1;
    *fps = v;
    return 0;
}
#endif
