"""Connect the bounded mixer/callback profile in the generated post-prefix driver.

Call at the end of child_pool_probe.patch_driver; stage STAGED in prepare.
The patch is exact-anchor, one-shot and leaves strict-prefix routes untouched.
"""
STAGED = ('xaudio_glue64.h', 'xaudio_mixer_route64.h')


def patch_xaudio_mixer_driver64(source):
    def replace(old, new):
        nonlocal source
        if source.count(old) != 1:
            raise ValueError('XAudio mixer adapter anchor count !=1: '+old[:90])
        source = source.replace(old, new, 1)

    replace('#include "xaudio27_api.h"',
            '#include "xaudio27_api.h"\n#include "xaudio_mixer_route64.h"')
    replace('static SeXAudio27*child_audio_proxy;',
            'static SeXAudio27*child_audio_proxy;\nstatic SeXAudioMixerRoute64 child_audio_mixer64;')
    replace('if(!child_audio_proxy)return c->error=SE_MEMORY;}\n uint64_t pc=c->rip,logical=',
            'if(!child_audio_proxy)return c->error=SE_MEMORY;'
            'se_xaudio_mixer_route_setup64(&child_audio_mixer64,child_audio_proxy,480,getenv("SE64_AUDIO_CAPTURE"),child_fixture_thread);if(se_xaudio_mixer_thread_setup64(&child_audio_mixer64,&guest_threads,getenv("SE64_AUDIO_CALLBACK_MODE")))return c->error=SE_TARGET;}\n uint64_t pc=c->rip,logical=')
    replace('int rc=se_xaudio27_route64(c,child_audio_proxy,target);',
            'int rc=se_xaudio_mixer_route64(c,&child_audio_mixer64,target);')
    replace('    se64_perf_dispatch64(target);',
            '    if(child_dispatch_armed&&target==SE_XAUDIO_WORKER64)return se_xaudio_mixer_worker64(c,&child_audio_mixer64);'
            'se64_perf_dispatch64(target);'
            'if(child_dispatch_armed){SeExecutionTurn*audio_turn=c->execution_context;if(audio_turn&&audio_turn->held&&child_audio_proxy){int audio_rc=se_xaudio_mixer_dispatch64(c,&child_audio_mixer64);if(audio_rc)return audio_rc;}}')
    return source
