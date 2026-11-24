/* Observed bink2w64 sound-system setup under a declared "dsound.dll absent"
 * host profile, following the shipped bink2w64.dll code paths:
 * BinkOpenDirectSound(0) caches param0, LoadLibraryA("dsound.dll") fails
 * (LastError ERROR_MOD_NOT_FOUND) and it returns NULL; BinkSetSoundSystem
 * records the open function, calls it and returns (result != NULL), i.e.0.
 * No DirectSound object, Bink decode, playback or audio track is claimed.
 * A caller-supplied IDirectSound, another open function, or a second open
 * function after one was recorded stops instead of inventing behavior. */
#ifndef SE64_BINK64_H
#define SE64_BINK64_H
#include "crt.h"
#include "win64.h"
typedef struct{
 uint64_t open_direct_sound_thunk;/* guest address of the BinkOpenDirectSound import thunk */
 uint64_t open_function,open_result;/* bink2w64 0x180058018 / 0x180058028 */
 uint64_t direct_sound_param;/* 0x18004d140; ~0 until first open */
 uint32_t direct_sound_requested;/* 0x1800580c8 */
 uint32_t dsound_load_attempts;
}SeBink64;
static inline void se_bink_init(SeBink64*b,uint64_t open_direct_sound_thunk){
 *b=(SeBink64){.open_direct_sound_thunk=open_direct_sound_thunk,.direct_sound_param=~UINT64_C(0)};
}
/* Body of BinkOpenDirectSound(param) without the return; returns the open
 * routine pointer (always0 in this profile) or sets c->error. */
static inline uint64_t se_bink_open_direct_sound(SeCpu*c,SeBink64*b,uint64_t param){
 if(param){c->error=SE_TARGET;return 0;}/* caller-provided IDirectSound: unsupported */
 if(b->direct_sound_param!=~UINT64_C(0)&&b->direct_sound_param!=param){c->error=SE_TARGET;return 0;}
 b->direct_sound_param=param;b->direct_sound_requested=1;
 ++b->dsound_load_attempts;se_win_error(c,126);/* LoadLibraryA("dsound.dll") failed */
 return 0;
}
static inline int se_bink_open_direct_sound_import(SeCpu*c,SeBink64*b){
 uint64_t param=se_winarg(c,0);if(c->error)return c->error;
 SeCpu probe=*c;(void)se_load(&probe,c->r[4],8);if(probe.error)return c->error=probe.error;
 uint64_t result=se_bink_open_direct_sound(c,b,param);if(c->error)return c->error;
 return se_crt_return(c,result);
}
static inline int se_bink_set_sound_system_import(SeCpu*c,SeBink64*b){
 uint64_t open=se_winarg(c,0),param=se_winarg(c,1);if(c->error)return c->error;
 SeCpu probe=*c;(void)se_load(&probe,c->r[4],8);if(probe.error)return c->error=probe.error;
 if(!open)return se_crt_return(c,0);
 if(open!=b->open_direct_sound_thunk)return c->error=SE_TARGET;/* guest open callback not bridged */
 if(b->open_function&&b->open_function!=open)return c->error=SE_TARGET;
 SeBink64 saved=*b;uint32_t saved_error=c->last_error;
 uint64_t result=se_bink_open_direct_sound(c,b,param);
 if(c->error){*b=saved;c->last_error=saved_error;return c->error;}
 b->open_function=open;b->open_result=result;
 return se_crt_return(c,result!=0);
}
#endif
