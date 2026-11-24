/* Lane imports v3 (opt-in: SE64_LANE_IMPORTS=1 AND SE64_LANE_V3=1), se64-son-parturn5.
 *
 * The parturn4 SE64_LANE_STATS dumps of the stage-70 Helgen world showed that, besides the
 * synchronisation/string/TLS imports already served as epoch READERS, a long tail of
 * calls whose entire effect is on the calling CPU (plus guest memory it is allowed to
 * touch) still took the exclusive provider turn, i.e. stopped every other lane twice:
 *   sqrtf cosf fmodf _isnan _finite       pure math on XMM0 (native libm / bit classification)
 *   __RTDynamicCast                       read-only walk of the image's RTTI
 *   QueryPerformanceCounter / _Query_perf_counter   mutex-guarded advancing counter + 1 store
 *   _Xtime_get_ticks                      read of an already-anchored advancing clock
 *   _Thrd_sleep                           native sleep with the epoch released (as Sleep lane)
 * Each lane runs the UNCHANGED handler/model and, if it would report ANY error or stop
 * (constraint, domain, unmodelled profile, bad pointer, uninitialised clock), restores
 * steps/error and returns SE_CS_LANE_FALLBACK with the CPU and memory byte-identical to
 * the call entry, so the exclusive implementation then decides. Diagnostic stderr lines of
 * the exclusive handlers are intentionally not produced by lanes.
 * rand/srand stay exclusive (shared generator state); EnterCriticalSection contention too. */
#ifndef SE64_LANE_V3_64_H
#define SE64_LANE_V3_64_H
#include "execution.h"
#include "lane_extra64.h"
#include "sqrtf64.h"
#include "cosf64.h"
#include "isnan64.h"
#include "finite64.h"
#include "math_crt.h"
#include "rtdynamiccast64.h"
#include "rand64.h"
#include "perf_counter64.h"
#include "d3d11_lane_map64.h"
#include "xtime64.h"
#include "time_scale64.h"
#include <errno.h>
#include <time.h>
#define SE_LANE3_QPC UINT64_C(0x70010003b0)
#define SE_LANE3_MSVCP_QPC UINT64_C(0x7001001540)
#define SE_LANE3_XTIME UINT64_C(0x7001001530)
#define SE_LANE3_THRD_SLEEP UINT64_C(0x7001001560)
#define SE_LANE3_SQRTF UINT64_C(0x7001001fb0)
#define SE_LANE3_ISNAN UINT64_C(0x7001001fd0)
#define SE_LANE3_FINITE UINT64_C(0x7001001fe0)
#define SE_LANE3_FMODF UINT64_C(0x7001002010)
#define SE_LANE3_COSF UINT64_C(0x7001001f70)
#define SE_LANE3_RTDYNAMICCAST UINT64_C(0x70010017b0)
#define SE_LANE3_RAND UINT64_C(0x7001002230)
static inline int se_lane3_undo64(SeCpu*c,uint64_t steps){c->steps=steps;c->error=0;return SE_CS_LANE_FALLBACK;}
/* Pure math / classification / RTTI. Handlers are the production ones the exclusive dispatcher calls. */
static inline int se_lane3_pure64(SeCpu*c,SeExecutionTurn*t,uint64_t target,uint64_t image_stl_rtti){
 (void)image_stl_rtti;
 if(!se_lane3_enabled64()||!se_execution_lane_pure_ok64(c,t))return SE_CS_LANE_FALLBACK;
 uint64_t steps=c->steps;int rc;
 switch(target){
 case SE_LANE3_SQRTF:rc=se_sqrtf_import64(c);break;
 case SE_LANE3_COSF:rc=se_cosf_import64(c);break;
 case SE_LANE3_ISNAN:rc=se_isnan_import64(c);break;
 case SE_LANE3_FINITE:rc=se_finite_import64(c);break;
 case SE_LANE3_FMODF:rc=se_fmodf_import(c);break;
 case SE_LANE3_RTDYNAMICCAST:rc=se_rtdynamiccast_image64(c);break;
 default:return SE_CS_LANE_FALLBACK;}
 if(rc||c->error)return se_lane3_undo64(c,steps);
 return rc;
}
/* rand(): per-thread LCG state (se_rand_state64 is _Thread_local, UCRT ptd->_rand_state), so a lane needs no shared state. The lazy first-call
 * seeding from the platform fixture is the exclusive route's `seeded` flag; the generator hoists that flag to file scope (child_rand_seeded64)
 * so lane and exclusive calls on one thread continue ONE sequence. The return slot is probed before the state is touched. */
