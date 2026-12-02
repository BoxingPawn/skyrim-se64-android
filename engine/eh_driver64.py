"""Exact driver wiring for the SEH/C++ EH dispatch path (se64-glm-ehfunclet,
integrated into the generator by se64-glm-ehdriver).

The runtime side (eh_glue64.h) enters EVERY guest funclet, filter and copy
helper through se_eh_guest_call64 -> se_call -> c->dispatch, so on Android the
AOT body bundle lookup (exact root, then multi-entry label owner) runs the
~32,000 eh_unwind/eh_handler funclet bodies.  But the pool driver currently
routes NONE of the EH import thunks: a guest C++ throw dispatches the thunk
address (0x7001001690...), misses the bundle and stops
(body_bundle_unknown_stop64).

prepare_pool_probe.py applies this right after patch_body_loader64 (the
main-continuation profile only, so the accepted strict-prefix driver stays
byte-identical):

    from eh_driver64 import patch_eh_dispatch64, EH_HEADERS
    driver = patch_eh_dispatch64(driver, image)

and EH_HEADERS join its header staging list.  No routing decision of
prepare_pool_probe.py or child_pool_probe.py itself changes.

Duplicate-label safety (the generated dispatch switch already carries
child_pool_probe.py's own 'case 0x7001001690: child_cxx_throw' diagnostic and
the driver contains several switch(target)-shaped blocks - child_redist_thunk,
the fixture scanner, ...): every routed thunk is resolved INSIDE the one
dispatch switch only (span: first 'switch(target){' after the unique dispatch
definition up to its 'default:'), an existing case label for the address is
REPLACED in place (keeping the exact unarmed behaviour, diagnostic logging
included), and the fully patched driver is verified to carry each routed case
label exactly once.
"""
EH_HEADERS = ('seh64.h', 'cxx_eh64.h', 'cxx_dispatch64.h', 'seh_runtime64.h',
              'eh_glue64.h', 'raise_exception64.h', 'msvcp_throw64.h',
              'rtlunwindex64.h', 'stopdump64.h', 'exception_ptr64.h', 'gs_handler64.h', 'unhandled_exit64.h')

# Language handlers of the pinned main image (guest addresses): the
# __CxxFrameHandler3 import thunk the .pdata UNWIND_INFOs name, the statically
# linked __GSHandlerCheck_EH/__GSHandlerCheck entries, and the
# __C_specific_handler import thunk (check_eh_origimage64.c / cxx_dispatch64.h).
EH_FRAME_HANDLERS64 = {
    'frame_handler3': 0x14153db84,
    'frame_handler4': 0,
    'gs_handler_eh': 0x14153cd00,
    'gs_handler': 0x14153cc84,
    'c_specific': 0x14153dbd2,
}

# thunk -> (armed call, unarmed fallback, import name).  The unarmed fallback
# of 0x7001001690 keeps child_pool_probe.py's diagnostic stop (with its thrown-
# type logging) reachable verbatim; 0x70010000c0 keeps the plain se_win route.
EH_THUNK_ROUTES64 = (
    (0x7001001690, 'se_eh_cxx_throw_import64(c,&child_eh)', 'child_cxx_throw(c)',
     'VCRUNTIME140 _CxxThrowException'),
    (0x70010016a0, 'se_eh_c_specific_handler_import64(c)', None,
     'VCRUNTIME140 __C_specific_handler'),
    (0x70010016e0, 'se_eh_cxx_frame_handler3_import64(c,&child_eh)', None,
     'VCRUNTIME140 __CxxFrameHandler3'),
    (0x7001000770, 'se_eh_capture_context_import64(c,&child_eh)', None,
     'KERNEL32 RtlCaptureContext'),
    (0x7001000780, 'se_eh_lookup_function_entry_import64(c,&child_eh)', None,
     'KERNEL32 RtlLookupFunctionEntry'),
    (0x7001000790, 'se_eh_virtual_unwind_import64(c,&child_eh)', None,
     'KERNEL32 RtlVirtualUnwind'),
    (0x7001000740, 'se_eh_capture_stack_back_trace_import64(c,&child_eh)', None,
     'KERNEL32 RtlCaptureStackBackTrace'),
    (0x70010007a0, 'se_eh_unhandled_filter_import64(c,&child_eh)', None,
     'KERNEL32 UnhandledExceptionFilter'),
    (0x70010000c0, 'se_eh_set_unhandled_filter_import64(c,&child_eh)',
     'se_win_import(c,&win,SE_WIN_SET_EXCEPTION_FILTER)', 'KERNEL32 SetUnhandledExceptionFilter'),
    # KERNEL32 RaiseException: child_pool_probe.py's verified thread-name scope
    # (thread_name_exception64.h) keeps priority exactly when it applies - the
    # three cheap static guards of that scope are re-checked here so the fixed
    # path (and only it) stays routed ahead of the general SEH raise; every
    # other raise dispatches through raise_exception64.h
    # (se_eh_raise_exception_import64, merged e41ec14).  The remaining scope
    # guards (flags/resume) stay inside child_raise_thread_name: a mismatch
    # there is the same explicit stop as before this route existed.
    (0x70010001b0,
     '(c->rip==observed_thread_name_scope.callsite'
     '&&(uint32_t)se_winarg(c,0)==UINT32_C(0x406d1388)'
     '&&(uint32_t)se_winarg(c,2)==6'
     '?child_raise_thread_name(c):se_eh_raise_exception_import64(c,&child_eh))',
     'child_raise_thread_name(c)', 'KERNEL32 RaiseException'),
)

