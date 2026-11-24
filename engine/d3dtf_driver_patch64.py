#!/usr/bin/env python3
"""R21 se64-glm-d3dtf2: derive the turn-free D3D11/DXGI bridge candidate from a PRIVATE NT driver text
(the nt/v1 pipeline output: nt_driver_patch64.py + nt_import_fns64 build). Applied AFTER the import build
(it patches the generated direct-import wrappers too). Exact anchors, fail closed. Opt-in se64.nt letter
'b' ("2b", composable as "2bwq20"): default OFF is behavior-identical - every inserted statement is
dominated by the se64_bridge_tf_enabled64 gate, the per-thread se64_bridge_burst64 flag (only ever set by
the gated route) or a value-identical atomic rewrite of the D3D11 timing statics.

  1. The turn-free route + hoisted timing statics, right before dispatch() - the FIRST of the two
     dispatchers (initialize() gives the MAIN CPU dispatch(), child_fixture_start() gives guest threads
     child_diagnostic_dispatch() below it). d3dtf1 hooked only the second, so on the device the route
     never fired for main's bridge calls (nt64 bridge_tf calls=0 declines=0); d3dtf2 hooks BOTH. The
     gate also changed: any NT call-out nesting >= 1 engages (the device's main path reaches bridge
     thunks at nesting 2: the activation is entered through dispatch, the NT entry body f(c) calls out
     again), while a live import frame below (t->import_depth, the livelock1 law) still keeps the turn.
     Classification and protocol live in nt_bridge_tf64.h (via nt_driver64.h).
  2. child_d3d11_call timing statics -> file-scope atomics (main's turn-free Presents and the movie
     thread's turn-bound calls now touch the same counters; values unchanged).
  3. Direct-import wrapper fix: a non-turn-free wrapper body must not run turn-free when its enter hook
     skipped the acquire (turn-free bridge burst); the head of every non-turnfree wrapper re-takes first.
  4. d3dtf2/d3dtf4/d3dtf5 Map/Unmap exact fast path (cls 3): a LOCK-FREE guest-arg probe (se_d3d11_tf_probe64)
     decides declines before any bridge work, a buffer Unmap whose window only turns stale and a buffer
     Map that REVIVES the resource's own stale window or TAKES OVER an equal-bytes stale window at the
     returned slice are served under bridge_lock WITHOUT the turn (no registry mutation at all, no
     GetDesc - the immutable-desc eligibility is cached on the object slot); a Map whose slice is not
     published parks the result and completes the exact turn-bound tail under the re-taken turn
     (se_d3d11_tf_map64/... in guest_bridge_api). d3dtf4 also batches the per-call counters per thread
     (se64_bridge_tf_fold64) and drops the lazily held turn only from the second consecutive eligible
     call of a burst. d3dtf5 (the Odin O2 boot law): a Map with no revivable own window over a saturated
     table declines BEFORE the native Map, and a raced Unmap serve returns 1 = clean DECLINE (never a
     stop) - everything the route cannot serve exactly falls back to the unchanged turn-bound body.

  d3dtf_driver_patch64.py DRIVER_IN.c --output DRIVER_OUT.c
"""
import argparse, hashlib, re

def once(text, old, new):
    n = text.count(old)
    if n != 1:
        raise ValueError(f'anchor count {n} != 1: {old[:90]!r}')
    return text.replace(old, new, 1)

DEFS = ('/* R21 d3dtf1: shared D3D11 timing statics, hoisted to file scope so the turn-bound Present\n'
        ' * epilogue (this file, above) and the turn-free route (below) update the same counters. */\n'
        'static uint64_t se64_bridge_tf_d3d11_ns64,se64_bridge_tf_present_ns64,se64_bridge_tf_present_count64,se64_bridge_tf_wall64;\n')

