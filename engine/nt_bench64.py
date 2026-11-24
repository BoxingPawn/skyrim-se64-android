#!/usr/bin/env python3
"""Native tier micro-benchmark (plan phase 1.2 kill criterion) on synthetic guest code (no game bytes).

Builds tiny x86-64 guest programs, generates their NT functions with native_tier64, links a static
aarch64 harness (NDK clang, android33) and counts executed ARM instructions with qemu-aarch64
(-d in_asm,exec,nochain). Reports ARM instructions per guest loop iteration:
  * loop4   : lea/add/dec/jnz loop without calls   -> interior cost per guest instruction
  * call6   : call leaf (lea, add, ret) + dec/jnz  -> call+ret cost = iteration - interior
  * imp8 (--direct-imports): `call [rip+IAT]` to a trivial import (GetCurrentThreadId shape)
    through the NT call site, table NOT installed (se_call fallback stub) vs installed
    (se64_nt_import64 -> se_imp direct call, same lookup code as native_tier_rt64.c).
    imp8 delta = the pure mechanism saving per import call; the real se_call costs the whole
    Tier-0 dispatch chain on top (K1 device profile: child_eh_dispatch_inner64 ~23 ms/frame).
Bars (docs/PLAN-SE64-NATIVE-TIER.md 6, phase 1.2): interior <= 5 ARM/guest instr, call+ret <= 25.

  nt_bench64.py --work DIR          (writes DIR/bench.c, builds, runs, prints JSON)
"""
from __future__ import annotations
import argparse, json, os, re, struct, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
BASE = 0x140001000


IMP_SLOT_OFF = 0x200        # synthetic IAT slot inside the image buffer
IMP_THUNK = 0x7001000000    # canonical import index 0 of the pinned-image law


class FakeImage:
    def __init__(self, code: bytes, base: int, iat_imports=None):
        self.iat_imports = iat_imports or []
        from capstone import Cs, CS_ARCH_X86, CS_MODE_64
        self.code, self.base = code, base
        self.cs = Cs(CS_ARCH_X86, CS_MODE_64)
        self.cs.detail = True

    def decode(self, address):
        off = address - self.base
        if off < 0 or off >= len(self.code):
            raise ValueError('outside')
        for ins in self.cs.disasm(self.code[off:off + 16], address):
            return ins
        raise ValueError('invalid')

    def imports(self):
        return self.iat_imports

    def executable(self, address):
        return 0 <= address - self.base < len(self.code)


def assemble(n_iter, with_import=False):
    """caller at BASE (+0x00), leaf at BASE+0x40, loop-only function at BASE+0x80,
    import-caller at BASE+0xC0 (`call qword ptr [rip+IAT]`, slot at +0x200)."""
    code = bytearray(b'\xcc' * (0x400 if with_import else 0x100))
    def put(off, b):
        code[off:off + len(b)] = b
    # caller: mov ecx,N ; L: call leaf ; dec ecx ; jnz L ; ret
    put(0x00, b'\xb9' + struct.pack('<I', n_iter))
    call_at = 0x05
    rel = 0x40 - (call_at + 5)
    put(call_at, b'\xe8' + struct.pack('<i', rel))
    put(0x0a, b'\xff\xc9')                      # dec ecx
    put(0x0c, b'\x75' + struct.pack('<b', 0x05 - 0x0e))  # jnz L (0x05)
    put(0x0e, b'\xc3')
    # leaf: lea eax,[rax+1] ; add eax,edx ; ret
    put(0x40, b'\x8d\x40\x01\x01\xd0\xc3')
    # loop-only: mov ecx,N ; L: lea eax,[rax+1] ; add eax,edx ; dec ecx ; jnz L ; ret
    put(0x80, b'\xb9' + struct.pack('<I', n_iter))
    put(0x85, b'\x8d\x40\x01\x01\xd0\xff\xc9\x75' + struct.pack('<b', 0x85 - 0x8e) + b'\xc3')
    if with_import:
        # import-caller: mov ecx,N ; L: call [rip+IAT] ; dec ecx ; jnz L ; ret
        put(0xc0, b'\xb9' + struct.pack('<I', n_iter))
        call_at = 0xc5                                    # ff 15 disp32 (6 bytes)
        put(call_at, b'\xff\x15' + struct.pack('<i', IMP_SLOT_OFF - (call_at + 6)))
        put(0xcb, b'\xff\xc9')
        put(0xcd, b'\x75' + struct.pack('<b', 0xc5 - 0xcf) + b'\xc3')
        import struct as _s
        put(IMP_SLOT_OFF, _s.pack('<Q', IMP_THUNK))       # loader-filled IAT slot
    return bytes(code)


