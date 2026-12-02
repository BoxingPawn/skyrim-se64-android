#!/usr/bin/env python3
"""Prepare a bounded native child diagnostic from a privately verified prefix.

Existing AOT functions remain unchanged. Extra original targets are translated
from the user's PE; generated bodies and original data stay in the private
output directory. Generation is never execution coverage or oracle proof.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
from child_pool_probe import patch_driver
from pe64 import Image
from lift import Function

PINNED_IMAGE_SHA256 = '9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f'


def stage_translated_declarations64(directory, seed=None):
    """Stage the nl-only seed child-locale-driver.c must include.

    #include "translated-declarations.h" resolves beside the generated driver,
    but unlike the other nl seeds (translated.c, baseline-driver.c, input.bin)
    the file is never read as a prepare() input, so staging assemblies keep
    forgetting to copy it -> HOST and ARM driver builds abort at
    child-locale-driver.c:21 with no error at generation time (integration
    rounds 30 and 31). Resolve it here: explicit seed, already-staged copy, then
    the standard staging layout nl/ tree, failing loudly at prepare() time.
    """
    target = directory / 'translated-declarations.h'
    if target.exists():
        return target
    candidates = []
    if seed is not None:
        candidates.append(Path(seed))
    candidates += [directory.parent / 'nl' / 'translated-declarations.h',
                   directory.parent.parent / 'nl' / 'translated-declarations.h']
    for candidate in candidates:
        if candidate.exists():
            target.write_bytes(candidate.read_bytes())
            return target
    raise ValueError('translated-declarations.h missing: stage the nl seed next to '
                     'translated.c (child-locale-driver.c includes it and both driver '
                     'builds abort at generation output without it)')

def prepare(directory, image, targets, main_continuation=False, frontiers=(), local_indirect_targets=None, postprefix_swap=None, parallel_all=False, parallel_hot=False):
    if image.sha256 != PINNED_IMAGE_SHA256:
        raise ValueError('pool driver/object cache belongs to the pinned GOG image')
    if (image.pe.OPTIONAL_HEADER.SizeOfStackReserve,image.pe.OPTIONAL_HEADER.SizeOfStackCommit)!=(0x100000,0x1000):
        raise ValueError('explicit32K stack profile requires pinned PE1MiB reserve/4KiB commit')
    if (directory / 'input.bin').stat().st_size != 48:
        raise ValueError('pool diagnostic supports exactly one six-qword fixture')
    for name in ('identity_owner64.h', 'managed_identity64.h', 'managed_identity64.c', 'identity_access64.S', 'direct_memory64.h', 'direct_memory64.c', 'xaudio_glue64.h', 'xaudio_mixer_route64.h', 'trace_stream64.h', 'guest_callback64.h', 'apc64.h', 'alertable_wait64.h', 'file_apc64.h', 'module_thread_detach64.h', 'script_events64.h', 'platform_posix.h', 'thread64.h', 'original_reverb64.h', 'lock_or64.h', 'events.h', 'cxx_eh64.h', 'cxx_dispatch64.h', 'eh_glue64.h', 'semaphore.h', 'win64.h', 'logical_processor_info64.h', 'execution.h', 'contention64.h', 'execution_state64.h', 'crt.h', 'threads.h', 'guest_threads.h', 'vm64.h', 'thread_name_exception64.h', 'runtime.h', 'directory64.h', 'display_modes64.h', 'drvlog64.h', 'fatalstop64.h', 'stopdump64.h', 'folders64.h', 'file_attributes64.h', 'srwlock64.h', 'debugger64.h', 'xtime64.h', 'cxx_throw_diag64.h', 'guid64.h', 'winhttp64.h', 'thrd_sleep64.h', 'ini_write64.h', 'ini_missing_int64.h', 'geo64.h', 'wcstombs64.h', 'perf_counter64.h', 'qsort64.h', 'sleep64.h', 'spinwait64_ext.h', 'sleep_gate64.h', 'time_query_yield64.h', 'mutex64.h', 'time_scale64.h', 'watchdog64.h', 'perfstats64.h', 'livectl_switch64.h', 'livectl64.h', 'scan_hex64.h', 'scan_decimal64.h', 'stock_objects64.h', 'window_classes64.h', 'rect64.h', 'window_geometry64.h', 'native_window_sdl.h', 'native_window_sdl.c', 'player_input64.h', 'player_input_sdl64.h', 'app_lifecycle64.h', 'window_request64.h', 'default_window64.h', 'cursor64.h', 'focus64.h', 'active_window64.h', 'timer_caps64.h', 'xinput_caps64.h', 'hid_guid64.h', 'thread_priority64.h', 'owned_priority64.h', 'hid_sets64.h', 'hid_destroy64.h', 'frontier_park64.h', 'body_abi64.h', 'body_bundle64.h', 'se64_jit_abi64.h', 'dispatch_fast64.h', 'fast_thunks64.h', 'dispatch_prelude64.h', 'eh_boundary_set64.h', 'direct_calls64.h', 'legacy_body64.h', 'body_loader64.h', 'tls_dlopen64.h', 'shadow64.h', 'time64.h', 'tickcount32.h', 'native_audio64.h', 'native_audio64.c', 'audio_module64.h', 'xaudio27_api.h', 'xaudio27_api.c', 'xwma_native64.h', 'xwma_native64.c', 'tanf64.h', 'native_trig64.h', 'cosf64.h', 'floorf64.h', 'logf64.h', 'powf64.h', 'towlower64.h', 'toupper64.h', 'absent_module64.h', 'strncmp64.h', 'ctype64.h', 'atoi64.h', 'ceilf64.h', 'strnlen64.h', 'strspn64.h', 'strpbrk64.h', 'strncpy64.h', 'strtox64.h', 'itoa_s64.h', 'native_libm1_64.h', 'sqrt64.h', 'sqrtf64.h', 'native_sinf64.h', 'atan2_64.h', 'atan2f64.h', 'fmod64.h', 'fmodf64.h', 'approx_zen4_table64.h', 'sqrt64_ext.h', 'fdtest64.h', 'atof64.h', 'mbstowcs_s64.h', 'wide_to_utf8_64.h', 'rtdynamiccast64.h', 'msvcp140_64.h', 'file_streams64.h', 'file_handles64.h', 'save_scope64.h', 'file_rename64.h', 'file_async64.h', 'windows_hooks64.h', 'formatmessage64.h', 'shell_execute64.h', 'child_windows64.h', 'math_crt.h', 'ini_string_value64.h', 'scan_float64.h', 'string_concat.h', 'native_libm2_64.h', 'ceil64.h', 'floor64.h', 'exp64.h', 'expf64.h', 'log64.h', 'log2_64.h', 'log10f64.h', 'sin64.h', 'cos64.h', 'tan64.h', 'asin64.h', 'acos64.h', 'atan64.h', 'asinf64.h', 'acosf64.h', 'atanf64.h', 'isnan64.h', 'finite64.h', 'fminf64.h', 'strncat_s64.h', 'wcscpy_s64.h', 'strupr_s64.h', 'wcscat_s64.h', 'wcsncpy_s64.h', 'strrchr64.h', 'wcschr64.h', 'wcstoxx64.h', 'wcsicmp64.h', 'heap64.h', 'calloc64.h', 'free64.h', 'bink64.h', 'peek_message64.h', 'stat64i32.h', 'access64.h', 'file_streams_ext64.h', 'bink_guest64.h', 'bink1_native64.h', 'bink1_native64.c', 'client_rect64.h', 'message_queue64.h', 'find_file64.h', 'debug64.h', 'keyboard_layout64.h', 'locale64.h', 'strtod64.h', 'crt_time64.h', 'win_time64.h', 'hid_device64.h', 'wide_stops64.h', 'crtexit64.h', 'vcruntime64.h', 'ws2_32_64.h', 'bsearch64.h', 'stdio_wide64.h', 'ole32_64.h', 'istream_hglobal64.h', 'wic64.h', 'wic_guids64.h', 'wic_native64.h', 'wic_native64.c', 'wic_paths64.h', 'winheap64.h', 'setupapi_detail64.h', 'pow64.h', 'modf64.h', 'rand64.h', 'thread_misc64.h', 'wait_multi64.h', 'winmm_time64.h', 'kernel_misc64.h', 'file_mutate64.h', 'object_names64.h', 'registry64.h', 'slist64.h', 'sysinfo_live64.h', 'modulepath64.h', 'setjmp64.h', 'minmaxps64.h', 'minmaxsd64.h', 'cmpps64.h', 'rep_movs64.h', 'misc2_64.h', 'movmskpd64.h', 'message_box64.h', 'stdio_posprintf64.h', 'window_lookup64.h', 'window_state64.h', 'global_moveable64.h', 'clipboard_text64.h', 'galaxy_accessors64.h', 'galaxy_process64.h', 'errno_crt64.h', 'input_state64.h', 'key_state64.h', 'seh64.h', 'seh_runtime64.h', 'stdio_scan64.h', 'file_fast64.h', 'present_pacing64.h', 'folders_local64.h', 'desktop_metrics64.h', 'module_redist64.h'):
        (directory / name).write_bytes(Path(__file__).with_name(name).read_bytes())
    (directory / 'cartpose_diag64.h').write_bytes(Path(__file__).with_name('cartpose_diag64.h').read_bytes())
    for capture_header in ('physics_capture64.h', 'physics_capture_targets64.h', 'fn_capture64.h'):
        (directory / capture_header).write_bytes(Path(__file__).with_name(capture_header).read_bytes())
    (directory / 'stack_profile64.h').write_bytes(Path(__file__).with_name('stack_profile64.h').read_bytes())
    (directory / 'main_report64.h').write_bytes(Path(__file__).with_name('main_report64.h').read_bytes())
    # child_pool_probe.py's touch-bridge reader includes it beside the driver.
    (directory / 'xinput_shm64.h').write_bytes(Path(__file__).with_name('input').joinpath('xinput_shm64.h').read_bytes())
    (directory / 'd3d11').mkdir(exist_ok=True)
    (directory / 'd3d11' / 'dxgi_guest_api.h').write_bytes(Path(__file__).with_name('d3d11').joinpath('dxgi_guest_api.h').read_bytes())
    (directory / 'd3d11' / 'guest_bridge_api.h').write_bytes(Path(__file__).with_name('d3d11').joinpath('guest_bridge_api.h').read_bytes())
    (directory / 'd3d11' / 'guest_mapping.h').write_bytes(Path(__file__).with_name('d3d11').joinpath('guest_mapping.h').read_bytes())
    (directory / 'd3d11' / 'guest_slots.h').write_bytes(Path(__file__).with_name('d3d11').joinpath('guest_slots.h').read_bytes())
    cleanroom = __import__('os').environ.get('SE64_CLEAN_ROOM_DRIVER') == '1'
    if cleanroom and hasattr(image, 'meta') and 'observed_thread_name_scope' in image.meta:
        exception_scope = {k: int(v) for k, v in image.meta['observed_thread_name_scope'].items()}
    else:
        from thread_name_scope import observed_scope
        exception_scope=observed_scope(image)
    (directory/'observed_thread_name_scope.h').write_text('static const SeThreadNameScope64 observed_thread_name_scope={'+','.join('UINT64_C('+hex(exception_scope[k])+')' for k in ('callsite','resume','begin','end','filter'))+'};\n')
    (directory/'input').mkdir(exist_ok=True)
    (directory/'input'/'dinput8_api.h').write_bytes(Path(__file__).with_name('input').joinpath('dinput8_api.h').read_bytes())
    original = directory / 'translated.c'
    data = original.read_bytes()
    existing = {int(x, 16) for x in re.findall(rb'^int se_f_([0-9a-f]+)\(', data, re.M)}
    ends = {a: b for a, b, _ in image.unwind_ranges()}
    pending, added = ([] if cleanroom else list(targets) + list(frontiers) + [exception_scope['filter']]), {}
    while pending:
        address = pending.pop()
        if address in existing or address in added:
            continue
        if len(added) >= 1280:
            raise ValueError('bounded direct-call closure exceeds 1280 new functions')
        span = max(0, ends.get(address, address) - address)
        local_jumps=(local_indirect_targets or {}).get(address)
        local_end = ends.get(address)
        if local_jumps and address == 0x1410c5600:
            # Observed pinned-image leaf: 63-entry table follows its last RET.
            local_end = 0x1410c5807
            span = local_end - address
        if local_jumps and not span:
            raise ValueError('local jump lowering requires a bounded original unwind range')
        function = Function(image, address, local_end if local_jumps else None,
                            max_instructions=max(1024 if address==0x141103eb0 else 512, min(8192, span)),
                            max_span=max(4096, min(65536, span)),
                            allow_calls=True, allow_tail=True,
                            allow_indirect_calls=True, allow_untranslated=True,
                            local_indirect_targets=local_jumps)
        added[address] = function
        # Main continuation can statically reach the whole game. Translate an
        # actual frontier alone and let the native dispatcher expose its next
        # reached call, instead of expanding hundreds of unexecuted branches.
        if address not in frontiers:
            pending.extend(sorted(function.calls | function.tails))
    # Keep immutable prefix objects and unarmed routes. Refresh only cached
    # instruction bodies and their inlined helpers with the current emitter/runtime.
    # The refresh module pins the entire immutable cache and preserves every
    # original instruction label, including across split unwind fragments.
    refreshed = []
    if main_continuation and __import__('os').environ.get('SE64_FRESH_PREFIX') != '1':
        from cached_body_refresh64 import refresh_observed_cached_bodies64
        refreshed = refresh_observed_cached_bodies64(data, image, existing, ends)
    emitted = '\n'.join(f.emit() for f in added.values()) + '\n' + '\n'.join(r['source'] for r in refreshed)
    # Lift extension helpers (e.g. minmaxps64.h) are block-scoped headers: include and stage
    # exactly those whose markers appear in the generated worker functions.
    import lift as _lift
    extension_headers = [h for h, markers in sorted(_lift.EXTENSION_HEADERS.items()) if any(m in emitted for m in markers)]
    for h in extension_headers:
        (directory / h).write_bytes((Path(__file__).resolve().parent / h).read_bytes())
    (directory / 'worker-locale.c').write_text('#include "runtime.h"\n' + ''.join(f'#include "{h}"\n' for h in extension_headers) + emitted)
    (directory / 'worker-locale-declarations.h').write_text('\n'.join(f'int {f.name}(SeCpu*);' for f in added.values()) + '\n')
    with (directory / 'worker-locale-declarations.h').open('a') as declarations:
        for item in refreshed:
            declarations.write(f"int {item['name']}(SeCpu*);\n")
    driver = patch_driver((directory / 'baseline-driver.c').read_text())
    anchor = '#include "translated-declarations.h"'
    if driver.count(anchor) != 1 or driver.count('switch(target){') != 1:
        raise ValueError('expected pinned split-object driver anchors')
    stage_translated_declarations64(directory)
    driver = driver.replace(anchor, anchor + '\n#include "worker-locale-declarations.h"', 1)
    driver = driver.replace('switch(target){', 'switch(target){\n' + '\n'.join(
        f'case UINT64_C({hex(a)}):return {f.name}(c);' for a, f in added.items()), 1)
    from cached_body_refresh64 import patch_observed_cached_dispatch64
    driver = patch_observed_cached_dispatch64(driver, refreshed)
    if main_continuation:
        from pool_main_probe import patch_main, restore_actual_wait
        reserve = int(image.pe.OPTIONAL_HEADER.SizeOfStackReserve)
        if not 4096 <= reserve <= 0x1000000 or reserve & 4095:
            raise ValueError('bounded page-aligned PE stack reserve required')
        driver = '#define SE64_PE_STACK_RESERVE UINT64_C('+hex(reserve)+')\n' + (patch_main(driver) if cleanroom else restore_actual_wait(directory, patch_main(driver), image))
    if main_continuation:
        from frontier_park64 import patch_frontier_parking
        driver = patch_frontier_parking(driver)
        from body_driver64 import patch_body_loader64
        from redist64 import REDIST
        driver = patch_body_loader64(driver, image.sha256, hashlib.sha256((directory/"runtime.h").read_bytes()).hexdigest(), image.code,
                                     [(r['sha256'], r['executable_ranges']) for r in REDIST])
        # SEH/C++ EH dispatch routing (eh_glue64.h): the main-continuation
        # profile only, so the accepted strict-prefix driver stays unchanged.
        # Replaces the child_cxx_throw diagnostic in place (no duplicate case
        # labels); unarmed behaviour is preserved exactly.
        from eh_driver64 import patch_eh_dispatch64, EH_HEADERS
        driver = patch_eh_dispatch64(driver, image)
        for h in EH_HEADERS:  # the routed driver must stay self-contained
            (directory / h).write_bytes((Path(__file__).resolve().parent / h).read_bytes())
    # Apply after exact legacy route anchors have been consumed by the main,
    # body-loader and EH transformers, including conditional prefix aliases.
    from legacy_body64 import patch_legacy_body_entries64
    driver = patch_legacy_body_entries64(driver)
    if main_continuation:
        from importcensus_routes64 import patch_importcensus_routes64
        driver = patch_importcensus_routes64(driver)
    if __import__('os').environ.get('SE64_JOBTRACE_BUILD') == '1':
        # Diagnostic build option only (never part of a normal run recipe): per-guest-thread
        # import/wait accounting around the single import-dispatch entry. Off at run time
        # unless SE64_JOBTRACE=<seconds>; guest state is never read or written.
        if not main_continuation:
            raise ValueError('ds-jobtrace64 needs the main-continuation profile')
        from ds_jobtrace64 import patch_jobtrace64
        driver = patch_jobtrace64(driver)
    if parallel_all:
        # Opt-in build option: install the all-v2 lane/epoch route capability. Runtime mode stays
        # serial unless SE64_PARALLEL_THREADS=all-v2 + SE64_PARALLEL_IMPORTS=bil-v2 +
        # SE64_PARALLEL_EPOCH=quiescent-v2 (+ SE64_PARALLEL_DISPATCH=guest-v1) are all set.
        if not main_continuation:
            raise ValueError('all-v2 needs the main-continuation profile')
        from parallel_all64 import patch_parallel_all64
        driver = patch_parallel_all64(driver)
    if parallel_hot:
        # Opt-in build option (guest-v1): the audited original-dispatch hot scope of
        # parallel_hot64, applied last (after all-v2). Runtime still needs
        # SE64_PARALLEL_DISPATCH=guest-v1 + SE64_BODY_BUNDLE_STRICT=1; without them the
        # guard refuses every call and the unchanged exclusive route runs.
        if not parallel_all:
            raise ValueError('guest-v1 hot dispatch needs the all-v2 route capability')
        from parallel_hot64 import patch_parallel_hot64, audit_original_routes64
        hot_routes = audit_original_routes64(driver)
        driver = patch_parallel_hot64(driver)
        parallel_hot_metadata = {'audited_original_cases': len(hot_routes),
                                 'default': 'off unless SE64_PARALLEL_DISPATCH=guest-v1 and SE64_BODY_BUNDLE_STRICT=1'}
    else:
        parallel_hot_metadata = None
    import os as _os
    if _os.environ.get('SE64_DBG_DRIVER'):
        import re as _re
        print('DBG switch(target){ =', driver.count('switch(target){'), flush=True)
        print('DBG switch((uint64_t)target){ =', driver.count('switch((uint64_t)target){'), flush=True)
        for _i, _m in enumerate(_re.finditer(r'switch\(target\)\{', driver)):
            print('DBG occurrence', _i, repr(driver[max(0, _m.start() - 100):_m.start() + 20]), flush=True)
    swap_metadata = None
    if postprefix_swap is not None:
        # Opt-in: serve immutable prefix AOT roots from the bundle strictly after the
        # strict prefix was serialized. The table is a private product of
        # postprefix_swap_plan64.py; without this option the driver is unchanged.
        if not main_continuation:
            raise ValueError('post-prefix swap needs the main-continuation profile')
        from postprefix_swap_driver64 import patch_postprefix_swap64, TABLE_HEADER
        table = Path(postprefix_swap) / TABLE_HEADER
        (directory / TABLE_HEADER).write_bytes(table.read_bytes())
        (directory / 'postprefix_swap64.h').write_bytes(Path(__file__).with_name('postprefix_swap64.h').read_bytes())
        driver = patch_postprefix_swap64(driver, hashlib.sha256((directory/"runtime.h").read_bytes()).hexdigest())
        swap_metadata = {'table_sha256': hashlib.sha256(table.read_bytes()).hexdigest(), 'default': 'off unless SE64_POSTPREFIX_SWAP=1'}
    # Opt-in BUILD option (unset = byte-identical driver text): fold the
    # stop-dump diagnostic gate of the successful dispatch path. Applied last so
    # every earlier transformer keeps its exact anchors.
    from dispatch_diet64 import patch_dispatch_diet64
    driver, diet_metadata = patch_dispatch_diet64(driver)
    # Runtime-opt-in (SE64_FAST_THUNKS=1) pre-dispatch table for pure leaf imports.
    # The covered case bodies are copied out of the generated dispatch switch.
    from fastthunks64 import patch_fast_thunks64, metadata64 as fast_thunks_metadata64
    driver = patch_fast_thunks64(driver)
    # Opt-in BUILD option (unset = byte-identical driver text): export the direct
    # bundle transfer symbols of direct_calls64.h for a --direct-calls bundle.
    from direct_calls_driver64 import patch_direct_calls64
    driver, direct_calls_metadata = patch_direct_calls64(driver)
    # Opt-in BUILD option (unset = byte-identical driver text): one fused
    # dispatch-diagnostic word replaces the per-dispatch prelude checks. Applied
    # last so every earlier transformer keeps its exact anchors and the slim
    # path sees the final stop-dump/contention/perf text.
    from dispatch_prelude64 import patch_dispatch_prelude64
    driver, prelude_metadata = patch_dispatch_prelude64(driver)
    # Opt-in BUILD option (unset = byte-identical driver text): skip the
    # outermost EH control boundary for import thunks that provably cannot
    # raise/unwind/call back (derived from the dispatch case bodies + an
    # explicit family allow-list, pinned-image import names).
    from eh_boundary_set64 import patch_eh_boundary_set64
    driver, eh_boundary_metadata = patch_eh_boundary_set64(driver, image)
    # Opt-in BUILD option (unset = byte-identical driver text): after the strict
    # prefix, route a driver-resident original body to the bundle's copy of the
    # same root. Refuses the generation unless the build-time text-identity proof
    # holds (see driver_body_bundle64.py).
    from driver_body_bundle64 import patch_driver_body_bundle64
    driver, driver_body_bundle_metadata = patch_driver_body_bundle64(
        driver, body_source=data.decode('utf-8', 'replace') + '\n'
        + (directory / 'worker-locale.c').read_text())
    # Opt-in BUILD option (unset = byte-identical driver text): driver-side front
    # cache on dispatch() for bundle/swap-served targets. Applied LAST: it audits
    # the final dispatch chain text and refuses anything it has not audited.
    from dispatch_front64 import patch_dispatch_front64
    driver, dispatch_front_metadata = patch_dispatch_front64(driver)
    (directory / 'child-locale-driver.c').write_text(driver)
    from staged_closure64 import stage as stage_include_closure64
    staged_closure = stage_include_closure64(directory, Path(__file__).resolve().parent)
    metadata = {
        'postprefix_swap': swap_metadata,
        'dispatch_diet': diet_metadata,
        'dispatch_prelude': prelude_metadata,
        'dispatch_front': dispatch_front_metadata,
        'eh_boundary_set': eh_boundary_metadata,
        'driver_body_bundle': driver_body_bundle_metadata,
        'fast_thunks': fast_thunks_metadata64(),
        'direct_calls': direct_calls_metadata,
        'parallel_hot': parallel_hot_metadata,
        'staged_include_closure': staged_closure,
        'original_image_sha256': image.sha256,
        'requested_targets': [hex(a) for a in targets],
        'actual_frontiers_without_speculative_call_closure': [hex(a) for a in frontiers],
        'bounded_local_indirect_targets': {hex(root):{hex(pc):[hex(p)for p in values]for pc,values in jumps.items()}for root,jumps in (local_indirect_targets or {}).items()},
        'new_functions_generated_NOT_coverage': len(added),
        'functions': [{'address': hex(a), 'instructions': len(f.instructions),
                       'untranslated': {hex(k): str(v) for k, v in f.untranslated.items()}}
                      for a, f in added.items()],
        'cached_body_refresh_scope': 'all immutable instruction CFGs and runtime helpers; gated after strict-prefix serialization; wait owner managed separately',
        'observed_cached_body_refreshes': [{k:v for k,v in item.items() if k not in ('source','changes')} |
                                           {'source_sha256':hashlib.sha256(item['source'].encode()).hexdigest(),
                                            'unarmed_cached_dispatch_unchanged':True}
                                           for item in refreshed],
        'unchanged_cached_original_body_sha256': hashlib.sha256(data).hexdigest(),
        'diagnostic_driver_sha256': hashlib.sha256(driver.encode()).hexdigest(),
        'directory_header_sha256': hashlib.sha256((directory / 'directory64.h').read_bytes()).hexdigest(),
        'runtime_header_sha256': hashlib.sha256((directory / 'runtime.h').read_bytes()).hexdigest(),
        'observed_thread_name_scope': {k:hex(v)for k,v in exception_scope.items()},
        'restored_original_wait_body_after_initial_prefix': main_continuation,
        'generated_source_sha256': hashlib.sha256((directory / 'worker-locale.c').read_bytes()).hexdigest(),
        'native_verified': False,
        'scope': 'opt-in native child diagnostic; default strict prefix must be bytecompared; no concurrent oracle or boot claim',
    }
    (directory / 'worker-locale-generation.json').write_text(json.dumps(metadata, indent=2) + '\n')
    print(json.dumps({'generated_functions': len(added), 'untranslated_sites': sum(len(f.untranslated) for f in added.values())}))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('--image', type=Path, required=True)
    parser.add_argument('--target', action='append', type=lambda s: int(s, 0), required=True)
    parser.add_argument('--main-continuation', action='store_true')
    parser.add_argument('--frontier', action='append', type=lambda s: int(s, 0), default=[],
                        help='translate this reached PC without expanding its call closure')
    parser.add_argument('--postprefix-swap', type=Path, default=None,
                        help='directory with postprefix-swap-roots.h from postprefix_swap_plan64.py (opt-in)')
    args = parser.parse_args()
    prepare(args.directory, Image(args.image), args.target, args.main_continuation, args.frontier, postprefix_swap=args.postprefix_swap)
