#!/usr/bin/env python3
"""SE64 import thread-safety census (R21 se64-glm-threadsafe2, plan phase 5.1).

Mechanical extraction, per import thunk (596 pinned IAT rows + the 7 synthesized
switch thunks), of everything phase 5.2 needs before the global execution turn can
shrink to a legacy lock:

  - the process-wide state the import's implementation touches (file-scope
    statics/globals of the generated driver and the tools/se64 headers, plus
    function-local statics), by name and owner file;
  - the host APIs it calls (pthread/libc/clock/mmap/dl/stdio/...), categorized;
  - whether it can block (sleep/cond-wait/join/thread-exit) and where it
    releases the execution turn today (se_execution_leave/yield/wait_import...);
  - whether it calls back into guest code (se_crt_callback / se_call / raising);
  - whether it publishes guest-visible memory (se_store / se_ptr write path).

The extraction walks the import's call closure: dispatch case body (or the
pre-switch range gate that serves it) -> driver wrapper functions -> the
`se_*_import64` header implementations -> their helpers. Textual scan only;
the result is a table to be reviewed, not a proof.

  nt_import_threads64.py --driver DRIVER.c --thunks thunks.txt \
      --imports imports.tsv --src SRC_DIR --out DIR

Read-only; no game bytes are written anywhere.
"""
import argparse
import json
import os
import re
import sys
from collections import OrderedDict
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

C_KEYWORDS = {
    'static', 'const', 'volatile', 'extern', 'register', 'inline', 'unsigned',
    'signed', 'long', 'short', 'int', 'char', 'void', 'float', 'double', 'struct',
    'enum', 'union', 'typedef', 'auto', 'restrict', '_Bool', '_Atomic', 'if',
    'else', 'return', 'switch', 'case', 'default', 'while', 'for', 'do', 'break',
    'continue', 'goto', 'sizeof', '_Thread_local', 'attribute', 'asm', '__asm__',
}

IDENT_RE = re.compile(r'[A-Za-z_][A-Za-z_0-9]*')

def _cond_variants(lines, cap):
    """Split preprocessor alternatives into per-variant line lists (bounded).

    A conditional's branches are recursed into so nested forks keep working;
    forks multiply variants only when needed (cap bounds the blow-up, with a
    union fallback that at worst repeats the old over-swallow behaviour).
    """
    out = [[]]
    i = 0
    n = len(lines)
    while i < n:
        st = lines[i].lstrip()
        if st.startswith('#') and re.match(r'#\s*(if|ifdef|ifndef)\b', st):
            depth = 1
            j = i + 1
            then_lines, else_lines = [], []
            cur = then_lines
            while j < n:
                s2 = lines[j].lstrip()
                if re.match(r'#\s*(if|ifdef|ifndef)\b', s2):
                    depth += 1
                elif re.match(r'#\s*endif\b', s2):
                    depth -= 1
                    if depth == 0:
                        break
                elif depth == 1 and re.match(r'#\s*(else|elif)\b', s2):
                    cur = else_lines
                    j += 1
                    continue
                cur.append(lines[j])
                j += 1
            vt = _cond_variants(then_lines, cap)
            if not else_lines:
                if len(vt) == 1:
                    for v in out:
                        v.extend(vt[0])
                elif len(out) * len(vt) <= cap:
                    out = [v + t for v in out for t in vt]
                else:
                    for v in out:
                        v.extend(then_lines)
            else:
                ve = _cond_variants(else_lines, cap)
                if len(out) * (len(vt) + len(ve)) <= cap:
                    out = ([v + t for v in out for t in vt] +
                           [v + e for v in out for e in ve])
                else:
                    for v in out:
                        v.extend(then_lines + [''] + else_lines)
            i = j + 1
            continue
        for v in out:
            v.append(lines[i])
        i += 1
    return out


def strip_comments_strings(text):
    """Blank comments and string/char contents (keep quotes and newlines)."""
    out = []
    i, n = 0, len(text)
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ''
        if ch == '/' and nxt == '/':
            j = text.find('\n', i)
            j = n if j < 0 else j
            out.append(' ' * (j - i))
            i = j
        elif ch == '/' and nxt == '*':
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            seg = text[i:j]
            out.append(''.join(c if c == '\n' else ' ' for c in seg))
            i = j
        elif ch == '"' or ch == "'":
            quote = ch
            j = i + 1
            while j < n and text[j] != quote:
                if text[j] == '\\':
                    j += 1
                j += 1
            j = min(j + 1, n)
            seg = text[i:j]
            out.append(quote + ' ' * max(0, len(seg) - 2) + (quote if len(seg) > 1 else ''))
            i = j
        else:
            out.append(ch)
            i += 1
    return ''.join(out)