def assemble_fp(n_iter):
    """vfp8 kernel at BASE+0x140: a Havok-job-body-shaped loop of packed SSE float ops on
    xmm state (no memory operands, all-zero xmm input: every op takes the vector path in the
    default MXCSR mode). addps/mulps/subps/sqrtps/cvtdq2ps/cvttps2dq/addpd/mulpd/cvtps2pd."""
    code = bytearray(b'\xcc' * 0x200)
    def put(off, b):
        code[off:off + len(b)] = b
    put(0x140, b'\xb9' + struct.pack('<I', n_iter))
    k = [
        b'\x0f\x58\xc1',          # addps  xmm0,xmm1
        b'\x0f\x59\xc2',          # mulps  xmm0,xmm2
        b'\x0f\x5c\xd9',          # subps  xmm3,xmm1
        b'\x0f\x51\xe0',          # sqrtps xmm4,xmm0
        b'\x0f\x5b\xeb',          # cvtdq2ps xmm5,xmm3
        b'\xf3\x0f\x5b\xf0',     # cvttps2dq xmm6,xmm0
        b'\x66\x0f\x58\xfe',     # addpd  xmm7,xmm6
        b'\x66\x0f\x59\xfd',     # mulpd  xmm7,xmm5
        b'\x0f\x5a\xe8',          # cvtps2pd xmm5,xmm0
    ]
    body = b''.join(k)
    put(0x145, body)
    off = 0x145 + len(body)
    put(off, b'\xff\xc9')          # dec ecx
    put(off + 2, b'\x75' + struct.pack('<b', 0x145 - (off + 4)) + b'\xc3')
    return bytes(code)


# Shared runtime-value prologue (identical in every kernel + the k_ref reference):
#   movups xmm2,[rsp-0x10]   ; operand A: unknown guest-stack bytes
#   movd   xmm1,ecx          ; operand B: the loop counter (changes every iteration)
#   pshufd xmm1,xmm1,0       ;   broadcast to all lanes
# Two operands of distinct runtime provenance, so no equality/const folding is possible.
# The sink stores xmm1 back to [rsp-0x10] (the load address), which both observes all
# 16 bytes - a movmskps-style sink exposes only 4 bits and lets the whole byte-permute
# chain collapse into bit selects - and aliases the load, so the load cannot be hoisted.
_PRO = [(b'\x0f\x10\x54\x24\xf0', 'load'),      # movups xmm2,[rsp-0x10]
        (b'\x66\x0f\x6e\xc9', 'load'),           # movd   xmm1,ecx
        (b'\x66\x0f\x70\xc9\x00', 'load'),       # pshufd xmm1,xmm1,0
        # x<<23 turns the 1..N down-counter into the exponent field: every iteration value
        # 1..1000 becomes a NORMAL float, so the --vector-fp/-int decline domain (zero-or-
        # normal) accepts the operands and the min/max/compare fast paths actually run;
        # integer bit patterns (denormals) would correctly decline every iteration
        (b'\x66\x0f\x72\xf1\x17', 'load')]       # pslld  xmm1,xmm1,23
_SINK = (b'\x0f\x11\x4c\x24\xf0', 'movups_sink')  # movups [rsp-0x10],xmm1

_VEC_BUF = 0x500

# mode: (offset, span, name, ops, extra_sink) - register forms verified by capstone.
# Every kernel chains dst=xmm1 from the runtime prologue; ops consume xmm1/xmm2.
# k_perm/k_permref ops are each bracketed by a store/reload at [rsp+rcx*8+disp_i]
# (see _perm_wrap): the loop counter is in the address, so no load can be forwarded,
# CSE'd or hoisted - every op sees genuinely opaque data. Without the brackets a
# straight-line permute chain compiles to ~zero at -O2 because LLVM traces the whole
# memcpy chain to the 16 loaded bytes and the byte-selects fold into the final store.
# k_permref carries the identical brackets with the ops removed: it is the reference
# that is subtracted from k_perm (per-op cost of the permutes, materialized).
_VEC_KERNELS = {
    6: (0x140, 0xd0, 'k_perm', [
        (b'\x0f\xc6\xca\x88', 'shufps'), (b'\x66\x0f\x70\xc9\x1b', 'pshufd'),
        (b'\x0f\x14\xca', 'unpcklps'), (b'\x0f\x15\xca', 'unpckhps'),
        (b'\x0f\x16\xca', 'movlhps'), (b'\x0f\x12\xca', 'movhlps'),
        (b'\x66\x0f\x73\xd9\x08', 'psrldq'), (b'\xf2\x0f\x70\xc9\xe4', 'pshuflw')], False),
    7: (0x220, 0x60, 'k_int', [
        (b'\x66\x0f\xfe\xca', 'paddd'), (b'\x66\x0f\xfc\xca', 'paddb'),
        (b'\x66\x0f\xd4\xca', 'paddq'), (b'\x66\x0f\xfa\xca', 'psubd'),
        (b'\x66\x0f\x76\xca', 'pcmpeqd'), (b'\x66\x0f\x66\xca', 'pcmpgtd'),
        (b'\x66\x0f\x72\xf1\x03', 'pslld'), (b'\x66\x0f\x72\xd1\x05', 'psrld'),
        (b'\x66\x0f\x72\xe1\x02', 'psrad'), (b'\x66\x0f\x38\x40\xca', 'pmulld')], True),
    8: (0x290, 0x60, 'k_logic', [
        (b'\x0f\x57\xca', 'xorps'), (b'\x0f\x54\xca', 'andps'),
        (b'\x0f\x56\xca', 'orps'), (b'\x0f\x55\xca', 'andnps')], True),
    # k_mm: the cmpps results go to xmm3 with their own store (excluded from the op
    # count by the _sink suffix): writing the 0x00000000/0xffffffff compare masks into
    # xmm1 would feed NaN bit patterns back through the aliased sink load and the
    # minps/maxps fast path would correctly decline on 499/500 iterations - the kernel
    # must measure the committed fast path on domain-valid data, so the min/max chain
    # result (always normal) is what feeds back, and the masks are only observed by a
    # second store.
    9: (0x300, 0x60, 'k_mm', [
        (b'\x0f\x5d\xca', 'minps'), (b'\x0f\x5f\xca', 'maxps'),
        (b'\x0f\xc2\xd9\x02', 'cmpleps'), (b'\xf3\x0f\xc2\xda\x00', 'cmpeqss'),
        (b'\x0f\x11\x5c\x24\xd0', 'cmpps_mask_sink')], True),
    10: (0x370, 0x60, 'k_msk', [
        (b'\x0f\x28\xda', 'movaps_dup'),           # movaps xmm3,xmm2 (movmskpd operand)
        (b'\x0f\x50\xc2', 'movmskps'),             # movmskps eax,xmm2  (opaque load: no fold)
        (b'\x66\x0f\x50\xd3', 'movmskpd'),         # movmskpd edx,xmm3
        (b'\x01\xd0', 'movmsk_add_sink')], True),  # add eax,edx (publish both masks)
    # the overhead reference for the shared prologue/sink/loop shape.
    11: (0x3e0, 0x60, 'k_ref', [(b'\x0f\x28\xca', 'movaps_ref')], True),
    # the overhead reference for k_perm: identical store/reload brackets, no ops.
    12: (0x450, 0xb0, 'k_permref', [], False),
}

