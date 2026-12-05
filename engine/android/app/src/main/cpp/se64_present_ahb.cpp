/* SE64_PRESENT_AHB app side (libmain). Owns the socketpair end the driver
 * does not have, allocates the AHardwareBuffers, and presents them as a child
 * layer of the SDL window's ANativeWindow. The wire structs are the tested
 * ones from d3d11/present_ahb64.h, included verbatim; every attach/detach/
 * re-attach decision comes from the tested state machine in
 * se64_present_ahb_state64.h (present3: the window may not exist yet when the
 * driver starts, and Android can replace it at any time).
 *
 * present3 change: the presenter thread starts WITHOUT a window (it only
 * needs the socket), allocates the buffers when the driver's HELLO names the
 * size, and keeps the driver in MODE(0) (frame-shm) until a real surface
 * control exists. se64_main.c polls SDL_GetWindowWMInfo and feeds the observed
 * window identity here, so the AHB layer activates as soon as SDL has a
 * surface and deactivates when that surface goes away. */
#include "se64_present_ahb.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/surface_control.h>
#include <dlfcn.h>

#include "../../../../../d3d11/present_ahb64.h"
extern "C" {
#include "../../../../../android_perf64.h"
}
#include "../../../../../se64_perf_ctl64.h"
#include "se64_present_ahb_state64.h"
#include <sys/syscall.h>
#include <time.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "se64ahb", __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, "se64ahb", __VA_ARGS__)

typedef struct {
    int app_sock;  /* our end; -1 = not prepared / stopped */
    int child_fd;  /* fd number exported to the driver process */
    pthread_t thread;
    int thread_running;
    int stop_requested;
    pthread_mutex_t mutex;
    Se64AhbAppState st;        /* tested display state machine */
    ANativeWindow* window;     /* parent; mirrors st.window, ref held */
    ASurfaceControl* control;  /* child layer; NULL = none */
    AHardwareBuffer* buffer[SE64_PRESENT_AHB_SLOTS];
    int surface_ok; /* control exists; frames may be shown */
    int prev_slot;  /* slot the NEXT OnComplete reports released, -1 = none */
    int64_t shown_frames, status_lines;
    /* prerot1 + fsr1: content rotation (0/90/270), logical output size, and
     * the AHB size actually allocated */
    uint32_t rot, out_w, out_h, buf_w, buf_h, fsr_mode;
    int use_fsr_tag;
    int32_t buffer_transform;
    /* pace120: SE64_DISPLAY_HZ vote (0 = none), parsed once at prepare; voted = this control has it */
    int display_hz, display_voted;
    ANativeWindow* rate_window; /* parent window that already got the vote (identity only) */
    /* freshapk: display rotation (0 = unknown, 1..4 = Surface.ROTATION_0..3 + 1) and stretch flag */
    int display_rot_plus1;
    int stretch;
    /* nt85: ADPF whole-frame hint session + thermal headroom step-down (60 -> 40 -> 30) */
    int driver_pid;
    char perf_ctl_path[640];
    Se64PerfCtlShm64* perf_ctl;
    SePerfHintSession64* adpf;
    int adpf_tried;
    int adpf_enabled;
    int thermal_enabled;
    uint32_t base_fps;
    uint32_t thermal_step;
    int thermal_cool_streak;
    int64_t last_frame_ns;
    int64_t last_thermal_ns;
} Se64AhbApp;

static Se64AhbApp g_ahb; /* BSS zeros: st.prepared == 0 keeps every entry point inert */

static int64_t se64_ahb_mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * INT64_C(1000000000) + (int64_t)ts.tv_nsec;
}

static int se64_ahb_env_default_on(const char* name) {
    const char* v = getenv(name);
    return !(v && v[0] == '0' && v[1] == '\0');
}

void se64_present_ahb_set_perf_target(int driver_pid, const char* perf_ctl_shm_path) {
    pthread_mutex_lock(&g_ahb.mutex);
    g_ahb.driver_pid = driver_pid;
    if (perf_ctl_shm_path && *perf_ctl_shm_path) {
        snprintf(g_ahb.perf_ctl_path, sizeof g_ahb.perf_ctl_path, "%s", perf_ctl_shm_path);
        if (!g_ahb.perf_ctl) g_ahb.perf_ctl = se64_perf_ctl_map_path(g_ahb.perf_ctl_path, 0);
    }
    pthread_mutex_unlock(&g_ahb.mutex);
}