static inline int se_lane3_rand64(SeCpu*c,SeExecutionTurn*t,int*seeded,uint32_t initial_state){
 if(!se_lane3_enabled64()||!se_execution_lane_pure_ok64(c,t)||!se_ptr(c,c->r[4],8,0)){c->error=0;return SE_CS_LANE_FALLBACK;}
 if(!*seeded){*seeded=1;se_rand_state64=initial_state;}
 uint64_t steps=c->steps;int rc=se_rand_import64(c);
 if(rc||c->error)return se_lane3_undo64(c,steps);
 return rc;
}
/* QueryPerformanceCounter(LARGE_INTEGER*) / _Query_perf_counter(): value from the process-wide advancing counter. */
static inline int se_lane3_qpc64(SeCpu*c,SeExecutionTurn*t,uint64_t target,SeAdvancingCounter64*counter,const SeTimeScale64*scale,uint64_t prefix_fixture){
 if(!se_lane3_enabled64()||!se_execution_lane_pure_ok64(c,t))return SE_CS_LANE_FALLBACK;
 uint64_t value=0;
 if(se_advancing_counter64_scaled(counter,scale,se_perf_post_prefix_anchor64(prefix_fixture),&value))return SE_CS_LANE_FALLBACK;
 uint64_t steps=c->steps;
 int rc=target==SE_LANE3_QPC?se_kernel_perf_import64(c,value):se_msvcp_perf_import64(c,value);
 if(rc||c->error)return se_lane3_undo64(c,steps);
 return rc;
}
/* The clock is only read once its anchor was installed by the exclusive path (ready is written once, before
 * the epoch that publishes it ends), so a lane never races the lazy initialisation. */
static inline int se_lane3_clock_ready64(const SeAdvancingClock64*clock){return __atomic_load_n(&clock->ready,__ATOMIC_ACQUIRE);}
static inline int se_lane3_xtime64(SeCpu*c,SeExecutionTurn*t,SeAdvancingClock64*clock,const SeTimeScale64*scale,uint64_t anchor_filetime){
 if(!se_lane3_enabled64()||!se_execution_lane_pure_ok64(c,t)||!se_lane3_clock_ready64(clock))return SE_CS_LANE_FALLBACK;
 uint64_t ft;if(se_advancing_filetime64_scaled(clock,scale,anchor_filetime,&ft))return SE_CS_LANE_FALLBACK;
 uint64_t steps=c->steps;int rc=se_xtime_get_ticks_import64(c,ft);
 if(rc||c->error)return se_lane3_undo64(c,steps);
 return rc;
}
/* _Thrd_sleep(const xtime*): same loop as se_thrd_sleep_import64_scaled, but each native nap releases the EPOCH
 * (as the Sleep lane) instead of the exclusive turn. All validation happens before the first nap. */
