/* Child-window queries for the single declared top-level native window.
 * It owns no child windows, so EnumChildWindows completes the enumeration
 * without ever entering the callback: the documented return for a completed
 * enumeration is nonzero (nothing to enumerate is success, LastError
 * untouched). GetDlgItem finds no control in the declared window for any
 * identifier: NULL with ERROR_CONTROL_ID_NOT_FOUND (1421). Foreign or
 * destroyed parents, a NULL callback and NULL dialog handles are outside the
 * profile and stop. round21:se64-glm-user32b (doc-corrected: the previous
 * state-only header answered FALSE for a successful empty enumeration). */
#ifndef SE64_CHILD_WINDOWS64_H
#define SE64_CHILD_WINDOWS64_H
#include "window_state64.h"
#define SE_CHILD_ERROR_NO_CONTROL 1421u
static inline int se_child_fail(SeCpu*c,uint32_t error){se_win_error(c,error);return c->error?c->error:se_crt_return(c,0);}
static inline int se_enum_child_windows_import(SeCpu*c,const SeWindowState64*state){
 uint64_t parent=se_winarg(c,0),callback=se_winarg(c,1);if(c->error)return c->error;
 if(!state||!state->handle||!state->alive||parent!=state->handle||!callback)return c->error=SE_TARGET;
 return se_crt_return(c,1); /* no children: callback never entered, no LastError change */
}
static inline int se_get_dlg_item_import(SeCpu*c,const SeWindowState64*state){
 uint64_t dialog=se_winarg(c,0);int32_t identifier=(int32_t)se_winarg(c,1);if(c->error)return c->error;
 if(!state||!state->handle||!state->alive||!dialog||dialog!=state->handle)return c->error=SE_TARGET;
 (void)identifier; /* any id: the declared window has no child controls */
 return se_child_fail(c,SE_CHILD_ERROR_NO_CONTROL);
}
#endif
