"""Opt-in thread-private STACK access relaxation for lifted guest bodies.

WHY
---
The lifted guest executes x86-64 code, i.e. x86-TSO.  On AArch64 the runtime
maps an ordinary guest load to an ordered load (LDAR, or LDAPR with
-DSE64_TSO_RCPC64) and an ordinary guest store to STLR.  That is correct for
*shared* memory, but a guest access whose address is a function of the current
thread's own RSP can only ever be observed by that same thread, and a
single-threaded access needs no ordering at all.  For those accesses the
ordered access can be replaced by a plain LDR/STR (__ATOMIC_RELAXED), which is
one instruction shorter and, on the intended cores, cheaper.

THE ORDERING ARGUMENT (why private=plain is still TSO)
------------------------------------------------------
Claim: if every access that *can* be observed by another thread keeps
acquire/release ordering, then relaxing the accesses that cannot be observed
is unobservable.

Write down the six orderings x86-TSO requires between a program-order pair of
memory operations, and check each against an AArch64 mapping where shared
accesses are LDAR/STLR (or LDAPR/STLR) and private accesses are plain.

  shared store -> shared store   STLR is a release store: it orders ALL prior
                                 memory accesses, so the first store is visible
                                 before the second.                       OK
  shared load  -> shared load    LDAR is an acquire load: it orders ALL
                                 following memory accesses.               OK
  shared load  -> shared store   same LDAR rule (following store ordered). OK
  shared store -> shared load    x86-TSO allows this pair to be reordered
                                 (store buffer). ARM/STLR does not order a
                                 later load, so the hardware also allows it. OK
  private store -> shared store  STLR orders all prior accesses, including
                                 the plain store.                          OK
  shared load -> private load    LDAR orders all following accesses,
                                 including the plain load.                 OK
  private load -> shared store   x86 requires load->store order; STLR orders
                                 all prior accesses.                       OK
  shared store -> private load   x86 allows reorder; STLR does not order a
                                 later load.                               OK
  private store -> private load  x86 requires store->load order!  Here the
                                 plain store/load pair is unordered.  See the
                                 scope limit below.
  private <-> private (same loc) AArch64 guarantees single-copy atomicity and
                                 coherence per location for normal memory, so
                                 the value observed is always one of the
                                 coherent values.  Same as x86.            OK

The last two lines are the honest scope limit: two *private* accesses in
program order are not ordered against each other.  That is unobservable
unless another thread observes this thread's stack, which requires the
address to escape -- and the escape itself is a shared (ordered) access.  The
residual hole is a data race in which another thread observes TWO slots of
this thread's stack and requires x86's store->store order between them.  Such
a program has a data race on this thread's stack frame; it is out of the
declared profile.  Every correctly synchronised program (Win32/C++ memory
model, i.e. data-race-free) is covered exactly.

CLASSIFICATION (what this module proves, per body)
--------------------------------------------------
An access is relaxed only if ALL of the following hold for the body that
contains it (bodies are whole functions; see body_bundle64.py):

  C1  The address expression is exactly `c->r[4]` or
      `(UINT64_C(<disp>)+(se_reg(c,4,64,0)*1))` -- i.e. base = RSP, no index,
      no scale, no segment, no 32-bit address wrap.  RSP always points into
      the current guest thread's own stack, so [RSP+disp] is stack memory.
      RBP is deliberately NOT used: `[RBP+disp]` is only stack memory if RBP
      still holds an RSP-derived frame pointer, which needs a dataflow proof
      this module does not do.
  C2  RSP discipline: every write to RSP in the body is RSP-derived (the
      push/pop `c->r[4]+=/-=`, or `se_put(c,4,64,0,V)` with V containing an
      RSP term).  A body that pivots RSP to a non-stack value keeps the
      ordered mapping.
  C3  No frame escape: no RSP value is used anywhere in the body except as
      (a) the base of one of the memory accesses above, or (b) the operand of
      a write to RSP itself.  Forming an RSP-derived pointer (mov r, rsp,
      lea r, [rsp+d], push rsp, xchg with rsp, storing rsp to memory, passing
      rsp to a helper) disqualifies the whole body.  Without a pointer to the
      frame no other guest thread can name a slot of it, which is what makes
      the residual data-race hole above unreachable for this body.

Out of scope (documented, not claimed): a guest that obtains another thread's
RSP through GetThreadContext / thread suspension / an unwinder and then reads
or writes that thread's live frame; a guest that pivots RSP onto another
thread's stack; host observers that read guest stack memory from a different
host thread.  None of these are implemented in this runtime.

WHAT IS EMITTED
---------------
Only the *ordering* of the final data access changes.  The region lookup,
bounds/permission checks, fault behaviour, observers, `se_ptr` validation and
the out-of-line exact/miss paths are the unchanged ordered helpers.  The
relaxed front end is a copy of the fast-window front end with
SE_GUEST_*_ORDER replaced by __ATOMIC_RELAXED; every miss still runs the
verbatim ordered path (stronger than needed, hence sound).

`--stack-private` is opt-in and reversible: with it off the generator output
is byte-identical (the pass is not invoked at all).
"""
from __future__ import annotations
import re

