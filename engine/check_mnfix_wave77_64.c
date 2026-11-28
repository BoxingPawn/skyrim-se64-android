/* Wave 77+78 HOST contract check:
 *  - K101: se64_mf_present_pacer_at64 & se64_mf_present_pacer_enabled_slow64 (0x140e46200)
 *          including Wave 78 UI::menuStack HUDMenu && !LoadingMenu boot/load guard!
 *  - K102: se64_mf_geom_group_render_fused_at64 (0x1414f2a40)
 *  - K103: se64_mf_shift_node_tree_at64 (0x1414cfa40)
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "nt_mnfix64.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)

static int g_pre_calls = 0, g_qpc_calls = 0, g_post_calls = 0, g_present_calls = 0;
static uint32_t g_present_sync = 0, g_present_flags = 99;
static uint64_t g_present_sc = 0;

static int fake_pre_fn(SeCpu *C) {
    ++g_pre_calls;
    CHECK(C->r[1] == 1u);
    uint64_t ra = *(uint64_t *)(uintptr_t)C->r[4];
    C->r[4] += 8u;
    C->rip = ra;
    return 0;
}
static int fake_qpc_fn(SeCpu *C) {
    ++g_qpc_calls;
    C->r[0] = UINT64_C(0x1122334455667788);
    uint64_t ra = *(uint64_t *)(uintptr_t)C->r[4];
    C->r[4] += 8u;
    C->rip = ra;
    return 0;
}
static int fake_post_fn(SeCpu *C) {
    ++g_post_calls;
    CHECK(C->r[1] == 1u);
    uint64_t ra = *(uint64_t *)(uintptr_t)C->r[4];
    C->r[4] += 8u;
    C->rip = ra;
    return 0;
}
static int fake_present_fn(SeCpu *C) {
    ++g_present_calls;
    g_present_sc = C->r[1];
    g_present_sync = (uint32_t)C->r[2];
    g_present_flags = (uint32_t)C->r[8];
    uint64_t ra = *(uint64_t *)(uintptr_t)C->r[4];
    C->r[4] += 8u;
    C->rip = ra;
    return 0;
}

static int g_fb_asnode_calls = 0, g_fb_asgeom_calls = 0;
static int fake_fb_asnode(SeCpu *C) {
    ++g_fb_asnode_calls;
    C->r[0] = 0u;
    uint64_t ra = *(uint64_t *)(uintptr_t)C->r[4];
    C->r[4] += 8u;
    C->rip = ra;
    return 0;
}
static int fake_fb_asgeom(SeCpu *C) {
    ++g_fb_asgeom_calls;
    C->r[0] = C->r[1]; /* return self as geometry */
    uint64_t ra = *(uint64_t *)(uintptr_t)C->r[4];
    C->r[4] += 8u;
    C->rip = ra;
    return 0;
}
static uint64_t g_fb_asnode_va = 0, g_fb_asgeom_va = 0;

static SeMfNtFn64 fake_lookup(uint64_t va) {
    if (va == UINT64_C(0x149000001)) return fake_present_fn;
    if (va && va == g_fb_asnode_va) return fake_fb_asnode;
    if (va && va == g_fb_asgeom_va) return fake_fb_asgeom;
    return NULL;
}
static int fake_bridge(SeCpu *C, uint64_t tgt, uint64_t ret_pc) {
    (void)C; (void)tgt; (void)ret_pc;
    return SE_TARGET;
}

/* K102 fakes */
static int g_gg_render_calls = 0;
static uint32_t g_gg_culls[4], g_gg_alphas[4], g_gg_enums[4];
static uint32_t *g_gg_bc0c_ptr = NULL;
static int g_gg_lock_calls = 0, g_gg_tid_calls = 0;

