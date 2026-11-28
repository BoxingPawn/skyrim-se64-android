/* SE64 Present-without-readback option A, display half: the wire protocol and
 * slot ring shared VERBATIM by the driver hook (inlined into the generated
 * driver by present_ahb_recipe64.py) and the libmain presenter thread
 * (se64_present_ahb.c). Plain C99, no libc beyond <stdint.h>/<string.h>: the
 * HOST contract test (check_present_ahb64.c) compiles this exact header so the
 * protocol, the slot ring and the drop accounting are tested once for both
 * processes.
 *
 * Transport: one SOCK_SEQPACKET socketpair inherited across fork+exec
 * (app end non-CLOEXEC, fd number passed as SE64_PRESENT_AHB_FD). Message
 * boundaries are preserved; SCM_RIGHTS carries the per-frame AHardwareBuffer
 * unlock fence (driver->app) and the AHardwareBuffer handles themselves
 * (app->driver, via AHardwareBuffer_sendHandleToUnixSocket messages, which are
 * their own fixed message form and are NOT this struct).
 *
 * Back-pressure rule (R21): the guest Present thread NEVER blocks on this
 * protocol. Driver->app sends are MSG_DONTWAIT; a would-block or a full ring
 * drops the frame and counts it. The app->driver RELEASED path is also
 * non-blocking; a lost RELEASED is recovered by the driver's 2 s slot watchdog
 * (counted as late_release) so a slot can never leak forever.
 *
 * Pure option A (GPU blit into driver-imported AHB VkImages) reuses this exact
 * protocol; FRAME then carries the exported SYNC_FD instead of the CPU-fill
 * fence, see RESULT.md step 1. */
#ifndef SE64_PRESENT_AHB64_H
#define SE64_PRESENT_AHB64_H

#include <stdint.h>
#include <string.h>

#define SE64_PRESENT_AHB_MAGIC UINT32_C(0x41484231) /* "AHB1" */
#define SE64_PRESENT_AHB_VERSION 1u
#define SE64_PRESENT_AHB_SLOTS 3u
/* sizeof(Se64PresentAhbMessage): 8 u32 + 7 u64 + 2 u32 = 96 bytes. The HOST
 * contract asserts this; the wire format never depends on struct padding
 * because every field is naturally aligned. */
#define SE64_PRESENT_AHB_MSG_BYTES 96u
/* prerot1: a CONFIG whose reserved[0] carries this tag asks the driver for a
 * rotating pass instead of the copy; reserved[1] = 90 or 270 (content
 * rotation, clockwise degrees) and width/height = the AHB size, which must be
 * the backbuffer size swapped. Every other message keeps reserved == 0, and an
 * untagged CONFIG is the unchanged copy path. A driver without prerot1 rejects
 * the tagged CONFIG (strict reserved check) and never arms: fail-closed. */
#define SE64_PRESENT_AHB_PREROT_TAG UINT32_C(0x31544F52) /* "ROT1" little-endian */
/* fsr1: a CONFIG whose reserved[0] carries this tag asks the driver for an
 * opt-in spatial upscale (AMD FSR 1.0 EASU+RCAS, EASU-only, or bilinear)
 * optionally combined with pre-rotation (0/90/270). reserved[1] packs:
 *   bits  0..15: content rotation (0, 90, or 270 clockwise degrees)
 *   bits 16..23: fsr_mode (0 = bilinear scale, 1 = EASU+RCAS, 2 = EASU-only)
 *   bits 24..31: must be 0
 * width/height = allocated AHB dimensions (landscape out_w x out_h if rot==0,
 * swapped out_h x out_w if rot==90|270). Logical output must be >= backbuffer
 * in both dimensions. When FSR=0 and OUT_SIZE is unset (or == backbuffer), the
 * app sends an untagged or "ROT1" CONFIG so the legacy copy/prerot path runs
 * untouched. An old driver rejects "FSR1" (strict reserved check): fail-closed. */
#define SE64_PRESENT_AHB_FSR_TAG UINT32_C(0x31525346) /* "FSR1" little-endian */
#define SE64_PRESENT_AHB_FSR_OFF 0u
#define SE64_PRESENT_AHB_FSR_EASU_RCAS 1u
#define SE64_PRESENT_AHB_FSR_EASU_ONLY 2u

/* opcodes; driver->app and app->driver directions share the value space so a
 * misdirected message is detectable by role. */
