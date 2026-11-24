#!/usr/bin/env python3
"""Synthetic (non-game) fixture builder for the fn_replay64 contract.

Builds in one output directory:
  image.bin   - synthetic x86-64 code at 0x140000000 (no original bytes)
  rw.sections - empty RW hole list
  capsules.bin- hand-computed fn_capture64.h-format rows
  minibundle.so - Tier-0 body bundle with matching bodies (pinned image hash
                is a public constant from body_bundle64.h; no game data)

Functions (entry, code, semantics):
  A 0x140001000  mov rax,[rcx]; add [rcx],rdx; ret   -> equal row (page+flags)
  B 0x140001010  add rcx,0x1000; call A; add rax,1; ret -> equal (nested call)
  C 0x140001030  addpd xmm0,[rcx]; ret               -> equal (xmm compare)
  D 0x140001050  mov rax,[rcx]; ret                  -> row flagged IMPORT -> invalid
  E 0x140001060  mov rax,[0x123456789000]; ret       -> native SIGSEGV -> native-fault
  F 0x140001070  same code as A; bundle body sets WRONG flags -> mismatch(flags)
  G 0x140001080  ret; bundle body loads unmapped -> stop
  H 0x140001090  same code as A; capsule page set contains the import-slot
                 page 0x141750000 (acosf slot 0x141750e38, GCT slot
                 0x141750518). Under SE64_REPLAY_IMPORTS=1 the native way
                 patches those two slots in its mapping with host thunk
                 pointers: the row must stay EQUAL (slot bytes are harness
                 plumbing) - capsules-imports.bin, checked by
                 check_fn_replay64.py.
  I 0x1400010a0  same code as A; capsule flagged TRUNC (fn_capture64.h
                 SE_FN_FLAG_TRUNC64, header flag 2): the page set is known
                 incomplete, so the row must classify INVALID even though the
                 captured subset alone would compare equal.
  J 0x1400010b0  jmp A (a function that ENDS in a tail call). Bodies built
                 with the tail trampoline return SE_TAIL_PENDING + c->rip=A
                 from se_tail instead of nesting a host frame, so the replay
                 root must re-dispatch (like runtime.h se_call) or the row
                 would classify as a harness stop. minibundle.c is compiled
                 with -DSE64_TAIL_TRAMPOLINE=1 for this row.
"""
import os, struct, sys

OUT = sys.argv[1] if len(sys.argv) > 1 else "."
IMAGE_SHA = "9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f"
RUNTIME_SHA = "f" * 64
SOURCE_SHA = "0" * 64
BASE = 0x140000000
A, B, C, D, E, F, G, H, I, J = (0x140001000, 0x140001010, 0x140001030,
                              0x140001050, 0x140001060, 0x140001070,
                              0x140001080, 0x140001090, 0x1400010a0,
                              0x1400010b0)
DATA, STACK, TEB = 0x300000000, 0x200000000, 0x400000000
GUEST_STACK_RSP = STACK + 0x800 - 8          # return slot of the outer extent
# fn_replay64.c patches these two slots in the image for the native way; the
# synthetic image must therefore extend past them.
ACOSF_SLOT, GCT_SLOT = 0x141750e38, 0x141750518
IMAGE_SIZE = ((ACOSF_SLOT + 8 - BASE + 0xFFF) & ~0xFFF)

def x86_fn_a():
    # 48 8b 01           mov rax,[rcx]
    # 48 01 11           add [rcx],rdx
    # c3                 ret
    return bytes.fromhex("488b01480111c3")

def x86_fn_b(call_target):
    # 48 83 c1 10          add rcx,0x10     (stays inside the captured page)
    # e8 rel32             call A
    # 48 83 c0 01          add rax,1
    # c3                   ret
    after = B + 4 + 5
    rel = call_target - after
    return bytes.fromhex("4883c110") + b"\xe8" + struct.pack("<i", rel) + \
           bytes.fromhex("4883c001c3")

def x86_fn_c():
    # 66 0f 58 01        addpd xmm0,[rcx]   (operand 16 bytes: addpd is 66 0F 58 /r m128)
    # c3                 ret
    return bytes.fromhex("660f5801c3")

def x86_fn_d():
    # 48 8b 01  c3
    return bytes.fromhex("488b01c3")

