/* R21 se64-d3ddirect (dd) + se64-d3ddirect2 (dd2) + se64-ddcls3 (dd3):
 * the DIRECT D3D11 call path shared by the driver lane (dd_driver64.h) and the
 * bridge lane (d3d11/dd64.hpp, export se_d3d11_dd_serve2_64).
 *
 * Direct path: for a closed set of kind-1 (immediate context) slots — setters, draws,
 * OMSetBlendState, OMSetDepthStencilState, OMSetRenderTargets, RSSetViewports,
 * RSSetScissorRects, plus cls-3 Map (14) and Unmap (15) — in the steady BURST or HELD
 * turn state, the driver lane checks every precondition under which the old bracket's
 * effects collapse to "push the return address, serve, pop" (see dd_driver64.h),
 * takes bridge_lock and calls ONE bridge export that runs the method's lean block
 * verbatim WITHOUT a region-gate scope: every guest byte the method reads or writes
 * must lie in an identity window the driver validated against the registry write epoch
 * (with rw_mask bit set for writable spans: Map output & chunked buffer windows).
 *
 * Bridge lane return values:
 *   0                = served cls-1 method (rax=0, rip popped from [rsp], rsp+=8, c->error 0)
 *   SE64_DD_OK_UNMAP = served Unmap (slot 15) turn-free (driver updates unmap_fast & observed)
 *   SE64_DD_OK_MAP   = served Map (slot 14) turn-free (driver updates map_fast)
 *   SE64_DD_PARK     = native Map ran and parked into w->carry[10] (driver completes under turn)
 *   SE64_DD_DECLINE  = nothing done (any shape the lane does not handle -> old bracket)
 *   SE64_DD_MISS     = nothing done, a guest span lies outside w (miss_addr/miss_n/miss_rw -> learn + old bracket) */
