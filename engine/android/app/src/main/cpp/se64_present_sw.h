#ifndef SE64_ANDROID_PRESENT_SW_H
#define SE64_ANDROID_PRESENT_SW_H
/* Software fallback present path for the M3 shell (no GPU required).
 * The row helper is pure so the HOST check can verify it without Android. */
#ifdef __cplusplus
extern "C" {
#endif


/* Returns 1 when a frame was posted to the real ANativeWindow, 0 on failure. */
int se64_sw_present_frame(void *anative_window, unsigned frame);

#ifdef __cplusplus
}
#endif
#endif
