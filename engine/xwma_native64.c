/* FFmpeg wmav2 backend for the original game's five observed XWMA tuples.
 * Same FFmpeg linkage as bink1_native64.c (libavcodec/libavutil). The decoder
 * converts the codec's AV_SAMPLE_FMT_FLTP planar frames to interleaved int16
 * PCM (clip(lrintf(sample*32768))), the format the XAudio2 mixer consumes. */
#include "xwma_native64.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>

struct SeXwmaDecoder64{
    AVCodecContext *dec;
    AVFrame        *frame;
    SeXwmaFormat64 format;
    uint8_t format_extra[18];
    uint32_t channels, rate, packet_bytes, decoded_align;
    uint8_t  *pcm;          /* interleaved int16 */
    uint32_t  pcm_bytes, pcm_cap;
    int       flushed;      /* flush already sent for this encoded stream */
    uint32_t pcm_limit;
    SeXwmaStream64 *stream; /* borrowed: final release detaches before free */
    uint8_t *window;
    uint64_t window_begin,window_end,encoded_position,produced;
    int stream_status,stream_verified;
    int used;
};

struct SeXwmaChunk64{
    struct SeXwmaChunk64 *next;
    uint64_t encoded_begin,decoded_begin;
    uint32_t encoded_bytes,decoded_bytes,retired;
    uint8_t data[];
};
struct SeXwmaStream64{
    SeXwmaChunk64 *head,*tail;
    uint64_t encoded_total,decoded_total,resident;
    uint32_t refs,sealed,pruned;
};

static int pcm_reserve(SeXwmaDecoder64 *d, uint32_t add)
{
    if (!add) return SE_XWMA_OK;
    if (add > UINT32_MAX - d->pcm_bytes) return SE_XWMA_ARGUMENT;
    uint32_t need = d->pcm_bytes + add;
    /* Malformed dpds must not turn the packet carry into an unbounded heap. */
    uint32_t limit=d->pcm_limit?d->pcm_limit:64u*1024u*1024u;
    if (need > limit) return SE_XWMA_LIMIT;
    if (need <= d->pcm_cap) return SE_XWMA_OK;
    uint32_t cap = d->pcm_cap ? d->pcm_cap : 65536;
    while (cap < need) {
        if (cap > UINT32_MAX / 2) { cap = need; break; }
        cap *= 2;
    }
    uint8_t *n = realloc(d->pcm, cap);
    if (!n) return SE_XWMA_NATIVE;
    d->pcm = n; d->pcm_cap = cap;
    return SE_XWMA_OK;
}

/* planar float -> interleaved int16 (clip(lrintf(x*32768))) */
static int append_frame(SeXwmaDecoder64 *d)
{
    int ch = d->frame->ch_layout.nb_channels;
    int n  = d->frame->nb_samples;
    if (ch <= 0 || (unsigned)ch != d->channels) return SE_XWMA_PACKET;
    if (d->frame->format != AV_SAMPLE_FMT_FLTP) return SE_XWMA_PACKET;
    if (n > INT_MAX / (int)d->channels) return SE_XWMA_PACKET;
    uint32_t add = (uint32_t)n * d->channels * 2;
    int rc = pcm_reserve(d, add);
    if (rc) return rc;
    int16_t *out = (int16_t*)(d->pcm + d->pcm_bytes);
    for (int s = 0; s < n; ++s)
        for (int c = 0; c < ch; ++c) {
            const float *p = (const float*)d->frame->extended_data[c];
            long v = lrintf(p[s] * 32768.0f);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            out[(size_t)s * ch + c] = (int16_t)v;
        }
    d->pcm_bytes += add;
    return SE_XWMA_OK;
}

static int drain(SeXwmaDecoder64 *d)
{
    for (;;) {
        int r = avcodec_receive_frame(d->dec, d->frame);
        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return SE_XWMA_OK;
        if (r < 0) return SE_XWMA_PACKET;
        int rc = append_frame(d);
        if (rc) return rc;
    }
}

