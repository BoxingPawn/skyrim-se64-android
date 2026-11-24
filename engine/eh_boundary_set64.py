"""SE64_EH_BOUNDARY_SET64 build option: skip the outermost control boundary
(`eh_glue64.h:se_eh_dispatch_boundary64`) for imports that provably cannot
raise, unwind or call back into guest code.

Why the boundary exists (unchanged): `se_eh_dispatch_enter64` arms one setjmp per
outermost dispatch of a CPU; `se_eh_transfer64` longjmps to it when a guest throw
or SEH fault must escape the translated host call chain. Imports that only touch
their own provider state cannot reach `se_eh_transfer64`, so arming the boundary
for them buys nothing.

What this option emits (opt-in BUILD option, unset = byte-identical driver):

  * `#include "eh_boundary_set64.h"` and a bitmap over the provider thunk band
    `0x7001000000 + 16*i` (one bit per thunk), derived from the generated
    driver's OWN dispatch case bodies plus the explicit family allow-list below,
  * `dispatch_impl` gains one gate: a target in the set calls
    `child_eh_dispatch_inner64` directly (exactly the nested-dispatch path the
    same import already takes inside a guest call chain); every other target
    keeps `se_eh_dispatch_enter64` unchanged.

Derivation, per thunk (all four conditions must hold, otherwise the boundary
stays armed - the option is fail-safe by construction):

  1. it is a case label inside the one dispatch switch that follows
     `child_eh_dispatch_inner64` (never a range-gated or hand-routed thunk),
  2. it is an import thunk of the pinned image (`image.imports()` order), so the
     class below is a statement about that named Win32 import,
  3. its import name belongs to one of the explicit families below (each with
     the reason it cannot raise/unwind/callback),
  4. its case body in the generated driver text contains NO raising token
     (EH glue, longjmp/setjmp, exceptions, callbacks, guest calls, APCs,
     window procedures, script events, context switching).

A required-boundary list (the EH/raise/callback imports the runtime must always
be able to escape from) is asserted disjoint from the result: if a derivation
change ever puts one of them in the set, the build refuses.
"""
import os
import re

MARKER = '/* SE64_EH_BOUNDARY_SET64'
INCLUDE_ANCHOR = '#include "perfstats64.h"'

