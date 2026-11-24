/* SE64_PRESENT_AHB app side (R21 present1, reworked in present3): the
 * socketpair owner and the ASurfaceControl presenter thread of libmain.
 * Armed only when the profile sets SE64_PRESENT_AHB=1 (allow-listed);
 * everything else is inert.
 *
 * Display path: the driver's AHB frames are posted as a child layer of the
 * SDL window's ANativeWindow (fit-centre letterbox identical to
 * Se64TouchMap.framePoint's geometry, so the touch overlay maps taps onto the
 * same on-screen pixels as the frozen shm view did). While this layer is
 * active the driver keeps frame-shm.bin header-only, so Se64FrameView stays
 * transparent (see the driver hook: se64_ahb_write_shm_header_stub).
 *
 * present3: the ANativeWindow may not exist when the driver starts (SDL
 * publishes it only after surfaceChanged, and it goes NULL again whenever the
 * surface is destroyed). The presenter therefore starts without a window and
 * attaches later: call se64_present_ahb_window_update() with the window
 * identity the app observes (SDL_GetWindowWMInfo -> info.info.android.window,
 * NULL = none) from the event loop; the tested state machine in
 * se64_present_ahb_state64.h keeps the driver in MODE(0) (frame-shm) until a
 * surface control exists, and never presents into a dead surface.
 *
 * Slot recycling: a buffer's framework ref is released when the NEXT
 * transaction replaces it; the presenter therefore sends RELEASED(slot) for
 * the PREVIOUS slot in each OnComplete callback (NDK surface_control.h
 * documents exactly this guarantee). A lost RELEASED is recovered by the
 * driver's 2 s slot watchdog.
 */
#ifndef SE64_PRESENT_AHB_APP_H
#define SE64_PRESENT_AHB_APP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Profile gate: exactly "1" arms the path. */
int se64_present_ahb_env_enabled(void);

/* Before fork: create the socketpair and export SE64_PRESENT_AHB_FD for the
 * driver exec. Returns 1 = prepared, 0 = not enabled (fully inert),
 * -1 = enabled but the socketpair could not be created. */
int se64_present_ahb_prepare(void);

/* Start the presenter thread. anative_window may be NULL: the presenter then
 * waits for se64_present_ahb_window_update() to hand it a surface. Returns 0
 * when the presenter runs (or was already running), -1 when the thread could
 * not be created (the socket is closed so the driver never arms). */
int se64_present_ahb_start(void* anative_window);

/* SDL lifecycle hooks (called from the app's event loop). */
void se64_present_ahb_background(void);
void se64_present_ahb_foreground(void* anative_window);

/* Feed the currently observed window identity (NULL = none/gone). Repeat
 * calls with the same value are no-ops; a change re-attaches; NULL detaches
 * and puts the driver back on frame-shm. */
void se64_present_ahb_window_update(void* anative_window);

/* Kept from present1/present2 (SDL_WINDOWEVENT_SIZE_CHANGED hook): same
 * window, new size - the next FRAME recomputes the letterbox. */
void se64_present_ahb_window_changed(void* anative_window);

/* 1 while an AHB surface control exists (lets the caller slow its poll). */
int se64_present_ahb_attached(void);

/* 1 while the AHB path is armed at all (0 = the caller need not poll). */
int se64_present_ahb_armed(void);

/* Record the Android Display.getRotation() (Surface.ROTATION_0..3, -1 = unknown).
 * Safe to call at any time, including before se64_present_ahb_prepare(). Used
 * as fallback for SE64_PRESENT_AHB_PREROT=1 (auto) when the BLAST window
 * transform hint is unavailable (-1). */
void se64_present_ahb_set_display_rotation(int display_rot);

/* Close the child's end of the socketpair in the parent process right after
 * fork() so the FD is not leaked and driver exit triggers EOF/POLLHUP. */
void se64_present_ahb_parent_after_fork(void);

/* nt85: Register the driver child PID & perf-ctl SHM path for ADPF whole-frame
 * boost and thermal headroom step-down (60 -> 40 -> 30 FPS). */
void se64_present_ahb_set_perf_target(int driver_pid, const char* perf_ctl_shm_path);

/* App shutdown. */
void se64_present_ahb_stop(void);

#ifdef __cplusplus
}
#endif

#endif