static int set_codec_extra(AVCodecContext *ctx, const uint8_t *extra, uint32_t size)
{
    if (size > INT_MAX - AV_INPUT_BUFFER_PADDING_SIZE) return 0;
    ctx->extradata = av_mallocz((size_t)size + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!ctx->extradata) return 0;
    if (size) memcpy(ctx->extradata, extra, size);
    ctx->extradata_size = (int)size;
    return 1;
}

const char *se_xwma_open_reason_name64(int reason)
{
    switch(reason){
    case SE_XWMA_OPEN_OK:return "ok";
    case SE_XWMA_OPEN_NULL_FORMAT:return "null_format";
    case SE_XWMA_OPEN_BAD_EXTRA_POINTER:return "extra_pointer_mismatch";
    case SE_XWMA_OPEN_BAD_TAG:return "unsupported_format_tag";
    case SE_XWMA_OPEN_CHANNELS:return "unsupported_channel_count";
    case SE_XWMA_OPEN_BITS:return "unsupported_bits_per_sample";
    case SE_XWMA_OPEN_EXTRA_SIZE:return "unsupported_cbsize";
    case SE_XWMA_OPEN_RATE:return "unsupported_sample_rate";
    case SE_XWMA_OPEN_BLOCK_ALIGN:return "zero_block_align";
    case SE_XWMA_OPEN_DECODER_MISSING:return "ffmpeg_decoder_missing";
    case SE_XWMA_OPEN_ALLOC_DECODER:return "decoder_context_allocation_failed";
    case SE_XWMA_OPEN_ALLOC_CONTEXT:return "codec_context_allocation_failed";
    case SE_XWMA_OPEN_ALLOC_FRAME:return "frame_allocation_failed";
    case SE_XWMA_OPEN_ALLOC_EXTRA:return "extradata_allocation_failed";
    case SE_XWMA_OPEN_CODEC:return "decoder_open_failed";
    case SE_XWMA_OPEN_BIT_RATE:return "unsupported_average_byte_rate";
    default:return "unknown_open_failure";
    }
}

SeXwmaDecoder64 *se_xwma_open_diagnostic64(const SeXwmaFormat64 *f,int *reason)
{
    int why=SE_XWMA_OPEN_OK;
    if (!f) {why=SE_XWMA_OPEN_NULL_FORMAT;goto reject;}
    if (!!f->extra != !!f->extra_bytes) {why=SE_XWMA_OPEN_BAD_EXTRA_POINTER;goto reject;}
    if (f->tag != 0x0161 && f->tag != 0x0162) {why=SE_XWMA_OPEN_BAD_TAG;goto reject;}
    if (f->tag == 0x0161) {
        if (f->channels < 1 || f->channels > 2) {why=SE_XWMA_OPEN_CHANNELS;goto reject;}
        if (f->bits != 16) {why=SE_XWMA_OPEN_BITS;goto reject;}
        if (f->extra_bytes != 0 && f->extra_bytes != 4) {why=SE_XWMA_OPEN_EXTRA_SIZE;goto reject;}
    } else {
        if (f->channels < 1 || f->channels > 8) {why=SE_XWMA_OPEN_CHANNELS;goto reject;}
        if (f->bits != 16 && f->bits != 24) {why=SE_XWMA_OPEN_BITS;goto reject;}
        if (f->extra_bytes != 18) {why=SE_XWMA_OPEN_EXTRA_SIZE;goto reject;}
    }
    if (f->rate < 8000 || f->rate > 192000) {why=SE_XWMA_OPEN_RATE;goto reject;}
    if (!f->block_align) {why=SE_XWMA_OPEN_BLOCK_ALIGN;goto reject;}
    if (!f->byte_rate || f->byte_rate > 1024u * 1024u) {why=SE_XWMA_OPEN_BIT_RATE;goto reject;}
    enum AVCodecID id = f->tag == 0x0161 ? AV_CODEC_ID_WMAV2 : AV_CODEC_ID_WMAPRO;
    const AVCodec *c = avcodec_find_decoder(id);
    if (!c) {why=SE_XWMA_OPEN_DECODER_MISSING;goto reject;}
    SeXwmaDecoder64 *d = calloc(1, sizeof *d);
    if (!d) {why=SE_XWMA_OPEN_ALLOC_DECODER;goto reject;}
    d->dec = avcodec_alloc_context3(c);
    if (!d->dec) {se_xwma_close64(d);why=SE_XWMA_OPEN_ALLOC_CONTEXT;goto reject;}
    d->frame = av_frame_alloc();
    if (!d->frame) { se_xwma_close64(d);why=SE_XWMA_OPEN_ALLOC_FRAME;goto reject; }
    d->channels = f->channels; d->rate = f->rate;
    d->packet_bytes = f->block_align;
    d->decoded_align = (uint32_t)f->channels * 2;
    d->dec->sample_rate = (int)f->rate;
    av_channel_layout_default(&d->dec->ch_layout, (int)f->channels);
    d->dec->block_align = (int)f->block_align;
    d->dec->bit_rate = (int64_t)f->byte_rate * 8; /* nAvgBytesPerSec is bytes */
    d->dec->bits_per_coded_sample = f->bits;
    if (f->extra_bytes) {
        if (!set_codec_extra(d->dec, f->extra, f->extra_bytes)) { se_xwma_close64(d);why=SE_XWMA_OPEN_ALLOC_EXTRA;goto reject; }
    }
#ifndef SE64_XWMA_TEST_GENERIC
    else if (f->tag == 0x0161) {
        /* xWMA has no codec-private header in its RIFF fmt chunk, but FFmpeg's
         * WMAv2 decoder needs the same six-byte profile used by FFmpeg's
         * native xWMA demuxer (byte 4 = 31). */
        static const uint8_t wmav2_xwma_extra[6] = {0,0,0,0,31,0};
        if (!set_codec_extra(d->dec, wmav2_xwma_extra, sizeof(wmav2_xwma_extra))) {
            se_xwma_close64(d);why=SE_XWMA_OPEN_ALLOC_EXTRA;goto reject;
        }
    }
#endif
    if (avcodec_open2(d->dec, c, NULL) < 0) { se_xwma_close64(d);why=SE_XWMA_OPEN_CODEC;goto reject; }
    d->format=*f;
    if(f->extra_bytes){memcpy(d->format_extra,f->extra,f->extra_bytes);d->format.extra=d->format_extra;}
    if(reason)*reason=SE_XWMA_OPEN_OK;
    return d;
reject:
    if(reason)*reason=why;
    return NULL;
}

