/* Observed startup XInputGetCapabilities: native empty inventory only.
 * A positive/failed native inventory stops; no invented virtual controller,
 * polling, vibration or hotplug/input delivery claim. */
#ifndef SE64_XINPUT_CAPS64_H
#define SE64_XINPUT_CAPS64_H
#include "crt.h"
typedef int(*SeControllerInventory64)(void*);
typedef int(*SeControllerState64)(void*,uint32_t,uint8_t[16]);
typedef int(*SeControllerCaps64)(void*,uint32_t,uint8_t[20]);
/* Vibration provider: -1 explicit stop, 0 absent, 1 delivered, >1 Win32 error. */
typedef int(*SeControllerVibration64)(void*,uint32_t,uint16_t,uint16_t);
static inline int se_xinput_caps_import(SeCpu*c,SeControllerInventory64 inventory,void*context){
 uint32_t user=(uint32_t)se_winarg(c,0),flags=(uint32_t)se_winarg(c,1);uint64_t output=se_winarg(c,2);
 if(c->error)return c->error;
 if(user>=4||flags>1||!inventory)return c->error=SE_TARGET;
 if(!se_ptr(c,output,20,1))return c->error;
 int count=inventory(context);
 if(count!=0)return c->error=SE_TARGET;
 /* XInput returns its error directly, without SetLastError. */
 return se_crt_return(c,1167);
}
/* Observed XInputSetState (XINPUT1_3 ordinal3) with native empty inventory:
 * the4-byte XINPUT_VIBRATION must be readable, no vibration is delivered and
 * ERROR_DEVICE_NOT_CONNECTED is returned directly. Positive inventory stops. */
static inline int se_xinput_set_state_import(SeCpu*c,SeControllerInventory64 inventory,void*context){
 uint32_t user=(uint32_t)se_winarg(c,0);uint64_t vibration=se_winarg(c,1);
 if(c->error)return c->error;
 if(user>=4||!inventory)return c->error=SE_TARGET;
 if(!se_ptr(c,vibration,4,0))return c->error;
 int count=inventory(context);
 if(count!=0)return c->error=SE_TARGET;
 return se_crt_return(c,1167);
}
/* round21:se64-glm-devices XINPUT1_3 ordinal 2 = XInputGetState. With the
 * native empty inventory there is no controller, so the 16-byte XINPUT_STATE
 * (DWORD dwPacketNumber + XINPUT_GAMEPAD) stays untouched and
 * ERROR_DEVICE_NOT_CONNECTED is returned directly, without SetLastError.
 * A positive/failed native inventory stops. */
static inline int se_xinput_get_state_import(SeCpu*c,SeControllerInventory64 inventory,void*context){
 uint32_t user=(uint32_t)se_winarg(c,0);uint64_t state=se_winarg(c,1);
 if(c->error)return c->error;
 if(user>=4||!inventory)return c->error=SE_TARGET;
 if(!se_ptr(c,state,16,1))return c->error;
 int count=inventory(context);
 if(count!=0)return c->error=SE_TARGET;
 return se_crt_return(c,1167);
}
/* Connected mapped-controller profile. The provider builds exact XInput wire
 * bytes from SDL_GameController state; no deadzone is applied here. */
static inline int se_xinput_get_state_connected_import(SeCpu*c,SeControllerState64 state,void*context){
 uint32_t user=(uint32_t)se_winarg(c,0);uint64_t output=se_winarg(c,1);if(c->error)return c->error;
 if(user>=4||!state)return c->error=SE_TARGET;if(!se_ptr(c,output,16,1))return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 uint8_t bytes[16];int result=state(context,user,bytes);if(result<0)return c->error=SE_TARGET;if(!result)return se_crt_return(c,1167);
 for(unsigned i=0;i<16;++i)se_store(c,output+i,bytes[i],1);return c->error?c->error:se_crt_return(c,0);
}
static inline int se_xinput_caps_connected_import(SeCpu*c,SeControllerCaps64 caps,void*context){
 uint32_t user=(uint32_t)se_winarg(c,0),flags=(uint32_t)se_winarg(c,1);uint64_t output=se_winarg(c,2);if(c->error)return c->error;
 if(user>=4||flags>1||!caps)return c->error=SE_TARGET;if(!se_ptr(c,output,20,1))return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 uint8_t bytes[20];int result=caps(context,user,bytes);if(result<0)return c->error=SE_TARGET;if(!result)return se_crt_return(c,1167);
 for(unsigned i=0;i<20;++i)se_store(c,output+i,bytes[i],1);return c->error?c->error:se_crt_return(c,0);
}
static inline int se_xinput_set_state_connected_import(SeCpu*c,SeControllerVibration64 vibrate,void*context){
 uint32_t user=(uint32_t)se_winarg(c,0);uint64_t input=se_winarg(c,1);if(c->error)return c->error;
 if(user>=4||!vibrate)return c->error=SE_TARGET;if(!se_ptr(c,input,4,0))return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 uint16_t left=(uint16_t)se_load(c,input,2),right=(uint16_t)se_load(c,input+2,2);if(c->error)return c->error;
 int result=vibrate(context,user,left,right);if(result<0)return c->error=SE_TARGET;return se_crt_return(c,result>1?(uint32_t)result:result?0:1167);
}
/* Connected input-only device: report ERROR_NOT_SUPPORTED, not fictitious
 * successful motor output or a false disconnection. */
static inline int se_xinput_no_motors_import64(SeCpu*c,int connected){
 uint32_t user=(uint32_t)se_winarg(c,0);uint64_t input=se_winarg(c,1);if(c->error)return c->error;
 if(user>=4)return c->error=SE_TARGET;if(!se_ptr(c,input,4,0)||!se_ptr(c,c->r[4],8,0))return c->error;
 return se_crt_return(c,connected&&user==0?50:1167);
}
#endif