# Families whose *fast window hit* may be relaxed.  Atomics are excluded:
# LOCK-prefixed operations and xchg keep their seq_cst mapping.
REGION_FAMILY = ('se_region_site_se_load', 'se_region_site_se_store',
                 'se_region_site_se_vload', 'se_region_site_se_vstore')
PLAIN_FAMILY = {'se_load': 'se_private_load', 'se_store': 'se_private_store',
                'se_vload': 'se_private_vload', 'se_vstore': 'se_private_vstore'}
CACHED_FAMILY = {'se_cached_tls_se_load': 'se_cached_tls_se_private_load',
                 'se_cached_tls_se_store': 'se_cached_tls_se_private_store',
                 'se_cached_tls_se_vload': 'se_cached_tls_se_private_vload',
                 'se_cached_tls_se_vstore': 'se_cached_tls_se_private_vstore'}
# argument index of the guest address for each family
ADDR_ARG = {'se_region_site_se_load': 3, 'se_region_site_se_store': 3,
            'se_region_site_se_vload': 3, 'se_region_site_se_vstore': 3,
            'se_load': 1, 'se_store': 1, 'se_vload': 1, 'se_vstore': 1,
            'se_cached_tls_se_load': 2, 'se_cached_tls_se_store': 2,
            'se_cached_tls_se_vload': 2, 'se_cached_tls_se_vstore': 2}
ALL_FAMILY = tuple(ADDR_ARG)
CALL = re.compile(r'\b(' + '|'.join(sorted(ALL_FAMILY, key=len, reverse=True)) + r')\s*\(')
PUT = re.compile(r'\bse_put\s*\(')
# RSP forms accepted as a private base (C1).
RSP_ADDR_C = re.compile(r'^\(UINT64_C\(0x[0-9a-f]+\)\+\(se_reg\(c,4,64,0\)\*1\)\)$')
RSP_ADDR_RAW = 'c->r[4]'
# Any occurrence of a frame register (RSP only: RBP is not classified as a
# private base, but an RBP frame pointer that escapes still disqualifies a body
# because another thread could then name a slot of this frame).
RSP_TOKEN = re.compile(r'se_reg\(c,4,64,0\)|c->r\[4\]|se_reg\(c,4,32,0\)')
RBP_TOKEN = re.compile(r'se_reg\(c,5,64,0\)|se_reg\(c,5,32,0\)')
# push/pop: the lifter mutates RSP in place; that is a stack-derived write.
RSP_INPLACE = re.compile(r'c->r\[4\]\s*[-+]=|\+\+c->r\[4\]|--c->r\[4\]|c->r\[4\]\+\+|c->r\[4\]--')
# A body that establishes an RBP frame pointer from RSP makes RBP a second
# name for the frame; its value uses are then escapes too.
FRAME_POINTER = re.compile(r'se_put\(c,5,64,0,[^;]*se_reg\(c,4,64,0\)')


def _args(text, open_paren):
    """Split a call's argument list; return [(lo,hi)] absolute spans."""
    spans = []
    depth = 1
    lo = i = open_paren
    while i < len(text):
        ch = text[i]
        if ch in '([':
            depth += 1
        elif ch in ')]':
            depth -= 1
            if depth == 0:
                spans.append((lo, i))
                return spans, i
        elif ch == ',' and depth == 1:
            spans.append((lo, i))
            lo = i + 1
        i += 1
    raise ValueError('unterminated call')


def _calls(text):
    """Yield (name, name_span, arg_spans) for every memory helper call."""
    for m in CALL.finditer(text):
        arg_spans, _ = _args(text, m.end())
        yield m.group(1), m.span(1), arg_spans


