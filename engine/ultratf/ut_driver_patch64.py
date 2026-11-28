#!/usr/bin/env python3
"""R21 se64-ultratf: derived-driver text patch (route census + stdio trace limiter).

usage: ut_driver_patch64.py <in child-locale-driver-save.c> <out>

Every hunk is anchored on text that must occur EXACTLY once (asserted). Hunks:
  H1 include ultratf/ut_diag64.h right after the shared d3d11 timing statics
  H2 child_d3d11_call: turn-bound entry counter (after the held/main check, before any other work)
  H3 se64_bridge_tf_try_dispatch64 (routefast): the two silent gate fallbacks count their reason for
     bridge targets (cls != 0); the served-or-not funnel counts every unhandled bridge target once
  H4 se64_bridge_tf_route_cls3_64: each decline site records WHY in a TLS (consumed by the funnel)
  H5 stdio import route: the per-call trace goes through se64_ut_stdio64 (limiter, SE64_QUIET_LOG=1)
  H6 serve_cls_fast64: a SERVED device Create* (slots 3..24) / context Map with FAILED(hr) is counted (hrfail)
Served turn-free calls execute only the funnel's `!*handled` test and H6's one range compare.
"""
import sys

src, dst = sys.argv[1], sys.argv[2]
s = open(src).read()


def sub(old, new, tag):
    global s
    n = s.count(old)
    assert n == 1, (tag, n)
    s = s.replace(old, new)
    print('ut hunk', tag, 'applied')


# H1
sub('static uint64_t se64_bridge_tf_d3d11_ns64,se64_bridge_tf_present_ns64,se64_bridge_tf_present_count64,se64_bridge_tf_wall64;\n',
    'static uint64_t se64_bridge_tf_d3d11_ns64,se64_bridge_tf_present_ns64,se64_bridge_tf_present_count64,se64_bridge_tf_wall64;\n'
    '#include "ultratf/ut_diag64.h" /* R21 se64-ultratf: route census + log-cap independent status sink */\n',
    'H1-include')

# H2
sub(' if(d3d11_turn!=&main_guest_turn){static unsigned non_main_calls;',
    ' se64_ut_tb64(d3d11_turn==&main_guest_turn,target); /* R21 se64-ultratf */\n'
    ' if(d3d11_turn!=&main_guest_turn){static unsigned non_main_calls;',
    'H2-turnbound')

# H3 (try_dispatch64, routefast branch)
old_td = (' const int cls_ex=se64_bridge_tf_classify_ex64(target);\n'
          ' if(__builtin_expect(!se64_bridge_burst64,0)){\n'
          '  if(!se64_nt_active64||se64_nt_callout_nest64<1)return 0;\n'
          '  SeExecutionTurn*t=c?(SeExecutionTurn*)c->execution_context:NULL;\n'
          '  if(t&&t->import_depth)return 0;\n'
          '  if(cls_ex==0&&!((__atomic_load_n(&se64_voice_tf_enabled64,__ATOMIC_RELAXED)&&se64_voice_tf_classify64(target))))return 0;\n'
          ' }\n'
          ' return se64_bridge_tf_serve_cls_fast64(c,target,handled,cls_ex);\n'
          '}\n')
new_td = (' const int cls_ex=se64_bridge_tf_classify_ex64(target);\n'
          ' if(__builtin_expect(!se64_bridge_burst64,0)){\n'
          '  if(!se64_nt_active64||se64_nt_callout_nest64<1){if(__builtin_expect(cls_ex!=0,0))se64_ut_fail64(c,target,cls_ex,se64_nt_active64?SE_UT_R_NEST0:SE_UT_R_NOACT);return 0;} /* ut */\n'
          '  SeExecutionTurn*t=c?(SeExecutionTurn*)c->execution_context:NULL;\n'
          '  if(t&&t->import_depth){if(cls_ex!=0)se64_ut_fail64(c,target,cls_ex,SE_UT_R_IMPORT);return 0;} /* ut */\n'
          '  if(cls_ex==0&&!((__atomic_load_n(&se64_voice_tf_enabled64,__ATOMIC_RELAXED)&&se64_voice_tf_classify64(target))))return 0;\n'
          ' }\n'
          ' {const int ut_rc=se64_bridge_tf_serve_cls_fast64(c,target,handled,cls_ex);\n'
          '  if(__builtin_expect(!*handled,0)&&cls_ex!=0)se64_ut_unhandled64(c,target,cls_ex); /* ut funnel */\n'
          '  return ut_rc;}\n'
          '}\n')
