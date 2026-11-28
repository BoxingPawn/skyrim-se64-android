#pragma once
/* Pure-bridge opt-in shadow cadence optimization (se64.shadowcadence / SE64_SHADOWCADENCE).
 * Default OFF (cadence == 0): exact passthrough with zero clears/draws skipped and zero COM queries.
 *
 * Motivation (verified across real Odin 3 1080p captures 23810, 16226, 29058, INN, W, v1axA/B, v1gC/G):
 *   1. Exterior Sun Shadow Map (2048x2048 R16_TYPELESS Texture2DArray, ArraySize=2):
 *      - Slice 0 (Near Cascade, ~18-31 m around player): 77-168 draws. ALWAYS rendered every frame!
 *      - Slice 1 (Far Cascade, ~126-223 m across): 378-1,702 draws (up to 69.3% of exterior frame).
 *        Covered by plain cadence ("2", "3", "4") and optional "low" for paired 256x256 volumetric far slice.
 *   2. Interior / Point / Spot / Focus D16 Shadow Maps (opt-in "focus" or "all" token):
 *      - Interior Point/Spot Shadow Map is a 2048x2048 R16_TYPELESS Texture2DArray (ArraySize=4):
 *        slice 0 (0x3d20008af0) alone is 497-513 draws = 67.7-73.3% of the ENTIRE interior frame
 *        (W, v1axA, TEX-fresh), and slices 0+1 (0x8af0 + 0x8b10) are 665 draws = 43.0-43.6% of
 *        2-light interior frames (v1axB, v1gC/G), for fixed world-aligned lights that do not move
 *        with the camera!
 *      - Standalone TEXTURE2D D16 focus/point shadow maps (ArraySize=1, square >= 512x512).
 *      - With opt-in "focus" (e.g. "2 focus", "2 low focus", "2 all"), focus/interior D16 DSVs
 *        are staggered round-robin across frames (phase = slice or slot % cadence) so multi-light
 *        frames stay smooth while single-light interiors alternate cleanly (~35% avg draw savings).
 *
 * Safety invariants:
 *   1. Default OFF: zero overhead, zero skipped clears/draws.
 *   2. Plain "2" and "2 low" are 100% backwards-compatible (focus == false; never touch slice 0
 *      or TEXTURE2D focus DSVs).
 *   3. Near Sun Cascade (Texture2DArray, ArraySize==2, FirstArraySlice==0) and Volumetric Near
 *      (ArraySize==2, FirstArraySlice==0) are NEVER eligible in ANY mode (including "focus"/"all").
 *   4. Non-D16_UNORM DSVs (D24_UNORM_S8_UINT main/cubemap/UI depth) are NEVER eligible.
 *   5. Any draw with a bound RTV (rt_count > 0) is NEVER skipped.
 *   6. First frame any eligible DSV is seen (or first frame after menu/cell absence or live enable)
 *      ALWAYS renders fresh so VRAM is never uninitialized or stale.
 *   7. Whole-array ClearDepthStencilView (ArraySize > 1) or an alias-DSV clear on the same texture
 *      resource immediately invalidates tracked slices of that resource so draws are never skipped
 *      after a clear. Skip decisions are latched once per DSV per frame, so a shared single-DSV
 *      multi-viewport shadow atlas either renders ALL viewports after Clear or skips Clear + ALL
 *      viewports together (never wiping the atlas).
 *
 * Activation:
 *   - Env SE64_SHADOWCADENCE: "0"/"off" (off), "1"/"2" (cadence 2), "3", "4", optional tokens:
 *       "low"   -> lower far min_dim from 1024 to 256 (covers 256x256 volumetric far slice)
 *       "focus" -> enable staggered interior/point/spot/focus D16 shadow cadence (min 512x512)
 *       "all"   -> equivalent to "low focus" (min 256x256 + focus)
 *   - Or run-dir switch file se64.shadowcadence (polled at first OM/Clear and every 60 Presents;
 *     empty file = cadence 2, min_dim 1024, focus 0; remove file to disable live). */
#include <d3d11.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace se64_shadowopt {

static constexpr uint32_t kDefaultMinDim = 1024;
static constexpr uint32_t kFocusMinDim = 512;
static constexpr uint32_t kLowMinDim = 256;
static constexpr uint32_t kMaxCadence = 4;
static constexpr uint32_t kPollPresentInterval = 60;
static constexpr uint32_t kLogPresentInterval = 300;
static constexpr uint32_t kMaxDsvLogs = 24;
static constexpr uint32_t kMotionCooldownFrames = 4;
static constexpr uint32_t kMaxDsvVps = 8;
static constexpr size_t kCb12Bytes = 720;
static constexpr size_t kShadowMaskCbExtBytes = 400;
static constexpr size_t kShadowMaskCbIntBytes = 448;