#ifndef SE64_DD64_H
#define SE64_DD64_H
#include <stdint.h>
#define SE64_DD_OK_UNMAP 1
#define SE64_DD_OK_MAP   2
#define SE64_DD_PARK     3
#define SE64_DD_DECLINE (-2147483647-1)
#define SE64_DD_MISS (-2147483647)
#define SE64_DD_WINDOWS64 8u
typedef struct SeDdWin64 {
    unsigned n;            /* valid windows (1..SE64_DD_WINDOWS64) */
    uint32_t rw_mask;      /* bit i == 1 iff window i is writable identity */
    uint32_t miss_n;       /* MISS (or PARK chunk-learn): bytes of the span */
    uint32_t miss_rw;      /* MISS: 1 iff writable access was required */
    uint64_t miss_addr;    /* MISS (or PARK chunk-learn): first guest address of the span */
    uint64_t lo[SE64_DD_WINDOWS64], size[SE64_DD_WINDOWS64]; /* identity windows [lo, lo+size) */
    uint64_t carry[10];    /* PARK: parked Map carry[10] for se_d3d11_tf_map_complete64 */
} SeDdWin64;
/* Wave 39+41 (dd17/18+bfdd21/22+mn36/37): Fused multi-call direct D3D11 batching (1 brlock + 1 bridge call for 2..24 ops). */
#define SE64_DD_SLOT_BATCH64  120u
#define SE64_DD_BATCH_THUNK64 UINT64_C(0x7005001780)
#define SE64_DD_BATCH_MAX_OPS 64u
enum {
    SE64_DD_BOP_MAP      = 1u,  /* a1=res, a2=map_type(4|5), a3=out_mapped_va(16B) */
    SE64_DD_BOP_UNMAP    = 2u,  /* a1=res, a2=sub(0) */
    SE64_DD_BOP_VSCB1    = 3u,  /* a1=slot, a2=buf_guest (by value) */
    SE64_DD_BOP_PSCB1    = 4u,  /* a1=slot, a2=buf_guest (by value) */
    SE64_DD_BOP_IB       = 5u,  /* a1=ib_guest, a2=format, a3=offset */
    SE64_DD_BOP_VB0      = 6u,  /* a1=vb_guest, a2=stride, a3=offset (by value) */
    SE64_DD_BOP_DRAW_IDX = 7u,  /* a1=index_count, a2=start_index, a3=base_vertex */
    SE64_DD_BOP_VS_SH    = 8u,  /* a1=vs_guest */
    SE64_DD_BOP_PS_SH    = 9u,  /* a1=ps_guest */
    SE64_DD_BOP_PSSMP1   = 10u, /* a1=slot, a2=smp_guest (by value) */
    SE64_DD_BOP_PSSRV1   = 11u, /* a1=slot, a2=srv_guest (by value; NO dedup!) */
    SE64_DD_BOP_IL       = 12u, /* a1=il_guest */
    SE64_DD_BOP_TOPO     = 13u, /* a1=topology */
    SE64_DD_BOP_RS       = 14u, /* a1=rs_guest */
    SE64_DD_BOP_BLEND    = 15u, /* a1=blend_guest, a2=factor_va(16B|0), a3=sample_mask */
    SE64_DD_BOP_DS       = 16u, /* a1=ds_guest, a2=stencil_ref */
    SE64_DD_BOP_UPLOAD_CB= 17u, /* Wave 54 (bfdd28): atomic Map(DISCARD)+memcpy(src,cbytes)+Unmap (a1=res, a2=src_va, a3=cbytes) */
    SE64_DD_BOP_SCISSOR1 = 18u, /* Wave 59 (bfdd30): RSSetScissorRects(1, &r) (a1=left|(top<<32), a2=right|(bottom<<32)) */
    SE64_DD_BOP_UPLOAD_ZERO_CB = 19u /* Wave 68 (bfdd34): O(1) zero-CB dedup + Map(DISCARD)+memset(0,cbytes)+Unmap (a1=res, a3=cbytes) */
};
typedef struct SeDdBatchOp64 {
    uint32_t kind;
    uint32_t pad;
    uint64_t a1;
    uint64_t a2;
    uint64_t a3;
} SeDdBatchOp64;
/* Wave 74 (dxvk73 + bfdd38): Single-lock multi-op DXVK batch ABI (1 cross-DSO call + 1 LockContext per MultiBatch). */
enum {
    SE64_DXVK_CMD_UPLOAD_CB   = 1u,  /* p0=D3D11Buffer*, p1=src(or NULL for zero), u0=bytes */
    SE64_DXVK_CMD_VSCB1       = 2u,  /* u0=slot, p0=D3D11Buffer* */
    SE64_DXVK_CMD_PSCB1       = 3u,  /* u0=slot, p0=D3D11Buffer* */
    SE64_DXVK_CMD_PSSRV1      = 4u,  /* u0=slot, p0=D3D11ShaderResourceView* */
    SE64_DXVK_CMD_PSSMP1      = 5u,  /* u0=slot, p0=D3D11SamplerState* */
    SE64_DXVK_CMD_IB_VB0_DRAW = 6u,  /* p0=IB, p1=VB0, u0=flags(1=ib,2=vb0)|(fmt<<8), u1=ib_off, u2=vb_stride, u3=vb_off, u4=idx_cnt, u5=start_idx, i0=base_vtx */
    SE64_DXVK_CMD_IB          = 7u,  /* p0=IB, u0=fmt, u1=ib_off */
    SE64_DXVK_CMD_VB0         = 8u,  /* p0=VB0, u0=vb_stride, u1=vb_off */
    SE64_DXVK_CMD_VS_SH       = 9u,  /* p0=VS */
    SE64_DXVK_CMD_PS_SH       = 10u, /* p0=PS */
    SE64_DXVK_CMD_IL          = 11u, /* p0=IL */
    SE64_DXVK_CMD_TOPO        = 12u, /* u0=topo */
    SE64_DXVK_CMD_RS          = 13u, /* p0=RS */
    SE64_DXVK_CMD_DS          = 14u, /* p0=DS, u0=stencil_ref */
    SE64_DXVK_CMD_SCISSOR1    = 15u, /* u0=left, u1=top, u2=right, u3=bottom */
    SE64_DXVK_CMD_BLEND       = 16u  /* p0=BlendState*, u0..u3=factor_bits, u4=sample_mask, u5=has_factor */
};
typedef struct Se64DxvkCmd64 {
    uint32_t kind;
    uint32_t u0;
    uint32_t u1;
    uint32_t u2;
    uint32_t u3;
    uint32_t u4;
    uint32_t u5;
    int32_t  i0;
    void *p0;
    const void *p1;
} Se64DxvkCmd64;
/* host pointer of [a,a+n) if one window covers it (identity: the pointer IS the guest address), else record
 * the miss and return 0. n >= 1. */
