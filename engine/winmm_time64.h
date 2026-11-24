/* WINMM timer profile. timeGetTime is native milliseconds since the declared
 * boot anchor, truncated to the documented DWORD wrap; it is NOT Windows timer
 * quantization and does not claim original WINMM.DLL execution. Begin/EndPeriod
 * only keep the documented balanced reference count per millisecond period;
 * no host timer resolution is changed by this header. */
#ifndef SE64_WINMM_TIME64_H
#define SE64_WINMM_TIME64_H
#include "crt.h"
enum{SE_WINMM_PERIOD_MAX=16,SE_WINMM_TIMERR_NOERROR=0,SE_WINMM_TIMERR_NOCANDO=97};
typedef struct{uint32_t begin_count[SE_WINMM_PERIOD_MAX+1];}SeWinmmPeriods64;
/* Milliseconds since the boot anchor, full 64-bit; host side only. */
typedef int(*SeWinmmTick64)(void*,uint64_t*);
static inline int se_winmm_time_get_time_import(SeCpu*c,SeWinmmTick64 provider,void*context){
 if(c->error)return c->error;uint64_t now=0;
 if(!provider||!provider(context,&now))return c->error=SE_TARGET;
 return se_crt_return(c,(uint32_t)now); /* DWORD: documented 32-bit wrap */
}
/* Documented range is 1..16 ms here; the count is balanced per period value. */
static inline int se_winmm_time_begin_period_import(SeCpu*c,SeWinmmPeriods64*state){
 uint32_t period=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 if(!state)return c->error=SE_TRAP;
 if(!period||period>SE_WINMM_PERIOD_MAX)return se_crt_return(c,SE_WINMM_TIMERR_NOCANDO);
 if(state->begin_count[period]==UINT32_MAX)return c->error=SE_TARGET; /* overflow is not a Windows outcome we model */
 ++state->begin_count[period];return se_crt_return(c,SE_WINMM_TIMERR_NOERROR);
}
static inline int se_winmm_time_end_period_import(SeCpu*c,SeWinmmPeriods64*state){
 uint32_t period=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 if(!state)return c->error=SE_TRAP;
 if(!period||period>SE_WINMM_PERIOD_MAX)return se_crt_return(c,SE_WINMM_TIMERR_NOCANDO);
 if(!state->begin_count[period])return se_crt_return(c,SE_WINMM_TIMERR_NOCANDO); /* unbalanced end */
 --state->begin_count[period];return se_crt_return(c,SE_WINMM_TIMERR_NOERROR);
}
#endif
