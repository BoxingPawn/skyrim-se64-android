"""Explicit, entry-scoped addresses of runtime TLS for private body bundles.

The captured runtime and canonical body hashes remain untouched. A derived
header specializes only the transitive TLS-using helper closure; ordinary
helpers, extension headers, exports and callback signatures retain their ABI.
Pointers, never TLS values, are cached: nested bodies/observers can change the
live cells without invalidating an outer body's context. No static TLS model,
thread-pointer offset, host-thread migration assumption, or SeCpu field added.
"""
from __future__ import annotations
from dataclasses import dataclass
import re


# Match C tokens without rewriting comments, strings or preprocessor text.
TOKEN = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[A-Za-z_]\w*|[^\w\s]', re.S)
FUNCTION = re.compile(r'(?m)^(?:static\b[^;{}]*?|SE_MEMORY_INLINE64\b[^;{}]*?)\b(se_\w+)\s*\(([^;{}]*?)\)\s*\{')
CELLS = {'se_shadow_active64': 'shadow', 'se_region_hint': 'hint',
         'se_region_index64': 'index', 'se_direct_tail_active64': 'tail',
         'se_mem_epoch64': 'epoch'}
PREFIX = 'se_cached_tls_'
LOCAL = 'se_body_tls_local64'
# Deliberately exclude the region scan: inlining it at every access grows cold
# code. These small helpers remove intermediate calls at the same live policy
# checks and callback points, including nested observers and TLS replacement.
INLINE_OBSERVERS = {'se_shadow_platform64', 'se_memory_observe64',
                    'se_instruction_observe64'}
# Opt-in (--inline-hot): the small scalar/vector guest memory helpers are
# emitted as always_inline in the derived header, so a body DSO built with an
# uniform -fno-inline-functions profile still inlines these per-access
# entries. The deliberately outlined region scan (se_ptr_slow64) and every
# other helper keep unchanged declarations; only the declaration prefix of
# these names differs from the default derivation.
INLINE_HOT = frozenset({'se_load', 'se_store', 'se_vload', 'se_vstore',
                        'se_scalar_ptr64'})
INLINE_HOT_PREFIX64 = 'static inline __attribute__((always_inline))'

