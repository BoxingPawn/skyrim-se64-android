/* Native xWMA (WAVE_FORMAT_WMAUDIO2) decoder for the merged XAudio2.7
 * provider (xaudio27_api.c), using FFmpeg's wmav2 backend.
 *
 * Declared profile (XAudio2 2.7 WMA source voices):
 *  - the three WMAUDIO2 tuples in the original Skyrim Data BSAs are stereo,
 *    16-bit, cbSize=0, 6000 nAvgBytesPerSec, with 32k/2304, 44.1k/2230,
 *    or 48k/1008 (rate / compressed nBlockAlign);
 *  - the decoded voice stream is 16-bit PCM with the fmt's channels and rate,
 *    decoded block align = channels*2; XAUDIO2_BUFFER play/loop positions are
 *    in decoded blocks, exactly like a PCM voice;
 *  - the original dpds table defines decoded byte positions. FFmpeg may emit
 *    those samples in different packet-sized batches. Keep codec/reservoir
 *    state across submitted chunks, partition the continuous PCM at dpds
 *    boundaries, and flush only at END_OF_STREAM/Discontinuity;
 *  - decoder/metadata failures stop explicitly; no missing samples are padded
 *    or synthesized. Complete-stream totals must agree before final success.
 * No guest pointers are touched here: callers marshal validated bytes. */
#ifndef SE64_XWMA_NATIVE64_H
#define SE64_XWMA_NATIVE64_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SeXwmaDecoder64 SeXwmaDecoder64;
enum{SE_XWMA_OK=0,SE_XWMA_ARGUMENT=1,SE_XWMA_NATIVE=2,SE_XWMA_PACKET=3,SE_XWMA_STATE=4,SE_XWMA_LIMIT=5};
/* CreateSourceVoice diagnostics. These distinguish the declared-format gate
 * from an unavailable native decoder and allocation/open failures. */
enum{
 SE_XWMA_OPEN_OK=0,SE_XWMA_OPEN_NULL_FORMAT,SE_XWMA_OPEN_BAD_EXTRA_POINTER,
 SE_XWMA_OPEN_BAD_TAG,SE_XWMA_OPEN_CHANNELS,SE_XWMA_OPEN_BITS,
 SE_XWMA_OPEN_EXTRA_SIZE,SE_XWMA_OPEN_RATE,SE_XWMA_OPEN_BLOCK_ALIGN,
 SE_XWMA_OPEN_DECODER_MISSING,SE_XWMA_OPEN_ALLOC_DECODER,
 SE_XWMA_OPEN_ALLOC_CONTEXT,SE_XWMA_OPEN_ALLOC_FRAME,
 SE_XWMA_OPEN_ALLOC_EXTRA,SE_XWMA_OPEN_CODEC,SE_XWMA_OPEN_BIT_RATE
};
/* WAVEFORMATEX fields of the compressed stream, marshalled by the caller. */
typedef struct{
 uint16_t tag;         /* 0x0161 or 0x0162 */
 uint16_t channels;
 uint32_t rate;
 uint32_t byte_rate;   /* nAvgBytesPerSec of the compressed stream */
 uint16_t block_align; /* compressed packet size in bytes */
 uint16_t bits;
 const uint8_t*extra;  /* cbSize bytes after the 18-byte WAVEFORMATEX */
 uint32_t extra_bytes;
}SeXwmaFormat64;
/* Accepts only the three WMAUDIO2 tuples found in the original Skyrim GOG
 * Data BSAs: stereo 32 kHz/2304-byte packets, 44.1 kHz/2230-byte packets, or
 * 48 kHz/1008-byte packets; all have 6000 nAvgBytesPerSec and cbSize=0.
 * Returns NULL for any other tuple or when FFmpeg cannot open the decoder. */