# (family, reason, import names). Anything not listed keeps the boundary.
FAMILIES = (
    ('file-metadata',
     'read-only metadata/path query of the run directory; validates guest pointers '
     'and reports SE_MEMORY instead of faulting, no callback',
     ('CreateFileA', 'CreateFileW', 'ReadFile', 'SetFilePointer', 'SetFilePointerEx',
      'GetFileSize', 'GetFileSizeEx', 'FlushFileBuffers', 'GetFileTime',
      'GetFileAttributesA', 'CreateDirectoryA', 'DeleteFileA', 'GetFullPathNameA',
      'FindFirstFileA', 'FindNextFileA', 'FindClose', 'GetDiskFreeSpaceExA',
      'GetCurrentDirectoryA', 'SetCurrentDirectoryA', 'CopyFileA', 'MoveFileA',
      'GetDriveTypeA', 'GetTempPathA', 'GetShortPathNameA')),
    ('time-counter',
     'reads a host clock/counter and stores it to a validated guest buffer',
     ('GetLocalTime', 'GetSystemTime', 'GetSystemTimeAsFileTime', 'SystemTimeToFileTime',
      'LocalFileTimeToFileTime', 'FileTimeToSystemTime', 'GetTickCount',
      'GetTickCount64', 'QueryPerformanceCounter', 'QueryPerformanceFrequency',
      'timeGetTime', 'timeGetSystemTime')),
    ('thread-identity',
     'returns the current id/handle of this process or thread; no guest code',
     ('GetCurrentThreadId', 'GetCurrentProcessId', 'GetCurrentProcess',
      'GetCurrentThread', 'GetVersion', 'GetVersionExA', 'GetLastError',
      'SetLastError', 'SetThreadPriority', 'GetThreadPriority')),
    ('dynamic-tls',
     'own TLS registry; a lookup cannot transfer control',
     ('TlsAlloc', 'TlsFree', 'TlsGetValue', 'TlsSetValue',
      'FlsAlloc', 'FlsFree', 'FlsGetValue', 'FlsSetValue')),
    ('heap',
     'own post-prefix heap; allocation failure returns NULL, never a raise',
     ('HeapAlloc', 'HeapFree', 'HeapReAlloc', 'HeapSize', 'HeapCreate', 'HeapDestroy',
      'GetProcessHeap', 'malloc', 'free', 'calloc', 'realloc', '_aligned_malloc',
      '_aligned_free', 'VirtualAlloc', 'VirtualFree', 'VirtualProtect')),
    ('memory-block',
     'bounded copy/set/compare/scan; every guest range goes through se_load/se_store, '
     'which report SE_MEMORY instead of faulting, and no callback is involved '
     '(R21 par4: the _s/token/scan variants share the same bounded validated-access '
     'shape - strtok_s keeps its scan state in caller-owned guest memory, '
     '__stdio_common_vsscanf parses into validated guest slots)',
     ('memcpy', 'memmove', 'memset', 'memcmp', 'strlen', 'strcpy', 'strncpy', 'strcat',
      'strncat', 'strcmp', 'strncmp', 'strchr', 'strrchr', 'strstr', 'strspn', 'strpbrk',
      'wcslen', 'wcscpy', 'wcscmp', 'wcsncpy', '_stricmp', '_strnicmp', '_wcsicmp',
      'toupper', 'tolower', 'atoi', 'atof', 'strtol', 'strtoul', 'isdigit', 'isspace',
      'isalpha', 'isalnum', 'strcat_s', 'strcpy_s', 'strtok_s', 'memchr',
      '__stdio_common_vsscanf')),
    ('math-leaf',
     'native libm leaf: no guest memory, no callback, no raise',
     ('sqrt', 'sqrtf', 'sin', 'sinf', 'cos', 'cosf', 'tan', 'tanf', 'atan', 'atanf',
      'atan2', 'atan2f', 'asin', 'asinf', 'acos', 'acosf', 'exp', 'expf', 'log',
      'logf', 'log2', 'log10f', 'floor', 'floorf', 'ceil', 'ceilf', 'pow', 'powf',
      'fmod', 'fmodf', 'fabs', 'modf', 'round', 'roundf', 'rand', 'srand')),
    ('critical-section',
     'own registry; enter/leave cannot transfer control or raise',
     ('EnterCriticalSection', 'LeaveCriticalSection', 'InitializeCriticalSection',
      'InitializeCriticalSectionAndSpinCount', 'DeleteCriticalSection',
      'TryEnterCriticalSection')),
    ('kernel-object-state',
     'own object registry state change without waiting; the wait imports are '
     'deliberately NOT listed because they deliver APCs / run guest callbacks',
     ('CreateEventA', 'CreateEventW', 'SetEvent', 'ResetEvent', 'OpenEventA',
      'CreateSemaphoreA', 'ReleaseSemaphore', 'CreateMutexA', 'CreateMutexW',
      'OpenMutexA', 'ReleaseMutex')),
    ('registry-read',
     'read-only registry profile with own values; no callback',
     ('RegOpenKeyExA', 'RegQueryValueExA', 'RegCloseKey', 'RegEnumValueA')),
    ('string-conversion',
     'pure string/number conversion into validated guest buffers',
     ('WideCharToMultiByte', 'MultiByteToWideChar', 'sprintf', '_snprintf',
      'vsnprintf', '_vsnprintf', 'wsprintf', 'lstrlen', 'lstrcpy', 'lstrcpyn')),
    ('rtti-cast',
     'typed vcruntime __RTDynamicCast: walks the image\'s own RTTI descriptors (type '
     'names, complete-object locators, base arrays) through validated loads only - '
     'every unmodelled case (virtual inheritance, failing reference cast, malformed '
     'locator, image-base mismatch) is an explicit SE_TARGET stop, never a raise',
     ('__RTDynamicCast',)),
    ('fp-classify',
     'pure XMM0-lane bit classification of one binary64 (_finite/_isnan): no floating '
     'operation, result zero-extended in RAX, only the return pop touches guest memory',
     ('_finite', '_isnan')),
)

# Case-body tokens that mean "this import can transfer control": EH glue,
# nonlocal jumps, exceptions, guest callbacks, guest calls, APCs, window
# procedures, script events, context switching, or the parallel lane machinery.
RAISING_TOKENS = (
    'se_eh_', 'child_eh_', 'longjmp', 'setjmp', 'exception', 'throw', 'seh',
    'callback', 'guest_call', 'se_call(', 'c->dispatch', 'child_dispatch',
    'dispatch(', 'apc', 'alertable', 'window_proc', 'wndproc', 'script_',
    'se_platform_callback', 'se_swapcontext', 'se_setcontext', 'se_execution_guest',
    'thread_start', 'guest_thread_create', 'se_route_trace', 'child_rtd',
    'se_mixer', 'worker64', 'se_probe', 'se_watch', 'halt(', 'fatal',
)