def x86_fn_e():
    # 48 b8 00 90 78 56 34 12 00 00  mov rax,0x123456789000
    # 48 8b 00                       mov rax,[rax]   (unmapped -> SIGSEGV)
    # c3                             ret
    return b"\x48\xb8" + struct.pack("<Q", 0x123456789000) + b"\x48\x8b\x00\xc3"

def x86_ret():
    return b"\xc3"

def x86_fn_j(target):
    # e9 rel32   jmp A  (tail call: A's ret returns to J's caller)
    rel = target - (J + 5)
    return b"\xe9" + struct.pack("<i", rel)

def build_image():
    img = bytearray(IMAGE_SIZE)
    def put(addr, code):
        img[addr - BASE:addr - BASE + len(code)] = code
    put(A, x86_fn_a())
    put(B, x86_fn_b(A))
    put(C, x86_fn_c())
    put(D, x86_fn_d())
    put(E, x86_fn_e())
    put(F, x86_fn_a())           # identical semantics to A
    put(G, x86_ret())
    put(H, x86_fn_a())           # identical semantics to A
    put(I, x86_fn_a())           # identical semantics to A, TRUNC-flagged row
    put(J, x86_fn_j(A))          # tail jump to A
    return bytes(img)

def state(r=None, xmm0=None, rip=0, flags=0x202, mxcsr=0x1F80, code=0):
    r = r or [0] * 16
    st = struct.pack("<16Q", *r)
    x = bytearray(256)
    if xmm0 is not None:
        x[0:16] = xmm0
    st += bytes(x)
    st += struct.pack("<QQII", rip, flags, mxcsr, code)
    # layout: r[16]=128, xmm=256, rip u64, flags u64, mxcsr u32, code u32 -> 408
    assert len(st) == 408, len(st)
    return st

def page(addr, data, readable=1, post=None):
    data = data.ljust(4096, b"\x00")
    post = (post if post is not None else data).ljust(4096, b"\x00")
    return struct.pack("<QQ", addr, readable) + data + (post if readable else b"")

def row(entry, ret, rsp, pre, post, flags, pages, serial, entry_steps=1,
        exit_steps=2, defined=2261, child_steps=0):
    h = struct.pack("<16Q", 0x5345464E43415031, serial, entry, flags,
                    len(pages), entry_steps, exit_steps, TEB, defined, ret,
                    rsp, 0, 0, 0, child_steps, 0)
    return h + pre + post + b"".join(pages)

