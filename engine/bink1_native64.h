/* round21:se64-glm-bink1  Native Bink *1* (BIKi) provider for the original
 * Skyrim SE intro movie.  Pure host/Android C, no guest/SeCpu dependency.
 *
 * Semantics follow the shipped bink2w64.dll (base 0x180000000) where they are
 * evidenced in docs-bink1-layout.md:
 *  - handle prefix field offsets Width@0 Height@4 Frames@8 FrameNum@0xC
 *    FrameRate@0x14 FrameRateDiv@0x18 (BinkWait 0x180009094..0x1800090ba),
 *  - frame advance saturates at Frames, no looping (BinkNextFrame
 *    0x180008718..0x180008728),
 *  - BinkCopyToBufferRect source rectangle is clamped to Width/Height and an
 *    empty clipped rectangle is a no-op (0x180007886..0x1800078fb),
 *  - copy flags: low nibble = surface type, only types 3..12 are dispatched
 *    (0x180033010..0x180033019); we implement type 3 only.
 * Everything not evidenced is marked in docs-bink1-layout.md as UNKNOWN.
 *
 * APPROXIMATION (declared profile, not evidenced from the DLL): the YUV->RGB
 * matrix/range used by se_bink1_copy_rect is libswscale BT.601 limited range
 * (SWS_BILINEAR).  The DLL's own conversion math was not recovered.
 */
#ifndef SE64_BINK1_NATIVE64_H
#define SE64_BINK1_NATIVE64_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct SeBink1 SeBink1;

/* BinkOpen(path, flags) equivalent: opens native_path with libavformat's bink
 * demuxer and libavcodec's binkvideo decoder.  Audio streams are explicitly
 * disabled (AVDISCARD_ALL) - our host profile has no sound system, matching
 * BinkSetSoundSystem returning 0 (bink64.h).  Returns NULL on any failure. */
SeBink1 *se_bink1_open(const char *native_path);

/* Handle prefix mirrors the DLL layout documented in docs-bink1-layout.md. */
uint32_t se_bink1_width(const SeBink1 *h);            /* Width      @0   */
uint32_t se_bink1_height(const SeBink1 *h);           /* Height     @4   */
uint32_t se_bink1_frames(const SeBink1 *h);           /* Frames     @8   */
uint32_t se_bink1_frame_rate(const SeBink1 *h);       /* FrameRate  @0x14*/
uint32_t se_bink1_frame_rate_div(const SeBink1 *h);   /* FrameRateDiv@0x18*/
uint32_t se_bink1_frame_num(const SeBink1 *h);        /* FrameNum   @0xC */
uint32_t se_bink1_open_flags(const SeBink1 *h);       /* OpenFlags  @0x20*/
int      se_bink1_read_error(const SeBink1 *h);       /* ReadError  @0x1C*/

/* BinkDoFrame equivalent: decode exactly one frame, in file order, into the
 * internal frame.  Returns 1 on success, 0 when FrameNum==Frames (end of
 * movie, DLL saturates instead of looping), -1 on a decode/demux error
 * (ReadError is set, mirroring ReadError@0x1C being set by the DLL). */
int se_bink1_decode_next(SeBink1 *h);

/* BinkCopyToBufferRect(bink,dest,pitch,destheight,destx,desty,srcx,srcy,srcw,
 * srch,flags) equivalent.  surface_type_flags carries the original flags
 * argument; only surface type 3 (flags&0xF==3) is implemented, every other
 * surface type returns -2 (the DLL dispatches 3..12, 0x180033010).  dx,dy are
 * the destination origin; sx,sy,w,h the source rectangle in frame pixels and
 * are clamped to Width/Height like the DLL (0x1800078a2..0x1800078ee); an
 * empty clipped rectangle returns 0 (0x1800078f1/0x1800078fb).  Rows are
 * written at dst + dy_row*pitch + dx*4.  Returns 1 on success. */
int se_bink1_copy_rect(SeBink1 *h, uint8_t *dst, int32_t pitch,
                       uint32_t dst_height, int32_t dx, int32_t dy,
                       int32_t sx, int32_t sy, uint32_t w, uint32_t src_h,
                       uint32_t surface_type_flags);

/* Exact clamped rectangle and written byte extent of se_bink1_copy_rect
 * (1 = writes, 0 = nothing written, -1 = invalid). Callers validate only the
 * bytes actually written (the game passes destheight=Height for tiles). */
int se_bink1_copy_extent(const SeBink1 *h, int32_t pitch, uint32_t dst_height,
                         int32_t dx, int32_t dy, int32_t sx, int32_t sy,
                         uint32_t w, uint32_t h_, int32_t *out_dx, int32_t *out_dy,
                         int32_t *out_sx, int32_t *out_sy, uint32_t *out_w,
                         uint32_t *out_h, uint64_t *span);

/* BinkClose equivalent.  NULL is ignored. */
void se_bink1_close(SeBink1 *h);

/* Raw plane access used by check_bink1_native64.c to compare decoded planes
 * against an independent decoder instance (YUV420P family). */
const uint8_t *se_bink1_plane(const SeBink1 *h, int plane);
int se_bink1_plane_pitch(const SeBink1 *h, int plane);

#ifdef __cplusplus
}
#endif
#endif
