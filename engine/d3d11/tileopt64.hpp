#pragma once
/* Pure-bridge Adreno tiler bandwidth optimization (se64.tileopt / SE64_TILEOPT).
 * Default OFF: exact passthrough with zero native state caching or deferral.
 *
 * Addresses severe tile render-pass fragmentation in 3-MRT transparent/particle
 * passes (e.g. R11G11B10F + RG8 + R11G11B10F + D24S8 = 27.69 MB/tile):
 *   A. Exact redundant OMSetRenderTargets elision (when no PS UAVs are bound).
 *   B. Deferred dsv_ro -> dsv_rw promotion: when a depth-read-only DSV is bound
 *      and the guest calls OMSetRenderTargets with the same RTVs and a writable
 *      DSV of the exact same resource + subresource, keep hw_dsv = dsv_ro bound
 *      on DXVK while recording logical_dsv = dsv_rw (holding a COM reference so
 *      lifetime is safe). Never defer dsv_rw -> dsv_ro.
 *      Materialize hw_dsv = logical_dsv immediately before:
 *        1. Any Draw* where active DepthStencilState writes depth or stencil
 *           (including NULL default DS state and dseqzfill-overridden DS state).
 *        2. Any ClearDepthStencilView targeting the same depth resource.
 *        3. Any OMGetRenderTargets / OMGetRenderTargetsAndUnorderedAccessViews.
 *        4. Any CopyResource / CopySubresourceRegion / ResolveSubresource / Present.
 *        5. Any graphics SRV bind aliasing the deferred depth resource (so DXVK's
 *           TestSrvHazards rejects it identically to raw D3D11).
 *      On entering deferred dsv_rw, any graphics SRV slot already referencing
 *      the depth resource is unbound via XXSetShaderResources(slot, 1, &null),
 *      matching D3D11 ResolveOmSrvHazards without ending the Vulkan render pass.
 *
 * Activation (resolved once at first OMSetRenderTargets call):
 *   - Env SE64_TILEOPT=1 (or 0 to force off)
 *   - Or run-dir switch file se64.tileopt (same directory rule as se64.ctl). */
#include <d3d11.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace se64_tileopt {

static constexpr uint32_t kLogPresentInterval = 300;
static constexpr unsigned kGfxSrvStages = 5; /* 0=PS, 1=VS, 2=GS, 3=HS, 4=DS */
static constexpr unsigned kSrvSlots = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT; /* 128 */

enum class FlushReason : uint8_t {
 Write = 0,
 Clear = 1,
 Get = 2,
 Other = 3,
};

struct DsvMeta {
 ID3D11DepthStencilView* dsv = nullptr;
 ID3D11Resource* resource = nullptr; /* identity only, released after query */
 DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
 D3D11_DSV_DIMENSION dim = D3D11_DSV_DIMENSION_UNKNOWN;
 UINT flags = 0;
 UINT mip = 0;
 UINT first_slice = 0;
 UINT array_size = 0;
};

struct DsWriteEntry {
 ID3D11DepthStencilState* ds = nullptr;
 bool writes = true;
};

inline int read_switch_present(const char* leaf) {
 static const char* const names[2] = {"SE64_LIVECTL_FILE", "SE64_LIVECTL_FILE_ALT"};
 const size_t ln = std::strlen(leaf);
 if (ln > 31) return 0;
 for (unsigned i = 0; i < 2; ++i) {
  const char* p = std::getenv(names[i]);
  const size_t n = p ? std::strlen(p) : 0;
  if (n < 8 || n > 480 || std::strcmp(p + n - 8, "se64.ctl")) continue;
  char path[512];
  std::memcpy(path, p, n - 8);
  std::memcpy(path + n - 8, leaf, ln + 1);
  FILE* f = std::fopen(path, "r");
  if (!f) continue;
  std::fclose(f);
  return 1;
 }
 return 0;
}

inline bool same_subresource(const DsvMeta& a, const DsvMeta& b) {
 return a.resource != nullptr &&
        a.resource == b.resource &&
        a.format == b.format &&
        a.dim == b.dim &&
        a.mip == b.mip &&
        a.first_slice == b.first_slice &&
        a.array_size == b.array_size;
}