ROUTE = r'''/* ---- R21 se64-glm-d3dtf2/d3dtf4: turn-free D3D11/DXGI bridge route (se64.nt '2b'; nt_bridge_tf64.h) ----
 * Runs at the top of BOTH dispatchers (initialize() gives the MAIN CPU dispatch(), child_fixture_start()
 * gives guest threads child_diagnostic_dispatch() - the d3dtf1 hook only covered the second, so on
 * the device main's bridge calls never reached it and calls=0), the first driver frame that knows the
 * target, BEFORE the unchanged acquire bracket. Eligible (A)/(C) methods (classification:
 * bridge_tf_inventory64.tsv) run under the bridge mutex WITHOUT the process turn - main's bridge work
 * overlaps the JobThreads' turn-held work, the movie thread's Tier-0 bridge calls keep serializing on
 * the same mutex exactly as before. Map and Unmap (kind 1 slots 14/15) reach mapping.check/publish/
 * revoke -> child_d3d11_map_* -> se_heap_map / se_heap_remove64 region publication +
 * se_execution_refresh, so they keep the turn - EXCEPT the d3dtf4 exact fast cases. A buffer Map
 * first passes the LOCK-FREE guest-argument probe (se_d3d11_tf_probe64: type/flags/sub/out params -
 * textures, staging, subresources and flagged maps decline before any bridge work, native call or
 * lock; the N4g arm paid 2.27M lock+GetDesc+scan admits for those), then the bridge-state admission
 * under the mutex. The served shapes mutate NO registry state:
 *  - the buffer Unmap whose window only turns STALE (the buffer Unmap body publishes/revokes nothing), and
 *  - the buffer Map (WRITE_DISCARD / WRITE_NO_OVERWRITE) that REVIVES the resource's own stale window
 *    (same slice, same bytes: no free window slot needed - the d3dtf2 free_window law kept map_fast=0
 *    on the device, whose 64-slot table is permanently saturated, and the d3dtf2 serve leaked a NEW
 *    slot + AddRef pair per Map until it died - no GetDesc: the immutable-desc eligibility is cached
 *    on the object slot when a window is created - no AddRef: the revived entry keeps its own refs) or
 *    TAKES OVER an equal-bytes stale window at the returned slice (the DXVK slice-reuse law behind
 *    nt64_map_supersede old==new: the turn-bound tail would revoke the LRU stale and supersede that
 *    region by an identical one).
 * A Map whose slice is not published parks the result in a carry, ends the burst, re-takes the turn
 * (never while holding the bridge mutex) and completes the exact turn-bound tail
 * (se_d3d11_tf_map_complete64). Everything else - textures, staging, subresources, flags, a live
 * window of the resource (double Map), no eligibility record yet, a Map with no revivable own window
 * over a saturated table (d3dtf5: the boot-time O2 shape - decline BEFORE the native Map), a raced
 * Unmap serve (d3dtf5: the serve's re-verify loss returns 1 = clean decline, never a stop), non-identity
 * windows, the pw/lane Map profiles, a callback reached from a host import - declines to the unchanged
 * turn-bound path (the O2 law: the route must DECLINE, never FAIL).
 * A lazily held turn is dropped FIRST with the BLOCKFREE protocol (se64_nt_turn_release_fn64) when
 * another CPU waits - d3dtf4: only from the SECOND consecutive eligible call of a burst (a lone
 * eligible call cannot overlap anything, and the N4g arm paid ~300us of FIFO re-take per burst while
 * its bursts averaged 7 calls; bench_d3dtf_route64 measures one release+acquire per Map/Unmap cycle
 * as the whole -20%) - uncontended it stays lazy, zero cost - and the re-take is lazy, at the next
 * protocol boundary that needs the turn (the next call-out's se64_nt_callout_enter64, this hook's
 * fix for any non-eligible target, the direct-import wrapper fix, or se64_nt_try64 after the
 * activation): a burst of consecutive eligible bridge call-outs then generates zero turn traffic
 * instead of one FIFO ticket queue per call. Per-call counters are TLS-batched
 * (se64_bridge_tf_fold64). Nesting: ANY call-out nesting >= 1 engages (the device's main path
 * reaches bridge thunks at nest 2: the activation was entered through dispatch, the NT entry body
 * f(c) calls out again); nest 0 (Tier-0/dispatch-internal) and any live import frame
 * (t->import_depth, the livelock1 law: a guest callback reached from a host import keeps the turn)
 * keep the turn. Lock order: the turn is never acquired while the bridge mutex is held, and the
 * mutex bracket never contains a dispatch recursion (nest >= 1 only; the bridge never dispatches
 * back), so the existing non-recursive bridge_lock stays sufficient. */
static int se64_bridge_tf_gate64(SeCpu*c,uint64_t target){
 (void)c;
 if(!__builtin_expect(__atomic_load_n(&se64_bridge_tf_enabled64,__ATOMIC_RELAXED),0))return 0;
 if(se64_bridge_burst64)return 1; /* a turn-free burst must be fixed here even for non-bridge targets */
 if(!se64_nt_active64||se64_nt_callout_nest64<1)return 0; /* d3dtf2: ANY call-out nesting >= 1 */
 SeExecutionTurn*t=c?(SeExecutionTurn*)c->execution_context:NULL;
 if(t&&t->import_depth)return 0; /* d3dtf2: live import frame below keeps the turn (livelock1 law) */
 return se64_bridge_tf_classify64(target)!=0;
}
static int se64_bridge_tf_route64(SeCpu*c,uint64_t target,int*handled){
 *handled=0;
 const int cls=se64_bridge_tf_classify64(target);
 SeExecutionTurn*t=c?(SeExecutionTurn*)c->execution_context:NULL;
 if((cls!=1&&cls!=2&&cls!=3)||!t||!t->process||(!se64_bridge_burst64&&!t->held)){
  if(cls==3)se64_bridge_tf_batch64.declines++;
  se64_bridge_tf_burst_len64=0; /* d3dtf4: nothing was served - the run is broken */
  if(se64_bridge_burst64&&se64_bridge_burst_fix64(c))return c->error?c->error:(c->error=SE_TARGET);
  return 0;
 }
 if(cls==3){ /* d3dtf2/d3dtf4: Map/Unmap - the lock-free probe, then the exact fast cases */
  if(se_d3d11_pw_enabled64()||se_d3d11_lane_active64){ /* these profiles have their own Map law */
   se64_bridge_tf_batch64.declines++;se64_bridge_tf_burst_len64=0;
   if(se64_bridge_burst64&&se64_bridge_burst_fix64(c))return c->error?c->error:(c->error=SE_TARGET);
   return 0;
  }
  if(!se_d3d11_tf_probe64(c,child_d3d11,target)){ /* d3dtf4: pure guest-arg predicates, NO lock, NO native call */
   se64_bridge_tf_batch64.declines++;se64_bridge_tf_burst_len64=0;
   if(se64_bridge_burst64&&se64_bridge_burst_fix64(c))return c->error?c->error:(c->error=SE_TARGET);
   return 0;
  }
  int admitted=0;
  pthread_mutex_lock(&bridge_lock);
  admitted=se_d3d11_tf_admit64(c,child_d3d11,target); /* turn held or burst: the turn-bound lock order */
  pthread_mutex_unlock(&bridge_lock);
  if(!admitted){
   se64_bridge_tf_batch64.declines++;se64_bridge_tf_burst_len64=0;
   if(se64_bridge_burst64&&se64_bridge_burst_fix64(c))return c->error?c->error:(c->error=SE_TARGET);
   return 0;
  }
  *handled=1;
  if(!se64_bridge_burst64){
   if(++se64_bridge_tf_burst_len64>=2&&__builtin_expect(__atomic_load_n(&t->process->waiters,__ATOMIC_SEQ_CST),0)){
    if(t->space)c->region_count=t->space->count; /* registry snapshot while the turn is still ours */
    const int r=se64_nt_turn_release_fn64(c);    /* BLOCKFREE drop: 1 released / 0 nothing held */
    if(r<0)return c->error?c->error:(c->error=SE_TARGET);
    if(r==1){se64_bridge_burst64=1;se64_bridge_tf_burst_len64=0;se64_bridge_tf_fold64();SE_BRIDGE_TF_ADD64(drops);}
   }else se64_bridge_tf_batch64.drop_keep++; /* uncontended or the burst's first call: stay lazy, byte-identical cost */
  }
  struct timespec t0,t1;const uint64_t tf_scale=se64_bridge_tf_timed64(0);if(tf_scale)clock_gettime(CLOCK_MONOTONIC,&t0); /* hotpath2: sampled 1/64 (see se64_bridge_tf_timed64) */
  int rc;
  if(admitted==1){ /* buffer Unmap fast: the exact turn-bound body, pure bridge state (window -> stale) */
   const uint64_t tf_resource=target==UINT64_C(0x70050010f0)?se_winarg(c,1):0; /* read BEFORE the serve pops the return slot */
   if(c->error)return c->error;
   int raced=0;
   pthread_mutex_lock(&bridge_lock);
   rc=se_d3d11_tf_unmap64(c,child_d3d11,target);
   if(rc==1)raced=1; /* d3dtf5: the serve's re-verify raced away (admit and serve are DIFFERENT mutex sections) - no state touched */
   else if(!rc&&!c->error&&tf_resource){ /* the lane law (child_d3d11_lane_dispatch64): a successful Unmap served OUTSIDE the exclusive wrapper clears the diagnostic child_observed_mappings entry itself - without it the turn-bound Map postlude's registrations leak until child_observed_find(0)<0 stops rc=3 AFTER the body's finish (the N4d '2b' stop) */
    int om=child_observed_find(tf_resource);
    if(om>=0){child_observed_mappings[om].resource=0;child_observed_mappings[om].guest=0;child_observed_mappings[om].bytes=0;}
   }
   pthread_mutex_unlock(&bridge_lock);
   if(raced){ /* d3dtf5: DECLINE, never fail - the unchanged turn-bound body applies its own law ('b'-off identical) */
    se64_bridge_tf_batch64.declines++;se64_bridge_tf_burst_len64=0;
    if(se64_bridge_burst64&&se64_bridge_burst_fix64(c))return c->error?c->error:(c->error=SE_TARGET);
    *handled=0;
    return 0;
   }
   se64_bridge_tf_batch64.unmap_fast++;
  }else{
   uint64_t carry[10];int outcome=2;
   pthread_mutex_lock(&bridge_lock);
   rc=se_d3d11_tf_map64(c,child_d3d11,target,carry,&outcome);
   pthread_mutex_unlock(&bridge_lock);
   if(outcome==2){ /* raced away cleanly between admit and serve: no state touched, plain decline */
    se64_bridge_tf_batch64.declines++;se64_bridge_tf_burst_len64=0;
    if(se64_bridge_burst64&&se64_bridge_burst_fix64(c))return c->error?c->error:(c->error=SE_TARGET);
    *handled=0;
    if(rc==SE_TARGET)c->rip=target;
    return rc;
   }
   if(outcome==1){ /* slice not published / native failure with a saturated table: park -> end burst -> re-take the turn -> the exact turn-bound tail */
    if(se64_bridge_tf_burst_retake64(c))return c->error?c->error:(c->error=SE_TARGET);
    se64_bridge_tf_batch64.map_slow++;
    pthread_mutex_lock(&bridge_lock);
    rc=se_d3d11_tf_map_complete64(c,child_d3d11,carry);
    pthread_mutex_unlock(&bridge_lock);
   }else se64_bridge_tf_batch64.map_fast++; /* served turn-free: window revived/taken over, FAILED hr identical */
  }
  uint64_t dt=0;if(tf_scale){clock_gettime(CLOCK_MONOTONIC,&t1);dt=(uint64_t)(t1.tv_sec-t0.tv_sec)*1000000000u+(uint64_t)(t1.tv_nsec-t0.tv_nsec);}
  se64_bridge_tf_batch64.calls++;se64_bridge_tf_batch64.ns+=dt*tf_scale;
  if(!se64_bridge_tf_wall_set64){se64_bridge_tf_wall_set64=1;
   if(!__atomic_load_n(&se64_bridge_tf_wall64,__ATOMIC_RELAXED))
    __atomic_store_n(&se64_bridge_tf_wall64,(uint64_t)t0.tv_sec*1000000000u+(uint64_t)t0.tv_nsec,__ATOMIC_RELAXED);}
  if(__builtin_expect(se64_bridge_tf_batch64.calls>=32,0))se64_bridge_tf_fold64();
  if(rc==SE_TARGET)c->rip=target;
  return rc;
 }
 uint32_t sync=0;
 if(cls==2){sync=(uint32_t)se_winarg(c,1);if(c->error)return c->error;} /* read while the turn is still ours */
 *handled=1;
 if(!se64_bridge_burst64){
  if(++se64_bridge_tf_burst_len64>=2&&__builtin_expect(__atomic_load_n(&t->process->waiters,__ATOMIC_SEQ_CST),0)){
   if(t->space)c->region_count=t->space->count; /* registry snapshot while the turn is still ours */
   const int r=se64_nt_turn_release_fn64(c);    /* BLOCKFREE drop: 1 released / 0 nothing held */
   if(r<0)return c->error?c->error:(c->error=SE_TARGET);
   if(r==1){se64_bridge_burst64=1;se64_bridge_tf_burst_len64=0;se64_bridge_tf_fold64();SE_BRIDGE_TF_ADD64(drops);}
  }else se64_bridge_tf_batch64.drop_keep++; /* uncontended or the burst's first call: stay lazy, byte-identical cost */
 }
 struct timespec t0,t1;const uint64_t tf_scale=se64_bridge_tf_timed64(cls==2);if(tf_scale)clock_gettime(CLOCK_MONOTONIC,&t0); /* hotpath2: Present always exact */
 const int dxgi=cls==1&&target>=UINT64_C(0x7006000000)&&target<UINT64_C(0x7006004000);
 int rc;
 pthread_mutex_lock(&bridge_lock);
 rc=dxgi?se_dxgi_guest_dispatch(c,child_dxgi,target):se_d3d11_guest_dispatch(c,child_d3d11,target);
 pthread_mutex_unlock(&bridge_lock);
 uint64_t dt=0;if(tf_scale){clock_gettime(CLOCK_MONOTONIC,&t1);dt=(uint64_t)(t1.tv_sec-t0.tv_sec)*1000000000u+(uint64_t)(t1.tv_nsec-t0.tv_nsec);}
 se64_bridge_tf_batch64.calls++;se64_bridge_tf_batch64.ns+=dt*tf_scale;
 if(dxgi)__atomic_fetch_add(&se64_bridge_tf_stats64.dxgi,1,__ATOMIC_RELAXED);
 if(!se64_bridge_tf_wall_set64){se64_bridge_tf_wall_set64=1;
  if(!__atomic_load_n(&se64_bridge_tf_wall64,__ATOMIC_RELAXED))
   __atomic_store_n(&se64_bridge_tf_wall64,(uint64_t)t0.tv_sec*1000000000u+(uint64_t)t0.tv_nsec,__ATOMIC_RELAXED);}
 if(cls==2){ /* Present: the driver's pacing + timing law, turn-free (this thread is off the turn) */
  const uint64_t present_n=__atomic_add_fetch(&se64_bridge_tf_present_count64,1,__ATOMIC_RELAXED);
  __atomic_fetch_add(&se64_bridge_tf_present_ns64,dt,__ATOMIC_RELAXED);
  SE_BRIDGE_TF_ADD64(presents);
  se64_perf_present64();
  se64_bridge_tf_fold64(); /* the pacer below can sleep: publish the batched counters first */
  /* Opt-in test script SE64_SCRIPT_KEYS (unchanged law; the explicit profile-stop check of the
   * turn-bound epilogue is not re-checked turn-free - its stop would be a false failure under 'b'). */
  {static char*script;static int parsed;if(!parsed){parsed=1;const char*v=getenv("SE64_SCRIPT_KEYS");if(v)script=strdup(v);}
   if(script){char*p=script;while(*p){unsigned long long at=strtoull(p,&p,10);if(*p!=':')break;int sc=(int)strtol(p+1,&p,10);if(*p!=':')break;int down=(int)strtol(p+1,&p,10);
     if(at==present_n){int ok=se_native_sdl_inject_key(sc,down);fprintf(stderr,"scripted_key present=%llu scancode=%d down=%d queued=%d\n",(unsigned long long)present_n,sc,down,ok);}
     if(*p==',')++p;else break;}}}
  if(present_n%100==0){se64_bridge_tf_fold64();const uint64_t wall=(uint64_t)t1.tv_sec*1000000000u+(uint64_t)t1.tv_nsec-__atomic_load_n(&se64_bridge_tf_wall64,__ATOMIC_RELAXED);
   fprintf(stderr,"d3d11_timing presents=%llu wall_ms=%llu d3d11_ms=%llu present_ms=%llu bridge_tf=1\n",(unsigned long long)present_n,(unsigned long long)(wall/1000000u),
    (unsigned long long)(__atomic_load_n(&se64_bridge_tf_d3d11_ns64,__ATOMIC_RELAXED)/1000000u),
    (unsigned long long)(__atomic_load_n(&se64_bridge_tf_present_ns64,__ATOMIC_RELAXED)/1000000u));se64_log_tick64();}
  {const char*vsync_profile=getenv("SE64_PRESENT_VSYNC");
   if(se64_bridge_tf_pacer64(sync,vsync_profile&&vsync_profile[0]=='1'&&!vsync_profile[1]))return c->error?c->error:(c->error=SE_TARGET);}
 }
 if(__builtin_expect(se64_bridge_tf_batch64.calls>=32,0))se64_bridge_tf_fold64();
 if(rc==SE_TARGET)c->rip=target;
 return rc;
}
'''

