/* Load/reference only the native, already resident kernel compatibility
 * provider exposed by SeWin. Unknown modules stop: this is not a PE DLL loader.
 * The embedding process owns one shared registry/state. Balanced FreeLibrary
 * releases acquired references without unloading the native linked provider.
 */
#ifndef SE64_KERNEL_MODULE64_H
#define SE64_KERNEL_MODULE64_H
#include "win64.h"
typedef struct{SeWin*registry;uint32_t acquired;}SeKernelModule64;
/* Borrow only the already resident native provider, or the original image
 * for NULL. No reference acquisition and no PE DLL discovery/loading. Only
 * known ASCII aliases are admitted; other modules remain explicit stops. */
static inline int se_kernel_get_module_a_import(SeCpu*c,SeKernelModule64*state){
 uint64_t name=se_winarg(c,0);if(c->error)return c->error;
 if(!state||!state->registry)return c->error=SE_TARGET;
 if(!name)return se_crt_return(c,state->registry->image_base);
 char text[128];unsigned i;
 for(i=0;i<sizeof(text);++i){if(name+i<name)return c->error=SE_MEMORY;uint8_t v=(uint8_t)se_load(c,name+i,1);if(c->error)return c->error;if(v>127)return c->error=SE_TARGET;text[i]=(char)(v>='A'&&v<='Z'?v+32:v);if(!v)break;}
 if(i==sizeof(text))return c->error=SE_TARGET;
 if(strcmp(text,"kernel32")&&strcmp(text,"kernel32.dll")&&strcmp(text,"kernelbase.dll")&&strcmp(text,"api-ms-win-core-synch-l1-2-0.dll"))return c->error=SE_TARGET;
 return se_crt_return(c,SE_WIN_MODULE);
}
static inline int se_kernel_load_library_w_import(SeCpu*c,SeKernelModule64*state){
 uint64_t name=se_winarg(c,0);if(c->error)return c->error;
 if(!name||!state||!state->registry)return c->error=SE_TARGET;
 uint64_t handle=se_win_module(c,state->registry,name);if(c->error)return c->error;
 if(handle!=SE_WIN_MODULE)return c->error=SE_TARGET;
 pthread_mutex_lock(&state->registry->gate);
 if(state->acquired==UINT32_MAX){pthread_mutex_unlock(&state->registry->gate);return c->error=SE_TARGET;}
 ++state->acquired;pthread_mutex_unlock(&state->registry->gate);return se_crt_return(c,handle);
}
static inline int se_kernel_free_library_import(SeCpu*c,SeKernelModule64*state){
 uint64_t handle=se_winarg(c,0);if(c->error)return c->error;
 if(!state||!state->registry||handle!=SE_WIN_MODULE)return c->error=SE_TARGET;
 pthread_mutex_lock(&state->registry->gate);
 if(!state->acquired){pthread_mutex_unlock(&state->registry->gate);return c->error=SE_TARGET;}
 --state->acquired;pthread_mutex_unlock(&state->registry->gate);return se_crt_return(c,1);
}
#endif
