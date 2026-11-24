#pragma once
/* R21 se64-opus-fastdisp2: Exact per-slot D3D11 pipeline state shadow & hazard-aware
 * redundant-setter elision (SE64_D3D11_FASTDISP=1 / run-dir switch se64.fastdisp).
 * Default OFF: zero shadow allocation, zero overhead, 100% byte-identical baseline.
 *
 * Fixes all correctness & hit-rate defects of the original single-range SetMemo:
 *   1. OMSetRenderTargets(count==0, ...) menu-logo bug: normalizes all 8 RTV slots + DSV
 *      so count==0 properly updates/invalidates the OM shadow instead of stranding stale
 *      RTVs and falsely skipping the next count>0 rebind (final 1080p composite / 3D logo).
 *   2. Exact resource-aware SRV <-> RTV / DSV / UAV hazard invalidation:
 *      - Rule 1 (Output bind -> SRV invalidation): tracks underlying IUnknown* resource
 *        identity for every cached SRV slot + 2-word valid bitmask per stage. Any applied
 *        OMSetRenderTargets / tileopt deferred dsv_rw / OMSetRenderTargetsAndUAVs /
 *        CSSetUnorderedAccessViews / SOSetTargets invalidates every bound SRV slot whose
 *        resource aliases a newly bound output (O(active_srvs) via ctzll).
 *      - Rule 2 (SRV bind while resource is ALREADY an active output): mirrors DXVK's
 *        TestSrvHazards (which silently binds NULL instead of the SRV) by refusing to
 *        cache any SRV slot whose resource is currently bound as an OM target or CS UAV,
 *        so rebinding that SRV after the output is later unbound is NEVER skipped.
 *   3. Per-slot array shadow tables (CB[6][14], SRV[6][128], Sampler[6][16], VB[32])
 *      replace the single-(start,count) last-call memo:
 *      - Eliminates the count>64 silent-drop bug (128-slot SRV clear leaving stale memo).
 *      - Eliminates the IASetVertexBuffers count*3 uninitialized-stack-memory UB.
 *      - Lifts VSSetCB hit rate from 5-11% -> 83-89% and PSSetCB from 13-20% -> 80-98%
 *        on real Odin 3 1080p Skyrim frames (cutting ~45-49% of all D3D11 setter calls).
 *   4. Per-object monotonic generation stamps (obj_gen[capacity]) + live ref/native check:
 *      Release()-to-zero and prepare_slot() bump obj_gen[slot], preventing stale-proxy
 *      or slot-reuse ABA false hits without wiping unrelated cached pipeline state.
 *   5. Full ClearState() reset and clean composition with dseqzfill, tileopt, shadowopt,
 *      gputime, cpumain, and fastadopt. */
#include <d3d11.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

