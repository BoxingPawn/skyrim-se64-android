#!/usr/bin/env python3
"""R21 se64-opus-audiotf (audiotf2): turn-free XAudio2 voice route, se64.nt letter 'v' (composes with 'b':
"2abvwq12"). Applied to the OUTPUT of d3dtf_driver_patch64.py (it extends the '2b' route and reuses its
turn-free burst protocol unchanged). Exact anchors, fail closed. Not applying this script = the driver
text is byte-identical to today's; applying it with 'v' absent from se64.nt = behaviour-identical (every
inserted statement is dominated by se64_voice_tf_enabled64, which only the 'v' letter sets).

Targets (turnbound-o13c.md rows 3/4/11, ~3.6k turn-taking call-outs/s on the Odin in-world):
  0x7009001190 IXAudio2SourceVoice::GetState  (voice bank slot 25)
  0x70090010c0 IXAudio2Voice::SetVolume       (slot 12)
  0x7009001100 IXAudio2Voice::SetOutputMatrix (slot 16)

Protocol: identical to the '2b' bridge route (nt_bridge_tf64.h): engaged only at NT call-out nesting >= 1
without a live import frame below; a lazily held turn is dropped with the BLOCKFREE protocol from the
second consecutive eligible call of a burst when another CPU waits; the provider body runs under the
provider's own audio_lock (se_xaudio27_voice_tf64 = the UNCHANGED voice_dispatch_locked), never under
bridge_lock and never while acquiring the turn. A decline (no dedicated mixer, mixer joining/failed,
audio_lock busy while the turn is still held, mixer/callback thread, any body error) changes nothing
and re-takes the turn (burst fix) so the unchanged turn-bound child_audio_call runs.
Laws: no region-registry write (tfrace_audit2 re-run on the final text), guest stores only via
se_store on the caller CPU's snapshot view (the same tfrace1 view law as the bridge route's (C) class).

  audiotf_driver_patch64.py DRIVER_D3DTF.c --output DRIVER_OUT.c
"""
import argparse, hashlib, os, sys

def once(text, old, new):
    n = text.count(old)
    if n != 1:
        raise ValueError(f'anchor count {n} != 1: {old[:90]!r}')
    return text.replace(old, new, 1)

VROUTE = r'''/* ---- R21 audiotf2: turn-free XAudio2 voice route (se64.nt 'v', with 'b'; audiotf_driver_patch64.py) ----
 * GetState/SetVolume/SetOutputMatrix of the voice thunk bank served under the provider's audio_lock
 * WITHOUT the process turn, inside the '2b' burst protocol. Decline = nothing changed, the burst is
 * fixed (turn re-taken) and the unchanged turn-bound child_audio_call runs. */
static int se64_voice_tf_enabled64;
static uint64_t se64_voice_tf_served64[3],se64_voice_tf_declines64,se64_voice_tf_drops64;
static int se64_voice_tf_classify64(uint64_t target){
 return target==SE_XAUDIO27_VOICE_THUNK+12*16||target==SE_XAUDIO27_VOICE_THUNK+16*16||target==SE_XAUDIO27_VOICE_THUNK+25*16;
}
static void se64_voice_tf_line64(FILE*out){
 if(!__atomic_load_n(&se64_voice_tf_enabled64,__ATOMIC_RELAXED)&&!__atomic_load_n(&se64_voice_tf_served64[2],__ATOMIC_RELAXED))return;
 fprintf(out,"nt64 voice_tf get_state=%llu set_volume=%llu set_output_matrix=%llu declines=%llu drops=%llu\n",
  (unsigned long long)__atomic_load_n(&se64_voice_tf_served64[2],__ATOMIC_RELAXED),
  (unsigned long long)__atomic_load_n(&se64_voice_tf_served64[0],__ATOMIC_RELAXED),
  (unsigned long long)__atomic_load_n(&se64_voice_tf_served64[1],__ATOMIC_RELAXED),
  (unsigned long long)__atomic_load_n(&se64_voice_tf_declines64,__ATOMIC_RELAXED),
  (unsigned long long)__atomic_load_n(&se64_voice_tf_drops64,__ATOMIC_RELAXED));
}
__attribute__((constructor)) static void se64_voice_tf_bind_ctor64(void){
 se64_nt_voice_tf_bind64=&se64_voice_tf_enabled64;se64_nt_voice_tf_line_fn64=se64_voice_tf_line64;
}
static int se64_voice_tf_decline64(SeCpu*c){
 __atomic_fetch_add(&se64_voice_tf_declines64,1,__ATOMIC_RELAXED);
 se64_bridge_tf_burst_len64=0; /* nothing served: the run is broken */
 if(se64_bridge_burst64&&se64_bridge_burst_fix64(c))return c->error?c->error:(c->error=SE_TARGET);
 return 0;
}
static int se64_voice_tf_route64(SeCpu*c,uint64_t target,int*handled){
 *handled=0;
 SeExecutionTurn*t=c?(SeExecutionTurn*)c->execution_context:NULL;
 SeXAudioMixerRoute64*s=&child_audio_mixer64;
 if(!t||!t->process||(!se64_bridge_burst64&&!t->held)||c->error||!child_dispatch_armed||!child_audio_proxy||
    s->glue.proxy!=child_audio_proxy||!__atomic_load_n(&s->dedicated,__ATOMIC_RELAXED)||
    __atomic_load_n(&s->joining,__ATOMIC_RELAXED)||__atomic_load_n(&s->worker_status,__ATOMIC_RELAXED))
  return se64_voice_tf_decline64(c);
 if(!se64_bridge_burst64){
  if(++se64_bridge_tf_burst_len64>=2&&__builtin_expect(__atomic_load_n(&t->process->waiters,__ATOMIC_SEQ_CST),0)){
   if(t->space)c->region_count=t->space->count; /* registry snapshot while the turn is still ours */
   const int r=se64_nt_turn_release_fn64(c);    /* BLOCKFREE drop: 1 released / 0 nothing held */
   if(r<0)return c->error?c->error:(c->error=SE_TARGET);
   if(r==1){se64_bridge_burst64=1;se64_bridge_tf_burst_len64=0;se64_bridge_tf_fold64();SE_BRIDGE_TF_ADD64(drops);
    __atomic_fetch_add(&se64_voice_tf_drops64,1,__ATOMIC_RELAXED);}
  }
 }
 /* still holding the lazy turn -> trylock only (alock's no-wait-under-turn law); dropped -> may wait */
 if(!se_xaudio27_voice_tf64(c,child_audio_proxy,target,!se64_bridge_burst64&&t->held))return se64_voice_tf_decline64(c);
 *handled=1;
 const unsigned k=target==SE_XAUDIO27_VOICE_THUNK+12*16?0u:target==SE_XAUDIO27_VOICE_THUNK+16*16?1u:2u;
 __atomic_fetch_add(&se64_voice_tf_served64[k],1,__ATOMIC_RELAXED);
 return c->error;
}
'''