HOOK = (' {if(__builtin_expect(se64_bridge_tf_gate64(c,target),0)){int handled=0;'
        'const int btf_rc=se64_bridge_tf_route64(c,target,&handled);if(handled)return btf_rc;}}\n')

WRAPPER_FIX = ('if(__builtin_expect(se64_bridge_burst64,0)&&se64_bridge_burst_fix64(c))'
               'return c->error?c->error:(c->error=SE_TARGET);')

# R21 d3dtf5 (the O2b law): the optional mapping.view hook the bridge Map body calls when its
# snapshot guest-pointer validation fails - live-registry re-validate + one refresh (serialize,
# never fail). Bound by step 4 below.
VIEW_HOOK = r'''static int child_d3d11_view_live64(SeCpu*c,void*context,uint64_t guest,uint64_t bytes,int write){
 /* R21 d3dtf5 (the Odin arm O2b law, '2awq12', 'b' OFF): the turn holder's cached region view
  * can be STALE against the live shared registry - a turn-free import on another host thread
  * (the N3z premise break on the WRITE side: vm commit/decommit publishers no longer all hold
  * the process turn) mutates the registry and refreshes only its OWN view. The turn-bound Map
  * body's output validation then fails SE_MEMORY for an address that is valid process-wide
  * (the O2b signature: Map NO_OVERWRITE on a save-load child, rc=1 with rip left at the
  * callsite, the frontier view one entry off the registry). Re-validate ONCE under the
  * regions gate; a covered range refreshes the caller (retry the validation - serialize);
  * a range invalid in the live registry too keeps the caller's unchanged stop. */
 SeExecutionTurn*owner=context,*t=c?c->execution_context:NULL;
 if(!c||owner!=&main_guest_turn||!t||!t->held||!t->space||t->space!=owner->space)return 0;
 SeHeap*h=t->space;int live=0;
 pthread_rwlock_rdlock(&h->regions_gate);
 for(size_t i=0;i<h->count;++i){SeRegion*r=&h->regions[i];
  if(guest>=r->base&&bytes<=r->size&&guest-r->base<=r->size-bytes&&(!write||r->writable)){live=1;break;}}
 pthread_rwlock_unlock(&h->regions_gate);
 if(live)se_execution_refresh(c,t);
 return live;
}
'''