# Imports that must ALWAYS keep the outermost boundary. Membership in the
# derived set is a build error (the throw/raise must be able to escape).
REQUIRED_BOUNDARY64 = (
    (0x70010001b0, 'RaiseException'),
    (0x7001001690, '_CxxThrowException'),
    (0x70010016a0, '__C_specific_handler'),
    (0x70010016e0, '__CxxFrameHandler3'),
    (0x7001000770, 'RtlCaptureContext'),
    (0x7001000780, 'RtlLookupFunctionEntry'),
    (0x7001000790, 'RtlVirtualUnwind'),
    (0x70010007a0, 'UnhandledExceptionFilter'),
    (0x70010000c0, 'SetUnhandledExceptionFilter'),
    (0x70010001c0, 'CreateThread'),
    (0x7001000040, 'WaitForSingleObjectEx'),
)

DISPATCH_HEAD = 'static int child_eh_dispatch_inner64(SeCpu *c,uint64_t target){'
IMPL_ANCHOR = '    return se_eh_dispatch_enter64(c,target,child_eh_dispatch_inner64);'

FAMILY_OF = {}
FAMILY_REASON = {}
for _family, _reason, _names in FAMILIES:
    FAMILY_REASON[_family] = _reason
    for _n in _names:
        if _n in FAMILY_OF:
            raise ValueError('import listed in two families: ' + _n)
        FAMILY_OF[_n] = _family


def enabled64(environ=None):
    env = os.environ if environ is None else environ
    return env.get('SE64_EH_BOUNDARY_SET') == '1'


def import_names64(image):
    """thunk address -> import name, in the pinned image's import order."""
    names = {}
    index = 0
    for dll in image.imports():
        for symbol in dll['symbols']:
            names[UINT64_C_BASE + 16 * index] = symbol['name']
            index += 1
    return names


UINT64_C_BASE = 0x7001000000


def dispatch_cases64(driver):
    """(address, body) for every `case UINT64_C(...)` of the EH dispatch switch."""
    start = driver.index(DISPATCH_HEAD)
    switch = driver.index('switch(target){', start)
    default = driver.index('default:', switch)
    span = driver[switch + len('switch(target){'):default]
    if 'switch(' in span:
        raise ValueError('unexpected nested switch inside the dispatch switch')
    parts = re.split(r'case UINT64_C\((0x[0-9a-f]+)\):', span)
    cases = []
    for i in range(1, len(parts) - 1, 2):
        cases.append((int(parts[i], 16), parts[i + 1]))
    return cases


def derive64(driver, image):
    """Return (safe sorted list, per-address decision rows, refusals)."""
    names = import_names64(image)
    cases = dispatch_cases64(driver)
    rows, safe = [], []
    for address, body in cases:
        if not (UINT64_C_BASE <= address < UINT64_C_BASE + (1 << 20)):
            continue
        name = names.get(address)
        family = FAMILY_OF.get(name) if name else None
        tokens = [t for t in RAISING_TOKENS if t in body]
        if name is None:
            rows.append({'address': address, 'name': None, 'safe': False,
                         'why': 'not an import thunk of the pinned image'})
            continue
        if family is None:
            rows.append({'address': address, 'name': name, 'safe': False,
                         'why': 'import family not allow-listed'})
            continue
        if tokens:
            rows.append({'address': address, 'name': name, 'family': family, 'safe': False,
                         'why': 'case body may transfer control: ' + ','.join(tokens[:3])})
            continue
        if address in dict(REQUIRED_BOUNDARY64):
            raise ValueError('required boundary import 0x%x (%s) would be skipped'
                             % (address, name))
        rows.append({'address': address, 'name': name, 'family': family, 'safe': True,
                     'why': FAMILY_REASON[family]})
        safe.append(address)
    if not safe:
        raise ValueError('SE64_EH_BOUNDARY_SET64 derived an empty set')
    return sorted(safe), rows, [a for a, _ in REQUIRED_BOUNDARY64]