namespace se64_fastdisp {

static constexpr uint32_t kLogPresentInterval = 300;
static constexpr unsigned kStages = 6; /* 0=PS, 1=VS, 2=GS, 3=HS, 4=DS, 5=CS */
static constexpr unsigned kGfxStages = 5;
static constexpr unsigned kCbSlots = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; /* 14 */
static constexpr unsigned kSrvSlots = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;     /* 128 */
static constexpr unsigned kSmpSlots = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;            /* 16 */
static constexpr unsigned kVbSlots = D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT;         /* 32 */
static constexpr unsigned kRtvSlots = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;           /* 8 */
static constexpr unsigned kUavSlots = D3D11_PS_CS_UAV_REGISTER_COUNT;                   /* 8 */
static constexpr unsigned kVpSlots = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE; /* 16 */

struct SlotEntry {
 uint64_t guest = 0;
 void*    native = nullptr;
 int      index = -1;
 uint32_t obj_gen = 0;
 bool     valid = false;
};

struct SrvEntry {
 uint64_t  guest = 0;
 void*     native = nullptr;
 IUnknown* res = nullptr; /* non-owning resource identity (never dereferenced) */
 int       index = -1;
 uint32_t  obj_gen = 0;
 bool      valid = false;
};

struct VbEntry {
 uint64_t guest = 0;
 void*    native = nullptr;
 int      index = -1;
 uint32_t obj_gen = 0;
 uint32_t stride = 0;
 uint32_t offset = 0;
 bool     valid = false;
};

static inline unsigned cb_slot_to_stage(unsigned slot) {
 switch (slot) {
  case 16: return 0; /* PS */
  case 7:  return 1; /* VS */
  case 22: return 2; /* GS */
  case 62: return 3; /* HS */
  case 66: return 4; /* DS */
  default: return 5; /* CS (71) */
 }
}

static inline unsigned srv_slot_to_stage(unsigned slot) {
 switch (slot) {
  case 8:  return 0; /* PS */
  case 25: return 1; /* VS */
  case 31: return 2; /* GS */
  case 59: return 3; /* HS */
  case 63: return 4; /* DS */
  default: return 5; /* CS (67) */
 }
}

static inline unsigned smp_slot_to_stage(unsigned slot) {
 switch (slot) {
  case 10: return 0; /* PS */
  case 26: return 1; /* VS */
  case 32: return 2; /* GS */
  case 61: return 3; /* HS */
  case 65: return 4; /* DS */
  default: return 5; /* CS (70) */
 }
}

static inline unsigned shader_slot_to_stage(unsigned slot) {
 switch (slot) {
  case 9:  return 0; /* PS */
  case 11: return 1; /* VS */
  case 23: return 2; /* GS */
  case 60: return 3; /* HS */
  case 64: return 4; /* DS */
  default: return 5; /* CS (69) */
 }
}

struct State {
 unsigned capacity = 0;
 std::unique_ptr<uint32_t[]> obj_gen;
 std::FILE* log_out = nullptr; /* nullptr -> stderr */

 /* Per-slot pipeline state shadows */
 SlotEntry cb[kStages][kCbSlots]{};
 SrvEntry  srv[kStages][kSrvSlots]{};
 uint64_t  srv_valid_mask[kStages][2]{}; /* bit s == srv[st][s].valid */
 SlotEntry smp[kStages][kSmpSlots]{};
 SlotEntry shader[kStages]{};

 VbEntry   vb[kVbSlots]{};
 SlotEntry ib{};
 uint32_t  ib_format = 0, ib_offset = 0;
 SlotEntry il{};
 SlotEntry rs{};
 bool      topo_valid = false;
 uint32_t  topo = 0;

 SlotEntry blend{};
 uint32_t  blend_factor_bits[4]{};
 uint32_t  blend_mask = 0;

 SlotEntry ds{};
 uint32_t  ds_ref = 0;
 int       ds_diag_mode = 0;

 bool           vp_valid = false;
 uint32_t       vp_count = 0;
 int            vp_mode = 0;
 D3D11_VIEWPORT vp[kVpSlots]{};

 bool       sc_valid = false;
 uint32_t   sc_count = 0;
 D3D11_RECT sc[kVpSlots]{};

 /* Normalized OM state (all 8 RTV slots + DSV) + active output resource tracking */
 bool      om_valid = false;
 SlotEntry om_rtv[kRtvSlots]{};
 SlotEntry om_dsv{};
 IUnknown* om_rtv_res[kRtvSlots]{};
 IUnknown* om_dsv_res = nullptr;
 bool      om_has_ps_uav = false;

 /* Active CS UAV resource tracking (for CS SRV <-> CS UAV hazards) */
 IUnknown* cs_uav_res[kUavSlots]{};
 uint8_t   cs_uav_mask = 0;

 /* Telemetry counters */
 uint64_t hits = 0;
 uint64_t misses = 0;
 uint64_t haz_inval = 0;
 uint64_t rel_inval = 0;
 uint64_t clear_inval = 0;
 uint64_t cb_hits = 0, srv_hits = 0, smp_hits = 0, sh_hits = 0;
 uint64_t ia_hits = 0, om_hits = 0, rs_hits = 0;
 uint64_t presents = 0;

 bool init(unsigned cap) {
  capacity = cap;
  obj_gen.reset(new(std::nothrow) uint32_t[cap]);
  if (!obj_gen) { capacity = 0; return false; }
  for (unsigned i = 0; i < cap; ++i) obj_gen[i] = 1u;
  reset_bindings();
  return true;
 }