static void se64_ahb_perf_tick_frame(void) {
    int64_t now_ns = se64_ahb_mono_ns();
    int driver_pid = __atomic_load_n(&g_ahb.driver_pid, __ATOMIC_RELAXED);
    if (!g_ahb.perf_ctl && g_ahb.perf_ctl_path[0]) {
        g_ahb.perf_ctl = se64_perf_ctl_map_path(g_ahb.perf_ctl_path, 0);
    }
    uint32_t eff_fps = g_ahb.base_fps;
    if (g_ahb.thermal_step == 2) eff_fps = 30u;
    else if (g_ahb.thermal_step == 1) eff_fps = (g_ahb.base_fps && g_ahb.base_fps < 40u) ? g_ahb.base_fps : 40u;
    int64_t target_ns = (eff_fps > 0u) ? (INT64_C(1000000000) / (int64_t)eff_fps) : INT64_C(16666667);

    /* 1. ADPF hint session (presenter + driver main thread): report real frame pacing */
    if (g_ahb.adpf_enabled && !g_ahb.adpf_tried && driver_pid > 0) {
        g_ahb.adpf_tried = 1;
        pid_t tids[2] = { (pid_t)syscall(SYS_gettid), (pid_t)driver_pid };
        int rc = se64_perf_adpf_session64(tids, 2, target_ns, &g_ahb.adpf);
        if (rc != SE64_PERF_OK) {
            /* Some SELinux/Android policies only allow same-process tids in ADPF; retry presenter tid */
            rc = se64_perf_adpf_session64(tids, 1, target_ns, &g_ahb.adpf);
        }
        LOGI("nt85 ADPF session rc=%d driver_pid=%d target_ns=%lld", rc, driver_pid, (long long)target_ns);
        if (g_ahb.perf_ctl) __atomic_store_n(&g_ahb.perf_ctl->adpf_active, rc == SE64_PERF_OK ? 1u : 0u, __ATOMIC_RELAXED);
    }
    if (g_ahb.adpf && g_ahb.last_frame_ns > 0) {
        int64_t dt = now_ns - g_ahb.last_frame_ns;
        /* Ignore loading-screen stalls (> 250 ms) so ADPF does not spike clocks during I/O */
        if (dt > 1000000 && dt < 250000000) {
            /* Report slightly trimmed duration when comfortably ahead so Android saves battery */
            (void)se64_perf_adpf_report64(g_ahb.adpf, target_ns, dt);
        }
    }
    g_ahb.last_frame_ns = now_ns;

    /* 2. Thermal headroom step-down poll every 5 seconds */
    if (g_ahb.thermal_enabled && (g_ahb.last_thermal_ns == 0 || now_ns - g_ahb.last_thermal_ns >= INT64_C(5000000000))) {
        g_ahb.last_thermal_ns = now_ns;
        float h = se64_perf_thermal_headroom64(10);
        if (g_ahb.perf_ctl) {
            __atomic_store_n(&g_ahb.perf_ctl->thermal_headroom_u, se64_perf_ctl_float_to_u32(h), __ATOMIC_RELAXED);
        }
        if (h >= 0.0f) {
            uint32_t old_step = g_ahb.thermal_step;
            uint32_t eff_max = g_ahb.base_fps ? g_ahb.base_fps : 60u;
            if (h >= 0.94f && eff_max > 30u) {
                g_ahb.thermal_step = 2u;
                g_ahb.thermal_cool_streak = 0;
            } else if (h >= 0.84f && eff_max > 40u) {
                if (g_ahb.thermal_step < 1u) g_ahb.thermal_step = 1u;
                g_ahb.thermal_cool_streak = 0;
            } else if (h < 0.72f && g_ahb.thermal_step > 0u) {
                if (++g_ahb.thermal_cool_streak >= 3) {
                    g_ahb.thermal_step--;
                    g_ahb.thermal_cool_streak = 0;
                }
            } else {
                g_ahb.thermal_cool_streak = 0;
            }
            if (g_ahb.thermal_step != old_step) {
                uint32_t next_fps = g_ahb.base_fps;
                if (g_ahb.thermal_step == 2u) next_fps = 30u;
                else if (g_ahb.thermal_step == 1u) next_fps = (eff_max > 40u) ? 40u : eff_max;
                LOGI("nt85 thermal headroom=%.2f step=%u->%u effective_fps=%u (base=%u)",
                     h, old_step, g_ahb.thermal_step, next_fps, g_ahb.base_fps);
                if (g_ahb.perf_ctl) {
                    __atomic_store_n(&g_ahb.perf_ctl->thermal_step, g_ahb.thermal_step, __ATOMIC_RELAXED);
                    __atomic_store_n(&g_ahb.perf_ctl->effective_fps, next_fps, __ATOMIC_RELAXED);
                }
            }
        }
    }
}

void se64_present_ahb_set_display_rotation(int display_rot) {
    int encoded = (display_rot >= SE64_DISPLAY_ROT_0 && display_rot <= SE64_DISPLAY_ROT_270)
                      ? (display_rot + 1)
                      : 0;
    __atomic_store_n(&g_ahb.display_rot_plus1, encoded, __ATOMIC_RELEASE);
}

int se64_present_ahb_env_enabled(void) {
    const char* v = getenv("SE64_PRESENT_AHB");
    return v && v[0] == '1' && v[1] == '\0';
}

static int se64_ahb_send(int sock, Se64PresentAhbMessage* m) {
    struct iovec iov;
    struct msghdr msg;
    ssize_t n;
    memset(&msg, 0, sizeof msg);
    iov.iov_base = m;
    iov.iov_len = SE64_PRESENT_AHB_MSG_BYTES;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    do { n = sendmsg(sock, &msg, MSG_DONTWAIT); } while (n < 0 && errno == EINTR);
    if (n == (ssize_t)SE64_PRESENT_AHB_MSG_BYTES) return 1;
    if (n >= 0 || errno == EAGAIN || errno == EWOULDBLOCK) return 0;
    return -1;
}

/* MODE without taking the mutex: the caller holds it and passes the socket it
 * read under the lock (sendmsg is non-blocking, so this never deadlocks with
 * the presenter thread). */
static void se64_ahb_send_mode_locked(int sock, uint32_t active) {
    Se64PresentAhbMessage m;
    if (sock < 0) return;
    se64_present_ahb_encode(&m, SE64_PRESENT_AHB_OP_MODE);
    m.active = active;
    if (se64_ahb_send(sock, &m) < 0) LOGW("MODE send failed: %s", strerror(errno));
}