struct Config {
 uint32_t cadence = 0; /* 0 = off, 2..4 = update 1 of every N frames */
 uint32_t min_dim = kDefaultMinDim;
 bool focus = false;         /* opt-in: interior/point/spot/focus D16 shadow cadence */
 bool ignore_motion = false; /* opt-in "force": allow cadence even while camera/shadow/vp moves */
};

struct VpRect {
 float x = 0.0f;
 float y = 0.0f;
 float w = 0.0f;
 float h = 0.0f;
};

inline bool vp_eq(const VpRect& a, const VpRect& b) {
 return std::fabs(a.x - b.x) <= 1e-3f &&
        std::fabs(a.y - b.y) <= 1e-3f &&
        std::fabs(a.w - b.w) <= 1e-3f &&
        std::fabs(a.h - b.h) <= 1e-3f;
}

struct DsvEntry {
 ID3D11DepthStencilView* dsv = nullptr;
 ID3D11Resource* resource = nullptr; /* identity only, released after query */
 DXGI_FORMAT dsv_format = DXGI_FORMAT_UNKNOWN;
 DXGI_FORMAT tex_format = DXGI_FORMAT_UNKNOWN;
 D3D11_DSV_DIMENSION dim = D3D11_DSV_DIMENSION_UNKNOWN;
 UINT flags = 0;
 UINT first_slice = 0;
 UINT view_array_size = 0;
 UINT tex_width = 0;
 UINT tex_height = 0;
 UINT tex_array_size = 0;
 bool is_d16 = false;
 bool is_far_d16_array = false; /* TEXTURE2DARRAY, ArraySize==1, FirstArraySlice>=1, writable, D16, square, arr>=2 */
 bool is_focus_d16 = false;     /* Writable single-slice square D16 with arr==1 (TEXTURE2D/1-slice) or arr>=3 (interior array); NEVER arr==2! */
 uint32_t focus_phase = 0;      /* Deterministic round-robin phase for staggering focus DSVs */

 /* Per-DSV temporal cadence state */
 bool has_valid_frame = false;
 uint32_t frames_since_render = 0;
 bool decided_this_frame = false;
 bool skip_this_frame = false;
 bool touched_this_frame = false;
 bool rendered_this_frame = false;

 /* Per-DSV shadow CB12 + viewport sequence history (motion suppression) */
 bool have_shadow_cb = false;
 float last_shadow_vp[16]{};
 float last_shadow_pos[3]{};
 uint8_t prev_vp_count = 0;
 VpRect prev_vps[kMaxDsvVps]{};
 uint8_t cur_vp_count = 0;
 VpRect cur_vps[kMaxDsvVps]{};
};

inline int read_switch_text(const char* leaf, char* buf, size_t cap) {
 static const char* const names[2] = {"SE64_LIVECTL_FILE", "SE64_LIVECTL_FILE_ALT"};
 const size_t ln = std::strlen(leaf);
 if (ln > 31 || cap < 2) return 0;
 for (unsigned i = 0; i < 2; ++i) {
  const char* p = std::getenv(names[i]);
  const size_t n = p ? std::strlen(p) : 0;
  if (n < 8 || n > 480 || std::strcmp(p + n - 8, "se64.ctl")) continue;
  char path[512];
  std::memcpy(path, p, n - 8);
  std::memcpy(path + n - 8, leaf, ln + 1);
  FILE* f = std::fopen(path, "r");
  if (!f) continue;
  const size_t r = std::fread(buf, 1, cap - 1, f);
  std::fclose(f);
  buf[r] = 0;
  return 1;
 }
 return 0;
}

inline Config parse_config_text(const char* text) {
 Config cfg{};
 if (!text) return cfg;
 while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') ++text;
 if (!*text) {
  /* Empty switch file -> default ON (cadence 2, min_dim 1024, focus off). */
  cfg.cadence = 2;
  cfg.min_dim = kDefaultMinDim;
  return cfg;
 }
 char* end = nullptr;
 long v = std::strtol(text, &end, 10);
 if (end == text) {
  /* Non-numeric token: treat "off"/"false" as 0, anything else as cadence 2. */
  if (std::strncmp(text, "off", 3) == 0 || std::strncmp(text, "false", 5) == 0) {
   cfg.cadence = 0;
   return cfg;
  }
  cfg.cadence = 2;
 } else if (v <= 0) {
  cfg.cadence = 0;
  return cfg;
 } else if (v == 1) {
  cfg.cadence = 2; /* "1" as boolean enable -> cadence 2 */
 } else {
  cfg.cadence = (v > (long)kMaxCadence) ? kMaxCadence : (uint32_t)v;
 }
 if (std::strstr(text, "low") != nullptr) {
  cfg.min_dim = kLowMinDim;
 }
 if (std::strstr(text, "focus") != nullptr) {
  cfg.focus = true;
 }
 if (std::strstr(text, "all") != nullptr) {
  cfg.focus = true;
  cfg.min_dim = kLowMinDim;
 }
 if (std::strstr(text, "force") != nullptr) {
  cfg.ignore_motion = true;
 }
 return cfg;
}