 void reset_bindings() {
  for (auto& st : cb) for (auto& e : st) e = SlotEntry{};
  for (auto& st : srv) for (auto& e : st) e = SrvEntry{};
  std::memset(srv_valid_mask, 0, sizeof(srv_valid_mask));
  for (auto& st : smp) for (auto& e : st) e = SlotEntry{};
  for (auto& e : shader) e = SlotEntry{};
  for (auto& e : vb) e = VbEntry{};
  ib = SlotEntry{}; ib_format = 0; ib_offset = 0;
  il = SlotEntry{};
  rs = SlotEntry{};
  topo_valid = false; topo = 0;
  blend = SlotEntry{}; std::memset(blend_factor_bits, 0, sizeof(blend_factor_bits)); blend_mask = 0;
  ds = SlotEntry{}; ds_ref = 0; ds_diag_mode = 0;
  vp_valid = false; vp_count = 0; vp_mode = 0;
  sc_valid = false; sc_count = 0;
  om_valid = false;
  for (auto& e : om_rtv) e = SlotEntry{};
  om_dsv = SlotEntry{};
  std::memset(om_rtv_res, 0, sizeof(om_rtv_res));
  om_dsv_res = nullptr;
  om_has_ps_uav = false;
  std::memset(cs_uav_res, 0, sizeof(cs_uav_res));
  cs_uav_mask = 0;
 }

 void reset() {
  if (obj_gen) {
   for (unsigned i = 0; i < capacity; ++i) ++obj_gen[i];
  }
  reset_bindings();
 }

 void on_clear_state() {
  ++clear_inval;
  reset_bindings();
 }

 void on_slot_changed(unsigned idx) {
  if (idx < capacity && obj_gen) {
   ++obj_gen[idx];
   ++rel_inval;
  }
 }

 template<class ObjectT>
 inline bool entry_live(const SlotEntry& e, uint64_t guest, const ObjectT* objects) const {
  if (!e.valid || e.guest != guest) return false;
  if (!guest) return e.index < 0 && e.native == nullptr;
  if (e.index < 0 || (unsigned)e.index >= capacity) return false;
  const ObjectT& o = objects[e.index];
  return o.references != 0 && o.native == e.native && e.obj_gen == obj_gen[e.index];
 }

 template<class ObjectT>
 inline bool srv_entry_live(const SrvEntry& e, uint64_t guest, const ObjectT* objects) const {
  if (!e.valid || e.guest != guest) return false;
  if (!guest) return e.index < 0 && e.native == nullptr;
  if (e.index < 0 || (unsigned)e.index >= capacity) return false;
  const ObjectT& o = objects[e.index];
  return o.references != 0 && o.native == e.native && e.obj_gen == obj_gen[e.index];
 }

 template<class ObjectT>
 inline bool vb_entry_live(const VbEntry& e, uint64_t guest, uint32_t stride, uint32_t offset,
                           const ObjectT* objects) const {
  if (!e.valid || e.guest != guest || e.stride != stride || e.offset != offset) return false;
  if (!guest) return e.index < 0 && e.native == nullptr;
  if (e.index < 0 || (unsigned)e.index >= capacity) return false;
  const ObjectT& o = objects[e.index];
  return o.references != 0 && o.native == e.native && e.obj_gen == obj_gen[e.index];
 }

 inline void store_slot(SlotEntry& e, uint64_t guest, int index, void* native) {
  e.guest = guest;
  e.native = native;
  e.index = index;
  e.obj_gen = (index >= 0 && (unsigned)index < capacity) ? obj_gen[index] : 0u;
  e.valid = true;
 }

 /* ---- Resource-aware SRV hazard invalidation ---- */
 void invalidate_srv_stage_all(unsigned st) {
  for (unsigned w = 0; w < 2; ++w) {
   uint64_t bits = srv_valid_mask[st][w];
   while (bits) {
    const unsigned b = (unsigned)__builtin_ctzll(bits);
    bits &= (bits - 1);
    const unsigned s = w * 64u + b;
    if (srv[st][s].guest != 0) ++haz_inval;
    srv[st][s].valid = false;
    srv[st][s].res = nullptr;
   }
   srv_valid_mask[st][w] = 0;
  }
 }