/* RELEASED travels with the compositor's release fence for the slot being
 * returned (SCM_RIGHTS duplicates into the socket; our fd is closed by the
 * caller either way). The GPU path imports it as the wait semaphore for the
 * NEXT blit into that slot, so the copy can never overtake scanout. */
static int se64_ahb_send_fd(int sock, Se64PresentAhbMessage* m, int fd) {
    struct iovec iov;
    struct msghdr msg;
    union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } u;
    ssize_t n;
    memset(&msg, 0, sizeof msg);
    iov.iov_base = m;
    iov.iov_len = SE64_PRESENT_AHB_MSG_BYTES;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (fd >= 0) {
        memset(&u, 0, sizeof u);
        msg.msg_control = u.b;
        msg.msg_controllen = sizeof u.b;
        {
            struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
            c->cmsg_len = CMSG_LEN(sizeof(int));
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            memcpy(CMSG_DATA(c), &fd, sizeof(int));
        }
    }
    do { n = sendmsg(sock, &msg, MSG_DONTWAIT); } while (n < 0 && errno == EINTR);
    if (n == (ssize_t)SE64_PRESENT_AHB_MSG_BYTES) return 1;
    if (n >= 0 || errno == EAGAIN || errno == EWOULDBLOCK) return 0;
    return -1;
}

/* Runs on a framework thread when a transaction lands. The framework has by
 * then dropped its reference to the buffer the PREVIOUS transaction set on
 * this control, so that is the slot we may hand back to the driver. */
static void se64_ahb_frame_on_complete(void* context, ASurfaceTransactionStats* stats) {
    int cur = (int)(intptr_t)context;
    Se64PresentAhbMessage m;
    int sock, prev, relfd = -1, rc;
    pthread_mutex_lock(&g_ahb.mutex);
    /* The callback of a transaction applied on an OLD control can land after that control was released and
     * a new one created (surface lifecycle / relaunch). getPreviousReleaseFenceFd() aborts the whole app
     * ("ASurfaceControl not found", Odin 2026-11-25 08:21) when asked for a control that is not part of the
     * stats, so query it only when the current control is in this transaction. */
    if (stats && g_ahb.control) {
        ASurfaceControl** ctrls = NULL;
        size_t nctrl = 0, i;
        int found = 0;
        ASurfaceTransactionStats_getASurfaceControls(stats, &ctrls, &nctrl);
        for (i = 0; ctrls && i < nctrl; ++i) if (ctrls[i] == g_ahb.control) { found = 1; break; }
        if (ctrls) ASurfaceTransactionStats_releaseASurfaceControls(ctrls);
        if (found) relfd = ASurfaceTransactionStats_getPreviousReleaseFenceFd(stats, g_ahb.control);
        else LOGW("on_complete for a stale surface control (slot %d): release fence skipped", cur);
    }
    sock = g_ahb.app_sock;
    prev = g_ahb.prev_slot;
    g_ahb.prev_slot = cur;
    pthread_mutex_unlock(&g_ahb.mutex);
    if (prev < 0 || sock < 0) {
        if (relfd >= 0) close(relfd);
        return;
    }
    se64_present_ahb_encode(&m, SE64_PRESENT_AHB_OP_RELEASED);
    m.slot = (uint32_t)prev;
    rc = se64_ahb_send_fd(sock, &m, relfd);
    if (relfd >= 0) close(relfd); /* SCM_RIGHTS duplicated it on success */
    if (rc <= 0) LOGW("RELEASED send failed slot=%d rc=%d", prev, rc);
}

static void se64_ahb_compute_dest(int32_t win_w, int32_t win_h, int32_t* x, int32_t* y, float* sx, float* sy) {
    uint32_t lw = g_ahb.out_w ? g_ahb.out_w : g_ahb.st.frame_w;
    uint32_t lh = g_ahb.out_h ? g_ahb.out_h : g_ahb.st.frame_h;
    se64_ahb_compute_dest_pure(win_w, win_h, lw, lh, g_ahb.stretch, x, y, sx, sy);
}

/* pace120: frame-rate vote. The NDK 27 headers declare both entry points (API 30/31), but
 * ANativeWindow_* lives in libnativewindow: resolve at runtime like the transform hint, so libmain
 * keeps linking with --no-undefined and older platforms simply log "unavailable". */
typedef void (*Se64TxnRateFn)(ASurfaceTransaction*, ASurfaceControl*, float, int8_t, int8_t);
typedef int32_t (*Se64WinRateFn)(ANativeWindow*, float, int8_t, int8_t);
static void* se64_ahb_sym(const char* lib_name, const char* name) {
    void* lib = dlopen(lib_name, RTLD_NOW | RTLD_NOLOAD);
    void* fn;
    if (!lib) lib = dlopen(lib_name, RTLD_NOW);
    fn = lib ? dlsym(lib, name) : NULL;
    return fn ? fn : dlsym(RTLD_DEFAULT, name);
}
static Se64TxnRateFn se64_ahb_txn_rate_fn(void) {
    static Se64TxnRateFn fn; static int looked;
    if (!looked) { fn = (Se64TxnRateFn)se64_ahb_sym("libandroid.so", "ASurfaceTransaction_setFrameRateWithChangeStrategy"); looked = 1; }
    return fn;
}
static Se64WinRateFn se64_ahb_win_rate_fn(void) {
    static Se64WinRateFn fn; static int looked;
    if (!looked) { fn = (Se64WinRateFn)se64_ahb_sym("libnativewindow.so", "ANativeWindow_setFrameRateWithChangeStrategy"); looked = 1; }
    return fn;
}
/* Vote on the parent window too (once per window identity): SurfaceFlinger takes the highest
 * vote of the visible layers; the parent SDL surface may otherwise hold a 60 Hz default vote. */
