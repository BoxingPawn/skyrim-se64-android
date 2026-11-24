/* Single declared native top-level window: position, size, text, class name,
 * icon state and their Win32 queries. Pure state: the native surface and its
 * visibility stay with the platform backend (native_window_sdl.h); this layer
 * never calls back into it. Rects are screen-coordinate LONGs. Client insets
 * are derived (non-negative and symmetric), never stored, so rcClient stays
 * consistent with rcWindow across SetWindowPos.
 */
#ifndef SE64_WINDOW_STATE64_H
#define SE64_WINDOW_STATE64_H
#include "window_lookup64.h"
#include "window_classes64.h"
#define SE_SWP_KNOWN64 (UINT32_C(1)|UINT32_C(2)|UINT32_C(4)|UINT32_C(16)|UINT32_C(32)|UINT32_C(64)|UINT32_C(128)|UINT32_C(256)|UINT32_C(512)|UINT32_C(1024)|UINT32_C(8192)|UINT32_C(16384))
typedef struct{uint64_t handle;uint16_t class_atom;const char*class_name;uint32_t style,ex_style;int32_t window[4],client[4];char title[256];int alive,minimized;}SeWindowState64;
static inline int se_window_state_borders(const SeWindowState64*s,int32_t*bx,int32_t*by){
 if(!s||!s->handle||!s->alive||!s->class_atom||!s->class_name||!s->class_name[0])return 0;
 int64_t bw=(int64_t)s->window[2]-s->window[0],bh=(int64_t)s->window[3]-s->window[1];
 int64_t cw=(int64_t)s->client[2]-s->client[0],ch=(int64_t)s->client[3]-s->client[1];
 if(bw<0||bh<0||cw<0||ch<0||bw-cw<0||bh-ch<0||((bw-cw)&1)||((bh-ch)&1))return 0;
 *bx=(int32_t)((bw-cw)/2);*by=(int32_t)((bh-ch)/2);return 1;
}
static inline int se_window_state_fail(SeCpu*c,uint32_t error){se_win_error(c,error);return c->error?c->error:se_crt_return(c,0);}
static inline int se_window_copy_out(SeCpu*c,uint64_t buffer,const char*source,int32_t maximum){
 if(maximum<0)return c->error=SE_TARGET;
 if(!maximum)return se_crt_return(c,0);
 size_t length=strnlen(source,256);size_t copy=length<(size_t)maximum-1?length:(size_t)maximum-1;
 if(length>=256)return c->error=SE_TARGET;
 if(!se_ptr(c,buffer,copy+1,1))return c->error;
 for(size_t i=0;i<copy;++i)se_store(c,buffer+i,(unsigned char)source[i],1);
 se_store(c,buffer+copy,0,1);if(c->error)return c->error;
 return se_crt_return(c,(uint32_t)copy);
}
/* SetWindowPos: geometry only for the one declared window. Z-order changes are
 * accepted for the documented insert-after tokens but recorded nowhere (single
 * window). SWP_SHOWWINDOW/HIDEWINDOW/FRAMECHANGED/ASYNCWINDOWPOS are accepted
 * and ignored: visibility and repaint belong to the native backend. */
static inline int se_set_window_pos_import(SeCpu*c,SeWindowState64*s){
 uint64_t hwnd=se_winarg(c,0),insert=se_winarg(c,1);
 int32_t x=(int32_t)se_winarg(c,2),y=(int32_t)se_winarg(c,3),cx=(int32_t)se_winarg(c,4),cy=(int32_t)se_winarg(c,5);
 uint32_t flags=(uint32_t)se_winarg(c,6);if(c->error)return c->error;
 if(flags&~SE_SWP_KNOWN64)return c->error=SE_TARGET;
 if(!s||hwnd!=s->handle||!s->alive)return se_window_state_fail(c,1400);
 if(!(flags&4)&&(insert>1&&insert!=UINT64_MAX&&insert!=UINT64_MAX-1))return c->error=SE_TARGET;
 if(cx<0||cy<0)return c->error=SE_TARGET;
 int32_t bx,by;if(!se_window_state_borders(s,&bx,&by))return c->error=SE_TARGET;
 int32_t left=s->window[0],top=s->window[1];
 if(!(flags&2)){left=x;top=y;}
 int32_t right=left,bottom=top;
 if(!(flags&1)){right=left+cx;bottom=top+cy;}else{right=s->window[2];bottom=s->window[3];}
 int64_t values[8]={(int64_t)left,(int64_t)top,(int64_t)right,(int64_t)bottom,(int64_t)left+bx,(int64_t)top+by,(int64_t)right-bx,(int64_t)bottom-by};
 for(unsigned i=0;i<8;++i)if(values[i]<INT32_MIN||values[i]>INT32_MAX)return c->error=SE_TARGET;
 if(values[6]-values[4]<0||values[7]-values[5]<0)return c->error=SE_TARGET;
 for(unsigned i=0;i<4;++i){s->window[i]=(int32_t)values[i];s->client[i]=(int32_t)values[4+i];}
 return se_crt_return(c,1);
}
static inline int se_get_window_rect_import(SeCpu*c,const SeWindowState64*s){
 uint64_t hwnd=se_winarg(c,0),rect=se_winarg(c,1);if(c->error)return c->error;
 if(!s||hwnd!=s->handle||!s->alive)return se_window_state_fail(c,1400);
 int32_t bx,by;if(!se_window_state_borders(s,&bx,&by))return c->error=SE_TARGET;
 if(!se_ptr(c,rect,16,1))return c->error;
 for(unsigned i=0;i<4;++i)se_store(c,rect+4*i,(uint32_t)s->window[i],4);
 return c->error?c->error:se_crt_return(c,1);
}
static inline int se_set_window_text_a_import(SeCpu*c,SeWindowState64*s){
 uint64_t hwnd=se_winarg(c,0),text=se_winarg(c,1);if(c->error)return c->error;
 if(!s||hwnd!=s->handle||!s->alive)return se_window_state_fail(c,1400);
 char value[256];if(text&&se_window_ascii(c,text,value))return c->error;if(c->error)return c->error;
 if(text)memcpy(s->title,value,sizeof value);
 else s->title[0]=0;
 return se_crt_return(c,1);
}
static inline int se_get_window_text_a_import(SeCpu*c,const SeWindowState64*s){
 uint64_t hwnd=se_winarg(c,0),buffer=se_winarg(c,1);int32_t maximum=(int32_t)se_winarg(c,2);if(c->error)return c->error;
 if(!s||hwnd!=s->handle||!s->alive)return se_window_state_fail(c,1400);
 if(!strnlen(s->title,256))return se_window_copy_out(c,buffer,"",maximum);
 return se_window_copy_out(c,buffer,s->title,maximum);
}
static inline int se_get_class_name_a_import(SeCpu*c,const SeWindowState64*s){
 uint64_t hwnd=se_winarg(c,0),buffer=se_winarg(c,1);int32_t maximum=(int32_t)se_winarg(c,2);if(c->error)return c->error;
 if(!s||hwnd!=s->handle||!s->alive)return se_window_state_fail(c,1400);
 if(!s->class_name)return c->error=SE_TARGET;
 return se_window_copy_out(c,buffer,s->class_name,maximum);
}
/* DestroyWindow on the single declared window: record the state transition and
 * return TRUE. The native surface teardown happens in the platform backend. */