static inline int se_lane3_thrd_sleep64(SeCpu*c,SeExecutionTurn*t,SeAdvancingClock64*clock,const SeTimeScale64*scale,uint64_t anchor_filetime){
 if(!se_lane3_enabled64()||!se_execution_lane_pure_ok64(c,t)||!se_execution_parallel_all64(t)||!se_lane3_clock_ready64(clock))return SE_CS_LANE_FALLBACK;
 SeCpu p=*c;p.error=0;
 uint64_t xt=se_winarg(&p,0);if(p.error||!xt)return SE_CS_LANE_FALLBACK;
 int64_t sec=(int64_t)se_load(&p,xt,8);int32_t nsec=(int32_t)(uint32_t)se_load(&p,xt+8,4);
 if(p.error||!se_ptr(&p,p.r[4],8,0))return SE_CS_LANE_FALLBACK;
 if(sec<0||nsec<0||nsec>=1000000000||sec>(INT64_MAX-SE_XTIME_EPOCH64)/10000000-1)return SE_CS_LANE_FALLBACK;
 uint64_t target=(uint64_t)sec*10000000u+(uint64_t)nsec/100u+(uint64_t)SE_XTIME_EPOCH64,result=c->r[0];
 for(unsigned rounds=0;;++rounds){
  uint64_t now;if(se_advancing_filetime64_scaled(clock,scale,anchor_filetime,&now))return rounds?(c->error=SE_TARGET):SE_CS_LANE_FALLBACK;
  if(now>=target)break;
  if(rounds>=1000000)return rounds?(c->error=SE_TARGET):SE_CS_LANE_FALLBACK;
  uint64_t ticks=target-now,ms=(ticks+9999)/10000;
  if(ms>UINT32_MAX-1)ms=UINT32_MAX-1;
  ms=se_time_scale_timeout_dword64(scale,(uint32_t)ms);
  se_execution_epoch_pause64(t);
  struct timespec remaining={(time_t)(ms/1000),(long)(ms%1000)*1000000};int rc=0;
  while(nanosleep(&remaining,&remaining))if(errno!=EINTR){rc=-1;break;}
  se_execution_epoch_resume64(t);
  if(rc)return c->error=SE_TARGET; /* host nanosleep failure: same stop as the exclusive path */
 }
 return se_crt_return(c,result);
}

/* ---- D3D11 immediate-context state setters and draws as lanes (SE64_LANE_D3D11=1, needs SE64_LANE_IMPORTS=1) ----
 * In the stage-70 world ~72 % of the exclusive epochs are D3D11 context calls (parturn5 stats: ~9.3k/s). The bridge is already
 * serialised by the driver's `bridge_lock` (native D3D11 immediate contexts are single-threaded), so the stop-the-world drain adds nothing
 * for calls whose whole effect is native context state + reads of guest argument arrays. Only an explicit whitelist of the
 * ID3D11DeviceContext (object kind 1) setters/draws is served; Map/Unmap (guest-window region changes), AddRef/Release (object
 * registry), Clear/Copy/Present, resource creation and everything else stay exclusive. A refusal (error/stop of the bridge) restores
 * the complete SeCpu snapshot and falls back, so the exclusive protocol redoes the call from the identical state. */
