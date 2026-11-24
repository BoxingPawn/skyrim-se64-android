#!/usr/bin/env python3
"""Test-time extraction for the phase-5.2 turn-free stress harness (R21 se64-glm-par2).

Slices the se_imp_<thunk> functions of a chosen canary import set (plus their transitive
driver-internal callees) out of an IMPORT-FNS-BUILT driver and emits one self-contained C
fragment. The fragment is generated INTO THE TEST TEMP DIR from the private/pipeline driver -
it is generated-driver text and never enters Git.

Fail-closed: every canary must exist and carry SE_IMP_TURNFREE64 in the driver's table; every
file-scope identifier the fragment references must be in the harness whitelist below (the
harness provides those) or be a runtime-header name (se_*/SE_*); anything else aborts the
extraction with the offending name.

  nt_turnfree_extract64.py DRIVER.c --names toupper,tolower --output tf_extracted.c
"""
import argparse, re, sys
from pathlib import Path

CANARY_WHITELIST = {'child_dispatch_armed', 'main_guest_turn', 'crt',  # provided by the harness
                    'child_errno_ready', 'child_errno_cells'}  # step 3: the errno-page world
# R21 par3 step 2: the tf-variant world (real registries the harness instantiates with the
# threadsafe2 setup APIs: se_win_setup/se_events_setup/se_sem_setup/se_mutex_setup64).
TF_WHITELIST = {'win', 'events', 'semaphores', 'child_mutexes', 'guest_threads'}
# R21 par4: the QPC canary world - the clock statics of the driver's post-prefix route
# (child_perf / child_startup_cold64 / child_time_scale / fixture_* providers). The harness
# instantiates them with the same initializer shapes the driver uses; referenced only by the
# par4 canary fragment (emitted exactly when one of them appears in the pulled bodies).
PAR4_WHITELIST = {'child_after_strict_prefix', 'child_perf_counter', 'child_time_scale_once',
                  'child_time_scale_state', 'child_guest_ticks', 'fixture'}
PAR5_WHITELIST = {'child_queue', 'child_player_delivering', 'child_player_active', 'child_window_phase',
                  'child_input', 'child_headless_no_input', 'child_headless_cursor', 'child_guest_ticks',
                  'child_file_fast', 'child_file_fast_ready', 'child_file_tf_ready', 'child_writer_files',
                  'native_files', 'child_writer_ready', 'se64_nt_turn_enter_impl64', 'se64_nt_turn_leave_impl64',
                  'child_native_window', 'child_window_class'}
PAR5_WORLD_C = '''/* R21 par5: the PeekMessageA/ReadFile tf world (check_turnfree_stress64.c defines these;
 * the focus/pending/cursor platform queries are harness stubs, the turn impls are the
 * harness's own emulation-mux pair). */
extern SeMessageQueue64 child_queue;
extern int child_player_delivering, child_player_active, child_window_phase;
extern void *child_input;
extern SeScaledTickcount64 child_guest_ticks;
extern SeFileFast64 child_file_fast;
extern int child_file_fast_ready, child_file_tf_ready, child_writer_ready;
extern SeFile64 child_writer_files, native_files;
extern SeNativeWindow64 child_native_window;
extern const SeWindowClass64 *child_window_class;
int se64_nt_turn_enter_impl64(SeCpu *c);
int se64_nt_turn_leave_impl64(SeCpu *c);
'''
PAR4_WORLD_C = '''/* R21 par4: the QPC canary world (check_turnfree_stress64.c defines these with the
 * same initializer shapes the generated driver uses). */
extern int child_after_strict_prefix;
extern SeAdvancingCounter64 child_perf_counter;
extern pthread_once_t child_time_scale_once;
extern SeTimeScale64 child_time_scale_state;
extern SeScaledTickcount64 child_guest_ticks;
extern SeWin win;
extern _Thread_local uint64_t fixture[6];
'''
LIBC_GLOBALS = {'stderr', 'stdout', 'stdin', 'errno', 'NULL', 'INT32_MAX', 'INT32_MIN', 'long', 'short', 'struct', 'union', 'enum', 'volatile', 'const',
                'SIZE_MAX', 'UINT32_MAX', 'UINT64_MAX', 'INT64_MAX', 'INT64_MIN',
                'timespec', 'time_t', 'EINTR', 'CLOCK_MONOTONIC'}  # libc/C file scope