SeXwmaDecoder64 *se_xwma_open64(const SeXwmaFormat64 *f)
{
    return se_xwma_open_diagnostic64(f,NULL);
}

void se_xwma_close64(SeXwmaDecoder64 *d)
{
    if (!d) return;
    if (d->dec) avcodec_free_context(&d->dec); /* frees extradata */
    av_frame_free(&d->frame);
    free(d->pcm);
    free(d->window);
    free(d);
}

uint32_t se_xwma_channels64(const SeXwmaDecoder64 *d){ return d ? d->channels : 0; }
uint32_t se_xwma_rate64(const SeXwmaDecoder64 *d){ return d ? d->rate : 0; }
uint32_t se_xwma_packet_bytes64(const SeXwmaDecoder64 *d){ return d ? d->packet_bytes : 0; }
uint32_t se_xwma_decoded_align64(const SeXwmaDecoder64 *d){ return d ? d->decoded_align : 0; }

int se_xwma_decode_packet64(SeXwmaDecoder64 *d, const uint8_t *packet, uint32_t bytes, uint32_t *cumulative)
{
    if (!d || !cumulative) return SE_XWMA_ARGUMENT;
    *cumulative = d->pcm_bytes;
    if (d->flushed) return SE_XWMA_STATE;
    if (bytes != d->packet_bytes || (!packet && bytes)) return SE_XWMA_ARGUMENT;
    d->used=1;
    if (packet) {
        /* FFmpeg bit readers may read AV_INPUT_BUFFER_PADDING_SIZE past the
         * packet. Own a padded AVPacket even for the final guest packet. */
        AVPacket p = {0};
        if (av_new_packet(&p, (int)bytes) < 0) return SE_XWMA_NATIVE;
        memcpy(p.data, packet, bytes);
        int r = avcodec_send_packet(d->dec, &p);
        if (r == AVERROR(EAGAIN)) {
            int rc = drain(d);
            if (rc) { av_packet_unref(&p); return rc; }
            r = avcodec_send_packet(d->dec, &p);
        }
        av_packet_unref(&p);
        if (r < 0) return SE_XWMA_PACKET;
    } else {
        int r = avcodec_send_packet(d->dec, NULL);
        if (r < 0 && r != AVERROR(EAGAIN)) return SE_XWMA_PACKET;
        d->flushed = 1;
    }
    int rc = drain(d);
    if (rc) return rc;
    *cumulative = d->pcm_bytes;
    return SE_XWMA_OK;
}