#define SE64_PRESENT_AHB_OP_HELLO 1u    /* driver->app: backbuffer w,h (first Present) */
#define SE64_PRESENT_AHB_OP_CONFIG 2u   /* app->driver: ack HELLO, slot count (AHB handles follow as separate messages) */
#define SE64_PRESENT_AHB_OP_READY 3u    /* driver->app: handles imported, frames may flow */
#define SE64_PRESENT_AHB_OP_FRAME 4u    /* driver->app: slot filled (fence fd via SCM_RIGHTS, -1 = none) */
#define SE64_PRESENT_AHB_OP_RELEASED 5u /* app->driver: slot back on screen (transaction complete) */
#define SE64_PRESENT_AHB_OP_MODE 6u     /* app->driver: display consumer active flag changed */
#define SE64_PRESENT_AHB_OP_STATUS 7u   /* driver->app: counters for logcat */
#define SE64_PRESENT_AHB_OP_BYE 8u      /* driver->app: hook disarmed (fallback active) */

/* Driver-side slot state machine. FREE -> FILLING (Present recorded the copy)
 * -> SENT (worker memcpy done, FRAME delivered) -> back to FREE on RELEASED or
 * the late watchdog. A dropped send returns FILLING -> FREE directly. */
#define SE64_PRESENT_AHB_SLOT_FREE 0u
#define SE64_PRESENT_AHB_SLOT_FILLING 1u
#define SE64_PRESENT_AHB_SLOT_SENT 2u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    uint32_t width;   /* HELLO: backbuffer width in pixels */
    uint32_t height;  /* HELLO: backbuffer height in pixels */
    uint32_t slot;    /* FRAME/RELEASED: slot index */
    uint32_t active;  /* MODE: 1 = display consumer active */
    uint32_t fence;   /* FRAME: -1 (UINT32_MAX) when no fence accompanies the message */
    uint64_t frame;   /* FRAME: driver present counter */
    uint64_t presents, drops_ring, drops_send, sent, retired, late_release; /* STATUS */
    uint32_t reserved[2];
} Se64PresentAhbMessage;

/* sizeof check kept in the HOST contract (static assert there; this header is
 * also included by the generated driver where a plain assert is fine). */

typedef struct {
    /* immutable after CONFIG */
    uint32_t width, height, slots;
    /* per-slot state, driver side */
    uint8_t state[SE64_PRESENT_AHB_SLOTS];
    uint64_t sent_frame[SE64_PRESENT_AHB_SLOTS];
    uint64_t sent_at_ms[SE64_PRESENT_AHB_SLOTS];
    /* counters */
    uint64_t presents, drops_ring, drops_send, sent, retired, late_release;
    /* ring cursors: slots outstanding = fill_cursor - retire_cursor */
    uint32_t fill_cursor, retire_cursor;
    uint32_t armed, display_active, want_shm;
} Se64PresentAhbRing;

static inline void se64_present_ahb_ring_init(Se64PresentAhbRing *r, uint32_t width, uint32_t height) {
    memset(r, 0, sizeof *r);
    r->width = width;
    r->height = height;
    r->slots = SE64_PRESENT_AHB_SLOTS;
    r->display_active = 1;
}

/* Present-thread pick: the next ring slot is reusable ONLY when its state is
 * FREE - a FILLING entry means the worker is behind, a SENT entry means the
 * app still owns the buffer on screen; either way this frame is dropped and
 * counted. The guest Present thread never blocks. */
static inline int se64_present_ahb_ring_pick(Se64PresentAhbRing *r) {
    ++r->presents;
    uint32_t slot = r->fill_cursor % SE64_PRESENT_AHB_SLOTS;
    if (r->state[slot] != SE64_PRESENT_AHB_SLOT_FREE) { ++r->drops_ring; return -1; }
    r->state[slot] = SE64_PRESENT_AHB_SLOT_FILLING;
    ++r->fill_cursor;
    return (int)slot;
}

/* Worker marks a filled slot sent (or dropped because the socket would block:
 * the app never saw it, so the slot returns to FREE either way). */
static inline void se64_present_ahb_ring_sent(Se64PresentAhbRing *r, uint32_t slot, uint64_t frame, uint64_t now_ms, int delivered) {
    if (slot >= SE64_PRESENT_AHB_SLOTS || r->state[slot] != SE64_PRESENT_AHB_SLOT_FILLING) return;
    if (delivered) {
        r->state[slot] = SE64_PRESENT_AHB_SLOT_SENT;
        r->sent_frame[slot] = frame;
        r->sent_at_ms[slot] = now_ms;
        ++r->sent;
    } else {
        r->state[slot] = SE64_PRESENT_AHB_SLOT_FREE;
        ++r->drops_send;
    }
}