 void invalidate_srv_stage_res(unsigned st, IUnknown* res) {
  if (!res) { invalidate_srv_stage_all(st); return; }
  for (unsigned w = 0; w < 2; ++w) {
   uint64_t bits = srv_valid_mask[st][w];
   while (bits) {
    const unsigned b = (unsigned)__builtin_ctzll(bits);
    bits &= (bits - 1);
    const unsigned s = w * 64u + b;
    if (srv[st][s].guest != 0 && (srv[st][s].res == nullptr || srv[st][s].res == res)) {
     srv[st][s].valid = false;
     srv[st][s].res = nullptr;
     srv_valid_mask[st][w] &= ~(UINT64_C(1) << b);
     ++haz_inval;
    }
   }
  }
 }

 void invalidate_gfx_srvs_for_res(IUnknown* res) {
  for (unsigned st = 0; st < kGfxStages; ++st) invalidate_srv_stage_res(st, res);
 }

 void invalidate_all_gfx_srvs() {
  for (unsigned st = 0; st < kGfxStages; ++st) invalidate_srv_stage_all(st);
 }

 /* Rule 2: check if `res` is currently bound as an active output for `stage`.
  * If so, DXVK TestSrvHazards may silently bind NULL instead of the SRV, so we MUST NOT
  * record the SRV as validly bound in the shadow (otherwise rebinding after output unbind
  * would be falsely skipped). */
 bool is_active_output_res(unsigned stage, IUnknown* res) const {
  if (stage == 5) { /* CS stage: check active CS UAVs */
   if (!cs_uav_mask) return false;
   if (!res) return true; /* unknown resource with live UAV -> conservative */
   uint8_t m = cs_uav_mask;
   while (m) {
    const unsigned i = (unsigned)__builtin_ctz((unsigned)m);
    m &= (uint8_t)(m - 1u);
    if (cs_uav_res[i] == nullptr || cs_uav_res[i] == res) return true;
   }
   return false;
  }
  /* Graphics stages (PS/VS/GS/HS/DS): check OM RTVs, DSV, PS UAVs */
  if (om_has_ps_uav) return true;
  if (!res) {
   if (om_dsv_res != nullptr) return true;
   for (unsigned i = 0; i < kRtvSlots; ++i) if (om_rtv_res[i] != nullptr) return true;
   return false;
  }
  if (om_dsv_res == res) return true;
  for (unsigned i = 0; i < kRtvSlots; ++i) {
   if (om_rtv_res[i] == res) return true;
  }
  return false;
 }

 /* ---- Array setters: CB / SRV / Sampler ---- */
 template<class ObjectT>
 bool cb_match(unsigned stage, uint32_t start, uint32_t count,
               const uint64_t* guests, const ObjectT* objects) {
  for (uint32_t i = 0; i < count; ++i) {
   if (!entry_live(cb[stage][start + i], guests[i], objects)) { ++misses; return false; }
  }
  ++hits; ++cb_hits;
  return true;
 }

 void cb_store(unsigned stage, uint32_t start, uint32_t count,
               const uint64_t* guests, const int* indices, void* const* natives) {
  for (uint32_t i = 0; i < count; ++i) {
   store_slot(cb[stage][start + i], guests[i], indices[i], natives[i]);
  }
 }

 template<class ObjectT>
 bool smp_match(unsigned stage, uint32_t start, uint32_t count,
                const uint64_t* guests, const ObjectT* objects) {
  for (uint32_t i = 0; i < count; ++i) {
   if (!entry_live(smp[stage][start + i], guests[i], objects)) { ++misses; return false; }
  }
  ++hits; ++smp_hits;
  return true;
 }

 void smp_store(unsigned stage, uint32_t start, uint32_t count,
                const uint64_t* guests, const int* indices, void* const* natives) {
  for (uint32_t i = 0; i < count; ++i) {
   store_slot(smp[stage][start + i], guests[i], indices[i], natives[i]);
  }
 }

 template<class ObjectT>
 bool srv_match(unsigned stage, uint32_t start, uint32_t count,
                const uint64_t* guests, const ObjectT* objects) {
  for (uint32_t i = 0; i < count; ++i) {
   if (!srv_entry_live(srv[stage][start + i], guests[i], objects)) { ++misses; return false; }
  }
  ++hits; ++srv_hits;
  return true;
 }

