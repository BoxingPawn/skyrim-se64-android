/* round21:se64-glm-bink1  Native Bink *1* (BIKi) provider, FFmpeg backend.
 * See bink1_native64.h for the DLL evidence each behaviour is derived from;
 * the full instruction-address evidence table is docs-bink1-layout.md. */
#include "bink1_native64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>

struct SeBink1 {
    AVFormatContext *fmt;
    AVCodecContext  *dec;
    AVFrame         *frame;   /* last decoded frame */
    AVPacket        *pkt;
    struct SwsContext *sws;
    int sws_format, sws_width, sws_height;   /* YUV -> BGRA, BT.601 limited (declared profile) */
    uint8_t *rgba;            /* conversion scratch, width*height*4 */
    uint32_t rgba_frame_num;  /* converted frame; multiple Bink tiles reuse the same pixels */
#ifdef SE_BINK1_TEST
    uint32_t rgba_conversions; /* HOST contract only */
#endif
    int vstream;              /* video stream index */
    int have_frame;           /* a decoded frame is available for copy */
    int end_of_movie;         /* FrameNum saturated at Frames */
    int read_error;           /* ReadError @0x1C */
    uint32_t width, height, frames, frame_num;
    uint32_t frame_rate, frame_rate_div, open_flags;
};

SeBink1 *se_bink1_open(const char *native_path)
{
    if (!native_path) return NULL;
    SeBink1 *h = calloc(1, sizeof *h);
    if (!h) return NULL;
    if (avformat_open_input(&h->fmt, native_path, NULL, NULL) < 0) { fail: se_bink1_close(h); return NULL; }
    if (avformat_find_stream_info(h->fmt, NULL) < 0) goto fail;
    h->vstream = -1;
    for (unsigned i = 0; i < h->fmt->nb_streams; ++i) {
        AVStream *st = h->fmt->streams[i];
        /* BinkOpen in our profile plays without audio (no sound system):
         * explicitly discard every non-video stream. */
        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            if (h->vstream < 0) {
                h->vstream = (int)i;
                const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
                if (!c) goto fail;
                h->dec = avcodec_alloc_context3(c);
                if (!h->dec) goto fail;
                if (avcodec_parameters_to_context(h->dec, st->codecpar) < 0) goto fail;
                if (avcodec_open2(h->dec, c, NULL) < 0) goto fail;
            }
            st->discard = AVDISCARD_DEFAULT;
        } else {
            st->discard = AVDISCARD_ALL; /* audio tracks ignored on purpose */
        }
    }
    if (h->vstream < 0) goto fail;
    h->frame = av_frame_alloc();
    h->pkt  = av_packet_alloc();
    if (!h->frame || !h->pkt) goto fail;
    AVStream *st = h->fmt->streams[h->vstream];
    h->width  = h->dec->coded_width  ? (uint32_t)h->dec->coded_width  : (uint32_t)st->codecpar->width;
    h->height = h->dec->coded_height ? (uint32_t)h->dec->coded_height : (uint32_t)st->codecpar->height;
    if (!h->width || !h->height) goto fail;
    /* Frame count: the BIKi header stores the frame count twice; the demuxer
     * reports it as nb_frames (166 for BGS_Logo.bik). */
    h->frames = st->nb_frames ? (uint32_t)st->nb_frames : (uint32_t)st->duration;
    if (!h->frames) goto fail;
    /* Bink rate pair: FrameRate/FrameRateDiv, fps = FrameRate/FrameRateDiv
     * (BinkWait 0x1800090aa..0x1800090ba divides by 0x14 and multiplies by
     * 0x18, so FrameRate@0x14 is the tick rate and FrameRateDiv@0x18 the
     * divisor).  The file header stores the tick rate first (24000) then the
     * divisor (1001); libavformat exposes them inverted as the frame rate. */
    AVRational fr = st->avg_frame_rate;
    if (fr.num <= 0 || fr.den <= 0) fr = st->r_frame_rate;
    if (fr.num > 0 && fr.den > 0) { h->frame_rate = (uint32_t)fr.num; h->frame_rate_div = (uint32_t)fr.den; }
    else { h->frame_rate = 24; h->frame_rate_div = 1; }
    h->rgba = malloc((size_t)h->width * h->height * 4);
    if (!h->rgba) goto fail;
    return h;
}