/* App released a slot, or the watchdog recovered it (late=1). */
static inline void se64_present_ahb_ring_release(Se64PresentAhbRing *r, uint32_t slot, int late) {
    if (slot >= SE64_PRESENT_AHB_SLOTS) return;
    if (r->state[slot] == SE64_PRESENT_AHB_SLOT_SENT) {
        r->state[slot] = SE64_PRESENT_AHB_SLOT_FREE;
        ++r->retired;
        if (late) ++r->late_release;
    }
}

/* Worker retire cursor: index of the oldest outstanding (FILLING or SENT)
 * entry, or -1 when the ring is empty. The worker advances the cursor only for
 * entries it fully finished (copied or dropped). SENT entries advance on
 * RELEASED, which the socket thread applies out of band. */
static inline int se64_present_ahb_ring_retire_next(Se64PresentAhbRing *r, uint32_t *cursor) {
    if (*cursor == r->fill_cursor) return -1;
    int slot = (int)(*cursor % SE64_PRESENT_AHB_SLOTS);
    ++*cursor;
    return slot;
}

/* Watchdog: recover SENT slots stuck longer than timeout_ms. Returns the
 * recovered slot or -1. */
static inline int se64_present_ahb_ring_watchdog(Se64PresentAhbRing *r, uint64_t now_ms, uint64_t timeout_ms) {
    for (uint32_t i = 0; i < SE64_PRESENT_AHB_SLOTS; ++i) {
        if (r->state[i] == SE64_PRESENT_AHB_SLOT_SENT && now_ms - r->sent_at_ms[i] > timeout_ms) {
            se64_present_ahb_ring_release(r, i, 1);
            return (int)i;
        }
    }
    return -1;
}

static inline void se64_present_ahb_encode(Se64PresentAhbMessage *m, uint32_t op) {
    memset(m, 0, sizeof *m);
    m->magic = SE64_PRESENT_AHB_MAGIC;
    m->version = SE64_PRESENT_AHB_VERSION;
    m->op = op;
    m->fence = UINT32_MAX; /* -1 fence by default */
}

/* Strict decode: unknown magic/version/op/size is a protocol error (return 0),
 * never a guess. reserved must be zero so the wire format cannot silently
 * grow (a peer with extra fields fails loudly instead of misparsing). */
static inline int se64_present_ahb_decode(Se64PresentAhbMessage *m, const void *data, uint32_t bytes, uint32_t from_driver) {
    if (!m || !data || bytes != SE64_PRESENT_AHB_MSG_BYTES) return 0;
    memcpy(m, data, sizeof *m);
    if (m->magic != SE64_PRESENT_AHB_MAGIC || m->version != SE64_PRESENT_AHB_VERSION) return 0;
    if (m->op == SE64_PRESENT_AHB_OP_CONFIG && m->reserved[0] == SE64_PRESENT_AHB_PREROT_TAG) {
        if (m->reserved[1] != 90u && m->reserved[1] != 270u) return 0;
        if (!m->width || !m->height || m->width > 16384u || m->height > 16384u) return 0;
    } else if (m->op == SE64_PRESENT_AHB_OP_CONFIG && m->reserved[0] == SE64_PRESENT_AHB_FSR_TAG) {
        uint32_t rot = m->reserved[1] & 0xffffu;
        uint32_t fmode = (m->reserved[1] >> 16) & 0xffu;
        if (m->reserved[1] >> 24) return 0;
        if (rot != 0u && rot != 90u && rot != 270u) return 0;
        if (fmode > SE64_PRESENT_AHB_FSR_EASU_ONLY) return 0;
        if (!m->width || !m->height || m->width > 16384u || m->height > 16384u) return 0;
    } else if (m->reserved[0] || m->reserved[1]) {
        return 0;
    }
    switch (m->op) {
    case SE64_PRESENT_AHB_OP_HELLO:
    case SE64_PRESENT_AHB_OP_READY:
    case SE64_PRESENT_AHB_OP_FRAME:
    case SE64_PRESENT_AHB_OP_STATUS:
    case SE64_PRESENT_AHB_OP_BYE:
        if (from_driver) break;
        return 0;
    case SE64_PRESENT_AHB_OP_CONFIG:
    case SE64_PRESENT_AHB_OP_RELEASED:
    case SE64_PRESENT_AHB_OP_MODE:
        if (!from_driver) break;
        return 0;
    default:
        return 0;
    }
    if (m->op == SE64_PRESENT_AHB_OP_FRAME && m->slot >= SE64_PRESENT_AHB_SLOTS) return 0;
    if (m->op == SE64_PRESENT_AHB_OP_RELEASED && m->slot >= SE64_PRESENT_AHB_SLOTS) return 0;
    if (m->op == SE64_PRESENT_AHB_OP_MODE && m->active > 1u) return 0;
    if (m->op == SE64_PRESENT_AHB_OP_HELLO && (!m->width || !m->height || m->width > 16384u || m->height > 16384u)) return 0;
    return 1;
}