def patch(text):
    if 'se64_bridge_tf_route64' in text or 'se64_bridge_tf64.h' in text:
        raise ValueError('already patched')
    # 0. shared timing statics right after the NT driver include: the turn-bound Present epilogue
    #    (above the route's insertion point) references them from step 2's atomic rewrites
    text = once(text, '#include "nt_driver64.h"\n', '#include "nt_driver64.h"\n' + DEFS)
    # 1. the route before the FIRST dispatcher (initialize() gives the MAIN CPU dispatch()), then the
    #    hook at the top of BOTH dispatchers (child_fixture_start() gives guest threads the diagnostic
    #    one) - d3dtf1 hooked only the second, so main's bridge calls never reached the route
    text = once(text, 'static int dispatch(SeCpu*c,uint64_t target){\n',
                ROUTE + 'static int dispatch(SeCpu*c,uint64_t target){\n' + HOOK)
    text = once(text, 'static int child_diagnostic_dispatch(SeCpu*c,uint64_t target){\n',
                'static int child_diagnostic_dispatch(SeCpu*c,uint64_t target){\n' + HOOK)
    # 2. child_d3d11_call timing statics -> file-scope atomics shared with the turn-free route
    text = once(text, ' static uint64_t d3d11_ns,present_ns,present_count,wall_start;\n', '')
    text = once(text, 'if(!wall_start)wall_start=(uint64_t)t0.tv_sec*1000000000u+(uint64_t)t0.tv_nsec;',
                'if(!__atomic_load_n(&se64_bridge_tf_wall64,__ATOMIC_RELAXED))'
                '__atomic_store_n(&se64_bridge_tf_wall64,(uint64_t)t0.tv_sec*1000000000u+(uint64_t)t0.tv_nsec,__ATOMIC_RELAXED);')
    text = once(text, 'd3d11_ns+=dt;if(present_interval!=UINT32_MAX){present_ns+=dt;\n  ++present_count;se64_perf_present64();',
                '__atomic_fetch_add(&se64_bridge_tf_d3d11_ns64,dt,__ATOMIC_RELAXED);if(present_interval!=UINT32_MAX){'
                '__atomic_fetch_add(&se64_bridge_tf_present_ns64,dt,__ATOMIC_RELAXED);\n'
                '  {const uint64_t present_n=__atomic_add_fetch(&se64_bridge_tf_present_count64,1,__ATOMIC_RELAXED);se64_perf_present64();')
    text = once(text, 'if(at==present_count){int ok=se_native_sdl_inject_key(sc,down);fprintf(stderr,"scripted_key present=%llu scancode=%d down=%d queued=%d\\n",(unsigned long long)present_count,',
                'if(at==present_n){int ok=se_native_sdl_inject_key(sc,down);fprintf(stderr,"scripted_key present=%llu scancode=%d down=%d queued=%d\\n",(unsigned long long)present_n,')
    text = once(text, 'if(present_count%100==0){uint64_t wall=(uint64_t)t1.tv_sec*1000000000u+(uint64_t)t1.tv_nsec-wall_start;',
                'if(present_n%100==0){uint64_t wall=(uint64_t)t1.tv_sec*1000000000u+(uint64_t)t1.tv_nsec-'
                '__atomic_load_n(&se64_bridge_tf_wall64,__ATOMIC_RELAXED);')
    text = once(text, '(unsigned long long)present_count,(unsigned long long)(wall/1000000u),(unsigned long long)(d3d11_ns/1000000u),(unsigned long long)(present_ns/1000000u)',
                '(unsigned long long)present_n,(unsigned long long)(wall/1000000u),'
                '(unsigned long long)(__atomic_load_n(&se64_bridge_tf_d3d11_ns64,__ATOMIC_RELAXED)/1000000u),'
                '(unsigned long long)(__atomic_load_n(&se64_bridge_tf_present_ns64,__ATOMIC_RELAXED)/1000000u)')
    # the ++present_count block opened one extra brace: close it after the timing line's closing brace
    text = once(text, '(unsigned long long)(__atomic_load_n(&se64_bridge_tf_present_ns64,__ATOMIC_RELAXED)/1000000u));se64_log_tick64();}}}',
                '(unsigned long long)(__atomic_load_n(&se64_bridge_tf_present_ns64,__ATOMIC_RELAXED)/1000000u));se64_log_tick64();}}}}')
    # 3. direct-import wrapper fix: non-turnfree wrappers re-take the turn first when the enter hook skipped
    #    (anchor: the uniform wrapper head; skips the turn-free wrappers, whose body follows with the
    #    se64_nt_tf_ctx64 branch, with or without the ntdiag stamp in between - the lookahead tests the
    #    optional stamp itself so regex backtracking cannot re-match inside a turn-free wrapper)
    pat = re.compile(r'(\(void\)target;)((?:se_ntdiag_stamp_imp64\(target\);)?)(?!(?:se_ntdiag_stamp_imp64\(target\);)?if\(se64_nt_tf_ctx64)')
    stamps = len(pat.findall(text))
    if not stamps:
        raise ValueError('wrapper head anchor not found')
    text = pat.sub(lambda m: m.group(0) + WRAPPER_FIX, text)
    # 4. R21 d3dtf5 (the O2b law): bind the optional mapping.view hook (live re-validate + one
    #    refresh when the process-wide registry covers a range the caller's stale snapshot
    #    missed) and define it beside the other Map hooks, before the binding that uses it
    text = once(text, 'static SeD3D11GuestProvider*child_d3d11;',
                VIEW_HOOK + 'static SeD3D11GuestProvider*child_d3d11;')
    text = once(text,
                'SeD3D11GuestMapping mapping={&main_guest_turn,child_d3d11_map_check,'
                'child_d3d11_map_publish,child_d3d11_map_revoke};',
                'SeD3D11GuestMapping mapping={&main_guest_turn,child_d3d11_map_check,'
                'child_d3d11_map_publish,child_d3d11_map_revoke,child_d3d11_view_live64};')
    # 5. R21 tfaudit1 (H2/H2b): the turn-bound Map/Unmap POSTLUDE runs after the dispatch
    #    bracket released bridge_lock, yet it mutates the observed-mapping table (find(0)+
    #    stores at Map, find(res)+zero stores at Unmap) and reads the bridge object table
    #    through the description probes - while the 'b' route's fast Unmap clears its
    #    observed slot INSIDE bridge_lock (d3dtf3 lane law) and every other bridge-state
    #    writer holds it. The asymmetric locking is the tfrace class on this structure: a
    #    find(0) can miss a slot mid-clear at 64/64 occupancy -> om<0 -> rc=3 SE_TARGET on
    #    a valid Map (the N4d signature), and a registration racing a clear can tear an
    #    entry (resource set, guest/bytes zero) or lose a registration. Bracket exactly the
    #    two default-profile postlude sites under the SAME leaf mutex, in the same
    #    turn-held lock order the dispatch bracket already uses; with 'b' disarmed the
    #    mutex is uncontended between those points (every other bridge-state writer is
    #    turn-held or the already-locked Present path), so behaviour is identical.
    text = once(text,
        '  {int om=child_observed_find(0);if(om<0)return c->error=SE_TARGET;'
        'child_observed_mappings[om].resource=args[1];child_observed_mappings[om].guest=data;'
        'child_observed_mappings[om].bytes=observed_bytes;}',
        '  pthread_mutex_lock(&bridge_lock);{int om=child_observed_find(0);'
        'if(om<0){pthread_mutex_unlock(&bridge_lock);return c->error=SE_TARGET;}'
        'child_observed_mappings[om].resource=args[1];child_observed_mappings[om].guest=data;'
        'child_observed_mappings[om].bytes=observed_bytes;}pthread_mutex_unlock(&bridge_lock);')
    text = once(text,
        ' if(!rc&&target==UINT64_C(0x70050010f0)&&args[1]){int om=child_observed_find(args[1]);'
        'if(om>=0){child_observed_mappings[om].resource=0;child_observed_mappings[om].guest=0;'
        'child_observed_mappings[om].bytes=0;}}',
        ' if(!rc&&target==UINT64_C(0x70050010f0)&&args[1]){pthread_mutex_lock(&bridge_lock);'
        'int om=child_observed_find(args[1]);'
        'if(om>=0){child_observed_mappings[om].resource=0;child_observed_mappings[om].guest=0;'
        'child_observed_mappings[om].bytes=0;}pthread_mutex_unlock(&bridge_lock);}')
    # fail-closed structure law: every observed-table access of the DEFAULT profile (the
    # two postlude sites just bracketed + this patch's own tf clear) must sit inside a
    # bridge_lock bracket; the two capture-profile sites are env-gated diagnostics
    # (SE64_CAPTURE_INITIAL_TEXTURES) and are excluded by their exact co-text.
    locked_forms = text.count('pthread_mutex_lock(&bridge_lock);{int om=child_observed_find(0);') + \
                   text.count('pthread_mutex_lock(&bridge_lock);int om=child_observed_find(args[1]);')
    stripped = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    # the PARKED lane profile's own dispatch (child_d3d11_lane_dispatch64, all-v2 lanes:
    # not in any shipped profile) clears its observed entry outside every lock - the lane
    # line is parked (PLAN-SE64-NATIVE-TIER); excluded by its exact head anchor so any
    # drift of that shape fails the law instead of passing silently.
    lane_head = 'static int child_d3d11_lane_dispatch64(SeCpu*c,void*bridge,uint64_t target){'
    lane_span = (stripped.find(lane_head), -1)
    if lane_span[0] >= 0:
        lane_span = (lane_span[0], stripped.find('\nstatic ', lane_span[0] + len(lane_head)))
    unlocked = 0
    for m in re.finditer(r'child_observed_find\(', stripped):
        if lane_span[0] <= m.start() < lane_span[1]:
            continue  # parked lane profile (documented deviation, head-anchored)
        line_start = stripped.rfind('\n', 0, m.start()) + 1
        line = stripped[line_start:stripped.find('\n', m.start())]
        prev = stripped[stripped.rfind('\n', 0, line_start - 1) + 1:line_start] if line_start else ''
        if line.startswith('static int child_observed_find'):
            continue  # the table helper's own definition
        if 'pthread_mutex_lock(&bridge_lock)' in line:
            continue
        if 'getenv("SE64_CAPTURE_INITIAL_TEXTURES")' in line + prev or 'free(map_expected);' in line:
            continue  # capture-profile diagnostics (env-gated)
        pre = stripped[max(0, m.start() - 800):m.start()]
        if 'pthread_mutex_lock(&bridge_lock)' in pre.split('pthread_mutex_unlock(&bridge_lock)')[-1]:
            continue
        unlocked += 1
    if locked_forms != 2 or unlocked:
        raise ValueError(f'observed-table lock law violated: locked_forms={locked_forms} unlocked={unlocked}')
    # 6. R21 tfaudit1 (P1, the O5c audit): the publish hook gains the held-turn guard the
    #    revoke hook has had since tfrace2 (child_d3d11_map_revoke: "(c&&!t->held) -> stop").
    #    Every current caller holds the process turn (the turn-bound dispatch Map bodies and
    #    the parked tf_map_complete after its re-take), so the guard is behaviour-identical
    #    today - but the publish/revoke asymmetry is exactly what a FUTURE turn-free
    #    publisher needs: publish would append a region and refresh only its own CPU while
    #    snapshot readers run (the O2b/O2c/O5c class). Fail closed: an unguarded publish
    #    attempt stops SE_TARGET instead of racing. The supersede guard later in the body
    #    keeps its own (now redundant) t->held term.
    text = once(text,
        ' int rc=child_d3d11_map_check(c,context,guest,bytes);if(rc)return rc;if(!native)return c->error=SE_MEMORY;\n'
        ' SeExecutionTurn*t=c->execution_context;rc=se_heap_map(c,t->space,guest,bytes,native,0);if(!rc)se_execution_refresh(c,t);',
        ' SeExecutionTurn*t=c->execution_context;'
        'if(!t||!t->space||(c&&!t->held))return c?(c->error=SE_TARGET):SE_TARGET; /* R21 tfaudit1: revoke-guard parity - a publish needs the process turn */\n'
        ' int rc=child_d3d11_map_check(c,context,guest,bytes);if(rc)return rc;if(!native)return c->error=SE_MEMORY;\n'
        ' rc=se_heap_map(c,t->space,guest,bytes,native,0);if(!rc)se_execution_refresh(c,t);')
    # 6b. R21 root 2026-11-16 (Odin arms O6..O9, docs/SE64-30FPS-CHUNKS.md): the default D3D11 Unmap revoke
    #    (child_d3d11_map_revoke, non-permanent-window path) swap-removed its region holding ONLY the turn. Turn-free
    #    readers scan the live registry under the regions RDLOCK (tfrace1 view law) and are not excluded by the turn:
    #    a concurrent scan misses the region moved from the end into slot i (the end slot is zeroed) -> valid-address
    #    SE_MEMORY in memcpy / EnterCriticalSection rows. Same wrlock bracket as every other registry writer.
    #    Idempotent: a base already generated from the fixed child_pool_probe.py is left as is.
    revoke_old = (' for(size_t i=h->base_count;i<h->count;++i){SeRegion*r=&h->regions[i];\n'
                  '  if(r->base==guest&&r->size==bytes&&r->data==native&&!h->owned[i]){\n'
                  '   --h->count;h->regions[i]=h->regions[h->count];h->owned[i]=h->owned[h->count];'
                  'h->regions[h->count]=(SeRegion){0};h->owned[h->count]=0;if(c)se_execution_refresh(c,t);return SE_OK;\n'
                  '  }\n'
                  ' }\n'
                  ' return c?(c->error=SE_TARGET):SE_TARGET;\n'
                  '}')
    revoke_new = (' pthread_rwlock_wrlock(&h->regions_gate); /* R21 root: the turn does not exclude rdlock readers */\n'
                  ' for(size_t i=h->base_count;i<h->count;++i){SeRegion*r=&h->regions[i];\n'
                  '  if(r->base==guest&&r->size==bytes&&r->data==native&&!h->owned[i]){\n'
                  '   --h->count;h->regions[i]=h->regions[h->count];h->owned[i]=h->owned[h->count];'
                  'h->regions[h->count]=(SeRegion){0};h->owned[h->count]=0;se_regions_unlock64(&h->regions_gate);'
                  'if(c)se_execution_refresh(c,t);return SE_OK;\n'
                  '  }\n'
                  ' }\n'
                  ' se_regions_unlock64(&h->regions_gate);\n'
                  ' return c?(c->error=SE_TARGET):SE_TARGET;\n'
                  '}')
    if text.count(revoke_old) == 1:
        text = text.replace(revoke_old, revoke_new)
    elif ('pthread_rwlock_wrlock(&h->regions_gate); /* R21 root' in text
          or '/* R21 root 2026-11-16' in text):
        pass  # already fixed in the base text
    else:
        raise ValueError('child_d3d11_map_revoke body drifted: re-audit the revoke wrlock law')
    # 6c. R21 viewlaw1 (same law, second writer): child_redist_jump flipped the freshly published
    #    redist image's descriptor to read-only OUTSIDE any wrlock, right after se_heap_map released
    #    it (turn held only). A racing turn-free shared-view reader could then admit a checked WRITE
    #    into the read-only image (a fidelity gap, no miss/torn: single byte, the entry stays) - but
    #    the G1 law of tfrace_audit2.py refuses every registry mutation outside a wrlock section, so
    #    bracket it like every other writer. Idempotent: a base from the fixed source is left as is.
    redist_old = '  h->regions[h->count-1].writable=0;se_execution_refresh(c,turn);child_redist_images[k]=image;'
    redist_new = ('  pthread_rwlock_wrlock(&h->regions_gate);h->regions[h->count-1].writable=0;'
                  'se_regions_unlock64(&h->regions_gate);se_execution_refresh(c,turn);child_redist_images[k]=image;')
    if text.count(redist_old) == 1:
        text = text.replace(redist_old, redist_new)
    elif text.count(redist_new) == 1:
        pass  # already fixed in the base text
    else:
        raise ValueError('child_redist_jump read-only flip drifted: re-audit the G1 gate law')
    # 7. R21 tfaudit1: the DRIVER-level tfrace law, fail closed on the FINAL text - the
    #    tfrace2 import net proves no TURNFREE row reaches a registry write; this gate
    #    extends the same proof to every other turn-free context of the derived driver
    #    (the 'b' route, the se64_tf_* wrapper bodies, burst contexts) and pins the reader
    #    side of the tfrace1 view law (raw leave/enter discipline + publish guard parity).
    import os, sys, tfrace_audit2
    law_problems, _law_meta = tfrace_audit2.audit(text)
    _here = os.path.dirname(os.path.abspath(__file__))
    bridge_path = os.path.join(_here, 'd3d11', 'guest_bridge.hpp')
    if not os.path.isfile(bridge_path):
        bridge_path = os.path.join(_here, '..', '..', 'd3d11', 'guest_bridge.hpp')
    bridge_text = open(bridge_path).read()
    law_problems += tfrace_audit2.audit_bridge(bridge_text)
    if law_problems:
        raise ValueError('tfrace_audit2 driver+bridge law: ' + ' | '.join(law_problems[:6]))
    if text.count('{') != text.count('}') or text.count('(') != text.count(')'):
        raise ValueError('derived driver not balanced')
    return text, stamps

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('driver_in')
    ap.add_argument('--output', required=True)
    args = ap.parse_args()
    text = open(args.driver_in).read()
    out, stamps = patch(text)
    open(args.output, 'w').write(out)
    print('d3dtf wrappers_patched=%d sha=%s' % (stamps, hashlib.sha256(out.encode()).hexdigest()[:16]))

if __name__ == '__main__':
    main()