static int se_lane_d3d11_cache64=-1;
static inline int se_lane_d3d11_enabled64(void){
 int v=__atomic_load_n(&se_lane_d3d11_cache64,__ATOMIC_ACQUIRE);
 if(v<0){const char*e=getenv("SE64_LANE_D3D11");v=e&&e[0]=='1'&&!e[1];__atomic_store_n(&se_lane_d3d11_cache64,v,__ATOMIC_RELEASE);}
 return se64_livectl_switch_read64(&se64_livectl_lane_d3d1164,v); /* livectl64.h live override */
}
#define SE_LANE_D3D11_THUNKS64 UINT64_C(0x7005000000)
#define SE_LANE_D3D11_BANK_BYTES64 UINT64_C(0x1000000)
/* Returns the context vtable slot for a bank-0 thunk of object kind 1, else -1. */
static inline int se_lane_d3d11_context_slot64(uint64_t target){
 if(target<SE_LANE_D3D11_THUNKS64||target-SE_LANE_D3D11_THUNKS64>=SE_LANE_D3D11_BANK_BYTES64)return -1;
 uint64_t number=target-SE_LANE_D3D11_THUNKS64;if(number%16)return -1;number/=16;
 if(number/256!=1)return -1;return (int)(number%256);
}
static inline int se_lane_d3d11_slot_ok64(int slot){
 switch(slot){
 /* shader stage resource binding: Set{VS,PS,GS,HS,DS,CS}{ConstantBuffers,ShaderResources,Samplers} and Set*Shader */
 case 7:case 8:case 9:case 10:case 11:case 16:case 22:case 23:case 25:case 26:case 31:case 32:
 case 59:case 60:case 61:case 62:case 63:case 64:case 65:case 66:case 67:case 69:case 70:case 71:
 /* input assembler / rasterizer / output merger state, Draw, DrawIndexed */
 case 12:case 13:case 17:case 18:case 19:case 24:case 33:case 35:case 36:case 43:case 44:case 45:return 1;
 /* Map (14) / Unmap (15): only with the permanent-window profile (SE64_LANE_D3D11_MAP=1, see d3d11_lane_map64.h) */
 case 14:case 15:return se_lane_d3d11_map_enabled64();
 default:return 0;}
}
typedef int(*SeLaneD3D11Dispatch64)(SeCpu*,void*,uint64_t);
static inline int se_lane_d3d11_run64(SeCpu*c,SeExecutionTurn*t,uint64_t target,pthread_mutex_t*lock,SeLaneD3D11Dispatch64 dispatch,void*bridge){
 if(!se_lane_d3d11_enabled64()||!se_execution_lane_pure_ok64(c,t))return SE_CS_LANE_FALLBACK;
 int slot=se_lane_d3d11_context_slot64(target);if(slot<0||!se_lane_d3d11_slot_ok64(slot))return SE_CS_LANE_FALLBACK;
 SeCpu snap=*c;
 pthread_mutex_lock(lock);se_d3d11_lane_active64=1;int rc=dispatch(c,bridge,target);se_d3d11_lane_active64=0;pthread_mutex_unlock(lock);
 if(rc||c->error){*c=snap;return SE_CS_LANE_FALLBACK;}
 return 0;
}

/* ---- original redistributable import thunk (D3DX9_42 / X3DAudio) as a lane (SE64_LANE_REDIST=1, needs SE64_LANE_V3=1) ----
 * The exclusive import `child_redist_jump` is a pure tail jump: after the pinned redist image has been mapped (first use, exclusive) it only
 * sets RIP to the original DLL entry and returns SE_TAIL_PENDING; the original body then runs as ordinary guest code in the caller. In the
 * stage-70 Helgen world these D3DX thunks (D3DXMatrixTranspose, D3DXVec3Transform*, ...) are ~3.5k/s of the remaining ~6.5k exclusive epochs/s,
 * each stopping every lane twice only to write RIP. The lane does exactly that write; the first use of an image, an unarmed/pre-prefix driver,
 * a foreign space, a pending error, a nested import or a held turn keep the exclusive path. */
static int se_lane_redist_cache64=-1;
static inline int se_lane_redist_enabled64(void){
 int v=__atomic_load_n(&se_lane_redist_cache64,__ATOMIC_ACQUIRE);
 if(v<0){v=se_d3d11_env_one64("SE64_LANE_REDIST");__atomic_store_n(&se_lane_redist_cache64,v,__ATOMIC_RELEASE);}
 return v;
}
static inline int se_lane_redist_jump64(SeCpu*c,SeExecutionTurn*t,int armed,int image_mapped,uint64_t impl){
 if(!se_lane_redist_enabled64()||!armed||!image_mapped||!impl||!se_execution_lane_pure_ok64(c,t))return SE_CS_LANE_FALLBACK;
 c->rip=impl;return SE_TAIL_PENDING;
}
#endif