# Exact single-case forms child_pool_probe.patch_driver may already have put
# into the dispatch switch; the EH route replaces them IN PLACE so the switch
# never grows a second label for the same thunk.
_EH_REPLACABLE64 = {
    0x7001001690: 'case UINT64_C(0x7001001690):return child_cxx_throw(c);',
    0x70010000c0: 'case UINT64_C(0x70010000c0):return se_win_import(c,&win,SE_WIN_SET_EXCEPTION_FILTER);',
    0x70010001b0: 'case UINT64_C(0x70010001b0):return child_raise_thread_name(c);',
    # seh_runtime64 route from child_pool_probe; same se_seh_capture_context_import64 underneath.
    0x7001000770: 'case UINT64_C(0x7001000770):return child_capture_context(c);',
}


def _once(driver, anchor, replacement):
    if driver.count(anchor) != 1:
        raise ValueError('unique EH driver anchor required: ' + anchor[:70])
    return driver.replace(anchor, replacement, 1)


def patch_eh_dispatch64(driver, image):
    """Route the EH imports of the generated pool driver through eh_glue64.h.

    image: pe64.Image of the pinned main executable (exception directory
    bounds are taken from it; read-only use).
    """
    exc = image.pe.OPTIONAL_HEADER.DATA_DIRECTORY[3]
    if not exc.VirtualAddress or not exc.Size or exc.Size % 12:
        raise ValueError('pinned image exception directory required')
    h = EH_FRAME_HANDLERS64
    # Metadata only: no original bytes enter the generated driver. These are
    # the same pinned, mapped guest DLLs child_pool_probe stages via REDIST.
    from redist64 import REDIST
    modules = [(image.base, image.pe.OPTIONAL_HEADER.SizeOfImage,
                exc.VirtualAddress, exc.Size)]
    modules += [(r['image_base'], r['size_of_image'],
                 r['exception_rva'], r['exception_size']) for r in REDIST]
    # Recover each mapped redist's own language-handler identities from its
    # pinned private PE (or clean-room structural metadata when SE64_CLEAN_ROOM_DRIVER=1).
    # Only structural addresses enter generated source.
    redist_handlers = []
    cleanroom_eh = (getattr(image, 'meta', None) or {}).get('redist_eh') if __import__('os').environ.get('SE64_CLEAN_ROOM_DRIVER') == '1' else None
    if cleanroom_eh is not None:
        for r in REDIST:
            vals = cleanroom_eh[r['name']]
            redist_handlers.append(tuple(int(vals.get(n, 0)) for n in (
                '__CxxFrameHandler3', '__CxxFrameHandler4', '__GSHandlerCheck_EH',
                '__GSHandlerCheck', '__C_specific_handler')) + (int(vals.get('security_cookie', 0)),))
    else:
        from eh_handler_census64 import PE
        for r in REDIST:
            pe = PE(r['private_path'])
            if pe.sha != r['sha256']:
                raise ValueError('EH redist image hash mismatch: ' + r['name'])
            values = {}
            for record in pe.records():
                name = pe.handler_name(record['handler'])
                if name == 'UNCLASSIFIED':
                    raise ValueError('unclassified EH redist handler: ' + r['name'])
                addr = pe.base + record['handler']
                if name in values and values[name] != addr:
                    raise ValueError('multiple EH handler identities: ' + r['name'])
                values[name] = addr
            # GS checks load the cookie from the owning image's load configuration.
            from pe64 import Image
            load = getattr(Image(r['private_path']).pe, 'DIRECTORY_ENTRY_LOAD_CONFIG', None)
            cookie = load.struct.SecurityCookie if load else 0
            redist_handlers.append(tuple(values.get(n, 0) for n in (
                '__CxxFrameHandler3', '__CxxFrameHandler4', '__GSHandlerCheck_EH',
                '__GSHandlerCheck', '__C_specific_handler')) + (cookie,))
    handler_rows = [tuple(h[n] for n in ('frame_handler3','frame_handler4',
        'gs_handler_eh','gs_handler','c_specific')) +
        (image.pe.DIRECTORY_ENTRY_LOAD_CONFIG.struct.SecurityCookie,)] + redist_handlers
    cxx_state = 'static const SeCxxModule64 child_eh_cxx_modules[] = {\n'
    for (base, span, rva, size), handlers in zip(modules, handler_rows):
        cxx_state += ('    {{{UINT64_C(0x%x),0x%xu,0x%xu},UINT64_C(0x%x)}, {'
                      % (base, rva, size, span))
        cxx_state += ','.join('UINT64_C(0x%x)' % v for v in handlers) + '}},\n'
    cxx_state += '};\n'
    include = ('#include "guest_threads.h"',
               '#include "guest_threads.h"\n' + ''.join(f'#include "{n}"\n' for n in EH_HEADERS) +
               'struct SeMsvcp64;\nstatic int child_stl_msvcp_dispatch64(SeCpu*,struct SeMsvcp64*,uint64_t,int*);\n')
    # Parallel-import mode keeps the provider-gated public dispatcher as a
    # thin wrapper. EH routes belong in the underlying implementation switch.
    impl_head = 'static int dispatch_impl(SeCpu *c,uint64_t target){'
    head = impl_head if driver.count(impl_head) == 1 else 'static int dispatch(SeCpu *c,uint64_t target){'
    state = (
        'static const SeUnwindModule64 child_eh_modules[] = {\n' +
        ''.join('    {{UINT64_C(0x%x),0x%xu,0x%xu},UINT64_C(0x%x)},\n'
                % (base, rva, size, span) for base, span, rva, size in modules) +
        '};\n'
        '/* Staged SEH/C++ EH state: exception directory + language-handler\n'
        ' * addresses of the pinned image.  Every funclet, filter and copy\n'
        ' * helper the glue enters goes through se_call -> c->dispatch, so the\n'
        ' * body-bundle lookup (exact root, then multi-entry label owner)\n'
        ' * executes them; nothing here runs original code host-side. */\n'
        + cxx_state + 'static SeEhState64 child_eh = {\n'
        '    .process_exit = &child_crt_exit,\n'
        '    .cxx_modules = child_eh_cxx_modules, .cxx_module_count = sizeof child_eh_cxx_modules/sizeof child_eh_cxx_modules[0],\n'
        '    .image = {UINT64_C(0x%x), 0x%xu, 0x%xu},\n' % (image.base, exc.VirtualAddress, exc.Size) +
        '    .modules = child_eh_modules, .module_count = sizeof child_eh_modules/sizeof child_eh_modules[0],\n' +
        '    .handlers = {UINT64_C(0x%x), UINT64_C(0x%x), UINT64_C(0x%x), UINT64_C(0x%x), UINT64_C(0x%x)},\n'
        % (h['frame_handler3'], h['frame_handler4'], h['gs_handler_eh'], h['gs_handler'], h['c_specific']) +
        '    .handlers.security_cookie = UINT64_C(0x%x),\n' % image.pe.DIRECTORY_ENTRY_LOAD_CONFIG.struct.SecurityCookie +
        '};\n')
    driver = _once(driver, *include)
    driver = _once(driver, head, state + head)

    # ---- the one dispatch switch: first 'switch(target){' at/after the unique
    # dispatch definition, ending at its 'default:' (the driver carries other
    # switch(target)-shaped blocks: child_redist_thunk, the fixture scanner).
    start = driver.index(head)
    switch = driver.index('switch(target){', start)
    default = driver.index('default:', switch)
    span = driver[switch:default]
    if 'switch(' in span[len('switch(target){'):]:
        raise ValueError('unexpected nested switch inside the dispatch switch')
    fresh = []
    for address, call, unarmed, _name in EH_THUNK_ROUTES64:
        label = 'case UINT64_C(%s):' % hex(address)
        statement = ('case UINT64_C(%s):return child_dispatch_armed?%s:%s; /* %s */'
                     % (hex(address), call,
                        unarmed if unarmed else '(c->rip=target,c->error=SE_TARGET)', _name))
        existing = _EH_REPLACABLE64.get(address)
        if existing is not None:
            if span.count(existing) == 1 and span.count(label) == 1:
                span = span.replace(existing, statement, 1)
                continue
            raise ValueError('EH thunk 0x%x: unexpected diagnostic case form' % address)
        if span.count(label):
            raise ValueError('EH thunk 0x%x: unexpected existing case label' % address)
        fresh.append(statement)
    if fresh:
        span = 'switch(target){\n' + '\n'.join(fresh) + span[len('switch(target){'):]
    driver = driver[:switch] + span + driver[default:]

    # ---- no routed thunk may end up with two case labels anywhere.
    for address, _call, _unarmed, _name in EH_THUNK_ROUTES64:
        label = 'case UINT64_C(%s):' % hex(address)
        if driver.count(label) != 1:
            raise ValueError('EH thunk 0x%x: duplicate or missing case label' % address)
    # Keep child_pool_probe.py owner routing intact: adapt its one existing
    # MSVCP family call, before its range gate can shadow a switch case.
    driver = _once(driver, 'int rc=se_msvcp64_dispatch(c,&child_msvcp,target,handled);',
                   'int rc=child_stl_msvcp_dispatch64(c,&child_msvcp,target,handled);')
    driver = _once(driver,
        'if(target==UINT64_C(0x70010014b0))return child_uncaught_exception(c);',
        'if(target==UINT64_C(0x70010014b0))return child_dispatch_armed?se_eh_uncaught_exception_import64(c):child_uncaught_exception(c);')
    driver = _once(driver,
        'se_rtdynamiccast_image64,"__RTDynamicCast",59)',
        'se_stl_rtdynamiccast_import64,"__RTDynamicCast",59)')
    support = r"""
/* The strict prefix uses win64's original registration store. Adopt its
 * runtime value once when continuation becomes armed; NULL thereafter means
 * a deliberate guest unregister, not a reason to reinstall the old filter. */
static atomic_uint child_eh_filter_adopted64;
static void child_eh_adopt_filter64(void){
    if(atomic_load_explicit(&child_eh_filter_adopted64,memory_order_acquire))return;
    pthread_mutex_lock(&win.gate);
    if(!atomic_load_explicit(&child_eh_filter_adopted64,memory_order_relaxed)){
        child_eh.unhandled.filter=win.unhandled_filter;
        atomic_store_explicit(&child_eh_filter_adopted64,1,memory_order_release);
    }
    pthread_mutex_unlock(&win.gate);
}
static SeStlThrow64 child_stl_throw64;
static int child_stl_throw_ready64;
static int child_stl_msvcp_dispatch64(SeCpu*c,SeMsvcp64*s,uint64_t target,int*handled){
    int idx=-1;
    if(target>=UINT64_C(0x7001001000)&&target<UINT64_C(0x7001001640)&&!(target&15))
        idx=se_stl_throw_index64((unsigned)((target-UINT64_C(0x7001001000))>>4));
    if(idx>=0&&!child_stl_throw_ready64){
        if(se_stl_throw_setup64(c,&child_stl_throw64,s->heap,s->crt,&child_eh))return c->error;
        child_stl_throw_ready64=1;
        s->throw_export=se_stl_throw_export64;s->throw_context=&child_stl_throw64;
    }
    if(child_stl_throw_ready64){
        int rc=se_stl_throw_virtual64(c,&child_stl_throw64,target,handled);
        if(*handled||rc)return rc;
    }
    int rc=se_msvcp64_dispatch(c,s,target,handled);
    if(idx>=0&&rc)fprintf(stderr,"original_STL_throw_stop thunk=0x%llx plan_status=%u terminate_no_handler=%u status=%d\n",
        (unsigned long long)target,child_stl_throw64.last_status,
        child_stl_throw64.last_status==SE_CXX_PLAN_NO_HANDLER,rc);
    return rc;
}
static int child_eh_dispatch_inner64(SeCpu*,uint64_t);
"""
    wrapper = (head + '\n'
               '    if(!child_dispatch_armed)return child_eh_dispatch_inner64(c,target);\n'
               '    child_eh_adopt_filter64();\n'
               '    return se_eh_dispatch_enter64(c,target,child_eh_dispatch_inner64);\n'
               '}\n'
               'static int child_eh_dispatch_inner64(SeCpu *c,uint64_t target){')
    driver = _once(driver, head, support + wrapper)
    from stopdump_driver64 import patch_stopdump64
    from dispatch_frame64 import patch_dispatch_frames64
    return patch_dispatch_frames64(patch_stopdump64(driver, image))
