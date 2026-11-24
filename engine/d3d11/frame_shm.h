#pragma once

/* Fixed-width process-shared frame ring. Pixel slots are RGBA8. The sole
 * producer brackets writes with an odd/even sequence; readers retry if a
 * slot changes during copy. No pointers or host-sized fields cross processes. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <time.h>

#define SE64_FRAME_SHM_MAGIC UINT32_C(0x5346524d) /* SFRM */
#define SE64_FRAME_SHM_VERSION 1u
#define SE64_FRAME_SHM_SLOTS 3u
#define SE64_FRAME_SHM_HEADER_BYTES 64u
#define SE64_FRAME_SHM_SLOT_HEADER_BYTES 16u

typedef struct {
    uint32_t magic, version, width, height, stride, slots;
    uint64_t frame_bytes, data_offset, slot_stride;
    uint32_t reserved[4];
} Se64FrameShmHeader;

typedef struct {
    uint32_t sequence, reserved;
    uint64_t frame_no;
} Se64FrameShmSlot;

#if defined(__cplusplus)
static_assert(sizeof(Se64FrameShmHeader)==SE64_FRAME_SHM_HEADER_BYTES,"frame ring header ABI");
static_assert(sizeof(Se64FrameShmSlot)==SE64_FRAME_SHM_SLOT_HEADER_BYTES,"frame ring slot ABI");
#else
_Static_assert(sizeof(Se64FrameShmHeader)==SE64_FRAME_SHM_HEADER_BYTES,"frame ring header ABI");
_Static_assert(sizeof(Se64FrameShmSlot)==SE64_FRAME_SHM_SLOT_HEADER_BYTES,"frame ring slot ABI");
#endif

static inline uint64_t se64_frame_shm_size(uint32_t width, uint32_t height) {
    uint64_t bytes = (uint64_t)width * height * 4u;
    uint64_t stride = SE64_FRAME_SHM_SLOT_HEADER_BYTES + bytes;
    return SE64_FRAME_SHM_HEADER_BYTES + SE64_FRAME_SHM_SLOTS * stride;
}

static inline int se64_frame_shm_valid(const Se64FrameShmHeader *h, size_t mapped) {
    if (!h || mapped < SE64_FRAME_SHM_HEADER_BYTES ||
        __atomic_load_n(&h->magic,__ATOMIC_ACQUIRE) != SE64_FRAME_SHM_MAGIC || h->version != SE64_FRAME_SHM_VERSION ||
        !h->width || h->width > UINT32_MAX/4u || !h->height || h->slots != SE64_FRAME_SHM_SLOTS ||
        h->stride != h->width * 4u || h->frame_bytes != (uint64_t)h->stride * h->height ||
        h->data_offset != SE64_FRAME_SHM_HEADER_BYTES ||
        mapped < SE64_FRAME_SHM_HEADER_BYTES+SE64_FRAME_SHM_SLOTS*SE64_FRAME_SHM_SLOT_HEADER_BYTES ||
        h->frame_bytes > (mapped-SE64_FRAME_SHM_HEADER_BYTES)/SE64_FRAME_SHM_SLOTS-SE64_FRAME_SHM_SLOT_HEADER_BYTES ||
        h->slot_stride != SE64_FRAME_SHM_SLOT_HEADER_BYTES + h->frame_bytes ||
        se64_frame_shm_size(h->width, h->height) > mapped) return 0;
    return 1;
}

static inline Se64FrameShmSlot *se64_frame_shm_slot(void *base, const Se64FrameShmHeader *h, unsigned i) {
    return (Se64FrameShmSlot *)((uint8_t *)base + h->data_offset + i * h->slot_stride);
}
static inline uint8_t *se64_frame_shm_pixels(Se64FrameShmSlot *s) {
    return (uint8_t *)s + SE64_FRAME_SHM_SLOT_HEADER_BYTES;
}