class Unit:
    """One parsed translation unit header (or the driver)."""

    def __init__(self, path, label):
        self.path = path
        self.label = label
        raw = Path(path).read_text()
        self.raw = raw
        base = strip_comments_strings(raw)
        vlines = _cond_variants(base.split('\n'), cap=16)
        # variant 0 is the primary scan; further variants only ADD findings
        self.text = '\n'.join(vlines[0]) if len(vlines) > 1 else base
        self._extra_texts = ['\n'.join(v) for v in vlines[1:]]
        self.functions = OrderedDict()   # name -> dict(file,label,name,head,body,line)
        self.globals = OrderedDict()     # name -> dict(file,label,decl,line)
        self.macros = set()
        self.macro_bodies = {}
        self._scan()
        for alt in getattr(self, '_extra_texts', []):
            self._scan_text(alt)

    def _scan(self):
        self._scan_text(self.text)

    def line_of(self, off):
        return self.text.count('\n', 0, off) + 1

    def _scan_text(self, raw_text):
        macro_re = re.compile(r'(?m)^[ \t]*#[ \t]*define[ \t]+'
                              r'([A-Za-z_][A-Za-z_0-9]*)(\([^)\n]*\))?([^\n]*)')
        for m in macro_re.finditer(raw_text):
            self.macros.add(m.group(1))
            body = (m.group(3) or '').strip()
            if body and '\\' not in m.group(0):
                self.macro_bodies.setdefault(m.group(1), body)
        # blank preprocessor lines for the structural scan (they are not statements)
        text = re.sub(r'(?m)^[ \t]*#.*$', lambda m: ' ' * len(m.group(0)), raw_text)
        n = len(text)
        depth = 0            # brace depth
        seg_start = 0        # start of the current depth-0 statement
        i = 0
        while i < n:
            ch = text[i]
            if ch == '{':
                if depth == 0:
                    head = text[seg_start:i]
                    if '(' in head:
                        name = None
                        qname = None
                        depthp = 0
                        for m2 in re.finditer(r'((?:[A-Za-z_][A-Za-z_0-9]*::)*[A-Za-z_][A-Za-z_0-9]*)\s*\(|\(|\)', head):
                            tok = m2.group(0)
                            at0 = depthp == 0
                            if tok == '(':
                                depthp += 1
                            elif tok.endswith('('):
                                depthp += 1
                                if not at0:
                                    continue
                                if m2.group(1) in ('defined', '__attribute__', '__typeof__',
                                                   'UINT64_C', 'sizeof', '_Static_assert',
                                                   'asm', '__asm', '__inline__'):
                                    continue
                                qname = m2.group(1)
                                name = qname.split('::')[-1]
                                break
                            elif tok == ')':
                                depthp -= 1
                        if name and name not in C_KEYWORDS:
                            j = self._matching(i, text)
                            body = text[i + 1:j]
                            rec = {
                                'file': self.label, 'name': name, 'head': head[-600:],
                                'body': body, 'line': self.line_of(seg_start),
                            }
                            if name not in self.functions:
                                self.functions[name] = rec
                            if qname and qname != name and qname not in self.functions:
                                self.functions[qname] = rec
                            i = j
                            depth = 0
                            seg_start = i + 1
                            continue
                    # struct/enum/initializer block: keep the text as "{...}"
                    j = self._matching(i, text)
                    seg_start = i + 1
                    i = j
                    continue
                depth += 1
            elif ch == '}':
                depth -= 1
                if depth <= 0:
                    depth = 0
                    seg_start = i + 1
            elif ch == ';' and depth == 0:
                self._decl(text[seg_start:i], seg_start)
                seg_start = i + 1
            i += 1

    def _matching(self, open_idx, text=None):
        text = self.text if text is None else text
        depth = 0
        for j in range(open_idx, len(text)):
            if text[j] == '{':
                depth += 1
            elif text[j] == '}':
                depth -= 1
                if depth == 0:
                    return j
        return len(text) - 1

    def _decl(self, seg, off):
        seg = seg.strip()
        if not seg or seg.startswith('#') or '\n#' in seg:
            return
        first = seg.split()[0] if seg.split() else ''
        if first in ('typedef',) or re.match(r'^(struct|enum|union)\b', seg):
            return
        if not re.match(r'^(static|const|extern|volatile|unsigned|signed|'
                        r'[A-Za-z_][A-Za-z_0-9]*[\s\*])', seg):
            return
        if '(' in seg and ')' in seg and not re.search(r'\)\s*(\[|;|,|=)', seg):
            # function-pointer decls still match the \)\s*; form above; anything
            # else with a call shape (K&R heads already consumed) is skipped
            if not re.search(r'\(\s*\*\s*[A-Za-z_]', seg):
                return
        # candidate names: identifier in "name position" (before = ; , [ at top level)
        depth = 0
        names = []
        idents = list(IDENT_RE.finditer(seg))
        for k, m in enumerate(idents):
            tok = m.group(0)
            after = seg[m.end():]
            before = seg[:m.start()]
            nxt_ch = after[:1] if after[:1] in ('=', ';', ',', '[') else (after.lstrip()[:1] or ';')
            if depth != 0:
                continue
            if tok in C_KEYWORDS or tok in ('__attribute__',):
                continue
            if not before or before[-1] not in ' \t\n*,' :
                continue
            if re.match(r'\s*(=|;|,|\[)', nxt_ch):
                names.append(tok)
        for tok in dict.fromkeys(names):
            if tok and tok not in self.globals:
                self.globals[tok] = {'file': self.label, 'decl': seg[:160],
                                     'tls': ('__thread' in seg or '_Thread_local' in seg),
                                     'line': self.line_of(off)}


