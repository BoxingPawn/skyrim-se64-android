/* Lookup in the runtime's declared native top-level window table. Native
 * backend objects stay outside guest RAM; HWND tokens retain all64 bits.
 * ASCII strings only; no OS desktop enumeration, class atoms, messages or
 * window creation. An empty new runtime has no native windows to find.
 */
#ifndef SE64_WINDOW_LOOKUP64_H
#define SE64_WINDOW_LOOKUP64_H
#include "crt.h"
typedef struct{uint64_t handle;const char*class_name,*title;void*native_window;}SeNativeWindow64;
typedef struct{const SeNativeWindow64*windows;size_t count;}SeWindows64;
static inline int se_window_ascii(SeCpu*c,uint64_t address,char text[256]){
 for(unsigned i=0;i<256;++i){uint64_t a=address+i;if(a<address)return c->error=SE_MEMORY;unsigned v=(unsigned)se_load(c,a,1);if(c->error)return c->error;if(v>127)return c->error=SE_TARGET;text[i]=(char)v;if(!v)return 0;}return c->error=SE_TARGET;
}
static inline int se_window_case_equal(SeCpu*c,const char*a,const char*b){
 if(!b){c->error=SE_TARGET;return 0;}
 for(unsigned i=0;i<256;++i){unsigned x=(unsigned char)a[i],y=(unsigned char)b[i];if(y>127){c->error=SE_TARGET;return 0;}if(x>='A'&&x<='Z')x+=32;if(y>='A'&&y<='Z')y+=32;if(x!=y)return 0;if(!x)return 1;}c->error=SE_TARGET;return 0;
}
static inline int se_find_window_a_import(SeCpu*c,const SeWindows64*state){
 uint64_t cls=se_winarg(c,0),title=se_winarg(c,1);if(c->error)return c->error;
 if(!state||state->count>16||(state->count&&!state->windows)||(cls&&cls<=UINT16_MAX))return c->error=SE_TARGET;
 char class_text[256],title_text[256];if(cls&&se_window_ascii(c,cls,class_text))return c->error;if(title&&se_window_ascii(c,title,title_text))return c->error;
 for(size_t i=0;i<state->count;++i){const SeNativeWindow64*w=state->windows+i;if(!w->handle||!w->native_window)return c->error=SE_TARGET;
  int match=(!cls||se_window_case_equal(c,class_text,w->class_name))&&(!title||se_window_case_equal(c,title_text,w->title));if(c->error)return c->error;if(match)return se_crt_return(c,w->handle);
 }
 return se_crt_return(c,0); /* FindWindow does not modify LastError. */
}
#endif