# plain (unbracketed) ops of the permute kernel, for the reference build
_PERM_PLAIN = _VEC_KERNELS[6][3]

# per-op wrapper for k_perm: movups [rsp+rcx*8+d_i],xmm1 ; movups xmm1,[rsp+rcx*8+d_{i+1}]
# (disp32 modrm+sib: 0f 11 8c cc dd.. store / 0f 10 8c cc dd.. load). d_i steps 0x20
# (0x30 apart from its reload), so within an iteration no two of the kernel's own
# accesses alias; across iterations rcx*8 shifts by 8 and still misses the 0x30 gaps.
_PERM_STORE = b'\x0f\x11\x8c\xcc'
_PERM_LOAD = b'\x0f\x10\x8c\xcc'


def _perm_wrap(ops, d0=-0x800):
    out = []
    for i, (b, n) in enumerate(ops):
        d = d0 + 0x20 * i
        out.append((_PERM_STORE + struct.pack('<i', d), f'store_{n}'))
        out.append((_PERM_LOAD + struct.pack('<i', d + 0x10), f'reload_{n}'))
        if b:
            out.append((b, n))
    out.append((_PERM_STORE + struct.pack('<i', d0 + 0x20 * len(ops)), 'store_last'))
    return out


def _vec_ops(mode, d0=-0x800):
    off, span, name, ops, sink = _VEC_KERNELS[mode]
    if name == 'k_perm':
        return _perm_wrap(_PERM_PLAIN, d0)
    if name == 'k_permref':                      # same bracket positions, ops removed
        return _perm_wrap([(b'', n) for _, n in _PERM_PLAIN], d0)
    return ops


def assemble_vec(n_iter):
    """vec kernels: one loop function per class of the not-yet-vectorised packed ops."""
    code = bytearray(b'\xcc' * _VEC_BUF)

    def put(off, b):
        code[off:off + len(b)] = b
    for mode, (off, span, _name, _ops, sink) in _VEC_KERNELS.items():
        # rcx runs N..1, so [rsp+rcx*8+d] must stay inside the guest stack below RSP:
        # anchor the disp32 so the largest address is ~0x400 bytes below rsp.
        ops = _vec_ops(mode, d0=-(8 * n_iter + 0x400))
        sink_b = _SINK[0] if sink else b''
        put(off, b'\xb9' + struct.pack('<I', n_iter))          # mov ecx,N
        body = b''.join(b for b, _ in _PRO) + b''.join(b for b, _ in ops) + sink_b
        put(off + 5, body)
        e = off + 5 + len(body)
        put(e, b'\xff\xc9')                                    # dec ecx
        back = (off + 5) - (e + 4)
        if -128 <= back <= 127:
            put(e + 2, b'\x75' + struct.pack('<b', back) + b'\xc3')
        else:                                                  # long body: jnz rel32
            back = (off + 5) - (e + 8)
            put(e + 2, b'\x0f\x85' + struct.pack('<i', back) + b'\xc3')
    return bytes(code)


def generate_fp(n_iter):
    """NT bodies for the vfp8 kernel (mode 3 of the harness)."""
    from lift import Function
    import native_tier64 as N
    im = FakeImage(assemble_fp(n_iter), BASE)
    spans = ((BASE + 0x140, BASE + 0x180),)
    fns = {}
    for entry, end in spans:
        fns[entry] = Function(im, entry, end, max_instructions=64, max_span=0x40, allow_calls=True,
                              allow_tail=True, allow_indirect_calls=True, allow_untranslated=True)
    nt_set = set(fns)
    texts = []
    for entry, fn in fns.items():
        order, live_in = N.analyse(fn)
        text, _ = N.emit(fn, order, live_in, nt_set)
        texts.append(text)
    decl = ''.join(f'int {N.nt_name(e)}(SeCpu*);\n' for e in fns)
    return decl + '\n'.join(texts)


