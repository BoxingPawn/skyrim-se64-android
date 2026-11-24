/* Display counter for the declared native UI-thread cursor profile. Actual
 * visibility is applied through the bound native backend before committing
 * the counter. No multi-input-queue or general cursor-resource conformance. */
#ifndef SE64_CURSOR64_H
#define SE64_CURSOR64_H
#include "crt.h"
typedef struct{int32_t count;void*native_window;int(*set_visible)(void*,int);}SeCursor64;
static inline int se_show_cursor_import(SeCpu*c,SeCursor64*s){
 int show=(uint32_t)se_winarg(c,0)!=0;if(c->error)return c->error;
 if(!s||!s->native_window||!s->set_visible)return c->error=SE_TARGET;
 int64_t next=(int64_t)s->count+(show?1:-1);if(next<INT32_MIN||next>INT32_MAX)return c->error=SE_TARGET;
 if(!s->set_visible(s->native_window,next>=0))return c->error=SE_TARGET;
 s->count=(int32_t)next;return se_crt_return(c,(uint32_t)s->count);
}
#endif
