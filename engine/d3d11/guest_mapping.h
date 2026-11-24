/* Bounded native D3D11 Map views (one per guest window). The embedding serializes every hook
 * with guest execution and owns the shared region registry. No SeCpu ABI change. */
#ifndef SE64_D3D11_GUEST_MAPPING_H
#define SE64_D3D11_GUEST_MAPPING_H
#include "../runtime.h"
#define SE_D3D11_GUEST_MAP_BASE UINT64_C(0x5000000000)
#define SE_D3D11_GUEST_MAP_MAX_BYTES (UINT64_C(64)<<20) /* per-view supported envelope, allocated only on Map */
#define SE_D3D11_GUEST_MAP_WINDOWS 64u /* simultaneous Map views; window k at BASE+k*MAX_BYTES */
/* R21 se64-opus-drvsmall: size cap of ONE identity window (guest==native, outside the aperture,
 * SE64_NT_IDENTITY_WINDOWS): the NT driver's map_check applies it instead of the band law, and the
 * bridge's whole-VMA map chunks (map_chunks64.h SE_D3D11_MAP_CHUNK_PIECE) must not exceed it. The
 * band windows above keep their fixed 64 MiB slots. Device O14: the hot rw VMA is 64 MiB + 160 KiB. */
#define SE_D3D11_GUEST_IDENTITY_MAP_MAX_BYTES (UINT64_C(256)<<20)
typedef struct {
 void *context;
 /* Failure is transactional: no registry publication. */
 int (*check)(SeCpu*,void*,uint64_t guest,uint64_t bytes);
 int (*publish)(SeCpu*,void*,uint64_t guest,uint8_t*native,uint64_t bytes);
 /* Verify exact borrowed base/data/size/owned0 before removal. NULL CPU is
  * valid during provider teardown; refresh active CPU regions/count otherwise.
  * Once published, teardown revoke must succeed while the embedding lives. */
 int (*revoke)(SeCpu*,void*,uint64_t guest,uint8_t*native,uint64_t bytes);
 /* R21 d3dtf5 (OPTIONAL, NULL = absent - every pre-d3dtf5 embedding is unchanged): the O2b
  * law. Re-validate a guest range against the LIVE shared registry and refresh the calling
  * CPU when the process-wide state covers it. The turn holder's cached region view can be
  * stale against turn-free registry publishers (the N3z premise break on the write side:
  * registry mutators no longer all hold the process turn), so a validation that misses only
  * in the stale snapshot must be SERVED after one refresh (serialize, never fail). Returns
  * 1 = valid process-wide AND the caller's view refreshed (retry the validation);
  * 0 = invalid in the live registry too (the caller's unchanged stop stands). */
 int (*view)(SeCpu*,void*,uint64_t guest,uint64_t bytes,int write);
} SeD3D11GuestMapping;
#endif