inline void unbind_gfx_srv_slot(ID3D11DeviceContext* ctx, unsigned stage, UINT slot) {
 ID3D11ShaderResourceView* null_srv = nullptr;
 switch (stage) {
  case 0: ctx->PSSetShaderResources(slot, 1, &null_srv); break;
  case 1: ctx->VSSetShaderResources(slot, 1, &null_srv); break;
  case 2: ctx->GSSetShaderResources(slot, 1, &null_srv); break;
  case 3: ctx->HSSetShaderResources(slot, 1, &null_srv); break;
  case 4: ctx->DSSetShaderResources(slot, 1, &null_srv); break;
  default: break;
 }
}

struct __attribute__((visibility("hidden"))) State {
 int mode = -1; /* -1 unresolved, 0 off, 1 on */
 std::FILE* log_out = nullptr; /* nullptr -> stderr */
 int (*switch_reader)(const char* leaf) = nullptr;

 /* Tracked OM binding state */
 bool om_valid = false;
 bool deferred = false;
 bool hw_dsv_released = false;
 bool logical_dsv_released = false;
 uint32_t hw_rt_count = 0;
 ID3D11RenderTargetView* hw_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
 ID3D11DepthStencilView* hw_dsv = nullptr;
 ID3D11DepthStencilView* logical_dsv = nullptr; /* AddRef'd IFF deferred == true */
 ID3D11Resource* deferred_depth_res = nullptr;  /* identity of logical_dsv's resource while deferred */

 /* Tracked DepthStencilState */
 bool ds_valid = false;
 ID3D11DepthStencilState* cur_ds = nullptr;

 /* Tracked graphics SRV resource identities (never dereferenced; zero UAF risk) */
 ID3D11Resource* srv_res[kGfxSrvStages][kSrvSlots]{};
 uint64_t srv_nonnull[kGfxSrvStages][2]{};

 /* Small lazy metadata caches */
 std::vector<DsvMeta> dsv_cache;
 std::vector<DsWriteEntry> ds_write_cache;

 /* Counters */
 uint64_t om_calls = 0;
 uint64_t om_dedup = 0;
 uint64_t dsv_flip_elided = 0;
 uint64_t dsv_flush_write = 0;
 uint64_t dsv_flush_clear = 0;
 uint64_t dsv_flush_get = 0;
 uint64_t dsv_flush_other = 0;
 uint64_t presents = 0;

 bool enabled() const { return mode == 1; }
 bool is_deferred() const { return deferred; }

 void resolve_mode() {
  if (__builtin_expect(mode >= 0, 1)) return;
  const char* env = std::getenv("SE64_TILEOPT");
  int m = 0;
  if (env && env[0]) {
   m = (env[0] == '1' && !env[1]) ? 1 : 0;
  } else {
   m = switch_reader ? (switch_reader("se64.tileopt") ? 1 : 0)
                     : (read_switch_present("se64.tileopt") ? 1 : 0);
  }
  mode = m;
  std::fprintf(log_out ? log_out : stderr, "d3d11 control tileopt=%d\n", mode);
 }

 void log_stats(const char* tag) {
  if (!enabled() || om_calls == 0) return;
  std::FILE* out = log_out ? log_out : stderr;
  std::fprintf(out,
   "se64_tileopt %s om_calls=%llu om_dedup=%llu dsv_flip_elided=%llu dsv_flush_write=%llu dsv_flush_clear=%llu dsv_flush_get=%llu dsv_flush_other=%llu\n",
   tag,
   (unsigned long long)om_calls,
   (unsigned long long)om_dedup,
   (unsigned long long)dsv_flip_elided,
   (unsigned long long)dsv_flush_write,
   (unsigned long long)dsv_flush_clear,
   (unsigned long long)dsv_flush_get,
   (unsigned long long)dsv_flush_other);
 }

 void drop_deferred_ref() {
  if (deferred) {
   ID3D11DepthStencilView* old = logical_dsv;
   deferred = false;
   logical_dsv = hw_dsv;
   logical_dsv_released = hw_dsv_released;
   deferred_depth_res = nullptr;
   if (old) old->Release();
  }
 }

