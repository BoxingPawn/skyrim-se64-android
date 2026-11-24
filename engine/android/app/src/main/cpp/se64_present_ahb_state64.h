/* SE64_PRESENT_AHB app-side display state machine (R21 present3).
 *
 * Plain C99, no Android/SDL/libpthread includes: the libmain presenter
 * (se64_present_ahb.cpp) drives it under its mutex and performs the returned
 * ACTIONS through the NDK; the HOST contract test (check_present3_state64.c)
 * drives the same header with a recording executor. That is what makes the
 * "window absent at presenter start -> attach later -> surface lost ->
 * re-attach" sequence testable without a device.
 *
 * Why a state machine: present2 acquired the ANativeWindow exactly once at
 * SDL_main and a NULL there disabled the AHB path for the whole run (arm P2:
 * "no ANativeWindow; driver stays on frame-shm", zero driver-side AHB lines).
 * The window identity is only a pointer: SDL publishes info.android.window =
 * data->native_window, which is NULL before the first surfaceCreated and after
 * every onNativeSurfaceDestroyed, so the presenter must be able to (re)attach
 * at any time and must fall back to MODE(0) whenever it has no surface control.
 *
 * Invariant maintained here: a driver MODE(1) is only ever published while a
 * surface control exists, and MODE(0) is published whenever one stops
 * existing. The driver then keeps the guest on the frame-shm bridge path
 * (want_shm) and skips the GPU blit entirely (it is not armed until CONFIG),
 * so a missing window degrades to today's image instead of a black screen.
 */
#ifndef SE64_PRESENT_AHB_STATE64_H
#define SE64_PRESENT_AHB_STATE64_H

#include <stdint.h>

/* events for se64_ahb_state_event(); the driver HELLO has its own entry point
 * because it carries (width,height) instead of a window pointer. */
#define SE64_AHB_EV_START 1     /* presenter about to run; window may be NULL */
#define SE64_AHB_EV_WINDOW 2    /* observed window identity (NULL = none/gone) */
#define SE64_AHB_EV_BACKGROUND 3 /* app invisible: the surface is about to die */
#define SE64_AHB_EV_READY 5     /* driver READY: AHBs imported, frames may flow */
#define SE64_AHB_EV_BYE 6       /* driver disarmed / socket dead */
#define SE64_AHB_EV_STOP 7      /* app shutdown */

/* actions: bitmask, performed by the caller in bit order */
#define SE64_AHB_AC_START_THREAD 1u
#define SE64_AHB_AC_RELEASE_WIN 2u  /* release st->release_win */
#define SE64_AHB_AC_ACQUIRE_WIN 4u  /* acquire st->acquire_win */
#define SE64_AHB_AC_DESTROY_CTRL 8u /* drop the ASurfaceControl (parent gone/inactive) */
#define SE64_AHB_AC_CREATE_CTRL 16u /* create it on st->window; report back */
#define SE64_AHB_AC_MODE0 32u       /* driver: display consumer inactive (shm) */
#define SE64_AHB_AC_MODE1 64u       /* driver: display consumer active (AHB) */
#define SE64_AHB_AC_ALLOC 128u      /* allocate the AHBs at frame_w x frame_h */
#define SE64_AHB_AC_CONFIG 256u     /* send CONFIG + the AHB handles */

typedef struct {
    /* inputs / ownership facts (presenter keeps them true) */
    int prepared;   /* socketpair exists + SE64_PRESENT_AHB_FD exported */
    int started;    /* presenter thread running */
    void *window;   /* ANativeWindow we hold a reference on (NULL = none) */
    int control;    /* ASurfaceControl exists => frames may be shown */
    int alloc;      /* app AHardwareBuffers allocated */
    uint32_t frame_w, frame_h;
    int config_sent; /* CONFIG + handles handed to the driver */
    int ready;      /* driver READY received */
    int driver_gone; /* BYE / socket dead: never message the driver again */
    int mode_published; /* last MODE handed to the driver: -1 none, 0 shm, 1 AHB */
    /* action parameters (valid only for the returned mask) */
    void *release_win, *acquire_win;
    /* diagnostics */
    unsigned attaches, detaches, mode_flips, create_failures;
} Se64AhbAppState;

