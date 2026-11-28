/* Production shell input owner. SDL/JNI stay in the parent; the exec driver
 * sees values through the existing pad file and the .player event companion.
 * JNI/UI and SDL threads serialize all publications with this native mutex. */
#ifndef SE64_ANDROID_PLAYER_INPUT_H
#define SE64_ANDROID_PLAYER_INPUT_H
#include "player_input_sdl64.h"
static pthread_mutex_t se64_player_lock=PTHREAD_MUTEX_INITIALIZER;
static SePlayerInput64*se64_player_shared;
static SeXInputSnapshot64 se64_touch_state,se64_hardware_state;
static int se64_player_focused,se64_touch_enabled=1,se64_physical_pad,se64_controller_ready;
static SDL_GameController*se64_physical_controller;
static uint32_t se64_physical_mouse,se64_hardware_raw_buttons,se64_hardware_latched_mask;
/* R21 padmerge1 merge law (2026-11-16), exact:
 * - With NO physical pad the touch snapshot is published by the historical
 *   select itself (structural fast path below: byte-identical snapshots).
 * - buttons = OR of both sources; triggers = max of both sources.
 * - Each stick (L and R chosen independently) is the source with the larger
 *   radial magnitude among the sources outside their own deadzone; TOUCH WINS
 *   TIES and the all-idle case, so an idle physical stick never cancels an
 *   overlay stick and vice versa. Deadzone = the documented XInput radial
 *   stick deadzones (left 7849, right 8688 of 32767); magnitude compares as
 *   exact squared integers, so no sqrt/rounding enters the choice. Selection
 *   only: the published values are the chosen source's unfiltered values
 *   (the original game applies its own deadzone filtering).
 * - The Java overlay's optional SDL device ("Skyrim Touch Gamepad") stays
 *   excluded from the hardware source (se64_player_poll_controllers); focus
 *   loss still clears BOTH sources (se64_player_set_focus + the zeroing in
 *   se64_player_publish_locked).
 * Before padmerge1 a physical pad MASKED the overlay completely
 * (`physical ? hardware : touch`): on the Odin 3, whose built-in controller
 * SDL opens as a physical game controller, every overlay press was ignored. */
#define SE64_PAD_DZ_L2 UINT64_C(7849)*UINT64_C(7849)
#define SE64_PAD_DZ_R2 UINT64_C(8688)*UINT64_C(8688)
static inline uint64_t se64_pad_stick_mag2(int16_t x,int16_t y){
 int64_t a=x,b=y;return (uint64_t)(a*a+b*b);
}
/* 1 = touch owns the stick (default: idle hardware and exact ties); 0 = the
 * hardware stick is live AND strictly larger than the touch magnitude. */
static inline int se64_pad_stick_touch(int16_t tx,int16_t ty,int16_t hx,int16_t hy,uint64_t dz2){
 uint64_t tm=se64_pad_stick_mag2(tx,ty),hm=se64_pad_stick_mag2(hx,hy);
 return !(hm>dz2&&hm>tm);
}
static inline void se64_pad_merge64(const SeXInputSnapshot64*t,const SeXInputSnapshot64*h,SeXInputSnapshot64*out){
 out->sequence=0;out->packet_number=0;
 out->buttons=t->buttons|h->buttons;
 out->left_trigger=t->left_trigger>h->left_trigger?t->left_trigger:h->left_trigger;
 out->right_trigger=t->right_trigger>h->right_trigger?t->right_trigger:h->right_trigger;
 if(se64_pad_stick_touch(t->thumb_lx,t->thumb_ly,h->thumb_lx,h->thumb_ly,SE64_PAD_DZ_L2)){out->thumb_lx=t->thumb_lx;out->thumb_ly=t->thumb_ly;}
 else{out->thumb_lx=h->thumb_lx;out->thumb_ly=h->thumb_ly;}
 if(se64_pad_stick_touch(t->thumb_rx,t->thumb_ry,h->thumb_rx,h->thumb_ry,SE64_PAD_DZ_R2)){out->thumb_rx=t->thumb_rx;out->thumb_ry=t->thumb_ry;}
 else{out->thumb_rx=h->thumb_rx;out->thumb_ry=h->thumb_ry;}
}
static void se64_player_publish_locked(void){
 if(!se64_input_shared)return;
 SeXInputSnapshot64 s;
 if(se64_physical_pad)se64_pad_merge64(&se64_touch_state,&se64_hardware_state,&s);else s=se64_touch_state;
 /* Cursor/touch clicks are independent from whichever pad owns slot zero. */
 s.cursor_x=se64_touch_state.cursor_x;s.cursor_y=se64_touch_state.cursor_y;
 s.mouse_buttons=se64_touch_state.mouse_buttons|se64_physical_mouse;
 if(!se64_player_focused){s.buttons=0;s.left_trigger=s.right_trigger=0;s.thumb_lx=s.thumb_ly=s.thumb_rx=s.thumb_ry=0;s.mouse_buttons=0;}
 se_xinput_shm_publish(se64_input_shared,&s);
 if(se64_player_shared)atomic_store_explicit(&se64_player_shared->pad_connected,se64_physical_pad||se64_touch_enabled,memory_order_release);
}
/* Shared by the real JNI entrypoint and the cross-language HOST contract.
 * Java publishes the canonical little-endian 12-byte XINPUT_GAMEPAD. */
