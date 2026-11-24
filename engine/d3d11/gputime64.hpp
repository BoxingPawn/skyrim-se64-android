#pragma once
/* Opt-in per-pass D3D11 GPU timestamp profiler (se64.gputime / SE64_GPUTIME).
 * Default OFF: zero ID3D11Query allocations, zero native calls, zero overhead.
 *
 * Activation (polled every 60 Presents):
 *   - Env SE64_GPUTIME=<N> (N>=1: profile 1 frame every N Presents; "1" -> default 120; "0" -> off)
 *   - Or run-dir switch file se64.gputime (same directory rule as se64.ctl / se64.rendiag;
 *     optional text integer period N, empty -> 120, "0" -> off; removing file disarms).
 *
 * Uses a 2-slot ring of D3D11_QUERY_TIMESTAMP_DISJOINT + D3D11_QUERY_TIMESTAMP pools so
 * readback uses D3D11_ASYNC_GETDATA_DONOTFLUSH on subsequent Presents and never stalls. */
#include <d3d11.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <unistd.h>

namespace se64_gputime {

static constexpr unsigned kMaxPasses = 256;
static constexpr unsigned kMaxTimestamps = kMaxPasses + 2; /* ts[0]=start, ts[1..kMaxPasses]=pass ends, ts[last]=frame end */
static constexpr unsigned kSlots = 2;
static constexpr uint32_t kDefaultPeriod = 120;
static constexpr uint32_t kPollInterval = 60;

struct PassInfo {
 uint8_t is_compute = 0;
 uint8_t rt_count = 0;
 uint16_t rt0_w = 0, rt0_h = 0, rt0_fmt = 0;
 uint16_t ds_w = 0, ds_h = 0, ds_fmt = 0;
 uint32_t draws = 0;
 uint32_t dispatches = 0;
 uint64_t indices = 0;
 uint32_t om_calls = 0;
 uint32_t om_redundant = 0;
};

struct FrameSlot {
 ID3D11Query* disjoint = nullptr;
 ID3D11Query* ts[kMaxTimestamps]{};
 PassInfo passes[kMaxPasses]{};
 uint64_t frame_id = 0;
 uint32_t pass_count = 0;   /* number of closed passes stored in passes[0..pass_count-1] */
 uint32_t ts_count = 0;     /* timestamps emitted: ts[0]..ts[ts_count-1] */
 uint32_t total_draws = 0;
 uint32_t total_dispatches = 0;
 uint32_t total_om = 0;
 uint32_t total_om_redundant = 0;
 uint32_t wait_frames = 0;
 bool allocated = false;
 bool pending = false;
 bool truncated = false;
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

inline uint32_t parse_period(const char* text, uint32_t empty_default) {
 if (!text) return 0;
 while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') ++text;
 if (!*text) return empty_default;
 char* end = nullptr;
 unsigned long v = std::strtoul(text, &end, 10);
 if (end == text) return empty_default;
 if (v == 0) return 0;
 if (v > 1000000UL) v = 1000000UL;
 return (uint32_t)v;
}

inline void describe_rtv(ID3D11RenderTargetView* rtv, uint16_t* w, uint16_t* h, uint16_t* fmt) {
 *w = 0; *h = 0; *fmt = 0;
 if (!rtv) return;
 D3D11_RENDER_TARGET_VIEW_DESC vd{};
 rtv->GetDesc(&vd);
 *fmt = (uint16_t)vd.Format;
 ID3D11Resource* res = nullptr;
 rtv->GetResource(&res);
 if (!res) return;
 D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
 res->GetType(&dim);
 if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
  D3D11_TEXTURE2D_DESC td{};
  static_cast<ID3D11Texture2D*>(res)->GetDesc(&td);
  unsigned mip = 0;
  if (vd.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D) mip = vd.Texture2D.MipSlice;
  else if (vd.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY) mip = vd.Texture2DArray.MipSlice;
  *w = (uint16_t)std::max(1u, td.Width >> mip);
  *h = (uint16_t)std::max(1u, td.Height >> mip);
  if (!*fmt) *fmt = (uint16_t)td.Format;
 }
 res->Release();
}

inline void describe_dsv(ID3D11DepthStencilView* dsv, uint16_t* w, uint16_t* h, uint16_t* fmt) {
 *w = 0; *h = 0; *fmt = 0;
 if (!dsv) return;
 D3D11_DEPTH_STENCIL_VIEW_DESC vd{};
 dsv->GetDesc(&vd);
 *fmt = (uint16_t)vd.Format;
 ID3D11Resource* res = nullptr;
 dsv->GetResource(&res);
 if (!res) return;
 D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
 res->GetType(&dim);
 if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
  D3D11_TEXTURE2D_DESC td{};
  static_cast<ID3D11Texture2D*>(res)->GetDesc(&td);
  unsigned mip = 0;
  if (vd.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D) mip = vd.Texture2D.MipSlice;
  else if (vd.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY) mip = vd.Texture2DArray.MipSlice;
  *w = (uint16_t)std::max(1u, td.Width >> mip);
  *h = (uint16_t)std::max(1u, td.Height >> mip);
  if (!*fmt) *fmt = (uint16_t)td.Format;
 }
 res->Release();
}

