#!/usr/bin/env python3
"""SE64_PRESENT_AHB build option (R21 present2): inline the pure-GPU
AHardwareBuffer Present hook into the generated driver at the Present site.

What it does to a COPY of child-locale-driver.c (the staged original is never
mutated; build-driver-libmain.sh hands this script an owned path):

  1. Splices d3d11/present_ahb64.h (wire protocol + slot ring) and then
     android/app/src/main/cpp/se64_present_ahb_driver64.h (the hook; its
     `#include "present_ahb64.h"` line is stripped because the protocol text is
     already spliced in front of it) immediately BEFORE the file-scope
       static pthread_mutex_t bridge_lock=PTHREAD_MUTEX_INITIALIZER;
     declaration, so every reference in the hook precedes its use and the
     driver's own declarations are untouched.
  2. Inserts
       if(present_interval!=UINT32_MAX){se64_present_ahb_hook((void*)child_d3d11,(uint32_t)present_interval,&bridge_lock);}
     AFTER the Present dispatch else-line (the unlocked-branch dispatch of
     the guest Present) and BEFORE clock_gettime(&t1): the bridge Present
     already ran its context Flush inside the dispatch, so the frame's work
     is enqueued and the hook's own submit (FlushRenderingCommands +
     LockSubmissionQueue + copy + signal) lands strictly behind it on the
     same graphics queue. Keeping the call inside the t0..t1 window makes
     the driver's present_ns counter measure dispatch + blit - the number
     the 1.5 ms acceptance gate reads.

R21 present7 NT variant (d3dtf-patched driver text, se64.nt '2b' line):
the d3dtf_driver_patch64 step of the NT pipeline (mkdriver-w) removes the
per-function timing statics of the classic Present site (they become the
file-scope se64_bridge_tf_* atomics) AND adds a SECOND Present dispatch
site: se64_bridge_tf_route64, which handles Present turn-free when the
mode file carries 'b'. A driver text that carries the route therefore
gets the hook call at BOTH sites (they are mutually exclusive per frame:
the route returns handled=1 before child_d3d11_call runs):

  - classic site: same as above, but the anchor block is the d3dtf-rewritten
    head (atomic wall_start store instead of the statics line);
  - route site:
      if(cls==2){se64_present_ahb_hook((void*)child_d3d11,sync,&bridge_lock);}
    between the route's bridge_mutex unlock and its clock_gettime(&t1), so
    the blit lands behind the dispatched frame and INSIDE the route's
    t0..t1 window (se64_bridge_tf_present_ns64 measures dispatch + blit,
    the same law as the classic epilogue). sync is the SyncInterval the
    route read at its top (se_winarg(c,1), exactly the classic
    present_interval).

FAIL CLOSED: the recipe refuses to apply unless
  * the Present-site anchor block (present_interval decl, bridge-lock
    comment, timing statics) appears EXACTLY ONCE - either the classic
    (pre-d3dtf) or the d3dtf-rewritten variant, never both, never none
    (keeps the site shape the audited one),
  * the dispatch else-line anchor appears EXACTLY ONCE and the t1
    clock_gettime line directly follows it (any regeneration of the driver
    that touches the Present dispatch breaks the build until re-audited),
  * in the NT variant: the route's dxgi/d3d11 dispatch + unlock + t1 block
    appears EXACTLY ONCE (the route is present) and the classic statics
    anchor is absent; in the classic variant: the route must be absent,
  * the bridge_lock file-scope declaration appears EXACTLY ONCE,
  * the hook call text is not already present (idempotent refuse),
  * both header files exist and carry their include guards.

Default-off: the hook compiles in but stays inert unless the app process set
SE64_PRESENT_AHB_FD (only written when the profile enables SE64_PRESENT_AHB=1);
with no env the generated driver's behavior is byte-for-byte today's path.
"""
import argparse
import hashlib
import os
import sys

ANCHOR_PRESENT = (
    " uint32_t present_interval=target==UINT64_C(0x7005008080)?(uint32_t)args[1]:UINT32_MAX;\n"
    " /* Bridge lock: native D3D11 calls stay serialized even when Present runs without the guest turn. */\n"
    " static uint64_t d3d11_ns,present_ns,present_count,wall_start;\n"
)
# present7 NT variant: d3dtf_driver_patch64 removed the statics line and rewrote
# the wall_start store into the shared file-scope atomic (see the module docstring).
ANCHOR_PRESENT_NT = (
    " uint32_t present_interval=target==UINT64_C(0x7005008080)?(uint32_t)args[1]:UINT32_MAX;\n"
    " /* Bridge lock: native D3D11 calls stay serialized even when Present runs without the guest turn. */\n"
    " struct timespec t0,t1;clock_gettime(CLOCK_MONOTONIC,&t0);if(!__atomic_load_n(&se64_bridge_tf_wall64,__ATOMIC_RELAXED))"
    "__atomic_store_n(&se64_bridge_tf_wall64,(uint64_t)t0.tv_sec*1000000000u+(uint64_t)t0.tv_nsec,__ATOMIC_RELAXED);\n"
)
ANCHOR_PRESENT_SHA256 = None  # filled by --audit below; kept for documentation

