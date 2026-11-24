/* MOVMSKPD extracts the two sign bits from the low 128-bit XMM value. */
#ifndef SE64_MOVMSKPD64_H
#define SE64_MOVMSKPD64_H
#include <stdint.h>
#include <string.h>

static inline uint32_t se_movmskpd64(const uint8_t src[16]) {
    uint64_t lane[2];
    memcpy(lane, src, sizeof lane);
    return (uint32_t)(((lane[0] >> 63) & 1u) | (((lane[1] >> 63) & 1u) << 1));
}
#endif
