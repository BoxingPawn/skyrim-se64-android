/* Post-prefix GetSystemMetrics for the declared single full-screen desktop:
 * the screen is exactly the declared window profile (1920x1080 headless, or the
 * live native client size when a real surface exists), one monitor, mouse
 * present, buttons not swapped, not a remote session. Only metrics whose value
 * is fixed by that profile are answered; every other index is an explicit stop
 * (no Windows metrics table, DPI or accessibility state is invented).
 * round21:se64-glm-k32mod
 */
#ifndef SE64_DESKTOP_METRICS64_H
#define SE64_DESKTOP_METRICS64_H
#include "crt.h"
typedef struct{int32_t screen_width,screen_height;uint32_t remote_session;}SeDesktopMetrics64;
static inline int se_desktop_metrics_import64(SeCpu*c,const SeDesktopMetrics64*desktop){
 int32_t metric=(int32_t)se_winarg(c,0);if(c->error)return c->error;
 if(!desktop||desktop->screen_width<1||desktop->screen_height<1||desktop->screen_width>32767||desktop->screen_height>32767)return c->error=SE_TARGET;
 int32_t value;
 switch(metric){
 case 0:case 16:value=desktop->screen_width;break;   /* SM_CXSCREEN / SM_CXFULLSCREEN */
 case 1:case 17:value=desktop->screen_height;break;  /* SM_CYSCREEN / SM_CYFULLSCREEN */
 case 19:value=1;break;                              /* SM_MOUSEPRESENT */
 case 23:value=0;break;                              /* SM_SWAPBUTTON */
 case 80:value=1;break;                              /* SM_CMONITORS */
 case 81:value=1;break;                              /* SM_SAMEDISPLAYFORMAT */
 case 0x1000:value=desktop->remote_session!=0;break; /* SM_REMOTESESSION */
 default:return c->error=SE_TARGET;
 }
 return se_crt_return(c,(uint32_t)value); /* int return, upper 32 bits clear */
}
#endif