static inline int se_destroy_window_import(SeCpu*c,SeWindowState64*s){
 uint64_t hwnd=se_winarg(c,0);if(c->error)return c->error;
 if(!s||hwnd!=s->handle||!s->alive)return se_window_state_fail(c,1400);
 s->alive=0;return se_crt_return(c,1);
}
/* IsIconic: nonzero only for the declared live minimized window. Any other
 * handle (NULL, destroyed, foreign) is not iconic: FALSE, LastError untouched. */
static inline int se_is_iconic_import(SeCpu*c,const SeWindowState64*s){
 uint64_t hwnd=se_winarg(c,0);if(c->error)return c->error;
 if(!s||hwnd!=s->handle||!s->alive||!s->minimized)return se_crt_return(c,0);
 return se_crt_return(c,1);
}
/* GetWindowInfo for the declared window. WINDOWINFO is 60 bytes on x64:
 * cbSize rcWindow rcClient dwStyle dwExStyle dwWindowStatus cxWindowBorders
 * cyWindowBorders atomWindowType(WORD) wCreatorVersion(WORD). */
static inline int se_get_window_info_import(SeCpu*c,const SeWindowState64*s){
 uint64_t hwnd=se_winarg(c,0),info=se_winarg(c,1);if(c->error)return c->error;
 if(!s||hwnd!=s->handle||!s->alive)return se_window_state_fail(c,1400);
 if(!info)return se_window_state_fail(c,87);
 uint32_t size=(uint32_t)se_load(c,info,4);if(c->error)return c->error;
 if(size!=60)return se_window_state_fail(c,87);
 int32_t bx,by;if(!se_window_state_borders(s,&bx,&by))return c->error=SE_TARGET;
 if(!se_ptr(c,info,60,1))return c->error;
 se_store(c,info+4,(uint32_t)s->window[0],4);se_store(c,info+8,(uint32_t)s->window[1],4);
 se_store(c,info+12,(uint32_t)s->window[2],4);se_store(c,info+16,(uint32_t)s->window[3],4);
 for(unsigned i=0;i<4;++i)se_store(c,info+20+4*i,(uint32_t)s->client[i],4);
 se_store(c,info+36,s->style,4);se_store(c,info+40,s->ex_style,4);
 se_store(c,info+44,0,4); /* dwWindowStatus: WS_ACTIVE_CAPTION not claimed */
 se_store(c,info+48,(uint32_t)bx,4);se_store(c,info+52,(uint32_t)by,4);
 se_store(c,info+56,s->class_atom,2);se_store(c,info+58,0,2); /* wCreatorVersion */
 return c->error?c->error:se_crt_return(c,1);
}
/* UnregisterClassA against the class registry that RegisterClassA filled.
 * A live window of the class blocks it (ERROR_CLASS_HAS_WINDOWS), matching
 * Windows; atoms address local class atoms, names match per-instance and
 * case-insensitively like the registry lookup. */
static inline int se_unregister_class_a_import(SeCpu*c,SeWindowClasses64*classes,const SeWindowState64*window){
 uint64_t name=se_winarg(c,0),instance=se_winarg(c,1);if(c->error)return c->error;
 if(!classes||classes->count>16)return c->error=SE_TARGET;
 size_t found=classes->count;char text[256];
 if(name&&name<=UINT16_MAX){for(size_t i=0;i<classes->count;++i)if(classes->classes[i].atom==(uint16_t)name){found=i;break;}}
 else{if(se_window_ascii(c,name,text))return c->error;if(!text[0])return c->error=SE_TARGET;
  for(size_t i=0;i<classes->count;++i)if(classes->classes[i].instance==instance&&se_window_case_equal(c,text,classes->classes[i].name)){found=i;break;}
  if(c->error)return c->error;}
 if(found==classes->count)return se_window_state_fail(c,1411);
 if(window&&window->alive&&window->class_atom==classes->classes[found].atom)return se_window_state_fail(c,1412);
 for(size_t i=found+1;i<classes->count;++i)classes->classes[i-1]=classes->classes[i];
 classes->count--;return se_crt_return(c,1);
}
#endif