 void clear_srv_tracking() {
  for (unsigned s = 0; s < kGfxSrvStages; ++s) {
   srv_nonnull[s][0] = 0;
   srv_nonnull[s][1] = 0;
   std::memset(srv_res[s], 0, sizeof(srv_res[s]));
  }
 }

 void reset() {
  drop_deferred_ref();
  om_valid = false;
  hw_dsv_released = false;
  logical_dsv_released = false;
  hw_rt_count = 0;
  for (unsigned i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) hw_rtvs[i] = nullptr;
  hw_dsv = nullptr;
  logical_dsv = nullptr;
  deferred_depth_res = nullptr;
  ds_valid = false;
  cur_ds = nullptr;
  clear_srv_tracking();
  dsv_cache.clear();
  ds_write_cache.clear();
 }

 void release() {
  log_stats("shutdown");
  reset();
 }

 DsvMeta get_dsv_meta(ID3D11DepthStencilView* dsv, bool allow_cache = true) {
  for (const auto& e : dsv_cache) {
   if (e.dsv == dsv) return e;
  }
  DsvMeta m{};
  m.dsv = dsv;
  if (dsv) {
   D3D11_DEPTH_STENCIL_VIEW_DESC d{};
   dsv->GetDesc(&d);
   m.format = d.Format;
   m.dim = d.ViewDimension;
   m.flags = d.Flags;
   ID3D11Resource* res = nullptr;
   dsv->GetResource(&res);
   if (res) {
    m.resource = res;
    res->Release();
   }
   switch (d.ViewDimension) {
    case D3D11_DSV_DIMENSION_TEXTURE1D:
     m.mip = d.Texture1D.MipSlice; m.first_slice = 0; m.array_size = 1; break;
    case D3D11_DSV_DIMENSION_TEXTURE1DARRAY:
     m.mip = d.Texture1DArray.MipSlice; m.first_slice = d.Texture1DArray.FirstArraySlice; m.array_size = d.Texture1DArray.ArraySize; break;
    case D3D11_DSV_DIMENSION_TEXTURE2D:
     m.mip = d.Texture2D.MipSlice; m.first_slice = 0; m.array_size = 1; break;
    case D3D11_DSV_DIMENSION_TEXTURE2DARRAY:
     m.mip = d.Texture2DArray.MipSlice; m.first_slice = d.Texture2DArray.FirstArraySlice; m.array_size = d.Texture2DArray.ArraySize; break;
    case D3D11_DSV_DIMENSION_TEXTURE2DMS:
     m.mip = 0; m.first_slice = 0; m.array_size = 1; break;
    case D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY:
     m.mip = 0; m.first_slice = d.Texture2DMSArray.FirstArraySlice; m.array_size = d.Texture2DMSArray.ArraySize; break;
    default:
     m.resource = nullptr; break;
   }
  }
  if (allow_cache) dsv_cache.push_back(m);
  return m;
 }

 static bool query_ds_writes(ID3D11DepthStencilState* ds) {
  if (!ds) return true; /* D3D11 default DepthStencilState: DepthEnable=TRUE, DepthWriteMask=ALL */
  D3D11_DEPTH_STENCIL_DESC d{};
  ds->GetDesc(&d);
  const bool writes_depth = (d.DepthEnable != FALSE) && (d.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO);
  const bool writes_stencil = (d.StencilEnable != FALSE) && (d.StencilWriteMask != 0);
  return writes_depth || writes_stencil;
 }

 bool ds_state_writes(ID3D11DepthStencilState* ds) {
  if (!ds) return true; /* D3D11 default DepthStencilState: DepthEnable=TRUE, DepthWriteMask=ALL */
  for (const auto& e : ds_write_cache) {
   if (e.ds == ds) return e.writes;
  }
  const bool w = query_ds_writes(ds);
  ds_write_cache.push_back(DsWriteEntry{ds, w});
  return w;
 }

