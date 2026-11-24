/* Real C-compiled caller for the shared C++ native provider. */
#include "guest_bridge_api.h"
int se_d3d11_probe_create_from_c(SeCpu*c,SeD3D11GuestProvider*p){return se_d3d11_create_device_import(c,p);}
int se_d3d11_probe_dispatch_from_c(SeCpu*c,SeD3D11GuestProvider*p,uint64_t thunk){return se_d3d11_guest_dispatch(c,p,thunk);}