# ---------------------------------------------------------------- host APIs
HOST_APIS = (
    ('pthread_create', 'thread'), ('pthread_join', 'thread-block'),
    ('pthread_exit', 'thread-exit'), ('pthread_self', 'thread'),
    ('pthread_equal', 'thread'), ('pthread_detach', 'thread'),
    ('pthread_getspecific', 'tls'), ('pthread_setspecific', 'tls'),
    ('pthread_key_create', 'tls'), ('pthread_mutex_lock', 'lock'),
    ('pthread_mutex_trylock', 'lock'), ('pthread_mutex_unlock', 'lock'),
    ('pthread_mutex_init', 'lock-init'), ('pthread_mutex_destroy', 'lock-init'),
    ('pthread_cond_wait', 'cond-block'), ('pthread_cond_timedwait', 'cond-block'),
    ('pthread_cond_signal', 'cond'), ('pthread_cond_broadcast', 'cond'),
    ('__atomic_', 'atomic'), ('atomic_', 'atomic'), ('__sync_', 'atomic'),
    ('clock_gettime', 'clock'), ('gettimeofday', 'clock'), ('timespec_get', 'clock'),
    ('time(', 'clock'), ('mktime', 'clock'), ('localtime', 'clock'), ('gmtime', 'clock'),
    ('nanosleep', 'sleep-block'), ('usleep', 'sleep-block'), ('sleep(', 'sleep-block'),
    ('sched_yield', 'yield'), ('sched_setaffinity', 'sched'), ('sched_getcpu', 'sched'),
    ('mmap', 'mem'), ('munmap', 'mem'), ('mprotect', 'mem'), ('madvise', 'mem'),
    ('mincore', 'mem'), ('mlock', 'mem'),
    ('malloc', 'alloc'), ('calloc', 'alloc'), ('realloc', 'alloc'), ('free(', 'alloc'),
    ('posix_memalign', 'alloc'), ('aligned_alloc', 'alloc'),
    ('memcpy', 'libc'), ('memmove', 'libc'), ('memset', 'libc'),
    ('strlen', 'libc'), ('strcmp', 'libc'), ('strncmp', 'libc'), ('strchr', 'libc'),
    ('strrchr', 'libc'), ('strstr', 'libc'), ('strcpy', 'libc'), ('strncpy', 'libc'),
    ('strncat', 'libc'), ('strtol', 'libc'), ('strtoul', 'libc'), ('strtod', 'libc'),
    ('snprintf', 'libc'), ('vsnprintf', 'libc'), ('sscanf', 'libc'),
    ('fopen', 'fs'), ('fclose', 'fs'), ('fread', 'fs'), ('fwrite', 'fs'),
    ('fseek', 'fs'), ('ftell', 'fs'), ('fflush', 'fs'), ('ferror', 'fs'),
    ('feof', 'fs'), ('fgets', 'fs'), ('fputs', 'fs'), ('fputc', 'fs'),
    ('remove(', 'fs'), ('rename', 'fs'), ('mkdir', 'fs'), ('rmdir', 'fs'),
    ('opendir', 'fs'), ('readdir', 'fs'), ('closedir', 'fs'),
    ('stat(', 'fs'), ('fstat', 'fs'), ('lstat', 'fs'), ('access(', 'fs'),
    ('unlink', 'fs'), ('truncate', 'fs'), ('fileno', 'fs'),
    ('open(', 'fs'), ('close(', 'fs'), ('read(', 'fs'), ('write(', 'fs'),
    ('lseek', 'fs'), ('fsync', 'fs'), ('ftruncate', 'fs'), ('fcntl', 'fs'),
    ('dlopen', 'dl'), ('dlsym', 'dl'), ('dlclose', 'dl'), ('dlerror', 'dl'),
    ('getenv', 'env'), ('setenv', 'env'), ('putenv', 'env'),
    ('atexit', 'atexit'), ('__cxa_atexit', 'atexit'),
    ('fprintf', 'stdio'), ('printf', 'stdio'), ('fputs(', 'stdio'),
    ('perror', 'stdio'), ('fwrite', 'stdio'),
    ('syscall', 'syscall'), ('futex', 'syscall'),
    ('exit(', 'exit'), ('_exit', 'exit'), ('abort(', 'exit'),
    ('signal(', 'signal'), ('sigaction', 'signal'), ('sigprocmask', 'signal'),
    ('sigfillset', 'signal'), ('sigemptyset', 'signal'), ('sigaddset', 'signal'),
    ('getpid', 'proc'), ('gettid', 'proc'), ('tgkill', 'proc'), ('kill(', 'proc'),
    ('getcwd', 'proc'), ('chdir', 'proc'),
    ('pipe(', 'ipc'), ('socket', 'ipc'), ('poll(', 'ipc-block'),
    ('SDL_', 'sdl'), ('AAudio', 'aaudio'), ('vkQueueSubmit', 'vulkan'),
)