def _frame_spans(text):
    """Spans of frame-register uses that are NOT escapes (C1 base, C2 write)."""
    ok = []
    for name, _, spans in _calls(text):
        idx = ADDR_ARG[name]
        if idx < len(spans):
            ok.append(spans[idx])
    for m in PUT.finditer(text):
        spans, _ = _args(text, m.end())
        if not spans:
            continue
        r = text[spans[1][0]:spans[1][1]].strip() if len(spans) > 1 else ''
        if r in ('4', '5') and len(spans) >= 5:
            ok.append(spans[4])
    return ok


def _rsp_writes_ok(text):
    """C2: every write to RSP is RSP-derived."""
    for m in PUT.finditer(text):
        spans, _ = _args(text, m.end())
        if not spans:
            continue
        reg = text[spans[1][0]:spans[1][1]].strip() if len(spans) > 1 else ''
        bits = text[spans[2][0]:spans[2][1]].strip() if len(spans) > 2 else ''
        if reg != '4':
            continue
        if bits not in ('64',):
            return False                      # esp write: truncates RSP
        if len(spans) < 5:
            return False
        value = text[spans[4][0]:spans[4][1]]
        if not RSP_TOKEN.search(value) and not re.search(r'\b[a-z]\b', value):
            return False
    # `c->r[4] = ...` (no +=/-=) would be an arbitrary pivot; the lifter never
    # emits it, but reject it if it ever appears.
    if re.search(r'c->r\[4\]\s*=(?!=)', text):
        return False
    return True


STMT_SPLIT = re.compile(r';')
LABEL = re.compile(r'^\s*(?:L_[0-9a-f]+\s*:)+\s*')
TEMP_COPY = re.compile(r'^([A-Za-z_]\w*)\s*=\s*se_reg\(c,4,64,0\)$')
RSP_PUT = re.compile(r'^se_put\(c,[45],\d+,\d+,')


def _statements(body):
    """Split generated body C into statements (labels stripped)."""
    out = []
    depth = 0
    cur = []
    for ch in body:
        if ch in '([':
            depth += 1
        elif ch in ')]':
            depth -= 1
        if ch == ';' and depth == 0:
            st = ''.join(cur)
            cur = []
            st = LABEL.sub('', st).strip()
            if st:
                out.append(st)
        else:
            cur.append(ch)
    return out


def _cond_head(st):
    """(prefix, condition) when the statement starts with a condition."""
    for kw in ('if', 'while', 'switch'):
        if st.startswith(kw) and st[len(kw):len(kw) + 1] == '(':
            d = 0
            for i in range(len(kw), len(st)):
                if st[i] == '(':
                    d += 1
                elif st[i] == ')':
                    d -= 1
                    if d == 0:
                        return kw, st[len(kw):i + 1]
    return None, None


def _addr_span(st, name):
    """Span of the guest address argument of a memory helper call in st."""
    m = CALL.search(st)
    if not m or m.group(1) != name:
        return None
    try:
        spans, _ = _args(st, m.end())
    except ValueError:
        return None
    idx = ADDR_ARG[name]
    return spans[idx] if idx < len(spans) else None


def _live_frames(sts):
    """Frame temps: `X=se_reg(c,4,64,0)` is frame-carrying until the
    se_put(c,4|5,...) that consumes it (the sub/add rsp,imm idiom)."""
    live = [set() for _ in sts]
    for i, st in enumerate(sts):
        m = TEMP_COPY.match(st)
        if not m:
            continue
        x = m.group(1)
        for j in range(i + 1, min(i + 7, len(sts))):
            if re.search(r'\b%s\b' % re.escape(x), sts[j]) and not RSP_PUT.match(sts[j]):
                break
            if RSP_PUT.match(sts[j]) and re.search(r'\b%s\b' % re.escape(x), sts[j]):
                for k in range(i, j + 1):
                    live[k].add(x)
                break
    return live