int se_xwma_flush64(SeXwmaDecoder64 *d, uint32_t *cumulative)
{
    if (!d || !cumulative) return SE_XWMA_ARGUMENT;
    *cumulative = d->pcm_bytes;
    if (d->flushed) return SE_XWMA_OK; /* idempotent: keep the total */
    d->used=1;
    int r = avcodec_send_packet(d->dec, NULL);
    if (r == AVERROR(EAGAIN)) {
        int rc = drain(d);
        if (rc) return rc;
        r = avcodec_send_packet(d->dec, NULL);
    }
    if (r < 0 && r != AVERROR_EOF) return SE_XWMA_PACKET;
    d->flushed = 1;
    int rc = drain(d);
    if (rc) return rc;
    *cumulative = d->pcm_bytes;
    return SE_XWMA_OK;
}

int se_xwma_reset64(SeXwmaDecoder64 *d)
{
    if (!d) return SE_XWMA_ARGUMENT;
    /* wmav2's flush callback does not restore every overlap/reservoir field
     * to its initial value for the xWMA profile (real stereo FUZ replay
     * diverges at sample4238). Reopen from the exact original WAVEFORMATEX;
     * keep only our bounded PCM allocations, never codec playback history. */
    if(d->used){
        SeXwmaDecoder64 *fresh=se_xwma_open64(&d->format);
        if(!fresh)return SE_XWMA_NATIVE;
        av_frame_free(&d->frame);avcodec_free_context(&d->dec);
        d->frame=fresh->frame;d->dec=fresh->dec;
        fresh->frame=NULL;fresh->dec=NULL;se_xwma_close64(fresh);
        d->used=0;
    }
    d->pcm_bytes = 0;
    d->flushed = 0;
    d->pcm_limit = 0;
    d->stream = NULL;
    d->window_begin = d->window_end = 0;
    return SE_XWMA_OK;
}

const uint8_t *se_xwma_pcm64(const SeXwmaDecoder64 *d, uint32_t *bytes)
{
    if (!d || !bytes) return NULL;
    *bytes = d->pcm_bytes;
    return d->pcm;
}

uint8_t *se_xwma_detach_pcm64(SeXwmaDecoder64 *d, uint32_t *bytes)
{
    if (!d || !bytes) return NULL;
    uint8_t *p = d->pcm;
    *bytes = d->pcm_bytes;
    d->pcm = NULL; d->pcm_cap = 0; d->pcm_bytes = 0;
    return p;
}

uint32_t se_xwma_read_pcm64(SeXwmaDecoder64 *d, uint8_t *out, uint32_t bytes)
{
    if (!d || (!out && bytes)) return 0;
    if (bytes > d->pcm_bytes) bytes = d->pcm_bytes;
    if (bytes) {
        memcpy(out, d->pcm, bytes);
        d->pcm_bytes -= bytes;
        if (d->pcm_bytes) memmove(d->pcm, d->pcm + bytes, d->pcm_bytes);
    }
    return bytes;
}

SeXwmaStream64 *se_xwma_stream_new64(void)
{
    SeXwmaStream64 *s=calloc(1,sizeof *s);
    if(s)s->refs=1;
    return s;
}

