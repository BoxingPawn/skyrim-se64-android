#!/usr/bin/env python3
"""Derive the native-tier (NT) driver from a PRIVATE generated child driver; the driver build then applies
managed_identity_recipe64.py (SE64_MANAGED_IDENTITY_BUILD=1). Exact anchors, fail closed. No guest-visible change:
  1. #include "nt_driver64.h" after heap64.h and route se_heap_map through the identity-alias wrapper.
  2. Page-align the host arrays that back guest bands (so they can be aliased at their guest address).
  3. Arm NT right after the strict prefix (child_after_strict_prefix=1).
  4. Dispatch hook: exact NT function entries, after the inner dispatcher's per-dispatch duties.
  5. D3D11 Map identity windows: the guest window check accepts native (identity) windows while NT is
     armed (the bridge returns the native pointer as the guest address, SE64_NT_IDENTITY_WINDOWS=1).

  nt_driver_patch64.py DRIVER_IN.c --output DRIVER_OUT.c
"""
import argparse, hashlib, json, re
from pathlib import Path


def once(text, old, new):
    n = text.count(old)
    if n != 1:
        raise ValueError(f'anchor count {n} != 1: {old[:80]!r}')
    return text.replace(old, new, 1)


ARRAYS = ('child_dxgi_memory', 'child_d3d11_memory', 'child_input_bytes', 'child_audio_proxy_bytes',
          'child_tm_cells', 'child_errno_cells', 'child_window_message_bytes', 'launch_command',
          'native_galaxy_error', 'child_ws2_scratch')
INSTANCES = ('child_msvcp', 'child_wic64', 'child_stl_throw64')


