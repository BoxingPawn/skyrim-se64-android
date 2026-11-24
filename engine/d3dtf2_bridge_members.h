/* R21 se64-glm-d3dtf2: the ProofBridge member declarations for _d3dtf2_bridge_tu.cpp
 * (signatures transcribed 1:1 from d3d11/guest_bridge.hpp). Spliced by check_d3dtf64.sh. */
    struct Mapped { ID3D11DeviceContext *context = nullptr; ID3D11Resource *resource = nullptr; uint8_t *data = nullptr;
                    uint64_t bytes = 0; unsigned resource_slot = 0, subresource = 0; bool stale = false; uint64_t unmapped_at = 0;
                    bool no_overwrite = false; };
    void release_mapping_refs(unsigned) {}
    static uint64_t thunk(unsigned kind, unsigned slot) { return SE_D3D11_GUEST_THUNKS + ((kind * 256 + slot) * 16); }
    Mapped maps[SE_D3D11_GUEST_MAP_WINDOWS]; uint64_t unmap_clock = 0;
    static bool identity_windows() { return true; }
    static uint64_t thunks;
    int free_window() const { return 0; }
    int reclaim_window(SeCpu *) { return free_window(); }
    int window_of(unsigned) const { return -1; }
    int object(SeCpu *, uint64_t) const { return -1; }
    static int stop(SeCpu *c) { return c->error = SE_TARGET; }
    static int finish(SeCpu *c, uint32_t value) { (void)value; return c->error; }
    int hook_error(SeCpu *c, int rc) { return c->error = rc ? rc : SE_TARGET; }
    static HRESULT guest_map(SeCpu *, ID3D11DeviceContext *, ID3D11Resource *, UINT, UINT, UINT, const char *,
                             UINT, UINT, UINT, UINT, UINT, DXGI_FORMAT, D3D11_MAPPED_SUBRESOURCE *out) { return out->pData ? 0 : -1; }
    SeD3D11GuestMapping mapping{}; SeObject objects[8]{};
