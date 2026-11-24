/* Native lossless image provider. Independently written; zlib licence belongs
 * to system zlib. No Windows/game source. Buffers are malloc-owned. */
#ifndef SE64_WIC_NATIVE64_H
#define SE64_WIC_NATIVE64_H
#include <stddef.h>
#include <stdint.h>
enum {SE_WIC_PNG64=1,SE_WIC_BMP64=2};
enum {SE_WIC_CODEC_OK64=0,SE_WIC_CODEC_BAD64=1,SE_WIC_CODEC_PROFILE64=2,SE_WIC_CODEC_OOM64=3};
#define SE_WIC_IMAGE_LIMIT64 (64u*1024u*1024u)
#define SE_WIC_FILE_LIMIT64 (128u*1024u*1024u)
typedef struct {uint32_t width,height,alpha;uint8_t*rgba;double dpi_x,dpi_y;}SeWicImage64;
/* PNG: 8-bit noninterlaced RGB/RGBA; BMP: BI_RGB24/32 and canonical
 * 8:8:8:8 V5 masks. PNG CRCs, chunk bounds/order and decoded length checked.
 * Other recognised profiles return PROFILE, never corrupt-image/false success. */
int se_wic_decode_native64(const uint8_t*,size_t,SeWicImage64*,unsigned*container);
/* Input top-down RGBA. PNG preserves alpha; BMP selects 24-bit BI_RGB or
 * V5 BGRA BITFIELDS when alpha!=0. Encoded bytes need not match Windows codecs. */
int se_wic_encode_native64(unsigned,const SeWicImage64*,uint8_t**,size_t*);
void se_wic_image_free64(SeWicImage64*);
#endif