int se_xwma_stream_append64(SeXwmaStream64 *s,const uint8_t *data,
 uint32_t encoded,uint32_t decoded,SeXwmaChunk64 **out)
{
    if(!s||!data||!encoded||!decoded||!out||s->sealed||s->refs==UINT32_MAX||
       s->encoded_total>UINT64_MAX-encoded||s->decoded_total>UINT64_MAX-decoded)
        return SE_XWMA_ARGUMENT;
    SeXwmaChunk64 *b=malloc(sizeof *b+(size_t)encoded);
    if(!b)return SE_XWMA_NATIVE;
    *b=(SeXwmaChunk64){.encoded_begin=s->encoded_total,
        .decoded_begin=s->decoded_total,.encoded_bytes=encoded,.decoded_bytes=decoded};
    memcpy(b->data,data,encoded);
    if(s->tail)s->tail->next=b;else s->head=b;
    s->tail=b;s->encoded_total+=encoded;s->decoded_total+=decoded;
    s->resident+=encoded;s->refs++;*out=b;
    return SE_XWMA_OK;
}

void se_xwma_stream_seal64(SeXwmaStream64 *s){if(s)s->sealed=1;}
uint64_t se_xwma_chunk_begin64(const SeXwmaChunk64 *b){return b?b->decoded_begin:0;}
uint64_t se_xwma_stream_encoded64(const SeXwmaStream64 *s){return s?s->resident:0;}
uint32_t se_xwma_stream_pcm_capacity64(const SeXwmaDecoder64 *d)
{return d?d->pcm_cap+(d->window?SE_XWMA_STREAM_WINDOW64:0):0;}

static uint64_t stream_prune(SeXwmaDecoder64 *d,SeXwmaStream64 *s)
{
    uint64_t freed=0;
    while(s->head&&s->head->retired&&d&&d->stream==s&&
          s->head->encoded_begin+s->head->encoded_bytes<=d->encoded_position){
        SeXwmaChunk64 *b=s->head;s->head=b->next;
        freed+=b->encoded_bytes;s->resident-=b->encoded_bytes;s->pruned=1;free(b);
    }
    if(!s->head)s->tail=NULL;
    return freed;
}

uint64_t se_xwma_stream_release64(SeXwmaDecoder64 *d,SeXwmaStream64 *s)
{
    if(!s)return 0;
    if(--s->refs)return stream_prune(d,s);
    uint64_t freed=s->resident;
    if(d&&d->stream==s){
        d->stream=NULL;d->window_begin=d->window_end=0;
        /* Reopen lazily on the next stream. Flush/Destroy must only release
         * storage, not allocate another codec context during teardown. */
        d->pcm_bytes=0;
    }
    while(s->head){SeXwmaChunk64 *b=s->head;s->head=b->next;free(b);}
    free(s);return freed;
}

uint64_t se_xwma_stream_retire64(SeXwmaDecoder64 *d,SeXwmaStream64 *s,SeXwmaChunk64 *b)
{
    if(!s||!b)return 0;
    b->retired=1;
    return se_xwma_stream_release64(d,s);
}

static int stream_rewind(SeXwmaDecoder64 *d,SeXwmaStream64 *s)
{
    /* An ongoing multi-buffer stream may already have retired its origin.
     * Rewinding such a stream is outside the admitted loop profile. */
    if(s->pruned)return SE_XWMA_STATE;
    if(!d->window){d->window=malloc(SE_XWMA_STREAM_WINDOW64);if(!d->window)return SE_XWMA_NATIVE;}
    int rc=se_xwma_reset64(d);if(rc)return rc;
    /* A caller may have previously used the standalone full-decode API.
     * Streaming must also release that old, larger allocation. */
    if(d->pcm_cap>SE_XWMA_STREAM_WINDOW64){free(d->pcm);d->pcm=NULL;d->pcm_cap=0;}
    d->pcm_limit=SE_XWMA_STREAM_WINDOW64;
    d->stream=s;d->window_begin=d->window_end=d->encoded_position=d->produced=0;
    d->stream_status=d->stream_verified=0;
    return SE_XWMA_OK;
}

/* Exactly one packet's output can reside in the carry. No path repeatedly
 * appends packets behind an unconsumed carry, even while skipping PlayBegin. */
