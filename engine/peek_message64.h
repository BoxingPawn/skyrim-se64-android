/* Observed PeekMessageA(&msg,NULL,0,0,PM_REMOVE) in the movie thread's pump.
 * Profile: the calling guest thread owns no windows (CreateWindowExA is only
 * bridged on the main turn) and has no posted thread messages or timers (the
 * image imports no PostMessage/PostThreadMessage/SendMessage/SetTimer), so its
 * queue is empty: FALSE, MSG untouched, LastError unchanged. A window-owning
 * thread, a window filter or QS_* wake masks stop; no input/event pump claim. */
#ifndef SE64_PEEK_MESSAGE64_H
#define SE64_PEEK_MESSAGE64_H
#include "crt.h"
static inline int se_peek_message_windowless_import(SeCpu*c,int caller_owns_windows){
 uint64_t window=se_winarg(c,1);uint32_t remove=(uint32_t)se_winarg(c,4);if(c->error)return c->error;
 if(caller_owns_windows||window||(remove&~UINT32_C(3)))return c->error=SE_TARGET;
 return se_crt_return(c,0);
}
#endif