struct State {
 FrameSlot slots[kSlots]{};
 int active_slot = -1;      /* >=0 while currently recording a frame */
 uint32_t period = 0;       /* 0 = disabled */
 int config_resolved = 0;
 uint32_t poll_counter = 0;
 bool init_failed = false;

 /* Current open pass state during recording */
 PassInfo cur{};
 bool cur_has_work = false;
 uint32_t bound_rt_count = 0;
 ID3D11RenderTargetView* bound_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
 ID3D11DepthStencilView* bound_dsv = nullptr;
 bool bound_valid = false;

 /* Telemetry counters for contract verification */
 uint64_t queries_created = 0;
 uint64_t reports_emitted = 0;
 uint64_t disjoint_drops = 0;
 std::FILE* log_out = nullptr; /* nullptr -> stderr */

 /* Optional test hook to override run-dir switch lookup without touching env */
 int (*switch_reader)(const char* leaf, char* buf, size_t cap) = nullptr;

 bool recording() const { return active_slot >= 0; }

 void poll_config() {
  const char* env = std::getenv("SE64_GPUTIME");
  uint32_t next = 0;
  if (env && env[0]) {
   /* "1" means enabled with default period 120; any N>1 means every N frames; "0" means off. */
   if (env[0] == '1' && !env[1]) next = kDefaultPeriod;
   else next = parse_period(env, kDefaultPeriod);
  } else {
   char txt[64]{};
   const int ok = switch_reader ? switch_reader("se64.gputime", txt, sizeof txt)
                                : read_switch_text("se64.gputime", txt, sizeof txt);
   if (ok) next = parse_period(txt, kDefaultPeriod);
  }
  if (!config_resolved || next != period) {
   if (config_resolved || next) {
    std::fprintf(log_out ? log_out : stderr, "se64_gputime config period=%u (0=off)\n", next);
   }
   period = next;
   config_resolved = 1;
  }
 }

 bool ensure_slot(ID3D11Device* dev, unsigned idx) {
  FrameSlot& s = slots[idx];
  if (s.allocated) return true;
  if (!dev || init_failed) return false;
  D3D11_QUERY_DESC dq{};
  dq.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
  if (FAILED(dev->CreateQuery(&dq, &s.disjoint)) || !s.disjoint) {
   init_failed = true;
   release_slot(idx);
   return false;
  }
  ++queries_created;
  D3D11_QUERY_DESC tq{};
  tq.Query = D3D11_QUERY_TIMESTAMP;
  for (unsigned i = 0; i < kMaxTimestamps; ++i) {
   if (FAILED(dev->CreateQuery(&tq, &s.ts[i])) || !s.ts[i]) {
    init_failed = true;
    release_slot(idx);
    return false;
   }
   ++queries_created;
  }
  s.allocated = true;
  return true;
 }