# Project-level tokens.
TURN_TOKENS = (  # touching the shared execution turn / lanes
    'se_execution_leave', 'se_execution_yield', 'se_execution_enter',
    'se_execution_wait_import', 'se_execution_wait_lane64',
    'se_execution_native_wake_enter64', 'se_execution_refresh',
    'se_execution_boost_next', 'se_execution_safepoint', 'se_yield_cpu',
    'se_execution_yield_cpu',
)
CALLBACK_TOKENS = (
    'se_crt_callback', 'se_call(', 'se_platform_callback', 'longjmp',
    'se_guest_callback', 'child_guest_call',
)
RAISING_HINT = ('throw', 'raise', 'unwind', 'seh_', 'apc', 'alertable')
GUEST_WRITE_TOKENS = ('se_store(',)
GUEST_PTR_TOKENS = ('se_ptr(')
GUEST_READ_TOKENS = ('se_load(')
BENIGN_DIAG_RE = re.compile(r'\bstatic\s+unsigned\s+(logs|seen|count)\b')


def param_names(head):
    """Ordered parameter names of a function head 'type name(params)'."""
    i = head.find('(')
    if i < 0:
        return []
    depth = 0
    for j in range(i, len(head)):
        if head[j] == '(':
            depth += 1
        elif head[j] == ')':
            depth -= 1
            if depth == 0:
                params = head[i + 1:j]
                break
    else:
        return []
    out = []
    depth = 0
    cur = ''
    parts = []
    for ch in params:
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
        if ch == ',' and depth == 0:
            parts.append(cur)
            cur = ''
        else:
            cur += ch
    if cur.strip():
        parts.append(cur)
    for p in parts:
        p = p.strip()
        if not p or p == 'void':
            continue
        ids = re.findall(r'[A-Za-z_][A-Za-z_0-9]*', p)
        name = None
        # function-pointer param: last ident of the declarator; else last ident
        fp = re.search(r'\(\s*\*\s*([A-Za-z_][A-Za-z_0-9]*)\s*\)', p)
        if fp:
            name = fp.group(1)
        elif ids:
            name = ids[-1]
        if name and name not in C_KEYWORDS:
            out.append(name)
        else:
            out.append(None)
    return out


def split_args(argtext):
    """Split a call argument list on top-level commas."""
    args, cur, depth = [], '', 0
    for ch in argtext:
        if ch in '([':
            depth += 1
        elif ch in ')]':
            depth -= 1
        if ch == ',' and depth == 0:
            args.append(cur.strip())
            cur = ''
        else:
            cur += ch
    if cur.strip():
        args.append(cur.strip())
    return args