static inline __attribute__((always_inline)) const uint8_t *se64_dd_span64(SeDdWin64 *w, uint64_t a, uint64_t n) {
    const unsigned wn = w->n;
    if (__builtin_expect(wn > 0u, 1)) {
        const uint64_t sz0 = w->size[0];
        if (__builtin_expect(n <= sz0 && (a - w->lo[0]) <= sz0 - n, 1)) return (const uint8_t *)(uintptr_t)a;
        for (unsigned i = 1u; i < wn; ++i) {
            const uint64_t d = a - w->lo[i];
            if (d < w->size[i] && n <= w->size[i] - d) return (const uint8_t *)(uintptr_t)a;
        }
    }
    w->miss_addr = a; w->miss_n = (uint32_t)n; w->miss_rw = 0u;
    return 0;
}
/* Wave 9: same-window hint variant for multi-array calls (e.g. IASetVertexBuffers buffers/strides/offsets).
 * Checks w->lo[*hint] first so subsequent arrays in the same heap/BSS window hit in 1 check instead of rescanning. */
static inline __attribute__((always_inline)) const uint8_t *se64_dd_span_hint64(SeDdWin64 *w, uint64_t a, uint64_t n, unsigned *hint) {
    const unsigned wn = w->n;
    if (__builtin_expect(wn > 0u, 1)) {
        const unsigned h = *hint;
        if (__builtin_expect(h < wn, 1)) {
            const uint64_t szh = w->size[h];
            if (__builtin_expect(n <= szh && (a - w->lo[h]) <= szh - n, 1)) return (const uint8_t *)(uintptr_t)a;
        }
        for (unsigned i = 0u; i < wn; ++i) {
            if (i == h) continue;
            const uint64_t sz = w->size[i];
            if (n <= sz && (a - w->lo[i]) <= sz - n) { *hint = i; return (const uint8_t *)(uintptr_t)a; }
        }
    }
    w->miss_addr = a; w->miss_n = (uint32_t)n; w->miss_rw = 0u;
    return 0;
}
/* writable host pointer of [a,a+n) if a WRITABLE window covers it, else record the rw miss and return 0. n >= 1. */
static inline __attribute__((always_inline)) uint8_t *se64_dd_span_rw64(SeDdWin64 *w, uint64_t a, uint64_t n) {
    const uint32_t rw = w->rw_mask;
    const unsigned wn = w->n;
    if (__builtin_expect((rw & 1u) && wn > 0u, 1)) {
        const uint64_t sz0 = w->size[0];
        if (n <= sz0 && (a - w->lo[0]) <= sz0 - n) return (uint8_t *)(uintptr_t)a;
    }
    uint32_t m = rw & (wn >= 32u ? ~UINT32_C(0) : ((UINT32_C(1) << wn) - 1u)) & ~UINT32_C(1);
    while (m) {
        const unsigned i = (unsigned)__builtin_ctz(m);
        m &= m - 1u;
        const uint64_t sz = w->size[i];
        if (n <= sz && (a - w->lo[i]) <= sz - n) return (uint8_t *)(uintptr_t)a;
    }
    w->miss_addr = a; w->miss_n = (uint32_t)n; w->miss_rw = 1u;
    return 0;
}
/* Wave 10: hinted writable span check for Map chunk slices (checks *hint first, then only rw_mask bits via ctz). */
static inline __attribute__((always_inline)) uint8_t *se64_dd_span_rw_hint64(SeDdWin64 *w, uint64_t a, uint64_t n, uint8_t *hint) {
    const unsigned wn = w->n;
    const uint32_t rw = w->rw_mask & (wn >= 32u ? ~UINT32_C(0) : ((UINT32_C(1) << wn) - 1u));
    const unsigned h = *hint;
    if (__builtin_expect(h < wn && ((rw >> h) & 1u), 1)) {
        const uint64_t szh = w->size[h];
        if (__builtin_expect(n <= szh && (a - w->lo[h]) <= szh - n, 1)) return (uint8_t *)(uintptr_t)a;
    }
    uint32_t m = rw & ~(h < 32u ? (UINT32_C(1) << h) : UINT32_C(0));
    while (m) {
        const unsigned i = (unsigned)__builtin_ctz(m);
        m &= m - 1u;
        const uint64_t sz = w->size[i];
        if (n <= sz && (a - w->lo[i]) <= sz - n) { *hint = (uint8_t)i; return (uint8_t *)(uintptr_t)a; }
    }
    w->miss_addr = a; w->miss_n = (uint32_t)n; w->miss_rw = 1u;
    return 0;
}
/* the covered slot set as literal masks (C users: the driver lane); the C++ block below recomputes them.
 * Includes cls-1 (40 slots: + ClearRenderTargetView 50, ClearDepthStencilView 53) + cls-3 Map/Unmap (slots 14, 15). */
