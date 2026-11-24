/* Independent C reference for the Android touch overlay (Se64TouchMap.java):
 * the math that turns finger motion into XInput wire values. The Java layer
 * is the implementation, this header is the separately written model both the
 * HOST contract (input/check_touch_overlay64.c) and future native consumers
 * use to pin down radial-stick deadzone rescale, analog trigger travel, the
 * 8-way d-pad sectors, the trigger/thumb byte encodings and tap-vs-hold
 * classification. xinput_caps64.h applies no deadzone of its own, so these
 * are the only values the guest ever sees. */
#ifndef SE64_TOUCH_OVERLAY64_H
#define SE64_TOUCH_OVERLAY64_H
#include <math.h>
#include <stdint.h>
#define SE64_TOUCH_INLINE static inline

/* XINPUT_GAMEPAD_* wire bits (input/xinput_shm64.h caps 0xf3ff). */
#define SE64_TOUCH_BTN_DU UINT32_C(0x0001)
#define SE64_TOUCH_BTN_DD UINT32_C(0x0002)
#define SE64_TOUCH_BTN_DL UINT32_C(0x0004)
#define SE64_TOUCH_BTN_DR UINT32_C(0x0008)
#define SE64_TOUCH_BTN_START UINT32_C(0x0010)
#define SE64_TOUCH_BTN_BACK UINT32_C(0x0020)
#define SE64_TOUCH_BTN_L3 UINT32_C(0x0040)
#define SE64_TOUCH_BTN_R3 UINT32_C(0x0080)
#define SE64_TOUCH_BTN_LB UINT32_C(0x0100)
#define SE64_TOUCH_BTN_RB UINT32_C(0x0200)
#define SE64_TOUCH_BTN_A UINT32_C(0x1000)
#define SE64_TOUCH_BTN_B UINT32_C(0x2000)
#define SE64_TOUCH_BTN_X UINT32_C(0x4000)
#define SE64_TOUCH_BTN_Y UINT32_C(0x8000)
/* sin(22.5deg): an 8-way sector spans 45deg, so a pure direction keeps its
 * perpendicular component below this and a diagonal has both above it. */
#define SE64_TOUCH_DPAD_SECTOR 0.3826834323650898f
#define SE64_TOUCH_DEFAULT_STICK_DEADZONE 0.10f

static float se_touch_clamp01_(float v){return v<0.0f?0.0f:(v>1.0f?1.0f:v);}
/* Java Math.round(float) is floor(x+0.5f), not round-half-away. */
SE64_TOUCH_INLINE int se_touch_round(float v){return (int)floorf(v+0.5f);}

/* Radial deadzone with rescale on the deflection magnitude: inside the
 * deadzone the stick centres, outside it maps (|v|-dz)/(1-dz) so full
 * deflection survives. dx/dy are pixels from the stick centre. */
SE64_TOUCH_INLINE void se_touch_stick(float dx,float dy,float radius,float deadzone,float out_xy[2]){
 out_xy[0]=out_xy[1]=0.0f;
 if(!(radius>0.0f))return;
 float nx=dx/radius,ny=dy/radius,len=sqrtf(nx*nx+ny*ny);
 if(!(len==len)||len<=0.0f)return; /* NaN or exactly centred */
 float ux=nx/len,uy=ny/len;
 if(len>1.0f)len=1.0f;
 float dz=se_touch_clamp01_(deadzone);
 float value=len<=dz?0.0f:(len-dz)/(1.0f-dz);
 out_xy[0]=ux*value;out_xy[1]=uy*value;
}

/* Analog trigger pull for a relative downward drag: 1.0 (full pull) at press,
 * reaching 0 after `travel` pixels of downward drag; dragging back up
 * restores it. A plain tap never leaves full pull. */
SE64_TOUCH_INLINE float se_touch_trigger_pull(float press_y,float y,float travel){
 if(!(travel>0.0f))return 1.0f;
 return se_touch_clamp01_(1.0f-(y-press_y)/travel);
}

/* 8-way d-pad mask (DU|DD|DL|DR) from a pixel offset inside a d-pad control;
 * inside the deadzone nothing is pressed, on a diagonal two bits are set. */
SE64_TOUCH_INLINE uint32_t se_touch_dpad_mask(float dx,float dy,float radius,float deadzone){
 if(!(radius>0.0f))return 0;
 float nx=dx/radius,ny=dy/radius,len=sqrtf(nx*nx+ny*ny);
 if(!(len==len)||len<se_touch_clamp01_(deadzone))return 0;
 float ux=nx/len,uy=ny/len;uint32_t mask=0;
 if(fabsf(ux)>=SE64_TOUCH_DPAD_SECTOR)mask|=ux>0.0f?SE64_TOUCH_BTN_DR:SE64_TOUCH_BTN_DL;
 if(fabsf(uy)>=SE64_TOUCH_DPAD_SECTOR)mask|=uy>0.0f?SE64_TOUCH_BTN_DD:SE64_TOUCH_BTN_DU;
 return mask;
}

/* XInput trigger byte for an SDL-convention axis in [-1,1] (-1 = released);
 * out-of-range values saturate and NaN means released, like the Java layer. */
SE64_TOUCH_INLINE int se_touch_trigger_byte(float axis){
 float v=!(axis==axis)?-1.0f:axis;
 if(v<-1.0f)v=-1.0f;if(v>1.0f)v=1.0f;
 return se_touch_round((v+1.0f)*127.5f);
}

/* XInput thumb short for an axis in [-1,1]; saturates at the 16-bit range. */
SE64_TOUCH_INLINE int se_touch_thumb_short(float axis){
 float v=!(axis==axis)?0.0f:axis;
 if(v<=-1.0f)return INT16_MIN;
 if(v>=1.0f)return INT16_MAX;
 return se_touch_round(v*32767.0f);
}

/* Tap (as opposed to hold) = short dwell and no travel beyond the slop. */
SE64_TOUCH_INLINE int se_touch_is_tap(int64_t down_ms,int64_t up_ms,float travel_px,float slop_px,int64_t tap_ms){
 if(up_ms<down_ms)return 0;
 if(up_ms-down_ms>tap_ms)return 0;
 return travel_px>=0.0f&&travel_px<=slop_px;
}
#endif