void se_bink1_close(SeBink1 *h)
{
    if (!h) return;
    if (h->dec) avcodec_free_context(&h->dec);
    if (h->fmt) avformat_close_input(&h->fmt);
    if (h->frame) av_frame_free(&h->frame);
    if (h->pkt) av_packet_free(&h->pkt);
    sws_freeContext(h->sws);
    free(h->rgba);
    free(h);
}

uint32_t se_bink1_width(const SeBink1 *h)   { return h ? h->width : 0; }
uint32_t se_bink1_height(const SeBink1 *h)  { return h ? h->height : 0; }
uint32_t se_bink1_frames(const SeBink1 *h)  { return h ? h->frames : 0; }
uint32_t se_bink1_frame_rate(const SeBink1 *h){ return h ? h->frame_rate : 0; }
uint32_t se_bink1_frame_rate_div(const SeBink1 *h){ return h ? h->frame_rate_div : 0; }
uint32_t se_bink1_frame_num(const SeBink1 *h){ return h ? h->frame_num : 0; }
uint32_t se_bink1_open_flags(const SeBink1 *h){ return h ? h->open_flags : 0; }
int      se_bink1_read_error(const SeBink1 *h){ return h ? h->read_error : 0; }

/* BinkDoFrame: decode the next frame in exact file order.  Mirrors
 * BinkNextFrame/BinkDoFrame saturation (0x180008718..0x180008723): once
 * FrameNum==Frames nothing more is decoded and 0 is returned, no looping. */
int se_bink1_decode_next(SeBink1 *h)
{
    if (!h || h->read_error) return h ? 0 : -1;
    if (h->frame_num >= h->frames) { h->end_of_movie = 1; return 0; }
    for (;;) {
        int got = 0;
        int r = avcodec_receive_frame(h->dec, h->frame);
        if (r == 0) { got = 1; }
        else if (r == AVERROR(EAGAIN)) {
            for (;;) {
                int rr = av_read_frame(h->fmt, h->pkt);
                if (rr < 0) {
                    avcodec_send_packet(h->dec, NULL);           /* flush */
                    if (avcodec_receive_frame(h->dec, h->frame) == 0) got = 1;
                    break;
                }
                if (h->pkt->stream_index == h->vstream) {
                    rr = avcodec_send_packet(h->dec, h->pkt);
                    av_packet_unref(h->pkt);
                    if (rr < 0 && rr != AVERROR(EAGAIN)) { h->read_error = 1; return -1; }
                    break;
                }
                av_packet_unref(h->pkt); /* audio: explicitly dropped */
            }
            if (!got) { if (avcodec_receive_frame(h->dec, h->frame) == 0) got = 1; }
        } else if (r == AVERROR_EOF) { h->end_of_movie = 1; return 0; }
        else { h->read_error = 1; return -1; }
        if (got) {
            h->have_frame = 1;
            ++h->frame_num;               /* FrameNum@0xC advances by one */
            h->sws = NULL;                /* force re-init for this frame */
            return 1;
        }
    }
}

const uint8_t *se_bink1_plane(const SeBink1 *h, int plane)
{ return (h && h->have_frame && plane >= 0 && plane < 4) ? h->frame->data[plane] : NULL; }
int se_bink1_plane_pitch(const SeBink1 *h, int plane)
{ return (h && h->have_frame && plane >= 0 && plane < 4) ? h->frame->linesize[plane] : 0; }

/* BinkCopyToBufferRect equivalent.  Surface type is the low nibble of the
 * flags argument (0x180007983: ecx = flags & 0xF); the DLL dispatches types
 * 3..12 (0x180033013 add ecx,-3 / 0x180033016 cmp ecx,9).  We implement 3
 * only.  Source rectangle clamping follows 0x180007886..0x1800078ee and an
 * empty clipped rectangle is a no-op (0x1800078f1/0x1800078fb). */
/* Clamp exactly like se_bink1_copy_rect; *span is the last written byte + 1
 * relative to dst (0 when nothing is written). */
