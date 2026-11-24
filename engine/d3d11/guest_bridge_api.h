/* C ABI for the translated C dispatcher. Provider pointers stay on the native
 * side; only explicit guest virtual addresses go into translated state.
 * The embedding process serializes dispatch and owns the provider lifetime.
 */
#ifndef SE64_D3D11_GUEST_BRIDGE_API_H
#define SE64_D3D11_GUEST_BRIDGE_API_H
#include "../runtime.h"
#include "guest_mapping.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SeD3D11GuestProvider SeD3D11GuestProvider;
SeD3D11GuestProvider*se_d3d11_provider_new(uint64_t guest_proxy_base);
void se_d3d11_provider_destroy(SeD3D11GuestProvider*);
int se_d3d11_provider_set_mapping(SeD3D11GuestProvider*,const SeD3D11GuestMapping*);
int se_d3d11_provider_initialize(SeCpu*,SeD3D11GuestProvider*);
int se_d3d11_provider_live(const SeD3D11GuestProvider*);
int se_d3d11_create_device_import(SeCpu*,SeD3D11GuestProvider*);
int se_d3d11_create_swapchain_import(SeCpu*,SeD3D11GuestProvider*,void*native_adapter,uint64_t guest_adapter,void*native_window,uint64_t guest_window);
int se_d3d11_guest_dispatch(SeCpu*,SeD3D11GuestProvider*,uint64_t thunk);
int se_d3d11_guest_dispatch_scoped64(SeCpu*,SeD3D11GuestProvider*,uint64_t thunk); /* libcdiet gate scope (turn-free route cls 1 only) */
/* R21 se64-glm-d3dcost1: opt-in per-method dispatch census. SE64_D3D11_PROF=1 arms per-(role,slot)
 * call counters + wall-ns accumulation inside the bridge (default OFF = the unchanged dispatch,
 * byte-identical). se_d3d11_prof_report64 prints the table to stderr in driver-log-parseable
 * "d3d11prof role=<r> slot=<s> calls=<n> ns=<t> avg_ns=<a>" lines (total line d3d11prof_end).
 * When the option is armed at provider creation, the report also dumps once at process exit, so
 * a device run needs no driver change: the table lands in the captured driver log. The counters
 * are written under the embedding's bridge mutex (the same serialization the bridge state uses). */
void se_d3d11_prof_report64(SeD3D11GuestProvider*);
/* Returns 1 when the census is armed for this provider. */
int se_d3d11_prof_armed64(const SeD3D11GuestProvider*);
int se_d3d11_fast_flags64(const SeD3D11GuestProvider*); /* R21 hotpath3: bit0 = fastobj (SE64_D3D11_FASTOBJ / se64.fastobj or FASTDISP), bit1 = fastdisp (memo) */
/* R21 se64-glm-d3dtf2/d3dtf4/d3dtf5: turn-free Map/Unmap fast path for the '2b' bridge route.
 * d3dtf4: se_d3d11_tf_probe64 is called WITHOUT the bridge mutex: it applies only the pure
 * guest-argument predicates (the cheap per-target class knowledge + the arg values), so a Map the
 * fast path can never serve declines before any bridge work, native call or lock.
 * d3dtf5 (the Odin O2 boot law - the route must DECLINE, never FAIL): the admit also declines a Map
 * that has no revivable own window over a saturated table BEFORE any native call.
 * The embedding calls the rest with its bridge mutex held; tf_admit64 may run with the process
 * turn still lazily held (same lock order as the turn-bound dispatch bracket), the serve calls run
 * turn-free. They never touch the shared region registry: a call that would publish or revoke is
 * declined or parked. tf_admit64 returns 0 = declined (turn-bound path serves it),
 * 1 = buffer Unmap admitted, 2 = buffer Map candidate (the serve revives the resource's own stale
 * window, takes over an equal-bytes stale window at the returned slice, or parks).
 * tf_unmap64 returns 0 = served, 1 = DECLINED cleanly (the serve-side re-verify raced away between
 * the admit mutex section and the serve section - no state touched; the caller falls back to the
 * unchanged turn-bound body, never a stop), else an error code.
 * tf_map64 *outcome: 0 = served turn-free, 1 = parked in carry (complete under the re-taken turn
 * with tf_map_complete64), 2 = declined cleanly (no state, no native call).
 * carry is uint64_t[10], owned by the caller's stack (carry[9] is the completion status:
 * 0 = publish, 1 = FAILED(hr) reclaim tail, 2 = null-pData reclaim+Unmap+stop tail). */