static void se64_ahb_vote_window(ANativeWindow* window) {
    Se64WinRateFn fn;
    if (g_ahb.display_hz <= 0 || !window || g_ahb.rate_window == window) return;
    g_ahb.rate_window = window;
    fn = se64_ahb_win_rate_fn();
    if (!fn) { LOGW("pace120 window frame-rate vote unavailable (no ANativeWindow_setFrameRateWithChangeStrategy)"); return; }
    LOGI("pace120 window frame-rate vote hz=%d compat=default strategy=always window=%p rc=%d", g_ahb.display_hz,
         (void*)window, (int)fn(window, (float)g_ahb.display_hz, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT,
                                ANATIVEWINDOW_CHANGE_FRAME_RATE_ALWAYS));
}

/* Caller holds g_ahb.mutex for the field checks, then applies outside the
 * lock so the framework can never re-enter us through OnComplete while we
 * still hold it. */
static void se64_ahb_show_frame(uint32_t slot, int fence_fd) {
    ASurfaceTransaction* txn;
    ASurfaceControl* control;
    AHardwareBuffer* buffer;
    ANativeWindow* window;
    int32_t x, y, ww, wh;
    float sx, sy;
    int first;

    if (slot >= SE64_PRESENT_AHB_SLOTS || !g_ahb.surface_ok || !g_ahb.control || !g_ahb.buffer[slot]) {
        if (fence_fd >= 0) close(fence_fd);
        return;
    }
    control = g_ahb.control;
    buffer = g_ahb.buffer[slot];
    window = g_ahb.window;
    first = g_ahb.shown_frames == 0;
    ++g_ahb.shown_frames;

    ww = ANativeWindow_getWidth(window);
    wh = ANativeWindow_getHeight(window);
    /* fit-center letterbox, same geometry Se64TouchMap.framePoint assumes */
    se64_ahb_compute_dest(ww, wh, &x, &y, &sx, &sy);

    txn = ASurfaceTransaction_create();
    if (!txn) {
        if (fence_fd >= 0) close(fence_fd);
        return;
    }
    /* the transaction (and the framework) take ownership of fence_fd */
    ASurfaceTransaction_setBuffer(txn, control, buffer, fence_fd);
    ASurfaceTransaction_setPosition(txn, control, x, y);
    ASurfaceTransaction_setScale(txn, control, sx, sy);
    if (g_ahb.rot) ASurfaceTransaction_setBufferTransform(txn, control, g_ahb.buffer_transform);
    if (first) ASurfaceTransaction_setVisibility(txn, control, ASURFACE_TRANSACTION_VISIBILITY_SHOW);
    if (se64_ahb_display_hz_due(g_ahb.display_hz, g_ahb.display_voted)) {
        Se64TxnRateFn rate = se64_ahb_txn_rate_fn();
        g_ahb.display_voted = 1;
        if (rate) {
            rate(txn, control, (float)g_ahb.display_hz, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT,
                 ANATIVEWINDOW_CHANGE_FRAME_RATE_ALWAYS);
            LOGI("pace120 layer se64_ahb frame-rate vote hz=%d compat=default strategy=always (frame %lld)",
                 g_ahb.display_hz, (long long)g_ahb.shown_frames);
        } else {
            LOGW("pace120 layer frame-rate vote unavailable (no ASurfaceTransaction_setFrameRateWithChangeStrategy)");
        }
        se64_ahb_vote_window(window);
    }
    ASurfaceTransaction_setOnComplete(txn, (void*)(intptr_t)slot, se64_ahb_frame_on_complete);
    ASurfaceTransaction_apply(txn);
    ASurfaceTransaction_delete(txn);
}

static int se64_ahb_alloc_buffers_locked(uint32_t w, uint32_t h) {
    unsigned i;
    AHardwareBuffer_Desc desc;
    memset(&desc, 0, sizeof desc);
    desc.width = w;
    desc.height = h;
    desc.layers = 1;
    desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
    /* GPU present path: the driver imports each buffer as a TRANSFER_DST
     * VkImage (R8G8B8A8 + GPU_SAMPLED|GPU_COLOR_OUTPUT covers that per
     * the AHB<->Vulkan usage table); COMPOSER_OVERLAY lets HWC scan it out
     * directly. No CPU usage is requested any more - the CPU-fill variant
     * stayed behind with present1. */
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                 AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
                 AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
    for (i = 0; i < SE64_PRESENT_AHB_SLOTS; ++i) {
        AHardwareBuffer* buf = NULL;
        if (AHardwareBuffer_allocate(&desc, &buf) != 0 || !buf) {
            LOGW("AHardwareBuffer_allocate %ux%u failed (%u/%u)", w, h, i, SE64_PRESENT_AHB_SLOTS);
            if (buf) AHardwareBuffer_release(buf);
            return 0;
        }
        g_ahb.buffer[i] = buf;
    }
    LOGI("allocated %u AHBs %ux%u", SE64_PRESENT_AHB_SLOTS, w, h);
    return 1;
}

static void se64_ahb_release_buffers_locked(void) {
    unsigned i;
    for (i = 0; i < SE64_PRESENT_AHB_SLOTS; ++i) {
        if (g_ahb.buffer[i]) {
            AHardwareBuffer_release(g_ahb.buffer[i]);
            g_ahb.buffer[i] = NULL;
        }
    }
}

