/* Declared display profile for the display-settings path: one deterministic
 * 1920x1080@60 desktop presented identically on HOST and device. The frame
 * shm (960x540) is transport only and never describes the display. Answers
 * the original startup callsites (fn 0x140e4e2f0: EnumAdapters/EnumOutputs/
 * GetDisplayModeList fmt B8G8R8A8 flags 1) and the user32 monitor queries of
 * the display options. No native desktop enumeration happens at runtime.
 */
#ifndef SE64_DISPLAY_MODES64_H
#define SE64_DISPLAY_MODES64_H
#ifdef __cplusplus
/* dxgi_guest_api.cpp (C++) includes runtime.h/abi.h first and uses only the
 * declared tables and the two writers below. The Win64 import entry points
 * stay C-only; check_display_modes64.c covers them on the HOST. */
#else
#include "win64.h"
#endif

/* Declared HMONITOR token; also returned in DXGI_OUTPUT_DESC.Monitor so the
 * guest sees one identity for the single declared monitor. */
#define SE_DISPLAY_MONITOR_TOKEN64 UINT64_C(0x7d20000001)
#define SE_DISPLAY_DEVICE_NAME64 "\\\\.\\DISPLAY1"

typedef struct{uint32_t width,height,refresh_numerator,refresh_denominator;}SeDisplayMode64;
typedef struct{
 uint32_t width,height;      /* monitor rect is 0,0,width,height */
 uint32_t work_bottom_inset; /* declared taskbar: rcWork = 0,0,width,height-inset */
 uint32_t bits_per_pixel;
 const SeDisplayMode64*modes;uint32_t mode_count;
}SeDisplayModes64;

/* Static declared mode ladder, all progressive/unscaled @60Hz. */
static const SeDisplayMode64 se_display_modes_1080p64[]={
 {1280,720,60000,1000},{1366,768,60000,1000},{1600,900,60000,1000},{1920,1080,60000,1000}};
static const SeDisplayModes64 se_display_1080p64={1920,1080,48,32,se_display_modes_1080p64,4};

/* DXGI_MODE_DESC (28 bytes): Width,Height,RefreshRate{Num,Den},Format,
 * ScanlineOrdering,Scaling. Declared modes carry the caller's format. */
static inline int se_display_write_mode_desc64(SeCpu*c,uint64_t address,const SeDisplayModes64*profile,uint32_t index,uint32_t format){
 if(!profile||index>=profile->mode_count)return c->error=SE_TARGET;
 uint8_t*out=se_ptr(c,address,28,1);if(!out)return c->error;
 const SeDisplayMode64*m=profile->modes+index;
 se_store(c,address,m->width,4);se_store(c,address+4,m->height,4);
 se_store(c,address+8,m->refresh_numerator,4);se_store(c,address+12,m->refresh_denominator,4);
 se_store(c,address+16,format,4);se_store(c,address+20,0,4);se_store(c,address+24,0,4);
 return c->error;
}

/* DXGI_OUTPUT_DESC (96 bytes): DeviceName[32],DesktopCoordinates(RECT),
 * AttachedToDesktop,Rotation,pad,Monitor. */
static inline int se_display_write_output_desc64(SeCpu*c,uint64_t address,const SeDisplayModes64*profile){
 if(!profile)return c->error=SE_TARGET;
 if(!se_ptr(c,address,96,1))return c->error;
 for(unsigned i=0;i<13;++i){const char*name=SE_DISPLAY_DEVICE_NAME64;
  se_store(c,address+2*i,(uint16_t)(unsigned char)name[i],2);}
 for(unsigned i=13;i<32;++i)se_store(c,address+2*i,(uint16_t)0,2);
 se_store(c,address+64,0,4);se_store(c,address+68,0,4);
 se_store(c,address+72,profile->width,4);se_store(c,address+76,profile->height,4);
 se_store(c,address+80,1,4);se_store(c,address+84,0,4);se_store(c,address+88,0,4);
 se_store(c,address+88,SE_DISPLAY_MONITOR_TOKEN64,8); /* pad then HMONITOR at 88 */
 return c->error;
}

#ifndef __cplusplus
/* EnumDisplaySettingsW/A(lpszDeviceName,iModeNum,lpDevMode): one declared
 * mode for iModeNum 0, ENUM_CURRENT_SETTINGS(-1), ENUM_REGISTRY_SETTINGS(-2). */
static inline int se_display_device_name_ok64(SeCpu*c,uint64_t device,int wide){
 if(!device)return 1; /* NULL selects the primary */
 for(unsigned i=0;i<64;++i){
  uint32_t unit=se_load(c,device+i*(wide?2u:1u),wide?2u:1u);if(c->error)return 0;
  const char*name=SE_DISPLAY_DEVICE_NAME64;uint32_t want=i<13?(unsigned char)name[i]:0;
  if(i<13){if(unit!=want)return 2;}
  else{if(unit)return 2;return 1;}
 }
 return 1;
}