def patch(text):
    if '#include "managed_identity64.h"' in text:
        raise ValueError('apply this patch BEFORE managed_identity_recipe64.py (the driver build applies it)')
    if 'nt_driver64.h' in text:
        raise ValueError('already patched')
    text = once(text, '#include "heap64.h"\n', '#include "heap64.h"\n#include "nt_driver64.h"\n#define se_heap_map se64_nt_heap_map64\n')
    # arm N3o: reserve the fixed provider bands first thing in main (re-exec on an ASLR collision)
    text = once(text, 'int main(int argc,char **argv){\n', 'int main(int argc,char **argv){\n    se64_nt_early_bands64(argc,argv);\n')
    for name in ARRAYS:
        pat = re.compile(r'(static (?:uint8_t|unsigned char) ' + name + r'\[[^\]]+\])((?: __attribute__\(\(aligned\(\d+\)\)\))?);')
        m = list(pat.finditer(text))
        if len(m) != 1:
            raise ValueError(f'array declaration {name}: {len(m)} matches')
        text = text[:m[0].start()] + m[0].group(1) + ' __attribute__((aligned(4096)));' + text[m[0].end():]
    # bink handle bytes: replace its aligned(16)
    text = once(text, 'static uint8_t child_bink_handle_bytes[SE_BINK_HANDLE_BYTES] __attribute__((aligned(16)));',
                'static uint8_t child_bink_handle_bytes[SE_BINK_HANDLE_BYTES] __attribute__((aligned(4096)));')
    # kernel misc page (function-local static)
    text = once(text, ' static uint8_t page[4096];static const char text[]=', ' static uint8_t page[4096] __attribute__((aligned(4096)));static const char text[]=')
    for inst in INSTANCES:
        pat = re.compile(r'static (Se\w+) ' + inst + r';')
        m = list(pat.finditer(text))
        if len(m) != 1:
            raise ValueError(f'instance {inst}: {len(m)} matches')
        text = text[:m[0].start()] + f'static {m[0].group(1)} {inst} __attribute__((aligned(4096)));' + text[m[0].end():]
    # arm after the strict prefix
    # after the post-prefix main stack full commit / VM / CS expansion (an alias of the 16 KiB prefix stack at
    # 0x300000000 would collide with the committed main stack; device arm N1 exit 13), main still holds the turn
    text = once(text, 'main_continuation_active=1;main_guest_turn.quantum=1024;',
                'se64_nt_set_turn_impl64(se64_nt_turn_enter_impl64,se64_nt_turn_leave_impl64,se64_nt_turn_quantum_impl64);'
                'se64_nt_main_turn64=&main_guest_turn;se64_nt_mainprio_hook64=se64_nt_mainprio_set64;'
                'se64_nt_tf_held64=se64_nt_turn_held_impl64;'
                # R21 handoff1: bind the process execution state for the live se64.nt 'w' applier
                # (main holds the turn here, so main_guest_turn.process is set)
                'se64_nt_exec64=main_guest_turn.process?main_guest_turn.process:&guest_execution;'
                'se64_nt_wait_hook64=se64_nt_wait_mode_impl64;'
                # R21 audiotf1: bind the live se64.nt 'a' applier (xaudio_mixer_route64.h is
                # included by the driver's audio glue above; the applier forwards to
                # se_xaudio27_mixer_set_turnfree64 on the live route, a logged no-op before
                # the mastering voice creates the worker).
                'se64_nt_audio_hook64=se_xaudio_mixer_turnfree_apply64;'
                'se64_nt_arm64(&heap);main_continuation_active=1;main_guest_turn.quantum=1024;')
    # phase 5 parallel NT (se64.nt '2'): the process turn as legacy lock; defined after execution.h (mutex64.h
    # includes it). leave: no quantum while NT runs turn-free (next_yield = max keeps nt_poll64 on its fast path);
    # enter: FIFO admission as every other CPU, refreshed registry view, a fresh quantum.
    text = once(text, '#include "mutex64.h"\n',
                '#include "mutex64.h"\n'
                # '2...m' main priority (arm N4d2 ntdiag: the six JobThreads hold the turn ~23 s each as
                # ntlazy = pure NT code after a call-out, main queues behind whole 2^20-step quanta): when
                # the MAIN cpu has to wait, it pokes the current lazy NT holder's next_yield to 0 (its next
                # back-edge poll offers the turn) and every NT cpu admitted while main waits gets an
                # immediate quantum. Scheduling only - release still happens only at a back-edge poll with
                # import_depth == 0 (livelock1 law). Off ('m' absent): the enter impl is unchanged.
                'static int se64_nt_turn_enter_impl64(SeCpu*c){SeExecutionTurn*t=c?(SeExecutionTurn*)c->execution_context:NULL;'
                'if(!t||!t->process||t->held)return 0;'
                'int mp=__atomic_load_n(&se64_nt_mainprio64,__ATOMIC_RELAXED);int im=mp&&t==se64_nt_main_turn64;'
                'if(im){__atomic_store_n(&se64_nt_main_waiting64,1,__ATOMIC_RELEASE);SeExecutionTurn*h=__atomic_load_n(&se64_nt_lazy_holder64,__ATOMIC_ACQUIRE);if(h)__atomic_store_n(&h->next_yield,0,__ATOMIC_RELAXED);}'
                'if(se_execution_enter(t)){if(im)__atomic_store_n(&se64_nt_main_waiting64,0,__ATOMIC_RELEASE);c->error=SE_TARGET;return -1;}'
                'if(im)__atomic_store_n(&se64_nt_main_waiting64,0,__ATOMIC_RELEASE);'
                'se_execution_refresh(c,t);se64_nt_tf_view_snapshot64(c,t);t->next_yield=c->steps+__atomic_load_n(&se64_nt_quantum_steps64,__ATOMIC_RELAXED);'
                'if(mp&&!im){if(__atomic_load_n(&se64_nt_main_waiting64,__ATOMIC_ACQUIRE))t->next_yield=c->steps;__atomic_store_n(&se64_nt_lazy_holder64,t,__ATOMIC_RELEASE);}'
                'return 1;}\n'
                'static int se64_nt_turn_leave_impl64(SeCpu*c){SeExecutionTurn*t=c?(SeExecutionTurn*)c->execution_context:NULL;'
                'if(!t||!t->process||!t->held)return 0;se64_nt_tf_view_shared64(c,t);t->next_yield=UINT64_MAX;'
                '{SeExecutionTurn*x=t;__atomic_compare_exchange_n(&se64_nt_lazy_holder64,&x,NULL,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);}'
                'return se_execution_leave(t)?-1:1;}\n'
                # R21 livelock1 (arms N3d7/N3n): a quantum boundary releases iff NO host
                # import/provider frame is live below (t->import_depth == 0). The old nesting
                # verdict approximated that discriminator from the wrong side twice over:
                # nest >= 1 with only plain GUEST dispatch call-outs below was suppressed - the
                # JobThread spin cycles NT activations re-entered through the dispatcher (icall
                # bucket misses / Tier-0 helpers calling NT entries) and never returns to nesting
                # 0, so 15 turn waiters starved behind guest progress only they could make
                # (perf_turn_handoffs delta exactly 0) - and nest == 0 under a live import host
                # frame (a guest callback dispatched by driver se_call, e.g. an EH filter) could
                # still release. t->import_depth counts exactly the live provider frames
                # (dispatch's 0x7000000000..0x8000000000 bracket and se_execution_import_begin/
                # end), which IS the device arm N3 rule: guest callbacks reached from inside an
                # import (EH filters/funclets, qsort comparators, WndProc - the RaiseException
                # filter deadlock) never release, whatever the call-out nesting. The parameter is
                # now the '2e' eager-release request (1 at the outermost call-out leave, nest 0,
                # which keeps its pre-livelock1 unconditional shape); the quantum hook passes 0.
                'static int se64_nt_turn_quantum_impl64(SeCpu*c,int eager){SeExecutionTurn*t=c?(SeExecutionTurn*)c->execution_context:NULL;'
                'if(!t||!t->process||!t->held)return 0;'
                'if((!eager&&t->import_depth)||!__atomic_load_n(&t->process->waiters,__ATOMIC_SEQ_CST)){t->next_yield=c->steps+__atomic_load_n(&se64_nt_quantum_steps64,__ATOMIC_RELAXED);return 0;}'
                'se64_nt_tf_view_shared64(c,t);t->next_yield=UINT64_MAX;'
                '{SeExecutionTurn*x=t;__atomic_compare_exchange_n(&se64_nt_lazy_holder64,&x,NULL,0,__ATOMIC_RELEASE,__ATOMIC_RELAXED);}'
                'return se_execution_leave(t)?-1:1;}\n'
                # R21 handoff1: the se64.nt 'w' applier target. execution.h is in scope here; the
                # process pointer is captured at the arming site (declaration order of the driver's
                # turn objects is not visible yet at this include).
                # N3q follow-up of livelock1: the held query behind se64_nt_tf_ctx64's nest>=1 case.
                'static int se64_nt_turn_held_impl64(void*cpu){SeCpu*c=(SeCpu*)cpu;SeExecutionTurn*t=c?(SeExecutionTurn*)c->execution_context:NULL;'
                'if(!t||!t->process)return 1;return t->held?1:0;}\n'
                # R21 jobloop1: turn release/re-take for the pre-arm deferral of never-returning
                # thread loops (nt_driver64.h se64_nt_defer64). Plain execution.h primitives: the
                # deferral happens BEFORE arming (serial Tier-0 turn, no NT view/lazy holder yet);
                # a live import host frame below (import_depth) refuses - the wait would pin the turn.
                'static int se64_nt_defer_leave_impl64(SeCpu*c){SeExecutionTurn*t=c?(SeExecutionTurn*)c->execution_context:NULL;'
                'if(!t||!t->process)return 0;if(!t->held)return 2;if(t->import_depth)return 0;return se_execution_leave(t)?-1:1;}\n'
                'static int se64_nt_defer_enter_impl64(SeCpu*c){SeExecutionTurn*t=c?(SeExecutionTurn*)c->execution_context:NULL;'
                'if(!t||!t->process||t->held)return 0;if(se_execution_enter(t)){c->error=SE_TARGET;return -1;}se_execution_refresh(c,t);return 1;}\n'
                '__attribute__((constructor)) static void se64_nt_defer_bind64(void){'
                'se64_nt_defer_release_fn64=se64_nt_defer_leave_impl64;se64_nt_defer_acquire_fn64=se64_nt_defer_enter_impl64;}\n'
                'static SeExecution*se64_nt_exec64;'
                'static void se64_nt_wait_mode_impl64(int targeted,uint64_t spin_ns)'
                '{if(se64_nt_exec64)se_execution_wait_mode64(se64_nt_exec64,targeted,spin_ns);}\n')
    # R21 jobloop1: the dispatch front (input78f+, applied before this patch) serves published
    # targets in front of the inner NT hook; a deferral target (and, opt-in, every NT entry) is
    # declined there so the inner chain reaches se64_nt_try64. Absent front = no change.
    FRONT_HIT = ('  if((a&1u)||__atomic_load_n(&s->seq,__ATOMIC_ACQUIRE)!=a||!e)break;   /* publish in flight */\n'
                 '  *entry=e;*kind=k;return 1;\n')
    if 'SE64_DISPATCH_FRONT64' in text:
        text = once(text, FRONT_HIT, FRONT_HIT.replace('  *entry=e;',
                    '  if(se64_nt_front_decline64(target)){*why=SE64_FRONT_M_UNPUBLISHED;return 0;} /* R21 jobloop1 */\n  *entry=e;'))
    # dispatch hook after the per-dispatch duties of the inner dispatcher
    text = once(text, '    if(se_xaudio27_is_thunk64(target))return child_audio_call(c,target);\n',
                '    {int nt_rc;if(se64_nt_try64(c,target,&nt_rc))return nt_rc;}\n'
                '    if(se_xaudio27_is_thunk64(target))return child_audio_call(c,target);\n')
    # identity map windows: the band check accepts a native window outside the aperture while armed.
    # R21 se64-opus-drvsmall: an identity window keeps its own envelope - non-empty, no address
    # wrap, at most SE_D3D11_GUEST_IDENTITY_MAP_MAX_BYTES (256 MiB: the bridge's whole-VMA map chunks,
    # device O14 VMA = 64 MiB + 160 KiB; per-slice windows stay <= the 64 MiB ByteWidth caps) - the
    # band windows keep the unchanged fixed-slot law (base/stride/count and the 64 MiB cap).
    text = once(text, ' if(guest<SE_D3D11_GUEST_MAP_BASE||(guest-SE_D3D11_GUEST_MAP_BASE)%SE_D3D11_GUEST_MAP_MAX_BYTES',
                ' if((__atomic_load_n(&se64_nt_identity_windows64,__ATOMIC_RELAXED)&&guest>=SE64_NT_APERTURE_LIMIT64)?'
                '(!bytes||bytes>SE_D3D11_GUEST_IDENTITY_MAP_MAX_BYTES||guest>UINT64_MAX-bytes):'
                '(guest<SE_D3D11_GUEST_MAP_BASE||(guest-SE_D3D11_GUEST_MAP_BASE)%SE_D3D11_GUEST_MAP_MAX_BYTES')
    # the guarded expression continues on the same line with '||...)return'; close the extra paren
    i = text.index('(guest<SE_D3D11_GUEST_MAP_BASE||(guest-SE_D3D11_GUEST_MAP_BASE)%SE_D3D11_GUEST_MAP_MAX_BYTES',
                   text.index('bytes>SE_D3D11_GUEST_IDENTITY_MAP_MAX_BYTES||guest>UINT64_MAX-bytes):'))
    j = text.index(')return', i)
    text = text[:j] + ')' + text[j:]
    # post-Map validation of the returned guest pointer (buffer + Texture2D branches): accept identity windows
    band = ('(data<SE_D3D11_GUEST_MAP_BASE||(data-SE_D3D11_GUEST_MAP_BASE)%SE_D3D11_GUEST_MAP_MAX_BYTES||'
            '(data-SE_D3D11_GUEST_MAP_BASE)/SE_D3D11_GUEST_MAP_MAX_BYTES>=SE_D3D11_GUEST_MAP_WINDOWS)')
    if text.count(band) != 2:
        raise ValueError('post-Map window checks: %d' % text.count(band))
    text = text.replace(band, 'SE64_NT_WINDOW_BAD64(data)')
    # identity windows (device arm N1e): the bridge's band pre-check window(k) is only a placeholder (never
    # published) -> report overlaps, do not fail; publish supersedes stale identity windows of reused DXVK
    # slices; revoke accepts a superseded window once. All three are inert unless identity windows are on.
    placeholder = ('(__atomic_load_n(&se64_nt_identity_windows64,__ATOMIC_RELAXED)&&guest>=SE_D3D11_GUEST_MAP_BASE&&'
                   '!((guest-SE_D3D11_GUEST_MAP_BASE)%SE_D3D11_GUEST_MAP_MAX_BYTES)&&'
                   '(guest-SE_D3D11_GUEST_MAP_BASE)/SE_D3D11_GUEST_MAP_MAX_BYTES<SE_D3D11_GUEST_MAP_WINDOWS)')
    text = once(text, ' SeHeap*h=t->space;if(h->count>=SE_HEAP_REGIONS)return c->error=SE_MEMORY;',
                ' SeHeap*h=t->space;if(' + placeholder + '){se64_nt_map_overlap_log64(h,guest,bytes,"placeholder");'
                'return SE_OK;}if(h->count>=SE_HEAP_REGIONS)return c->error=SE_MEMORY;')
    text = once(text, ' for(size_t i=0;i<h->count;++i){SeRegion*r=&h->regions[i];if(r->base>UINT64_MAX-r->size||'
                '(guest<r->base+r->size&&r->base<guest+bytes))return c->error=SE_MEMORY;}',
                ' for(size_t i=0;i<h->count;++i){SeRegion*r=&h->regions[i];if(r->base>UINT64_MAX-r->size||'
                '(guest<r->base+r->size&&r->base<guest+bytes)){se64_nt_map_overlap_log64(h,guest,bytes,"check");'
                'return c->error=SE_MEMORY;}}')
    text = once(text, ' int rc=child_d3d11_map_check(c,context,guest,bytes);if(rc)return rc;if(!native)return c->error=SE_MEMORY;',
                ' if(__atomic_load_n(&se64_nt_identity_windows64,__ATOMIC_RELAXED)&&native&&'
                'guest==(uint64_t)(uintptr_t)native&&guest>=SE64_NT_APERTURE_LIMIT64&&c&&c->execution_context&&'
                '((SeExecutionTurn*)c->execution_context)->held&&((SeExecutionTurn*)c->execution_context)->space)'
                'se64_nt_supersede64(((SeExecutionTurn*)c->execution_context)->space,guest,bytes);\n'
                ' int rc=child_d3d11_map_check(c,context,guest,bytes);if(rc)return rc;if(!native)return c->error=SE_MEMORY;')
    # The superseded list is consulted FIRST: DXVK hands the same slice back (same base/size/data), so the
    # stale window's revoke would otherwise match and delete the NEW live window's region (device arm N2:
    # D3DXVec3TransformCoord then wrote into the live mapped buffer -> SE_MEMORY).
    text = once(text, ' SeHeap*h=t->space;\n static unsigned revoke_logs;',
                ' SeHeap*h=t->space;\n if(__atomic_load_n(&se64_nt_identity_windows64,__ATOMIC_RELAXED)&&'
                'se64_nt_superseded_take64(guest,bytes,native))return SE_OK;\n static unsigned revoke_logs;')
    # Post-prefix provider bands 0x7d.. move into the identity aperture (0x3d..): Android's dynamic linker may place
    # the 1.6 GB body bundle / the NT library / the Vulkan driver there (device arms N1c/N1d). Created after the
    # strict prefix only, never hardcoded by original code (MEMLAYOUT.md 3) -> not guest-observable before arming.
    for old, count in (('0x7d00000000', 2), ('0x7d00000050', 1), ('0x7d10000000', 2), ('0x7d20000000', 2),
                       ('0x7d40000000', None), ('0x7d60000000', 2), ('0x7d6b000000', 1), ('0x7d70000000', 2)):
        tok = 'UINT64_C(%s)' % old
        n = text.count(tok)
        if count is not None and n != count or n == 0:
            raise ValueError('band constant %s: %d' % (old, n))
        text = text.replace(tok, 'UINT64_C(0x3d%s)' % old[4:])
    # The diagnostic main exit (_exit(0) after main-continuation.json) skipped the stderr flush: with
    # SE64_QUIET_LOG the last <= 64 KiB (main_continue / main_gpr / NT lines) were lost (device arm N2b).
    text = once(text, 'if(fflush(output)||fclose(output))_exit(8);_exit(0);}',
                'if(fflush(output)||fclose(output))_exit(8);fflush(stderr);_exit(0);}')
    if text.count('{') != text.count('}') or text.count('(') != text.count(')'):
        raise ValueError('derived driver not balanced')
    return text


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('driver')
    ap.add_argument('--output', required=True)
    a = ap.parse_args()
    src, out = Path(a.driver), Path(a.output)
    if src.resolve() == out.resolve():
        raise ValueError('output must differ from input')
    text = src.read_text()
    res = patch(text)
    out.write_text(res)
    print(json.dumps({'input_sha256': hashlib.sha256(text.encode()).hexdigest(),
                      'output_sha256': hashlib.sha256(res.encode()).hexdigest()}))


if __name__ == '__main__':
    main()
