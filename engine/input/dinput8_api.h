#ifndef SE64_DINPUT8_API_H
#define SE64_DINPUT8_API_H
#include "../runtime.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SeDInput8 SeDInput8;
/* The host event provider owns guest HANDLE validation and SetEvent semantics.
 * operation is 0 to validate, 1 to signal. Return nonzero only on success. */
/* Focus provider validates the bound process-owned top-level window. The
 * event-owner thread is captured when the platform binds that window; focus
 * is sampled there while worker calls use the shared snapshot.
 * Clock provider is the same millisecond clock as guest GetTickCount/timeGetTime.
 * Providers must not reenter this object. Setup and deletion require quiescence. */
typedef int (*SeDInput8FocusOperation)(void *context,int *focused);
typedef int (*SeDInput8ClockOperation)(void *context,uint64_t *milliseconds);
int se_dinput8_set_focus_provider(SeDInput8*,SeDInput8FocusOperation,void*);
int se_dinput8_set_clock_provider(SeDInput8*,SeDInput8ClockOperation,void*);
typedef int (*SeDInput8EventOperation)(void *context,uint64_t guest_handle,unsigned operation);
SeDInput8*se_dinput8_new(uint64_t proxy_base,uint64_t instance);
void se_dinput8_delete(SeDInput8*);
int se_dinput8_set_event_provider(SeDInput8*,SeDInput8EventOperation,void*);
/* Trusted platform binding, not a guest pointer or a new SDL window. */
int se_dinput8_bind_window(SeDInput8*,uint64_t handle,void*native_window);
int se_dinput8_create(SeCpu*,SeDInput8*);
int se_dinput8_dispatch(SeCpu*,SeDInput8*,uint64_t target);
uint32_t se_dinput8_keymap(unsigned scancode);
int se_dinput8_events_ready(void);
/* Sole SDL_PollEvent owner for the input backend. Call from the platform
 * window's event thread before message/input dispatch. Worker device calls
 * read the synchronized snapshot and never consume SDL events. */
int se_dinput8_pump(SeDInput8*);
/* Own SDL controller subsystem reference; snapshot count, no event polling.
 * Negative means native initialization failed; positive needs a real adapter. */
int se_dinput8_controller_count(void*);
/* SDL_GameController -> XInput wire layouts (16-byte state / 20-byte caps).
 * Return 1 for a connected mapped controller, 0 for absent, -1 on SDL error. */
int se_dinput8_controller_state(void*,uint32_t,uint8_t[16]);
int se_dinput8_controller_caps(void*,uint32_t,uint8_t[20]);
int se_dinput8_controller_vibrate(void*,uint32_t,uint16_t,uint16_t);
/* Initial VK_CAPITAL snapshot only, not a Windows message/input queue. */
/* Android touch->mouse native provider switch. mode bit0 enables it; width/height
 * are the platform window size used to scale normalized finger deltas. Returns
 * the previous mode. Disabled by default: no touch source, no mouse events. */
uint32_t se_dinput8_touch_profile(SeDInput8*,uint32_t mode,int width,int height);
int se_dinput8_initial_caps(SeCpu*,SeDInput8*);
#ifdef __cplusplus
}
#endif
#endif
