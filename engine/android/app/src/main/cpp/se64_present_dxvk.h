#ifndef SE64_ANDROID_PRESENT_DXVK_H
#define SE64_ANDROID_PRESENT_DXVK_H
/* Headless DXVK path for the M3 shell: the verified offscreen probe backend
 * (D3D11 hardware device, no Vulkan window surface) renders into an offscreen
 * R8G8B8A8 target, is read back through a CPU-visible staging texture exactly
 * like the donor probes, and the rows are blitted to the real ANativeWindow.
 * Enabled only when the private DXVK libraries are provided at build time
 * (CMake -DSE64_ANDROID_DXVK=ON); otherwise the shell uses the software path. */
#ifdef __cplusplus
extern "C" {
#endif

int se64_dxvk_init(void);
int se64_dxvk_present_frame(void *anative_window, unsigned frame);
const char *se64_dxvk_status(void);

#ifdef __cplusplus
}
#endif
#endif