struct __attribute__((visibility("hidden"))) State {
 bool resolved = false;
 bool env_pinned = false;
 Config cfg{};
 std::FILE* log_out = nullptr; /* nullptr -> stderr */
 int (*switch_text_reader)(const char* leaf, char* buf, size_t cap) = nullptr;

 /* Currently bound OM targets (tracked on OMSetRenderTargets) */
 uint32_t cur_rt_count = 0;
 ID3D11DepthStencilView* cur_dsv = nullptr;
 int cur_entry_idx = -1;
 bool cur_skip_active = false; /* Fast-path flag checked on every Draw* */

 /* Lazy DSV classification cache */
 std::vector<DsvEntry> dsv_cache;
 uint32_t dsv_logs = 0;
 uint32_t next_focus_phase = 0;

 /* Viewport tracking across draws/passes */
 bool cur_vp_since_om = false;
 uint8_t last_vp_count = 0;
 VpRect last_vps[kMaxDsvVps]{};

 /* Main-camera CB12 tracking (720 B, fl[64..79] non-zero) */
 bool have_cam_cb = false;
 float last_cam_view[12]{};
 float last_cam_viewproj[16]{};
 float last_cam_pos[3]{};

 /* ShadowMask PS CB2 tracking (400/448 B, bound RTV + no DSV + sq_dist > 1000) */
 bool have_smask_cb = false;
 size_t last_smask_bytes = 0;
 float last_smask_mats[40]{};

 /* Motion suppression cooldown state */
 bool motion_seen_this_frame = false;
 uint32_t motion_cooldown = 0;

 /* Telemetry counters */
 uint64_t frames = 0;
 uint64_t clears_skipped = 0;
 uint64_t clears_kept = 0;
 uint64_t draws_skipped = 0;
 uint64_t draws_kept = 0;
 uint64_t focus_clears_skipped = 0;
 uint64_t focus_draws_skipped = 0;
 uint64_t whole_array_invalidations = 0;
 uint64_t motion_kept = 0;
 uint64_t motion_triggers_cb12 = 0;
 uint64_t motion_triggers_shadow_cb = 0;
 uint64_t motion_triggers_smask = 0;
 uint64_t motion_triggers_vp = 0;

 bool enabled() const { return cfg.cadence >= 2; }
 uint32_t cadence() const { return cfg.cadence; }
 uint32_t min_dim() const { return cfg.min_dim; }
 bool focus_enabled() const { return enabled() && cfg.focus; }
 bool motion_active() const { return !cfg.ignore_motion && (motion_seen_this_frame || motion_cooldown > 0); }

 void trigger_motion(uint64_t* bucket = nullptr) {
  if (cfg.ignore_motion) return;
  motion_seen_this_frame = true;
  motion_cooldown = kMotionCooldownFrames;
  if (bucket) ++(*bucket);
 }

 void clear_motion_history() {
  have_cam_cb = false;
  have_smask_cb = false;
  last_smask_bytes = 0;
  motion_seen_this_frame = false;
  motion_cooldown = 0;
  cur_vp_since_om = false;
  last_vp_count = 0;
  for (auto& e : dsv_cache) {
   e.have_shadow_cb = false;
   e.prev_vp_count = 0;
   e.cur_vp_count = 0;
  }
 }

 uint32_t focus_min_dim() const {
  return (cfg.min_dim < kFocusMinDim) ? cfg.min_dim : kFocusMinDim;
 }

 bool is_entry_far_eligible(const DsvEntry& e) const {
  return e.is_far_d16_array && e.tex_width >= cfg.min_dim;
 }

 bool is_entry_focus_eligible(const DsvEntry& e) const {
  return cfg.focus && e.is_focus_d16 && e.tex_width >= focus_min_dim();
 }

 bool is_entry_eligible(const DsvEntry& e) const {
  return is_entry_far_eligible(e) || is_entry_focus_eligible(e);
 }