ANCHOR_BRIDGE_LOCK = "static pthread_mutex_t bridge_lock=PTHREAD_MUTEX_INITIALIZER;\n"

HOOK_CALL = (
    " if(present_interval!=UINT32_MAX){se64_present_ahb_hook((void*)child_d3d11,(uint32_t)present_interval,&bridge_lock);}\n"
)

# present7 NT variant, second Present site: the d3dtf turn-free bridge route's
# dispatch (dxgi/d3d11 ternary exists only there); the hook call goes between
# the unlock and the route's t1 so it stays inside the route's timing window.
ANCHOR_ROUTE_DISPATCH = (
    " rc=dxgi?se_dxgi_guest_dispatch(c,child_dxgi,target):se_d3d11_guest_dispatch(c,child_d3d11,target);\n"
    " pthread_mutex_unlock(&bridge_lock);\n"
    " clock_gettime(CLOCK_MONOTONIC,&t1);\n"
)
# ahbnt61: the c39/libcdiet route (nt61 driver text) dispatches through the
# scoped d3d11 entry and takes t1 only under the sampled tf_scale (Present is
# always timed: se64_bridge_tf_timed64(cls==2)). Exactly one of the two route
# shapes must appear in an NT text (fail-closed); the hook call lands at the
# same place: after the unlock, before the t1 block.
ANCHOR_ROUTE_DISPATCH_SCOPED = (
    " rc=dxgi?se_dxgi_guest_dispatch(c,child_dxgi,target):se_d3d11_guest_dispatch_scoped64(c,child_d3d11,target); /* libcdiet gate scope */\n"
    " pthread_mutex_unlock(&bridge_lock);\n"
    " uint64_t dt=0;if(tf_scale){clock_gettime(CLOCK_MONOTONIC,&t1);"
)
ANCHOR_ROUTE_DISPATCH_SAMPLED = (
    " rc=dxgi?se_dxgi_guest_dispatch(c,child_dxgi,target):se_d3d11_guest_dispatch(c,child_d3d11,target);\n"
    " pthread_mutex_unlock(&bridge_lock);\n"
    " uint64_t dt=0;if(tf_scale){clock_gettime(CLOCK_MONOTONIC,&t1);"
)
ROUTE_HOOK_CALL = (
    " if(cls==2){se64_present_ahb_hook((void*)child_d3d11,sync,&bridge_lock);}\n"
)

# the unlocked-branch Present dispatch line; must be followed directly by the
# t1 clock_gettime so the hook call lands inside the timing window
ANCHOR_DISPATCH = (
    " }else{pthread_mutex_lock(&bridge_lock);rc=se_d3d11_guest_dispatch(c,child_d3d11,target);pthread_mutex_unlock(&bridge_lock);}\n"
)
ANCHOR_T1 = " clock_gettime(CLOCK_MONOTONIC,&t1);"

MARKER = "/* SE64_PRESENT_AHB64 spliced hook */\n"


