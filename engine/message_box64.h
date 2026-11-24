/* Explicit HEADLESS MB_OK policy: log text/caption and return IDOK without
 * receiving user input. This is an embedding policy, not an observed click.
 * https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-messageboxa
 * NULL caption has the documented default "Error"; NULL text is empty. Any
 * other button/icon/modality combination stops: no button-press model, so a
 * different answer would be invented behaviour. */
#ifndef SE64_MESSAGE_BOX64_H
#define SE64_MESSAGE_BOX64_H
#include "window_state64.h"
#include <stdio.h>
static inline int se_message_box_a_import(SeCpu*c,const SeWindowState64*window){
 uint64_t owner=se_winarg(c,0),text=se_winarg(c,1),caption=se_winarg(c,2);
 uint32_t type=(uint32_t)se_winarg(c,3);if(c->error)return c->error;
 if(type)return c->error=SE_TARGET; /* MB_OK only */
 if(owner&&(!window||!window->handle||!window->alive||owner!=window->handle))return c->error=SE_TARGET;
 char text_buffer[256],caption_buffer[256];
 if(text&&se_window_ascii(c,text,text_buffer))return c->error;if(c->error)return c->error;
 if(caption&&se_window_ascii(c,caption,caption_buffer))return c->error;if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 fprintf(stderr,"[se64] MessageBoxA profile=headless_mb_ok result=IDOK(1) user_input=none owner=%llu caption=\"%s\" text=\"%s\"\n",
  (unsigned long long)owner,caption?caption_buffer:"Error",text?text_buffer:"");
 fflush(stderr);
 return se_crt_return(c,1); /* IDOK */
}
#endif