 void apply_config(Config next, const char* reason) {
  const bool changed = (!resolved) || (next.cadence != cfg.cadence) ||
                       (next.min_dim != cfg.min_dim) || (next.focus != cfg.focus) ||
                       (next.ignore_motion != cfg.ignore_motion);
  const bool was_on = enabled();
  const bool was_focus = cfg.focus;
  cfg = next;
  resolved = true;
  if (changed) {
   if (!was_on && enabled()) {
    invalidate_all_valid();
    clear_motion_history();
   } else if (!enabled()) {
    cur_skip_active = false;
    clear_motion_history();
   } else if (!was_focus && cfg.focus) {
    invalidate_focus_valid();
   }
   refresh_cur_binding();
   std::FILE* out = log_out ? log_out : stderr;
   std::fprintf(out, "d3d11 control shadowcadence=%u min_dim=%u focus=%d force=%d (%s)\n",
                cfg.cadence, cfg.min_dim, cfg.focus ? 1 : 0, cfg.ignore_motion ? 1 : 0, reason);
  }
 }

 void resolve_config(const char* reason = "init") {
  if (__builtin_expect(resolved, 1)) return;
  const char* env = std::getenv("SE64_SHADOWCADENCE");
  if (env && env[0]) {
   env_pinned = true;
   apply_config(parse_config_text(env), reason);
   return;
  }
  env_pinned = false;
  char buf[64]{};
  const int found = switch_text_reader ? switch_text_reader("se64.shadowcadence", buf, sizeof(buf))
                                       : read_switch_text("se64.shadowcadence", buf, sizeof(buf));
  apply_config(found ? parse_config_text(buf) : Config{}, reason);
 }

 void poll_switch() {
  if (env_pinned) return;
  char buf[64]{};
  const int found = switch_text_reader ? switch_text_reader("se64.shadowcadence", buf, sizeof(buf))
                                       : read_switch_text("se64.shadowcadence", buf, sizeof(buf));
  apply_config(found ? parse_config_text(buf) : Config{}, "live");
 }

 void invalidate_all_valid() {
  for (auto& e : dsv_cache) {
   e.has_valid_frame = false;
   e.frames_since_render = 0;
   e.decided_this_frame = false;
   e.skip_this_frame = false;
  }
 }

 void invalidate_focus_valid() {
  for (auto& e : dsv_cache) {
   if (e.is_focus_d16) {
    e.has_valid_frame = false;
    e.frames_since_render = 0;
    e.decided_this_frame = false;
    e.skip_this_frame = false;
   }
  }
 }

 void invalidate_resource(ID3D11Resource* res) {
  if (!res) return;
  bool any = false;
  for (auto& e : dsv_cache) {
   if (e.resource == res && (e.is_far_d16_array || e.is_focus_d16)) {
    e.has_valid_frame = false;
    e.frames_since_render = 0;
    e.decided_this_frame = false;
    e.skip_this_frame = false;
    any = true;
   }
  }
  if (any) ++whole_array_invalidations;
  refresh_cur_binding();
 }

 void invalidate_alias_slice(const DsvEntry& cleared) {
  if (!cleared.resource) return;
  bool any = false;
  for (auto& e : dsv_cache) {
   if (e.dsv != cleared.dsv && e.resource == cleared.resource &&
       (e.is_far_d16_array || e.is_focus_d16) && e.first_slice == cleared.first_slice) {
    e.has_valid_frame = false;
    e.frames_since_render = 0;
    e.decided_this_frame = false;
    e.skip_this_frame = false;
    any = true;
   }
  }
  if (any) refresh_cur_binding();
 }

 void refresh_cur_binding() {
  cur_skip_active = false;
  cur_entry_idx = -1;
  if (!enabled() || cur_rt_count != 0 || cur_dsv == nullptr) return;
  const int idx = get_or_classify_dsv(cur_dsv);
  if (idx >= 0 && is_entry_eligible(dsv_cache[(size_t)idx])) {
   cur_entry_idx = idx;
   cur_skip_active = true;
  }
 }