int se_bink1_copy_extent(const SeBink1 *h, int32_t pitch, uint32_t dst_height,
                         int32_t dx, int32_t dy, int32_t sx, int32_t sy,
                         uint32_t w, uint32_t h_, int32_t *out_dx, int32_t *out_dy,
                         int32_t *out_sx, int32_t *out_sy, uint32_t *out_w,
                         uint32_t *out_h, uint64_t *span)
{
    *span = 0;
    if (!h || pitch <= 0) return -1;
    int32_t sx_ = sx < 0 ? 0 : (sx > (int32_t)h->width  ? (int32_t)h->width  : sx);
    int32_t sy_ = sy < 0 ? 0 : (sy > (int32_t)h->height ? (int32_t)h->height : sy);
    uint32_t cw = (uint32_t)sx_ + w  > h->width  ? (uint32_t)((int32_t)h->width  - sx_) : w;
    uint32_t ch = (uint32_t)sy_ + h_ > h->height ? (uint32_t)((int32_t)h->height - sy_) : h_;
    if (!cw || !ch) return 0;                            /* clipped empty: no-op */
    /* destination clamp; the game passes destheight=[bink+4] (Height@4) */
    if (dy < 0) { if ((int64_t)ch + dy <= 0) return 0; ch = (uint32_t)((int32_t)ch + dy); dy = 0; }
    if (dx < 0) { if ((int64_t)cw + dx <= 0) return 0; cw = (uint32_t)((int32_t)cw + dx); dx = 0; }
    if ((int64_t)dy >= (int64_t)dst_height) return 0;
    if ((int64_t)dy + ch > dst_height) ch = (uint32_t)((int64_t)dst_height - dy);
    if (!cw || !ch) return 0;
    *out_dx = dx; *out_dy = dy; *out_sx = sx_; *out_sy = sy_; *out_w = cw; *out_h = ch;
    *span = (uint64_t)(dy + (int64_t)ch - 1) * (uint64_t)pitch + (uint64_t)dx * 4 + (uint64_t)cw * 4;
    return 1;
}

int se_bink1_copy_rect(SeBink1 *h, uint8_t *dst, int32_t pitch,
                       uint32_t dst_height, int32_t dx, int32_t dy,
                       int32_t sx, int32_t sy, uint32_t w, uint32_t h_,
                       uint32_t surface_type_flags)
{
    if (!h || !dst) return -1;
    if ((surface_type_flags & 0xF) != 3) return -2;      /* unsupported surface */
    if (!h->have_frame) return 0;                        /* no frame decoded yet; a decoded frame stays copyable */
    if (pitch <= 0) return -1;
    int32_t cdx, cdy, csx, csy; uint32_t cw, ch; uint64_t span;
    int clip = se_bink1_copy_extent(h, pitch, dst_height, dx, dy, sx, sy, w, h_, &cdx, &cdy, &csx, &csy, &cw, &ch, &span);
    if (clip <= 0) return clip;
    if (h->rgba_frame_num != h->frame_num) {
      if (!h->sws || h->sws_format != h->frame->format || h->sws_width != h->frame->width || h->sws_height != h->frame->height) {
        /* explicit owned context; libswscale7 sws_getCachedContext leaked here */
        sws_freeContext(h->sws);
        h->sws = sws_getContext(h->frame->width, h->frame->height, (enum AVPixelFormat)h->frame->format,
                                (int)h->width, (int)h->height, AV_PIX_FMT_BGRA, SWS_BILINEAR, NULL, NULL, NULL);
        h->sws_format = h->frame->format; h->sws_width = h->frame->width; h->sws_height = h->frame->height;
      }
      if (!h->sws) return -1;
      uint8_t *dstp[4] = { h->rgba, NULL, NULL, NULL };
      int dstl[4] = { (int)h->width * 4, 0, 0, 0 };
      if (sws_scale(h->sws, (const uint8_t *const *)h->frame->data, h->frame->linesize, 0, h->frame->height,
                    dstp, dstl) != (int)h->height) return -1;
      h->rgba_frame_num = h->frame_num;
#ifdef SE_BINK1_TEST
      ++h->rgba_conversions;
#endif
    }
    for (uint32_t row = 0; row < ch; ++row) {
        const uint8_t *src = h->rgba + (size_t)(csy + (int32_t)row) * h->width * 4 + (size_t)csx * 4;
        uint8_t *out = dst + (size_t)(cdy + (int32_t)row) * (size_t)pitch + (size_t)cdx * 4;
        memcpy(out, src, (size_t)cw * 4);
    }
    return 1;
}