def generate_vec(n_iter):
    """NT bodies for the vec kernels (modes 6..12)."""
    from lift import Function
    import native_tier64 as N
    im = FakeImage(assemble_vec(n_iter), BASE)
    fns = {}
    for mode, (off, span, _name, _ops, _sink) in _VEC_KERNELS.items():
        entry = BASE + off
        fns[entry] = Function(im, entry, entry + span, max_instructions=96, max_span=span,
                              allow_calls=True, allow_tail=True, allow_indirect_calls=True,
                              allow_untranslated=True)
    nt_set = set(fns)
    texts = []
    for entry, fn in fns.items():
        order, live_in = N.analyse(fn)
        text, _ = N.emit(fn, order, live_in, nt_set)
        texts.append(text)
    decl = ''.join(f'int {N.nt_name(e)}(SeCpu*);\n' for e in fns)
    return decl + '\n'.join(texts)


def generate(n_iter, direct_imports=False):
    from lift import Function
    import native_tier64 as N
    iat_imports = [{'dll': 'KERNEL32.dll', 'symbols': [{'name': 'GetCurrentThreadId',
                                                        'iat': hex(BASE + IMP_SLOT_OFF)}]}] if direct_imports else []
    im = FakeImage(assemble(n_iter, with_import=direct_imports), BASE, iat_imports=iat_imports)
    spans = ((BASE, BASE + 0x40), (BASE + 0x40, BASE + 0x80), (BASE + 0x80, BASE + 0x100))
    if direct_imports:
        spans += ((BASE + 0xC0, BASE + 0x100),)
    fns = {}
    for entry, end in spans:
        fns[entry] = Function(im, entry, end, max_instructions=64, max_span=0x40, allow_calls=True,
                              allow_tail=True, allow_indirect_calls=True, allow_untranslated=True)
    nt_set = set(fns)
    iat = N.iat_slots(im) if direct_imports else None
    texts = []
    inl, bodies = None, None
    if N.G.get('inline_budget'):
        # --inline-leaves (ntinline1): summaries of the proven leaves, then the callers
        # are analysed/emitted with those leaves inlined (out-of-line copies stay)
        inl, bodies = {}, {}
        for entry, fn in fns.items():
            o, li = N.analyse(fn, iat=iat)
            s = N.inline_leaf_summary(fn, o, li, N.G['inline_budget'])
            if s:
                inl[entry], bodies[entry] = s, (fn, o)
    for entry, fn in fns.items():
        order, live_in = N.analyse(fn, iat=iat, inl=inl)
        text, _ = N.emit(fn, order, live_in, nt_set, bodies)
        texts.append(text)
    decl = ''.join(f'int {N.nt_name(e)}(SeCpu*);\n' for e in fns)
    body = decl + '\n'.join(texts)
    if inl:
        assert 'goto LI' in body, 'no inlined call site emitted'
    if direct_imports:
        assert body.count('se64_nt_import64(0u)') == 1, 'direct-import call site not emitted'
    return body


def generate_abi2(n_iter):
    """ABI v2 (plan 4.4) bodies: caller loop that keeps RBX live-out across a call to a
    disciplined leaf (push rbx; mov ebx,5; pop rbx; ret), emitted twice - once plain (v1)
    and once with the --abi-v2 proofs (the leaf provably preserves RBX, so the after-call
    reload is skipped). Modes 4 (v1) and 5 (v2): the per-iteration delta is the ARM cost
    the reload-skip saves at one kept unit."""
    from lift import Function
    import native_tier64 as N
    from collections import Counter
    code = bytearray(b'\xcc' * 0x280)
    def put(off, b):
        code[off:off + len(b)] = b
    def caller(off, leaf):
        put(off, b'\xb9' + struct.pack('<I', n_iter))                        # mov ecx,N
        put(off + 5, b'\xbb\x11\x00\x00\x00')                            # mov ebx,0x11
        put(off + 0x0a, b'\xe8' + struct.pack('<i', leaf - (off + 0x0f)))    # call leaf
        put(off + 0x0f, b'\x83\xc3\x01')                                   # add ebx,1
        put(off + 0x12, b'\xff\xc9')                                        # dec ecx
        put(off + 0x14, b'\x75' + struct.pack('<b', off + 0x0a - (off + 0x16)))  # jnz call
        put(off + 0x16, b'\xc3')
    def leaf(off):
        put(off, b'\x53\xbb\x05\x00\x00\x00\x5b\xc3')  # push rbx; mov ebx,5; pop rbx; ret
    caller(0x180, 0x1c0)
    leaf(0x1c0)
    caller(0x200, 0x240)
    leaf(0x240)
    im = FakeImage(bytes(code), BASE)
    spans = ((BASE + 0x180, BASE + 0x1a0), (BASE + 0x1c0, BASE + 0x1e0),
             (BASE + 0x200, BASE + 0x220), (BASE + 0x240, BASE + 0x260))
    fns = {}
    for entry, end in spans:
        fns[entry] = Function(im, entry, end, max_instructions=64, max_span=0x40, allow_calls=True,
                              allow_tail=True, allow_indirect_calls=True, allow_untranslated=True)
    nt_set = set(fns)
    summ = {}
    for a, fn in fns.items():
        order, live_in = N.analyse(fn)
        summ[a] = N._abi2_summarise(fn, order, live_in)
    abi2 = N._abi2_fixpoint(summ, nt_set, Counter())
    texts = []
    for a, fn in fns.items():
        v2 = a in (BASE + 0x200, BASE + 0x240)   # the v2 copies
        order, live_in = N.analyse(fn, abi2=abi2 if v2 else None)
        text, _ = N.emit(fn, order, live_in, nt_set)
        texts.append(text)
    decl = ''.join(f'int {N.nt_name(e)}(SeCpu*);\n' for e in fns)
    v1c, v2c = texts[0], texts[2]
    assert 'L.r[3]=C->r[3];' in v1c and 'L.r[3]=C->r[3];' not in v2c, 'rbx reload skip not emitted'
    assert 'C->r[3]=L.r[3];' in v1c and 'C->r[3]=L.r[3];' in v2c, 'rbx publish must stay in both'
    return decl + '\n'.join(texts)


HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "nt_import_table64.h"
int nt_bubble64(SeCpu *C,int rc,uint64_t r){(void)r;return rc?rc:SE_TAIL_PENDING;}
int nt_se_call64(SeCpu *C,uint64_t t,uint64_t r){return (se_call)(C,t,r);}
int nt_tail_dispatch64(SeCpu *C,uint64_t t,uint64_t r){(void)t;(void)r;return C->error=SE_TARGET;}
int nt_poll_slow64(SeCpu *C){return C->steps>C->step_limit?(C->error=SE_STEPS):0;}
/* SoftFloat provider stand-in: the vfp8 kernel runs in the default MXCSR mode on zero
 * xmm state, so every packed op commits and the slow path is never taken at runtime
 * (it only needs to link). A real build links fp_softfloat.c instead. */
int se_fp_scalar(SeCpu *c,unsigned op,uint64_t a,uint64_t b,uint64_t *out){
    (void)op;(void)a;(void)b;*out=0;return c->error=SE_TARGET;}
int nt_error64(SeCpu *C,uint64_t pc){(void)pc;return C->error;}
/* se_call fallback floor: the REAL runtime.h se_call protocol with a dispatch that serves a
 * trivial GetCurrentThreadId-shaped import (rax=0x1234) and returns exactly like an import
 * body ending in ret. The on-device dispatch walks the whole Tier-0 chain on top of this. */
static int trivial_import_dispatch(SeCpu *c,uint64_t t){(void)t;c->r[0]=0x1234;
    c->rip=se_load(c,c->r[4],8);c->r[4]+=8;return 0;}
/* import-call machinery: the same code as native_tier_rt64.c (plan 4.6), plus the two
 * stand-ins the real driver/lib provide: a trivial GetCurrentThreadId-shaped import body
 * and the se_call floor stub (the REAL se_call runs the whole Tier-0 dispatch chain). */
static const SeImportEntry64*volatile imp_tbl;static unsigned imp_n;
int se64_nt_set_imports64(const SeImportEntry64*e,unsigned n){
    if(!e||!n)return 0;
    for(unsigned i=0;i<n;++i)if(e[i].thunk!=UINT64_C(0x7001000000)+((uint64_t)i<<4))return -1;
    unsigned k=0;for(unsigned i=0;i<n;++i)if(e[i].fn&&(e[i].flags&SE_IMP_DIRECT64))++k;
    __atomic_store_n(&imp_tbl,e,__ATOMIC_RELEASE);__atomic_store_n(&imp_n,n,__ATOMIC_RELEASE);return (int)k;}
void se64_nt_set_exit_poll64(int(*p)(void)){(void)p;}
SeImpFn64 se64_nt_import64(unsigned i){
    const SeImportEntry64*t=__atomic_load_n(&imp_tbl,__ATOMIC_ACQUIRE);
    if(!t||i>=imp_n)return 0;const SeImportEntry64*e=&t[i];
    return (e->flags&SE_IMP_DIRECT64)&&(e->flags&SE_IMP_TURNFREE64)?e->fn:0;}
SeImpFn64 se64_nt_import_turn64(unsigned i){
    const SeImportEntry64*t=__atomic_load_n(&imp_tbl,__ATOMIC_ACQUIRE);
    if(!t||i>=imp_n)return 0;const SeImportEntry64*e=&t[i];
    return (e->flags&SE_IMP_DIRECT64)&&!(e->flags&SE_IMP_TURNFREE64)?e->fn:0;}
unsigned se64_nt_import_count64(void){return imp_n;}
/* the same contract as a real se_imp_<thunk> (an exact dispatch case body): the caller pushed the
 * guest return address; the import pops it into rip */
static int imp_getcurrentthreadid(SeCpu*c){c->r[0]=0x1234;c->rip=se_load(c,c->r[4],8);c->r[4]+=8;return 0;}
static const SeImportEntry64 imp_table64[]={{UINT64_C(0x7001000000),imp_getcurrentthreadid,
    SE_IMP_DIRECT64|SE_IMP_TURNFREE64}};