static inline int se_display_enum_settings_import64(SeCpu*c,const SeDisplayModes64*profile,int wide){
 uint64_t device=se_winarg(c,0);uint32_t index=(uint32_t)se_winarg(c,1);uint64_t mode=se_winarg(c,2);
 if(c->error)return c->error;
 if(!profile||!mode)return c->error=SE_TARGET;
 int ok=se_display_device_name_ok64(c,device,wide);if(c->error)return c->error;
 if(ok==2)return c->error=SE_TARGET;
 if(!se_ptr(c,mode,2,0))return c->error;uint32_t size=(uint32_t)se_load(c,mode+36,2);if(c->error)return c->error;
 if(size<0xC8){se_win_error(c,87);return c->error?c->error:se_crt_return(c,0);}
 if(index>0&&index!=UINT32_MAX&&index!=UINT32_MAX-1)return se_crt_return(c,0);
 if(!se_ptr(c,mode,0xC8,1))return c->error;
 for(unsigned i=0;i<13;++i){const char*name=SE_DISPLAY_DEVICE_NAME64;uint32_t ch=(unsigned char)name[i];
  se_store(c,mode+(wide?2ull*i:(uint64_t)i),wide?ch:(uint8_t)ch,wide?2u:1u);}
 if(wide)for(unsigned i=13;i<32;++i)se_store(c,mode+2*i,(uint16_t)0,2);
 else for(unsigned i=13;i<32;++i)se_store(c,mode+i,(uint8_t)0,1);
 se_store(c,mode+40,UINT32_C(0x25C0000),4); /* dmSize stays the caller's */
 se_store(c,mode+0xB4,profile->bits_per_pixel,4);se_store(c,mode+0xB8,profile->width,4);
 se_store(c,mode+0xBC,profile->height,4);se_store(c,mode+0xC4,60,4);
 if(c->error)return c->error;return se_crt_return(c,1);
}

/* MonitorFromWindow(hwnd,dwFlags): declared primary token; flags 0/1/2. */
static inline int se_display_monitor_from_window_import64(SeCpu*c,const SeDisplayModes64*profile){
 uint64_t window=se_winarg(c,0);uint32_t flags=(uint32_t)se_winarg(c,1);if(c->error)return c->error;
 if(!profile||flags>2)return c->error=SE_TARGET;
 if(!window&&!flags)return se_crt_return(c,0); /* MONITOR_DEFAULTTONULL */
 return se_crt_return(c,SE_DISPLAY_MONITOR_TOKEN64);
}

/* GetMonitorInfoW/A(hMonitor,lpmi): cbSize 40 (MONITORINFO), 104 (EXW) or 72 (EXA). */
static inline int se_display_get_monitor_info_import64(SeCpu*c,const SeDisplayModes64*profile,int wide){
 uint64_t monitor=se_winarg(c,0);uint64_t info=se_winarg(c,1);if(c->error)return c->error;
 if(!profile||!info)return c->error=SE_TARGET;
 if(monitor!=SE_DISPLAY_MONITOR_TOKEN64){se_win_error(c,1461);return c->error?c->error:se_crt_return(c,0);}
 if(!se_ptr(c,info,4,0))return c->error;uint32_t size=(uint32_t)se_load(c,info,4);if(c->error)return c->error;
 int ok_size=(size==40)||(wide?(size==104):(size==72));
 if(!ok_size){se_win_error(c,87);return c->error?c->error:se_crt_return(c,0);}
 uint32_t bytes=size;if(!se_ptr(c,info,bytes,1))return c->error;
 se_store(c,info+4,0,4);se_store(c,info+8,0,4);se_store(c,info+12,profile->width,4);se_store(c,info+16,profile->height,4);
 se_store(c,info+20,0,4);se_store(c,info+24,0,4);se_store(c,info+28,profile->width,4);
 se_store(c,info+32,profile->height-profile->work_bottom_inset,4);se_store(c,info+36,1,4);
 if(size!=40)for(unsigned i=0;i<32;++i){const char*name=SE_DISPLAY_DEVICE_NAME64;uint32_t ch=i<13?(unsigned char)name[i]:0;
  se_store(c,info+40+i*(wide?2u:1u),wide?ch:(uint8_t)ch,wide?2u:1u);}
 return c->error?c->error:se_crt_return(c,1);
}

/* GetSystemMetrics for the declared display (SM_CXSCREEN=0, SM_CYSCREEN=1);
 * SM_REMOTESESSION (0x1000) stays in desktop64.h, all else stops. */
static inline int se_display_metric_import64(SeCpu*c,const SeDisplayModes64*profile){
 int32_t metric=(int32_t)se_winarg(c,0);if(c->error)return c->error;
 if(!profile||(metric!=0&&metric!=1))return c->error=SE_TARGET;
 return se_crt_return(c,metric?profile->height:profile->width);
}
#endif /* __cplusplus */
#endif