static int fake_gg_render(SeCpu *C) {
    CHECK(g_gg_render_calls < 4);
    g_gg_enums[g_gg_render_calls] = (uint32_t)C->r[2];
    g_gg_alphas[g_gg_render_calls] = (uint32_t)C->r[8];
    g_gg_culls[g_gg_render_calls] = *g_gg_bc0c_ptr;
    ++g_gg_render_calls;
    uint64_t ra = *(uint64_t *)(uintptr_t)C->r[4];
    C->r[4] += 8u;
    C->rip = ra;
    return 0;
}
static int fake_gg_lock(SeCpu *C) {
    ++g_gg_lock_calls;
    uint64_t out_va = C->r[1], lk_va = C->r[2];
    *(uint64_t *)(uintptr_t)out_va = lk_va;
    *(uint32_t *)(uintptr_t)lk_va = 0x777u;
    *(uint32_t *)(uintptr_t)(lk_va + 4u) = 1u;
    uint64_t ra = *(uint64_t *)(uintptr_t)C->r[4];
    C->r[4] += 8u;
    C->rip = ra;
    return 0;
}
static int fake_gg_get_tid(SeCpu *C) {
    ++g_gg_tid_calls;
    C->r[0] = 0x777u;
    uint64_t ra = *(uint64_t *)(uintptr_t)C->r[4];
    C->r[4] += 8u;
    C->rip = ra;
    return 0;
}
static int fake_noop(SeCpu *C) {
    uint64_t ra = *(uint64_t *)(uintptr_t)C->r[4];
    C->r[4] += 8u;
    C->rip = ra;
    return 0;
}

static float f32_at(const uint8_t *buf, size_t off) {
    float v = 0.0f;
    memcpy(&v, buf + off, 4u);
    return v;
}
static void set_f32(uint8_t *buf, size_t off, float v) {
    memcpy(buf + off, &v, 4u);
}