static inline void se64_ahb_state_init(Se64AhbAppState *st, int prepared)
{
    st->prepared = prepared;
    st->started = 0;
    st->window = 0;
    st->control = 0;
    st->alloc = 0;
    st->frame_w = st->frame_h = 0;
    st->config_sent = 0;
    st->ready = 0;
    st->driver_gone = 0;
    st->mode_published = -1;
    st->release_win = st->acquire_win = 0;
    st->attaches = st->detaches = st->mode_flips = st->create_failures = 0;
}

static inline unsigned se64_ahb_state_mode(Se64AhbAppState *st, unsigned mask, int active)
{
    /* publish only changes: a repeated MODE (e.g. a control that keeps failing
     * to create while the window poll retries) must not spam the driver log */
    if ((int)(active ? 1 : 0) == st->mode_published) return mask;
    st->mode_published = active ? 1 : 0;
    ++st->mode_flips;
    return mask | (active ? SE64_AHB_AC_MODE1 : SE64_AHB_AC_MODE0);
}

/* WINDOW/START core: manage the window reference and (re)build the control. */
static inline unsigned se64_ahb_state_window(Se64AhbAppState *st, void *window)
{
    unsigned a = 0;
    if (window && window == st->window) {
        /* same surface: only (re)try the control if we do not have one */
        if (!st->control && !st->driver_gone && st->prepared) a |= SE64_AHB_AC_CREATE_CTRL;
        return a;
    }
    if (!window) {
        if (st->window) {
            st->release_win = st->window;
            st->window = 0;
            a |= SE64_AHB_AC_RELEASE_WIN;
        }
        if (st->control) {
            st->control = 0;
            ++st->detaches;
            a |= SE64_AHB_AC_DESTROY_CTRL;
            a = se64_ahb_state_mode(st, a, 0); /* never present into a dead surface */
        }
        return a;
    }
    if (st->window) {
        st->release_win = st->window;
        a |= SE64_AHB_AC_RELEASE_WIN;
    }
    st->window = window;
    st->acquire_win = window;
    a |= SE64_AHB_AC_ACQUIRE_WIN;
    if (st->control) { /* the old control's parent surface is gone */
        st->control = 0;
        ++st->detaches;
        a |= SE64_AHB_AC_DESTROY_CTRL;
    }
    if (!st->driver_gone && st->prepared) a |= SE64_AHB_AC_CREATE_CTRL;
    return a;
}

static inline unsigned se64_ahb_state_event(Se64AhbAppState *st, int ev, void *window)
{
    unsigned a = 0;
    switch (ev) {
    case SE64_AHB_EV_START:
        if (!st->prepared) return 0;
        if (!st->started) {
            st->started = 1;
            a = SE64_AHB_AC_START_THREAD;
        }
        return a | se64_ahb_state_window(st, window);
    case SE64_AHB_EV_WINDOW:
        if (!st->prepared || !st->started) return 0;
        return se64_ahb_state_window(st, window);
    case SE64_AHB_EV_BACKGROUND:
        if (!st->control) return 0;
        st->control = 0;
        ++st->detaches;
        a |= SE64_AHB_AC_DESTROY_CTRL;
        return se64_ahb_state_mode(st, a, 0); /* drop the layer before the surface dies */
    case SE64_AHB_EV_READY:
        if (!st->started || st->driver_gone) return 0;
        st->ready = 1;
        return se64_ahb_state_mode(st, a, st->control ? 1 : 0);
    case SE64_AHB_EV_BYE:
        st->ready = 0;
        st->config_sent = 0;
        st->driver_gone = 1;
        if (st->control) {
            st->control = 0;
            ++st->detaches;
            a |= SE64_AHB_AC_DESTROY_CTRL;
        }
        return a; /* no MODE0: the socket is gone */
    case SE64_AHB_EV_STOP:
        if (st->control) {
            st->control = 0;
            ++st->detaches;
            a |= SE64_AHB_AC_DESTROY_CTRL;
        }
        if (st->window) {
            st->release_win = st->window;
            st->window = 0;
            a |= SE64_AHB_AC_RELEASE_WIN;
        }
        st->started = 0;
        return a;
    default:
        return 0;
    }
}