def build_capsules():
    rows = []
    ser = 0
    data_pre = bytearray(4096)
    data_pre[0x100:0x108] = struct.pack("<Q", 7)      # [rcx] initial value
    pd = bytes(data_pre)

    def stack_page(rets):
        s = bytearray(4096)
        for off, val in rets:
            s[off:off + 8] = struct.pack("<Q", val)
        return bytes(s)

    # ---- A: equal. rdx=2, [rcx]=7 -> rax=7, [rcx]=9, flags PF (even parity)
    ret_a = A + 7
    r = [0] * 16
    r[1] = DATA + 0x100           # rcx
    r[2] = 2                      # rdx
    r[4] = GUEST_STACK_RSP
    r[8] = 0x1234                 # r8 untouched marker
    pre = state(r=r, rip=A, flags=0x202)
    post_r = list(r)
    post_r[0] = 7                 # rax
    post_r[4] = GUEST_STACK_RSP + 8
    # add 7+2=9: CF0 PF1(even bits:9 has 2 bits) AF0 ZF0 SF0 OF0 -> flags 0x206
    post = state(r=post_r, rip=ret_a, flags=0x206)
    data_post = bytearray(data_pre)
    data_post[0x100:0x108] = struct.pack("<Q", 9)
    rows.append(row(A, ret_a, GUEST_STACK_RSP, pre, post, 0, [
        page(DATA, pd, 1, bytes(data_post)),
        page(STACK, stack_page([(0x7F8, ret_a)])),
        page(TEB, bytes(4096))], ser)); ser += 1

    # ---- B: equal, nested call. B adds 0x10 to rcx first, so A operates on
    # DATA+0x110 (value 0; rdx=2 -> [rcx]=2, rax=0), then rax+=1 -> 1.
    ret_b = B + 14                # byte after the whole B body
    inner_ret = B + 9             # address after `call A`
    r = [0] * 16
    r[1] = DATA + 0x100
    r[2] = 2
    r[4] = GUEST_STACK_RSP
    pre = state(r=r, rip=B, flags=0x202)
    post_r = list(r)
    post_r[0] = 1
    post_r[1] = DATA + 0x110
    post_r[4] = GUEST_STACK_RSP + 8
    # inner add: 0+2=2 -> PF1 -> 0x204 ; outer add rax(0)+1=1 -> PF0 -> 0x202
    post = state(r=post_r, rip=ret_b, flags=0x202)
    data_post_b = bytearray(data_pre)
    data_post_b[0x110:0x118] = struct.pack("<Q", 2)
    sp = bytearray(4096)
    sp[0x7F8:0x800] = struct.pack("<Q", ret_b)   # B's return slot
    # A's return slot (pushed by call) at rsp-8 during A: GUEST_STACK_RSP-8
    sp[0x7F0:0x7F8] = struct.pack("<Q", inner_ret)
    rows.append(row(B, ret_b, GUEST_STACK_RSP, pre, post, 0, [
        page(DATA, pd, 1, bytes(data_post_b)),
        page(STACK, bytes(sp)),
        page(TEB, bytes(4096))], ser, child_steps=1)); ser += 1

    # ---- C: equal, xmm. addpd xmm0, [rcx]
    ret_c = C + 5
    lane0 = struct.pack("<d", 1.5)
    lane1 = struct.pack("<d", -0.25)
    xm = bytearray(256)
    xm[0:8] = lane0
    xm[8:16] = lane1
    r = [0] * 16
    r[1] = DATA + 0x100
    r[4] = GUEST_STACK_RSP
    pre = state(r=r, xmm0=bytes(xm[0:16]), rip=C, flags=0x202)
    add0 = struct.pack("<d", 3.25)
    add1 = struct.pack("<d", -0.125)
    xm2 = bytearray(xm)
    xm2[0:8] = struct.pack("<d", 1.5 + 3.25)
    xm2[8:16] = struct.pack("<d", -0.25 + -0.125)
    post_r = list(r)
    post_r[4] = GUEST_STACK_RSP + 8
    post = state(r=post_r, xmm0=bytes(xm2[0:16]), rip=ret_c, flags=0x202)
    cdata = bytearray(data_pre)
    cdata[0x100:0x110] = add0 + add1
    rows.append(row(C, ret_c, GUEST_STACK_RSP, pre, post, 0, [
        page(DATA, bytes(cdata), 1, bytes(cdata)),   # operands live in pre
        page(STACK, stack_page([(0x7F8, ret_c)])),
        page(TEB, bytes(4096))], ser)); ser += 1

    # ---- D: import-flagged row -> invalid without replay
    ret_d = D + 4
    r = [0] * 16
    r[1] = DATA + 0x100
    r[4] = GUEST_STACK_RSP
    pre = state(r=r, rip=D, flags=0x202)
    post_r = list(r); post_r[0] = 7; post_r[4] = GUEST_STACK_RSP + 8
    rows.append(row(D, ret_d, GUEST_STACK_RSP, pre,
                    state(r=post_r, rip=ret_d, flags=0x206), 1, [
        page(DATA, pd), page(STACK, stack_page([(0x7F8, ret_d)])),
        page(TEB, bytes(4096))], ser)); ser += 1

    # ---- E: native fault (read of unmapped 0x123456789000)
    ret_e = E + 15
    r = [0] * 16
    r[4] = GUEST_STACK_RSP
    pre = state(r=r, rip=E, flags=0x202)
    rows.append(row(E, ret_e, GUEST_STACK_RSP, pre,
                    state(r=r, rip=ret_e), 0, [
        page(STACK, stack_page([(0x7F8, ret_e)])),
        page(TEB, bytes(4096))], ser)); ser += 1

    # ---- F: code identical to A, bundle body sets WRONG flags (ZF) -> mismatch
    ret_f = F + 7
    r = [0] * 16
    r[1] = DATA + 0x100
    r[2] = 2
    r[4] = GUEST_STACK_RSP
    pre = state(r=r, rip=F, flags=0x202)
    post_r = list(r); post_r[0] = 7; post_r[4] = GUEST_STACK_RSP + 8
    rows.append(row(F, ret_f, GUEST_STACK_RSP, pre,
                    state(r=post_r, rip=ret_f, flags=0x206), 0, [
        page(DATA, pd), page(STACK, stack_page([(0x7F8, ret_f)])),
        page(TEB, bytes(4096))], ser)); ser += 1

    # ---- G: native returns at once; bundle body stops (unmapped load) -> stop
    ret_g = G + 1
    r = [0] * 16
    r[1] = DATA + 0x100
    r[4] = GUEST_STACK_RSP
    pre = state(r=r, rip=G, flags=0x202)
    post_r = list(r); post_r[4] = GUEST_STACK_RSP + 8
    rows.append(row(G, ret_g, GUEST_STACK_RSP, pre,
                    state(r=post_r, rip=ret_g), 0, [
        page(DATA, pd), page(STACK, stack_page([(0x7F8, ret_g)])),
        page(TEB, bytes(4096))], ser)); ser += 1

    # ---- I: TRUNC-flagged capsule (incomplete page set). The captured subset
    # alone would compare equal (code/semantics are A's), but the row must
    # classify INVALID: a byte comparison over a known-incomplete page set
    # proves nothing.
    ret_i = I + 7
    r = [0] * 16
    r[1] = DATA + 0x100
    r[2] = 2
    r[4] = GUEST_STACK_RSP
    pre = state(r=r, rip=I, flags=0x202)
    post_r = list(r)
    post_r[0] = 7
    post_r[4] = GUEST_STACK_RSP + 8
    rows.append(row(I, ret_i, GUEST_STACK_RSP, pre,
                    state(r=post_r, rip=ret_i, flags=0x206), 2, [
        page(DATA, pd, 1, bytes(data_post)),
        page(STACK, stack_page([(0x7F8, ret_i)])),
        page(TEB, bytes(4096))], ser)); ser += 1

    # ---- J: function that ends in a tail call (jmp A). The bundle body for J
    # is compiled with the tail trampoline and returns SE_TAIL_PENDING with
    # c->rip=A; the replay root must re-dispatch to body_a, then the row is
    # EQUAL (native: jmp A, A's ret pops J's caller slot).
    ret_j = J + 5
    r = [0] * 16
    r[1] = DATA + 0x100
    r[2] = 2
    r[4] = GUEST_STACK_RSP
    pre = state(r=r, rip=J, flags=0x202)
    post_r = list(r)
    post_r[0] = 7
    post_r[4] = GUEST_STACK_RSP + 8
    rows.append(row(J, ret_j, GUEST_STACK_RSP, pre,
                    state(r=post_r, rip=ret_j, flags=0x206), 0, [
        page(DATA, pd, 1, bytes(data_post)),
        page(STACK, stack_page([(0x7F8, ret_j)])),
        page(TEB, bytes(4096))], ser)); ser += 1
    return rows


