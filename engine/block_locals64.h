/* Derived from runtime.h by block_locals64.py; do not edit. */
#ifndef SE64_BLOCK_LOCALS64_H
#define SE64_BLOCK_LOCALS64_H
#include "runtime.h"
#include "block_play64.h"
/* Register/flag image kept in C locals while a proven block runs. The address of an
 * SeLoc never escapes a body, so the compiler keeps every field in a machine register. */
typedef struct { uint64_t r[16]; uint64_t flags, defined_flags; } SeLoc;
static inline __attribute__((always_inline)) uint64_t sl_reg(SeLoc *c,unsigned i,unsigned bits,unsigned shift) {
    return (c->r[i]>>shift)&se_mask(bits);
}
static inline __attribute__((always_inline)) void sl_put(SeLoc *c,unsigned i,unsigned bits,unsigned shift,uint64_t v) {
    uint64_t mask=se_mask(bits); v &= mask;
    if (bits>=32) c->r[i]=v; /* 32-bit writes zero-extend on AMD64. */
    else c->r[i]=(c->r[i]&~(mask<<shift))|(v<<shift);
}
static inline __attribute__((always_inline)) uint64_t sl_add(SeLoc *c,uint64_t a,uint64_t b,unsigned bits) {
    uint64_t m=se_mask(bits),s=UINT64_C(1)<<(bits-1); a&=m;b&=m;
    uint64_t r=(a+b)&m;
    c->flags=(c->flags&~(uint64_t)ARITH)|se_szp(r,bits)|(r<a?CF:0)|
        (((a^b^r)&16)?AF:0)|((~(a^b)&(a^r)&s)?OF:0);
    c->defined_flags|=ARITH;return r;
}
static inline __attribute__((always_inline)) uint64_t sl_sub(SeLoc *c,uint64_t a,uint64_t b,unsigned bits) {
    uint64_t m=se_mask(bits),s=UINT64_C(1)<<(bits-1); a&=m;b&=m;
    uint64_t r=(a-b)&m;
    c->flags=(c->flags&~(uint64_t)ARITH)|se_szp(r,bits)|(a<b?CF:0)|
        (((a^b^r)&16)?AF:0)|(((a^b)&(a^r)&s)?OF:0);
    c->defined_flags|=ARITH;return r;
}
static inline __attribute__((always_inline)) uint64_t sl_carry(SeLoc *c,uint64_t a,uint64_t b,unsigned bits,int subtract) {
    uint64_t m=se_mask(bits),s=UINT64_C(1)<<(bits-1),carry=c->flags&CF;a&=m;b&=m;
    unsigned __int128 wide_b=(unsigned __int128)b+carry;
    unsigned __int128 wide=subtract?(unsigned __int128)a-wide_b:(unsigned __int128)a+wide_b;
    uint64_t r=(uint64_t)wide&m;
    int cf=subtract?(unsigned __int128)a<wide_b:!!(wide>>bits);
    int of=subtract?!!((a^b)&(a^r)&s):!!(~(a^b)&(a^r)&s);
    c->flags=(c->flags&~(uint64_t)ARITH)|se_szp(r,bits)|(cf?CF:0)|
        (((a^b^r)&16)?AF:0)|(of?OF:0);c->defined_flags|=ARITH;return r;
}
static inline __attribute__((always_inline)) uint64_t sl_logic(SeLoc *c,uint64_t r,unsigned bits) {
    r &= se_mask(bits);
    c->flags=(c->flags&~(uint64_t)ARITH)|se_szp(r,bits);
    c->defined_flags=(c->defined_flags|ARITH)&~(uint64_t)AF;return r;
}
static inline __attribute__((always_inline)) uint64_t sl_incdec(SeLoc *c,uint64_t a,unsigned bits,int dec) {
    uint64_t cf=c->flags&CF,known=c->defined_flags&CF;
    uint64_t r=dec?sl_sub(c,a,1,bits):sl_add(c,a,1,bits);
    c->flags=(c->flags&~(uint64_t)CF)|cf;
    c->defined_flags=(c->defined_flags&~(uint64_t)CF)|known;return r;
}
static inline __attribute__((always_inline)) uint64_t sl_shift(SeLoc *c,uint64_t a,uint64_t count,unsigned bits,int kind) {
    count&=(bits==64?63:31); a &= se_mask(bits); if(!count)return a;
    uint64_t r=0,carry=0;
    if(count<bits){
        r=kind==0?(a<<count)&se_mask(bits):a>>count;
        if(kind==2&&(a&(UINT64_C(1)<<(bits-1))))r|=se_mask(bits)^se_mask(bits-count);
        carry=kind==0?((a>>(bits-count))&1):((a>>(count-1))&1);
    }else{
        if(kind==2&&(a&(UINT64_C(1)<<(bits-1))))r=se_mask(bits);
        if(count==bits)carry=kind==0?(a&1):(a>>(bits-1));
        else if(kind==2)carry=(a>>(bits-1));
    }
    uint64_t overflow=kind==0?(((r>>(bits-1))^carry)&1):kind==1?(a>>(bits-1)):0;
    c->flags=(c->flags&~(uint64_t)ARITH)|se_szp(r,bits)|carry|(overflow?OF:0);
    c->defined_flags=(c->defined_flags|ARITH)&~(uint64_t)AF;
    if(count!=1)c->defined_flags&=~(uint64_t)OF;
    if(count>=bits&&kind!=2)c->defined_flags&=~(uint64_t)CF;
    return r;
}
static inline __attribute__((always_inline)) uint64_t sl_rotate(SeLoc *c,uint64_t a,uint64_t count,unsigned bits,int right){
    unsigned masked=(unsigned)(count&(bits==64?63:31)),n=masked%bits;
    a&=se_mask(bits);if(!masked)return a;
    uint64_t r=a;
    if(n)r=right?((a>>n)|(a<<(bits-n)))&se_mask(bits):((a<<n)|(a>>(bits-n)))&se_mask(bits);
    uint64_t carry=right?(r>>(bits-1)):(r&1);
    c->flags=(c->flags&~(uint64_t)CF)|carry;c->defined_flags|=CF;
    if(masked==1){
        uint64_t overflow=right?((r>>(bits-1))^(r>>(bits-2))):((r>>(bits-1))^carry);
        c->flags=(c->flags&~(uint64_t)OF)|((overflow&1)?OF:0);c->defined_flags|=OF;
    }else c->defined_flags&=~(uint64_t)OF;
    return r;
}
static inline __attribute__((always_inline)) int sl_cond(SeLoc *c,unsigned condition) {
    int cf=!!(c->flags&CF),zf=!!(c->flags&ZF),sf=!!(c->flags&SF),of=!!(c->flags&OF),pf=!!(c->flags&PF);
    switch(condition){case 0:return of;case 1:return !of;case 2:return cf;case 3:return !cf;
    case 4:return zf;case 5:return !zf;case 6:return cf||zf;case 7:return !cf&&!zf;
    case 8:return sf;case 9:return !sf;case 10:return pf;case 11:return !pf;
    case 12:return sf!=of;case 13:return sf==of;case 14:return zf||(sf!=of);case 15:return !zf&&(sf==of);}
    return 0;
}
static inline __attribute__((always_inline)) uint64_t sl_imul(SeLoc *c,uint64_t a,uint64_t b,unsigned bits) {
    __int128 sa=(__int128)(int64_t)se_sext(a,bits),sb=(__int128)(int64_t)se_sext(b,bits);
    __int128 p=sa*sb; uint64_t r=(uint64_t)p&se_mask(bits);
    int overflow=p!=(__int128)(int64_t)se_sext(r,bits);
    c->flags=(c->flags&~(uint64_t)(CF|OF))|(overflow?(CF|OF):0);
    c->defined_flags=(c->defined_flags&~(uint64_t)ARITH)|CF|OF;return r;
}
/* Step budget ("fuel"). Same predicate as se_play_enter64 -- no pending error, steps <= step_limit, no
 * instruction trace/memory observer, scheduler hook is the known dispatcher and the cooperative turn would neither
 * yield nor stop -- but evaluated once for a whole chain of blocks: *fuel receives the number of guest steps that may
 * still run before ANY of those conditions could change (min of step_limit-steps, steps until next_yield-1, CAP) after
 * charging this block's `count`. Blocks then only test `count<=fuel` and add to a local step counter that is written back
 * to c->steps at every chain exit, fault pad and spill. Returns 0 (slow legacy boundary) when the block does not fit. */