/* Driver HELLO(w,h): records the buffer size and asks for the AHB allocation.
 * The caller allocates and reports back through se64_ahb_state_alloc_result();
 * CONFIG is deferred until a control exists so the driver stays unarmed (no
 * GPU blit, shm frames keep flowing) while the app has nothing to display on. */
static inline unsigned se64_ahb_state_hello(Se64AhbAppState *st, uint32_t w, uint32_t h)
{
    if (!st->started || st->driver_gone) return 0;
    if (st->alloc) return 0; /* the size is fixed after the first HELLO */
    st->frame_w = w;
    st->frame_h = h;
    return SE64_AHB_AC_ALLOC;
}

/* Allocation outcome (also the size bookkeeping on failure). */
static inline unsigned se64_ahb_state_alloc_result(Se64AhbAppState *st, int ok)
{
    unsigned a = 0;
    if (ok) {
        st->alloc = 1;
        if (st->control && !st->config_sent) {
            st->config_sent = 1;
            a |= SE64_AHB_AC_CONFIG;
        } else if (!st->control) {
            /* nothing to show on yet: keep the guest on frame-shm (the driver
             * turns its shm path off at arm time until a MODE arrives) */
            a = se64_ahb_state_mode(st, a, 0);
        }
        return a;
    }
    st->frame_w = st->frame_h = 0;
    return se64_ahb_state_mode(st, a, 0);
}

/* Report the outcome of AC_CREATE_CTRL; on success this is the moment the AHB
 * display can start (CONFIG if the buffers arrived first, MODE(1) if the
 * driver is already configured). */
static inline unsigned se64_ahb_state_control_result(Se64AhbAppState *st, int ok)
{
    unsigned a = 0;
    if (ok) {
        st->control = 1;
        ++st->attaches;
        if (st->alloc && !st->config_sent) {
            st->config_sent = 1;
            a |= SE64_AHB_AC_CONFIG;
        }
        if (st->ready) a = se64_ahb_state_mode(st, a, 1);
        return a;
    }
    ++st->create_failures;
    return se64_ahb_state_mode(st, a, 0);
}

/* prerot1 (SE64_PRESENT_AHB_PREROT): pure decisions, HOST-tested in
 * check_present_ahb_prerot64.c.
 *
 * Request from the env value: NULL/"0"/other = off, "1" = auto (window
 * transform hint), "90"/"270" = forced content rotation. */
#define SE64_AHB_PREROT_OFF 0
#define SE64_AHB_PREROT_AUTO 1
static inline int se64_ahb_prerot_request(const char *v)
{
    if (!v) return SE64_AHB_PREROT_OFF;
    if (v[0] == '1' && v[1] == 0) return SE64_AHB_PREROT_AUTO;
    if (v[0] == '9' && v[1] == '0' && v[2] == 0) return 90;
    if (v[0] == '2' && v[1] == '7' && v[2] == '0' && v[3] == 0) return 270;
    return SE64_AHB_PREROT_OFF;
}

/* NATIVE_WINDOW_TRANSFORM_* / ANATIVEWINDOW_TRANSFORM_* values */
#define SE64_AHB_XFORM_ROT_90 4
#define SE64_AHB_XFORM_ROT_180 3
#define SE64_AHB_XFORM_ROT_270 7

/* Android android.view.Surface.ROTATION_* values (-1 = unknown). */
#define SE64_DISPLAY_ROT_UNKNOWN (-1)
#define SE64_DISPLAY_ROT_0 0
#define SE64_DISPLAY_ROT_90 1
#define SE64_DISPLAY_ROT_180 2
#define SE64_DISPLAY_ROT_270 3

/* Convert Android Display.getRotation() (Surface.ROTATION_*) into the matching
 * ANativeWindow transform hint (display projection from logical to panel
 * orientation). Returns -1 when unknown/invalid. */
static inline int se64_ahb_display_rot_to_hint(int display_rot)
{
    if (display_rot == SE64_DISPLAY_ROT_0) return 0;
    if (display_rot == SE64_DISPLAY_ROT_90) return SE64_AHB_XFORM_ROT_90;
    if (display_rot == SE64_DISPLAY_ROT_180) return SE64_AHB_XFORM_ROT_180;
    if (display_rot == SE64_DISPLAY_ROT_270) return SE64_AHB_XFORM_ROT_270;
    return -1;
}