# CODEGEN13 (--ptr-flat). The shipped se_ptr front end re-validates the last-hit
# region against the LIVE descriptor on every access (4 compares over two cache
# lines of SeRegion) and then runs the observer chain; a miss falls into the
# outlined scan. The opt-in flat profile instead keeps a small per-thread,
# per-translation-unit table of DERIVED translation windows
# {base, span, wspan, delta, regions, epoch} and checks it with one range test
# plus one token compare:
#   off = addr - base;  off < (write?wspan:span)  =>  host pointer = addr + delta
# span is size-15 for size>=16 and the front end requires n<=16, so off<span
# implies off+n<=size: the whole access stays inside the region. `regions` pins the
# table identity (a replaced SeCpu.regions array must not be served) and `epoch`
# is the process memory-map epoch (region_epoch64.h) that the owner bumps on
# every mutation of the region table or of the observer/trace arming. A window
# is filled only after the unchanged exact lookup succeeded AND no observer or
# trace is armed, so a validated window proves (a) the same mapping and (b) no
# observer to call: the epoch bump on arming is what keeps the observer exact.
# Anything else (ineligible window, stale epoch, other table, gate/shared count,
# n>16, miss) runs the unchanged outlined path. Default output is unchanged.
PTR_FLAT_PRELUDE = '''#define SE64_PTR_FLAT64 1
#ifndef SE64_PTR_FLAT_SLOTS64
#define SE64_PTR_FLAT_SLOTS64 64
#endif
#ifndef SE_PTR_FLAT_HIT64
#define SE_PTR_FLAT_HIT64() ((void)0)   /* contract hook: counts proven flat hits */
#endif
typedef struct { uint64_t base, span, wspan, delta; const void *regions; uint64_t epoch; } SePtrFlat64;
/* ONE table per host thread and module (weak definition merged across the
 * bundle's translation units), not one per TU: the capture stores its base
 * address, so an access costs a load, not a TLS resolution. */
__attribute__((weak,visibility("default"))) __thread SePtrFlat64 se_ptr_flat_local64[SE64_PTR_FLAT_SLOTS64];'''.split('\n')
# The fill runs only after the unchanged lookup succeeded and only while no
# observer/trace is armed; it re-validates the hint region against the live
# descriptor before publishing, and stores the epoch that was read BEFORE the
# lookup (a concurrent map change therefore leaves the window stale, never
# fresh). Out of line: the front end stays small.
PTR_FLAT_FILL = '''static __attribute__((noinline)) void se_ptr_flat_fill64(SeCpu *c, uint64_t e, uint64_t addr, size_t n, uint8_t *p) {
    (void)n;
    SeShadowPlatform64 *s = se_shadow_platform64(c);
    if (s && (s->observer || s->trace)) return;
    size_t i = se_region_hint;
    if (i >= c->region_count) return;
    const SeRegion *r = &c->regions[i];
    if (r->size < 16) return;
    if (p != r->data + (addr - r->base)) return;
    uint64_t span = r->size - 15;   /* off<span => off+n<=size for every n<=16 */
    SePtrFlat64 *w = &se_ptr_flat_local64[(unsigned)((addr >> 12) & (SE64_PTR_FLAT_SLOTS64 - 1))];
    w->delta = (uint64_t)(uintptr_t)r->data - r->base;
    w->base = r->base; w->span = span; w->wspan = r->writable ? span : 0;
    w->regions = (const void *)c->regions; w->epoch = e;
}'''
# Replaces the shipped last-region front end. Same call contract, same faults,
# same observer events; only the proven window hit is cheaper.
PTR_FLAT_FRONT = '''static inline __attribute__((always_inline)) uint8_t *se_ptr(SeCpu *c, uint64_t addr, size_t n, int write) {
    if (__builtin_expect(!c->region_gate && !c->region_count_shared && n <= 16, 1)) {
        SePtrFlat64 *w = &se_ptr_flat_local64[(unsigned)((addr >> 12) & (SE64_PTR_FLAT_SLOTS64 - 1))];
        uint64_t off = addr - w->base;
        if (__builtin_expect(off < (write ? w->wspan : w->span), 1) &&
            __builtin_expect(w->epoch == __atomic_load_n(&se_mem_epoch64, __ATOMIC_ACQUIRE) &&
                             w->regions == (const void *)c->regions, 1)) {
            SE_PTR_FLAT_HIT64();
            return (uint8_t *)(uintptr_t)(addr + w->delta);
        }
    }
    {
        uint64_t e = __atomic_load_n(&se_mem_epoch64, __ATOMIC_ACQUIRE);
        uint8_t *p = se_ptr_slow64(c, addr, n, write);
        if (__builtin_expect(p && n <= 16 && !c->region_gate && !c->region_count_shared, 1))
            se_ptr_flat_fill64(c, e, addr, n, p);
        return p;
    }
}'''
PTR_FLAT_NAMES = ('se_ptr_flat_fill64',)


def ptr_flat_helpers64(helpers):
    """Replace the shipped last-region front end with the derived-window one."""
    out = []
    front = False
    for h in helpers:
        if h.name == 'se_ptr':
            fast = any(b and '#ifdef SE64_FAST_REGION_HIT64' in b[0] for b in h.guards)
            if fast:
                if front:
                    raise ValueError('duplicate se_ptr fast front; review --ptr-flat')
                out.append(Helper('se_ptr_flat_fill64', PTR_FLAT_FILL, []))
                out.append(Helper('se_ptr', PTR_FLAT_FRONT, []))
                front = True
            else:
                # the '#ifndef SE64_FAST_REGION_HIT64' alias is superseded
                if not any(b and '#ifndef SE64_FAST_REGION_HIT64' in b[0] for b in h.guards):
                    raise ValueError('unexpected se_ptr variant; review --ptr-flat')
            continue
        out.append(h)
    if not front:
        raise ValueError('captured se_ptr fast front missing; review --ptr-flat')
    return out


def code_tokens(source):
    return [m for m in TOKEN.finditer(source)
            if not m.group().startswith(('/*', '//', '"', "'"))]


def replace_tokens(source, replacements):
    return TOKEN.sub(lambda m: replacements.get(m.group(), m.group()), source)


def apply_edits(source, edits):
    pieces=[];cursor=0
    for lo,hi,value in sorted(edits):
        if lo<cursor:raise ValueError('overlapping cached-TLS edits')
        pieces.extend((source[cursor:lo],value));cursor=hi
    pieces.append(source[cursor:])
    return ''.join(pieces)