def _escapes(body):
    """C3: frame-register uses that are neither a private base nor a
    stack-derived RSP write.

    The lifter reuses the temporaries a/b/t in every statement, so the frame
    value is tracked as a short-lived window: `X=se_reg(c,4,64,0)` is only
    frame-carrying until the `se_put(c,4|5,...)` that consumes it (the
    `sub rsp,imm` / `add rsp,imm` idiom).  Anything else that mentions the RSP
    value is an escape.
    """
    sts = _statements(body)
    live = _live_frames(sts)
    escapes = 0
    for st, lv in zip(sts, live):
        hit = bool(RSP_TOKEN.search(st)) or any(
            re.search(r'\b%s\b' % re.escape(v), st) for v in lv)
        if not hit:
            continue
        if RSP_PUT.match(st):
            # C2: a write to RSP must be RSP-derived (directly or via a frame temp)
            m = re.match(r'^se_put\(c,4,(\d+),\d+,(.*)\)$', st)
            if m and m.group(1) != '64':
                escapes += 1                      # esp write truncates RSP
            elif m and not (RSP_TOKEN.search(m.group(2)) or any(
                    re.search(r'\b%s\b' % re.escape(v), m.group(2)) for v in lv)):
                escapes += 1                      # RSP pivoted to a non-stack value
            continue
        if TEMP_COPY.match(st) or RSP_INPLACE.search(st):
            continue
        kw, cond = _cond_head(st)
        if kw and (RSP_TOKEN.search(cond or '') or any(
                re.search(r'\b%s\b' % re.escape(v), cond or '') for v in lv)):
            continue
        ok = False
        for m in CALL.finditer(st):
            sp = _addr_span(st, m.group(1))
            if sp is None:
                continue
            arg = st[sp[0]:sp[1]]
            if RSP_TOKEN.search(arg) or any(
                    re.search(r'\b%s\b' % re.escape(v), arg) for v in lv):
                ok = True
                break
        if ok:
            continue
        escapes += 1
    if FRAME_POINTER.search(body):
        allowed = _frame_spans(body)
        for m in RBP_TOKEN.finditer(body):
            if any(lo <= m.start() and m.end() <= hi for lo, hi in allowed):
                continue
            escapes += 1
    return escapes


def analyze64(text):
    """Classify one body.  Returns counts + the set of relaxable call offsets."""
    body = text.split('static const SeBodyAbi64')[0]
    counts = {'accesses': 0, 'stack_addr': 0, 'relaxable': 0, 'escapes': 0,
              'rsp_writes_ok': 1, 'rejected_escape': 0, 'rejected_pivot': 0}
    counts['escapes'] = _escapes(body)
    counts['rsp_writes_ok'] = 1 if _rsp_writes_ok(body) else 0
    sites = []
    for name, nspan, spans in _calls(body):
        counts['accesses'] += 1
        idx = ADDR_ARG[name]
        if idx >= len(spans):
            continue
        addr = body[spans[idx][0]:spans[idx][1]].strip()
        if not (addr == RSP_ADDR_RAW or RSP_ADDR_C.match(addr)):
            continue
        counts['stack_addr'] += 1
        sites.append((nspan, name))
    if counts['escapes']:
        counts['rejected_escape'] = len(sites)
    elif not counts['rsp_writes_ok']:
        counts['rejected_pivot'] = len(sites)
    else:
        counts['relaxable'] = len(sites)
        counts['sites'] = sites
    return counts


PRIV = {n: n + '_priv' for n in REGION_FAMILY}
PRIV.update(PLAIN_FAMILY)
PRIV.update(CACHED_FAMILY)


def module64(text, enabled=True):
    """Rename the relaxable helper calls.  Reversible; no other text changes."""
    counts = analyze64(text)
    if not enabled or not counts.get('relaxable'):
        counts.pop('sites', None)
        return text, counts
    out = []
    cursor = 0
    for (lo, hi), name in sorted(counts.pop('sites')):
        out.append(text[cursor:lo])
        out.append(PRIV[name])
        cursor = hi
    out.append(text[cursor:])
    derived = ''.join(out)
    if 'stack_private64.h' not in derived:
        derived = _add_include(derived)
    return derived, counts


INCLUDE = '#include "stack_private64.h"\n'


def _add_include(text):
    lines = text.split('\n')
    last = -1
    for i, line in enumerate(lines):
        if line.startswith('#include'):
            last = i
    if last < 0:
        return INCLUDE + text
    lines.insert(last + 1, INCLUDE.rstrip('\n'))
    return '\n'.join(lines)


def validate_options64(args):
    on = bool(getattr(args, 'stack_private', False))
    if on and not getattr(args, 'region_fast', False):
        raise ValueError('--stack-private requires --region-fast (the shipped '
                         'region-window profile); the relaxed front end is '
                         'derived from se_region_site_*')
    return on


