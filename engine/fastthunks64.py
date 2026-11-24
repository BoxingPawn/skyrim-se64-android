"""SE64_FAST_THUNKS64: emit the pre-dispatch fast table for pure leaf imports.

The driver text is generated; this module copies the exact `return <expr>;`
case bodies of the covered imports out of `child_eh_dispatch_inner64`'s switch
into a small `child_fast_thunk_body64(c,slot)` and inserts one gate at the top
of `dispatch()`. The case text is therefore NEVER retyped: if a covered case
disappears, appears twice, or stops being a single `return <expr>;`, the
generation fails. `fast_thunks64.h` owns the gate/table/report logic and the
documented layer justification.

Default: the env gate is compiled in but inert (SE64_FAST_THUNKS unset). The
generated driver text always contains the gate, so the default path pays one
inlined `child_fast_thunk64()` call: three cached flags, the env flag, a target
compare chain and a target-range-free `switch` (see the bench numbers).
"""
import os
import re

MARKER = '/* SE64_FAST_THUNKS64'
INCLUDE = '#include "fast_thunks64.h"'

# Covered imports -> (slot macro, thunk address). The address/name pair is
# re-verified against the generated `child_stop_symbols64` table.
COVERED = [
    ('SE_FAST_SLOT_TLS_GET', 0x70010007f0, 'TlsGetValue'),
    ('SE_FAST_SLOT_TLS_SET', 0x70010007e0, 'TlsSetValue'),
    ('SE_FAST_SLOT_THREAD_ID', 0x7001000840, 'GetCurrentThreadId'),
    ('SE_FAST_SLOT_PROCESS_ID', 0x7001000860, 'GetCurrentProcessId'),
    ('SE_FAST_SLOT_LAST_ERROR', 0x7001000390, 'GetLastError'),
    ('SE_FAST_SLOT_ENTER_CS', 0x7001000260, 'EnterCriticalSection'),
    ('SE_FAST_SLOT_LEAVE_CS', 0x7001000250, 'LeaveCriticalSection'),
    ('SE_FAST_SLOT_TRY_CS', 0x7001000100, 'TryEnterCriticalSection'),
    # round21 se64-ds-rtdiet2: the leaf-import family the in-world profile
    # charges se_native_libm1_import64 / child_setjmp / memcpy/memset/rand to.
    # Same rule: the body below is copied VERBATIM out of the generated switch.
    ('SE_FAST_SLOT_SQRTF', 0x7001001fb0, 'sqrtf'),
    ('SE_FAST_SLOT_SQRT', 0x7001001ff0, 'sqrt'),
    ('SE_FAST_SLOT_SINF', 0x7001001f60, 'sinf'),
    ('SE_FAST_SLOT_COSF', 0x7001001f70, 'cosf'),
    ('SE_FAST_SLOT_TANF', 0x7001001e50, 'tanf'),
    ('SE_FAST_SLOT_FLOORF', 0x7001001f10, 'floorf'),
    ('SE_FAST_SLOT_CEILF', 0x7001002030, 'ceilf'),
    ('SE_FAST_SLOT_LOGF', 0x7001001e70, 'logf'),
    ('SE_FAST_SLOT_SIN', 0x7001001f00, 'sin'),
    ('SE_FAST_SLOT_COS', 0x7001002020, 'cos'),
    ('SE_FAST_SLOT_TAN', 0x7001001f20, 'tan'),
    ('SE_FAST_SLOT_ASIN', 0x7001002050, 'asin'),
    ('SE_FAST_SLOT_ACOS', 0x7001002040, 'acos'),
    ('SE_FAST_SLOT_ATAN', 0x7001002060, 'atan'),
    ('SE_FAST_SLOT_ASINF', 0x7001001ef0, 'asinf'),
    ('SE_FAST_SLOT_ACOSF', 0x7001001f40, 'acosf'),
    ('SE_FAST_SLOT_ATANF', 0x7001001f30, 'atanf'),
    ('SE_FAST_SLOT_EXP', 0x7001001e90, 'exp'),
    ('SE_FAST_SLOT_EXPF', 0x7001001e30, 'expf'),
    ('SE_FAST_SLOT_LOG', 0x7001001ea0, 'log'),
    ('SE_FAST_SLOT_LOG2', 0x7001001e60, 'log2'),
    ('SE_FAST_SLOT_LOG10F', 0x7001001ed0, 'log10f'),
    ('SE_FAST_SLOT_CEIL', 0x7001001e80, 'ceil'),
    ('SE_FAST_SLOT_FLOOR', 0x7001001f90, 'floor'),
    ('SE_FAST_SLOT_ATAN2', 0x7001002000, 'atan2'),
    ('SE_FAST_SLOT_ATAN2F', 0x7001001e20, 'atan2f'),
    ('SE_FAST_SLOT_SETJMP', 0x7001001750, '__intrinsic_setjmp'),
    ('SE_FAST_SLOT_LONGJMP', 0x70010016c0, 'longjmp'),
    ('SE_FAST_SLOT_MEMCPY', 0x7001001730, 'memcpy'),
    ('SE_FAST_SLOT_MEMSET', 0x70010017c0, 'memset'),
    ('SE_FAST_SLOT_RAND', 0x7001002230, 'rand'),
]

