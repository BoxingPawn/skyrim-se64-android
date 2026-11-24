/* Typed Win64 UCRT _itoa_s and _itow_s in the unchanged "C" locale
 * (round21:se64-glm-crtconvert): _itoa_s(int value,char *buffer,size_t size,
 * int radix) and _itow_s(int,wchar_t*,size_t,int) take RCX=value, RDX=buffer,
 * R8=size, R9=radix and return errno_t in EAX (zero-extended). Only the
 * documented success path is implemented: radix 2..36, non-NULL buffer and
 * size large enough for the digits plus the terminating NUL. Radix 10 prints
 * a leading '-' for negative values; every other radix treats the value as
 * unsigned. Digits above 9 are lowercase letters (UCRT _itoa style). Any
 * invalid parameter or truncation path stops with SE_TARGET before a single
 * guest byte is written (those paths call the invalid parameter handler in
 * UCRT and errno is not modelled). Writes only the digits plus the NUL. */
#ifndef SE64_ITOA_S64_H
#define SE64_ITOA_S64_H
#include "runtime.h"
static inline int se_itoa_s_import64(SeCpu *c, unsigned char_bytes) {
    if (c->error) return c->error;
    uint32_t value = (uint32_t)c->r[1];
    uint64_t buffer = c->r[2];
    uint64_t size = c->r[8];
    uint32_t radix = (uint32_t)c->r[9];
    if (!buffer || radix < 2 || radix > 36) return c->error = SE_TARGET;
    char digits[1 /* sign */ + 32 + 1];
    unsigned n = 0;
    int negative = 0;
    uint32_t magnitude = value;
    if (radix == 10 && (int32_t)value < 0) { negative = 1; magnitude = UINT32_C(0) - value; }
    do { unsigned d = magnitude % radix; digits[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); magnitude /= radix; } while (magnitude);
    unsigned total = n + (unsigned)negative + 1;
    if (size < total) return c->error = SE_TARGET; /* UCRT ERANGE truncation */
    uint64_t ret = se_load(c, c->r[4], 8); if (c->error) return c->error;
    uint64_t out = buffer;
    if (negative) { se_store(c, out, '-', char_bytes); if (c->error) return c->error; out += char_bytes; }
    for (unsigned i = n; i--;) { se_store(c, out, (uint8_t)digits[i], char_bytes); out += char_bytes; if (c->error) return c->error; }
    se_store(c, out, 0, char_bytes); if (c->error) return c->error;
    c->r[0] = 0; c->rip = ret; c->r[4] += 8;
    return SE_OK;
}
static inline int se_itoa_s_import64_narrow(SeCpu *c) { return se_itoa_s_import64(c, 1); }
static inline int se_itow_s_import64(SeCpu *c) { return se_itoa_s_import64(c, 2); }
#endif
