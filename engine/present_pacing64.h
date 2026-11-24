/* Present pacing core for the SE64 bridge (HOST probe + Android APK).
 *
 * D3D11 semantics being reproduced: Present(SyncInterval N>=1) shows the frame
 * on the Nth vertical blank and throttles the producer to the display rate;
 * Present(SyncInterval 0) queues the frame without waiting. On Android the
 * swapchain is a real ANativeWindow surface through DXVK (platform_se64.cpp):
 * the present mode must be FIFO - guaranteed by Vulkan on Android, natural
 * backpressure for SyncInterval>=1, and its queue-full block happens inside
 * the native Present call which already runs WITHOUT the guest turn. MAILBOX
 * is optional on Android and removes that backpressure, so it is not used.
 *
 * This header is pure integer deadline math on a vsync grid. The grid is
 * anchored to a fed vsync timestamp (AChoreographer / Choreographer frame
 * callback on Android) or, absent a feed, to the first call (the former fixed
 * 60 Hz HOST profile generalised). The actual sleep goes through caller hooks
 * so the glue can release the guest execution turn while the recompiler
 * thread waits (serialized loading threads must run; a vsync block would
 * otherwise starve them). All timestamps are one monotonic nanosecond domain
 * (CLOCK_MONOTONIC); the guest QueryPerformanceCounter is anchored to the
 * same clock (perf_counter64.h) and is never adjusted here, so the guest
 * measures stable per-frame deltas of exactly SyncInterval*stride*period_ns.
 * A missed frame skips whole vsyncs (next grid point after now) instead of
 * accumulating debt or bursting back-to-back presents.
 */
#ifndef SE64_PRESENT_PACING64_H
#define SE64_PRESENT_PACING64_H
#include <stdint.h>

#define SE_PRESENT_OK64 0
#define SE_PRESENT_ESTATE64 (-1)  /* pacer uninitialised or bad period/stride */
#define SE_PRESENT_ESYNC64 (-2)   /* SyncInterval outside the D3D11 range 0..4 */

typedef struct{
 uint64_t period_ns;   /* one display vsync (e.g. 16666667 for 60 Hz) */
 uint32_t stride;      /* vsyncs per present; 2 paces 60 Hz on a 120 Hz panel */
 uint64_t origin_ns;   /* grid anchor: timestamp of a vsync; 0 until first use */
 int      have_vsync;  /* origin came from a real vsync feed, not a default */
 uint64_t last_target; /* last deadline issued; 0 = none yet */
}SePresentPacer64;

typedef struct{
 uint64_t(*now_ns)(void*user);
 void(*turn_leave)(void*user);   /* release the guest execution turn */
 void(*turn_enter)(void*user);   /* re-acquire it (after every wait) */
 void(*wait_ns)(void*user,uint64_t delta_ns); /* monotonic sleep, may return early */
 void(*yield)(void*user);        /* SyncInterval 0: cooperative yield only */
}SePresentHooks64;

/* Rounded vsync period for a display rate; 0 if hz is 0 or absurd (>1000). */
static inline uint64_t se_present_period_from_hz64(uint64_t hz){
 return hz&&hz<=UINT64_C(1000)?(UINT64_C(1000000000)+hz/2)/hz:UINT64_C(0);}

/* Whole vsyncs per present so pacing matches target_hz on a panel_hz display.
 * Exact when panel_hz is a multiple of target_hz (120->60 gives 2), else 0
 * (unsupported: pace at the panel rate with stride 1). */
static inline uint32_t se_present_stride_for_target64(uint64_t panel_hz,uint64_t target_hz){
 if(!panel_hz||!target_hz||target_hz>panel_hz||panel_hz%target_hz)return 0;
 return (uint32_t)(panel_hz/target_hz);}

static inline int se_present_pacer_init64(SePresentPacer64*p,uint64_t period_ns,uint32_t stride){
 if(!p||!period_ns||!stride)return SE_PRESENT_ESTATE64;
 p->period_ns=period_ns;p->stride=stride;p->origin_ns=0;p->have_vsync=0;p->last_target=0;
 return SE_PRESENT_OK64;}

/* Re-anchor the grid phase to a real vsync timestamp (AChoreographer). Keeps
 * last_target so the SyncInterval spacing promise survives the re-anchor. */
static inline void se_present_pacer_feed_vsync64(SePresentPacer64*p,uint64_t vsync_ns){
 if(!p)return;p->origin_ns=vsync_ns;p->have_vsync=1;}

/* First grid point strictly after t (t may equal a grid point: the next one). */
static inline uint64_t se_present_grid_after64(const SePresentPacer64*p,uint64_t t){
 uint64_t step=p->period_ns*(uint64_t)p->stride,origin=p->origin_ns;
 if(t<origin)return origin;
 uint64_t k=(t-origin)/step+1;
 if(k>(UINT64_MAX-origin)/step)return UINT64_MAX; /* saturated: caller clamps */
 return origin+k*step;}

