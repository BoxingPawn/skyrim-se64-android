#ifndef SE64_ANDROID_PRESENT_ROW_H
#define SE64_ANDROID_PRESENT_ROW_H
/* Pure present-row helper, Android-free so the HOST check
 * (check_android_present64.c) can verify it without the NDK. */
#ifdef __cplusplus
extern "C" {
#endif

void se64_sw_fill_row(unsigned *dst, int width, unsigned frame);

#ifdef __cplusplus
}
#endif
#endif