def closing_brace(source, opening):
    depth = 0
    for m in code_tokens(source[opening:]):
        if m.group() == '{': depth += 1
        if m.group() == '}':
            depth -= 1
            if not depth: return opening + m.end()
    raise ValueError('unterminated C helper')


def guards_at(source, position):
    stack = []
    for line in source[:position].splitlines():
        if re.match(r'^\s*#\s*(if|ifdef|ifndef)\b', line): stack.append([line])
        elif re.match(r'^\s*#\s*(else|elif)\b', line):
            if not stack: raise ValueError('unbalanced preprocessor branch')
            stack[-1].append(line)
        elif re.match(r'^\s*#\s*endif\b', line):
            if not stack: raise ValueError('unbalanced preprocessor endif')
            stack.pop()
    # runtime's include guard is already satisfied by the captured include.
    return [branch for branch in stack if branch[0] != '#ifndef SE64_RUNTIME_H']


@dataclass
class Helper:
    name: str
    source: str
    guards: list


# CODEGEN12 (--vector-wide). The captured se_vload/se_vstore perform one ordered
# (seq_cst on ARM64: LDARB/STLRB) access PER BYTE. For a naturally 8-byte aligned
# 16-, 8- or 4-byte guest vector access the derived helper uses two/one/one aligned
# ordered 64/32-bit accesses of the SAME ordering instead. Refinement argument: the
# byte sequence in guest order is replaced by 8-byte single-copy-atomic pieces in the
# same order with the same acquire/release strength, so every outcome of the wide
# form is an outcome of the byte form (tearing granularity 1 B -> 8 B). Anything not
# provably aligned (guest address AND host pointer) keeps the verbatim byte loop, and
# the region lookup / fault behaviour (se_ptr on the full n bytes first) is unchanged.
# Verbatim byte-ordered fallback, out of line (cold) so the inline wide path stays small.
# Emitted once per translation unit by whichever derived header comes first.
VECTOR_WIDE_PRELUDE = '''#ifndef SE64_VECTOR_WIDE_FALLBACK64
#define SE64_VECTOR_WIDE_FALLBACK64
static __attribute__((noinline,cold)) void se_vec_load_bytes64(const uint8_t *p,uint8_t *v,unsigned n){
    for(unsigned i=0;i<n;++i)v[i]=__atomic_load_n(p+i,SE_GUEST_LOAD_ORDER);
}
static __attribute__((noinline,cold)) void se_vec_store_bytes64(uint8_t *p,const uint8_t *v,unsigned n){
    for(unsigned i=0;i<n;++i)__atomic_store_n(p+i,v[i],SE_GUEST_STORE_ORDER);
}
#endif'''.split('\n')
VECTOR_WIDE_LOAD_OLD = 'if(p)for(unsigned i=0;i<n;++i)v[i]=__atomic_load_n(p+i,SE_GUEST_LOAD_ORDER);'
VECTOR_WIDE_LOAD_NEW = (
    'if(p){\n'
    '        if(n==16&&!(a&7)&&!((uintptr_t)p&7)){uint64_t lo=__atomic_load_n((const uint64_t *)(const void *)p,SE_GUEST_LOAD_ORDER);'
    'uint64_t hi=__atomic_load_n((const uint64_t *)(const void *)(p+8),SE_GUEST_LOAD_ORDER);memcpy(v,&lo,8);memcpy(v+8,&hi,8);}\n'
    '        else if(n==8&&!(a&7)&&!((uintptr_t)p&7)){uint64_t x=__atomic_load_n((const uint64_t *)(const void *)p,SE_GUEST_LOAD_ORDER);memcpy(v,&x,8);}\n'
    '        else if(n==4&&!(a&3)&&!((uintptr_t)p&3)){uint32_t x=__atomic_load_n((const uint32_t *)(const void *)p,SE_GUEST_LOAD_ORDER);memcpy(v,&x,4);}\n'
    '        else se_vec_load_bytes64(p,v,n);\n'
    '    }')