def bitmap64(addresses, slots):
    words = [0] * ((slots + 63) // 64)
    for address in addresses:
        slot = (address - UINT64_C_BASE) >> 4
        if slot >= slots:
            raise ValueError('thunk 0x%x outside the emitted slot count' % address)
        words[slot >> 6] |= 1 << (slot & 63)
    return words


def table_text64(addresses):
    slots = (max(addresses) - UINT64_C_BASE) // 16 + 1
    words = bitmap64(addresses, slots)
    text = ['%s: per-dispatch control-boundary deny-set (eh_boundary_set64.py).\n'
            ' * %d of the pinned image\'s provider thunks: no EH glue, no longjmp, no\n'
            ' * callback/guest-call entry point in the generated case body and an\n'
            ' * allow-listed import family. Everything else keeps the setjmp. */\n'
            % (MARKER, len(addresses))]
    text.append('#define SE64_EH_BOUNDARY_BASE UINT64_C(0x%x)\n' % UINT64_C_BASE)
    text.append('#define SE64_EH_BOUNDARY_STRIDE_SHIFT 4\n')
    text.append('#define SE64_EH_BOUNDARY_SLOTS %du\n' % slots)
    text.append('static const uint64_t child_eh_boundary_words64[%d]={\n' % len(words))
    text.append(''.join(' UINT64_C(0x%016x),' % w for w in words))
    text.append('\n};\n')
    text.append('static const SeEhBoundarySet64 child_eh_boundary_set64='
                '{child_eh_boundary_words64,%du,SE64_EH_BOUNDARY_BASE,'
                'SE64_EH_BOUNDARY_STRIDE_SHIFT,SE64_EH_BOUNDARY_SLOTS};\n' % len(words))
    text.append('static inline int child_eh_boundary_skip64(uint64_t target){'
                'return se_eh_boundary_safe64(&child_eh_boundary_set64,target);}\n')
    # Evidence only: how many dispatches took the nested path vs the boundary
    # path. Plain increments (a diagnostic count, no guest state, no ordering).
    text.append('static uint64_t child_eh_boundary_skipped64,child_eh_boundary_armed64;\n')

    return ''.join(text)


def patch_eh_boundary_set64(driver, image, enabled=None):
    """Insert the deny-set gate. Returns (text, metadata). Default: unchanged."""
    if enabled is None:
        enabled = enabled64()
    if not enabled:
        return driver, None
    if MARKER in driver:
        raise ValueError('SE64_EH_BOUNDARY_SET already applied')
    if driver.count(INCLUDE_ANCHOR) != 1:
        raise ValueError('unique include anchor required')
    if driver.count(IMPL_ANCHOR) != 1:
        raise ValueError('unique dispatch_impl boundary anchor required')
    safe, rows, required = derive64(driver, image)
    # The table, the evidence counters and the lookup must all be defined
    # before dispatch_impl (the generated order is: dispatch_impl, then the
    # dispatch switch), so they go with the include at the top of the driver.
    driver = driver.replace(INCLUDE_ANCHOR,
                            INCLUDE_ANCHOR + '\n#include "eh_boundary_set64.h"\n'
                            + table_text64(safe), 1)
    driver = driver.replace(
        IMPL_ANCHOR,
        '    /* SE64_EH_BOUNDARY_SET64: an import that cannot raise/unwind/call back\n'
        '     * never needs the outermost boundary; it takes exactly the nested path\n'
        '     * the same import already takes inside a guest call chain. */\n'
        '    if(child_eh_boundary_skip64(target)){++child_eh_boundary_skipped64;'
        'return child_eh_dispatch_inner64(c,target);}\n'
        '    ++child_eh_boundary_armed64;\n'
        + IMPL_ANCHOR, 1)
    if driver.count('child_eh_boundary_skip64(target)') != 1:
        raise ValueError('deny-set gate not emitted exactly once')
    if driver.count('++child_eh_boundary_armed64;') != 1:
        raise ValueError('deny-set gate not emitted exactly once')
    families = {}
    for row in rows:
        if row['safe']:
            families[row['family']] = families.get(row['family'], 0) + 1
    return driver, {
        'build_option': 'SE64_EH_BOUNDARY_SET=1',
        'safe_thunks': len(safe),
        'boundary_kept': len([r for r in rows if not r['safe']]),
        'families': families,
        'required_boundary_refused': [hex(a) for a in required],
        'derivation': 'dispatch case body scan + explicit family allow-list + '
                      'pinned-image import names; every unlisted/ambiguous thunk keeps the boundary',
        'default': 'unset/0 leaves the generated driver byte-identical',
        'rows': rows,
    }
