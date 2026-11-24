/* Default processing for native creation messages and visibility. Payloads
 * belong to the validated CreateWindow operation; native surface is borderless.
 * No general DefWindowProc/desktop-theme/message-loop conformance claim. */
#ifndef SE64_DEFAULT_WINDOW64_H
#define SE64_DEFAULT_WINDOW64_H
#include "crt.h"
typedef struct{uint64_t handle;void*native_window;uint64_t create_struct,client_rect;int borderless;int(*set_visible)(void*,int);int(*focus_state)(void*,int*);}SeDefaultWindow64;
static inline int se_def_window_proc_a_import(SeCpu*c,const SeDefaultWindow64*s){
 uint64_t hwnd=se_winarg(c,0),wparam=se_winarg(c,2),lparam=se_winarg(c,3);uint32_t message=(uint32_t)se_winarg(c,1);if(c->error)return c->error;
 if(!s||!s->native_window||!s->handle||hwnd!=s->handle)return c->error=SE_TARGET;
 if(message==0x1c||message==0x86||message==6||message==7||message==8){
  int focused;if(!s->focus_state||!s->focus_state(s->native_window,&focused)||lparam)return c->error=SE_TARGET;
  if(message==7||message==8){if(wparam||!!focused!=(message==7))return c->error=SE_TARGET;}
  else if(wparam>1||wparam!=(uint64_t)!!focused)return c->error=SE_TARGET;
  return se_crt_return(c,message==0x86?1:0);
 }
 if(message==0x18){
  if(wparam>1||lparam||!s->set_visible)return c->error=SE_TARGET;
  if(!s->set_visible(s->native_window,(int)wparam))return c->error=SE_TARGET;
  return se_crt_return(c,0);
 }
 if(wparam)return c->error=SE_TARGET;
 if(message==0x307){ /* WM_DESTROYCLIPBOARD: payload ownership stays with the clipboard provider. */
  if(lparam)return c->error=SE_TARGET;
  return se_crt_return(c,0);
 }
 if(message==0x81||message==1){
  if(lparam!=s->create_struct)return c->error=SE_TARGET;if(!se_ptr(c,lparam,80,0))return c->error;
  return se_crt_return(c,message==0x81?1:0);
 }
 if(message==0x83){
  if(!s->borderless||lparam!=s->client_rect)return c->error=SE_TARGET;if(!se_ptr(c,lparam,16,1))return c->error;
  return se_crt_return(c,0); /* Native borderless client and window rects coincide. */
 }
 return c->error=SE_TARGET;
}
#endif