SWITCH_HEAD = 'static int child_eh_dispatch_inner64(SeCpu *c,uint64_t target){'
DISPATCH_HEAD = 'static int dispatch(SeCpu *c,uint64_t target){'
# stopdump_driver64 defines the gate below the dispatch pair; the emitted table
# needs the same forward declaration dispatch_diet64 uses.
DECL_ANCHOR = 'static int child_stop_result64(SeCpu*,uint64_t,int,const SeStopCall64*);'
DECL_NEW = (DECL_ANCHOR +
            '\nstatic int child_stop_enabled_now64(void); /* SE64_FAST_THUNKS64 gate */')
# unique anchor: the first statement of the generated dispatch prologue
DISPATCH_ANCHOR = (DISPATCH_HEAD +
                   '\n SeStopCall64 stopcall;stopcall.count=0;stopcall.valid=0;'
                   'stopcall.target=target;stopcall.pc=c->rip;stopcall.rsp=c->r[4];')
# Driver shapes after the dispatch-diet / parallel-all split (input74e+): dispatch() no
# longer carries the stop-dump prologue, so the gate is anchored on the sole
# definition head and inserted as its first statement.
DISPATCH_ANY = re.compile(r'^static int dispatch\(SeCpu ?\*c,uint64_t target\)\{$', re.M)
GATE_LINE = '\n {int fast_result;if(child_fast_thunk64(c,target,&fast_result))return fast_result;}'


def _insert_gate64(driver):
    """Insert the fast-thunk gate as the first statement of dispatch()."""
    if driver.count(DISPATCH_ANCHOR) == 1:
        return driver.replace(DISPATCH_ANCHOR, DISPATCH_ANCHOR + GATE_LINE, 1)
    heads = list(DISPATCH_ANY.finditer(driver))
    if len(heads) != 1:
        raise ValueError('SE64_FAST_THUNKS64 dispatch definition not unique (%d)' % len(heads))
    end = heads[0].end()
    if GATE_LINE in driver[end:end + 400]:
        raise ValueError('SE64_FAST_THUNKS64 gate already present')
    return driver[:end] + GATE_LINE + driver[end:]


GATE = (DISPATCH_HEAD +
        '\n {int fast_result;if(child_fast_thunk64(c,target,&fast_result))return fast_result;}'
        '\n SeStopCall64 stopcall;stopcall.count=0;stopcall.valid=0;'
        'stopcall.target=target;stopcall.pc=c->rip;stopcall.rsp=c->r[4];')


def _once(text, old, new, what):
    if text.count(old) != 1:
        raise ValueError('SE64_FAST_THUNKS64 anchor not unique (%s)' % what)
    return text.replace(old, new, 1)


def case_bodies64(driver):
    """Return {address: 'return <expr>;'} for the covered cases, name-verified."""
    if SWITCH_HEAD not in driver:
        raise ValueError('dispatch switch not found')
    start = driver.index(SWITCH_HEAD)
    switch = driver.index('switch(target){', start)
    default = driver.index('default:', switch)
    case_text = driver[switch:default]
    symbols = dict((int(a, 16), n) for a, n in
                   re.findall(r'\{UINT64_C\((0x[0-9a-f]+)\),"([^"]+)"\}', driver))
    bodies = {}
    for macro, address, name in COVERED:
        if symbols.get(address) != name:
            raise ValueError('thunk identity mismatch at 0x%x: %r != %r'
                             % (address, symbols.get(address), name))
        found = re.findall(r'case UINT64_C\(0x%x\):([^;]*;)' % address, case_text)
        if len(found) != 1:
            raise ValueError('covered case 0x%x must appear exactly once (found %d)'
                             % (address, len(found)))
        body = found[0]
        if not re.match(r'return [^;]+;$', body):
            raise ValueError('covered case 0x%x is not a single return: %r'
                             % (address, body))
        if 'SE64_FAST' in body:
            raise ValueError('covered case 0x%x already patched' % address)
        bodies[address] = body
    return bodies


