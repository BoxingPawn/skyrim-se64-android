/* Observed GetClientRect on the guest's own borderless platform window (movie
 * thread before Present): RECT{0,0,width,height} from the native window size,
 * BOOL TRUE, LastError unchanged. Other windows, NULL rect or a native size
 * failure stop; no DPI/frame/child-window model is claimed. */
#ifndef SE64_CLIENT_RECT64_H
#define SE64_CLIENT_RECT64_H
#include "crt.h"
typedef int(*SeClientSize64)(void*,int*,int*);
static inline int se_get_client_rect_import(SeCpu*c,uint64_t own_window,void*native_window,SeClientSize64 size){
 uint64_t window=se_winarg(c,0),rect=se_winarg(c,1);if(c->error)return c->error;
 if(!own_window||window!=own_window||!rect||!size||!native_window)return c->error=SE_TARGET;
 if(!se_ptr(c,rect,16,1))return c->error;
 SeCpu probe=*c;(void)se_load(&probe,c->r[4],8);if(probe.error)return c->error=probe.error;
 int width=0,height=0;if(!size(native_window,&width,&height)||width<=0||height<=0)return c->error=SE_TARGET;
 se_store(c,rect,0,4);se_store(c,rect+4,0,4);se_store(c,rect+8,(uint32_t)width,4);se_store(c,rect+12,(uint32_t)height,4);
 return c->error?c->error:se_crt_return(c,1);
}
/* Observed GetForegroundWindow: the own window when the native window has input
 * focus, otherwise NULL (Windows may return NULL while activation changes;
 * foreign windows are not modelled). */
typedef int(*SeFocusState64)(void*,int*);
static inline int se_get_foreground_window_import(SeCpu*c,uint64_t own_window,void*native_window,SeFocusState64 focus){
 if(!own_window||!native_window||!focus)return c->error=SE_TARGET;
 SeCpu probe=*c;(void)se_load(&probe,c->r[4],8);if(probe.error)return c->error=probe.error;
 int focused=-1;if(!focus(native_window,&focused)||(focused!=0&&focused!=1))return c->error=SE_TARGET;
 return se_crt_return(c,focused?own_window:0);
}
#endif