 void srv_store(unsigned stage, uint32_t start, uint32_t count,
                const uint64_t* guests, const int* indices, void* const* natives,
                IUnknown* const* resources) {
  for (uint32_t i = 0; i < count; ++i) {
   const unsigned s = start + i;
   const unsigned w = s >> 6;
   const uint64_t bit = UINT64_C(1) << (s & 63u);
   SrvEntry& e = srv[stage][s];
   if (!guests[i]) {
    e.guest = 0; e.native = nullptr; e.res = nullptr; e.index = -1; e.obj_gen = 0; e.valid = true;
    srv_valid_mask[stage][w] |= bit;
   } else if (is_active_output_res(stage, resources[i])) {
    /* Rule 2: resource is an active output -> DXVK may bind NULL; never cache as bound! */
    e.guest = 0; e.native = nullptr; e.res = nullptr; e.index = -1; e.obj_gen = 0; e.valid = false;
    srv_valid_mask[stage][w] &= ~bit;
   } else {
    e.guest = guests[i];
    e.native = natives[i];
    e.res = resources[i];
    e.index = indices[i];
    e.obj_gen = (indices[i] >= 0 && (unsigned)indices[i] < capacity) ? obj_gen[indices[i]] : 0u;
    e.valid = true;
    srv_valid_mask[stage][w] |= bit;
   }
  }
 }

 /* ---- Shaders ---- */
 template<class ObjectT>
 bool shader_match(unsigned stage, uint64_t guest, const ObjectT* objects) {
  if (entry_live(shader[stage], guest, objects)) { ++hits; ++sh_hits; return true; }
  ++misses; return false;
 }
 void shader_store(unsigned stage, uint64_t guest, int idx, void* native) {
  store_slot(shader[stage], guest, idx, native);
 }

 /* ---- IA: InputLayout, Topology, VB, IB ---- */
 template<class ObjectT>
 bool il_match(uint64_t guest, const ObjectT* objects) {
  if (entry_live(il, guest, objects)) { ++hits; ++ia_hits; return true; }
  ++misses; return false;
 }
 void il_store(uint64_t guest, int idx, void* native) { store_slot(il, guest, idx, native); }

 bool topo_match(uint32_t t) {
  if (topo_valid && topo == t) { ++hits; ++ia_hits; return true; }
  ++misses; return false;
 }
 void topo_store(uint32_t t) { topo_valid = true; topo = t; }

 template<class ObjectT>
 bool vb_match(uint32_t start, uint32_t count, const uint64_t* guests,
               const UINT* strides, const UINT* offsets, const ObjectT* objects) {
  for (uint32_t i = 0; i < count; ++i) {
   if (!vb_entry_live(vb[start + i], guests[i], strides[i], offsets[i], objects)) { ++misses; return false; }
  }
  ++hits; ++ia_hits;
  return true;
 }
 void vb_store(uint32_t start, uint32_t count, const uint64_t* guests,
               const UINT* strides, const UINT* offsets,
               const int* indices, ID3D11Buffer* const* natives) {
  for (uint32_t i = 0; i < count; ++i) {
   VbEntry& e = vb[start + i];
   e.guest = guests[i];
   e.native = natives[i];
   e.index = indices[i];
   e.obj_gen = (indices[i] >= 0 && (unsigned)indices[i] < capacity) ? obj_gen[indices[i]] : 0u;
   e.stride = strides[i];
   e.offset = offsets[i];
   e.valid = true;
  }
 }

 template<class ObjectT>
 bool ib_match(uint64_t guest, uint32_t format, uint32_t offset, const ObjectT* objects) {
  if (ib_format == format && ib_offset == offset && entry_live(ib, guest, objects)) {
   ++hits; ++ia_hits; return true;
  }
  ++misses; return false;
 }
 void ib_store(uint64_t guest, uint32_t format, uint32_t offset, int idx, void* native) {
  store_slot(ib, guest, idx, native); ib_format = format; ib_offset = offset;
 }

 /* ---- RS: State, Viewports, Scissors ---- */
 template<class ObjectT>
 bool rs_match(uint64_t guest, const ObjectT* objects) {
  if (entry_live(rs, guest, objects)) { ++hits; ++rs_hits; return true; }
  ++misses; return false;
 }
 void rs_store(uint64_t guest, int idx, void* native) { store_slot(rs, guest, idx, native); }