VECTOR_WIDE_STORE_OLD = 'if(p)for(unsigned i=0;i<n;++i)__atomic_store_n(p+i,v[i],SE_GUEST_STORE_ORDER);'
VECTOR_WIDE_STORE_NEW = (
    'if(p){\n'
    '        if(n==16&&!(a&7)&&!((uintptr_t)p&7)){uint64_t lo,hi;memcpy(&lo,v,8);memcpy(&hi,v+8,8);'
    '__atomic_store_n((uint64_t *)(void *)p,lo,SE_GUEST_STORE_ORDER);__atomic_store_n((uint64_t *)(void *)(p+8),hi,SE_GUEST_STORE_ORDER);}\n'
    '        else if(n==8&&!(a&7)&&!((uintptr_t)p&7)){uint64_t x;memcpy(&x,v,8);__atomic_store_n((uint64_t *)(void *)p,x,SE_GUEST_STORE_ORDER);}\n'
    '        else if(n==4&&!(a&3)&&!((uintptr_t)p&3)){uint32_t x;memcpy(&x,v,4);__atomic_store_n((uint32_t *)(void *)p,x,SE_GUEST_STORE_ORDER);}\n'
    '        else se_vec_store_bytes64(p,v,n);\n'
    '    }')

def vector_wide_source64(name, source):
    old, new = (VECTOR_WIDE_LOAD_OLD, VECTOR_WIDE_LOAD_NEW) if name == 'se_vload' else (VECTOR_WIDE_STORE_OLD, VECTOR_WIDE_STORE_NEW)
    if source.count(old) != 1:
        raise ValueError('captured %s byte loop changed; review --vector-wide' % name)
    return source.replace(old, new)


def runtime_helpers(runtime, scalar=None, vector_wide=False, inline_hot=False, ptr_flat=False):
    # This one historical definition has two conditional opening signatures
    # and a common body. Normalize it into a slow helper plus a default alias
    # before parsing; its fast variant and original slow implementation remain.
    old = ('#ifdef SE64_FAST_REGION_HIT64\n'
           'static __attribute__((noinline)) uint8_t *se_ptr_slow64(SeCpu *c, uint64_t addr, size_t n, int write) {\n'
           '#else\n'
           'SE_MEMORY_INLINE64 uint8_t *se_ptr(SeCpu *c, uint64_t addr, size_t n, int write) {\n'
           '#endif')
    if runtime.count(old) != 1:
        raise ValueError('captured runtime pointer signatures changed; review TLS specialization')
    source = runtime.replace(old, 'SE_MEMORY_INLINE64 uint8_t *se_ptr_slow64(SeCpu *c, uint64_t addr, size_t n, int write) {')
    marker = 'SE_MEMORY_INLINE64 uint64_t se_load('
    if source.count(marker) != 1: raise ValueError('runtime load anchor')
    source = source.replace(marker,
        '#ifndef SE64_FAST_REGION_HIT64\n'
        'SE_MEMORY_INLINE64 uint8_t *se_ptr(SeCpu *c,uint64_t addr,size_t n,int write){return se_ptr_slow64(c,addr,n,write);}\n'
        '#endif\n' + marker)
    helpers = []
    for m in FUNCTION.finditer(source):
        end = closing_brace(source, m.end()-1)
        helpers.append(Helper(m[1], source[m.start():end], guards_at(source,m.start())))
    if scalar is not None:
        alias='#define se_scalar_ptr64 se_ptr'
        if scalar.count(alias)!=1:raise ValueError('scalar TLS pointer alias drift')
        scalar=scalar.replace(alias,'static inline uint8_t *se_scalar_ptr64(SeCpu*c,uint64_t address,size_t n,int write){return se_ptr(c,address,n,write);}')
        for m in FUNCTION.finditer(scalar):
            end=closing_brace(scalar,m.end()-1)
            guards=[branch for branch in guards_at(scalar,m.start()) if branch[0]!='#ifndef SE64_SCALAR_MEMORY64_H']
            helpers.append(Helper(m[1],scalar[m.start():end],[['#ifdef SE64_SCALAR_MEMORY64_H']]+guards))
    selected = set(CELLS)
    while True:
        found = {h.name for h in helpers if any(m.group() in selected for m in code_tokens(h.source[h.source.index('{'):]))}
        if found <= selected: break
        selected |= found
    selected -= CELLS.keys()
    if not {'se_ptr','se_load','se_store','se_shadow_platform64','se_tail_entry'} <= selected:
        raise ValueError('runtime TLS helper closure incomplete')
    chosen = [h for h in helpers if h.name in selected]
    if vector_wide:
        chosen = [Helper(h.name, vector_wide_source64(h.name, h.source), h.guards) if h.name in ('se_vload','se_vstore') else h for h in chosen]
    if ptr_flat:
        chosen = ptr_flat_helpers64(chosen)
        selected = (selected - {'se_ptr'}) | {'se_ptr', 'se_ptr_flat_fill64'}
    return chosen, selected



