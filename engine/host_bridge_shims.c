/* HOST-contract link shims (se64-glm-ehdriver): the device-only DXVK/D3D11
 * guest-bridge entry points (d3d11/dxgi_guest_api.cpp, built from the private
 * DXVK tree for the DEVICE link only) are outside the EH profile; the EH
 * contract never dispatches these thunk targets.  Each shim is an explicit
 * stop so any accidental call fails loudly.  The ARM64 link of the same
 * generated driver uses the REAL bridge libraries (se64-cx-armcurrent/lib). */
#include "runtime.h"
#include "d3d11/dxgi_guest_api.h"
#include "d3d11/guest_bridge_api.h"

int se_d3d11_create_swapchain_import(SeCpu*p0,SeD3D11GuestProvider*p1,void*native_adapter,uint64_t guest_adapter,void*native_window,uint64_t guest_window){return SE_TARGET;}
int se_d3d11_guest_dispatch(SeCpu*p0,SeD3D11GuestProvider*p1,uint64_t thunk){return SE_TARGET;}
int se_d3d11_probe_buffer_bytes(SeCpu*p0,SeD3D11GuestProvider*p1,uint64_t guest_buffer,const uint8_t*expected,uint32_t bytes){return SE_TARGET;}
int se_d3d11_probe_buffer_description(SeCpu*p0,SeD3D11GuestProvider*p1,uint64_t guest_buffer,uint32_t description[6]){return SE_TARGET;}
int se_d3d11_probe_texture1d_bytes(SeCpu*p0,SeD3D11GuestProvider*p1,uint64_t guest_texture,const uint8_t*expected,uint32_t bytes){return SE_TARGET;}
int se_d3d11_probe_texture1d_description(SeCpu*p0,SeD3D11GuestProvider*p1,uint64_t guest_texture,uint32_t description[8]){return SE_TARGET;}
int se_d3d11_probe_texture2d_bc1_mip_bytes(SeCpu*p0,SeD3D11GuestProvider*p1,uint64_t guest_texture,uint32_t mip,const uint8_t*expected,uint32_t count){return SE_TARGET;}
int se_d3d11_probe_texture2d_description(SeCpu*p0,SeD3D11GuestProvider*p1,uint64_t guest_texture,uint32_t description[11]){return SE_TARGET;}
int se_d3d11_probe_texture_pixels(SeCpu*p0,SeD3D11GuestProvider*p1,uint64_t guest_texture,const uint8_t*expected_RGBA,uint32_t bytes){return SE_TARGET;}
int se_d3d11_provider_initialize(SeCpu*p0,SeD3D11GuestProvider*p1){return SE_TARGET;}
SeD3D11GuestProvider* se_d3d11_provider_new(uint64_t guest_proxy_base){return 0;}
int se_d3d11_provider_set_mapping(SeD3D11GuestProvider*p0,const SeD3D11GuestMapping*p1){return SE_TARGET;}
void* se_dxgi_adapter_native(SeCpu*p0,SeDxgiGuestProvider*p1,uint64_t guest_adapter){return 0;}
int se_dxgi_create_factory_import(SeCpu*p0,SeDxgiGuestProvider*p1){return SE_TARGET;}
int se_dxgi_guest_dispatch(SeCpu*p0,SeDxgiGuestProvider*p1,uint64_t thunk){return SE_TARGET;}
int se_dxgi_provider_bind_window(SeCpu*p0,SeDxgiGuestProvider*p1,uint64_t guest_window,void*native_window_p3){return SE_TARGET;}
int se_dxgi_provider_initialize(SeCpu*p0,SeDxgiGuestProvider*p1){return SE_TARGET;}
SeDxgiGuestProvider* se_dxgi_provider_new(uint64_t guest_base){return 0;}