sub(old_td, new_td, 'H3-funnel')

# H4 (route_cls3_64 decline sites)
sub(' if(se_d3d11_pw_enabled64()||se_d3d11_lane_active64)\n  return se64_bridge_tf_decline64(c,target,1);\n',
    ' if(se_d3d11_pw_enabled64()||se_d3d11_lane_active64)\n  return se64_ut_c3why64=SE_UT_R_C3_LANE,se64_bridge_tf_decline64(c,target,1);\n',
    'H4-lane')
sub(' if(!se_d3d11_tf_probe64(c,child_d3d11,target))\n  return se64_bridge_tf_decline64(c,target,1);\n',
    ' if(!se_d3d11_tf_probe64(c,child_d3d11,target))\n  return se64_ut_c3why64=SE_UT_R_C3_PROBE,se64_bridge_tf_decline64(c,target,1);\n',
    'H4-probe')
sub('\n   if(outcome==2){\n    if(se64_bridge_tf_decline64(c,target,1))',
    '\n   if(outcome==2){se64_ut_c3why64=SE_UT_R_C3_LEAN;\n    if(se64_bridge_tf_decline64(c,target,1))',
    'H4-lean')
sub(' if(!admitted)return se64_bridge_tf_decline64(c,target,1);\n',
    ' if(!admitted)return se64_ut_c3why64=SE_UT_R_C3_ADMIT,se64_bridge_tf_decline64(c,target,1);\n',
    'H4-admit')
sub('\n  if(outcome==2){\n   if(se64_bridge_tf_decline64(c,target,1))',
    '\n  if(outcome==2){se64_ut_c3why64=SE_UT_R_C3_MAP;\n   if(se64_bridge_tf_decline64(c,target,1))',
    'H4-map')
sub('\n  if(raced){\n   *handled=0;\n',
    '\n  if(raced){se64_ut_c3why64=SE_UT_R_C3_RACE;\n   *handled=0;\n',
    'H4-race')

# H6 (serve_cls_fast64, served paths): FAILED HRESULT census of device Create* and context Map
sub('  int rc=se_d3d11_guest_dispatch_scoped64(c,child_d3d11,target);\n  pthread_mutex_unlock(&bridge_lock);\n  se64_bridge_tf_batch64.calls++;\n',
    '  int rc=se_d3d11_guest_dispatch_scoped64(c,child_d3d11,target);\n  pthread_mutex_unlock(&bridge_lock);\n'
    '  if(__builtin_expect(se64_ut_hr_target64(target),0)&&!rc&&(int32_t)c->r[0]<0)se64_ut_hr64(c,target); /* ut hr */\n'
    '  se64_bridge_tf_batch64.calls++;\n',
    'H6-hr-cls1')
sub('  return se64_bridge_tf_route_cls3_64(c,target,handled,t);\n return se64_bridge_tf_route_cold_other64(c,target,handled,t,cls_ex);\n',
    '  {const int ut_r3=se64_bridge_tf_route_cls3_64(c,target,handled,t);\n'
    '   if(__builtin_expect(*handled&&!ut_r3&&target==UINT64_C(0x70050010e0)&&(int32_t)c->r[0]<0,0))se64_ut_hr64(c,target); /* ut hr */\n'
    '   return ut_r3;}\n'
    ' return se64_bridge_tf_route_cold_other64(c,target,handled,t,cls_ex);\n',
    'H6-hr-cls3')

# H5 (stdio import trace)
sub('static unsigned logs;if(rc||(target!=UINT64_C(0x7001001c00)&&target!=UINT64_C(0x7001001d90))||logs<64){',
    'static unsigned logs;if(se64_ut_stdio64(target,rc,rc||(target!=UINT64_C(0x7001001c00)&&target!=UINT64_C(0x7001001d90))||logs<64)){',
    'H5-stdio')

open(dst, 'w').write(s)
print('UT_DRIVER_PATCH_OK')