def const_value(tok):
    """int value of a C constant expression token, else None."""
    t = tok.strip()
    m = re.fullmatch(r'UINT64_C\((0x[0-9a-fA-F]+|\d+)\)', t)
    if m:
        t = m.group(1)
    m = re.fullmatch(r'(?:\(\s*)?0x[0-9a-fA-F]+\s*\)?u?', t)
    if m:
        return int(re.sub(r'[^0-9a-fA-Fx]', '', t), 16 if t.strip().startswith(('0x', '(0x')) else 10)
    m = re.fullmatch(r'\d+', t)
    if m:
        return int(t)
    return None


def parse_calls(text):
    """[(name, argtext)] for every call 'name(args)' at any depth (name filtered)."""
    out = []
    for m in re.finditer(r'([A-Za-z_][A-Za-z_0-9]*)\s*\(', text):
        name = m.group(1)
        if name in C_KEYWORDS:
            continue
        i = m.end()
        depth = 1
        j = i
        while j < len(text) and depth:
            if text[j] == '(':
                depth += 1
            elif text[j] == ')':
                depth -= 1
            j += 1
        if depth == 0:
            out.append((name, text[i:j - 1]))
    return out


def _label_int(lbl):
    lbl = lbl.strip()
    m = re.search(r'0x[0-9a-fA-F]+', lbl)
    if m:
        return int(m.group(0), 16)
    m = re.search(r'\d+', lbl)
    if m:
        return int(m.group(0))
    return None


def narrow_body(body, consts, params):
    """Body narrowed to the arm selected by {param_name: int} of a switch on it."""
    if not consts:
        return body
    for pname, val in consts.items():
        if pname not in (params or []):
            continue
        sm = None
        for m in re.finditer(r'switch\s*\(\s*' + re.escape(pname) + r'\s*\)', body):
            sm = m
            break
        if not sm:
            continue
        bopen = body.find('{', sm.end())
        depth = 0
        bclose = bopen
        for j in range(bopen, len(body)):
            if body[j] == '{':
                depth += 1
            elif body[j] == '}':
                depth -= 1
                if depth == 0:
                    bclose = j
                    break
        inner = body[bopen + 1:bclose]
        # split arms on top-level 'case L:' / 'default:' labels
        labels = []
        pos = []
        depth = 0
        for m in re.finditer(r'\b(case\b[^:]+|default\b)\s*:', inner):
            tok = m.group(0)
            if depth == 0:
                labels.append(m.group(1))
                pos.append((m.start(), m.end()))
            # ':' inside parentheses (e.g. ?:) is not a label; approximate with depth
            if '(' in tok or ')' in tok:
                pass
        arms = []
        for k, (s, e) in enumerate(pos):
            end = pos[k + 1][0] if k + 1 < len(pos) else len(inner)
            arms.append((labels[k], inner[e:end]))
        chosen = None
        for k, (lbl, text) in enumerate(arms):
            if lbl.strip() == 'default':
                continue
            if _label_int(lbl) == val:
                chosen = k
                break
        if chosen is None:
            for k, (lbl, text) in enumerate(arms):
                if lbl.strip() == 'default':
                    chosen = k
                    break
        if chosen is None:
            continue
        atext = arms[chosen][1]
        k = chosen
        while not atext.strip() and k + 1 < len(arms):  # fall-through labels
            k += 1
            atext = arms[k][1]
        return body[:bopen] + ' ' + atext + ' ' + body[bclose + 1:]
    return body


_IDENT_CACHE = {}


def _idents_cached(body):
    key = hash(body)
    hit = _IDENT_CACHE.get(key)
    if hit is None:
        hit = frozenset(IDENT_RE.findall(body))
        if len(_IDENT_CACHE) < 20000:
            _IDENT_CACHE[key] = hit
    return hit


def host_hits(body):
    hits = []
    for tok, cat in HOST_APIS:
        if tok.endswith('('):
            if re.search(r'\b' + re.escape(tok[:-1]) + r'\s*\(', body):
                hits.append((tok[:-1], cat))
        elif re.search(r'\b' + re.escape(tok) + r'\b', body) or \
                (not tok[0].isalpha() and tok[0] != '_' and tok in body):
            hits.append((tok, cat))
    return hits


_FEAT_CACHE = {}


def features(body):
    key = hash(body)
    hit = _FEAT_CACHE.get(key)
    if hit is not None:
        return hit
    out = _features_uncached(body)
    if len(_FEAT_CACHE) < 20000:
        _FEAT_CACHE[key] = out
    return out