 void release_slot(unsigned idx) {
  FrameSlot& s = slots[idx];
  if (s.disjoint) { s.disjoint->Release(); s.disjoint = nullptr; }
  for (unsigned i = 0; i < kMaxTimestamps; ++i) {
   if (s.ts[i]) { s.ts[i]->Release(); s.ts[i] = nullptr; }
  }
  s.allocated = false;
  s.pending = false;
 }

 void release() {
  active_slot = -1;
  for (unsigned i = 0; i < kSlots; ++i) release_slot(i);
 }

 void emit_ts(ID3D11DeviceContext* ctx, FrameSlot& s) {
  if (s.ts_count < kMaxTimestamps && s.ts[s.ts_count]) {
   ctx->End(s.ts[s.ts_count++]);
  }
 }

 void close_current_pass(ID3D11DeviceContext* ctx) {
  if (active_slot < 0 || !cur_has_work) return;
  FrameSlot& s = slots[active_slot];
  if (s.pass_count < kMaxPasses) {
   s.passes[s.pass_count++] = cur;
   emit_ts(ctx, s);
  } else {
   /* Overflow bucket: fold remaining work into last pass */
   s.truncated = true;
   PassInfo& last = s.passes[kMaxPasses - 1];
   last.draws += cur.draws;
   last.dispatches += cur.dispatches;
   last.indices += cur.indices;
   last.om_calls += cur.om_calls;
   last.om_redundant += cur.om_redundant;
  }
  cur_has_work = false;
  cur.draws = 0;
  cur.dispatches = 0;
  cur.indices = 0;
  cur.om_calls = 0;
  cur.om_redundant = 0;
 }

 void capture_om_meta(uint32_t rt_count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* dsv) {
  cur.is_compute = 0;
  uint8_t live_rts = 0;
  ID3D11RenderTargetView* first = nullptr;
  for (uint32_t i = 0; i < rt_count && i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
   if (views && views[i]) {
    ++live_rts;
    if (!first) first = views[i];
   }
  }
  cur.rt_count = live_rts;
  describe_rtv(first, &cur.rt0_w, &cur.rt0_h, &cur.rt0_fmt);
  describe_dsv(dsv, &cur.ds_w, &cur.ds_h, &cur.ds_fmt);
 }

 void on_clear_state() {
  bound_valid = false;
  bound_rt_count = 0;
  for (uint32_t i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) bound_rtvs[i] = nullptr;
  bound_dsv = nullptr;
 }

 void on_view_released(void* view) {
  if (!view) return;
  bool hit = false;
  if ((void*)bound_dsv == view) { bound_dsv = nullptr; hit = true; }
  for (uint32_t i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
   if ((void*)bound_rtvs[i] == view) { bound_rtvs[i] = nullptr; hit = true; }
  }
  if (hit) bound_valid = false;
 }

 void on_om(ID3D11DeviceContext* ctx, uint32_t rt_count, ID3D11RenderTargetView* const* views, ID3D11DepthStencilView* dsv) {
  if (active_slot < 0 || !ctx) return;
  FrameSlot& s = slots[active_slot];
  ++s.total_om;
  if (rt_count > D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT) rt_count = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
  bool same = bound_valid && !cur.is_compute && bound_dsv == dsv && bound_rt_count == rt_count;
  if (same) {
   for (uint32_t i = 0; i < rt_count; ++i) {
    if (bound_rtvs[i] != (views ? views[i] : nullptr)) { same = false; break; }
   }
  }
  if (same) {
   ++s.total_om_redundant;
   ++cur.om_redundant;
   return;
  }
  if (cur_has_work) close_current_pass(ctx);
  bound_rt_count = rt_count;
  for (uint32_t i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
   bound_rtvs[i] = (i < rt_count && views) ? views[i] : nullptr;
  }
  bound_dsv = dsv;
  bound_valid = true;
  ++cur.om_calls;
  capture_om_meta(rt_count, views, dsv);
 }

