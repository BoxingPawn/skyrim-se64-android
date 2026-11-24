/* Observed GetActiveWindow on the main thread with one owned top-level native
 * window: the own HWND while the window has input focus, NULL while it does
 * not (Windows returns NULL when no window of the calling thread's queue is
 * active, e.g. after WM_ACTIVATEAPP(FALSE); Android HOME on input67 hit the old
 * unfocused stop at 0x140640ca6). Other thread/window profiles stop. */
#ifndef SE64_ACTIVE_WINDOW64_H
#define SE64_ACTIVE_WINDOW64_H
#include "window_lookup64.h"
static inline int se_get_active_current_import(SeCpu*c,const SeNativeWindow64*window,int(*query)(void*,int*)){
 int active=-1;
 if(!window||!window->native_window||!window->handle||!query||!query(window->native_window,&active)||(active!=0&&active!=1))return c->error=SE_TARGET;
 return se_crt_return(c,active?window->handle:0);
}
#endif