def _features_uncached(body):
    return {
        'host': host_hits(body),
        'turn': [t for t in TURN_TOKENS if re.search(r'\b' + t + r'\b', body)],
        'callback': [t for t in CALLBACK_TOKENS if t in body],
        'raising': [t for t in RAISING_HINT if re.search(r'\b' + t, body)],
        'guest_write': GUEST_WRITE_TOKENS[0][:-1] in body,
        'guest_ptr': GUEST_PTR_TOKENS[0][:-1] in body,
        'guest_read': GUEST_READ_TOKENS[0][:-1] in body,
        'local_statics': sorted(set(m.group(1) for m in
                                    re.finditer(r'\bstatic\s+(?:const\s+)?[A-Za-z_][\w\s\*]*?([A-Za-z_]\w*)\s*(?:\[[^\]]*\])*\s*[=;]', body))
                                - C_KEYWORDS),
    }


def load_units(driver_path, src_dir):
    units = [Unit(driver_path, 'driver')]
    skip = re.compile(r'^(check_|bench_|mutant|armgate_|gate_|fixture_)')
    files = sorted(Path(src_dir).glob('*.h'))
    files += sorted(Path(src_dir).glob('d3d11/*.cpp'))
    files += sorted(Path(src_dir).glob('d3d11/*.hpp'))
    for p in files:
        if p.name in ('nt_import_table64.h',) or skip.match(p.name) or 'mutant' in p.name:
            continue
        try:
            units.append(Unit(p, 'd3d11/' + p.name if p.parent.name == 'd3d11' else p.name))
        except Exception as e:  # noqa: BLE001 - report, keep going
            print('warn: %s: %s' % (p.name, e), file=sys.stderr)
    return units


# Re-entering the dispatcher = re-entering guest execution (Tier-0 body serving
# or a guest callback). Flag it as such instead of expanding the whole switch.
TERMINAL_DISPATCH = {
    'child_eh_dispatch_inner64', 'dispatch', 'child_diagnostic_dispatch',
    'child_diagnostic_dispatch_all_inner64', 'se_body_guest_invoke64',
    'child_parallel_legacy64', 'se64_front_publish_kind64', 'child_guest_call',
}


