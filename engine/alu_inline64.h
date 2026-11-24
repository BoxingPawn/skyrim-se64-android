/* Opt-in constant-width integer specialization. The arithmetic and complete
 * flag metadata match runtime.h; no instruction or safepoint is removed. */
#ifndef SE64_ALU_INLINE64_H
#define SE64_ALU_INLINE64_H
#include "runtime.h"

/* Keep width constants visible under the uniform -fno-inline-functions
 * bundle profile. These helpers contain no memory, FP or scheduler operation. */
static inline __attribute__((always_inline)) uint64_t se_alu_mask64(unsigned bits){
    return bits==64?UINT64_MAX:(UINT64_C(1)<<bits)-1;
}
static inline __attribute__((always_inline)) uint64_t se_alu_reg64(SeCpu*c,unsigned i,unsigned bits,unsigned shift){
    return (c->r[i]>>shift)&se_alu_mask64(bits);
}
static inline __attribute__((always_inline)) void se_alu_put64(SeCpu*c,unsigned i,unsigned bits,unsigned shift,uint64_t value){
    uint64_t mask=se_alu_mask64(bits);value&=mask;
    if(bits>=32)c->r[i]=value;
    else c->r[i]=(c->r[i]&~(mask<<shift))|(value<<shift);
}

static inline __attribute__((always_inline)) uint64_t se_alu_szp64(uint64_t r,unsigned bits) {
    r &= se_alu_mask64(bits);
    unsigned odd=(unsigned)__builtin_parity((unsigned)(r&255));
    return (!r?ZF:0)|((r>>(bits-1))?SF:0)|(!odd?PF:0);
}
static inline __attribute__((always_inline)) uint64_t se_alu_add64(SeCpu *c,uint64_t a,uint64_t b,unsigned bits) {
    uint64_t m=se_alu_mask64(bits),s=UINT64_C(1)<<(bits-1); a&=m;b&=m;
    uint64_t r=(a+b)&m;
    c->flags=(c->flags&~(uint64_t)ARITH)|se_alu_szp64(r,bits)|(r<a?CF:0)|
        (((a^b^r)&16)?AF:0)|((~(a^b)&(a^r)&s)?OF:0);
    c->defined_flags|=ARITH;return r;
}
static inline __attribute__((always_inline)) uint64_t se_alu_sub64(SeCpu *c,uint64_t a,uint64_t b,unsigned bits) {
    uint64_t m=se_alu_mask64(bits),s=UINT64_C(1)<<(bits-1); a&=m;b&=m;
    uint64_t r=(a-b)&m;
    c->flags=(c->flags&~(uint64_t)ARITH)|se_alu_szp64(r,bits)|(a<b?CF:0)|
        (((a^b^r)&16)?AF:0)|(((a^b)&(a^r)&s)?OF:0);
    c->defined_flags|=ARITH;return r;
}
static inline __attribute__((always_inline)) uint64_t se_alu_logic64(SeCpu *c,uint64_t r,unsigned bits) {
    r &= se_alu_mask64(bits);
    c->flags=(c->flags&~(uint64_t)ARITH)|se_alu_szp64(r,bits);
    c->defined_flags=(c->defined_flags|ARITH)&~(uint64_t)AF;return r;
}
static inline __attribute__((always_inline)) uint64_t se_alu_incdec64(SeCpu *c,uint64_t a,unsigned bits,int dec) {
#ifdef SE64_EAGER_INCDEC_INLINE
    /* INC/DEC define every arithmetic flag except CF. Compute only their
     * actual outputs and publish flags/metadata once at this instruction. */
    uint64_t m=se_alu_mask64(bits),sign=UINT64_C(1)<<(bits-1);
    a&=m;
    uint64_t r=(dec?a-1:a+1)&m;
    uint64_t overflow=dec?((a&(a^r)&sign)?OF:0):((~a&(a^r)&sign)?OF:0);
    /* At one bit the unit operand occupies the sign bit. */
    if(bits==1)overflow^=OF;
    c->flags=(c->flags&~(uint64_t)(ARITH&~CF))|se_alu_szp64(r,bits)|
        (((a^UINT64_C(1)^r)&16)?AF:0)|overflow;
    c->defined_flags|=ARITH&~CF;
    return r;
#else
    uint64_t cf=c->flags&CF,known=c->defined_flags&CF;
    uint64_t r=dec?se_alu_sub64(c,a,1,bits):se_alu_add64(c,a,1,bits);
    c->flags=(c->flags&~(uint64_t)CF)|cf;
    c->defined_flags=(c->defined_flags&~(uint64_t)CF)|known;return r;
#endif
}
static inline __attribute__((always_inline)) int se_alu_cond64(SeCpu *c,unsigned condition) {
    int cf=!!(c->flags&CF),zf=!!(c->flags&ZF),sf=!!(c->flags&SF),of=!!(c->flags&OF),pf=!!(c->flags&PF);
    switch(condition){case 0:return of;case 1:return !of;case 2:return cf;case 3:return !cf;
    case 4:return zf;case 5:return !zf;case 6:return cf||zf;case 7:return !cf&&!zf;
    case 8:return sf;case 9:return !sf;case 10:return pf;case 11:return !pf;
    case 12:return sf!=of;case 13:return sf==of;case 14:return zf||(sf!=of);case 15:return !zf&&(sf==of);}
    return 0;
}
#endif
