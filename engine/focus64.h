/* SetFocus for the observed already-focused owned window. Other transitions
 * and NULL focus remain explicit stops; HWND retains its full64 identity. */
#ifndef SE64_FOCUS64_H
#define SE64_FOCUS64_H
#include "window_lookup64.h"
static inline int se_set_focus_current_import(SeCpu*c,const SeNativeWindow64*window,int(*query)(void*,int*)){
 uint64_t target=se_winarg(c,0);if(c->error)return c->error;int focused;
 if(!window||!window->native_window||!window->handle||target!=window->handle||!query||!query(window->native_window,&focused)||!focused)return c->error=SE_TARGET;
 return se_crt_return(c,window->handle);
}
#endif