static void se64_ahb_send_config_locked(void) {
    Se64PresentAhbMessage m;
    unsigned i;
    se64_present_ahb_encode(&m, SE64_PRESENT_AHB_OP_CONFIG);
    m.width = g_ahb.st.frame_w;
    m.height = g_ahb.st.frame_h;
    if (g_ahb.use_fsr_tag)
        se64_present_ahb_config_set_fsr(&m, g_ahb.rot, g_ahb.fsr_mode, g_ahb.buf_w, g_ahb.buf_h);
    else if (g_ahb.rot)
        se64_present_ahb_config_set_rot(&m, g_ahb.rot, g_ahb.buf_w, g_ahb.buf_h);
    if (se64_ahb_send(g_ahb.app_sock, &m) <= 0) {
        LOGW("CONFIG send failed");
        return;
    }
    for (i = 0; i < SE64_PRESENT_AHB_SLOTS; ++i) {
        if (AHardwareBuffer_sendHandleToUnixSocket(g_ahb.buffer[i], g_ahb.app_sock) != 0) {
            LOGW("AHardwareBuffer_sendHandleToUnixSocket %u failed", i);
            return;
        }
    }
    LOGI("CONFIG + %u handles sent (prerot=%u fsr=%u out=%ux%u ahb=%ux%u)", SE64_PRESENT_AHB_SLOTS,
         g_ahb.rot, g_ahb.fsr_mode, g_ahb.out_w, g_ahb.out_h, g_ahb.buf_w, g_ahb.buf_h);
}

/* prerot1: window transform hint through the platform's
 * ANativeWindow_getBuffersTransformHint (not in the NDK 27 headers, exported
 * by libnativewindow on current Android); -1 = unavailable. */
static int se64_ahb_transform_hint(ANativeWindow* w) {
    typedef int32_t (*HintFn)(ANativeWindow*);
    static HintFn fn;
    static int looked;
    if (!w) return -1;
    if (!looked) {
        void* lib = dlopen("libnativewindow.so", RTLD_NOW | RTLD_NOLOAD);
        if (!lib) lib = dlopen("libnativewindow.so", RTLD_NOW);
        fn = lib ? (HintFn)dlsym(lib, "ANativeWindow_getBuffersTransformHint") : NULL;
        if (!fn) fn = (HintFn)dlsym(RTLD_DEFAULT, "ANativeWindow_getBuffersTransformHint");
        looked = 1;
    }
    return fn ? (int)fn(w) : -1;
}

/* Decide the AHB size/rotation/FSR mode once, at allocation (driver HELLO).
 * Off unless SE64_PRESENT_AHB_PREROT / SE64_PRESENT_AHB_FSR /
 * SE64_PRESENT_AHB_OUT_SIZE asks for it. */
static void se64_ahb_prerot_decide_locked(void) {
    int req = se64_ahb_prerot_request(getenv("SE64_PRESENT_AHB_PREROT"));
    int hint = req == SE64_AHB_PREROT_AUTO ? se64_ahb_transform_hint(g_ahb.window) : -1;
    int dplus = __atomic_load_n(&g_ahb.display_rot_plus1, __ATOMIC_ACQUIRE);
    int display_rot = (dplus >= 1 && dplus <= 4) ? (dplus - 1) : SE64_DISPLAY_ROT_UNKNOWN;
    const char* fsr_env = getenv("SE64_PRESENT_AHB_FSR");
    const char* out_env = getenv("SE64_PRESENT_AHB_OUT_SIZE");
    int out_rc;
    g_ahb.rot = se64_ahb_prerot_choose_with_display(req, hint, display_rot);
    g_ahb.buffer_transform = se64_ahb_prerot_buffer_transform(g_ahb.rot);
    out_rc = se64_ahb_choose_output(g_ahb.st.frame_w, g_ahb.st.frame_h, g_ahb.rot, fsr_env, out_env,
                                    &g_ahb.out_w, &g_ahb.out_h, &g_ahb.buf_w, &g_ahb.buf_h,
                                    &g_ahb.fsr_mode, &g_ahb.use_fsr_tag);
    /* nt85: Always arm single-pass FSR1 shader path (fsr_mode=0 bilinear when native 1:1)
     * so Zero-FPS-Cost Cinematic Color Grading can be toggled LIVE at any resolution, including 1080p native. */
    if (!g_ahb.use_fsr_tag && se64_ahb_env_default_on("SE64_COLOR_GRADE_LIVE")) {
        g_ahb.use_fsr_tag = 1;
        g_ahb.fsr_mode = SE64_PRESENT_AHB_FSR_OFF;
    }
    if (out_rc < 0)
        LOGW("SE64_PRESENT_AHB_OUT_SIZE='%s' rejected for src=%ux%u; falling back to %ux%u",
             out_env ? out_env : "", g_ahb.st.frame_w, g_ahb.st.frame_h, g_ahb.out_w, g_ahb.out_h);
    if (req != SE64_AHB_PREROT_OFF || g_ahb.use_fsr_tag)
        LOGI("prerot request=%d hint=%d display_rot=%d stretch=%d window=%p -> rot=%u buffer_transform=%d fsr=%u src=%ux%u out=%ux%u ahb=%ux%u",
             req, hint, display_rot, g_ahb.stretch, (void*)g_ahb.window, g_ahb.rot, (int)g_ahb.buffer_transform,
             g_ahb.fsr_mode, g_ahb.st.frame_w, g_ahb.st.frame_h, g_ahb.out_w, g_ahb.out_h, g_ahb.buf_w, g_ahb.buf_h);
}