int se_d3d11_tf_probe64(SeCpu*,SeD3D11GuestProvider*,uint64_t thunk);
int se_d3d11_tf_admit64(SeCpu*,SeD3D11GuestProvider*,uint64_t thunk);
int se_d3d11_tf_unmap64(SeCpu*,SeD3D11GuestProvider*,uint64_t thunk);
int se_d3d11_tf_map64(SeCpu*,SeD3D11GuestProvider*,uint64_t thunk,uint64_t carry[10],int*outcome);
int se_d3d11_tf_map_complete64(SeCpu*,SeD3D11GuestProvider*,uint64_t carry[10]);
/* R21 bridgefast1: admit + serve in ONE caller-held bridge-mutex section (lean route, se64.bridgelean). *kind 1 Unmap / 2 Map, *outcome as tf_map64. */
int se_d3d11_tf_lean64(SeCpu*,SeD3D11GuestProvider*,uint64_t thunk,uint64_t carry[10],int*outcome,int*kind);
/* Real ANativeWindow WSI registration (implemented in platform_se64.cpp inside
 * the native D3D11 library). The Android embedder registers the activity's
 * ANativeWindow before the original CreateSwapChain call; with
 * SE64_ANDROID_WINDOW=1 the bridge routes the swapchain through the donor's
 * VK_KHR_android_surface path. Weak in the bridge so the fake-provider HOST
 * adapter test links without the native library. */
void se_d3d11_set_android_window(void* anative_window, uint32_t width, uint32_t height);
void se_d3d11_clear_android_window(void);
int se_d3d11_android_window_active(void);
/* Weak: a native D3D11 library without platform_se64.cpp leaves it null and the
 * android window profile stops explicitly; headless never calls it. */
void* se_d3d11_android_window_begin(uint32_t width, uint32_t height) __attribute__((weak));
#ifdef SE64_D3D11_PROBE_READBACK
int se_d3d11_probe_texture2d_bc1_mip_bytes(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_texture,uint32_t mip,const uint8_t*expected,uint32_t count);
int se_d3d11_probe_texture_bc_subresource_bytes(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_texture,uint32_t mip,uint32_t layer,const uint8_t*expected,uint32_t count);
int se_d3d11_probe_pipeline(SeCpu*,SeD3D11GuestProvider*,unsigned which,uint32_t value,uint64_t guest_object,uint32_t*extra);
int se_d3d11_probe_om_targets(SeCpu*,SeD3D11GuestProvider*,const uint64_t*rtv_guests,uint32_t count,uint64_t dsv_guest);
int se_d3d11_probe_dsv_texel(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_view,float*depth,uint32_t*stencil);
int se_d3d11_probe_texture2d_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_texture,uint32_t description[11]);
int se_d3d11_probe_texture1d_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_texture,uint32_t description[8]);
int se_d3d11_probe_texture1d_bytes(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_texture,const uint8_t*expected,uint32_t bytes);
int se_d3d11_probe_texture_upload_bytes(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_texture,uint32_t subresource,const uint8_t*expected,uint32_t bytes);
int se_d3d11_probe_frame_latency(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_dxgi_device1,uint32_t*latency);
int se_d3d11_probe_query_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_query,uint32_t description[3]);
int se_d3d11_probe_buffer_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_buffer,uint32_t description[6]);
int se_d3d11_probe_rasterizer_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_state,uint32_t description[10]);
int se_d3d11_probe_depth_state_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_state,uint32_t description[13]);
int se_d3d11_probe_blend_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_blend,uint32_t description[66]);
int se_d3d11_probe_sampler_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_sampler,uint32_t description[13]);
int se_d3d11_probe_rtv_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_view,uint32_t description[5]);
int se_d3d11_probe_uav_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_view,uint32_t description[5]);
int se_d3d11_probe_dsv_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_view,uint32_t description[6]);
int se_d3d11_probe_srv_description(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_view,uint32_t description[6]);
int se_d3d11_probe_swapchain_present(SeD3D11GuestProvider*,void*native_window,uint32_t width,uint32_t height);
int se_d3d11_probe_backbuffer_color(SeD3D11GuestProvider*,const uint8_t expected_RGBA[4]);
int se_d3d11_probe_texture_pixels(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_texture,const uint8_t*expected_RGBA,uint32_t bytes);
int se_d3d11_probe_texture_subresource_pixels(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_texture,uint32_t mip,uint32_t layer,const uint8_t*expected,uint32_t bytes);
int se_d3d11_probe_texture_color(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_texture,const uint8_t expected_RGBA[4]);
int se_d3d11_probe_texture_subresource_color(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_texture,uint32_t mip,uint32_t layer,const uint8_t expected_RGBA[4]);
int se_d3d11_probe_buffer_bytes(SeCpu*,SeD3D11GuestProvider*,uint64_t guest_buffer,const uint8_t*expected,uint32_t bytes);
#endif
#ifdef __cplusplus
}
#endif
#endif
