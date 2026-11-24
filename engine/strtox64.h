/* Typed Win64 UCRT narrow-character integer converters in the unchanged "C"
 * locale (round21:se64-glm-crtconvert): strtol, strtoul, _strtoi64,
 * _strtoui64 and strtoull share one scanner. UCRT semantics followed:
 * skip C isspace (TAB..CR, SPACE), one optional sign, optional 0x/0X for
 * base 16 and base 0 (0x needs a following hex digit else the subject is
 * just "0"), base 0 picks 16/8/10, digits in 2..36, *endptr gets the byte
 * after the last consumed byte (the original start when no digit was
 * consumed), nothing written when endptr is NULL. width_bits 32 matches the
 * Windows long. UCRT would clamp out-of-range values and set errno=ERANGE;
 * errno is not modelled, so every out-of-range magnitude stops instead.
 * An invalid base (not 0 or 2..36) also stops (UCRT invalid parameter).
 * Guest bytes are read one at a time and never past the last consumed byte
 * plus the lookahead the real scanner performs. */
#ifndef SE64_STRTOX64_H
#define SE64_STRTOX64_H
#include "runtime.h"
static inline int se_strtox_scan64(SeCpu *c, unsigned width_bits, int is_signed,
                                   unsigned base, uint64_t *value, uint64_t *end) {
    uint64_t p = c->r[1];
    if (!p || (base && (base < 2 || base > 36))) return c->error=SE_TARGET;
    unsigned ch = (unsigned)se_load(c, p, 1); if (c->error) return c->error;
    uint64_t start = p;
    while (ch == ' ' || (ch >= 9 && ch <= 13)) {
        if (p == UINT64_MAX) return c->error=SE_MEMORY;
        ++p; ch = (unsigned)se_load(c, p, 1); if (c->error) return c->error;
    }
    int negative = 0;
    if (ch == '+' || ch == '-') {
        negative = ch == '-';
        if (p == UINT64_MAX) return c->error=SE_MEMORY;
        ++p; ch = (unsigned)se_load(c, p, 1); if (c->error) return c->error;
    }
    unsigned digits_base = base;
    if ((base == 0 || base == 16) && ch == '0' && p != UINT64_MAX) {
        unsigned nx = (unsigned)se_load(c, p + 1, 1); if (c->error) return c->error;
        if (nx == 'x' || nx == 'X') {
            if (p + 1 == UINT64_MAX) return c->error=SE_MEMORY;
            unsigned hx = (unsigned)se_load(c, p + 2, 1); if (c->error) return c->error;
            unsigned hd = hx <= '9' ? hx - '0' : (hx | 32) >= 'a' && (hx | 32) <= 'f' ? (hx | 32) - 'a' + 10 : 36u;
            if (hd < 16) { p += 2; ch = hx; digits_base = 16; }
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
        if (mag > (limit - d) / digits_base) return c->error=SE_TARGET; /* UCRT ERANGE clamp */
        mag = mag * digits_base + d; any = 1;
        if (p == UINT64_MAX) return c->error=SE_MEMORY;
        ++p; ch = (unsigned)se_load(c, p, 1); if (c->error) return c->error;
    }
    *value = negative ? UINT64_C(0) - mag : mag;
    *end = any ? p : start;
    return SE_OK;
}
static inline int se_strtox_import64(SeCpu *c, unsigned width_bits, int is_signed) {
    if (c->error) return c->error;
    unsigned base = (unsigned)(uint32_t)c->r[8];
    uint64_t value = 0, end = 0;
    int rc = se_strtox_scan64(c, width_bits, is_signed, base, &value, &end);
    if (rc) return rc;
    uint64_t ret = se_load(c, c->r[4], 8); if (c->error) return c->error;
    if (c->r[2]) se_store(c, c->r[2], end, 8); if (c->error) return c->error;
    c->r[0] = width_bits == 64 ? value : (uint32_t)value;
    c->rip = ret; c->r[4] += 8;
    return SE_OK;
}
static inline int se_strtol_import64(SeCpu *c)   { return se_strtox_import64(c, 32, 1); }
static inline int se_strtoul_import64(SeCpu *c)  { return se_strtox_import64(c, 32, 0); }
static inline int se_strtoi64_import64(SeCpu *c) { return se_strtox_import64(c, 64, 1); }
static inline int se_strtoui64_import64(SeCpu *c){ return se_strtox_import64(c, 64, 0); }
static inline int se_strtoull_import64(SeCpu *c) { return se_strtox_import64(c, 64, 0); }
#endif