/* Content rotation (clockwise degrees) for a request, observed window transform
 * hint (-1 = unknown/unavailable on BLAST), and fallback Android display
 * rotation (Surface.ROTATION_*, -1 = unknown). Explicit 90/270/0 ALWAYS take
 * precedence; for AUTO (1), a valid non-negative BLAST hint wins and a negative
 * hint falls back to display_rot (ROTATION_90 -> 90, ROTATION_270 -> 270,
 * ROTATION_0/180 -> 0). Only 90/270 are supported (portrait panel, landscape
 * game); everything else keeps the unrotated path. */
static inline uint32_t se64_ahb_prerot_choose_with_display(int request, int hint, int display_rot)
{
    int eff_hint;
    if (request == 90 || request == 270) return (uint32_t)request;
    if (request != SE64_AHB_PREROT_AUTO) return 0;
    eff_hint = hint >= 0 ? hint : se64_ahb_display_rot_to_hint(display_rot);
    if (eff_hint == SE64_AHB_XFORM_ROT_90) return 90;
    if (eff_hint == SE64_AHB_XFORM_ROT_270) return 270;
    return 0;
}

/* Backward-compatible wrapper when only the window transform hint is supplied. */
static inline uint32_t se64_ahb_prerot_choose(int request, int hint)
{
    return se64_ahb_prerot_choose_with_display(request, hint, SE64_DISPLAY_ROT_UNKNOWN);
}

/* Buffer transform to set on the layer for a content rotation: its inverse. */
static inline int32_t se64_ahb_prerot_buffer_transform(uint32_t rot)
{
    if (rot == 90) return SE64_AHB_XFORM_ROT_270;
    if (rot == 270) return SE64_AHB_XFORM_ROT_90;
    return 0;
}

/* SE64_PRESENT_AHB_STRETCH: "1" = non-uniform full-window stretch;
 * NULL/"0"/other = preserve exact aspect ratio (centered letterbox/pillarbox). */
static inline int se64_ahb_stretch_request(const char *v)
{
    return (v && v[0] == '1' && v[1] == 0) ? 1 : 0;
}

/* Pure SurfaceControl destination geometry for logical landscape frame
 * (logical_w x logical_h) inside window (win_w x win_h).
 * Note: SurfaceFlinger applies bufferTransform first (mapping a prerotated
 * portrait AHB back to logical_w x logical_h) before scale and position, so
 * prerot=0/90/270 all use logical_w x logical_h.
 * - stretch == 0 (default): uniform scale s = min(win_w/lw, win_h/lh), centered
 *   pillarbox (2340x1080 -> x=210, y=0, sx=sy=1.0 for 1920x1080) or letterbox
 *   (2960x1848 -> x=0, y=91, sx=sy=2960/1920); exact 0,0,1,1 on 1920x1080.
 * - stretch != 0: non-uniform fill sx=win_w/lw, sy=win_h/lh, x=0, y=0. */
static inline void se64_ahb_compute_dest_pure(int32_t win_w, int32_t win_h,
                                              uint32_t logical_w, uint32_t logical_h,
                                              int stretch,
                                              int32_t *x, int32_t *y,
                                              float *sx, float *sy)
{
    float fx, fy, s, dx, dy;
    if (win_w <= 0 || win_h <= 0 || !logical_w || !logical_h) {
        *x = 0; *y = 0; *sx = 1.0f; *sy = 1.0f;
        return;
    }
    fx = (float)win_w / (float)logical_w;
    fy = (float)win_h / (float)logical_h;
    if (stretch) {
        *sx = fx;
        *sy = fy;
        *x = 0;
        *y = 0;
        return;
    }
    s = fx < fy ? fx : fy;
    *sx = s;
    *sy = s;
    dx = ((float)win_w - (float)logical_w * s) * 0.5f;
    dy = ((float)win_h - (float)logical_h * s) * 0.5f;
    *x = dx > 0.0f ? (int32_t)dx : 0;
    *y = dy > 0.0f ? (int32_t)dy : 0;
}