def build_import_capsules(rows):
    """Row H: A's semantics, capsule page set contains the import-slot page.

    Under SE64_REPLAY_IMPORTS=1 the native way patches the acosf slot
    (0x141750e38) and, because the TEB page is present, the GCT slot
    (0x141750518) with host thunk pointers; Tier-0 keeps the guest values.
    The slot bytes are harness plumbing: the row must classify equal.
    """
    def stack_page(rets):
        s = bytearray(4096)
        for off, val in rets:
            s[off:off + 8] = struct.pack("<Q", val)
        return bytes(s)

    ser = 100
    ret_h = H + 7
    r = [0] * 16
    r[1] = DATA + 0x100
    r[2] = 2
    r[4] = GUEST_STACK_RSP
    pre = state(r=r, rip=H, flags=0x202)
    post_r = list(r)
    post_r[0] = 7
    post_r[4] = GUEST_STACK_RSP + 8
    pd_h = bytearray(4096)
    pd_h[0x100:0x108] = struct.pack("<Q", 7)      # [rcx] initial value
    data_post = bytearray(pd_h)
    data_post[0x100:0x108] = struct.pack("<Q", 9)
    slot_page = bytearray(4096)
    slot_page[0x10:0x18] = struct.pack("<Q", 0x140001f00)   # guest-style table
    return rows + [row(H, ret_h, GUEST_STACK_RSP, pre,
                       state(r=post_r, rip=ret_h, flags=0x206), 0, [
        page(DATA, bytes(pd_h), 1, bytes(data_post)),
        page(STACK, stack_page([(0x7F8, ret_h)])),
        page(TEB, bytes(4096)),
        page(ACOSF_SLOT & ~0xFFF, bytes(slot_page))], ser)]