/* prerot1, driver side: rotation requested by a decoded CONFIG.
 * 0 = untagged (copy path, unchanged), 90/270 = rotating pass, -1 = reject
 * (wrong op/tag/angle, or a size that is not exactly bb_w x bb_h swapped). */
static inline int se64_present_ahb_config_rot(const Se64PresentAhbMessage *m, uint32_t bb_w, uint32_t bb_h) {
    if (!m || m->op != SE64_PRESENT_AHB_OP_CONFIG) return -1;
    if (!m->reserved[0] && !m->reserved[1]) return 0;
    if (m->reserved[0] != SE64_PRESENT_AHB_PREROT_TAG) return -1;
    if (m->reserved[1] != 90u && m->reserved[1] != 270u) return -1;
    if (m->width != bb_h || m->height != bb_w) return -1;
    return (int)m->reserved[1];
}

/* prerot1, app side: tag a CONFIG for rotation (rot 90/270, AHB w x h). */
static inline void se64_present_ahb_config_set_rot(Se64PresentAhbMessage *m, uint32_t rot, uint32_t ahb_w, uint32_t ahb_h) {
    m->width = ahb_w;
    m->height = ahb_h;
    if (rot == 90u || rot == 270u) {
        m->reserved[0] = SE64_PRESENT_AHB_PREROT_TAG;
        m->reserved[1] = rot;
    }
}

/* fsr1, driver side: decode an "FSR1"-tagged CONFIG.
 * Returns 0 if CONFIG is not "FSR1"-tagged (caller falls through to
 * se64_present_ahb_config_rot), 1 if valid "FSR1" (outputs populated), or -1
 * on any invalid field or downscale (fsr_mode 0 at 1:1 = native bilinear(+rot) pass, valid). */
static inline int se64_present_ahb_config_fsr(const Se64PresentAhbMessage *m, uint32_t bb_w, uint32_t bb_h,
                                              uint32_t *out_rot, uint32_t *out_fsr_mode,
                                              uint32_t *out_land_w, uint32_t *out_land_h) {
    uint32_t rot, fmode, lw, lh;
    if (!m || m->op != SE64_PRESENT_AHB_OP_CONFIG) return -1;
    if (m->reserved[0] != SE64_PRESENT_AHB_FSR_TAG) return 0;
    if (m->reserved[1] >> 24) return -1;
    rot = m->reserved[1] & 0xffffu;
    fmode = (m->reserved[1] >> 16) & 0xffu;
    if (rot != 0u && rot != 90u && rot != 270u) return -1;
    if (fmode > SE64_PRESENT_AHB_FSR_EASU_ONLY) return -1;
    if (!m->width || !m->height || m->width > 16384u || m->height > 16384u) return -1;
    if (!bb_w || !bb_h || bb_w > 16384u || bb_h > 16384u) return -1;
    lw = rot ? m->height : m->width;
    lh = rot ? m->width : m->height;
    if (lw < bb_w || lh < bb_h) return -1; /* FSR1 is an upscaler; reject downscale */
    /* fsr_mode 0 at 1:1 is VALID since nt85: the app arms the single-pass bilinear(+rot) shader path at
     * native resolution so the live colour grade works at 1080p native too. Rejecting it disarmed the AHB
     * presenter -> black screen at 100 % render scale (Odin, 2026-11-25). At 1:1 the bilinear pass samples
     * texel centres, i.e. it is an exact (rotated) copy (check_present_ahb_fsr64: native 1:1 test). */
    if (out_rot) *out_rot = rot;
    if (out_fsr_mode) *out_fsr_mode = fmode;
    if (out_land_w) *out_land_w = lw;
    if (out_land_h) *out_land_h = lh;
    return 1;
}

/* fsr1, app side: tag a CONFIG for FSR1 / scaled output (rot 0/90/270,
 * fsr_mode 0/1/2, allocated AHB w x h). */
static inline void se64_present_ahb_config_set_fsr(Se64PresentAhbMessage *m, uint32_t rot, uint32_t fsr_mode,
                                                   uint32_t ahb_w, uint32_t ahb_h) {
    m->width = ahb_w;
    m->height = ahb_h;
    m->reserved[0] = SE64_PRESENT_AHB_FSR_TAG;
    m->reserved[1] = (rot & 0xffffu) | ((fsr_mode & 0xffu) << 16);
}

#endif /* SE64_PRESENT_AHB64_H */