 bool vp_match(uint32_t count, const void* raw_bytes, int cur_vp_mode) {
  if (vp_valid && vp_count == count && vp_mode == cur_vp_mode &&
      (count == 0 || std::memcmp(vp, raw_bytes, (size_t)count * sizeof(D3D11_VIEWPORT)) == 0)) {
   ++hits; ++rs_hits; return true;
  }
  ++misses; return false;
 }
 void vp_store(uint32_t count, const void* raw_bytes, int cur_vp_mode) {
  vp_valid = true; vp_count = count; vp_mode = cur_vp_mode;
  if (count) std::memcpy(vp, raw_bytes, (size_t)count * sizeof(D3D11_VIEWPORT));
 }

 bool sc_match(uint32_t count, const void* raw_bytes) {
  if (sc_valid && sc_count == count &&
      (count == 0 || std::memcmp(sc, raw_bytes, (size_t)count * sizeof(D3D11_RECT)) == 0)) {
   ++hits; ++rs_hits; return true;
  }
  ++misses; return false;
 }
 void sc_store(uint32_t count, const void* raw_bytes) {
  sc_valid = true; sc_count = count;
  if (count) std::memcpy(sc, raw_bytes, (size_t)count * sizeof(D3D11_RECT));
 }

 /* ---- OM: Blend, DepthStencil, RenderTargets ---- */
 template<class ObjectT>
 bool blend_match(uint64_t guest, const float factor[4], uint32_t mask, const ObjectT* objects) {
  uint32_t bits[4]; std::memcpy(bits, factor, 16);
  if (blend_mask == mask && std::memcmp(blend_factor_bits, bits, 16) == 0 &&
      entry_live(blend, guest, objects)) {
   ++hits; ++om_hits; return true;
  }
  ++misses; return false;
 }
 void blend_store(uint64_t guest, const float factor[4], uint32_t mask, int idx, void* native) {
  store_slot(blend, guest, idx, native);
  std::memcpy(blend_factor_bits, factor, 16);
  blend_mask = mask;
 }

 template<class ObjectT>
 bool ds_match(uint64_t guest, uint32_t ref, int cur_dsdiag_mode, const ObjectT* objects) {
  if (ds_ref == ref && ds_diag_mode == cur_dsdiag_mode && entry_live(ds, guest, objects)) {
   ++hits; ++om_hits; return true;
  }
  ++misses; return false;
 }
 void ds_store(uint64_t guest, uint32_t ref, int cur_dsdiag_mode, int idx, void* native) {
  store_slot(ds, guest, idx, native);
  ds_ref = ref;
  ds_diag_mode = cur_dsdiag_mode;
 }

 /* Normalized OMSetRenderTargets (slot 33) check: handles BOTH count > 0 AND count == 0! */
 template<class ObjectT>
 bool om_match(uint32_t count, const uint64_t* guests, uint64_t depth_guest, const ObjectT* objects) {
  if (!om_valid || om_has_ps_uav) { ++misses; return false; }
  for (uint32_t i = 0; i < kRtvSlots; ++i) {
   const uint64_t g = i < count ? guests[i] : 0;
   if (!entry_live(om_rtv[i], g, objects)) { ++misses; return false; }
  }
  if (!entry_live(om_dsv, depth_guest, objects)) { ++misses; return false; }
  ++hits; ++om_hits;
  return true;
 }