/* Smallest grid point >= t (t strictly after the origin). */
static inline uint64_t se_present_grid_round_up64(const SePresentPacer64*p,uint64_t t){
 uint64_t step=p->period_ns*(uint64_t)p->stride,origin=p->origin_ns;
 if(t<=origin)return origin;
 uint64_t k=(t-origin+step-1)/step;
 if(k>(UINT64_MAX-origin)/step)return UINT64_MAX;
 return origin+k*step;}

/* Deadline for one Present call at monotonic time now. Pure math except the
 * pacer bookkeeping (last_target). SyncInterval 0 returns now (no artificial
 * wait, matching the Windows "queue without vsync" profile).
 *
 * target = grid point after now, but never closer than SyncInterval*step to
 * the previous deadline (early frames keep their slot, one per vsync); if the
 * frame is already late, grid-after-now re-anchors without debt. A fed origin
 * implausibly far in the future (bad Choreographer feed) is clamped by
 * re-anchoring the grid at now, so no Present can stall more than ~2 steps. */
static inline uint64_t se_present_deadline64(SePresentPacer64*p,uint32_t sync,uint64_t now){
 uint64_t step=p->period_ns*(uint64_t)p->stride;
 if(!sync){p->last_target=now;return now;}
 if(!p->origin_ns)p->origin_ns=now; /* default anchor: first paced frame */
 uint64_t target=se_present_grid_after64(p,now);
 uint64_t earliest=p->last_target?p->last_target+(uint64_t)sync*step:0;
 if(earliest>target)target=se_present_grid_round_up64(p,earliest);
 if(target-now>step+(uint64_t)sync*step){ /* impossible grid: bad feed, re-anchor */
  p->origin_ns=now;target=se_present_grid_after64(p,now);}
 p->last_target=target;return target;}

/* Full paced Present: compute the deadline, release the guest turn, wait until
 * it (re-checking the clock because wait_ns may return early), re-acquire the
 * turn. SyncInterval 0 only yields. The guest QPC keeps running during the
 * wait by design. Bounded retries (32 > log2 of a 60 Hz step in ns): an
 * early-waking wait is re-armed until the deadline, but a clock that never
 * advances cannot hang the presenter. */
static inline int se_present_pacer_present64(SePresentPacer64*p,const SePresentHooks64*h,void*user,uint32_t sync){
 if(!p||!h||!h->now_ns||!p->period_ns||!p->stride)return SE_PRESENT_ESTATE64;
 if(sync>4)return SE_PRESENT_ESYNC64;
 uint64_t now=h->now_ns(user);
 uint64_t target=se_present_deadline64(p,sync,now);
 if(!sync){ /* queue without vsync: yield with the turn released (the serialized
   loading threads get this gap too, matching the previous probe profile) */
  if(h->turn_leave)h->turn_leave(user);
  if(h->yield)h->yield(user);
  if(h->turn_enter)h->turn_enter(user);
  return SE_PRESENT_OK64;}
 for(unsigned guard=0;guard<32;++guard){
  now=h->now_ns(user);
  if(now>=target)break;
  if(h->turn_leave)h->turn_leave(user);
  if(h->wait_ns)h->wait_ns(user,target-now);
  if(h->turn_enter)h->turn_enter(user);}
 return SE_PRESENT_OK64;}

/* SE64_PRESENT_MIN_INTERVAL_MS=N: floor on the wall-clock interval between two
 * Present RETURNS. Generalises the vsync wait the pacer above implements: on a
 * PC the frame thread sleeps in Present while the display digests the frame,
 * so main never spends its guest-turn slices redrawing faster than guests can
 * use; a serialised single-core recompiler without a pacing floor burns the
 * redraw loop flat out and starves the loader threads that share its turn.
 * Pure deadline rule, composable with any present profile: raise the profile's
 * deadline to at least prev_return_ns + interval_ms. interval_ms=0 or no
 * anchor yet (first present, prev_return_ns=0) leaves the deadline unchanged;
 * a frame already slower than the floor is unaffected (floor<=now). The add
 * saturates at UINT64_MAX instead of wrapping. No clock, no other state; the
 * caller owns the range check (the driver profile accepts 1..100000). */
static inline uint64_t se_present_min_floor64(uint64_t target_ns,uint64_t prev_return_ns,uint64_t interval_ms){
 if(!interval_ms||!prev_return_ns)return target_ns;
 uint64_t delta_ns=interval_ms*UINT64_C(1000000);
 uint64_t floor_ns=prev_return_ns>UINT64_MAX-delta_ns?UINT64_MAX:prev_return_ns+delta_ns;
 return floor_ns>target_ns?floor_ns:target_ns;}

#endif