def header_rows64(header_text=None):
    """(slot, address) rows of the header's SE64_FAST_THUNK_TABLE64.

    fast_thunks64.h resolves a target to a slot with the same macro table, so
    the generated body switch and the resolver are the same list by
    construction; this reads it back and the generator compares it with
    COVERED (a hand-edited half of the table fails the build).
    """
    import pathlib
    text = header_text
    if text is None:
        text = (pathlib.Path(__file__).with_name('fast_thunks64.h')).read_text()
    table = text[text.index('#define SE64_FAST_THUNK_TABLE64(X)'):]
    table = table[:table.index('\n\n')]
    addresses = dict((n, int(v, 0)) for n, v in
                     re.findall(r'^#define (SE_FAST_THUNK_[A-Z0-9_]+) +UINT64_C\((0x[0-9a-f]+)\)',
                                text, re.M))
    rows = []
    for slot, thunk in re.findall(r'X\((SE_FAST_SLOT_[A-Z0-9_]+), *(SE_FAST_THUNK_[A-Z0-9_]+)\)', table):
        if thunk not in addresses:
            raise ValueError('SE64_FAST_THUNK_TABLE64 names an undefined thunk %s' % thunk)
        rows.append((slot, addresses[thunk]))
    return rows


def verify_table64(bodies):
    """Generator-side invariant: the header table is exactly COVERED."""
    rows = header_rows64()
    covered = [(macro, address) for macro, address, _ in COVERED]
    if rows != covered:
        raise ValueError('SE64_FAST_THUNK_TABLE64 rows differ from COVERED: %r != %r'
                         % (rows, covered))
    if len(set(covered)) != len(covered) or len(set(bodies)) != len(covered):
        raise ValueError('duplicate slot/address in COVERED')
    return len(rows)


def emit64(bodies):
    out = [INCLUDE,
           MARKER + ': pre-dispatch fast table for pure leaf imports.',
           ' * The case bodies below are copies of the generated dispatch cases (same text);',
           ' * see fast_thunks64.h for the per-layer justification and the env gate. */',
           'static int child_fast_thunk_body64(SeCpu*c,uint64_t target,unsigned slot){'
           'switch(slot){']
    for macro, address, name in COVERED:
        out.append(' case %s:/* %s */%s' % (macro, name, bodies[address]))
    out.append(' default:return c->error=SE_TARGET;}}')
    out.append('static const SeFastThunkProviders64 child_fast_thunk_providers64='
               '{&dynamic_tls,&win,fixture_time,child_fixture_thread,'
               'child_fixture_process,fixture_counter};')
    out.append('''static inline int child_fast_thunk64(SeCpu*c,uint64_t target,int*out){
 SeStopRing64*ring=child_after_strict_prefix&&child_stop_enabled_now64()?&child_stop_ring64:NULL;
 return se_fast_thunk64(c,target,child_after_strict_prefix,child_dispatch_armed,&child_crt_exit,
  &child_fast_thunk_providers64,ring,child_fast_thunk_body64,child_stop_result64,out);
}''')
    return '\n'.join(out) + '\n'


def enabled64(environ=None):
    """BUILD option: emit the gate at all (SE64_FAST_THUNKS_BUILD=1).

    The runtime gate costs a few ns on every dispatch that is not covered, so
    the default keeps the generated driver byte-identical; the operator then
    enables the table at runtime with SE64_FAST_THUNKS=1.
    """
    env = os.environ if environ is None else environ
    return env.get('SE64_FAST_THUNKS_BUILD') == '1'


def patch_fast_thunks64(driver, image=None, enabled=None):
    """Insert the fast-thunk table + the dispatch() gate. Raises on drift."""
    if enabled is None:
        enabled = enabled64()
    if not enabled:
        return driver
    if MARKER in driver:
        raise ValueError('SE64_FAST_THUNKS64 already applied')
    bodies = case_bodies64(driver)
    verify_table64(bodies)
    text = emit64(bodies)
    driver = _once(driver, DECL_ANCHOR, DECL_NEW, 'stop-dump forward declarations')
    driver = _insert_gate64(driver)
    # the table must be visible to dispatch(): emit it right before dispatch()
    index = driver.index(DISPATCH_HEAD) if DISPATCH_HEAD in driver else DISPATCH_ANY.search(driver).start()
    return driver[:index] + text + driver[index:]


def metadata64(driver=None):
    return {'build_option': 'SE64_FAST_THUNKS_BUILD=1 emits the gate (default: driver byte-identical)',
            'runtime_option': 'SE64_FAST_THUNKS=1',
            'covered': ['%s 0x%x %s' % (m, a, n) for m, a, n in COVERED],
            'default': 'SE64_FAST_THUNKS unset -> unchanged dispatch path (one inlined gate)'}