int main(void) {
    /* 1. Test K101 env gating */
    unsetenv("SE64_PRESENT_FPS_CAP");
    unsetenv("SE64_SKIP_GUEST_LIMITER");
    CHECK(se64_mf_present_pacer_enabled_slow64() == 0);
    setenv("SE64_PRESENT_FPS_CAP", "60", 1);
    CHECK(se64_mf_present_pacer_enabled_slow64() == 1);
    setenv("SE64_PRESENT_FPS_CAP", "40", 1);
    CHECK(se64_mf_present_pacer_enabled_slow64() == 1);
    setenv("SE64_PRESENT_FPS_CAP", "120", 1);
    CHECK(se64_mf_present_pacer_enabled_slow64() == 0);
    setenv("SE64_PRESENT_FPS_CAP", "60", 1);
    setenv("SE64_SKIP_GUEST_LIMITER", "0", 1);
    CHECK(se64_mf_present_pacer_enabled_slow64() == 0);
    unsetenv("SE64_SKIP_GUEST_LIMITER");

    /* 2. Test K101 Wave 78 UI::menuStack guard (boot/MainMenu/LoadingMenu decline, HUDMenu succeeds) */
    uint8_t stack[0x8000];
    memset(stack, 0, sizeof stack);
    uint64_t rsp0 = ((uint64_t)(uintptr_t)(stack + 0x7000) & ~UINT64_C(15)) + 8u;
    *(uint64_t *)(uintptr_t)rsp0 = UINT64_C(0x140abcdef);

    uint8_t lock_flag = 1;
    uint8_t rend_data[0x30] = {0}, disp_cfg[0x40] = {0}, sc_obj[0x10] = {0}, sc_vt[0x50] = {0};
    *(uint64_t *)(sc_vt + 0x40) = UINT64_C(0x149000001);
    *(uint64_t *)(sc_obj + 0x00) = (uint64_t)(uintptr_t)sc_vt;
    *(uint64_t *)(rend_data + 0x18) = (uint64_t)(uintptr_t)sc_obj;
    *(uint32_t *)(disp_cfg + 0x30) = 1u;
    uint64_t rd_ptr = (uint64_t)(uintptr_t)rend_data;
    uint64_t dc_ptr = (uint64_t)(uintptr_t)disp_cfg;
    uint64_t last_qpc = 0;
    uint32_t frame_cnt = 41;
    uint8_t clear_flag = 1;

    uint8_t ui_obj[0x140] = {0};
    uint64_t ui_slot = 0;
    uint64_t m_hud = SE64_MF_HUDMENU_VTBL;
    uint64_t m_load = SE64_MF_LOADINGMENU_VTBL;
    uint64_t m_main = UINT64_C(0x1418fdce0);
    uint64_t mstack[4] = {0};

    SeCpu C;
    memset(&C, 0, sizeof C);
    C.r[4] = rsp0;

    /* 2a. Early boot: ui == 0 -> must decline -1 with ZERO side effects */
    int rc = se64_mf_present_pacer_at64(
        &C, (uint64_t)(uintptr_t)&ui_slot,
        (uint64_t)(uintptr_t)&lock_flag, (uint64_t)(uintptr_t)&rd_ptr, (uint64_t)(uintptr_t)&dc_ptr,
        (uint64_t)(uintptr_t)&last_qpc, (uint64_t)(uintptr_t)&frame_cnt, (uint64_t)(uintptr_t)&clear_flag,
        fake_pre_fn, fake_qpc_fn, fake_post_fn, fake_lookup, fake_bridge);
    CHECK(rc == -1 && g_pre_calls == 0 && frame_cnt == 41u);

    /* 2b. Empty menu stack -> decline */
    ui_slot = (uint64_t)(uintptr_t)ui_obj;
    *(uint64_t *)(ui_obj + 0x110) = (uint64_t)(uintptr_t)mstack;
    *(uint32_t *)(ui_obj + 0x120) = 0u;
    rc = se64_mf_present_pacer_at64(
        &C, (uint64_t)(uintptr_t)&ui_slot,
        (uint64_t)(uintptr_t)&lock_flag, (uint64_t)(uintptr_t)&rd_ptr, (uint64_t)(uintptr_t)&dc_ptr,
        (uint64_t)(uintptr_t)&last_qpc, (uint64_t)(uintptr_t)&frame_cnt, (uint64_t)(uintptr_t)&clear_flag,
        fake_pre_fn, fake_qpc_fn, fake_post_fn, fake_lookup, fake_bridge);
    CHECK(rc == -1 && g_pre_calls == 0);

    /* 2c. MainMenu only (no HUDMenu) -> decline */
    mstack[0] = (uint64_t)(uintptr_t)&m_main;
    *(uint32_t *)(ui_obj + 0x120) = 1u;
    rc = se64_mf_present_pacer_at64(
        &C, (uint64_t)(uintptr_t)&ui_slot,
        (uint64_t)(uintptr_t)&lock_flag, (uint64_t)(uintptr_t)&rd_ptr, (uint64_t)(uintptr_t)&dc_ptr,
        (uint64_t)(uintptr_t)&last_qpc, (uint64_t)(uintptr_t)&frame_cnt, (uint64_t)(uintptr_t)&clear_flag,
        fake_pre_fn, fake_qpc_fn, fake_post_fn, fake_lookup, fake_bridge);
    CHECK(rc == -1 && g_pre_calls == 0);

    /* 2d. HUDMenu + LoadingMenu -> decline */
    mstack[0] = (uint64_t)(uintptr_t)&m_hud;
    mstack[1] = (uint64_t)(uintptr_t)&m_load;
    *(uint32_t *)(ui_obj + 0x120) = 2u;
    rc = se64_mf_present_pacer_at64(
        &C, (uint64_t)(uintptr_t)&ui_slot,
        (uint64_t)(uintptr_t)&lock_flag, (uint64_t)(uintptr_t)&rd_ptr, (uint64_t)(uintptr_t)&dc_ptr,
        (uint64_t)(uintptr_t)&last_qpc, (uint64_t)(uintptr_t)&frame_cnt, (uint64_t)(uintptr_t)&clear_flag,
        fake_pre_fn, fake_qpc_fn, fake_post_fn, fake_lookup, fake_bridge);
    CHECK(rc == -1 && g_pre_calls == 0);

    /* 2e. In-world HUDMenu (no LoadingMenu) -> succeeds! */
    *(uint32_t *)(ui_obj + 0x120) = 1u;
    rc = se64_mf_present_pacer_at64(
        &C, (uint64_t)(uintptr_t)&ui_slot,
        (uint64_t)(uintptr_t)&lock_flag, (uint64_t)(uintptr_t)&rd_ptr, (uint64_t)(uintptr_t)&dc_ptr,
        (uint64_t)(uintptr_t)&last_qpc, (uint64_t)(uintptr_t)&frame_cnt, (uint64_t)(uintptr_t)&clear_flag,
        fake_pre_fn, fake_qpc_fn, fake_post_fn, fake_lookup, fake_bridge);
    CHECK(rc == 0);
    CHECK(g_pre_calls == 1 && g_present_calls == 1 && g_qpc_calls == 1 && g_post_calls == 1);
    CHECK(g_present_sc == (uint64_t)(uintptr_t)sc_obj && g_present_sync == 1u && g_present_flags == 0u);
    CHECK(last_qpc == UINT64_C(0x1122334455667788));
    CHECK(frame_cnt == 42u && clear_flag == 0u);
    CHECK(C.rip == UINT64_C(0x140abcdef) && C.r[4] == rsp0 + 8u);

    /* 3. Test K102 GeometryGroup::Render */
    uint8_t gg[0x40] = {0}, r6_obj[0x80] = {0}, node0[0x18] = {0};
    uint8_t pass0[0x40] = {0}, pass1[0x40] = {0};
    uint8_t prop0[0x50] = {0}, prop1[0x50] = {0};
    uint8_t geom0[0x180] = {0}, geom1[0x180] = {0}, alprop1[0x40] = {0};
    uint8_t tls_mem[0x800] = {0}, gs_mem[0x80] = {0};
    uint64_t tls_arr[2] = { (uint64_t)(uintptr_t)tls_mem, 0 };
    uint32_t tls_idx = 0;
    *(uint64_t *)(gs_mem + 0x58) = (uint64_t)(uintptr_t)tls_arr;
    *(uint32_t *)(tls_mem + 0x768) = 0x11u;

    *(uint64_t *)(geom0 + 0x130) = 1u;
    *(uint64_t *)(geom1 + 0x130) = 1u;
    *(uint64_t *)(geom1 + 0x120) = (uint64_t)(uintptr_t)alprop1;
    *(uint16_t *)(alprop1 + 0x30) = (uint16_t)(1u << 9);
    *(uint64_t *)(prop0 + 0x38) = UINT64_C(0x1000000000);
    *(uint64_t *)(prop1 + 0x38) = 0u;

    *(uint64_t *)(pass0 + 0x00) = 0u;
    *(uint64_t *)(pass0 + 0x08) = (uint64_t)(uintptr_t)prop0;
    *(uint64_t *)(pass0 + 0x10) = (uint64_t)(uintptr_t)geom0;
    *(uint32_t *)(pass0 + 0x18) = 0x111u;
    *(uint64_t *)(pass0 + 0x30) = (uint64_t)(uintptr_t)pass1;

    *(uint64_t *)(pass1 + 0x00) = 0u;
    *(uint64_t *)(pass1 + 0x08) = (uint64_t)(uintptr_t)prop1;
    *(uint64_t *)(pass1 + 0x10) = (uint64_t)(uintptr_t)geom1;
    *(uint32_t *)(pass1 + 0x18) = 0x222u;
    *(uint64_t *)(pass1 + 0x30) = 0u;

    *(uint64_t *)(r6_obj + 0x60) = (uint64_t)(uintptr_t)node0;
    *(uint8_t  *)(r6_obj + 0x6c) = 1u;
    *(uint32_t *)(r6_obj + 0x58) = 9u;
    *(uint64_t *)(gg + 0x00) = (uint64_t)(uintptr_t)r6_obj;
    *(uint64_t *)(gg + 0x08) = (uint64_t)(uintptr_t)pass0;
    *(uint64_t *)(gg + 0x10) = (uint64_t)(uintptr_t)pass1;
    *(uint16_t *)(gg + 0x24) = 2u;
    *(uint8_t  *)(gg + 0x26) = 0u;

    uint32_t dirty0 = 0, bc0c = 1, cur_en = 0, pass_enum_glb = 0;
    uint64_t rend_ctx = 0;
    uint64_t cur_sh = 0, cur_mat = 0, skip_sh = 0, fl_head = UINT64_C(0xdeadbeef);
    uint8_t altest_glb = 0;
    uint32_t fl_lock[2] = {0, 0};
    g_gg_bc0c_ptr = &bc0c;

    memset(&C, 0, sizeof C);
    C.gs_base = (uint64_t)(uintptr_t)gs_mem;
    C.r[1] = (uint64_t)(uintptr_t)gg;
    C.r[2] = 0u;
    C.r[4] = rsp0;
    *(uint64_t *)(uintptr_t)rsp0 = UINT64_C(0x140fedcba);

    rc = se64_mf_geom_group_render_fused_at64(
        &C,
        (uint64_t)(uintptr_t)&dirty0, (uint64_t)(uintptr_t)&bc0c, (uint64_t)(uintptr_t)&rend_ctx,
        (uint64_t)(uintptr_t)&cur_sh, (uint64_t)(uintptr_t)&cur_en, (uint64_t)(uintptr_t)&cur_mat,
        (uint64_t)(uintptr_t)&pass_enum_glb, (uint64_t)(uintptr_t)&altest_glb, (uint64_t)(uintptr_t)&skip_sh,
        (uint64_t)(uintptr_t)&tls_idx, (uint64_t)(uintptr_t)&fl_head, (uint64_t)(uintptr_t)fl_lock,
        fake_gg_render, fake_gg_lock, fake_gg_get_tid,
        fake_noop, fake_noop, fake_noop, fake_noop, fake_noop,
        fake_noop, fake_noop, fake_noop, fake_noop,
        fake_noop, fake_noop, fake_noop, fake_noop, fake_noop, fake_noop,
        fake_lookup, fake_bridge);
    CHECK(rc == 0);
    CHECK(g_gg_render_calls == 2);
    CHECK(g_gg_enums[0] == 0x111u && g_gg_culls[0] == 0u && g_gg_alphas[0] == 0u);
    CHECK(g_gg_enums[1] == 0x222u && g_gg_culls[1] == 1u && g_gg_alphas[1] == 1u);
    CHECK((dirty0 & 0x20u) != 0u && bc0c == 1u);
    CHECK(*(uint64_t *)(gg + 0x08) == 0u && *(uint64_t *)(gg + 0x10) == 0u);
    CHECK(*(uint16_t *)(gg + 0x24) == 0u && *(uint32_t *)(r6_obj + 0x58) == 0u);
    CHECK(fl_head == (uint64_t)(uintptr_t)node0 && *(uint64_t *)(node0 + 8) == UINT64_C(0xdeadbeef));
    CHECK(g_gg_lock_calls == 1 && g_gg_tid_calls == 1 && fl_lock[0] == 0u && fl_lock[1] == 0u);
    CHECK(*(uint32_t *)(tls_mem + 0x768) == 0x11u);
    CHECK(C.rip == UINT64_C(0x140fedcba) && C.r[4] == rsp0 + 8u);

    /* 4. Test K103 (0x1414cfa40) recursive translation/bound shift walk */
    uint8_t stub_self[4] = { 0x48, 0x8b, 0xc1, 0xc3 }; /* mov rax, rcx; ret */
    uint8_t stub_null[4] = { 0x33, 0xc0, 0xc3, 0x90 }; /* xor eax, eax; ret */
    uint8_t stub_unk[4]  = { 0x90, 0x90, 0x90, 0xc3 }; /* unrecognized -> fallback call */
    uint8_t stub_unk2[4] = { 0x90, 0x90, 0xc3, 0x90 };
    g_fb_asnode_va = (uint64_t)(uintptr_t)stub_unk;
    g_fb_asgeom_va = (uint64_t)(uintptr_t)stub_unk2;

    uint64_t vt_node[10] = {0}, vt_geom[10] = {0}, vt_other[10] = {0}, vt_fb[10] = {0};
    vt_node[3]  = (uint64_t)(uintptr_t)stub_self; /* +0x18 AsNode */
    vt_node[7]  = (uint64_t)(uintptr_t)stub_null; /* +0x38 AsGeometry */
    vt_geom[3]  = (uint64_t)(uintptr_t)stub_null;
    vt_geom[7]  = (uint64_t)(uintptr_t)stub_self;
    vt_other[3] = (uint64_t)(uintptr_t)stub_null;
    vt_other[7] = (uint64_t)(uintptr_t)stub_null;
    vt_fb[3]    = g_fb_asnode_va;
    vt_fb[7]    = g_fb_asgeom_va;

    uint8_t root_n[0x140] = {0}, ch_geom[0x140] = {0}, ch_other[0x140] = {0}, ch_fb[0x140] = {0};
    *(uint64_t *)(root_n + 0x00)   = (uint64_t)(uintptr_t)vt_node;
    *(uint64_t *)(ch_geom + 0x00)  = (uint64_t)(uintptr_t)vt_geom;
    *(uint64_t *)(ch_other + 0x00) = (uint64_t)(uintptr_t)vt_other;
    *(uint64_t *)(ch_fb + 0x00)    = (uint64_t)(uintptr_t)vt_fb;

    set_f32(root_n, 0xa0, 1.0f); set_f32(root_n, 0xa4, 2.0f); set_f32(root_n, 0xa8, 3.0f);
    set_f32(root_n, 0xd4, 4.0f); set_f32(root_n, 0xd8, 5.0f); set_f32(root_n, 0xdc, 6.0f);
    set_f32(ch_geom, 0xa0, 10.0f); set_f32(ch_geom, 0xd4, 20.0f);
    set_f32(ch_other, 0xa0, 30.0f); set_f32(ch_other, 0xd4, 40.0f);
    set_f32(ch_fb, 0xa0, 50.0f); set_f32(ch_fb, 0xd4, 60.0f);
    *(uint32_t *)(ch_other + 0xf0) = 0x41200000u; /* 10.0f -> must stay untouched! */
    *(uint32_t *)(ch_other + 0xf4) = 0x1u;

    uint64_t children[4] = {
        (uint64_t)(uintptr_t)ch_geom, 0u, (uint64_t)(uintptr_t)ch_other, (uint64_t)(uintptr_t)ch_fb
    };
    *(uint64_t *)(root_n + 0x118) = (uint64_t)(uintptr_t)children;
    *(uint16_t *)(root_n + 0x122) = 4u;

    float v1[3] = { 1.5f, -2.5f, 3.25f };
    float v2[3] = { -0.5f, 4.0f, -1.0f };

    /* 4a. Null root returns cleanly */
    memset(&C, 0, sizeof C);
    C.mxcsr = 0x1f80u;
    C.r[1] = 0u; C.r[2] = (uint64_t)(uintptr_t)v1; C.r[8] = (uint64_t)(uintptr_t)v2; C.r[4] = rsp0;
    *(uint64_t *)(uintptr_t)rsp0 = UINT64_C(0x140111111);
    rc = se64_mf_shift_node_tree_at64(&C, fake_lookup, fake_bridge);
    CHECK(rc == 0 && C.rip == UINT64_C(0x140111111) && C.r[4] == rsp0 + 8u);

    /* 4b. Full recursive tree walk */
    memset(&C, 0, sizeof C);
    C.mxcsr = 0x1f80u;
    C.r[1] = (uint64_t)(uintptr_t)root_n;
    C.r[2] = (uint64_t)(uintptr_t)v1;
    C.r[8] = (uint64_t)(uintptr_t)v2;
    C.r[4] = rsp0;
    *(uint64_t *)(uintptr_t)rsp0 = UINT64_C(0x140222222);
    rc = se64_mf_shift_node_tree_at64(&C, fake_lookup, fake_bridge);
    CHECK(rc == 0 && C.rip == UINT64_C(0x140222222) && C.r[4] == rsp0 + 8u);
    CHECK(f32_at(root_n, 0xa0) == 2.5f && f32_at(root_n, 0xa4) == -0.5f && f32_at(root_n, 0xa8) == 6.25f);
    CHECK(f32_at(root_n, 0xd4) == 3.5f && f32_at(root_n, 0xd8) == 9.0f  && f32_at(root_n, 0xdc) == 5.0f);
    CHECK(*(uint32_t *)(root_n + 0xf4) == 0x800u && *(uint32_t *)(root_n + 0xf0) == 0x3f800000u);
    CHECK(f32_at(ch_geom, 0xa0) == 11.5f && f32_at(ch_geom, 0xd4) == 19.5f);
    CHECK(*(uint32_t *)(ch_geom + 0xf4) == 0x800u && *(uint32_t *)(ch_geom + 0xf0) == 0x3f800000u);
    CHECK(f32_at(ch_other, 0xa0) == 31.5f && f32_at(ch_other, 0xd4) == 39.5f);
    CHECK(*(uint32_t *)(ch_other + 0xf4) == 0x1u && *(uint32_t *)(ch_other + 0xf0) == 0x41200000u);
    CHECK(f32_at(ch_fb, 0xa0) == 51.5f && f32_at(ch_fb, 0xd4) == 59.5f);
    CHECK(*(uint32_t *)(ch_fb + 0xf4) == 0x800u && *(uint32_t *)(ch_fb + 0xf0) == 0x3f800000u);
    CHECK(g_fb_asnode_calls == 1 && g_fb_asgeom_calls == 1);

    puts("CHECK_MNFIX_WAVE77_64 PASS");
    return 0;
}
