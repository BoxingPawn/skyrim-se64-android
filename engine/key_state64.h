/* Win32 key-state imports (GetKeyState/GetKeyboardState): pure per-thread
 * message-queue key state the platform fills from its native input backend.
 * Unlike GetAsyncKeyState's physical state, these read the calling thread's
 * queue: down bit 0x80 and the toggle bit (CapsLock/NumLock/ScrollLock) per
 * the documented 256-byte key-state array. A caller whose queue never
 * received input (queue==NULL, e.g. a thread that did not create the game
 * window; AttachThreadInput is not modeled) sees the all-up empty-queue
 * state, as on Windows. No SDL calls here; LastError stays untouched on the
 * documented success paths and the NULL-buffer failure follows the
 * ERROR_NOACCESS profile shared with input_state64.h's GetCursorPos. */
#ifndef SE64_KEY_STATE64_H
#define SE64_KEY_STATE64_H
#include "win64.h"
typedef struct{uint8_t down[256],toggle[256];}SeKeyQueue64;
/* 256-entry key-state array byte for one virtual key: 0x80 down, 1 toggled. */
static inline uint32_t se_key_state_byte64(const SeKeyQueue64*queue,uint32_t vk){
 uint32_t bits=0;
 if(queue&&vk>=1&&vk<=255){
  if(queue->down[vk])bits|=UINT32_C(0x80);
  if(queue->toggle[vk])bits|=1u;
 }
 return bits;
}
/* SHORT GetKeyState(int nVirtKey): down<<15 | toggle; 0 for any vk outside
 * the 1..255 key-state table. Never invents a stop: Windows answers 0. */
static inline int se_get_key_state_import64(SeCpu*c,const SeKeyQueue64*queue){
 uint32_t vk=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 uint32_t bits=0;
 if(queue&&vk>=1&&vk<=255){
  if(queue->down[vk])bits|=UINT32_C(0x8000);
  if(queue->toggle[vk])bits|=1u;
 }
 return se_crt_return(c,bits);
}
/* BOOL GetKeyboardState(LPBYTE lpKeyState): full64 pointer to the 256-byte
 * array; nonzero on success. NULL fails ERROR_NOACCESS like GetCursorPos. */
static inline int se_get_keyboard_state_import64(SeCpu*c,const SeKeyQueue64*queue){
 uint64_t buffer=se_winarg(c,0);if(c->error)return c->error;
 if(!buffer){se_win_error(c,998);return c->error?c->error:se_crt_return(c,0);}
 if(!se_ptr(c,buffer,256,1))return c->error;
 for(unsigned vk=0;vk<256;++vk)se_store(c,buffer+vk,se_key_state_byte64(queue,vk),1);
 if(c->error)return c->error;
 return se_crt_return(c,1);
}
#endif