def region_lookup_source64(source):
    """Opt-in derived lookup only; captured runtime and ABI stay unchanged."""
    old = """        unsigned k=(unsigned)(((addr>>12)*UINT64_C(0x9e3779b97f4a7c15))>>56);
        size_t i=m->index[k];"""
    new = """#ifdef SE64_REGION_LOOKUP64
        size_t i=se_region_lookup_probe64(m,c,addr,n,write,count);
#else
""" + old + "\n#endif"
    if source.count(old)!=1:raise ValueError('region lookup probe anchor')
    source=source.replace(old,new)
    old="""if(cached){SeRegionIndex64*m=se_region_index64;m->index[(unsigned)(((addr>>12)*UINT64_C(0x9e3779b97f4a7c15))>>56)]=i;}"""
    new="""if(cached){SeRegionIndex64*m=se_region_index64;
#ifdef SE64_REGION_LOOKUP64
                    se_region_lookup_record64(m,addr,i);
#else
                    m->index[(unsigned)(((addr>>12)*UINT64_C(0x9e3779b97f4a7c15))>>56)]=i;
#endif
                }"""
    if source.count(old)!=1:raise ValueError('region lookup record anchor')
    return source.replace(old,new)

def cached_tls_header64(runtime, scalar=None, opaque_addresses=False, memoize_addresses=False, vector_wide=False, inline_hot=False, ptr_flat=False):
    helpers, names = runtime_helpers(runtime,scalar,vector_wide=vector_wide,inline_hot=inline_hot,ptr_flat=ptr_flat)
    text = ['/* Derived from the captured runtime by cached_tls64.py; do not edit. */',
            '#ifndef SE64_CACHED_TLS_HELPERS64_H', '#define SE64_CACHED_TLS_HELPERS64_H',
            '#include "runtime.h"',
            'typedef struct { SeShadowPlatform64 **shadow; size_t *hint;',
            '#ifdef SE64_REGION_INDEX', 'SeRegionIndex64 **index;', '#endif',
            '#ifdef SE64_TAIL_TRAMPOLINE', 'int *tail;', '#endif', '} SeBodyTls64;',
            'static inline __attribute__((always_inline)) SeBodyTls64 se_body_tls_capture64(void){',
            'SeBodyTls64 t={.shadow=&se_shadow_active64,.hint=&se_region_hint,',
            '#ifdef SE64_REGION_INDEX', '.index=&se_region_index64,', '#endif',
            '#ifdef SE64_TAIL_TRAMPOLINE', '.tail=&se_direct_tail_active64,', '#endif', '};return t;}',
            '#if defined(__x86_64__)', '#define SE_GUEST_LOAD_ORDER __ATOMIC_RELAXED',
            '#define SE_GUEST_STORE_ORDER __ATOMIC_RELAXED',
            '#elif defined(__aarch64__) && defined(SE64_TSO_RCPC64)',
            '#define SE_GUEST_LOAD_ORDER __ATOMIC_ACQUIRE',
            '#define SE_GUEST_STORE_ORDER __ATOMIC_RELEASE', '#else',
            '#define SE_GUEST_LOAD_ORDER __ATOMIC_SEQ_CST', '#define SE_GUEST_STORE_ORDER __ATOMIC_SEQ_CST', '#endif']
    if ptr_flat:
        # The opt-in profile adds two address cells to the per-TU capture and the
        # derived-window table itself; the default derivation stays byte-identical.
        at = text.index('#include "runtime.h"') + 1
        text[at:at] = ['#include "region_epoch64.h"'] + PTR_FLAT_PRELUDE
        text[text.index('} SeBodyTls64;')] = 'SePtrFlat64 *flat; uint64_t *epoch;\n} SeBodyTls64;'
        text[text.index('};return t;}')] = '.flat=se_ptr_flat_local64,.epoch=&se_mem_epoch64,};return t;}'
    if vector_wide:
        text += VECTOR_WIDE_PRELUDE
    if memoize_addresses:
        # A TU owns its shadow/hint cells; a shared module-wide cache would
        # silently select a different TU's cells. Keep one native-thread/TU
        # memo, containing addresses only. ELF symbol bindings and the cells'
        # addresses remain fixed for this loaded module's lifetime. Returning
        # a value avoids giving the compiler a TLS-context pointer to resolve
        # again inside every inlined access.
        capture_start = text.index('static inline __attribute__((always_inline)) SeBodyTls64 se_body_tls_capture64(void){')
        capture_end = text.index('#if defined(__x86_64__)')
        capture = '\n'.join(text[capture_start:capture_end])
        capture = capture.replace('SeBodyTls64 t={',
            'static __thread SeBodyTls64 memo;\n'
            'SeBodyTls64 t;\nif(memo.shadow)t=memo;else{\nSeBodyTls64 fresh={',1)
        if capture.count('};return t;}') != 1:
            raise ValueError('TLS capture return changed; review memoized addresses')
        capture = capture.replace('};return t;}', '};memo=fresh;t=fresh;}\nreturn t;}')
        text = text[:capture_start] + capture.split('\n') + text[capture_end:]
    if opaque_addresses:
        # An inline capture alone does not force address reuse: GCC can fold
        # *t.shadow back to the named TLS cell, resolving it again after each
        # callback. Opaque register operands retain the SAME address bits but
        # hide that provenance. No memory clobber, fence, TLS model, cell value
        # snapshot, or emitted instruction is introduced. Keep a value context:
        # a pointer to a TLS context can itself be rematerialized per access.
        end = text.index('#if defined(__x86_64__)')
        anchor = 'return t;}'
        joined = '\n'.join(text[:end])
        if joined.count(anchor) != 1:
            raise ValueError('TLS capture anchor changed; review opaque addresses')
        # Separate nonvolatile statements allow unused context fields and
        # their TLS resolutions to disappear. A combined operand list keeps
        # all input addresses alive when even one output is needed.
        barrier = ('\n__asm__("" : "+r"(t.shadow));\n'
                   '__asm__("" : "+r"(t.hint));\n'
                   '#ifdef SE64_REGION_INDEX\n__asm__("" : "+r"(t.index));\n#endif\n'
                   '#ifdef SE64_TAIL_TRAMPOLINE\n__asm__("" : "+r"(t.tail));\n#endif\n'
                   + ('__asm__("" : "+r"(t.flat));\n__asm__("" : "+r"(t.epoch));\n' if ptr_flat else '')
                   + 'return t;}')
        text = joined.replace(anchor, barrier).split('\n') + text[end:]
    text += ['#ifdef SE64_CACHED_TLS_INLINE_OBSERVERS64',
             '#define SE_CACHED_TLS_OBSERVER_INLINE64 static inline __attribute__((always_inline))',
             '#else', '#define SE_CACHED_TLS_OBSERVER_INLINE64 SE_MEMORY_INLINE64', '#endif']
    text += ['#ifdef SE64_REGION_LOOKUP64',
             '#ifndef SE64_REGION_INDEX', '#error "SE64_REGION_LOOKUP64 requires SE64_REGION_INDEX"', '#endif',
             '#include "region_lookup64.h"', '#endif']
    for h in helpers:
        source = h.source
        if h.name == 'se_ptr_slow64':
            source = region_lookup_source64(source)
        transformed = replace_tokens(source, {cell: '(*se_tls->'+field+')' for cell,field in CELLS.items()})
        # The derived-window table is an ARRAY cell: the capture stores its base
        # address, so the helper uses the pointer itself (no value dereference).
        if ptr_flat:
            transformed = replace_tokens(transformed, {'se_ptr_flat_local64': 'se_tls->flat'})
        # Exact identifiers, including the definition, get a private name.
        transformed = replace_tokens(transformed, {name:PREFIX+name for name in names})
        # Add an argument at calls and a typed parameter at the definition.
        matches = code_tokens(transformed)
        edits=[]
        first=True
        for i,m in enumerate(matches[:-1]):
            if m.group() not in {PREFIX+n for n in names} or matches[i+1].group()!='(': continue
            at=matches[i+1].end()
            end=matches[i+2].group()
            if first:
                if m.group()!=PREFIX+h.name: raise ValueError('helper definition anchor')
                value='SeBodyTls64 *se_tls' + (', ' if end not in (')','void') else '')
                if end=='void':
                    edits.append((matches[i+2].start(),matches[i+2].end(),''))
                first=False
            else: value='se_tls' + (', ' if end!=')' else '')
            edits.append((at,at,value))
        transformed=apply_edits(transformed,edits)
        if h.name in INLINE_OBSERVERS:
            if not transformed.startswith('SE_MEMORY_INLINE64 '):
                raise ValueError('observer helper declaration changed; review inline profile')
            transformed = transformed.replace('SE_MEMORY_INLINE64 ', 'SE_CACHED_TLS_OBSERVER_INLINE64 ', 1)
        if inline_hot and h.name in INLINE_HOT:
            if transformed.startswith('SE_MEMORY_INLINE64 '):
                transformed = transformed.replace('SE_MEMORY_INLINE64 ', INLINE_HOT_PREFIX64 + ' ', 1)
            elif transformed.startswith(INLINE_HOT_PREFIX64 + ' '):
                pass  # guarded variant already carries the attribute
            elif transformed.startswith('static inline '):
                transformed = transformed.replace('static inline ',
                                                  INLINE_HOT_PREFIX64 + ' ', 1)
            else:
                raise ValueError('hot inline declaration of %s changed; review inline profile' % h.name)
        for branch in h.guards:text.extend(branch)
        text.append(transformed)
        text.extend('#endif' for _ in h.guards)
    text += ['#undef SE_CACHED_TLS_OBSERVER_INLINE64',
             '#undef SE_GUEST_LOAD_ORDER','#undef SE_GUEST_STORE_ORDER','#endif','']
    return '\n'.join(text), sorted(names)