def header64(vector_wide=False, epoch_ticket=False):
    """Derived header: the same fast-window front end with relaxed ordering.

    Every miss, every misalignment, every read-only store and every
    non-constant width runs the unchanged ordered helper, so the relaxed form
    is never weaker than required where the address is not provably private.

    epoch_ticket=True is the --epoch-hoist composition: se_region_site_ptr64 then takes
    the caller's epoch as its second argument, so the relaxed front end passes a LIVE
    read (the relaxed access keeps its own ordered epoch check - a private-stack access
    is never given a block ticket).
    """
    text = HEADER
    if epoch_ticket:
        # Every region-site helper takes the caller's epoch as its second argument under
        # --epoch-hoist (se_region_site_ptr64, the _exact* and _miss* families). The relaxed
        # front end passes a LIVE read: a private-stack access keeps its own ordered epoch
        # check and is never given a block ticket.
        n = text.count('(t,w,c,')
        if n != 20:
            raise ValueError('stack_private64.h region-site call set changed')
        text = text.replace('(t,w,c,', '(t,se_mem_epoch_load64(),w,c,')
    return text


HEADER = r'''/* Derived by stack_private64.py; do not edit.
 * Thread-private stack accesses: identical region window front end, identical
 * fault/observer behaviour, plain (relaxed) data access on the fast hit only.
 * Included only by bodies whose RSP frame provably never escapes. */
#ifndef SE64_STACK_PRIVATE64_H
#define SE64_STACK_PRIVATE64_H
#if !defined(SE64_REGION_FAST64)
#error "stack_private64.h requires the region-fast profile"
#endif
#define SE_PRIV_LOAD64(p,n)  __atomic_load_n((const uint##n##_t *)(const void *)(p),__ATOMIC_RELAXED)
#define SE_PRIV_STORE64(p,v,n) __atomic_store_n((uint##n##_t *)(void *)(p),(uint##n##_t)(v),__ATOMIC_RELAXED)
#define SE_STACK_PRIV_LOAD64(NAME) \
static inline __attribute__((always_inline)) uint64_t NAME( \
        SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a,unsigned n){ \
    if(__builtin_constant_p(n)&&(n==1||n==2||n==4||n==8)){ \
      if(__builtin_expect(w->epoch!=se_mem_epoch_load64(),0)){ \
        if(n==1)return se_region_site_se_load_miss1(t,w,c,a); \
        if(n==2)return se_region_site_se_load_miss2(t,w,c,a); \
        if(n==4)return se_region_site_se_load_miss4(t,w,c,a); \
        return se_region_site_se_load_miss8(t,w,c,a); \
      } \
      { \
        uint64_t off=a-w->base; \
        if(__builtin_expect(((off&(n-1))==0)&(off<w->rspan)&SE_REGION_FAST_TABLE64(c,w),1)){ \
            const uint8_t*p=(const uint8_t*)(uintptr_t)(a+w->delta); \
            SE_REGION_FAST_HIT64(); \
            if(n==1)return SE_PRIV_LOAD64(p,8)&0xffu; \
            if(n==2)return SE_PRIV_LOAD64(p,16); \
            if(n==4)return SE_PRIV_LOAD64(p,32); \
            return SE_PRIV_LOAD64(p,64); \
        } \
      } \
    } \
    if(__builtin_constant_p(n)){ \
        if(n==1)return se_region_site_se_load_exact1(t,w,c,a); \
        if(n==2)return se_region_site_se_load_exact2(t,w,c,a); \
        if(n==4)return se_region_site_se_load_exact4(t,w,c,a); \
        return se_region_site_se_load_exact8(t,w,c,a); \
    } \
    return se_region_site_se_load_exact(t,w,c,a,n); \
}
SE_STACK_PRIV_LOAD64(se_region_site_se_load_priv)
#undef SE_STACK_PRIV_LOAD64
static inline __attribute__((always_inline)) void se_region_site_se_store_priv( \
        SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a,uint64_t v,unsigned n){ \
    if(__builtin_constant_p(n)&&(n==1||n==2||n==4||n==8)){ \
      if(__builtin_expect(w->epoch!=se_mem_epoch_load64(),0)){ \
        if(n==1){se_region_site_se_store_miss1(t,w,c,a,v);return;} \
        if(n==2){se_region_site_se_store_miss2(t,w,c,a,v);return;} \
        if(n==4){se_region_site_se_store_miss4(t,w,c,a,v);return;} \
        se_region_site_se_store_miss8(t,w,c,a,v);return; \
      } \
      { \
        uint64_t off=a-w->base; \
        if(__builtin_expect(((off&(n-1))==0)&(off<w->wspan)&SE_REGION_FAST_TABLE64(c,w),1)){ \
            uint8_t*p=(uint8_t*)(uintptr_t)(a+w->delta); \
            SE_REGION_FAST_HIT64(); \
            if(n==1)SE_PRIV_STORE64(p,v,8); \
            else if(n==2)SE_PRIV_STORE64(p,v,16); \
            else if(n==4)SE_PRIV_STORE64(p,v,32); \
            else SE_PRIV_STORE64(p,v,64); \
            return; \
        } \
      } \
    } \
    if(__builtin_constant_p(n)){ \
        if(n==1){se_region_site_se_store_exact1(t,w,c,a,v);return;} \
        if(n==2){se_region_site_se_store_exact2(t,w,c,a,v);return;} \
        if(n==4){se_region_site_se_store_exact4(t,w,c,a,v);return;} \
        se_region_site_se_store_exact8(t,w,c,a,v);return; \
    } \
    se_region_site_se_store_exact(t,w,c,a,v,n); \
}
/* Vector accesses: same region/observer path, same wide-when-aligned split as
 * --vector-wide, relaxed order.  Bytewise relaxed otherwise. */
static inline __attribute__((always_inline)) void se_region_site_se_vload_priv( \
        SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a,uint8_t*v,unsigned n){ \
    uint8_t*p=se_region_site_ptr64(t,w,c,a,n,0);memset(v,0,16);if(!p)return; \
    if(n==16&&!(a&7)&&!((uintptr_t)p&7)){ \
        uint64_t lo=SE_PRIV_LOAD64(p,64),hi=SE_PRIV_LOAD64(p+8,64); \
        memcpy(v,&lo,8);memcpy(v+8,&hi,8);return;} \
    if(n==8&&!(a&7)&&!((uintptr_t)p&7)){uint64_t x=SE_PRIV_LOAD64(p,64);memcpy(v,&x,8);return;} \
    if(n==4&&!(a&3)&&!((uintptr_t)p&3)){uint32_t x=SE_PRIV_LOAD64(p,32);memcpy(v,&x,4);return;} \
    for(unsigned i=0;i<n;++i)v[i]=__atomic_load_n(p+i,__ATOMIC_RELAXED); \
}
static inline __attribute__((always_inline)) void se_region_site_se_vstore_priv( \
        SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a,const uint8_t*v,unsigned n){ \
    uint8_t*p=se_region_site_ptr64(t,w,c,a,n,1);if(!p)return; \
    if(n==16&&!(a&7)&&!((uintptr_t)p&7)){ \
        uint64_t lo,hi;memcpy(&lo,v,8);memcpy(&hi,v+8,8); \
        SE_PRIV_STORE64(p,lo,64);SE_PRIV_STORE64(p+8,hi,64);return;} \
    if(n==8&&!(a&7)&&!((uintptr_t)p&7)){uint64_t x;memcpy(&x,v,8);SE_PRIV_STORE64(p,x,64);return;} \
    if(n==4&&!(a&3)&&!((uintptr_t)p&3)){uint32_t x;memcpy(&x,v,4);SE_PRIV_STORE64(p,x,32);return;} \
    for(unsigned i=0;i<n;++i)__atomic_store_n(p+i,v[i],__ATOMIC_RELAXED); \
}
#endif
'''


def report64(paths, out=None):
    """Static census over a directory of generated body_*.c files."""
    import glob, os
    tot = {'bodies': 0, 'bodies_relaxed': 0, 'accesses': 0, 'stack_addr': 0,
           'relaxable': 0, 'rejected_escape': 0, 'rejected_pivot': 0}
    files = []
    for p in paths:
        files.extend(sorted(glob.glob(os.path.join(p, 'body_*.c'))))
    for f in files:
        c = analyze64(open(f).read())
        tot['bodies'] += 1
        tot['accesses'] += c['accesses']
        tot['stack_addr'] += c['stack_addr']
        tot['relaxable'] += c['relaxable']
        tot['rejected_escape'] += c['rejected_escape']
        tot['rejected_pivot'] += c['rejected_pivot']
        if c['relaxable']:
            tot['bodies_relaxed'] += 1
    return tot


if __name__ == '__main__':
    import json, sys
    print(json.dumps(report64(sys.argv[1:]), indent=1, sort_keys=True))