#ifndef SE_LOC_FUEL_CAP64
#define SE_LOC_FUEL_CAP64 4096u
#endif
static inline __attribute__((always_inline)) int se_loc_enter64(SeCpu*c,uint64_t count,SeShadowPlatform64*s,uint64_t*fuel){
    if(SE_PLAY_MODE_OFF64()||__builtin_expect(c->error,0)||c->steps>c->step_limit)goto slow;
    uint64_t f=c->step_limit-c->steps;
    if(s&&(s->trace||s->observer))goto slow;
    if(c->safepoint){
        if(c->safepoint!=se_execution_safepoint_dispatch64)goto slow;
        SeExecutionTurn*t=(SeExecutionTurn*)c->execution_context;
        if(!t)goto slow;
        if(!t->parallel){
            if(!(t->held&&t->quantum&&t->next_yield>c->steps))goto slow;
            uint64_t y=t->next_yield-c->steps-1;
            if(y<f)f=y;
        }
    }
    if(f>SE_LOC_FUEL_CAP64)f=SE_LOC_FUEL_CAP64;
    if(count>f)goto slow;
    *fuel=f-count;
    SE_PLAY_STAT_FAST64(count);
    return 1;
slow:
    SE_PLAY_STAT_SLOW64();
    return 0;
}
static inline __attribute__((always_inline)) int sl_comiss(SeLoc *l,SeCpu *c,uint32_t a,uint32_t b){c->flags=l->flags;c->defined_flags=l->defined_flags;int rc=se_comiss(c,a,b);l->flags=c->flags;l->defined_flags=c->defined_flags;return rc;}
static inline __attribute__((always_inline)) int sl_ucomiss(SeLoc *l,SeCpu *c,uint32_t a,uint32_t b){c->flags=l->flags;c->defined_flags=l->defined_flags;int rc=se_ucomiss(c,a,b);l->flags=c->flags;l->defined_flags=c->defined_flags;return rc;}
static inline __attribute__((always_inline)) int sl_comisd(SeLoc *l,SeCpu *c,uint64_t a,uint64_t b){c->flags=l->flags;c->defined_flags=l->defined_flags;int rc=se_comisd(c,a,b);l->flags=c->flags;l->defined_flags=c->defined_flags;return rc;}
static inline __attribute__((always_inline)) int sl_ucomisd(SeLoc *l,SeCpu *c,uint64_t a,uint64_t b){c->flags=l->flags;c->defined_flags=l->defined_flags;int rc=se_ucomisd(c,a,b);l->flags=c->flags;l->defined_flags=c->defined_flags;return rc;}
#endif