 /* Unbind any graphics SRV slot referencing `res` on `ctx` without changing OM attachments.
  * When `emit_native == false`, only clears our mirror (because DXVK already resolved it). */
 bool resolve_srv_hazards_for_resource(ID3D11DeviceContext* ctx, ID3D11Resource* res, bool emit_native) {
  if (!res) return false;
  bool unbound_any = false;
  for (unsigned st = 0; st < kGfxSrvStages; ++st) {
   for (unsigned word = 0; word < 2; ++word) {
    uint64_t bits = srv_nonnull[st][word];
    while (bits) {
     const unsigned bit = (unsigned)__builtin_ctzll(bits);
     bits &= (bits - 1);
     const unsigned slot = word * 64u + bit;
     if (srv_res[st][slot] == res) {
      srv_res[st][slot] = nullptr;
      srv_nonnull[st][word] &= ~(UINT64_C(1) << bit);
      if (emit_native && ctx) unbind_gfx_srv_slot(ctx, st, slot);
      unbound_any = true;
     }
    }
   }
  }
  return unbound_any;
 }

 void materialize(ID3D11DeviceContext* ctx, FlushReason reason) {
  if (!deferred) return;
  ID3D11DepthStencilView* target_dsv = logical_dsv;
  deferred = false;
  deferred_depth_res = nullptr;
  hw_dsv = target_dsv;
  hw_dsv_released = logical_dsv_released;
  if (ctx) {
   ctx->OMSetRenderTargets(hw_rt_count, hw_rt_count ? hw_rtvs : nullptr, target_dsv);
  }
  if (target_dsv) target_dsv->Release(); /* drop our deferred ref AFTER ctx took its own */
  switch (reason) {
   case FlushReason::Write: ++dsv_flush_write; break;
   case FlushReason::Clear: ++dsv_flush_clear; break;
   case FlushReason::Get:   ++dsv_flush_get; break;
   case FlushReason::Other: ++dsv_flush_other; break;
  }
 }

