#ifndef SE64_ANDROID_DIAGNOSTICS_H
#define SE64_ANDROID_DIAGNOSTICS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Called once the app-private files directory is known. Installs crash handlers
 * and starts the fixed-tag progress reporter. Safe to call more than once. */
int se64_diag_init(const char *files_dir);

/* Generated driver integration points. Call at a basic-block boundary (or
 * less often in fast mode), and after each successful presentation. */
void se64_diag_guest_progress(uint64_t guest_rip, uint64_t guest_steps,
                              uint64_t file_reads, uint64_t frontier);
void se64_diag_presented(void);

/* Optional present-boundary capture. Input is tightly/row-pitch-strided RGBA8.
 * The function writes a PNG only on each SE64_FRAME_PNG_EVERY-th present. */
void se64_diag_capture_rgba(const void *pixels, unsigned width, unsigned height,
                            size_t row_pitch);

#ifdef __cplusplus
}
#endif
#endif