static void se64_player_publish_touch(const uint8_t bytes[12],int32_t x,int32_t y,uint32_t buttons){
 SeXInputSnapshot64 state={0};
 memcpy(&state.buttons,bytes,2);state.left_trigger=bytes[2];state.right_trigger=bytes[3];
 memcpy(&state.thumb_lx,bytes+4,2);memcpy(&state.thumb_ly,bytes+6,2);
 memcpy(&state.thumb_rx,bytes+8,2);memcpy(&state.thumb_ry,bytes+10,2);
 state.cursor_x=x;state.cursor_y=y;state.mouse_buttons=buttons;
 pthread_mutex_lock(&se64_player_lock);
 if(se64_player_focused)se64_touch_state=state;
 else{memset(&se64_touch_state,0,sizeof se64_touch_state);se64_touch_state.cursor_x=state.cursor_x;se64_touch_state.cursor_y=state.cursor_y;}
 se64_player_publish_locked();pthread_mutex_unlock(&se64_player_lock);
}
static int se64_player_open(const char*base){
 char path[640];int n=snprintf(path,sizeof path,"%s.player",base);if(n<0||(size_t)n>=sizeof path)return -1;
 int fd=open(path,O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);if(fd<0)return -1;
 if(ftruncate(fd,(off_t)sizeof(SePlayerInput64))){close(fd);return -1;}
 void*m=mmap(NULL,sizeof(SePlayerInput64),PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);close(fd);if(m==MAP_FAILED)return -1;
 pthread_mutex_lock(&se64_player_lock);se64_player_shared=m;
 se_player_init64(se64_player_shared,(uint32_t)getpid(),se64_player_focused,se64_touch_enabled);
 se64_player_publish_locked();pthread_mutex_unlock(&se64_player_lock);return 0;
}
static void se64_player_set_focus(int focused){
 pthread_mutex_lock(&se64_player_lock);se64_player_focused=!!focused;
 if(se64_player_shared)se_player_focus64(se64_player_shared,focused);
 if(!focused){se64_hardware_latched_mask|=se64_hardware_raw_buttons;se64_physical_mouse=0;memset(&se64_touch_state,0,sizeof se64_touch_state);memset(&se64_hardware_state,0,sizeof se64_hardware_state);}
 se64_player_publish_locked();pthread_mutex_unlock(&se64_player_lock);
}
/* Called on the SDL owner only. Ignore the Java overlay's optional SDL device:
 * it already has its own precise 12-byte publication path. */