static inline int se64_frame_shm_downsample2_rgba8(const uint8_t *source,
        uint32_t source_width,uint32_t source_height,uint32_t source_pitch,
        uint8_t *destination,size_t destination_bytes) {
    uint32_t width=(source_width+1u)/2u,height=(source_height+1u)/2u;
    if(!source||!destination||!source_width||!source_height||
       source_pitch<(uint64_t)source_width*4u||
       destination_bytes<(uint64_t)width*height*4u)return 0;
    /* Opt-in SE64_FRAME_VECTOR_COPY=1 experiment. The default copy stays
     * unchanged until matched original-device performance is established.
     * Map supplies a readable RGBA image, including the skipped pixels. Four
     * output pixels can therefore be selected from eight source pixels with
     * one vector shuffle. Use memcpy for unaligned byte storage/strict aliasing.
     * An overlapping output must retain the original forward-copy order. The
     * integer range checks are conservative and never form out-of-range C
     * pointers. A wrapped dimension retains the previous scalar behavior. */
#if defined(SE64_FRAME_VECTOR_COPY) && SE64_FRAME_VECTOR_COPY && \
    (defined(__GNUC__) || defined(__clang__)) && (defined(__aarch64__) || defined(__x86_64__))
    uint64_t source_span=(uint64_t)(source_height-1u)*source_pitch+(uint64_t)source_width*4u;
    uint64_t output_span=(uint64_t)width*height*4u;
    uintptr_t source_address=(uintptr_t)source,destination_address=(uintptr_t)destination;
    int vector_copy=source_width!=UINT32_MAX&&source_height!=UINT32_MAX&&
        source_span<=UINTPTR_MAX-source_address&&output_span<=UINTPTR_MAX-destination_address&&
        (source_address+source_span<=destination_address||destination_address+output_span<=source_address);
    if(vector_copy){
        typedef uint32_t SeFramePixels4 __attribute__((vector_size(16)));
        for(uint32_t y=0;y<height;++y){
            const uint8_t*row=source+(size_t)(y*2u)*source_pitch;
            uint8_t*dst=destination+(size_t)y*width*4u;
            uint32_t x=0;
            /* floor(width/2) bounds all eight loaded source pixels. An odd
             * last source pixel is handled by the exact scalar tail. */
            for(;source_width/2u>=4u&&x<=source_width/2u-4u;x+=4u){
                SeFramePixels4 first,second,pixels;
                memcpy(&first,row+(size_t)x*8u,16);
                memcpy(&second,row+(size_t)x*8u+16u,16);
                pixels=__builtin_shufflevector(first,second,0,2,4,6);
                memcpy(dst+(size_t)x*4u,&pixels,16);
            }
            for(;x<width;++x)memcpy(dst+(size_t)x*4u,row+(size_t)x*8u,4);
        }
        return 1;
    }
#endif
    for(uint32_t y=0;y<height;++y){
        const uint8_t*row=source+(size_t)(y*2u)*source_pitch;
        uint8_t*dst=destination+(size_t)y*width*4u;
        for(uint32_t x=0;x<width;++x)memcpy(dst+(size_t)x*4u,row+(size_t)x*8u,4);
    }
    return 1;
}

static inline void se64_frame_shm_publish(void *base, const Se64FrameShmHeader *h,
                                          uint64_t frame_no, const uint8_t *pixels) {
    if (!base || !h || !pixels || !se64_frame_shm_valid(h, (size_t)se64_frame_shm_size(h->width,h->height))) return;
    unsigned i = (unsigned)(frame_no % SE64_FRAME_SHM_SLOTS);
    Se64FrameShmSlot *s = se64_frame_shm_slot(base, h, i);
    uint32_t seq = __atomic_load_n(&s->sequence, __ATOMIC_RELAXED);
    if (seq & 1u) ++seq;
    __atomic_store_n(&s->sequence, seq + 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s->frame_no, frame_no, __ATOMIC_RELAXED);
    memcpy(se64_frame_shm_pixels(s), pixels, (size_t)h->frame_bytes);
    __atomic_store_n(&s->sequence, seq + 2u, __ATOMIC_RELEASE);
}

static inline int se64_frame_shm_read(const void *base, const Se64FrameShmHeader *h,
                                      size_t mapped, uint8_t *out, size_t out_bytes,
                                      uint64_t *frame_no) {
    if (!base || !out || !frame_no || !se64_frame_shm_valid(h,mapped) || out_bytes < h->frame_bytes) return 0;
    const struct timespec pause = {0, 50000};
    int published=0;
    for(unsigned i=0;i<SE64_FRAME_SHM_SLOTS;++i){
        Se64FrameShmSlot*s=se64_frame_shm_slot((void*)base,h,i);
        uint32_t seq=__atomic_load_n(&s->sequence,__ATOMIC_ACQUIRE);
        if(!(seq&1u)&&__atomic_load_n(&s->frame_no,__ATOMIC_RELAXED))published=1;
    }
    if(!published)return 0;
    for (unsigned tries=0; tries<4096; ++tries) {
        uint64_t best=0; unsigned which=SE64_FRAME_SHM_SLOTS; uint32_t best_seq=0;
        for (unsigned i=0;i<SE64_FRAME_SHM_SLOTS;++i) {
            Se64FrameShmSlot *s=se64_frame_shm_slot((void *)base,h,i);
            uint32_t a=__atomic_load_n(&s->sequence,__ATOMIC_ACQUIRE);
            if (a&1u) continue;
            uint64_t n=__atomic_load_n(&s->frame_no,__ATOMIC_RELAXED);
            uint32_t b=__atomic_load_n(&s->sequence,__ATOMIC_ACQUIRE);
            if (a==b && !(b&1u) && n && (which==SE64_FRAME_SHM_SLOTS || n>best)) { best=n;which=i;best_seq=b; }
        }
        if (which==SE64_FRAME_SHM_SLOTS) { if(tries>=32)nanosleep(&pause,NULL);continue; }
        Se64FrameShmSlot *s=se64_frame_shm_slot((void *)base,h,which);
        memcpy(out,se64_frame_shm_pixels(s),(size_t)h->frame_bytes);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t end=__atomic_load_n(&s->sequence,__ATOMIC_ACQUIRE);
        uint64_t n=__atomic_load_n(&s->frame_no,__ATOMIC_RELAXED);
        if(end==best_seq && !(end&1u) && n==best) { *frame_no=best;return 1; }
        if(tries>=32)nanosleep(&pause,NULL);
    }
    return 0;
}