def configure_cached_tls_module64(module, names, enabled=True, require_abi_include=True):
    """Reversible derived-source pass; canonical hashes and public ABI stay fixed."""
    capture = ('\nSeBodyTls64 '+LOCAL+' = se_body_tls_capture64();\n')
    canonical = module.replace('#include "cached_tls_helpers64.h"\n','').replace(capture,'')
    # Reverse only calls emitted by this pass. No arbitrary C text rewrite.
    for name in names:
        canonical = canonical.replace(PREFIX+name+'(&'+LOCAL+', ',name+'(')
        canonical = canonical.replace(PREFIX+name+'(&'+LOCAL+')',name+'()')
    if not enabled:return canonical,0
    if LOCAL in canonical:raise ValueError('body TLS local name collision')
    tokens=code_tokens(canonical);edits=[];sites=0;scopes=[]
    # Generated body functions use a simple top-level definition, never nested
    # functions. Track braces so local initializers and nested blocks are safe.
    depth=0;opening=None;has_tls=False
    for i,m in enumerate(tokens):
        word=m.group()
        if word=='{':
            if depth==0:opening=m.end();has_tls=False
            depth+=1
        elif word=='}':
            depth-=1
            if depth==0 and has_tls:scopes.append(opening)
            if depth<0:raise ValueError('body braces')
        elif word in names and i+1<len(tokens) and tokens[i+1].group()=='(' and depth:
            at=tokens[i+1].end();empty=tokens[i+2].group()==')'
            edits.extend([(m.start(),m.end(),PREFIX+word),(at,at,'&'+LOCAL+('' if empty else ', '))])
            has_tls=True;sites+=1
    if depth:raise ValueError('body braces')
    for at in scopes:edits.append((at,at,capture))
    canonical=apply_edits(canonical,edits)
    if sites:
        marker='#include "body_abi64.h"\n'
        # Body bundles carry the ABI include; the lifted redist closure
        # (reverb_tls64.py) is a plain runtime.h translation unit.
        if require_abi_include and canonical.count(marker)!=1:raise ValueError('cached TLS body ABI include')
        # Extension helpers (notably optional scalar memory) must be declared
        # before their derived TLS specializations. Generated modules put all
        # includes before functions; append after their last include.
        includes=list(re.finditer(r'(?m)^#include [^\n]*\n',canonical))
        at=includes[-1].end()
        canonical=canonical[:at]+'#include "cached_tls_helpers64.h"\n'+canonical[at:]
    return canonical,sites


if __name__=='__main__':
    import sys
    from pathlib import Path
    output=Path(sys.argv[1]);output.parent.mkdir(parents=True,exist_ok=True)
    header,names=cached_tls_header64(Path(__file__).with_name('runtime.h').read_text(),ptr_flat='--ptr-flat' in sys.argv[2:])
    output.write_text(header)
    print('cached TLS helpers',len(names),output)