HEADER_ID = re.compile(r'^(se_|SE_|UINT64_C|uint|int|unsigned|char|void|sizeof|fprintf|memcpy|memset)')


def brace_span(text, start):
    i = text.index('{', start)
    depth, j = 0, i
    while True:
        ch = text[j]
        if ch == '{':
            depth += 1
        elif ch == '}':
            depth -= 1
            if depth == 0:
                break
        j += 1
    return i, j


def imp_name(addr):
    return 'se_imp_%x' % addr


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('driver')
    ap.add_argument('--names', default='', help='comma-separated import names (canary set)')
    ap.add_argument('--tf-only', help='comma-separated BLOCKFREE canaries: keep ONLY the tf '
                                      'branch of each wrapper (the Tier-0 tail is not under test; '
                                      'a mechanical stop replaces it) and pull in the recipe '
                                      'se64_tf_* variants verbatim')
    ap.add_argument('--fragment-include', action='append', default=[],
                    help='extra header the canary bodies need (e.g. toupper64.h); may repeat')
    ap.add_argument('--output', required=True)
    a = ap.parse_args(argv)
    drv = Path(a.driver).read_text()
    names = [n.strip() for n in a.names.split(',') if n.strip()]

    # thunk -> name from the driver's own thunk-name table ({"thunk","name"} rows)
    tname = {}
    for m in re.finditer(r'\{UINT64_C\(0x([0-9a-f]+)\),"(\w+)"\}', drv):
        tname[int(m.group(1), 16)] = m.group(2)
    name2thunk = {v: k for k, v in tname.items()}

    # the flags actually emitted in the driver table: thunk -> flags text
    i = drv.index('se64_import_table64[]={')
    j = drv.index('};', i)
    flags_of = {}
    for m in re.finditer(r'\{UINT64_C\(0x([0-9a-f]+)\),([^,]*),([^}]*)\}', drv[i:j]):
        flags_of[int(m.group(1), 16)] = m.group(3)

    # se_imp function bodies
    imp_fn = {}
    for m in re.finditer(r'^static int (se_imp_[0-9a-f]+)\(SeCpu \*\w+\)', drv, re.M):
        s, e = brace_span(drv, m.end())
        imp_fn[m.group(1)] = drv[m.start():e + 1]

    # recipe-emitted turn-free variants (R21 par3 step 2): pulled verbatim for --tf-only
    tf_fn = {}
    for m in re.finditer(r'^static int (se64_tf_\w+)\(SeCpu\s*\*\s*\w+[^)]*\)', drv, re.M):
        s, e = brace_span(drv, m.end())
        tf_fn[m.group(1)] = drv[m.start():e + 1]

    # driver-internal child_* function definitions (same law as nt_import_fns64);
    # R21 par4: fixture_* provider fns too (the QPC startup route's platform callbacks)
    child_fn = {}
    # R21 par5: a second `static` definition on a line after `...;` counts too (the
    # driver packs `static SeWindows64 window_state={0};static int child_headless_profile..`)
    for m in re.finditer(r'(?:^|;)\s*static [^\n=;]*?\b((?:child|fixture)_\w+)\s*\(', drv, re.M):
        b = drv.find('{', m.end())
        semi = drv.find(';', m.end())
        if b < 0 or (semi >= 0 and semi < b):
            continue
        s, e = brace_span(drv, m.end())
        child_fn[m.group(1)] = drv[m.start():e + 1]

    out, missing = [], []
    tf_only = [x.strip() for x in a.tf_only.split(',') if x.strip()] if a.tf_only else []
    tf_only_set = set(tf_only)
    if tf_only_set & set(names):
        raise SystemExit('--tf-only canaries must not also be in --names')
    pulled_tf = set()
    tf_texts = {}
    first_tf_out = [None]

    def tf_variant_closure(call_text):
        """the se64_tf_* fn a tf branch calls, verbatim. R21 par5: variants may call further
        se64_tf_* helpers (the peek decline path), so the pull is transitive over the
        recipe-emitted variants; everything else stays runtime-header fns + the world."""
        m = re.search(r'(se64_tf_\w+)\(', call_text)
        if not m:
            raise SystemExit('tf branch without a se64_tf_* call: %r' % call_text)
        work = [m.group(1)]
        while work:
            n = work.pop()
            if n in pulled_tf:
                continue
            if n not in tf_fn:
                raise SystemExit('tf variant %s not found in the driver' % n)
            pulled_tf.add(n)
            text = tf_fn[n]
            if first_tf_out[0] is None:
                first_tf_out[0] = len(out)
            out.append(text.replace('static int ' + n, 'int ' + n, 1))
            tf_texts[n] = text
            work += re.findall(r'\b(se64_tf_\w+)\s*\(', text)

    for n in names + tf_only:
        t = name2thunk.get(n)
        if t is None or imp_name(t) not in imp_fn:
            missing.append(n)
            continue
        f = flags_of.get(t, '')
        if 'SE_IMP_TURNFREE64' not in f:
            raise SystemExit('canary %s (0x%x) is not SE_IMP_TURNFREE64 in this driver (flags: %s)'
                             % (n, t, f.strip()))
        fn = imp_fn[imp_name(t)]
        if n in tf_only_set:
            # keep ONLY the tf branch: assert it is the first statement and mechanically
            # replace the Tier-0 tail (it is not under test here - S2 covers serial identity
            # through the full canaries of par2; this fragment is the parallel lane's view).
            m = re.search(r'(if\(se64_nt_tf_ctx64\(c\)(?:&&\w+)?\)return [^;]+;)', fn)
            if not m:
                raise SystemExit('tf-only canary %s has no tf branch as first statement' % n)
            head = fn[:fn.index('{') + 1]
            fn = head + m.group(1) + '\nreturn c->error=SE_TARGET;/*TIER0-NOT-UNDER-TEST*/}'
            tf_variant_closure(m.group(1))
        # the harness declares the canaries (extern); the fragment must not re-declare static
        out.append(fn.replace('static int se_imp_', 'int se_imp_', 1))
    if missing:
        raise SystemExit('canary imports missing from the driver: %s' % missing)
    if first_tf_out[0] is not None and len(pulled_tf) > 1:
        # R21 par5: variants may call each other (peek -> decline); C99 needs the prototypes
        decls = ''.join('static int %s(%s);\n' % m
                        for m in re.findall(r'static int (se64_tf_\w+)\(([^)]*)\)\{',
                                            '\n'.join(tf_texts[n] for n in sorted(tf_texts))))
        out.insert(first_tf_out[0], decls.rstrip('\n') + '\n')

    # transitive driver-internal closure (R21 par4: fixture_* providers included; the bare-name
    # pass also catches function pointers in initializers, e.g. the SePlatform providers)
    seen, work = set(), list(out)
    while work:
        text = work.pop()
        for m in re.finditer(r'\b((?:child|fixture)_\w+)\b', text):
            n = m.group(1)
            if n in child_fn and n not in seen:
                seen.add(n)
                out.append(child_fn[n])
                work.append(child_fn[n])

    body = '\n'.join(out)
    # driver #defines the fragment references (e.g. CHILD_ERRNO_STATE of the errno route) are
    # pulled verbatim; other ALL-CAPS names (SE_EVENT_SET, CRT_ERRNO, ...) come from the
    # fragment's includes - a genuinely unknown one is a compile error the check catches.
    defines = dict(re.findall(r'^#define (\w+)\b([^\n]*)', drv, re.M))
    pulled_defines = ['#define %s%s' % (k, defines[k])
                      for k in sorted(set(re.findall(r'\b([A-Z][A-Z_0-9]{3,})\b', body)) & set(defines))]
    if pulled_defines:
        body = '\n'.join(pulled_defines) + '\n' + body
    # unknown file-scope references: identifiers that are not locals of the fragment, not
    # whitelisted, not header/C names -> fail closed with the name. Scan code only: strip
    # comments and string/char literals so diagnostics like child_atoi(c,t,"atoi") cannot
    # shadow real references.
    code = '\n'.join(l for l in body.split('\n') if not l.lstrip().startswith('#'))
    code = re.sub(r'/\*.*?\*/', ' ', code, flags=re.S)
    code = re.sub(r'//[^\n]*', ' ', code)
    code = re.sub(r'"(?:\\.|[^"\\])*"', '""', code)
    code = re.sub(r"'(?:\\.|[^'\\])*'", "''", code)
    code = re.sub(r'(?:->|\.)\s*\w+', ' ', code)  # member names belong to the structs, not file scope
    KEYWORDS = {'return', 'if', 'while', 'for', 'sizeof', 'static', 'const', 'else',
                'case', 'switch', 'do', 'break', 'continue', 'goto', 'typedef', 'struct'}
    defined = set()
    for m in re.finditer(r'\b(?:static\s+)?(?:const\s+)?(?:unsigned|signed|int|char|void|short|long|float|double|_Bool|\w+_t|Se\w+)\b[\s\*]+(\w+)\b', code):
        if m.group(1) not in KEYWORDS:
            defined.add(m.group(1))
    defined |= set(re.findall(r'[\s\*,](\w+)\s*(?:\[[^\]]*\])?\s*=(?!=)', code))  # 2nd+ declarators (array suffixes too) and plain local inits
    for ftext in out:  # parameter names of each fragment function (const char*name etc.)
        if '{' not in ftext:
            continue  # forward-declaration blocks carry no parameters of their own
        head = ftext[:ftext.index('{')]
        params = re.search(r'\(([^()]*)\)', head)
        if params:
            for prm in params.group(1).split(','):
                w = re.findall(r'(\w+)\s*(?:\[[^\]]*\])?\s*$', prm.strip())
                if w and w[0] not in ('void',):
                    defined.add(w[0])
    known = set(re.findall(r'\b(\w+)\s*\(', code)) | CANARY_WHITELIST | TF_WHITELIST | PAR4_WHITELIST | PAR5_WHITELIST
    par4_world = any(re.search(r'\b' + re.escape(w) + r'\b', code) for w in PAR4_WHITELIST)
    par5_world = any(re.search(r'\b' + re.escape(w) + r'\b', code) for w in PAR5_WHITELIST)
    for ident in sorted(set(re.findall(r'\b[a-z_][a-z_0-9]{3,}\b', code))):
        if ident in defined or ident in known or ident in LIBC_GLOBALS \
                or HEADER_ID.match(ident) or ident in (
                'return', 'else', 'if', 'while', 'for', 'sizeof', 'static', 'const'):
            continue
        if re.search(r'\b' + ident + r'\s*\(', code):
            continue  # a call: header fn or fragment fn (both fine)
        if ident in child_fn:
            raise SystemExit('closure fn %s referenced but not included' % ident)
        raise SystemExit('unknown file-scope reference in fragment: %s' % ident)
    frag = ('/* GENERATED at test time by nt_turnfree_extract64.py from %s - driver text, '
            'NEVER COMMITTED. Canary set: %s */\n' % (Path(a.driver).name, ','.join(names))
            + ''.join('#include "%s"\n' % h for h in
                      ['runtime.h', 'abi.h', 'execution_state64.h', 'crt.h', 'nt_turnfree_ctx64.h',
                       'nt_turnfree_block64.h']
                      + (['time.h', 'sched.h', 'errno.h'] if tf_only else [])
                      + (['message_queue64.h', 'peek_message64.h', 'input/dinput8_api.h',
                          'native_window_sdl.h', 'time_scale64.h', 'file_handles64.h',
                          'file_fast64.h', 'app_lifecycle64.h', 'window_request64.h'] if par5_world else [])
                      + a.fragment_include)
            + '/* the harness world (check_turnfree_stress64.c defines these) */\n'
              'extern int child_dispatch_armed;\n'
              'extern SeExecutionTurn main_guest_turn;\n'
              'extern SeCrt crt;\n'
              'extern int child_errno_ready;\n'
              'extern unsigned char child_errno_cells[64 * SE_THREAD_MAX];\n'
              'extern SeGuestThreads guest_threads;\n'
            + ('extern SeWin win;\n'
               'extern SeEvents events;\n'
               'extern SeSemaphores semaphores;\n'
               'extern SeMutexes64 child_mutexes;\n' if tf_only else '')
            + (PAR4_WORLD_C if par4_world else '')
            + (PAR5_WORLD_C if par5_world else '')
            + ''.join(re.sub(r'\s+', ' ', child_fn[n][:child_fn[n].index('{')]).strip().rstrip(';') + ';\n'
                      for n in sorted(seen)) + '\n') + body + '\n'
    Path(a.output).write_text(frag)
    print('extracted %d se_imp + %d child fns (%d bytes)' % (len(names), len(seen), len(frag)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