GATE_OLD = ' return se64_bridge_tf_classify64(target)!=0;\n}\nstatic int se64_bridge_tf_route64('
GATE_NEW = (' return se64_bridge_tf_classify64(target)!=0||'
            '(__atomic_load_n(&se64_voice_tf_enabled64,__ATOMIC_RELAXED)&&se64_voice_tf_classify64(target));\n'
            '}\nstatic int se64_bridge_tf_route64(')
ROUTE_OLD = 'static int se64_bridge_tf_route64(SeCpu*c,uint64_t target,int*handled){\n *handled=0;\n'
ROUTE_NEW = (ROUTE_OLD + ' if(__atomic_load_n(&se64_voice_tf_enabled64,__ATOMIC_RELAXED)&&se64_voice_tf_classify64(target))'
             'return se64_voice_tf_route64(c,target,handled); /* R21 audiotf2 */\n')

def patch(text):
    if 'se64_voice_tf_route64' in text:
        raise ValueError('already patched')
    if 'se64_bridge_tf_route64' not in text:
        raise ValueError('apply d3dtf_driver_patch64.py first (the voice route rides the 2b burst protocol)')
    for need in ('static SeXAudioMixerRoute64 child_audio_mixer64;', 'static SeXAudio27*child_audio_proxy;',
                 'static int child_dispatch_armed;'):
        if text.find(need) < 0 or text.find(need) > text.find('static int se64_bridge_tf_gate64('):
            raise ValueError('driver state not declared before the route: ' + need)
    text = once(text, 'static int se64_bridge_tf_gate64(SeCpu*c,uint64_t target){\n',
                VROUTE + 'static int se64_bridge_tf_gate64(SeCpu*c,uint64_t target){\n')
    text = once(text, GATE_OLD, GATE_NEW)
    text = once(text, ROUTE_OLD, ROUTE_NEW)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
    import tfrace_audit2
    problems, _ = tfrace_audit2.audit(text)
    if problems:
        raise ValueError('tfrace_audit2 driver law: ' + ' | '.join(problems[:6]))
    if text.count('{') != text.count('}') or text.count('(') != text.count(')'):
        raise ValueError('derived driver not balanced')
    return text

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('driver_in')
    ap.add_argument('--output', required=True)
    a = ap.parse_args()
    out = patch(open(a.driver_in).read())
    open(a.output, 'w').write(out)
    print('audiotf sha=%s' % hashlib.sha256(out.encode()).hexdigest()[:16])

if __name__ == '__main__':
    main()