/* Perform the actions the state machine asked for. Caller holds g_ahb.mutex;
 * the NDK calls here never call back into us synchronously (OnComplete runs on
 * a framework thread and takes the mutex itself). */
static void se64_ahb_do_actions_locked(unsigned a) {
    int sock = g_ahb.app_sock;

    if (a & SE64_AHB_AC_RELEASE_WIN) {
        if (g_ahb.window) {
            ANativeWindow_release(g_ahb.window);
            if (g_ahb.rate_window == g_ahb.window) g_ahb.rate_window = NULL; /* pointer may be reused */
            g_ahb.window = NULL;
        }
    }
    if (a & SE64_AHB_AC_ACQUIRE_WIN) {
        g_ahb.window = (ANativeWindow*)g_ahb.st.acquire_win;
        if (g_ahb.window) ANativeWindow_acquire(g_ahb.window);
    }
    if (a & SE64_AHB_AC_DESTROY_CTRL) {
        if (g_ahb.control) {
            ASurfaceControl_release(g_ahb.control);
            g_ahb.control = NULL;
        }
        g_ahb.surface_ok = 0;
        g_ahb.prev_slot = -1;
        g_ahb.display_voted = 0; /* pace120: the next control needs its own vote */
    }
    if (a & SE64_AHB_AC_ALLOC) {
        int ok;
        se64_ahb_prerot_decide_locked();
        ok = se64_ahb_alloc_buffers_locked(g_ahb.buf_w, g_ahb.buf_h);
        if (!ok) se64_ahb_release_buffers_locked();
        a |= se64_ahb_state_alloc_result(&g_ahb.st, ok);
    }
    if (a & SE64_AHB_AC_CREATE_CTRL) {
        ASurfaceControl* c = NULL;
        if (g_ahb.window) c = ASurfaceControl_createFromWindow(g_ahb.window, "se64_ahb");
        if (c) {
            g_ahb.control = c;
            g_ahb.display_voted = 0;
            g_ahb.surface_ok = 1;
            g_ahb.prev_slot = -1;
            LOGI("surface control created (window=%p)", (void*)g_ahb.window);
        } else {
            LOGW("ASurfaceControl_createFromWindow failed (window=%p)", (void*)g_ahb.window);
        }
        a |= se64_ahb_state_control_result(&g_ahb.st, c != NULL);
    }
    if (a & SE64_AHB_AC_CONFIG) se64_ahb_send_config_locked();
    if (a & SE64_AHB_AC_MODE0) se64_ahb_send_mode_locked(sock, 0);
    if (a & SE64_AHB_AC_MODE1) se64_ahb_send_mode_locked(sock, 1);
}

static void* se64_ahb_presenter(void* arg) {
    int sock;
    (void)arg;
    pthread_mutex_lock(&g_ahb.mutex);
    sock = g_ahb.app_sock;
    pthread_mutex_unlock(&g_ahb.mutex);

    while (sock >= 0 && !__atomic_load_n(&g_ahb.stop_requested, __ATOMIC_ACQUIRE)) {
        struct pollfd pfd;
        int rc;
        pfd.fd = sock;
        pfd.events = POLLIN;
        rc = poll(&pfd, 1, 250);
        if (__atomic_load_n(&g_ahb.stop_requested, __ATOMIC_ACQUIRE)) break;
        if (rc < 0) {
            if (errno == EINTR) continue;
            LOGW("poll: %s", strerror(errno));
            break;
        }
        if (!(pfd.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) continue;
        if (pfd.revents & POLLNVAL) break;
        for (;;) {
            Se64PresentAhbMessage m, d;
            ssize_t n;
            int fence = -1;
            char cbuf[CMSG_SPACE(sizeof(int))];
            struct iovec iov;
            struct msghdr msg;
            memset(&msg, 0, sizeof msg);
            iov.iov_base = &m;
            iov.iov_len = sizeof m;
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = cbuf;
            msg.msg_controllen = sizeof cbuf;
            do { n = recvmsg(sock, &msg, MSG_DONTWAIT); } while (n < 0 && errno == EINTR);
            if (n == 0) {
                /* prerot1 fix: a driver that disarmed without BYE (or crashed)
                 * must not leave a stale layer above the frame-shm picture */
                LOGI("driver closed the AHB socket");
                pthread_mutex_lock(&g_ahb.mutex);
                se64_ahb_do_actions_locked(se64_ahb_state_event(&g_ahb.st, SE64_AHB_EV_BYE, NULL));
                pthread_mutex_unlock(&g_ahb.mutex);
                sock = -1;
                break;
            }
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                LOGW("recvmsg: %s", strerror(errno));
                sock = -1;
                break;
            }
            if (msg.msg_controllen) {
                struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
                for (; c; c = CMSG_NXTHDR(&msg, c)) {
                    if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS &&
                        c->cmsg_len >= CMSG_LEN(sizeof(int))) {
                        memcpy(&fence, CMSG_DATA(c), sizeof(int));
                        break;
                    }
                }
            }
            if (msg.msg_flags & MSG_TRUNC) {
                /* a datagram larger than the protocol struct: drop it whole */
                if (fence >= 0) close(fence);
                LOGW("oversize AHB datagram dropped (MSG_TRUNC)");
                continue;
            }
            if (!se64_present_ahb_decode(&d, &m, (uint32_t)n, 1)) {
                if (fence >= 0) close(fence);
                LOGW("protocol error op=%u bytes=%zd", m.op, n);
                continue;
            }
            switch (d.op) {
            case SE64_PRESENT_AHB_OP_HELLO:
                pthread_mutex_lock(&g_ahb.mutex);
                LOGI("driver HELLO %ux%u (control=%d)", d.width, d.height, g_ahb.st.control);
                se64_ahb_do_actions_locked(se64_ahb_state_hello(&g_ahb.st, d.width, d.height));
                pthread_mutex_unlock(&g_ahb.mutex);
                break;
            case SE64_PRESENT_AHB_OP_READY:
                pthread_mutex_lock(&g_ahb.mutex);
                se64_ahb_do_actions_locked(se64_ahb_state_event(&g_ahb.st, SE64_AHB_EV_READY, NULL));
                pthread_mutex_unlock(&g_ahb.mutex);
                LOGI("driver READY %ux%u", d.width, d.height);
                break;
            case SE64_PRESENT_AHB_OP_FRAME:
                pthread_mutex_lock(&g_ahb.mutex);
                se64_ahb_show_frame(d.slot, fence);
                fence = -1; /* consumed or closed by show_frame */
                pthread_mutex_unlock(&g_ahb.mutex);
                se64_ahb_perf_tick_frame();
                break;
            case SE64_PRESENT_AHB_OP_STATUS:
                ++g_ahb.status_lines;
                LOGI("driver status presents=%llu drops_ring=%llu drops_send=%llu sent=%llu retired=%llu late=%llu",
                     (unsigned long long)d.presents, (unsigned long long)d.drops_ring,
                     (unsigned long long)d.drops_send, (unsigned long long)d.sent,
                     (unsigned long long)d.retired, (unsigned long long)d.late_release);
                break;
            case SE64_PRESENT_AHB_OP_BYE:
                if (fence >= 0) { close(fence); fence = -1; }
                LOGI("driver BYE (fallback active)");
                pthread_mutex_lock(&g_ahb.mutex);
                se64_ahb_do_actions_locked(se64_ahb_state_event(&g_ahb.st, SE64_AHB_EV_BYE, NULL));
                pthread_mutex_unlock(&g_ahb.mutex);
                break;
            default:
                break;
            }
            if (fence >= 0) { close(fence); fence = -1; }
        }
        if (sock < 0) break;
    }
    if (g_ahb.adpf) {
        se64_perf_adpf_close64(g_ahb.adpf);
        g_ahb.adpf = NULL;
    }
    LOGI("presenter exit shown=%lld status=%lld",
         (long long)g_ahb.shown_frames, (long long)g_ahb.status_lines);
    return NULL;
}