 void on_draw(ID3D11DeviceContext* ctx, uint32_t count, uint32_t instances) {
  if (active_slot < 0 || !ctx) return;
  if (cur_has_work && cur.is_compute) {
   close_current_pass(ctx);
   capture_om_meta(bound_rt_count, bound_rtvs, bound_dsv);
  }
  cur.is_compute = 0;
  cur_has_work = true;
  ++cur.draws;
  cur.indices += (uint64_t)count * (uint64_t)(instances ? instances : 1u);
  ++slots[active_slot].total_draws;
 }

 void on_dispatch(ID3D11DeviceContext* ctx) {
  if (active_slot < 0 || !ctx) return;
  if (cur_has_work && !cur.is_compute) {
   close_current_pass(ctx);
  }
  if (!cur_has_work) {
   cur.is_compute = 1;
   cur.rt_count = 0;
   cur.rt0_w = cur.rt0_h = cur.rt0_fmt = 0;
   cur.ds_w = cur.ds_h = cur.ds_fmt = 0;
  }
  cur_has_work = true;
  ++cur.dispatches;
  ++slots[active_slot].total_dispatches;
 }

 bool try_report_slot(ID3D11DeviceContext* ctx, unsigned idx, bool allow_flush) {
  FrameSlot& s = slots[idx];
  if (!s.pending || !s.allocated || !ctx) return false;
  const UINT flags = allow_flush ? 0u : D3D11_ASYNC_GETDATA_DONOTFLUSH;
  D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
  HRESULT hr = ctx->GetData(s.disjoint, &dj, sizeof dj, flags);
  if (hr == S_FALSE) {
   if (!allow_flush && ++s.wait_frames > 16) { s.pending = false; ++disjoint_drops; }
   return false;
  }
  if (hr != S_OK) {
   s.pending = false;
   ++disjoint_drops;
   return false;
  }
  if (dj.Disjoint || dj.Frequency == 0 || s.ts_count < 2) {
   s.pending = false;
   ++disjoint_drops;
   return false;
  }
  uint64_t stamps[kMaxTimestamps]{};
  for (uint32_t i = 0; i < s.ts_count; ++i) {
   hr = ctx->GetData(s.ts[i], &stamps[i], sizeof(uint64_t), flags);
   if (hr == S_FALSE) {
    if (++s.wait_frames > 16) { s.pending = false; ++disjoint_drops; }
    return false;
   }
   if (hr != S_OK) {
    s.pending = false;
    ++disjoint_drops;
    return false;
   }
  }
  std::FILE* out = log_out ? log_out : stderr;
  const double scale_ms = 1000.0 / (double)dj.Frequency;
  const uint64_t t0 = stamps[0];
  const uint64_t tend = stamps[s.ts_count - 1];
  const double total_ms = (tend >= t0) ? (double)(tend - t0) * scale_ms : 0.0;
  std::fprintf(out,
   "se64_gputime_begin frame=%llu passes=%u total_gpu_ms=%.3f freq=%llu draws=%u dispatches=%u om_calls=%u om_redundant=%u\n",
   (unsigned long long)s.frame_id, s.pass_count, total_ms, (unsigned long long)dj.Frequency,
   s.total_draws, s.total_dispatches, s.total_om, s.total_om_redundant);
  double sum_ms = 0.0;
  for (uint32_t i = 0; i < s.pass_count; ++i) {
   const PassInfo& p = s.passes[i];
   const uint32_t end_ts = (s.truncated && i + 1 == s.pass_count) ? (s.ts_count - 1) : (i + 1);
   const uint64_t a = stamps[i];
   const uint64_t b = (end_ts < s.ts_count) ? stamps[end_ts] : a;
   const double ms = (b >= a) ? (double)(b - a) * scale_ms : 0.0;
   sum_ms += ms;
   std::fprintf(out,
    "se64_gputime pass=%03u type=%s draws=%u disp=%u indices=%llu om=%u om_dup=%u rt=%u:%u:%ux%u ds=%u:%ux%u ms=%.3f\n",
    i, p.is_compute ? "CS" : "GFX", p.draws, p.dispatches, (unsigned long long)p.indices,
    p.om_calls, p.om_redundant, (unsigned)p.rt_count, (unsigned)p.rt0_fmt, (unsigned)p.rt0_w, (unsigned)p.rt0_h,
    (unsigned)p.ds_fmt, (unsigned)p.ds_w, (unsigned)p.ds_h, ms);
  }
  std::fprintf(out,
   "se64_gputime_end frame=%llu total_gpu_ms=%.3f sum_pass_ms=%.3f truncated=%d\n",
   (unsigned long long)s.frame_id, total_ms, sum_ms, s.truncated ? 1 : 0);
  std::fflush(out);
  s.pending = false;
  ++reports_emitted;
  return true;
 }