/* pace120: opt-in SE64_DISPLAY_HZ refresh vote for the se64_ahb layer (and the parent window).
 * Strict decimal 30..240, no sign/space/leading zero; unset/empty = 0 = no vote (the pre-pace120
 * transactions are unchanged); malformed = -1 (logged, no vote). */
static inline int se64_ahb_display_hz(const char *text)
{
    int v = 0; const char *s = text;
    if (!s || !*s) return 0;
    if (*s == '0') return -1;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || s - text >= 3) return -1;
        v = v * 10 + (*s - '0');
    }
    return v >= 30 && v <= 240 ? v : -1;
}

/* The vote is part of the FIRST transaction on each new surface control (a recreated control after
 * background/foreground has no vote yet); returns 1 when this transaction must carry it. */
static inline int se64_ahb_display_hz_due(int hz, int voted_on_this_control)
{
    return hz > 0 && !voted_on_this_control;
}

/* fsr1 (SE64_PRESENT_AHB_FSR / SE64_PRESENT_AHB_OUT_SIZE): pure app-side
 * decisions, HOST-tested in check_present_ahb_fsr64.c.
 * Mode: NULL/"0"/other = 0 (off), "1" = EASU+RCAS, "2" = EASU only. */
static inline uint32_t se64_ahb_fsr_mode_request(const char *v)
{
    if (!v) return 0u;
    if (v[0] == '1' && v[1] == 0) return 1u;
    if (v[0] == '2' && v[1] == 0) return 2u;
    return 0u;
}

/* Parse strict "<W>x<H>" (320..16384 x 200..16384, no leading zeros).
 * Returns 0 if unset/empty, 1 if valid, -1 if malformed. */
static inline int se64_ahb_parse_out_size(const char *v, uint32_t *out_w, uint32_t *out_h)
{
    uint32_t w = 0, h = 0;
    const char *p = v;
    if (!p || !*p) return 0;
    if (*p < '1' || *p > '9') return -1;
    while (*p >= '0' && *p <= '9') {
        w = w * 10u + (uint32_t)(*p++ - '0');
        if (w > 16384u) return -1;
    }
    if (*p++ != 'x' || *p < '1' || *p > '9') return -1;
    while (*p >= '0' && *p <= '9') {
        h = h * 10u + (uint32_t)(*p++ - '0');
        if (h > 16384u) return -1;
    }
    if (*p || w < 320u || h < 200u) return -1;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return 1;
}

/* Choose logical landscape output size (out_land_w x out_land_h), physical AHB
 * allocation size (ahb_w x ahb_h, swapped when rot == 90|270), FSR mode, and
 * whether CONFIG must use the "FSR1" tag (*use_fsr_tag).
 * Returns 0 on clean choice, -1 if out_env was malformed or smaller than src
 * (falls back safely to src_w x src_h while still filling all outputs). */
static inline int se64_ahb_choose_output(uint32_t src_w, uint32_t src_h, uint32_t rot,
                                         const char *fsr_env, const char *out_env,
                                         uint32_t *out_land_w, uint32_t *out_land_h,
                                         uint32_t *ahb_w, uint32_t *ahb_h,
                                         uint32_t *fsr_mode, int *use_fsr_tag)
{
    uint32_t lw = src_w, lh = src_h, ow = 0, oh = 0;
    uint32_t fmode = se64_ahb_fsr_mode_request(fsr_env);
    int rc = 0, parsed = se64_ahb_parse_out_size(out_env, &ow, &oh);
    if (parsed < 0) {
        rc = -1;
    } else if (parsed > 0) {
        if (ow >= src_w && oh >= src_h) {
            lw = ow;
            lh = oh;
        } else {
            rc = -1; /* downscale unsupported; fall back safely to src size */
        }
    }
    if (out_land_w) *out_land_w = lw;
    if (out_land_h) *out_land_h = lh;
    if (ahb_w) *ahb_w = rot ? lh : lw;
    if (ahb_h) *ahb_h = rot ? lw : lh;
    if (fsr_mode) *fsr_mode = fmode;
    if (use_fsr_tag) *use_fsr_tag = (fmode != 0u || lw != src_w || lh != src_h) ? 1 : 0;
    return rc;
}

#endif /* SE64_PRESENT_AHB_STATE64_H */
