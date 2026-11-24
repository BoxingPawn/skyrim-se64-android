/* Declared process-launch state, not a created Android/Win32 window.
 * Explicit AMD64 STARTUPINFOW104-byte layout and narrow WinMain command-line
 * pointer. Guest fields contain guest tokens only; no host addresses/FDs. */
#ifndef SE64_LAUNCH64_H
#define SE64_LAUNCH64_H
#include "crt.h"
typedef struct{
 uint64_t desktop,title,standard_input,standard_output,standard_error,command_line;
 uint32_t flags;uint16_t show_window;
}SeLaunch64;
static inline int se_startup_info_w_import(SeCpu*c,const SeLaunch64*state){
 uint64_t dest=se_winarg(c,0);if(c->error)return c->error;if(!state)return c->error=SE_TARGET;
 uint8_t*out=se_ptr(c,dest,104,1);if(!out)return c->error;memset(out,0,104);
 se_store(c,dest,104,4);se_store(c,dest+16,state->desktop,8);se_store(c,dest+24,state->title,8);
 se_store(c,dest+60,state->flags,4);se_store(c,dest+64,state->show_window,2);
 se_store(c,dest+80,state->standard_input,8);se_store(c,dest+88,state->standard_output,8);se_store(c,dest+96,state->standard_error,8);
 if(c->error)return c->error;return se_crt_return(c,0); /* private void-RAX convention */
}
static inline int se_winmain_command_line_import(SeCpu*c,const SeLaunch64*state){
 if(c->error)return c->error;if(!state||!state->command_line)return c->error=SE_TARGET;
 if(!se_ptr(c,state->command_line,1,0))return c->error;
 return se_crt_return(c,state->command_line);
}
#endif
