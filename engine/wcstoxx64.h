/* Typed Win64 UCRT wide integer converters in the unchanged "C" locale
 * (round21:se64-glm-crtconvert): _wtoi, wcstoul, wcstoll and wcstoull.
 * wchar_t is 16-bit on Win64, so the scanner reads 2 bytes at a time and
 * never past the last consumed wchar plus the lookahead the real scanner
 * performs. In the "C" locale the wide classification functions only accept
 * the ASCII set, so any wchar >= 0x80 the scanner reads is an explicit stop
 * (SE_TARGET) rather than a guess. Otherwise UCRT semantics as in
 * strtox64.h: skip C isspace, one optional sign, optional 0x/0X for base
 * 16/base 0 (0x needs a following hex digit else the subject is just "0"),
 * base 0 picks 16/8/10, digits in 2..36, *endptr gets the address of the
 * wchar after the last consumed wchar (the original start when no digit was
 * consumed), nothing written when endptr is NULL, Windows long is 32-bit.
 * UCRT would clamp out-of-range magnitudes and set errno=ERANGE; errno is
 * not modelled, so those cases and an invalid base stop instead. */
#ifndef SE64_WCSTOXX64_H
#define SE64_WCSTOXX64_H
#include "runtime.h"
/* Read one guest wchar_t; stop on unmapped memory or on any non-ASCII code
 * unit (wide classification outside ASCII is not modelled). */
static inline int se_wread64(SeCpu *c, uint64_t p, unsigned *ch) {
    unsigned v = (unsigned)se_load(c, p, 2);
    if (c->error) return c->error;
    if (v >= 0x80) return c->error = SE_TARGET;
    *ch = v;
    return SE_OK;
}
static inline int se_wcstoxx_scan64(SeCpu *c, unsigned width_bits, int is_signed,
                                    unsigned base, uint64_t *value, uint64_t *end) {
    uint64_t p = c->r[1];
    if (!p || (base && (base < 2 || base > 36))) return c->error = SE_TARGET;
    unsigned ch = 0;
    int rc = se_wread64(c, p, &ch); if (rc) return rc;
    uint64_t start = p;
    while (ch == ' ' || (ch >= 9 && ch <= 13)) {
        if (p > UINT64_MAX - 2) return c->error = SE_MEMORY;
        p += 2; rc = se_wread64(c, p, &ch); if (rc) return rc;
    }
    int negative = 0;
    if (ch == '+' || ch == '-') {
        negative = ch == '-';
        if (p > UINT64_MAX - 2) return c->error = SE_MEMORY;
        p += 2; rc = se_wread64(c, p, &ch); if (rc) return rc;
    }
    unsigned digits_base = base;
    if ((base == 0 || base == 16) && ch == '0' && p <= UINT64_MAX - 2) {
        unsigned nx = 0;
        rc = se_wread64(c, p + 2, &nx); if (rc) return rc;   /* real scanner lookahead */
        if (nx == 'x' || nx == 'X') {
            unsigned hx = 0;
            rc = se_wread64(c, p + 4, &hx); if (rc) return rc;
            unsigned hd = hx <= '9' ? hx - '0' : (hx | 32) >= 'a' && (hx | 32) <= 'f' ? (hx | 32) - 'a' + 10 : 36u;
            if (hd < 16) { p += 4; ch = hx; digits_base = 16; }
        }
    }
    if (base == 0 && !digits_base) digits_base = ch == '0' ? 8 : 10;
    uint64_t limit = is_signed
        ? (negative ? UINT64_C(1) << (width_bits - 1) : (UINT64_C(1) << (width_bits - 1)) - 1)
        : se_mask(width_bits);
    uint64_t mag = 0; int any = 0;
    for (;;) {
        unsigned d = ch <= '9' ? ch - '0' : (ch | 32) >= 'a' && (ch | 32) <= 'z' ? (ch | 32) - 'a' + 10 : 36u;
        if (d >= digits_base) break;
        if (mag > (limit - d) / digits_base) return c->error = SE_TARGET; /* UCRT ERANGE clamp */
        mag = mag * digits_base + d; any = 1;
        if (p > UINT64_MAX - 2) return c->error = SE_MEMORY;
        p += 2; rc = se_wread64(c, p, &ch); if (rc) return rc;
    }
    *value = negative ? UINT64_C(0) - mag : mag;
    *end = any ? p : start;
    return SE_OK;
}
/* Shared Win64 tail: pop the return address, store the end wchar pointer. */
static inline int se_wcstoxx_import64(SeCpu *c, unsigned width_bits, int is_signed) {
    if (c->error) return c->error;
    unsigned base = (unsigned)(uint32_t)c->r[8];
    uint64_t value = 0, end = 0;
    int rc = se_wcstoxx_scan64(c, width_bits, is_signed, base, &value, &end);
    if (rc) return rc;
    uint64_t ret = se_load(c, c->r[4], 8); if (c->error) return c->error;
    if (c->r[2]) se_store(c, c->r[2], end, 8); if (c->error) return c->error;
    c->r[0] = width_bits == 64 ? value : (uint32_t)value;
    c->rip = ret; c->r[4] += 8;
    return SE_OK;
}
static inline int se_wcstoul_import64(SeCpu *c)  { return se_wcstoxx_import64(c, 32, 0); }
static inline int se_wcstoll_import64(SeCpu *c)  { return se_wcstoxx_import64(c, 64, 1); }
static inline int se_wcstoull_import64(SeCpu *c) { return se_wcstoxx_import64(c, 64, 0); }
/* _wtoi: wide atoi, 32-bit result, decimal only, no endptr. */
static inline int se_wtoi_import64(SeCpu *c) {
    if (c->error) return c->error;
    uint64_t p = c->r[1];
    unsigned ch = 0;
    int rc = se_wread64(c, p, &ch); if (rc) return rc;
    while (ch == ' ' || (ch >= 9 && ch <= 13)) {
        if (p > UINT64_MAX - 2) return c->error = SE_MEMORY;
        p += 2; rc = se_wread64(c, p, &ch); if (rc) return rc;
    }
    int negative = 0;
    if (ch == '+' || ch == '-') {
        negative = ch == '-';
        if (p > UINT64_MAX - 2) return c->error = SE_MEMORY;
        p += 2; rc = se_wread64(c, p, &ch); if (rc) return rc;
    }
    int64_t value = 0;
    while (ch >= '0' && ch <= '9') {
        value = value * 10 + (ch - '0');
        if (value > INT64_C(2147483648)) return c->error = SE_TARGET; /* UCRT ERANGE clamp */
        if (p > UINT64_MAX - 2) return c->error = SE_MEMORY;
        p += 2; rc = se_wread64(c, p, &ch); if (rc) return rc;
    }
    if (negative) value = -value;
    if (value > INT32_MAX) return c->error = SE_TARGET;
    uint64_t ret = se_load(c, c->r[4], 8); if (c->error) return c->error;
    c->r[0] = (uint32_t)(int32_t)value; c->rip = ret; c->r[4] += 8;
    return SE_OK;
}
#endif