class Index:
    def __init__(self, units):
        self.units = units
        self.funcs = {}
        self.globals = {}
        self.macros = set()
        for u in units:
            for name, f in u.functions.items():
                self.funcs.setdefault(name, []).append(f)
            for name, g in u.globals.items():
                self.globals.setdefault(name, []).append(g)
            self.macros |= u.macros
        self.macro_bodies = {}
        for u in units:
            for name, body in u.macro_bodies.items():
                self.macro_bodies.setdefault(name, body)
        self.global_names = frozenset(n for n in self.globals
                                       if n not in C_KEYWORDS and len(n) >= 3)
        self.tls_names = frozenset(n for n, defs in self.globals.items()
                                   if any(d.get('tls') for d in defs)
                                   and n not in C_KEYWORDS)
        for name, defs in self.funcs.items():
            f = defs[0]
            f['params'] = param_names(f['head'])
            f['feat'] = None  # computed lazily per narrowed body
            f['callees_full'] = tuple(dict.fromkeys(
                n for n, _ in parse_calls(f['body'])
                if n in self.funcs or n in self.macros))

    def analyse(self, name, consts):
        """(narrowed_body, calls) for function name under {param: int} bindings."""
        defs = self.funcs.get(name)
        if not defs:
            return None, []
        f = defs[0]
        body = narrow_body(f['body'], consts, f.get('params'))
        calls = parse_calls(body)
        return body, calls

    def closure(self, roots, root_consts=None, max_funcs=600):
        """Path-sensitive BFS: (funcs{ fname: body }, unresolved, capped)."""
        seen = OrderedDict()
        unresolved = set()
        capped = False
        macro_done = set()
        root_consts = root_consts or {}
        dispatch_hits = set()
        queue = [(r, dict(root_consts)) for r in roots]
        while queue:
            name, consts = queue.pop(0)
            if name in TERMINAL_DISPATCH:
                dispatch_hits.add(name)
                continue
            if name in seen or name in C_KEYWORDS:
                continue
            defs = self.funcs.get(name)
            if not defs:
                body = self.macro_bodies.get(name)
                if body and name not in macro_done:
                    macro_done.add(name)
                    for ident in IDENT_RE.findall(body):
                        if ident in self.funcs and ident not in seen:
                            queue.append((ident, {}))
                elif re.match(r'^se_\w+_import64$|^se_\w+$', name) and name not in self.macros:
                    unresolved.add(name)
                continue
            if len(seen) >= max_funcs:
                capped = True
                break
            body, calls = self.analyse(name, consts)
            seen[name] = body
            for gname, argtext in calls:
                if gname not in self.funcs and gname not in self.macros:
                    if re.match(r'^se_\w+$', gname):
                        unresolved.add(gname)
                    continue
                if gname in seen:
                    continue
                gdefs = self.funcs.get(gname)
                gparams = gdefs[0].get('params') if gdefs else None
                gc = {}
                for pos, arg in enumerate(split_args(argtext)):
                    v = const_value(arg)
                    if v is None:
                        ident = arg.strip()
                        if ident in consts and IDENT_RE.fullmatch(ident):
                            v = consts[ident]
                    if v is not None and gparams and pos < len(gparams) \
                            and gparams[pos]:
                        gc[gparams[pos]] = v
                if gname not in [q[0] for q in queue]:
                    queue.append((gname, gc))
                # function-pointer arguments name callees (e.g. child_typed_crt
                # receives the se_*_import64 leaf as a helper pointer)
                for arg in split_args(argtext):
                    ident = arg.strip().lstrip('&').strip()
                    if IDENT_RE.fullmatch(ident) and ident in self.funcs \
                            and ident not in seen:
                        queue.append((ident, {}))
        return seen, unresolved, capped, dispatch_hits


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--driver', required=True)
    ap.add_argument('--thunks', required=True)
    ap.add_argument('--imports', help='impfn1 imports.tsv for census context')
    ap.add_argument('--src', default=str(HERE))
    ap.add_argument('--out', required=True)
    a = ap.parse_args(argv)

    from nt_import_census64 import (split_switch, read_thunks, gate_for,
                                    msvcp_export_indices, redist_thunks,
                                    bank_ranges, stop_symbols, CALL_RE, KEYWORDS)
    driver_text = Path(a.driver).read_text()
    prelude, bodies, default = split_switch(driver_text)
    thunks = read_thunks(a.thunks)
    symbols = stop_symbols(driver_text)
    mp_idx = msvcp_export_indices()
    redist = redist_thunks(driver_text)
    ranges = bank_ranges()

    census = {}
    if a.imports:
        with open(a.imports) as f:
            head = f.readline().rstrip('\n').split('\t')
            for line in f:
                row = dict(zip(head, line.rstrip('\n').split('\t')))
                census[int(row['thunk'], 16)] = row

    units = load_units(a.driver, a.src)
    index = Index(units)

    # gate provider entry functions (from the anchors in the prelude)
    gate_roots = {
        'audio': ['child_audio_call'], 'dxgi': ['child_dxgi_call'],
        'input': ['child_input_call'], 'uncaught_exception': ['child_uncaught_exception'],
        'msvcp': ['child_msvcp_call', 'child_msvcp_route_cold64'],
        'd3d11': ['child_d3d11_call'], 'redist': ['child_redist_jump'],
        'perf': ['child_perf'], 'istream': ['child_istream_call'],
        'wic': ['child_wic_call64'], 'postswap': ['se_postswap_try64'],
    }

    all_addrs = sorted(set(thunks) | {x for x in bodies if 0x7000000000 <= x < 0x700b000000})
    rows = []
    for addr in all_addrs:
        info = thunks.get(addr, {'dll': '-', 'name': symbols.get(addr, '?'), 'iat': 0})
        name = info['name']
        gate = gate_for(addr, mp_idx, redist, ranges)
        cen = census.get(addr, {})
        roots, route, root_consts = [], 'switch', {'target': addr, 'thunk': addr}
        if gate is not None:
            route = 'gate:' + gate
            roots = list(gate_roots[gate])
        else:
            body = bodies.get(addr)
            if body is None:
                route = 'unrouted'
            else:
                roots = [x for x in CALL_RE.findall(body) if x not in KEYWORDS]
                # function-pointer arguments of the case-body call(s) name the
                # real import leaf (child_typed_crt helper protocol)
                for cname, argtext in parse_calls(body):
                    for arg in split_args(argtext):
                        ident = arg.strip().lstrip('&').strip()
                        if IDENT_RE.fullmatch(ident) and ident in index.funcs \
                                and ident not in roots:
                            roots.append(ident)
        funcs, unresolved, capped, dispatch_hits = index.closure(roots, root_consts)
        shared, local_statics, hosts, turns, callbacks, raising = [], set(), [], set(), set(), []
        guest_write = guest_ptr = guest_read = False
        func_files = {fn: d[0]['file'] for fn, d in index.funcs.items()}
        for fname, body in funcs.items():
            ft = features(body)
            for gname in sorted(_idents_cached(body) & index.global_names):
                tag = '%s@%s' % (gname, func_files.get(fname, '?'))
                if gname in index.tls_names:
                    tag += '(tls)'
                if tag not in shared:
                    shared.append(tag)
            local_statics.update('%s:%s' % (fname, s) for s in ft['local_statics'])
            for tok, cat in ft['host']:
                tag = '%s/%s' % (tok, cat)
                if tag not in hosts:
                    hosts.append(tag)
            turns.update(ft['turn'])
            callbacks.update(ft['callback'])
            raising += [t for t in ft['raising'] if t not in raising]
            guest_write = guest_write or ft['guest_write']
            guest_ptr = guest_ptr or ft['guest_ptr']
            guest_read = guest_read or ft['guest_read']
        # driver wrapper globals referenced directly in the case body text
        case_globals = []
        if route == 'switch' and addr in bodies:
            b = bodies[addr]
            for gname in index.globals:
                if gname not in C_KEYWORDS and len(gname) >= 3 and \
                        re.search(r'\b' + re.escape(gname) + r'\b', b):
                    case_globals.append(gname)
        for g in case_globals:
            tag = '%s@driver(case)' % g
            if tag not in shared:
                shared.append(tag)
        rows.append({
            'thunk': '0x%x' % addr, 'name': name, 'dll': info['dll'],
            'route': route,
            'census_class': cen.get('class', '-'), 'family': cen.get('family', '-'),
            'nt_direct': cen.get('nt_direct', '-'),
            'roots': ';'.join(roots[:6]),
            'nfuncs': len(funcs), 'capped': int(capped),
            'funcs': ';'.join(list(funcs)[:24]),
            'shared_state': ';'.join(shared[:24]),
            'local_statics': ';'.join(sorted(local_statics)[:16]),
            'host_calls': ';'.join(hosts[:24]),
            'turn_tokens': ';'.join(sorted(turns)),
            'callback_tokens': ';'.join(sorted(callbacks | dispatch_hits)),
            'raising_tokens': ';'.join(raising[:8]),
            'guest_write': int(guest_write), 'guest_ptr': int(guest_ptr),
            'guest_read': int(guest_read),
            'unresolved': ';'.join(sorted(unresolved)[:10]),
        })

    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    cols = ['thunk', 'name', 'dll', 'route', 'census_class', 'family', 'nt_direct',
            'roots', 'nfuncs', 'capped', 'funcs', 'shared_state', 'local_statics',
            'host_calls', 'turn_tokens', 'callback_tokens', 'raising_tokens',
            'guest_write', 'guest_ptr', 'guest_read', 'unresolved']
    with (out / 'import_threads.tsv').open('w') as f:
        f.write('\t'.join(cols) + '\n')
        for r in rows:
            f.write('\t'.join(str(r[c]) for c in cols) + '\n')

    # shared-state reverse index (which imports touch which state)
    owners = {}
    for gname, defs in index.globals.items():
        owners[gname] = ['%s:%d' % (d['file'], d['line']) for d in defs]
    with (out / 'shared_state_index.tsv').open('w') as f:
        f.write('state\tdeclared_at\timports_touching\n')
        for r in rows:
            pass  # filled below in second pass for brevity of main table
        touched = {}
        for r in rows:
            for tag in r['shared_state'].split(';'):
                if tag:
                    touched.setdefault(tag.split('@')[0], set()).add(r['thunk'])
        for gname in sorted(touched):
            at = ';'.join(owners.get(gname, ['?']))
            f.write('%s\t%s\t%d\n' % (gname, at, len(touched[gname])))
    summary = {
        'driver': os.path.basename(a.driver),
        'rows': len(rows),
        'units': [u.label for u in units],
        'functions_indexed': len(index.funcs),
        'globals_indexed': len(index.globals),
        'gate_routed': sum(1 for r in rows if r['route'].startswith('gate:')),
        'unrouted': sum(1 for r in rows if r['route'] == 'unrouted'),
        'capped_closures': sum(1 for r in rows if r['capped']),
        'with_shared_state': sum(1 for r in rows if r['shared_state']),
        'with_local_statics': sum(1 for r in rows if r['local_statics']),
        'with_turn_tokens': sum(1 for r in rows if r['turn_tokens']),
        'with_callback_tokens': sum(1 for r in rows if r['callback_tokens']),
        'with_guest_write': sum(1 for r in rows if r['guest_write']),
    }
    (out / 'import_threads_summary.json').write_text(json.dumps(summary, indent=1) + '\n')
    print(json.dumps(summary, indent=1))
    return 0


if __name__ == '__main__':
    sys.exit(main())