 int get_or_classify_dsv(ID3D11DepthStencilView* dsv) {
  if (!dsv) return -1;
  for (size_t i = 0; i < dsv_cache.size(); ++i) {
   if (dsv_cache[i].dsv == dsv) return (int)i;
  }
  DsvEntry e{};
  e.dsv = dsv;
  D3D11_DEPTH_STENCIL_VIEW_DESC d{};
  dsv->GetDesc(&d);
  e.dsv_format = d.Format;
  e.dim = d.ViewDimension;
  e.flags = d.Flags;
  switch (d.ViewDimension) {
   case D3D11_DSV_DIMENSION_TEXTURE2D:
    e.first_slice = 0; e.view_array_size = 1; break;
   case D3D11_DSV_DIMENSION_TEXTURE2DARRAY:
    e.first_slice = d.Texture2DArray.FirstArraySlice;
    e.view_array_size = d.Texture2DArray.ArraySize;
    break;
   case D3D11_DSV_DIMENSION_TEXTURE2DMS:
    e.first_slice = 0; e.view_array_size = 1; break;
   case D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY:
    e.first_slice = d.Texture2DMSArray.FirstArraySlice;
    e.view_array_size = d.Texture2DMSArray.ArraySize;
    break;
   default:
    break;
  }
  ID3D11Resource* res = nullptr;
  dsv->GetResource(&res);
  if (res) {
   e.resource = res;
   ID3D11Texture2D* tex2d = nullptr;
   if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex2d))) && tex2d) {
    D3D11_TEXTURE2D_DESC td{};
    tex2d->GetDesc(&td);
    e.tex_format = td.Format;
    e.tex_width = td.Width;
    e.tex_height = td.Height;
    e.tex_array_size = td.ArraySize;
    tex2d->Release();
   }
   res->Release();
  }
  e.is_d16 = (e.dsv_format == DXGI_FORMAT_D16_UNORM) ||
             (e.dsv_format == DXGI_FORMAT_UNKNOWN &&
              (e.tex_format == DXGI_FORMAT_D16_UNORM || e.tex_format == DXGI_FORMAT_R16_TYPELESS));
  const bool is_writable_single_d16_square =
   e.is_d16 &&
   (e.dim == D3D11_DSV_DIMENSION_TEXTURE2D || e.dim == D3D11_DSV_DIMENSION_TEXTURE2DARRAY) &&
   e.view_array_size == 1 &&
   (e.flags & D3D11_DSV_READ_ONLY_DEPTH) == 0 &&
   e.tex_width > 0 &&
   e.tex_width == e.tex_height;
  e.is_far_d16_array =
   is_writable_single_d16_square &&
   e.dim == D3D11_DSV_DIMENSION_TEXTURE2DARRAY &&
   e.first_slice >= 1 &&
   e.tex_array_size >= 2;
  e.is_focus_d16 =
   is_writable_single_d16_square &&
   (e.tex_array_size == 1 || e.tex_array_size >= 3);
  if (e.is_focus_d16) {
   if (e.dim == D3D11_DSV_DIMENSION_TEXTURE2DARRAY && e.tex_array_size >= 3) {
    e.focus_phase = e.first_slice;
   } else {
    e.focus_phase = next_focus_phase++;
   }
  }

  if (e.is_d16 && dsv_logs < kMaxDsvLogs) {
   ++dsv_logs;
   std::FILE* out = log_out ? log_out : stderr;
   std::fprintf(out,
    "se64_shadowopt dsv_seen dim=%u fmt=%u texfmt=%u flags=%u slice=%u/%u tex=%ux%u arr=%u far=%d focus=%d phase=%u eligible=%d\n",
    (unsigned)e.dim, (unsigned)e.dsv_format, (unsigned)e.tex_format, (unsigned)e.flags,
    (unsigned)e.first_slice, (unsigned)e.view_array_size,
    (unsigned)e.tex_width, (unsigned)e.tex_height, (unsigned)e.tex_array_size,
    e.is_far_d16_array ? 1 : 0, e.is_focus_d16 ? 1 : 0, (unsigned)e.focus_phase,
    is_entry_eligible(e) ? 1 : 0);
  }
  dsv_cache.push_back(e);
  return (int)(dsv_cache.size() - 1);
 }

 bool latch_skip_decision(DsvEntry& e) {
  if (!e.decided_this_frame) {
   e.decided_this_frame = true;
   const bool use_stagger = is_entry_focus_eligible(e);
   const bool phase_due = use_stagger && ((frames % cfg.cadence) == (e.focus_phase % cfg.cadence));
   const bool would_skip = enabled() && e.has_valid_frame && (e.frames_since_render + 1u < cfg.cadence) && !phase_due;
   const bool motion_block = motion_active();
   if (would_skip && motion_block) ++motion_kept;
   e.skip_this_frame = would_skip && !motion_block;
  }
  e.touched_this_frame = true;
  if (!e.skip_this_frame) e.rendered_this_frame = true;
  return e.skip_this_frame;
 }

 void record_entry_viewport(DsvEntry& e) {
  if (last_vp_count == 0) return;
  for (uint8_t i = 0; i < last_vp_count; ++i) {
   const VpRect& v = last_vps[i];
   if (e.cur_vp_count > 0 && vp_eq(e.cur_vps[e.cur_vp_count - 1], v)) continue;
   const uint8_t slot = e.cur_vp_count;
   if (slot < kMaxDsvVps) {
    e.cur_vps[slot] = v;
    ++e.cur_vp_count;
   }
   if (e.prev_vp_count > 0 && (slot >= e.prev_vp_count || !vp_eq(v, e.prev_vps[slot]))) {
    trigger_motion(&motion_triggers_vp);
   }
  }
 }

 void on_set_viewports(uint32_t count, const D3D11_VIEWPORT* vps) {
  if (!enabled()) return;
  uint8_t n = 0;
  if (vps && count > 0) {
   n = (count > kMaxDsvVps) ? (uint8_t)kMaxDsvVps : (uint8_t)count;
   for (uint8_t i = 0; i < n; ++i) {
    last_vps[i] = VpRect{vps[i].TopLeftX, vps[i].TopLeftY, vps[i].Width, vps[i].Height};
   }
  }
  last_vp_count = n;
  cur_vp_since_om = true;
 }

 void on_cb_unmap(const void* data, size_t bytes) {
  if (!enabled() || cfg.ignore_motion || !data) return;
  if (bytes == kCb12Bytes) {
   float fl[180];
   std::memcpy(fl, data, sizeof(fl));
   bool nz_prev = false;
   for (int i = 64; i < 80; ++i) {
    if (std::fabs(fl[i]) > 1e-6f) { nz_prev = true; break; }
   }
   if (nz_prev) {
    /* Main Camera CB12: compare unjittered CameraView[0..11], CameraViewProjUnjittered[48..63], CurrentEyePos[160..162].
     * TAA jitter lives in CameraProj/CameraViewProj (fl[12..47]) and must NEVER suppress cadence. */
    if (!have_cam_cb) {
     std::memcpy(last_cam_view, &fl[0], sizeof(last_cam_view));
     std::memcpy(last_cam_viewproj, &fl[48], sizeof(last_cam_viewproj));
     std::memcpy(last_cam_pos, &fl[160], sizeof(last_cam_pos));
     have_cam_cb = true;
     return;
    }
    bool moved = false;
    for (int i = 0; i < 12; ++i) {
     const float eps = (i == 3 || i == 7 || i == 11) ? 1e-3f : 1e-4f;
     if (std::fabs(fl[i] - last_cam_view[i]) > eps) { moved = true; break; }
    }
    if (!moved) {
     for (int i = 0; i < 16; ++i) {
      if (std::fabs(fl[48 + i] - last_cam_viewproj[i]) > 1e-4f) { moved = true; break; }
     }
    }
    if (!moved) {
     for (int i = 0; i < 3; ++i) {
      if (std::fabs(fl[160 + i] - last_cam_pos[i]) > 1e-3f) { moved = true; break; }
     }
    }
    if (moved) {
     std::memcpy(last_cam_view, &fl[0], sizeof(last_cam_view));
     std::memcpy(last_cam_viewproj, &fl[48], sizeof(last_cam_viewproj));
     std::memcpy(last_cam_pos, &fl[160], sizeof(last_cam_pos));
     trigger_motion(&motion_triggers_cb12);
    }
   } else if (cur_rt_count == 0 && cur_entry_idx >= 0 && (size_t)cur_entry_idx < dsv_cache.size()) {
    /* Eligible Shadow DSV pass CB12 (ignore cubemap/reflection passes where cur_entry_idx < 0). */
    DsvEntry& e = dsv_cache[(size_t)cur_entry_idx];
    if (!is_entry_eligible(e)) return;
    if (!e.have_shadow_cb) {
     std::memcpy(e.last_shadow_vp, &fl[32], sizeof(e.last_shadow_vp));
     std::memcpy(e.last_shadow_pos, &fl[160], sizeof(e.last_shadow_pos));
     e.have_shadow_cb = true;
     return;
    }
    bool moved = false;
    for (int i = 0; i < 16; ++i) {
     if (std::fabs(fl[32 + i] - e.last_shadow_vp[i]) > 1e-4f) { moved = true; break; }
    }
    if (!moved) {
     for (int i = 0; i < 3; ++i) {
      if (std::fabs(fl[160 + i] - e.last_shadow_pos[i]) > 1e-3f) { moved = true; break; }
     }
    }
    if (moved) {
     std::memcpy(e.last_shadow_vp, &fl[32], sizeof(e.last_shadow_vp));
     std::memcpy(e.last_shadow_pos, &fl[160], sizeof(e.last_shadow_pos));
     trigger_motion(&motion_triggers_shadow_cb);
    }
   }
  } else if ((bytes == kShadowMaskCbExtBytes || bytes == kShadowMaskCbIntBytes) &&
             cur_rt_count > 0 && cur_dsv == nullptr) {
   /* ShadowMask fullscreen RT0 PS CB2: requires bound RTV, no DSV, and sq_dist (fl[14]) > 1000.0f
    * to exclude D24 object prepass draws that reuse a 400B/448B staging buffer. */
   float fl[112];
   std::memcpy(fl, data, bytes);
   if (!(fl[14] > 1000.0f)) return;
   float mats[40];
   std::memcpy(&mats[0], &fl[16], sizeof(float) * 24);
   std::memcpy(&mats[24], &fl[64], sizeof(float) * 16);
   if (!have_smask_cb) {
    std::memcpy(last_smask_mats, mats, sizeof(mats));
    last_smask_bytes = bytes;
    have_smask_cb = true;
    return;
   }
   bool moved = (last_smask_bytes != bytes);
   if (!moved) {
    for (int i = 0; i < 40; ++i) {
     if (std::fabs(mats[i] - last_smask_mats[i]) > 1e-4f) { moved = true; break; }
    }
   }
   if (moved) {
    std::memcpy(last_smask_mats, mats, sizeof(mats));
    last_smask_bytes = bytes;
    trigger_motion(&motion_triggers_smask);
   }
  }
 }

 void on_om_set_render_targets(uint32_t count, ID3D11RenderTargetView* const* views,
                               ID3D11DepthStencilView* dsv) {
  if (__builtin_expect(!resolved, 0)) resolve_config("init");
  uint32_t non_null_rts = 0;
  if (views) {
   for (uint32_t i = 0; i < count; ++i) {
    if (views[i] != nullptr) ++non_null_rts;
   }
  }
  cur_rt_count = non_null_rts;
  cur_dsv = dsv;
  cur_vp_since_om = false;
  if (__builtin_expect(!enabled(), 1)) {
   cur_skip_active = false;
   cur_entry_idx = -1;
   return;
  }
  refresh_cur_binding();
 }

 void on_om_uav() {
  cur_rt_count = 1; /* conservatively treat UAV pass as non-depth-only */
  cur_dsv = nullptr;
  cur_entry_idx = -1;
  cur_skip_active = false;
  cur_vp_since_om = false;
 }

 void on_clear_state() {
  cur_rt_count = 0;
  cur_dsv = nullptr;
  cur_entry_idx = -1;
  cur_skip_active = false;
  cur_vp_since_om = false;
 }

 /* Intercepts ClearDepthStencilView(dsv, ...).
  * Returns true iff this clear MUST BE SKIPPED (preserving previous frame's shadow slice/target). */
 bool on_clear_dsv(ID3D11DepthStencilView* dsv) {
  if (__builtin_expect(!resolved, 0)) resolve_config("init");
  if (__builtin_expect(!enabled(), 1)) return false;
  if (!dsv) return false;
  const int idx = get_or_classify_dsv(dsv);
  if (idx < 0) return false;
  DsvEntry& e = dsv_cache[(size_t)idx];
  /* Whole-array / multi-slice clear wipes tracked slices -> invalidate cached validity! */
  if (e.is_d16 && e.view_array_size > 1 && e.resource) {
   invalidate_resource(e.resource);
   return false;
  }
  if (!is_entry_eligible(e)) {
   if (e.is_d16) invalidate_alias_slice(e);
   return false;
  }
  if (e.dsv == cur_dsv && cur_vp_since_om && e.prev_vp_count == 1 && last_vp_count == 1) {
   record_entry_viewport(e);
  }
  if (latch_skip_decision(e)) {
   ++clears_skipped;
   if (is_entry_focus_eligible(e)) ++focus_clears_skipped;
   return true;
  }
  ++clears_kept;
  invalidate_alias_slice(e);
  return false;
 }

 /* Intercepts Draw / DrawIndexed / DrawInstanced / DrawIndexedInstanced / DrawAuto / Draw*Indirect.
  * Fast path when OFF or non-eligible pass: single predicted-not-taken bool check! */
 inline __attribute__((always_inline)) bool should_skip_draw() {
  if (__builtin_expect(!cur_skip_active, 1)) return false;
  return should_skip_draw_slow();
 }
 __attribute__((noinline, cold)) bool should_skip_draw_slow() {
  if (!enabled() || cur_rt_count != 0 || cur_entry_idx < 0 || (size_t)cur_entry_idx >= dsv_cache.size()) {
   cur_skip_active = false;
   return false;
  }
  DsvEntry& e = dsv_cache[(size_t)cur_entry_idx];
  if (!is_entry_eligible(e)) {
   cur_skip_active = false;
   return false;
  }
  record_entry_viewport(e);
  if (latch_skip_decision(e)) {
   ++draws_skipped;
   if (is_entry_focus_eligible(e)) ++focus_draws_skipped;
   return true;
  }
  ++draws_kept;
  return false;
 }

 void on_present() {
  if (__builtin_expect(!resolved, 0)) resolve_config("init");
  ++frames;
  if (enabled()) {
   for (auto& e : dsv_cache) {
    if (!is_entry_eligible(e)) {
     e.has_valid_frame = false;
     e.frames_since_render = 0;
     e.decided_this_frame = false;
     e.skip_this_frame = false;
     e.touched_this_frame = false;
     e.rendered_this_frame = false;
     e.have_shadow_cb = false;
     e.prev_vp_count = 0;
     e.cur_vp_count = 0;
     continue;
    }
    if (!e.touched_this_frame) {
     /* Menu / interior / cell-change frame: shadow DSV not used -> force fresh render next time. */
     e.has_valid_frame = false;
     e.frames_since_render = 0;
     e.have_shadow_cb = false;
     e.prev_vp_count = 0;
    } else if (e.rendered_this_frame) {
     e.has_valid_frame = true;
     e.frames_since_render = 0;
     if (e.cur_vp_count > 0) {
      if (e.prev_vp_count > 0 && e.cur_vp_count != e.prev_vp_count) {
       trigger_motion(&motion_triggers_vp);
      }
      std::memcpy(e.prev_vps, e.cur_vps, sizeof(VpRect) * e.cur_vp_count);
      e.prev_vp_count = e.cur_vp_count;
     }
    } else if (e.skip_this_frame) {
     ++e.frames_since_render;
    }
    e.decided_this_frame = false;
    e.skip_this_frame = false;
    e.touched_this_frame = false;
    e.rendered_this_frame = false;
    e.cur_vp_count = 0;
   }
   if (motion_seen_this_frame) {
    motion_seen_this_frame = false;
   } else if (motion_cooldown > 0) {
    --motion_cooldown;
   }
   refresh_cur_binding();
   if ((frames % kLogPresentInterval) == 0) log_stats("periodic");
  }
  if ((frames % kPollPresentInterval) == 0) poll_switch();
 }

 void on_dsv_released(ID3D11DepthStencilView* dsv) {
  if (!dsv) return;
  if (cur_dsv == dsv) {
   cur_dsv = nullptr;
   cur_entry_idx = -1;
   cur_skip_active = false;
  }
  for (size_t i = 0; i < dsv_cache.size(); ++i) {
   if (dsv_cache[i].dsv == dsv) {
    dsv_cache[i] = dsv_cache.back();
    dsv_cache.pop_back();
    /* Update cur_entry_idx in case the swapped tail was cur_dsv. */
    if (cur_dsv != nullptr) {
     cur_entry_idx = -1;
     for (size_t j = 0; j < dsv_cache.size(); ++j) {
      if (dsv_cache[j].dsv == cur_dsv) { cur_entry_idx = (int)j; break; }
     }
    }
    break;
   }
  }
 }

 void log_stats(const char* tag) const {
  if (!enabled() && clears_skipped == 0 && draws_skipped == 0 && motion_kept == 0) return;
  uint32_t far_dsvs = 0;
  uint32_t focus_dsvs = 0;
  for (const auto& e : dsv_cache) {
   if (is_entry_far_eligible(e)) ++far_dsvs;
   if (is_entry_focus_eligible(e)) ++focus_dsvs;
  }
  std::FILE* out = log_out ? log_out : stderr;
  std::fprintf(out,
   "se64_shadowopt %s cadence=%u min_dim=%u focus=%d force=%d frames=%llu far_dsvs=%u focus_dsvs=%u clears_skipped=%llu clears_kept=%llu draws_skipped=%llu draws_kept=%llu focus_clears_skipped=%llu focus_draws_skipped=%llu motion_kept=%llu cb12=%llu smask=%llu vp=%llu shcb=%llu inval=%llu\n",
   tag, cfg.cadence, cfg.min_dim, cfg.focus ? 1 : 0, cfg.ignore_motion ? 1 : 0,
   (unsigned long long)frames, far_dsvs, focus_dsvs,
   (unsigned long long)clears_skipped, (unsigned long long)clears_kept,
   (unsigned long long)draws_skipped, (unsigned long long)draws_kept,
   (unsigned long long)focus_clears_skipped, (unsigned long long)focus_draws_skipped,
   (unsigned long long)motion_kept, (unsigned long long)motion_triggers_cb12,
   (unsigned long long)motion_triggers_smask, (unsigned long long)motion_triggers_vp,
   (unsigned long long)motion_triggers_shadow_cb,
   (unsigned long long)whole_array_invalidations);
 }

 void reset() {
  cur_rt_count = 0;
  cur_dsv = nullptr;
  cur_entry_idx = -1;
  cur_skip_active = false;
  clear_motion_history();
  dsv_cache.clear();
  dsv_logs = 0;
  next_focus_phase = 0;
 }

 void release() {
  log_stats("shutdown");
  reset();
 }
};

} /* namespace se64_shadowopt */