#define SE64_DD_MASK_CLS1_LO64 UINT64_C(0xf824381b87ff3f80)
#define SE64_DD_MASK_LO64 UINT64_C(0xf824381b87ffff80)
#define SE64_DD_MASK_HI64 UINT64_C(0xef)
static inline int se64_dd_slot_covered64(unsigned s) {
    return s < 64 ? (int)((SE64_DD_MASK_LO64 >> s) & 1u) : s < 128 ? (int)((SE64_DD_MASK_HI64 >> (s - 64)) & 1u) : 0;
}
static inline int se64_dd_slot_cls1_covered64(unsigned s) {
    return s < 64 ? (int)((SE64_DD_MASK_CLS1_LO64 >> s) & 1u) : s < 128 ? (int)((SE64_DD_MASK_HI64 >> (s - 64)) & 1u) : 0;
}
static inline int se64_dd_slot_is_cls3_64(unsigned s) {
    return s == 14u || s == 15u;
}
#ifdef __cplusplus
/* covered kind-1 slots: the 29 bfl slots + Draw/DrawIndexed (13/12), DrawIndexedInstanced/DrawInstanced
 * (20/21), OMSetBlendState (35), OMSetDepthStencilState (36), OMSetRenderTargets (33), RSSetViewports (44),
 * RSSetScissorRects (45), ClearRenderTargetView (50), ClearDepthStencilView (53), plus cls-3 Map/Unmap (14/15). */
static constexpr unsigned se64_dd_slot_list64[] = {7,16,22,62,66,71,8,25,31,59,63,67,10,26,32,61,65,70,9,11,69,23,60,64,
                                                   17,43,24,18,19,12,13,20,21,35,36,33,44,45,50,53,14,15};
static constexpr uint64_t se64_dd_mask64(unsigned half) {
    uint64_t m = 0;
    for (unsigned s : se64_dd_slot_list64) if (s / 64 == half) m |= UINT64_C(1) << (s % 64);
    return m;
}
static constexpr uint64_t se64_dd_mask_lo64 = se64_dd_mask64(0), se64_dd_mask_hi64 = se64_dd_mask64(1);
static_assert(se64_dd_mask64(2) == 0, "covered slots < 128");
static_assert(se64_dd_mask_lo64 == SE64_DD_MASK_LO64 && se64_dd_mask_hi64 == SE64_DD_MASK_HI64, "literal masks == slot list");
static_assert((SE64_DD_MASK_CLS1_LO64 | (UINT64_C(1) << 14) | (UINT64_C(1) << 15)) == SE64_DD_MASK_LO64, "cls1 + cls3 == full mask");
#endif
#endif