static int stream_packet(SeXwmaDecoder64 *d,SeXwmaStream64 *s,int *available)
{
    *available=0;
    if(d->pcm_bytes)return SE_XWMA_STATE;
    uint32_t n=0;int rc;
    if(d->encoded_position<s->encoded_total){
        SeXwmaChunk64 *b=s->head;
        while(b&&d->encoded_position>=b->encoded_begin+b->encoded_bytes)b=b->next;
        if(!b||d->encoded_position<b->encoded_begin||
           (d->encoded_position-b->encoded_begin)%d->packet_bytes||
           b->encoded_bytes-(d->encoded_position-b->encoded_begin)<d->packet_bytes)
            return SE_XWMA_ARGUMENT;
        rc=se_xwma_decode_packet64(d,b->data+(size_t)(d->encoded_position-b->encoded_begin),d->packet_bytes,&n);
        if(rc)return rc;
        d->encoded_position+=d->packet_bytes;*available=1;
    }else if(s->sealed&&!d->flushed){
        rc=se_xwma_flush64(d,&n);if(rc)return rc;*available=1;
    }else return SE_XWMA_OK;
    d->produced+=n;
    if(d->flushed){
        if(d->produced!=s->decoded_total)return SE_XWMA_PACKET;
        d->stream_verified=1;
    }
    return SE_XWMA_OK;
}

int se_xwma_stream_finish64(SeXwmaDecoder64 *d,SeXwmaStream64 *s)
{
    if(!d||!s||!s->sealed)return SE_XWMA_ARGUMENT;
    int rc=0;
    if(d->stream!=s)rc=stream_rewind(d,s);
    if(rc)return rc;
    if(d->stream_status)return d->stream_status;
    while(!d->stream_verified){
        /* Unplayed tail is intentionally discarded, never allocated. */
        d->pcm_bytes=0;int available=0;rc=stream_packet(d,s,&available);
        if(rc||!available){d->stream_status=rc?rc:SE_XWMA_STATE;return d->stream_status;}
    }
    d->pcm_bytes=0;
    return SE_XWMA_OK;
}

int se_xwma_stream_read64(SeXwmaDecoder64 *d,SeXwmaStream64 *s,
 uint64_t position,uint8_t *out,uint32_t bytes,int *ready)
{
    if(!d||!s||!out||!ready||!bytes||bytes>d->decoded_align||
       position%d->decoded_align||bytes%d->decoded_align||
       position>s->decoded_total||bytes>s->decoded_total-position)return SE_XWMA_ARGUMENT;
    *ready=0;int rc=0;
    if(d->stream!=s||position<d->window_begin)rc=stream_rewind(d,s);
    if(rc)return rc;
    if(d->stream_status)return d->stream_status;
    uint64_t need=position+bytes;
    while(d->window_end<need){
        if(!d->pcm_bytes){
            int available=0;rc=stream_packet(d,s,&available);
            if(rc){d->stream_status=rc;return rc;}
            if(!available)return SE_XWMA_OK; /* awaiting a submitted chunk */
            if(!d->pcm_bytes)continue;
        }
        uint32_t n=d->pcm_bytes;
        uint64_t ahead=need+SE_XWMA_STREAM_AHEAD64;
        if(ahead<need)ahead=UINT64_MAX;
        if((uint64_t)n>ahead-d->window_end)n=(uint32_t)(ahead-d->window_end);
        uint32_t index=(uint32_t)(d->window_end%SE_XWMA_STREAM_WINDOW64);
        if(n>SE_XWMA_STREAM_WINDOW64-index)n=SE_XWMA_STREAM_WINDOW64-index;
        se_xwma_read_pcm64(d,d->window+index,n);d->window_end+=n;
        d->window_begin=d->window_end>SE_XWMA_STREAM_WINDOW64?d->window_end-SE_XWMA_STREAM_WINDOW64:0;
    }
    /* At EOS verify the total before publishing the final sample. A larger
     * false dpds cannot masquerade as starvation; a smaller one cannot end
     * the stream successfully while native output is silently left over. */
    if(s->sealed&&need==s->decoded_total){rc=se_xwma_stream_finish64(d,s);if(rc)return rc;}
    uint32_t index=(uint32_t)(position%SE_XWMA_STREAM_WINDOW64);
    uint32_t first=bytes;if(first>SE_XWMA_STREAM_WINDOW64-index)first=SE_XWMA_STREAM_WINDOW64-index;
    memcpy(out,d->window+index,first);
    if(bytes>first)memcpy(out+first,d->window,bytes-first);
    *ready=1;
    return SE_XWMA_OK;
}