static void se64_player_poll_controllers(void){
 /* SE64_PHYSICAL_PAD=0 (se64.env, allow-listed): ignore every physical controller, e.g. a stick that is
  * mechanically held (Odin 3 lying on its left stick reports a saturated -32767 with no further events).
  * The touch overlay and keyboard/mouse keep working; read per poll so a live env change needs no restart. */
 {const char*pp=getenv("SE64_PHYSICAL_PAD");
  if(pp&&pp[0]=='0'&&!pp[1]){
   if(se64_physical_controller){SDL_GameControllerClose(se64_physical_controller);se64_physical_controller=NULL;}
   pthread_mutex_lock(&se64_player_lock);se64_physical_pad=0;se64_hardware_raw_buttons=0;se64_hardware_latched_mask=0;
   memset(&se64_hardware_state,0,sizeof se64_hardware_state);se64_player_publish_locked();pthread_mutex_unlock(&se64_player_lock);
   return;
  }}
 if(se64_controller_ready<0)return;
 if(!se64_controller_ready){
  if(SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER)){LOGE("physical controller init failed: %s",SDL_GetError());se64_controller_ready=-1;if(se64_player_shared)atomic_store_explicit(&se64_player_shared->failed,1,memory_order_release);return;}se64_controller_ready=1;
 }
 if(se64_physical_controller&&!SDL_GameControllerGetAttached(se64_physical_controller)){SDL_GameControllerClose(se64_physical_controller);se64_physical_controller=NULL;}
 if(!se64_physical_controller)for(int i=0;i<SDL_NumJoysticks();++i){
  if(!SDL_IsGameController(i))continue;const char*name=SDL_GameControllerNameForIndex(i);
  if(name&&!strcmp(name,"Skyrim Touch Gamepad"))continue;
  se64_physical_controller=SDL_GameControllerOpen(i);if(se64_physical_controller)break;
 }
 uint8_t bytes[12]={0};if(se64_physical_controller)se_player_controller64(se64_physical_controller,bytes);
 pthread_mutex_lock(&se64_player_lock);se64_physical_pad=se64_physical_controller!=NULL;
 uint16_t raw_buttons=0;memcpy(&raw_buttons,bytes,2);se64_hardware_raw_buttons=raw_buttons;
 if(!se64_player_focused)se64_hardware_latched_mask|=raw_buttons;
 else se64_hardware_latched_mask&=raw_buttons;
 uint16_t live_buttons=(uint16_t)(raw_buttons&~se64_hardware_latched_mask);
 memset(&se64_hardware_state,0,sizeof se64_hardware_state);se64_hardware_state.buttons=live_buttons;
 se64_hardware_state.left_trigger=bytes[2];se64_hardware_state.right_trigger=bytes[3];
 memcpy(&se64_hardware_state.thumb_lx,bytes+4,2);memcpy(&se64_hardware_state.thumb_ly,bytes+6,2);memcpy(&se64_hardware_state.thumb_rx,bytes+8,2);memcpy(&se64_hardware_state.thumb_ry,bytes+10,2);
 se64_player_publish_locked();pthread_mutex_unlock(&se64_player_lock);
}
static void se64_player_sdl_event(const SDL_Event*e){
 SePlayerEvent64 v;if(!se_player_from_sdl64(e,&v))return;
 pthread_mutex_lock(&se64_player_lock);
 if(se64_player_focused&&e->type==SDL_MOUSEMOTION){
  SDL_Window*w=SDL_GetWindowFromID(e->motion.windowID);int width=0,height=0;if(w)SDL_GetWindowSize(w,&width,&height);
  if(width>0&&height>0){float scale=SDL_min((float)width/1920.f,(float)height/1080.f);
   float x=(e->motion.x-(width-1920.f*scale)*.5f)/scale,y=(e->motion.y-(height-1080.f*scale)*.5f)/scale;
   if(x>=0&&x<1920&&y>=0&&y<1080){se64_touch_state.cursor_x=(int32_t)x;se64_touch_state.cursor_y=(int32_t)y;}
  }
 }
 if(se64_player_focused&&(e->type==SDL_MOUSEBUTTONDOWN||e->type==SDL_MOUSEBUTTONUP)){
  uint32_t bit=e->button.button==SDL_BUTTON_LEFT?1u:e->button.button==SDL_BUTTON_RIGHT?2u:e->button.button==SDL_BUTTON_MIDDLE?4u:0u;
  if(e->type==SDL_MOUSEBUTTONDOWN)se64_physical_mouse|=bit;else se64_physical_mouse&=~bit;
 }
 se64_player_publish_locked();
 if(se64_player_shared&&se_player_push64(se64_player_shared,v)<0)LOGE("physical input companion overflow/corruption; driver must stop");
 pthread_mutex_unlock(&se64_player_lock);
}
#endif