 /* Intercepts OMSetRenderTargets(count, views, dsv).
  * Returns true iff the native OMSetRenderTargets call is ELIDED (caller skips native call).
  * Returns false iff caller MUST invoke ctx->OMSetRenderTargets(count, views, dsv). */
 bool on_om_set_render_targets(ID3D11DeviceContext* ctx, uint32_t count,
                               ID3D11RenderTargetView* const* views,
                               ID3D11DepthStencilView* dsv,
                               bool* srv_unbound_out = nullptr) {
  if (srv_unbound_out) *srv_unbound_out = false;
  if (__builtin_expect(mode < 0, 0)) resolve_mode();
  ++om_calls;
  if (__builtin_expect(!enabled(), 1)) return false;

  if (count > D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT) count = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
  ID3D11RenderTargetView* norm[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
  for (uint32_t i = 0; i < count; ++i) norm[i] = views ? views[i] : nullptr;

  bool same_rtvs = om_valid;
  if (same_rtvs) {
   for (uint32_t i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
    if (hw_rtvs[i] != norm[i]) { same_rtvs = false; break; }
   }
  }

  /* Optimization A: exact redundant OMSetRenderTargets (matches current logical binding) */
  if (same_rtvs && dsv == logical_dsv) {
   ++om_dedup;
   return true;
  }

  /* Optimization B1: returning from deferred dsv_rw back to hw_dsv (dsv_ro) -> ZERO HW change! */
  if (same_rtvs && deferred && dsv == hw_dsv) {
   drop_deferred_ref();
   ++dsv_flip_elided;
   return true;
  }

  /* Optimization B2: defer dsv_ro -> dsv_rw on identical RTVs and same depth subresource.
   * NEVER defer dsv_rw -> dsv_ro (so depth-as-SRV sampling always sees read-only layout). */
  if (same_rtvs && !deferred && hw_dsv != nullptr && dsv != nullptr && hw_dsv != dsv) {
   const DsvMeta m_hw = get_dsv_meta(hw_dsv, !hw_dsv_released);
   const DsvMeta m_new = get_dsv_meta(dsv, true);
   if (same_subresource(m_hw, m_new) &&
       (m_hw.flags & D3D11_DSV_READ_ONLY_DEPTH) != 0 &&
       m_new.flags == 0) {
    logical_dsv = dsv;
    logical_dsv_released = false;
    logical_dsv->AddRef();
    deferred = true;
    deferred_depth_res = m_new.resource;
    ++dsv_flip_elided;
    /* Mirror D3D11 ResolveOmSrvHazards for writable DSV without breaking the Vulkan render pass. */
    const bool ub = resolve_srv_hazards_for_resource(ctx, deferred_depth_res, true);
    if (srv_unbound_out) *srv_unbound_out = ub;
    return true;
   }
  }

  /* Non-elided native OMSetRenderTargets: drop any stale deferred ref and record new HW state. */
  drop_deferred_ref();
  hw_rt_count = count;
  for (uint32_t i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) hw_rtvs[i] = norm[i];
  hw_dsv = dsv;
  logical_dsv = dsv;
  hw_dsv_released = false;
  logical_dsv_released = false;
  om_valid = true;

  /* Mirror DXVK's ResolveOmSrvHazards for writable DSVs in our SRV resource mirror. */
  if (dsv) {
   const DsvMeta m_new = get_dsv_meta(dsv);
   if (m_new.resource && (m_new.flags & D3D11_DSV_READ_ONLY_DEPTH) == 0) {
    resolve_srv_hazards_for_resource(nullptr, m_new.resource, false);
   }
  }
  return false;
 }

 void on_om_uav() {
  if (__builtin_expect(!enabled(), 1)) return;
  drop_deferred_ref();
  om_valid = false; /* PS UAVs may now be bound; next OMSetRenderTargets must not be deduped */
 }

 void on_om_set_ds_state(ID3D11DepthStencilState* eff_ds) {
  if (__builtin_expect(!enabled(), 1)) return;
  cur_ds = eff_ds;
  ds_valid = true;
 }

 /* Called right before any native Draw* call (and AFTER ge1p_pre/dseqzfill DS override!). */
 __attribute__((noinline,cold)) void before_draw_slow(ID3D11DeviceContext* ctx, bool ds_overridden) {
  bool writes = true;
  if (!ds_overridden && ds_valid) {
   writes = ds_state_writes(cur_ds);
  } else if (ctx) {
   ID3D11DepthStencilState* active_ds = nullptr;
   UINT ref = 0;
   ctx->OMGetDepthStencilState(&active_ds, &ref);
   /* Do NOT insert into ds_write_cache here: active_ds may be a temporary override
    * variant or a guest-released-while-bound state that will never notify on_ds_state_released(). */
   writes = query_ds_writes(active_ds);
   if (active_ds) active_ds->Release();
  }
  if (writes) materialize(ctx, FlushReason::Write);
 }
 inline __attribute__((always_inline)) void before_draw(ID3D11DeviceContext* ctx, bool ds_overridden) {
  if (__builtin_expect(!deferred, 1)) return;
  before_draw_slow(ctx, ds_overridden);
 }

 void before_clear_dsv(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* target_dsv) {
  if (__builtin_expect(!deferred, 1)) return;
  if (!target_dsv) return;
  if (target_dsv == logical_dsv || target_dsv == hw_dsv) {
   materialize(ctx, FlushReason::Clear);
   return;
  }
  const DsvMeta m = get_dsv_meta(target_dsv);
  if (m.resource && m.resource == deferred_depth_res) {
   materialize(ctx, FlushReason::Clear);
  }
 }

 void before_om_get(ID3D11DeviceContext* ctx) {
  if (__builtin_expect(!deferred, 1)) return;
  materialize(ctx, FlushReason::Get);
 }

 void before_transfer(ID3D11DeviceContext* ctx, ID3D11Resource* dst = nullptr, ID3D11Resource* src = nullptr) {
  if (__builtin_expect(!deferred, 1)) return;
  if ((dst || src) && deferred_depth_res && dst != deferred_depth_res && src != deferred_depth_res) return;
  materialize(ctx, FlushReason::Other);
 }

 /* Called right before graphics XXSetShaderResources(start, count, views).
  * `stage`: 0=PS, 1=VS, 2=GS, 3=HS, 4=DS.
  * `resources_opt`: optional parallel array of pre-resolved ID3D11Resource* (from bridge parent). */
 void on_set_gfx_srvs(ID3D11DeviceContext* ctx, unsigned stage, uint32_t start, uint32_t count,
                      ID3D11ShaderResourceView* const* views,
                      ID3D11Resource* const* resources_opt = nullptr) {
  if (__builtin_expect(!enabled(), 1)) return;
  if (stage >= kGfxSrvStages || start >= kSrvSlots) return;
  if (count > kSrvSlots - start) count = kSrvSlots - start;
  for (uint32_t i = 0; i < count; ++i) {
   ID3D11ShaderResourceView* sv = views ? views[i] : nullptr;
   ID3D11Resource* r = nullptr;
   if (sv) {
    if (resources_opt && resources_opt[i]) {
     r = resources_opt[i];
    } else {
     sv->GetResource(&r);
     if (r) r->Release();
    }
    /* If guest tries to bind the deferred depth resource as a graphics SRV while
     * logical_dsv is writable, materialize dsv_rw BEFORE native SetShaderResources
     * so DXVK's TestSrvHazards rejects/nulls it identically to raw D3D11! */
    if (__builtin_expect(deferred && r != nullptr && r == deferred_depth_res, 0)) {
     materialize(ctx, FlushReason::Other);
     r = nullptr; /* DXVK will bind NULL for this hazardous slot */
    }
   }
   const unsigned slot = start + i;
   const unsigned word = slot >> 6;
   const uint64_t bit = UINT64_C(1) << (slot & 63u);
   srv_res[stage][slot] = r;
   if (r) srv_nonnull[stage][word] |= bit;
   else   srv_nonnull[stage][word] &= ~bit;
  }
 }

 /* Wave 65 (bfdd32): Hot always_inline PS SRV tracker for start+count<=16 with pre-resolved resources. */
 __attribute__((always_inline)) void on_set_ps_srvs_fast(
     ID3D11DeviceContext* ctx, uint32_t start, uint32_t count,
     ID3D11ShaderResourceView* const* views, ID3D11Resource* const* resources) {
  uint64_t mask = srv_nonnull[0][0];
  ID3D11Resource** dst = srv_res[0] + start;
  const bool def = deferred;
  ID3D11Resource* const ddr = deferred_depth_res;
  for (uint32_t i = 0; i < count; ++i) {
   ID3D11ShaderResourceView* const sv = views[i];
   ID3D11Resource* r = nullptr;
   if (sv) {
    r = resources[i];
    if (__builtin_expect(!r, 0)) {
     sv->GetResource(&r);
     if (r) r->Release();
    }
    if (__builtin_expect(def && r != nullptr && r == ddr, 0)) {
     materialize(ctx, FlushReason::Other);
     r = nullptr;
    }
   }
   dst[i] = r;
   const uint64_t bit = UINT64_C(1) << (start + i);
   if (r) mask |= bit; else mask &= ~bit;
  }
  srv_nonnull[0][0] = mask;
 }

 void on_clear_state() {
  if (__builtin_expect(!enabled(), 1)) return;
  drop_deferred_ref();
  om_valid = false;
  hw_dsv_released = false;
  logical_dsv_released = false;
  hw_rt_count = 0;
  for (unsigned i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) hw_rtvs[i] = nullptr;
  hw_dsv = nullptr;
  logical_dsv = nullptr;
  ds_valid = false;
  cur_ds = nullptr;
  clear_srv_tracking();
 }

 void on_present(ID3D11DeviceContext* ctx) {
  if (__builtin_expect(!enabled(), 1)) return;
  if (deferred) materialize(ctx, FlushReason::Other);
  ++presents;
  if ((presents % kLogPresentInterval) == 0) log_stats("periodic");
 }

 void on_dsv_released(ID3D11DepthStencilView* dsv) {
  if (!dsv) return;
  if (hw_dsv == dsv) hw_dsv_released = true;
  if (logical_dsv == dsv) logical_dsv_released = true;
  if (dsv_cache.empty()) return;
  for (size_t i = 0; i < dsv_cache.size(); ++i) {
   if (dsv_cache[i].dsv == dsv) {
    dsv_cache[i] = dsv_cache.back();
    dsv_cache.pop_back();
    break;
   }
  }
 }

 void on_ds_state_released(ID3D11DepthStencilState* ds) {
  if (!ds) return;
  if (ds_valid && cur_ds == ds) { ds_valid = false; cur_ds = nullptr; }
  for (size_t i = 0; i < ds_write_cache.size(); ++i) {
   if (ds_write_cache[i].ds == ds) {
    ds_write_cache[i] = ds_write_cache.back();
    ds_write_cache.pop_back();
    break;
   }
  }
 }
};

} /* namespace se64_tileopt */