BUNDLE_C = r'''
/* Synthetic mini Tier-0 bundle: bodies mirror the synthetic image exactly.
 * The pinned image hash is a public constant (body_bundle64.h); no game data
 * is embedded. Bodies use runtime.h helpers, so flags follow x86 semantics. */
#include "body_bundle64.h"
#include <stdint.h>

#define A UINT64_C(0x140001000)
#define B UINT64_C(0x140001010)
#define C UINT64_C(0x140001030)
#define D UINT64_C(0x140001050)
#define E UINT64_C(0x140001060)
#define F UINT64_C(0x140001070)
#define G UINT64_C(0x140001080)
#define H UINT64_C(0x140001090)
#define I UINT64_C(0x1400010a0)
#define J UINT64_C(0x1400010b0)
#define IMAGE_SHA "9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f"
#define RUNTIME_SHA "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
#define SOURCE_SHA  "0000000000000000000000000000000000000000000000000000000000000000"

static uint64_t ret_of(SeCpu *c) {           /* pop the return address */
    uint64_t ret = se_load(c, c->r[4], 8);
    c->r[4] += 8;
    return ret;
}

static int body_a(SeCpu *c) {                /* mov rax,[rcx]; add [rcx],rdx */
    uint64_t v = se_load(c, c->r[1], 8);
    c->r[0] = v;
    uint64_t sum = se_add(c, v, c->r[2], 64);
    se_store(c, c->r[1], sum, 8);
    c->rip = ret_of(c);
    return 0;
}

static int body_b(SeCpu *c) {                /* add rcx,0x10; call A; add rax,1 */
    uint64_t ret = se_load(c, c->r[4], 8);
    c->r[1] += 0x10;
    c->r[4] -= 8;
    se_store(c, c->r[4], B + 9, 8);          /* call pushes ITS resume slot */
    int rc = c->dispatch(c, A);              /* body_a pops and sets rip */
    if (rc) return rc;
    c->r[0] = se_add(c, c->r[0], 1, 64);
    c->r[4] += 8;                            /* own return pop */
    c->rip = ret;
    return 0;
}

static int body_c(SeCpu *c) {                /* addpd xmm0,[rcx] */
    const uint8_t *p = se_ptr(c, c->r[1], 16, 0);
    if (!p || c->error) return c->error ? c->error : SE_MEMORY;
    for (unsigned i = 0; i < 2; ++i) {
        double x, y;
        memcpy(&x, c->xmm[0] + i * 8, 8);
        memcpy(&y, p + i * 8, 8);
        x += y;
        memcpy(c->xmm[0] + i * 8, &x, 8);
    }
    c->rip = ret_of(c);
    return 0;
}

static int body_d(SeCpu *c) {                /* IMPORT row: never replayed */
    (void)c; return SE_TARGET;
}

static int body_e(SeCpu *c) {                /* native-fault row: not reached */
    (void)c; return SE_TARGET;
}

static int body_f(SeCpu *c) {                /* like A but WRONG flags (ZF) */
    uint64_t v = se_load(c, c->r[1], 8);
    c->r[0] = v;
    uint64_t sum = se_add(c, v, c->r[2], 64);
    se_store(c, c->r[1], sum, 8);
    c->flags = (c->flags & ~(uint64_t)ARITH) | ZF;   /* deliberate mismatch */
    c->rip = ret_of(c);
    return 0;
}

static int body_g(SeCpu *c) {                /* stops: unmapped load */
    se_load(c, UINT64_C(0x999900000000), 8);
    return c->error;
}

static int body_h(SeCpu *c) {                /* H: same semantics as A */
    return body_a(c);
}

static int body_i(SeCpu *c) {                /* I: same semantics as A */
    return body_a(c);
}

static int body_j(SeCpu *c) {                /* J: jmp A (tail call). Under
                                                -DSE64_TAIL_TRAMPOLINE=1 this
                                                returns SE_TAIL_PENDING with
                                                c->rip=A; the replay root must
                                                re-dispatch to body_a. */
    return se_tail_static(c, A);
}

static const SeBodyAbi64 *abi_a(void){static SeBodyAbi64 x=SE_BODY_ABI_INIT64(A,IMAGE_SHA,RUNTIME_SHA,SOURCE_SHA);return &x;}
static const SeBodyAbi64 *abi_b(void){static SeBodyAbi64 x=SE_BODY_ABI_INIT64(B,IMAGE_SHA,RUNTIME_SHA,SOURCE_SHA);return &x;}
static const SeBodyAbi64 *abi_c(void){static SeBodyAbi64 x=SE_BODY_ABI_INIT64(C,IMAGE_SHA,RUNTIME_SHA,SOURCE_SHA);return &x;}
static const SeBodyAbi64 *abi_d(void){static SeBodyAbi64 x=SE_BODY_ABI_INIT64(D,IMAGE_SHA,RUNTIME_SHA,SOURCE_SHA);return &x;}
static const SeBodyAbi64 *abi_e(void){static SeBodyAbi64 x=SE_BODY_ABI_INIT64(E,IMAGE_SHA,RUNTIME_SHA,SOURCE_SHA);return &x;}
static const SeBodyAbi64 *abi_f(void){static SeBodyAbi64 x=SE_BODY_ABI_INIT64(F,IMAGE_SHA,RUNTIME_SHA,SOURCE_SHA);return &x;}
static const SeBodyAbi64 *abi_g(void){static SeBodyAbi64 x=SE_BODY_ABI_INIT64(G,IMAGE_SHA,RUNTIME_SHA,SOURCE_SHA);return &x;}
static const SeBodyAbi64 *abi_h(void){static SeBodyAbi64 x=SE_BODY_ABI_INIT64(H,IMAGE_SHA,RUNTIME_SHA,SOURCE_SHA);return &x;}
static const SeBodyAbi64 *abi_i(void){static SeBodyAbi64 x=SE_BODY_ABI_INIT64(I,IMAGE_SHA,RUNTIME_SHA,SOURCE_SHA);return &x;}
static const SeBodyAbi64 *abi_j(void){static SeBodyAbi64 x=SE_BODY_ABI_INIT64(J,IMAGE_SHA,RUNTIME_SHA,SOURCE_SHA);return &x;}

static const SeBodyBundleRecord64 records[] = {
    {A, IMAGE_SHA, SOURCE_SHA, abi_a, body_a},
    {B, IMAGE_SHA, SOURCE_SHA, abi_b, body_b},
    {C, IMAGE_SHA, SOURCE_SHA, abi_c, body_c},
    {D, IMAGE_SHA, SOURCE_SHA, abi_d, body_d},
    {E, IMAGE_SHA, SOURCE_SHA, abi_e, body_e},
    {F, IMAGE_SHA, SOURCE_SHA, abi_f, body_f},
    {G, IMAGE_SHA, SOURCE_SHA, abi_g, body_g},
    {H, IMAGE_SHA, SOURCE_SHA, abi_h, body_h},
    {I, IMAGE_SHA, SOURCE_SHA, abi_i, body_i},
    {J, IMAGE_SHA, SOURCE_SHA, abi_j, body_j},
};

const SeBodyBundleRecord64 *se_body_bundle_find64(uint64_t target) {
    for (unsigned i = 0; i < sizeof records / sizeof records[0]; ++i)
        if (records[i].target == target) return &records[i];
    return 0;
}
const SeBodyBundleRecord64 *se_body_bundle_find_label64(uint64_t label) {
    (void)label; return 0;
}
const char *se_body_bundle_runtime_sha256(void) { return RUNTIME_SHA; }
const char *se_body_bundle_identity64(void) { return "synthetic-fn-replay-fixture"; }
uint64_t se_body_bundle_nearest64(uint64_t target) {
    uint64_t best = 0;
    for (unsigned i = 0; i < sizeof records / sizeof records[0]; ++i)
        if (records[i].target <= target && records[i].target > best)
            best = records[i].target;
    return best;
}
size_t se_body_bundle_count64(void) { return sizeof records / sizeof records[0]; }
size_t se_body_bundle_label_count64(void) { return 0; }
'''

def main():
    os.makedirs(OUT, exist_ok=True)
    open(os.path.join(OUT, "image.bin"), "wb").write(build_image())
    open(os.path.join(OUT, "rw.sections"), "w").write("")
    rows = build_capsules()
    open(os.path.join(OUT, "capsules.bin"), "wb").write(b"".join(rows))
    open(os.path.join(OUT, "capsules-imports.bin"), "wb").write(
        b"".join(build_import_capsules(rows)))
    open(os.path.join(OUT, "minibundle.c"), "w").write(BUNDLE_C)
    print("fixture written to", OUT)

if __name__ == "__main__":
    main()