def fail(msg):
    sys.stderr.write("present_ahb_recipe64: FAIL-CLOSED %s\n" % msg)
    raise SystemExit(2)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("driver_c")
    ap.add_argument("--output", required=True)
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument("--protocol", default=os.path.join(here, "d3d11", "present_ahb64.h"),
                    help="d3d11/present_ahb64.h")
    ap.add_argument("--hook", default=os.path.join(here, "android", "app", "src", "main", "cpp",
                                                   "se64_present_ahb_driver64.h"),
                    help="android/app/src/main/cpp/se64_present_ahb_driver64.h")
    ap.add_argument("--audit", action="store_true", help="print the anchor SHA and exit")
    args = ap.parse_args()

    anchor_sha = hashlib.sha256(ANCHOR_PRESENT.encode()).hexdigest()
    anchor_nt_sha = hashlib.sha256(ANCHOR_PRESENT_NT.encode()).hexdigest()
    anchor_route_sha = hashlib.sha256(ANCHOR_ROUTE_DISPATCH.encode()).hexdigest()
    if args.audit:
        print("anchor_present_sha256=%s" % anchor_sha)
        print("anchor_present_nt_sha256=%s" % anchor_nt_sha)
        print("anchor_route_dispatch_sha256=%s" % anchor_route_sha)
        print("anchor_route_dispatch_scoped_sha256=%s" % hashlib.sha256(ANCHOR_ROUTE_DISPATCH_SCOPED.encode()).hexdigest())
        return 0

    text = open(args.driver_c, "r", encoding="utf-8").read()
    proto = open(args.protocol, "r", encoding="utf-8").read()
    hook = open(args.hook, "r", encoding="utf-8").read()

    if MARKER in text:
        fail("driver already carries the AHB hook")
    n_classic = text.count(ANCHOR_PRESENT)
    n_nt = text.count(ANCHOR_PRESENT_NT)
    n_route_plain = text.count(ANCHOR_ROUTE_DISPATCH)
    n_route_scoped = text.count(ANCHOR_ROUTE_DISPATCH_SCOPED)
    n_route_sampled = text.count(ANCHOR_ROUTE_DISPATCH_SAMPLED)
    if sum(bool(x) for x in (n_route_plain, n_route_scoped, n_route_sampled)) > 1:
        fail("multiple route dispatch shapes present (unknown driver shape)")
    route_anchor = (ANCHOR_ROUTE_DISPATCH_SCOPED if n_route_scoped
                    else ANCHOR_ROUTE_DISPATCH_SAMPLED if n_route_sampled
                    else ANCHOR_ROUTE_DISPATCH)
    n_route = n_route_plain + n_route_scoped + n_route_sampled
    if n_classic and n_nt:
        fail("both classic and d3dtf Present-site anchors present (unknown driver shape)")
    if not n_classic and not n_nt:
        fail("Present-site anchor count=0 (classic=%d nt=%d); regenerate the audit with --audit" % (n_classic, n_nt))
    nt_variant = bool(n_nt)
    if n_classic != (0 if nt_variant else 1):
        fail("classic Present-site anchor count=%d (want %d)" % (n_classic, 0 if nt_variant else 1))
    if n_nt != (1 if nt_variant else 0):
        fail("d3dtf Present-site anchor count=%d (want %d)" % (n_nt, 1 if nt_variant else 0))
    if nt_variant and n_route != 1:
        fail("d3dtf text but route dispatch anchor count=%d (want 1)" % n_route)
    if not nt_variant and n_route:
        fail("classic text but the d3dtf route is present (unknown driver shape)")
    if text.count(ANCHOR_BRIDGE_LOCK) != 1:
        fail("bridge_lock anchor count=%d (want 1)" % text.count(ANCHOR_BRIDGE_LOCK))
    if text.count(ANCHOR_DISPATCH) != 1:
        fail("Present dispatch else-line anchor count=%d (want 1)" % text.count(ANCHOR_DISPATCH))
    if not text.count(ANCHOR_DISPATCH + ANCHOR_T1):
        fail("t1 clock_gettime does not directly follow the dispatch else-line")
    if HOOK_CALL in text or ROUTE_HOOK_CALL in text:
        fail("hook call already present")
    if '#include "present_ahb64.h"' not in hook:
        fail("hook header lost its protocol include line")
    if "SE64_PRESENT_AHB_DRIVER64_H" not in hook or "SE64_PRESENT_AHB64_H" not in proto:
        fail("header guards missing")

    hook_body = hook.replace('#include "present_ahb64.h" /* inlined verbatim by the recipe */', "/* present_ahb64.h spliced above by present_ahb_recipe64.py */")
    if '#include "present_ahb64.h"' in hook_body:
        fail("hook header still references the protocol header")

    splice = MARKER + proto + "\n" + hook_body + "/* end SE64_PRESENT_AHB64 splice */\n"

    # 1. hook implementation before the file-scope bridge_lock declaration
    idx = text.index(ANCHOR_BRIDGE_LOCK)
    text = text[:idx] + splice + text[idx:]

    # 2. hook call after the Present dispatch, inside the t0..t1 window
    idx = text.index(ANCHOR_DISPATCH) + len(ANCHOR_DISPATCH)
    text = text[:idx] + HOOK_CALL + text[idx:]

    # 3. present7 NT variant: the turn-free d3dtf route's Present, inside the
    #    route's own t0..t1 window (the route and child_d3d11_call are mutually
    #    exclusive per frame: handled=1 returns before child_d3d11_call runs)
    if nt_variant:
        idx = text.index(route_anchor)
        cut = idx + len(route_anchor.split("\n")[0]) + 1
        cut += len(" pthread_mutex_unlock(&bridge_lock);\n")
        if text[idx:cut].count("pthread_mutex_unlock(&bridge_lock);") != 1:
            fail("route cut lost the unlock line")
        text = text[:cut] + ROUTE_HOOK_CALL + text[cut:]

    with open(args.output, "w", encoding="utf-8") as f:
        f.write(text)
    variant = ("nt-d3dtf(route%s+classic sites)" % ("-scoped" if n_route_scoped else "")) if nt_variant else "classic"
    print("present_ahb_recipe64: OK variant=%s anchor_sha256=%s anchor_nt=%s anchor_route=%s out=%s spliced_bytes=%d"
          % (variant, anchor_sha, anchor_nt_sha, anchor_route_sha, args.output, len(splice)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
