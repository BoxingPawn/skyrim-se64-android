/* MSVCP140 void _Thrd_sleep(const xtime*) (MS STL cthread.cpp): sleep until the
 * absolute TIME_UTC xtime {__time64_t sec; long nsec} measured on the caller's
 * declared UTC FILETIME clock (the same advancing fixture clock _Xtime_get_ticks
 * uses), in steps of the millisecond difference rounded up like
 * _Xtime_diff_to_millis2, re-reading the clock until it is reached. The
 * execution turn is released during each native sleep. nsec outside
 * [0,1e9) and times before 1970 stop explicitly. VOID: RAX preserved. */
#ifndef SE64_THRD_SLEEP64_H
#define SE64_THRD_SLEEP64_H
#include "execution.h"
#include "xtime64.h"
#include "time_scale64.h"
#include <errno.h>
typedef int(*SeUtcFiletime64)(void*context,uint64_t*filetime);
/* Scaled variant (time_scale64.h): the deadline still lives on the caller's
 * (dilated) UTC clock, and each native sleep step is multiplied by the same
 * divisor, so the loop converges in the same number of rounds as unscaled. */
static inline int se_thrd_sleep_import64_scaled(SeCpu*c,SeExecutionTurn*turn,SeUtcFiletime64 clock,void*context,const SeTimeScale64*scale){
 if(!turn||!turn->held||!turn->process||!clock)return c->error=SE_TARGET;
 uint64_t xt=se_winarg(c,0);if(c->error)return c->error;if(!xt)return c->error=SE_TARGET;
 int64_t sec=(int64_t)se_load(c,xt,8);int32_t nsec=(int32_t)(uint32_t)se_load(c,xt+8,4);if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error; /* genuine return slot before native effects */
 if(sec<0||nsec<0||nsec>=1000000000||sec>(INT64_MAX-SE_XTIME_EPOCH64)/10000000-1)return c->error=SE_TARGET;
 uint64_t target=(uint64_t)sec*10000000u+(uint64_t)nsec/100u+(uint64_t)SE_XTIME_EPOCH64,result=c->r[0];
 for(unsigned rounds=0;;++rounds){
  uint64_t now;if(clock(context,&now))return c->error=SE_TARGET;
  if(now>=target)break;
  if(rounds>=1000000)return c->error=SE_TARGET;
  uint64_t ticks=target-now,ms=(ticks+9999)/10000; /* 100ns ticks -> ms, rounded up */
  if(ms>UINT32_MAX-1)ms=UINT32_MAX-1;
  ms=se_time_scale_timeout_dword64(scale,(uint32_t)ms);
  if(se_execution_leave(turn))return c->error=SE_TARGET;
  struct timespec remaining={(time_t)(ms/1000),(long)(ms%1000)*1000000};int rc=0;
  while(nanosleep(&remaining,&remaining))if(errno!=EINTR){rc=-1;break;}
  if(se_execution_enter(turn))return c->error=SE_TARGET;
  se_execution_refresh(c,turn);if(rc)return c->error=SE_TARGET;
 }
 return se_crt_return(c,result);
}
static inline int se_thrd_sleep_import64(SeCpu*c,SeExecutionTurn*turn,SeUtcFiletime64 clock,void*context){
 return se_thrd_sleep_import64_scaled(c,turn,clock,context,(const SeTimeScale64*)0);
}
#endif
