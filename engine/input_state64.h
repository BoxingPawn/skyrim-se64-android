/* Declared per-frame input state for GetCursorPos/GetAsyncKeyState. Pure
 * state the platform backend fills from its native event pump; no SDL calls
 * here. GetAsyncKeyState clears the "pressed since last call" bit, as
 * documented, and leaves LastError alone.
 * round21:se64-vb-threads: the pump producer and several guest threads touch
 * this state concurrently once the global execution turn is dropped. Reads
 * and the clear-on-read RMW below are relaxed atomics; the backend pump must
 * store cursor/down/pressed_since the same way (see the root driver note). */
#ifndef SE64_INPUT_STATE64_H
#define SE64_INPUT_STATE64_H
#include "win64.h"
typedef struct{int32_t cursor_x,cursor_y;uint8_t down[256];uint8_t pressed_since[256];}SeInputState64;
static inline int se_get_cursor_pos_import(SeCpu*c,const SeInputState64*input){
 uint64_t point=se_winarg(c,0);if(c->error)return c->error;
 if(!input)return c->error=SE_TARGET;
 if(!point){se_win_error(c,998);return c->error?c->error:se_crt_return(c,0);} /* ERROR_NOACCESS */
 if(!se_ptr(c,point,8,1))return c->error;
 se_store(c,point,(uint32_t)__atomic_load_n(&input->cursor_x,__ATOMIC_RELAXED),4);
 se_store(c,point+4,(uint32_t)__atomic_load_n(&input->cursor_y,__ATOMIC_RELAXED),4);
 return c->error?c->error:se_crt_return(c,1);
}
static inline int se_get_async_key_state_import(SeCpu*c,SeInputState64*input){
 uint32_t key=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 if(!input||key>=256)return c->error=SE_TARGET;
 uint32_t result=__atomic_exchange_n(&input->pressed_since[key],(uint8_t)0,__ATOMIC_RELAXED)?1u:0u;
 if(__atomic_load_n(&input->down[key],__ATOMIC_RELAXED))result|=UINT32_C(0x8000);
 return se_crt_return(c,result);
}
#endif