int main(int argc,char**argv){
    int mode=argc>1?atoi(argv[1]):0;
    int install=argc>2?atoi(argv[2]):0;
    if(install&&se64_nt_set_imports64(imp_table64,1)!=1){puts("install");return 3;}
    uint64_t stack=0x20000000;size_t sz=1<<20;
    void*p=mmap((void*)stack,sz,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0);
    if(p!=(void*)stack){puts("mmap");return 2;}
    SeCpu*C=calloc(1,sizeof*C);C->mxcsr=0x1f80;C->dispatch=trivial_import_dispatch;C->call_limit=1000;C->step_limit=UINT64_MAX;
    {SeRegion*r=calloc(1,sizeof(SeRegion));r->base=stack;r->size=sz;r->data=p;r->writable=1;C->regions=r;C->region_count=1;}
    C->r[4]=stack+sz-64;*(uint64_t*)(uintptr_t)C->r[4]=0x1234;C->r[2]=3;
    /* weak: emitted only by the modes that generate them (base / imp8 / vfp8) */
    extern int nt_140001000(SeCpu*) __attribute__((weak));
    extern int nt_140001080(SeCpu*) __attribute__((weak));
    extern int nt_1400010c0(SeCpu*) __attribute__((weak));
    extern int nt_140001140(SeCpu*) __attribute__((weak));
    extern int nt_140001180(SeCpu*) __attribute__((weak));
    extern int nt_1400011c0(SeCpu*) __attribute__((weak));
    extern int nt_140001200(SeCpu*) __attribute__((weak));
    extern int nt_140001240(SeCpu*) __attribute__((weak));
    extern int nt_140001260(SeCpu*) __attribute__((weak));
    extern int nt_1400011a0(SeCpu*) __attribute__((weak));
    extern int nt_1400012c0(SeCpu*) __attribute__((weak));
    extern int nt_140001320(SeCpu*) __attribute__((weak));
    extern int nt_140001220(SeCpu*) __attribute__((weak));
    extern int nt_140001290(SeCpu*) __attribute__((weak));
    extern int nt_140001300(SeCpu*) __attribute__((weak));
    extern int nt_140001370(SeCpu*) __attribute__((weak));
    extern int nt_1400013e0(SeCpu*) __attribute__((weak));
    extern int nt_140001450(SeCpu*) __attribute__((weak));
    int rc=mode==0?(nt_140001000?nt_140001000(C):0):mode==1?(nt_140001080?nt_140001080(C):0):
           mode==2?(nt_1400010c0?nt_1400010c0(C):0):mode==4?(nt_140001180?nt_140001180(C):0):
           mode==5?(nt_140001200?nt_140001200(C):0):mode==6?(nt_140001140?nt_140001140(C):0):
           mode==7?(nt_140001220?nt_140001220(C):0):mode==8?(nt_140001290?nt_140001290(C):0):
           mode==9?(nt_140001300?nt_140001300(C):0):
           mode==10?(nt_140001370?nt_140001370(C):0):
           mode==11?(nt_1400013e0?nt_1400013e0(C):0):
           mode==12?(nt_140001450?nt_140001450(C):0):(nt_140001140?nt_140001140(C):0);
    printf("rc=%d rax=%llu rip=%llx rsp_ok=%d\n",rc,(unsigned long long)C->r[0],(unsigned long long)C->rip,
           C->r[4]==stack+sz-56);
    return rc;
}
'''


def count(log_path):
    sizes, total, cur = {}, 0, None
    with open(log_path, errors='replace') as f:
        for line in f:
            if line.startswith('IN:'):
                cur = None
                continue
            m = re.match(r'^0x([0-9a-f]+):\s', line)
            if m:
                pc = int(m.group(1), 16)
                if cur is None:
                    cur = pc
                    sizes[cur] = 0
                sizes[cur] += 1
                continue
            if line.strip() == '' :
                cur = None
            m = re.match(r'^Trace \d+: 0x[0-9a-f]+ \[[0-9a-f]+/([0-9a-f]+)/', line)
            if m:
                total += sizes.get(int(m.group(1), 16), 0)
    return total


def stage_headers(src_dir, names):
    """every header transitively included by `names`, from src_dir (bytes), incl. `names`."""
    import io, tarfile
    out, todo = {}, list(names)
    while todo:
        f = todo.pop()
        if f in out or not (src_dir / f).exists():
            continue
        text = (src_dir / f).read_text()
        out[f] = text.encode()
        for m in re.finditer(r'#include\s+"([^"]+)"', text):
            todo.append(m.group(1))
    return out


def docker_stage_run(files, cmd, binds=(), image='skyrim-se64-builder:latest',
                     entrypoint=None):
    """pipe `files` (name->bytes) as a tar into a container and run cmd (shell string) in /w.
    The docker daemon is remote: bind mounts of freshly written files are stale, so the tree
    always travels over stdin; the command ends by tarring result files back on stdout."""
    import io, tarfile
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode='w') as tf:
        for name, data in files.items():
            payload = data if isinstance(data, bytes) else data.read_bytes()
            ti = tarfile.TarInfo(name)
            ti.size = len(payload)
            ti.mode = 0o755 if (name.startswith('bench') and '.' not in name) else 0o644
            tf.addfile(ti, io.BytesIO(payload))
    argv = ['docker', 'run', '-i', '--rm', '--network', 'none']
    for b in binds:
        argv += ['-v', b]
    if entrypoint:
        if entrypoint.endswith('sh'):
            argv += ['--entrypoint', entrypoint, image, '-c', cmd]
        else:
            argv += ['--entrypoint', entrypoint, image] + cmd.split()
    else:
        argv += [image, 'sh', '-c', cmd]
    return subprocess.run(argv, input=buf.getvalue(), capture_output=True)


def untar_into(data, work):
    import io, tarfile
    with tarfile.open(fileobj=io.BytesIO(data)) as tf:
        tf.extractall(work)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--work', required=True)
    ap.add_argument('--fp-kernel', action='store_true',
                    help='run the vfp8 kernel against the repo header (the lane-wise path): '
                         'the before side of the --vector-fp comparison')
    ap.add_argument('--vector-fp', action='store_true',
                    help='vfp8 benchmark: Havok-job-body-shaped loop of packed SSE float ops, '
                         'ARM instructions per iteration (build the --vector-fp header variant '
                         'into the work dir; without the flag the repo header = lane-wise path)')
    ap.add_argument('--direct-imports', action='store_true',
                    help='add the imp8 benchmark: `call [rip+IAT]` to a trivial import, '
                         'se_call fallback vs se64_nt_import64 direct (plan 4.6)')
    ap.add_argument('--abi-v2', action='store_true',
                    help='add the abi2 benchmark: a caller loop keeping RBX live-out across a '
                         'call to a disciplined leaf, emitted as v1 (mode 4) and --abi-v2 '
                         '(mode 5) bodies; delta = ARM instructions saved per call+ret')
    ap.add_argument('--vector-int', action='store_true',
                    help='vec kernels with the --vector-int fast paths compiled in (the after '
                         'side of the comparison; writes the variant header + enables the '
                         'statement rewrites during body generation)')
    ap.add_argument('--vec-kernel', action='store_true',
                    help='vec kernels (modes 6..10): per-class loops of the packed ops that '
                         'still run per element / via Tier-0 slow statements today (permutes, '
                         'integer lanes, packed logic, minps/maxps/cmpps, movmsk); reports ARM '
                         'instructions per iteration and per op; the before side of the '
                         '--vector-int comparison')
    ap.add_argument('--ndk', default=os.environ.get('ANDROID_SDK_ROOT', '/opt/android-sdk'))
    ap.add_argument('--host-project', default=str(Path(__file__).resolve().parent.parent))
    ap.add_argument('--se64-host', default=str(Path(__file__).resolve().parent),
                    help='host path of the se64 tree to include (a worktree for candidate builds)')
    ap.add_argument('--se64-cont', default='/p/tools/se64')
    ap.add_argument('--call-check-split', action='store_true',
                    help='emit the NT->NT return checks with --call-check-split (ntcall1)')
    ap.add_argument('--inline-leaves', type=int, default=0,
                    help='emit call6 with --inline-leaves BUDGET (ntinline1): the leaf is inlined')
    a = ap.parse_args()
    if a.inline_leaves:
        import native_tier64 as _N
        _N.G['inline_budget'] = a.inline_leaves
    if a.call_check_split:
        import native_tier64 as _N
        _N.G['call_check_split'] = True
    work = Path(a.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    proj = Path(__file__).resolve().parent.parent
    rel = work.relative_to(proj)
    modes = (0, 1, 2) if a.direct_imports else (0, 1)
    installs = {2: (0, 1)} if a.direct_imports else {}
    if a.abi_v2:
        modes, installs = (4, 5), {}
    results = {}
    if a.vector_fp or a.vector_int:
        # the variant header shadows the repo header: quote-includes resolve to the
        # including file's directory (the work dir) first
        import native_tier64 as N
        from collections import Counter
        (work / 'native_tier64.h').write_text(
            N.header64((HERE / 'runtime.h').read_text(), vector_fp=a.vector_fp,
                       vector_int=a.vector_int))
        if a.vector_fp:
            N.G['vector_fp'] = True   # the emitted bodies must use the fast path too
        if a.vector_int:
            N.G['vector_int'] = True
            N.G['vint_stats'] = Counter()
    iters = (500, 1000) if a.vec_kernel else (1000, 2000)
    for n in iters:
        src = work / f'bench{n}.c'
        pre = '#define NT_FN __attribute__((noinline))\n#include "native_tier64.h"\n'
        if a.vec_kernel:
            pre += ('#include "minmaxps64.h"\n#include "cmpps64.h"\n#include "movmskpd64.h"\n'
                    '#include "minmaxsd64.h"\n#include "approx_zen4_table64.h"\n')
        if a.direct_imports:
            pre += '#include "nt_import_table64.h"\n'
        gen = (generate_fp(n) if (a.vector_fp or a.fp_kernel)
               else generate_vec(n) if a.vec_kernel
               else generate_abi2(n) if a.abi_v2
               else generate(n, direct_imports=a.direct_imports))
        src.write_text(pre + gen + HARNESS)
        # stage the source + every header it includes (the repo header, or the variant
        # written above) and compile inside the container; the NDK bind mount is stable
        stage = stage_headers(Path(a.se64_host),
                              ['native_tier64.h'] + (['minmaxps64.h', 'cmpps64.h', 'movmskpd64.h',
                                                      'minmaxsd64.h', 'approx_zen4_table64.h']
                                                     if a.vec_kernel else []))
        if a.vector_fp or a.vector_int:
            stage['native_tier64.h'] = (work / 'native_tier64.h').read_bytes()  # variant
        stage[f'bench{n}.c'] = src.read_bytes()
        stage['nt_import_table64.h'] = (Path(a.se64_host) / 'nt_import_table64.h').read_bytes()
        cc = ('/sdk/ndk/27.2.12479018/toolchains/llvm/prebuilt/linux-x86_64/bin/clang --target=aarch64-linux-android33 '
              '-O2 -static -ffp-contract=off -march=armv8.2-a+lse -Wno-unused-label -Wno-unused-variable '
              f'-I. -DSE64_TAIL_TRAMPOLINE=1 bench{n}.c -o bench{n}')
        r = docker_stage_run(stage, f'mkdir -p /w && cd /w && tar xf - && {cc} 1>&2 && tar cf - bench{n}',
                             binds=[f'{a.ndk}:/sdk:ro'])
        if r.returncode != 0:
            sys.stderr.write(r.stderr.decode(errors='replace'))
            raise SystemExit(f'bench{n} build failed')
        untar_into(r.stdout, work)
        modes = (3,) if (a.vector_fp or a.fp_kernel) else ((6, 7, 8, 9, 10, 11, 12) if a.vec_kernel else modes)
        for mode in modes:
            for inst in installs.get(mode, (0,)):
                tag = f'{n}-{mode}' + (f'-i{inst}' if installs.get(mode) else '')
                args_ = [str(mode)] + ([str(inst)] if installs.get(mode) else [])
                qcmd = ('mkdir -p /w && cd /w && tar xf - && /usr/bin/qemu-aarch64-static '
                        f'-d in_asm,exec,nochain -D /w/q{tag}.log ./bench{n} {" ".join(args_)} 1>&2'
                        f'; rc=$?; tar cf - -C /w q{tag}.log; exit $rc')
                r = docker_stage_run({f'bench{n}': (work / f'bench{n}').read_bytes()}, qcmd,
                                     image='multiarch/qemu-user-static', entrypoint='/bin/sh')
                if r.returncode != 0:
                    sys.stderr.write(r.stdout[:200].decode(errors='replace'))
                    raise SystemExit(f'bench{n} run failed')
                untar_into(r.stdout, work)
                out_log = work / f'q{tag}.log'
                results[tag] = (count(out_log), '')
    out = {'vector_fp': bool(a.vector_fp), 'runs': dict(results)}
    if a.vector_fp or a.fp_kernel:
        out['vfp8_arm_per_iteration'] = (results['2000-3'][0] - results['1000-3'][0]) / 1000
        out['vfp8_guest_ops_per_iteration'] = 9
    if a.vec_kernel:
        out['vec_kernels'] = {}
        ref = pref = None
        for mode, (off, span, name, ops, sink) in _VEC_KERNELS.items():
            real_ops = _vec_ops(mode)
            per_iter = (results[f'{iters[1]}-{mode}'][0] - results[f'{iters[0]}-{mode}'][0]) / (iters[1] - iters[0])
            n_op = sum(1 for _, n in ops if not n.endswith('_sink') and '_dup' not in n
                       and n != 'load' and n != 'movaps_ref')
            if name == 'k_ref':
                ref = per_iter
            if name == 'k_permref':
                pref = per_iter
            out['vec_kernels'][name] = {
                'arm_per_iteration': per_iter, 'ops': n_op,
                'arm_per_op': per_iter / n_op if n_op else per_iter,
                'op_names': [n for _, n in real_ops]}
        # net of the shared prologue + store-sink + loop overhead (measured by k_ref)
        for name, k in out['vec_kernels'].items():
            if name in ('k_ref', 'k_permref') or not k['ops']:
                continue
            if name == 'k_perm' and pref is not None:
                k['ref_overhead'] = pref
                k['arm_per_op_net'] = (k['arm_per_iteration'] - pref) / k['ops']
            elif ref is not None:
                k['ref_overhead'] = ref
                k['arm_per_op_net'] = (k['arm_per_iteration'] - ref) / k['ops']
    elif a.abi_v2:
        pass  # --abi-v2 runs only modes 4/5; the call6/loop4 pair is not generated there
    else:
        per_call6 = (results['2000-0'][0] - results['1000-0'][0]) / 1000
        per_loop4 = (results['2000-1'][0] - results['1000-1'][0]) / 1000
        out.update({'call6_arm_per_iteration': per_call6,
                    'loop4_arm_per_iteration': per_loop4,
                    'interior_arm_per_guest_instr': per_loop4 / 4,
                    'call_ret_arm': per_call6 - per_loop4})
    if a.abi_v2 and not a.vector_fp:
        v1 = (results['2000-4'][0] - results['1000-4'][0]) / 1000
        v2 = (results['2000-5'][0] - results['1000-5'][0]) / 1000
        out.update({'abi2_call6_v1_arm_per_iteration': v1,
                    'abi2_call6_v2_arm_per_iteration': v2,
                    'abi2_reload_skip_saving_arm': v1 - v2})
    if a.direct_imports and not a.vector_fp:
        fallback = (results['2000-2-i0'][0] - results['1000-2-i0'][0]) / 1000
        direct = (results['2000-2-i1'][0] - results['1000-2-i1'][0]) / 1000
        out.update({'imp8_fallback_arm_per_iteration': fallback,     # se_call stub floor
                    'imp8_direct_arm_per_iteration': direct,          # se64_nt_import64 -> se_imp
                    'imp8_mechanism_saving_arm': fallback - direct,
                    'imp8_note': 'the real se_call runs the whole Tier-0 dispatch chain; '
                                 'the stub here is only its floor'})
    print(json.dumps(out, indent=1))


if __name__ == '__main__':
    main()
