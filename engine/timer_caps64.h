/* Native monotonic millisecond timer adapter, not a Windows timer oracle.
 * Minimum comes from clock_getres (rounded upward to integer milliseconds).
 * Maximum is the adapter's UINT32 millisecond-period bound, not an OS query.
 * Begin/EndPeriod and callback scheduling are separate, unsupported services. */
#ifndef SE64_TIMER_CAPS64_H
#define SE64_TIMER_CAPS64_H
#include "crt.h"
#include <time.h>
typedef struct{uint32_t minimum,maximum;uint64_t native_resolution_ns;}SeTimerCaps64;
static inline int se_timer_caps_native(void*unused,SeTimerCaps64*out){
 (void)unused;struct timespec resolution;if(!out||clock_getres(CLOCK_MONOTONIC,&resolution)||resolution.tv_sec<0||resolution.tv_nsec<0||resolution.tv_nsec>=1000000000L||(uint64_t)resolution.tv_sec>UINT32_MAX/1000)return 0;
 uint64_t ns=(uint64_t)resolution.tv_sec*UINT64_C(1000000000)+(uint64_t)resolution.tv_nsec,ms=ns/1000000+!!(ns%1000000);if(!ms)ms=1;if(ms>UINT32_MAX)return 0;
 *out=(SeTimerCaps64){(uint32_t)ms,UINT32_MAX,ns};return 1;
}
static inline int se_time_get_dev_caps_import(SeCpu*c,int(*query)(void*,SeTimerCaps64*),void*context){
 uint64_t output=se_winarg(c,0);uint32_t size=(uint32_t)se_winarg(c,1);if(c->error)return c->error;
 if(!output||size!=8)return se_crt_return(c,97); /* TIMERR_NOCANDO */
 if(!se_ptr(c,output,8,1)||!se_ptr(c,c->r[4],8,0))return c->error;
 SeTimerCaps64 caps;if(!query||!query(context,&caps)||!caps.minimum||caps.minimum>caps.maximum)return se_crt_return(c,97);
 se_store(c,output,caps.minimum,4);se_store(c,output+4,caps.maximum,4);return c->error?c->error:se_crt_return(c,0);
}
#endif