SeXwmaDecoder64*se_xwma_open64(const SeXwmaFormat64*);
SeXwmaDecoder64*se_xwma_open_diagnostic64(const SeXwmaFormat64*,int*reason);
const char*se_xwma_open_reason_name64(int reason);
void se_xwma_close64(SeXwmaDecoder64*);
/* Decoded-stream geometry. */
uint32_t se_xwma_channels64(const SeXwmaDecoder64*);
uint32_t se_xwma_rate64(const SeXwmaDecoder64*);
uint32_t se_xwma_packet_bytes64(const SeXwmaDecoder64*);
uint32_t se_xwma_decoded_align64(const SeXwmaDecoder64*);
/* Decode one compressed packet (must be packet_bytes long); *cumulative is
 * the decoded byte count after this packet. SE_XWMA_PACKET marks a corrupt
 * packet; the decoder keeps its state and can still be closed or reset. */
int se_xwma_decode_packet64(SeXwmaDecoder64*,const uint8_t*packet,uint32_t bytes,uint32_t*cumulative);
/* Drain the codec after the final packet of a buffer. */
int se_xwma_flush64(SeXwmaDecoder64*,uint32_t*cumulative);
/* Drop all decoded audio and codec history: next packet starts a new buffer. */
int se_xwma_reset64(SeXwmaDecoder64*);
/* Interleaved int16 PCM decoded so far; valid until the next call. */
const uint8_t*se_xwma_pcm64(const SeXwmaDecoder64*,uint32_t*bytes);
/* Transfer ownership of the decoded PCM out (caller frees); the decoder can
 * then be reset for the next buffer. NULL when nothing was decoded. */
uint8_t*se_xwma_detach_pcm64(SeXwmaDecoder64*,uint32_t*bytes);
/* Consume available interleaved PCM without resetting codec/reservoir state.
 * Returns the copied byte count (<=bytes); callers request whole frames. */
uint32_t se_xwma_read_pcm64(SeXwmaDecoder64*,uint8_t*out,uint32_t bytes);
/* Incremental playback. A stream snapshots compressed submissions, sharing
 * codec history across chunks. It has one owner reference plus one per chunk;
 * seal/release the owner at EOS (or Discontinuity). Retiring a chunk releases
 * its reference and prunes compressed bytes already consumed by the decoder.
 * All calls are serialized by the provider's audio lock, never a guest pointer.
 * One decoder/window per voice is reused across queued streams. The window
 * and packet carry are independently bounded at256KiB each, independent of
 * the dpds total. Backward playback re-decodes retained compressed history;
 * it never retains a whole decoded file for loops. */
typedef struct SeXwmaStream64 SeXwmaStream64;
typedef struct SeXwmaChunk64 SeXwmaChunk64;
#define SE_XWMA_STREAM_WINDOW64 (256u*1024u)
#define SE_XWMA_STREAM_AHEAD64 (64u*1024u)
SeXwmaStream64*se_xwma_stream_new64(void);
int se_xwma_stream_append64(SeXwmaStream64*,const uint8_t*,uint32_t encoded_bytes,
 uint32_t decoded_bytes,SeXwmaChunk64**);
void se_xwma_stream_seal64(SeXwmaStream64*);
uint64_t se_xwma_chunk_begin64(const SeXwmaChunk64*);
/* Return actually freed compressed bytes, for provider allocation accounting.
 * release is for the stream owner; retire is for a submitted chunk. */
uint64_t se_xwma_stream_release64(SeXwmaDecoder64*,SeXwmaStream64*);
uint64_t se_xwma_stream_retire64(SeXwmaDecoder64*,SeXwmaStream64*,SeXwmaChunk64*);
/* Absolute decoded byte position. Missing future chunks yield ready=0 without
 * advancing the playback cursor or synthesizing silence into decoded data.
 * Decoder/table failures return a nonzero status during processing. */
int se_xwma_stream_read64(SeXwmaDecoder64*,SeXwmaStream64*,uint64_t position,
 uint8_t*out,uint32_t bytes,int*ready);
/* Decode/discard any unplayed tail and verify the complete sealed dpds total.
 * Does not allocate the tail. Use after the stream's final playback region. */
int se_xwma_stream_finish64(SeXwmaDecoder64*,SeXwmaStream64*);
/* Diagnostics/contracts: encoded resident bytes and per-voice PCM allocation
 * capacity (excluding FFmpeg's internal codec state). */
uint64_t se_xwma_stream_encoded64(const SeXwmaStream64*);
uint32_t se_xwma_stream_pcm_capacity64(const SeXwmaDecoder64*);
#ifdef __cplusplus
}
#endif
#endif
