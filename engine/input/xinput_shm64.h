/* Process-shared XInput state written by the Android overlay and read by the
 * headless guest driver. The odd/even sequence is a single-writer seqlock. */
#ifndef SE64_XINPUT_SHM64_H
#define SE64_XINPUT_SHM64_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdatomic.h>
#include <time.h>

#define SE_XINPUT_SHM_MAGIC UINT32_C(0x53495849)
#define SE_XINPUT_SHM_VERSION 2u
typedef struct {
 uint32_t magic,version;
 _Atomic uint32_t sequence;
 /* v2: changes only when the XINPUT_GAMEPAD payload changes, independent
  * of cursor/mouse publication and repeated identical touch samples. */
 _Atomic uint32_t packet_number;
 _Atomic uint32_t buttons;
 _Atomic uint8_t left_trigger,right_trigger;
 _Atomic int16_t thumb_lx,thumb_ly,thumb_rx,thumb_ry;
 _Atomic int32_t cursor_x,cursor_y;
 _Atomic uint32_t mouse_buttons;
} SeXInputShm64;
_Static_assert(sizeof(SeXInputShm64)==44, "XInput shared v2 size");
_Static_assert(offsetof(SeXInputShm64,packet_number)==12, "XInput shared v2 packet offset");
_Static_assert(offsetof(SeXInputShm64,mouse_buttons)==40, "XInput shared v2 mouse offset");
typedef struct {
 uint32_t sequence,packet_number,buttons;
 uint8_t left_trigger,right_trigger;
 int16_t thumb_lx,thumb_ly,thumb_rx,thumb_ry;
 int32_t cursor_x,cursor_y;
 uint32_t mouse_buttons;
} SeXInputSnapshot64;

static inline void se_xinput_shm_publish(SeXInputShm64 *shared,const SeXInputSnapshot64 *in){
 if(!shared||!in)return;
 if(shared->magic!=SE_XINPUT_SHM_MAGIC||shared->version!=SE_XINPUT_SHM_VERSION){
  shared->magic=SE_XINPUT_SHM_MAGIC;shared->version=SE_XINPUT_SHM_VERSION;
  atomic_store_explicit(&shared->sequence,0,memory_order_seq_cst);
  atomic_store_explicit(&shared->packet_number,0,memory_order_seq_cst);
 }
 uint32_t seq=atomic_load_explicit(&shared->sequence,memory_order_seq_cst);
 if(seq&1u)++seq;
 atomic_store_explicit(&shared->sequence,seq+1u,memory_order_release);
 atomic_thread_fence(memory_order_seq_cst);
 int changed = atomic_load_explicit(&shared->buttons,memory_order_seq_cst)!=in->buttons
  || atomic_load_explicit(&shared->left_trigger,memory_order_seq_cst)!=in->left_trigger
  || atomic_load_explicit(&shared->right_trigger,memory_order_seq_cst)!=in->right_trigger
  || atomic_load_explicit(&shared->thumb_lx,memory_order_seq_cst)!=in->thumb_lx
  || atomic_load_explicit(&shared->thumb_ly,memory_order_seq_cst)!=in->thumb_ly
  || atomic_load_explicit(&shared->thumb_rx,memory_order_seq_cst)!=in->thumb_rx
  || atomic_load_explicit(&shared->thumb_ry,memory_order_seq_cst)!=in->thumb_ry;
 if(changed) atomic_fetch_add_explicit(&shared->packet_number,1,memory_order_seq_cst);
 atomic_store_explicit(&shared->buttons,in->buttons,memory_order_seq_cst);atomic_store_explicit(&shared->left_trigger,in->left_trigger,memory_order_seq_cst);atomic_store_explicit(&shared->right_trigger,in->right_trigger,memory_order_seq_cst);
 atomic_store_explicit(&shared->thumb_lx,in->thumb_lx,memory_order_seq_cst);atomic_store_explicit(&shared->thumb_ly,in->thumb_ly,memory_order_seq_cst);atomic_store_explicit(&shared->thumb_rx,in->thumb_rx,memory_order_seq_cst);atomic_store_explicit(&shared->thumb_ry,in->thumb_ry,memory_order_seq_cst);
 atomic_store_explicit(&shared->cursor_x,in->cursor_x,memory_order_seq_cst);atomic_store_explicit(&shared->cursor_y,in->cursor_y,memory_order_seq_cst);atomic_store_explicit(&shared->mouse_buttons,in->mouse_buttons,memory_order_seq_cst);
 atomic_store_explicit(&shared->sequence,seq+2u,memory_order_release);
}
static inline int se_xinput_shm_read(const SeXInputShm64 *shared,SeXInputSnapshot64 *out){
 if(!shared||!out||shared->magic!=SE_XINPUT_SHM_MAGIC||shared->version!=SE_XINPUT_SHM_VERSION)return 0;
 for(unsigned tries=0;tries<4096;++tries){
  uint32_t a=atomic_load_explicit(&shared->sequence,memory_order_acquire);if(a&1u){if(tries>=64){struct timespec pause={0,50000};nanosleep(&pause,NULL);}continue;} /* a slow external writer (shell dd) may hold the odd phase for milliseconds */
  SeXInputSnapshot64 v={0};v.sequence=a;v.packet_number=atomic_load_explicit(&shared->packet_number,memory_order_seq_cst);v.buttons=atomic_load_explicit(&shared->buttons,memory_order_seq_cst);v.left_trigger=atomic_load_explicit(&shared->left_trigger,memory_order_seq_cst);v.right_trigger=atomic_load_explicit(&shared->right_trigger,memory_order_seq_cst);
  v.thumb_lx=atomic_load_explicit(&shared->thumb_lx,memory_order_seq_cst);v.thumb_ly=atomic_load_explicit(&shared->thumb_ly,memory_order_seq_cst);v.thumb_rx=atomic_load_explicit(&shared->thumb_rx,memory_order_seq_cst);v.thumb_ry=atomic_load_explicit(&shared->thumb_ry,memory_order_seq_cst);
  v.cursor_x=atomic_load_explicit(&shared->cursor_x,memory_order_seq_cst);v.cursor_y=atomic_load_explicit(&shared->cursor_y,memory_order_seq_cst);v.mouse_buttons=atomic_load_explicit(&shared->mouse_buttons,memory_order_seq_cst);
  atomic_thread_fence(memory_order_acquire);uint32_t b=atomic_load_explicit(&shared->sequence,memory_order_seq_cst);
  if(a==b){*out=v;return 1;}
 }
 return 0;
}
static inline void se_xinput_shm_state_bytes(const SeXInputSnapshot64 *s,uint8_t out[16]){
 memset(out,0,16);memcpy(out,&s->packet_number,4);memcpy(out+4,&s->buttons,4);out[6]=s->left_trigger;out[7]=s->right_trigger;
 memcpy(out+8,&s->thumb_lx,2);memcpy(out+10,&s->thumb_ly,2);memcpy(out+12,&s->thumb_rx,2);memcpy(out+14,&s->thumb_ry,2);
}
static inline void se_xinput_shm_caps_bytes(uint8_t out[20]){
 memset(out,0,20);out[0]=1;out[1]=1;uint16_t buttons=UINT16_C(0xf3ff);memcpy(out+4,&buttons,2);
 out[6]=out[7]=UINT8_MAX;int16_t maximum=INT16_MAX,minimum=INT16_MIN;memcpy(out+8,&maximum,2);memcpy(out+10,&minimum,2);memcpy(out+12,&maximum,2);memcpy(out+14,&minimum,2);
}
#endif