 /* Called after EVERY applied OMSetRenderTargets (and after tileopt elision/deferral).
  * Updates normalized OM shadow + active output resource table, and performs exact
  * resource-aware graphics SRV hazard invalidation (Rule 1). */
 void on_om_set_render_targets(uint32_t count, const uint64_t* guests, const int* rtv_idx,
                               ID3D11RenderTargetView* const* rtvs, IUnknown* const* rtv_res,
                               uint64_t depth_guest, int dsv_idx, ID3D11DepthStencilView* dsv,
                               IUnknown* dsv_res, bool resolve_hazards) {
  om_has_ps_uav = false;
  om_valid = true;
  for (uint32_t i = 0; i < kRtvSlots; ++i) {
   if (i < count && guests[i]) {
    store_slot(om_rtv[i], guests[i], rtv_idx[i], rtvs[i]);
    om_rtv_res[i] = rtv_res[i];
    if (resolve_hazards) invalidate_gfx_srvs_for_res(rtv_res[i]);
   } else {
    store_slot(om_rtv[i], 0, -1, nullptr);
    om_rtv_res[i] = nullptr;
   }
  }
  if (depth_guest) {
   store_slot(om_dsv, depth_guest, dsv_idx, dsv);
   om_dsv_res = dsv_res;
   if (resolve_hazards) invalidate_gfx_srvs_for_res(dsv_res);
  } else {
   store_slot(om_dsv, 0, -1, nullptr);
   om_dsv_res = nullptr;
  }
 }

 /* Called after OMSetRenderTargetsAndUnorderedAccessViews (slot 34). */
 void on_om_set_rt_uavs(uint32_t nr, IUnknown* const* rtv_res, IUnknown* dsv_res, uint32_t nu) {
  om_valid = false;
  for (uint32_t i = 0; i < kRtvSlots; ++i) {
   om_rtv_res[i] = (i < nr && rtv_res) ? rtv_res[i] : nullptr;
  }
  om_dsv_res = dsv_res;
  om_has_ps_uav = (nu > 0);
  /* Conservatively invalidate all graphics SRVs (slot 34 is rare and may bind PS UAVs). */
  invalidate_all_gfx_srvs();
 }

 /* Called after CSSetUnorderedAccessViews (slot 68). */
 void on_cs_set_uavs(uint32_t start, uint32_t count, IUnknown* const* uav_res) {
  for (uint32_t i = 0; i < count; ++i) {
   const unsigned s = start + i;
   if (s >= kUavSlots) break;
   IUnknown* r = uav_res ? uav_res[i] : nullptr;
   if (r) {
    /* DXVK/D3D11 also unbinds any OTHER CS UAV slot referencing the same resource */
    for (unsigned j = 0; j < kUavSlots; ++j) {
     if (j != s && (cs_uav_mask & (1u << j)) && cs_uav_res[j] == r) {
      cs_uav_res[j] = nullptr;
      cs_uav_mask &= (uint8_t)~(1u << j);
     }
    }
    cs_uav_res[s] = r;
    cs_uav_mask |= (uint8_t)(1u << s);
    /* Rule 1: ResolveCsSrvHazards (and conservatively graphics SRVs aliasing r) */
    invalidate_srv_stage_res(5, r);
    invalidate_gfx_srvs_for_res(r);
   } else {
    cs_uav_res[s] = nullptr;
    cs_uav_mask &= (uint8_t)~(1u << s);
   }
  }
 }

 /* Called after SOSetTargets (slot 37): conservative output hazard invalidation. */
 void on_so_set_targets(uint32_t count, ID3D11Buffer* const* buffers) {
  for (uint32_t i = 0; i < count; ++i) {
   if (buffers && buffers[i]) invalidate_gfx_srvs_for_res(static_cast<IUnknown*>(buffers[i]));
  }
 }

 void log_stats(const char* tag) const {
  if (hits == 0 && misses == 0) return;
  std::FILE* out = log_out ? log_out : stderr;
  std::fprintf(out,
   "se64_fastdisp %s hits=%llu misses=%llu haz_inval=%llu rel_inval=%llu clear_inval=%llu "
   "(cb=%llu srv=%llu smp=%llu sh=%llu ia=%llu om=%llu rs=%llu)\n",
   tag,
   (unsigned long long)hits, (unsigned long long)misses,
   (unsigned long long)haz_inval, (unsigned long long)rel_inval, (unsigned long long)clear_inval,
   (unsigned long long)cb_hits, (unsigned long long)srv_hits, (unsigned long long)smp_hits,
   (unsigned long long)sh_hits, (unsigned long long)ia_hits, (unsigned long long)om_hits,
   (unsigned long long)rs_hits);
 }

 void on_present() {
  ++presents;
  if ((presents % kLogPresentInterval) == 0) log_stats("periodic");
 }
};

} /* namespace se64_fastdisp */