int se64_present_ahb_prepare(void) {
    int fds[2];
    int flags;
    char env[32];
    if (!se64_present_ahb_env_enabled()) return 0; /* disabled: fully inert */
    {
        const char* hz_text = getenv("SE64_DISPLAY_HZ");
        g_ahb.display_hz = se64_ahb_display_hz(hz_text);
        if (g_ahb.display_hz > 0)
            LOGI("pace120 SE64_DISPLAY_HZ=%d: se64_ahb layer + parent window will vote this refresh rate", g_ahb.display_hz);
        else if (g_ahb.display_hz < 0)
            LOGW("pace120 SE64_DISPLAY_HZ='%s' malformed (30..240): no refresh-rate vote", hz_text);
        g_ahb.stretch = se64_ahb_stretch_request(getenv("SE64_PRESENT_AHB_STRETCH"));
        if (g_ahb.stretch)
            LOGI("SE64_PRESENT_AHB_STRETCH=1: non-uniform full-window fill enabled");
        g_ahb.adpf_enabled = se64_ahb_env_default_on("SE64_PERF_ADPF");
        g_ahb.thermal_enabled = se64_ahb_env_default_on("SE64_THERMAL_STEPDOWN");
        g_ahb.adpf_tried = 0;
        g_ahb.thermal_step = 0;
        g_ahb.thermal_cool_streak = 0;
        g_ahb.last_frame_ns = 0;
        g_ahb.last_thermal_ns = 0;
        {
            const char* cap = getenv("SE64_PRESENT_FPS_CAP");
            g_ahb.base_fps = (cap && *cap) ? (uint32_t)strtoul(cap, NULL, 10) : 0u;
            if (g_ahb.base_fps > 240u) g_ahb.base_fps = 0u;
        }
        LOGI("nt85 perf init adpf=%d thermal_stepdown=%d base_fps=%u",
             g_ahb.adpf_enabled, g_ahb.thermal_enabled, g_ahb.base_fps);
    }
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds) != 0) {
        LOGW("socketpair failed: %s", strerror(errno));
        return -1;
    }
    /* the driver end must survive execv */
    flags = fcntl(fds[1], F_GETFD, 0);
    if (flags < 0 || fcntl(fds[1], F_SETFD, flags & ~FD_CLOEXEC) != 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    g_ahb.app_sock = fds[0];
    g_ahb.child_fd = fds[1];
    __atomic_store_n(&g_ahb.stop_requested, 0, __ATOMIC_RELEASE);
    se64_ahb_state_init(&g_ahb.st, 1);
    snprintf(env, sizeof env, "%d", fds[1]);
    setenv("SE64_PRESENT_AHB_FD", env, 1);
    LOGI("AHB socketpair prepared child_fd=%d", fds[1]);
    return 1;
}

/* present3: the window may legitimately be NULL here (SDL surface not yet
 * created at driver start). The presenter thread starts anyway; the app event
 * loop keeps feeding observed window identities through
 * se64_present_ahb_window_update until a real surface control exists. */
