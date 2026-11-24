/* Native DXGI factory bootstrap for the generated C dispatcher. */
#ifndef SE64_DXGI_GUEST_API_H
#define SE64_DXGI_GUEST_API_H
#include "../runtime.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SeDxgiGuestProvider SeDxgiGuestProvider;
SeDxgiGuestProvider*se_dxgi_provider_new(uint64_t guest_base);
void se_dxgi_provider_destroy(SeDxgiGuestProvider*);
int se_dxgi_provider_initialize(SeCpu*,SeDxgiGuestProvider*);
int se_dxgi_provider_bind_window(SeCpu*,SeDxgiGuestProvider*,uint64_t guest_window,void*native_window);
/* Explicit single logical 1080p desktop for an owned headless window. Only
 * native EnumOutputs(0)==NOT_FOUND uses it; native errors/physical outputs
 * otherwise retain their actual result. Configure before factory creation.
 * Output IUnknown identity/refcounts and its native adapter pin are owned by
 * this provider. Unsupported output operations remain explicit stops. */
int se_dxgi_provider_headless_output(SeCpu*,SeDxgiGuestProvider*,uint32_t enabled);
int se_dxgi_create_factory_import(SeCpu*,SeDxgiGuestProvider*);
int se_dxgi_guest_dispatch(SeCpu*,SeDxgiGuestProvider*,uint64_t thunk);
/* Borrowed native pointer for another native provider under the same gate.
 * Never store this value into SeCpu/guest memory; provider owns its lifetime. */
void*se_dxgi_adapter_native(SeCpu*,SeDxgiGuestProvider*,uint64_t guest_adapter);
#ifdef __cplusplus
}
#endif
#endif