 /* Called on Present of `completed_frame` (right after native SwapChain->Present). */
 void on_present(ID3D11Device* dev, ID3D11DeviceContext* ctx, uint64_t completed_frame) {
  if (!config_resolved || !(++poll_counter % kPollInterval)) poll_config();
  if (!period && active_slot < 0) {
   /* Fast OFF path: drain any leftover pending slot from before disable, otherwise touch nothing. */
   for (unsigned i = 0; i < kSlots; ++i) if (slots[i].pending) try_report_slot(ctx, i, false);
   return;
  }
  /* 1. Finish currently recording frame (if any). */
  if (active_slot >= 0 && ctx) {
   FrameSlot& s = slots[active_slot];
   if (cur_has_work) close_current_pass(ctx);
   if (s.truncated || s.ts_count < 2) emit_ts(ctx, s);
   ctx->End(s.disjoint);
   s.pending = true;
   s.wait_frames = 0;
   active_slot = -1;
   cur_has_work = false;
  }
  /* 2. Non-blocking readback of any pending slot. */
  for (unsigned i = 0; i < kSlots; ++i) {
   if (slots[i].pending) try_report_slot(ctx, i, false);
  }
  /* 3. Start recording the NEXT frame (completed_frame + 1) if due. */
  const uint64_t next_frame = completed_frame + 1;
  if (period && dev && ctx && (next_frame % period) == 0) {
   int free_idx = -1;
   for (unsigned i = 0; i < kSlots; ++i) if (!slots[i].pending) { free_idx = (int)i; break; }
   if (free_idx >= 0 && ensure_slot(dev, (unsigned)free_idx)) {
    FrameSlot& s = slots[free_idx];
    s.frame_id = next_frame;
    s.pass_count = 0;
    s.ts_count = 0;
    s.total_draws = 0;
    s.total_dispatches = 0;
    s.total_om = 0;
    s.total_om_redundant = 0;
    s.truncated = false;
    s.wait_frames = 0;
    cur = PassInfo{};
    cur_has_work = false;
    bound_valid = false;
    bound_rt_count = 0;
    bound_dsv = nullptr;
    for (unsigned j = 0; j < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++j) bound_rtvs[j] = nullptr;
    ctx->Begin(s.disjoint);
    emit_ts(ctx, s);
    active_slot = free_idx;
   }
  }
 }

 /* Synchronous flush + readback helper for deterministic HOST contract tests. */
 bool flush_pending(ID3D11DeviceContext* ctx) {
  if (!ctx) return false;
  ctx->Flush();
  bool any = false;
  for (unsigned i = 0; i < kSlots; ++i) {
   if (!slots[i].pending) continue;
   for (unsigned tries = 0; tries < 1000 && slots[i].pending; ++tries) {
    if (try_report_slot(ctx, i, true)) { any = true; break; }
    ::usleep(1000);
   }
  }
  return any;
 }
};

} /* namespace se64_gputime */