int se64_present_ahb_start(void* anative_window) {
    unsigned a;
    if (!g_ahb.st.prepared || g_ahb.app_sock < 0) return 0;
    pthread_mutex_lock(&g_ahb.mutex);
    a = se64_ahb_state_event(&g_ahb.st, SE64_AHB_EV_START, anative_window);
    if (a & SE64_AHB_AC_START_THREAD) {
        if (pthread_create(&g_ahb.thread, NULL, se64_ahb_presenter, NULL) != 0) {
            LOGW("presenter thread failed: closing the AHB socket (driver stays on frame-shm)");
            /* no presenter => nobody could ever read HELLO or publish MODE:
             * close our end so the driver's arm sees a dead socket and the
             * frame-shm path keeps running untouched */
            close(g_ahb.app_sock);
            g_ahb.app_sock = -1;
            unsetenv("SE64_PRESENT_AHB_FD");
            se64_ahb_do_actions_locked(se64_ahb_state_event(&g_ahb.st, SE64_AHB_EV_STOP, NULL));
            pthread_mutex_unlock(&g_ahb.mutex);
            return -1;
        }
        g_ahb.thread_running = 1;
    }
    se64_ahb_do_actions_locked(a & ~(unsigned)SE64_AHB_AC_START_THREAD);
    pthread_mutex_unlock(&g_ahb.mutex);
    LOGI("presenter started window=%p%s", anative_window,
         anative_window ? "" : " (pending; will attach when SDL has a surface)");
    return 0;
}

void se64_present_ahb_background(void) {
    if (!g_ahb.st.prepared) return;
    pthread_mutex_lock(&g_ahb.mutex);
    se64_ahb_do_actions_locked(se64_ahb_state_event(&g_ahb.st, SE64_AHB_EV_BACKGROUND, NULL));
    pthread_mutex_unlock(&g_ahb.mutex);
}

/* Feeds the currently observed window identity (NULL = none/gone). Called from
 * the app event loop and the SDL_APP_* handlers; safe to call as often as the
 * caller likes - identical observations are no-ops. */
void se64_present_ahb_window_update(void* anative_window) {
    if (!g_ahb.st.prepared) return;
    pthread_mutex_lock(&g_ahb.mutex);
    se64_ahb_do_actions_locked(se64_ahb_state_event(&g_ahb.st, SE64_AHB_EV_WINDOW, anative_window));
    pthread_mutex_unlock(&g_ahb.mutex);
}

/* Re-entry after pause: SDL re-publishes the (possibly new) ANativeWindow
 * here; the state machine rebuilds the control and re-publishes MODE. */
void se64_present_ahb_foreground(void* anative_window) {
    se64_present_ahb_window_update(anative_window);
}

/* Same window, new size: the next FRAME recomputes the letterbox (kept from
 * present1/present2 for the SIZE_CHANGED hook). */
void se64_present_ahb_window_changed(void* anative_window) {
    if (!g_ahb.st.prepared) return;
    pthread_mutex_lock(&g_ahb.mutex);
    se64_ahb_do_actions_locked(se64_ahb_state_event(&g_ahb.st, SE64_AHB_EV_WINDOW, anative_window));
    pthread_mutex_unlock(&g_ahb.mutex);
}

/* For the app event loop: 1 while the AHB path is armed (profile enabled and
 * socketpair exported). 0 = no polling needed at all. */
int se64_present_ahb_armed(void) {
    return g_ahb.st.prepared;
}

/* For the app event loop: 1 while an AHB surface control exists (the poll can
 * slow down then). */
int se64_present_ahb_attached(void) {
    int attached;
    if (!g_ahb.st.prepared) return 0;
    pthread_mutex_lock(&g_ahb.mutex);
    attached = g_ahb.st.control;
    pthread_mutex_unlock(&g_ahb.mutex);
    return attached;
}

void se64_present_ahb_parent_after_fork(void) {
    if (!g_ahb.st.prepared) return;
    pthread_mutex_lock(&g_ahb.mutex);
    if (g_ahb.child_fd >= 0) {
        close(g_ahb.child_fd);
        g_ahb.child_fd = -1;
    }
    pthread_mutex_unlock(&g_ahb.mutex);
}

void se64_present_ahb_stop(void) {
    if (!g_ahb.st.prepared) return;
    __atomic_store_n(&g_ahb.stop_requested, 1, __ATOMIC_RELEASE);
    pthread_mutex_lock(&g_ahb.mutex);
    se64_ahb_do_actions_locked(se64_ahb_state_event(&g_ahb.st, SE64_AHB_EV_STOP, NULL));
    if (g_ahb.child_fd >= 0) {
        shutdown(g_ahb.child_fd, SHUT_RDWR);
        close(g_ahb.child_fd);
        g_ahb.child_fd = -1;
    }
    if (g_ahb.app_sock >= 0) {
        shutdown(g_ahb.app_sock, SHUT_RDWR);
        close(g_ahb.app_sock);
        g_ahb.app_sock = -1;
    }
    pthread_mutex_unlock(&g_ahb.mutex);
    if (g_ahb.thread_running) {
        pthread_join(g_ahb.thread, NULL);
        g_ahb.thread_running = 0;
    }
    pthread_mutex_lock(&g_ahb.mutex);
    if (g_ahb.window) {
        ANativeWindow_release(g_ahb.window);
        g_ahb.window = NULL;
    }
    se64_ahb_release_buffers_locked();
    pthread_mutex_unlock(&g_ahb.mutex);
    unsetenv("SE64_PRESENT_AHB_FD");
}
