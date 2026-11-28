/* Derived from runtime.h by native_tier64.py --write-header; do not edit.
 * Native tier (NT) helpers operating on the local SeNt image (docs/PLAN-SE64-NATIVE-TIER.md 4.2-4.9).
 * Integer/flag helpers are verbatim clones of the proven runtime helpers. Memory is identity-mapped:
 * guest address == host address. Scalar FP uses native IEEE operations in the default MXCSR mode
 * (all exceptions masked, round-to-nearest, no DAZ/FTZ) and the exact SoftFloat path otherwise and
 * for NaN results; MXCSR sticky status bits are NOT maintained by NT code (plan 4.8). */
#ifndef SE64_NATIVE_TIER64_H
#define SE64_NATIVE_TIER64_H
#include "runtime.h"
#include <stdint.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Local guest image. Never pass its address to a non-inlined function. */
typedef struct SeNt {
    uint64_t r[16];
    uint64_t rip, flags, defined_flags;
    uint8_t xmm[16][16];
    int error;
    uint32_t mxcsr;
    uint64_t gs_base, steps, step_limit;
    SeCpu *C;
} SeNt;
#define SN_INLINE static inline __attribute__((always_inline))
/* Scalar guest accesses: relaxed atomics = plain LDR/STR on AArch64 and MOV on x86-64, but never merged
 * or hoisted out of a loop by the compiler (spin loops on memory written by other threads stay live).
 * Misaligned addresses stay legal (AArch64 normal memory / x86). */
SN_INLINE uint64_t sn_load(SeNt *c,uint64_t a,unsigned n){(void)c;
    switch(n){
    case 1:return __atomic_load_n((const uint8_t*)(uintptr_t)a,__ATOMIC_RELAXED);
    case 2:{uint16_t v;__atomic_load((const uint16_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);return v;}
    case 4:{uint32_t v;__atomic_load((const uint32_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);return v;}
    default:{uint64_t v;__atomic_load((const uint64_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);return v;}}
}
SN_INLINE void sn_store(SeNt *c,uint64_t a,uint64_t v,unsigned n){(void)c;
    switch(n){
    case 1:__atomic_store_n((uint8_t*)(uintptr_t)a,(uint8_t)v,__ATOMIC_RELAXED);break;
    case 2:{uint16_t x=(uint16_t)v;__atomic_store((uint16_t*)(uintptr_t)a,&x,__ATOMIC_RELAXED);break;}
    case 4:{uint32_t x=(uint32_t)v;__atomic_store((uint32_t*)(uintptr_t)a,&x,__ATOMIC_RELAXED);break;}
    default:__atomic_store((uint64_t*)(uintptr_t)a,&v,__ATOMIC_RELAXED);break;}
}
SN_INLINE void sn_vload(SeNt *c,uint64_t a,uint8_t *v,unsigned n){(void)c;memset(v,0,16);memcpy(v,(const void*)(uintptr_t)a,n);}
SN_INLINE void sn_vstore(SeNt *c,uint64_t a,const uint8_t *v,unsigned n){(void)c;memcpy((void*)(uintptr_t)a,v,n);}
/* Little-endian lane access (same values as se_lane/se_setlane on every LE host). */
SN_INLINE uint64_t sn_lane(const uint8_t *v,unsigned lane,unsigned bytes){
    switch(bytes){case 1:return v[lane];case 2:{uint16_t x;memcpy(&x,v+lane*2,2);return x;}
    case 4:{uint32_t x;memcpy(&x,v+lane*4,4);return x;}default:{uint64_t x;memcpy(&x,v+lane*8,8);return x;}}
}
SN_INLINE void sn_setlane(uint8_t *v,unsigned lane,unsigned bytes,uint64_t x){
    switch(bytes){case 1:v[lane]=(uint8_t)x;break;case 2:{uint16_t y=(uint16_t)x;memcpy(v+lane*2,&y,2);break;}
    case 4:{uint32_t y=(uint32_t)x;memcpy(v+lane*4,&y,4);break;}default:memcpy(v+lane*8,&x,8);break;}
}
/* Packed logic (XORPS/ANDPS/ORPS/ANDNPS/PXOR/PAND/POR/PANDN): same bytes as lift.py's byte loop, as two
 * 64-bit operations so the register image is never split into bytes. */
SN_INLINE void sn_vlogic(uint8_t *d,const uint8_t *s,int negate,int op){
    uint64_t a0,a1,b0,b1;memcpy(&a0,d,8);memcpy(&a1,d+8,8);memcpy(&b0,s,8);memcpy(&b1,s+8,8);
    if(negate){a0=~a0;a1=~a1;}
    if(op=='^'){a0^=b0;a1^=b1;}else if(op=='&'){a0&=b0;a1&=b1;}else{a0|=b0;a1|=b1;}
    memcpy(d,&a0,8);memcpy(d+8,&a1,8);
}
/* LOCK RMW: same contract as se_atomic (aligned only; misaligned = explicit SE_ALIGNMENT stop). */
SN_INLINE uint64_t sn_atomic(SeNt *c,uint64_t addr,uint64_t expected,uint64_t value,unsigned n,int exchange){
    if(addr&(n-1)){c->error=SE_ALIGNMENT;return 0;}
    void*p=(void*)(uintptr_t)addr;
#define SN_ATOMIC_CASE(N,T) case N: { T old=(T)expected; \
    if(exchange)old=__atomic_exchange_n((T *)p,(T)value,__ATOMIC_SEQ_CST); \
    else __atomic_compare_exchange_n((T *)p,&old,(T)value,0,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST); \
    return old; }
    switch(n){SN_ATOMIC_CASE(1,uint8_t) SN_ATOMIC_CASE(2,uint16_t) SN_ATOMIC_CASE(4,uint32_t) SN_ATOMIC_CASE(8,uint64_t)}
#undef SN_ATOMIC_CASE
    c->error=SE_MEMORY;return 0;
}
SN_INLINE uint64_t sn_atomic_delta32(SeNt *c,uint64_t address,uint32_t delta){
    if(address&3){c->error=SE_ALIGNMENT;return 0;}
    return __atomic_fetch_add((uint32_t*)(uintptr_t)address,delta,__ATOMIC_SEQ_CST);
}
static inline uint64_t sn_reg(SeNt *c,unsigned i,unsigned bits,unsigned shift);
static inline void sn_put(SeNt *c,unsigned i,unsigned bits,unsigned shift,uint64_t v);
static inline uint64_t sn_add(SeNt *c,uint64_t a,uint64_t b,unsigned bits);
static inline uint64_t sn_sub(SeNt *c,uint64_t a,uint64_t b,unsigned bits);
static inline uint64_t sn_carry(SeNt *c,uint64_t a,uint64_t b,unsigned bits,int subtract);
static inline uint64_t sn_logic(SeNt *c,uint64_t r,unsigned bits);
static inline uint64_t sn_incdec(SeNt *c,uint64_t a,unsigned bits,int dec);
static inline uint64_t sn_shift(SeNt *c,uint64_t a,uint64_t count,unsigned bits,int kind);
static inline uint64_t sn_rotate(SeNt *c,uint64_t a,uint64_t count,unsigned bits,int right);
static inline int sn_cond(SeNt *c,unsigned condition);
static inline uint64_t sn_imul(SeNt *c,uint64_t a,uint64_t b,unsigned bits);
static inline int sn_div(SeNt *c,uint64_t divisor,unsigned bits);
static inline int sn_idiv(SeNt *c,uint64_t divisor,unsigned bits);
static inline int sn_mul32(SeNt *c,uint32_t source);
static inline int sn_mul64(SeNt *c,uint64_t source);
static inline int sn_imul1(SeNt *c,uint64_t source,unsigned bits);
static inline uint64_t sn_bsr(SeNt *c,uint64_t source);
static inline uint64_t sn_bsf(SeNt *c,uint64_t source);
static inline int sn_pause(SeNt *c);
static inline int sn_fence(SeNt *c,int full);
static inline int sn_rep_stos16(SeNt *c);
static inline int sn_rep_stos32(SeNt *c);
static inline int sn_rep_stos64(SeNt *c);
static inline int sn_fp_scalar(SeNt *c,unsigned op,uint64_t a,uint64_t b,uint64_t *out);
SN_INLINE uint64_t sn_mask(unsigned n) {
    return n == 64 ? UINT64_MAX : (UINT64_C(1)<<n)-1;
}
SN_INLINE uint64_t sn_sext(uint64_t v,unsigned bits) {
    uint64_t sign=UINT64_C(1)<<(bits-1); v &= sn_mask(bits);
    return (v^sign)-sign; /* modulo unsigned avoids signed-overflow UB. */
}
SN_INLINE uint64_t sn_szp(uint64_t r,unsigned bits) {
    r &= sn_mask(bits);
    unsigned x=(unsigned)(r&255); x^=x>>4; x^=x>>2; x^=x>>1;
    return (!r?ZF:0)|((r>>(bits-1))?SF:0)|(!(x&1)?PF:0);
}
SN_INLINE uint64_t sn_reg(SeNt *c,unsigned i,unsigned bits,unsigned shift) {
    return (c->r[i]>>shift)&sn_mask(bits);
}
SN_INLINE void sn_put(SeNt *c,unsigned i,unsigned bits,unsigned shift,uint64_t v) {
    uint64_t mask=sn_mask(bits); v &= mask;
    if (bits>=32) c->r[i]=v; /* 32-bit writes zero-extend on AMD64. */
    else c->r[i]=(c->r[i]&~(mask<<shift))|(v<<shift);
}
SN_INLINE uint64_t sn_add(SeNt *c,uint64_t a,uint64_t b,unsigned bits) {
    uint64_t m=sn_mask(bits),s=UINT64_C(1)<<(bits-1); a&=m;b&=m;
    uint64_t r=(a+b)&m;
    c->flags=(c->flags&~(uint64_t)ARITH)|sn_szp(r,bits)|(r<a?CF:0)|
        (((a^b^r)&16)?AF:0)|((~(a^b)&(a^r)&s)?OF:0);
    c->defined_flags|=ARITH;return r;
}
SN_INLINE uint64_t sn_sub(SeNt *c,uint64_t a,uint64_t b,unsigned bits) {
    uint64_t m=sn_mask(bits),s=UINT64_C(1)<<(bits-1); a&=m;b&=m;
    uint64_t r=(a-b)&m;
    c->flags=(c->flags&~(uint64_t)ARITH)|sn_szp(r,bits)|(a<b?CF:0)|
        (((a^b^r)&16)?AF:0)|(((a^b)&(a^r)&s)?OF:0);
    c->defined_flags|=ARITH;return r;
}
SN_INLINE uint64_t sn_carry(SeNt *c,uint64_t a,uint64_t b,unsigned bits,int subtract) {
    uint64_t m=sn_mask(bits),s=UINT64_C(1)<<(bits-1),carry=c->flags&CF;a&=m;b&=m;
    unsigned __int128 wide_b=(unsigned __int128)b+carry;
    unsigned __int128 wide=subtract?(unsigned __int128)a-wide_b:(unsigned __int128)a+wide_b;
    uint64_t r=(uint64_t)wide&m;
    int cf=subtract?(unsigned __int128)a<wide_b:!!(wide>>bits);
    int of=subtract?!!((a^b)&(a^r)&s):!!(~(a^b)&(a^r)&s);
    c->flags=(c->flags&~(uint64_t)ARITH)|sn_szp(r,bits)|(cf?CF:0)|
        (((a^b^r)&16)?AF:0)|(of?OF:0);c->defined_flags|=ARITH;return r;
}
SN_INLINE uint64_t sn_logic(SeNt *c,uint64_t r,unsigned bits) {
    r &= sn_mask(bits);
    c->flags=(c->flags&~(uint64_t)ARITH)|sn_szp(r,bits);
    c->defined_flags=(c->defined_flags|ARITH)&~(uint64_t)AF;return r;
}
SN_INLINE uint64_t sn_incdec(SeNt *c,uint64_t a,unsigned bits,int dec) {
    uint64_t cf=c->flags&CF,known=c->defined_flags&CF;
    uint64_t r=dec?sn_sub(c,a,1,bits):sn_add(c,a,1,bits);
    c->flags=(c->flags&~(uint64_t)CF)|cf;
    c->defined_flags=(c->defined_flags&~(uint64_t)CF)|known;return r;
}
SN_INLINE uint64_t sn_shift(SeNt *c,uint64_t a,uint64_t count,unsigned bits,int kind) {
    count&=(bits==64?63:31); a &= sn_mask(bits); if(!count)return a;
    uint64_t r=0,carry=0;
    if(count<bits){
        r=kind==0?(a<<count)&sn_mask(bits):a>>count;
        if(kind==2&&(a&(UINT64_C(1)<<(bits-1))))r|=sn_mask(bits)^sn_mask(bits-count);
        carry=kind==0?((a>>(bits-count))&1):((a>>(count-1))&1);
    }else{
        if(kind==2&&(a&(UINT64_C(1)<<(bits-1))))r=sn_mask(bits);
        if(count==bits)carry=kind==0?(a&1):(a>>(bits-1));
        else if(kind==2)carry=(a>>(bits-1));
    }
    uint64_t overflow=kind==0?(((r>>(bits-1))^carry)&1):kind==1?(a>>(bits-1)):0;
    c->flags=(c->flags&~(uint64_t)ARITH)|sn_szp(r,bits)|carry|(overflow?OF:0);
    c->defined_flags=(c->defined_flags|ARITH)&~(uint64_t)AF;
    if(count!=1)c->defined_flags&=~(uint64_t)OF;
    if(count>=bits&&kind!=2)c->defined_flags&=~(uint64_t)CF;
    return r;
}
SN_INLINE uint64_t sn_rotate(SeNt *c,uint64_t a,uint64_t count,unsigned bits,int right){
    unsigned masked=(unsigned)(count&(bits==64?63:31)),n=masked%bits;
    a&=sn_mask(bits);if(!masked)return a;
    uint64_t r=a;
    if(n)r=right?((a>>n)|(a<<(bits-n)))&sn_mask(bits):((a<<n)|(a>>(bits-n)))&sn_mask(bits);
    uint64_t carry=right?(r>>(bits-1)):(r&1);
    c->flags=(c->flags&~(uint64_t)CF)|carry;c->defined_flags|=CF;
    if(masked==1){
        uint64_t overflow=right?((r>>(bits-1))^(r>>(bits-2))):((r>>(bits-1))^carry);
        c->flags=(c->flags&~(uint64_t)OF)|((overflow&1)?OF:0);c->defined_flags|=OF;
    }else c->defined_flags&=~(uint64_t)OF;
    return r;
}
SN_INLINE int sn_cond(SeNt *c,unsigned condition) {
    int cf=!!(c->flags&CF),zf=!!(c->flags&ZF),sf=!!(c->flags&SF),of=!!(c->flags&OF),pf=!!(c->flags&PF);
    switch(condition){case 0:return of;case 1:return !of;case 2:return cf;case 3:return !cf;
    case 4:return zf;case 5:return !zf;case 6:return cf||zf;case 7:return !cf&&!zf;
    case 8:return sf;case 9:return !sf;case 10:return pf;case 11:return !pf;
    case 12:return sf!=of;case 13:return sf==of;case 14:return zf||(sf!=of);case 15:return !zf&&(sf==of);}
    return 0;
}
SN_INLINE uint64_t sn_imul(SeNt *c,uint64_t a,uint64_t b,unsigned bits) {
    __int128 sa=(__int128)(int64_t)sn_sext(a,bits),sb=(__int128)(int64_t)sn_sext(b,bits);
    __int128 p=sa*sb; uint64_t r=(uint64_t)p&sn_mask(bits);
    int overflow=p!=(__int128)(int64_t)sn_sext(r,bits);
    c->flags=(c->flags&~(uint64_t)(CF|OF))|(overflow?(CF|OF):0);
    c->defined_flags=(c->defined_flags&~(uint64_t)ARITH)|CF|OF;return r;
}
SN_INLINE int sn_div(SeNt *c,uint64_t divisor,unsigned bits){
    if(c->error)return c->error;
    divisor&=sn_mask(bits);
    uint64_t low=sn_reg(c,0,bits,0),high=bits==8?sn_reg(c,0,8,8):sn_reg(c,2,bits,0);
    if(!divisor||high>=divisor)return c->error=SE_TRAP;
    unsigned __int128 dividend=((unsigned __int128)high<<bits)|low;
    uint64_t quotient=(uint64_t)(dividend/divisor),remainder=(uint64_t)(dividend%divisor);
    if(bits==8){sn_put(c,0,8,0,quotient);sn_put(c,0,8,8,remainder);}
    else{sn_put(c,0,bits,0,quotient);sn_put(c,2,bits,0,remainder);}
    c->defined_flags&=~(uint64_t)ARITH;return SE_OK;
}
SN_INLINE int sn_idiv(SeNt *c,uint64_t divisor,unsigned bits){
 if(c->error)return c->error;if(bits!=32&&bits!=64)return c->error=SE_TARGET;
 uint64_t mask=sn_mask(bits),low=sn_reg(c,0,bits,0),high=sn_reg(c,2,bits,0);divisor&=mask;
 if(!divisor)return c->error=SE_TRAP;unsigned negative=(unsigned)(high>>(bits-1)),divisor_negative=(unsigned)(divisor>>(bits-1));
 unsigned __int128 wide=((unsigned __int128)high<<bits)|low,wide_mask=bits==64?~(unsigned __int128)0:(((unsigned __int128)1<<(2*bits))-1);
 unsigned __int128 magnitude=negative?((~wide)+1)&wide_mask:wide;
 uint64_t denominator=divisor_negative?(0-divisor)&mask:divisor;unsigned sign=negative^divisor_negative;
 unsigned __int128 quotient=magnitude/denominator,remainder=magnitude%denominator,limit=((unsigned __int128)1<<(bits-1))-(sign?0:1);
 if(quotient>limit)return c->error=SE_TRAP;
 sn_put(c,0,bits,0,sign?0-(uint64_t)quotient:(uint64_t)quotient);sn_put(c,2,bits,0,negative?0-(uint64_t)remainder:(uint64_t)remainder);c->defined_flags&=~(uint64_t)ARITH;return SE_OK;
}
SN_INLINE int sn_mul32(SeNt *c,uint32_t source){
    if(c->error)return c->error;
    uint64_t product=(uint64_t)(uint32_t)c->r[0]*source;
    c->r[0]=(uint32_t)product;c->r[2]=(uint32_t)(product>>32);
    c->flags=(c->flags&~(uint64_t)(CF|OF))|(c->r[2]?(CF|OF):0);
    c->defined_flags=(c->defined_flags&~(uint64_t)ARITH)|CF|OF;
    return SE_OK;
}
SN_INLINE int sn_mul64(SeNt *c,uint64_t source){
    if(c->error)return c->error;
    unsigned __int128 product=(unsigned __int128)c->r[0]*source;
    c->r[0]=(uint64_t)product;c->r[2]=(uint64_t)(product>>64);
    c->flags=(c->flags&~(uint64_t)(CF|OF))|(c->r[2]?(CF|OF):0);
    c->defined_flags=(c->defined_flags&~(uint64_t)ARITH)|CF|OF;
    return SE_OK;
}
SN_INLINE int sn_imul1(SeNt *c,uint64_t source,unsigned bits){
    if(c->error)return c->error;
    int overflow;
    if(bits==64){__int128 p=(__int128)(int64_t)c->r[0]*(int64_t)source;c->r[0]=(uint64_t)p;c->r[2]=(uint64_t)((unsigned __int128)p>>64);overflow=p!=(__int128)(int64_t)c->r[0];}
    else{int64_t p=(int64_t)(int32_t)(uint32_t)c->r[0]*(int32_t)(uint32_t)source;c->r[0]=(uint32_t)p;c->r[2]=(uint32_t)((uint64_t)p>>32);overflow=p!=(int64_t)(int32_t)p;}
    c->flags=(c->flags&~(uint64_t)(CF|OF))|(overflow?(CF|OF):0);
    c->defined_flags=(c->defined_flags&~(uint64_t)ARITH)|CF|OF;
    return SE_OK;
}
SN_INLINE uint64_t sn_bsr(SeNt *c,uint64_t source){
    c->flags=(c->flags&~(uint64_t)ZF)|(source?0:ZF);
    c->defined_flags=(c->defined_flags&~(uint64_t)ARITH)|ZF;
    return source?63u-(unsigned)__builtin_clzll(source):0;
}
SN_INLINE uint64_t sn_bsf(SeNt *c,uint64_t source){
    c->flags=(c->flags&~(uint64_t)ZF)|(source?0:ZF);
    c->defined_flags=(c->defined_flags&~(uint64_t)ARITH)|ZF;
    return source?(unsigned)__builtin_ctzll(source):0;
}
SN_INLINE int sn_pause(SeNt *c){
#if defined(__x86_64__)
    __asm__ volatile("pause" ::: "memory");
#elif defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#else
    return c->error=SE_TARGET;
#endif
    return c->error;
}
SN_INLINE int sn_fence(SeNt *c,int full){
#if defined(__x86_64__)
    if(full==1)__asm__ volatile("mfence" ::: "memory");
    else if(full==2)__asm__ volatile("sfence" ::: "memory");
    else __asm__ volatile("lfence" ::: "memory");
#elif defined(__aarch64__)
    if(full==1)__asm__ volatile("dmb ish" ::: "memory");
    else if(full==2)__asm__ volatile("dmb ishst" ::: "memory");
    else __asm__ volatile("dsb ish\n\tisb" ::: "memory");
#else
    return c->error=SE_TARGET;
#endif
    return c->error;
}
SN_INLINE int sn_rep_stos16(SeNt *c){
    if(c->error)return c->error;
    while(c->r[1]){
        sn_store(c,c->r[7],(uint16_t)c->r[0],2);if(c->error)return c->error;
        --c->r[1];if(c->flags&UINT64_C(0x400))c->r[7]-=2;else c->r[7]+=2;
        if(++c->steps>c->step_limit)return c->error=SE_STEPS;
    }
    return SE_OK;
}
SN_INLINE int sn_rep_stos32(SeNt *c){
    if(c->error)return c->error;
    while(c->r[1]){
        sn_store(c,c->r[7],(uint32_t)c->r[0],4);if(c->error)return c->error;
        --c->r[1];if(c->flags&UINT64_C(0x400))c->r[7]-=4;else c->r[7]+=4;
        if(++c->steps>c->step_limit)return c->error=SE_STEPS;
    }
    return SE_OK;
}
SN_INLINE int sn_rep_stos64(SeNt *c){
    if(c->error)return c->error;
    while(c->r[1]){
        sn_store(c,c->r[7],c->r[0],8);if(c->error)return c->error;
        --c->r[1];if(c->flags&UINT64_C(0x400))c->r[7]-=8;else c->r[7]+=8;
        if(++c->steps>c->step_limit)return c->error=SE_STEPS;
    }
    return SE_OK;
}
#if defined(__clang__)
#define SN_FP_PRAGMA _Pragma("clang fp contract(off)")
#else
#define SN_FP_PRAGMA
#endif
SN_INLINE float sn_f32(uint64_t x){uint32_t y=(uint32_t)x;float f;memcpy(&f,&y,4);return f;}
SN_INLINE uint64_t sn_u32(float f){uint32_t x;memcpy(&x,&f,4);return x;}
SN_INLINE double sn_f64(uint64_t x){double f;memcpy(&f,&x,8);return f;}
SN_INLINE uint64_t sn_u64(double f){uint64_t x;memcpy(&x,&f,8);return x;}
/* Default mode: reserved bits clear, all six exceptions masked, RN, DAZ=FTZ=0 (sticky bits ignored). */
SN_INLINE int sn_fp_mode_ok(const SeNt *c){return (c->mxcsr&UINT32_C(0xffffffc0))==UINT32_C(0x1f80);}
/* Exact slow path: SoftFloat on the real SeCpu with the NT mode; sticky changes are discarded. Values
 * in, values out: the address of the local SeNt image must never escape. */
typedef struct { uint64_t out; int rc; } SnFpSlow64;
__attribute__((noinline,cold)) static SnFpSlow64 sn_fp_scalar_slow(SeCpu *C,unsigned op,uint64_t a,uint64_t b,uint32_t mxcsr){
    SnFpSlow64 r={0,0};uint32_t saved=C->mxcsr;int saved_error=C->error;C->mxcsr=mxcsr;C->error=0;
    r.rc=se_fp_scalar(C,op,a,b,&r.out);C->error=saved_error;C->mxcsr=saved;return r;
}
SN_INLINE int sn_fp_scalar(SeNt *c,unsigned op,uint64_t a,uint64_t b,uint64_t *out){
SN_FP_PRAGMA
    if(__builtin_expect(c->error,0))return c->error;
    if(__builtin_expect(sn_fp_mode_ok(c),1)){
        uint64_t r=0;int slow=0;
        switch(op){
        case SE_FP_ADD32:{float x=sn_f32(a)+sn_f32(b);r=sn_u32(x);slow=x!=x;break;}
        case SE_FP_SUB32:{float x=sn_f32(a)-sn_f32(b);r=sn_u32(x);slow=x!=x;break;}
        case SE_FP_MUL32:{float x=sn_f32(a)*sn_f32(b);r=sn_u32(x);slow=x!=x;break;}
        case SE_FP_DIV32:{float x=sn_f32(a)/sn_f32(b);r=sn_u32(x);slow=x!=x;break;}
        case SE_FP_SQRT32:{float x=__builtin_sqrtf(sn_f32(a));r=sn_u32(x);slow=x!=x;break;}
        case SE_FP_ADD64:{double x=sn_f64(a)+sn_f64(b);r=sn_u64(x);slow=x!=x;break;}
        case SE_FP_SUB64:{double x=sn_f64(a)-sn_f64(b);r=sn_u64(x);slow=x!=x;break;}
        case SE_FP_MUL64:{double x=sn_f64(a)*sn_f64(b);r=sn_u64(x);slow=x!=x;break;}
        case SE_FP_DIV64:{double x=sn_f64(a)/sn_f64(b);r=sn_u64(x);slow=x!=x;break;}
        case SE_FP_F32_F64:{float x=sn_f32(a);slow=x!=x;r=sn_u64((double)x);break;}
        case SE_FP_F64_F32:{double x=sn_f64(a);slow=x!=x;r=sn_u32((float)x);break;}
        case SE_FP_I32_F32:{int32_t i=(int32_t)(uint32_t)a;r=sn_u32((float)i);break;}
        case SE_FP_I64_F32:{int64_t i;memcpy(&i,&a,8);r=sn_u32((float)i);break;}
        case SE_FP_I64_F64:{int64_t i;memcpy(&i,&a,8);r=sn_u64((double)i);break;}
        /* x86 integer indefinite for NaN/out of range (comparisons with NaN are false). */
        case SE_FP_F32_I32_TRUNC:{float x=sn_f32(a);r=(x>-2147483904.0f&&x<2147483648.0f)?(uint32_t)(int32_t)x:UINT32_C(0x80000000);break;}
        case SE_FP_F32_I32_ROUND:{float x=__builtin_rintf(sn_f32(a));r=(x>=-2147483648.0f&&x<2147483648.0f)?(uint32_t)(int32_t)x:UINT32_C(0x80000000);break;}
        case SE_FP_F32_I64_TRUNC:{float x=sn_f32(a);r=(x>-9223373136366403584.0f&&x<9223372036854775808.0f)?(uint64_t)(int64_t)x:UINT64_C(0x8000000000000000);break;}
        case SE_FP_F64_I32_TRUNC:{double x=sn_f64(a);r=(x>-2147483649.0&&x<2147483648.0)?(uint32_t)(int32_t)x:UINT32_C(0x80000000);break;}
        case SE_FP_F64_I64_TRUNC:{double x=sn_f64(a);r=(x>-9223372036854777856.0&&x<9223372036854775808.0)?(uint64_t)(int64_t)x:UINT64_C(0x8000000000000000);break;}
        default:slow=1;break;
        }
        if(__builtin_expect(!slow,1)){*out=r;return SE_OK;}
    }
    SnFpSlow64 s=sn_fp_scalar_slow(c->C,op,a,b,c->mxcsr);
    if(s.rc){c->error=s.rc;return s.rc;}*out=s.out;return SE_OK;
}

SN_INLINE int sn_fp_compare_x(SeNt *c,uint64_t a,uint64_t b,unsigned bits,int signal_qnan){
 if(c->error)return c->error;
 if(c->mxcsr&UINT32_C(0xffff0000))return c->error=SE_TRAP;
 const uint64_t sign=UINT64_C(1)<<(bits-1),magnitude=sign-1;
 const uint64_t inf=bits==64?UINT64_C(0x7ff0000000000000):UINT64_C(0x7f800000);
 const uint64_t quiet=bits==64?UINT64_C(0x0008000000000000):UINT64_C(0x00400000);
 const uint64_t smallest=bits==64?UINT64_C(0x0010000000000000):UINT64_C(0x00800000);
 uint64_t aa=a&magnitude,bb=b&magnitude;uint32_t raise=0;unsigned flags;
 int an=aa>inf,bn=bb>inf;
 if(an||bn){
  int snan=(an&&!(a&quiet))||(bn&&!(b&quiet));
  if(snan||signal_qnan)raise=1;
  flags=ZF|PF|CF;
 }else{
  if((aa&&aa<smallest)||(bb&&bb<smallest)){
   if(c->mxcsr&0x40){if(aa<smallest){a&=sign;aa=0;}if(bb<smallest){b&=sign;bb=0;}}
   else raise=2;
  }
  if(a==b||(!aa&&!bb))flags=ZF;
  else if((a^b)&sign)flags=(a&sign)?CF:0;
  else flags=((a&sign)?a>b:a<b)?CF:0;
 }
 if((raise&1)&&!(c->mxcsr&0x80))return c->error=SE_TRAP;
 if((raise&2)&&!(c->mxcsr&0x100))return c->error=SE_TRAP;
 c->mxcsr|=raise;c->flags=(c->flags&~(uint64_t)ARITH)|flags;c->defined_flags|=ARITH;return SE_OK;
}
SN_INLINE int sn_minmaxss_x(SeNt *c,uint32_t a,uint32_t b,unsigned minimum,uint32_t*out){
 if(c->error)return c->error;
 if(!out||minimum>1)return c->error=SE_TARGET;
 if(c->mxcsr&UINT32_C(0xffff0000))return c->error=SE_TRAP;
 uint32_t raise=0;
 if(c->mxcsr&0x40){if(!(a&UINT32_C(0x7f800000)))a&=UINT32_C(0x80000000);if(!(b&UINT32_C(0x7f800000)))b&=UINT32_C(0x80000000);}
 uint32_t aa=a&UINT32_C(0x7fffffff),bb=b&UINT32_C(0x7fffffff),result;
 if(aa>UINT32_C(0x7f800000)||bb>UINT32_C(0x7f800000)){raise=1;result=b;}
 else{
  if((aa&&aa<UINT32_C(0x800000))||(bb&&bb<UINT32_C(0x800000)))raise=2;
  if(a==b||(!aa&&!bb))result=b;
  else{int less=((a^b)&UINT32_C(0x80000000))?!!(a>>31):((a>>31)?a>b:a<b);result=minimum?(less?a:b):(less?b:a);}
 }
 if(raise&~(c->mxcsr>>7))return c->error=SE_TRAP;
 c->mxcsr|=raise;*out=result;return SE_OK;
}
SN_INLINE int sn_divss_x(SeNt *c,uint32_t a,uint32_t b,uint32_t *result){
    if(c->error)return c->error;
    uint32_t aa=a&UINT32_C(0x7fffffff),bb=b&UINT32_C(0x7fffffff);
    if(c->mxcsr&UINT32_C(0xffff0000))return c->error=SE_TRAP;
    if(bb<UINT32_C(0x00800000)||bb>=UINT32_C(0x7f800000)||(aa&&aa<UINT32_C(0x00800000))||aa>=UINT32_C(0x7f800000)){
        uint64_t q;if(sn_fp_scalar(c,SE_FP_DIV32,a,b,&q))return c->error;*result=(uint32_t)q;return SE_OK;
    }
    uint32_t sign=(a^b)&UINT32_C(0x80000000);
    if(!aa){*result=sign;return SE_OK;}
    uint32_t ma=(a&UINT32_C(0x007fffff))|UINT32_C(0x00800000);
    uint32_t mb=(b&UINT32_C(0x007fffff))|UINT32_C(0x00800000);
    int exponent=(int)(aa>>23)-(int)(bb>>23);
    unsigned shift=23;
    if(ma<mb){--exponent;++shift;}
    /* Pre-rounding underflow/overflow: full profile (UE/OE/denormal results). */
    if(exponent < -126 || exponent > 127){uint64_t q;if(sn_fp_scalar(c,SE_FP_DIV32,a,b,&q))return c->error;*result=(uint32_t)q;return SE_OK;}
    uint64_t numerator=(uint64_t)ma<<shift;
    uint32_t quotient=(uint32_t)(numerator/mb),remainder=(uint32_t)(numerator%mb);
    unsigned mode=(c->mxcsr>>13)&3,increment=0;
    if(remainder){
        if(!(c->mxcsr&(1u<<12)))return c->error=SE_TRAP;
        if(!mode)increment=2u*remainder>mb||(2u*remainder==mb&&(quotient&1));
        else if(mode==1)increment=!!sign;
        else if(mode==2)increment=!sign;
    }
    quotient+=increment;
    if(quotient==UINT32_C(0x01000000)){quotient>>=1;++exponent;}
    if(exponent>127){uint64_t q;if(sn_fp_scalar(c,SE_FP_DIV32,a,b,&q))return c->error;*result=(uint32_t)q;return SE_OK;}
    *result=sign|((uint32_t)(exponent+127)<<23)|(quotient&UINT32_C(0x007fffff));
    if(remainder)c->mxcsr|=1u<<5;
    return SE_OK;
}
/* Cold exact paths on a private SeNt (values in/out; the caller's image never escapes). */
typedef struct { int rc; uint64_t flags; } SnCmpSlow64;
typedef struct { int rc; uint32_t out; } SnMinMaxSlow64;
__attribute__((noinline,cold)) static SnCmpSlow64 sn_fp_compare_slow(uint64_t a,uint64_t b,unsigned bits,int signal_qnan,uint32_t mxcsr,uint64_t flags){
    SeNt t;memset(&t,0,sizeof t);t.mxcsr=mxcsr;t.flags=flags;SnCmpSlow64 r;r.rc=sn_fp_compare_x(&t,a,b,bits,signal_qnan);r.flags=t.flags;return r;
}
__attribute__((noinline,cold)) static SnMinMaxSlow64 sn_minmaxss_slow(uint32_t a,uint32_t b,unsigned minimum,uint32_t mxcsr){
    SeNt t;memset(&t,0,sizeof t);t.mxcsr=mxcsr;SnMinMaxSlow64 r={0,0};r.rc=sn_minmaxss_x(&t,a,b,minimum,&r.out);return r;
}
/* COMISS/UCOMISS/COMISD/UCOMISD: ZF|PF|CF unordered, ZF equal (+0==-0), CF less, OF/SF/AF clear. */
SN_INLINE int sn_fp_compare(SeNt *c,uint64_t a,uint64_t b,unsigned bits,int signal_qnan){
    if(__builtin_expect(c->error,0))return c->error;
    if(__builtin_expect(sn_fp_mode_ok(c),1)){
        unsigned f;
        if(bits==32){float x=sn_f32(a),y=sn_f32(b);f=(x!=x||y!=y)?(ZF|PF|CF):x==y?ZF:x<y?CF:0;}
        else{double x=sn_f64(a),y=sn_f64(b);f=(x!=x||y!=y)?(ZF|PF|CF):x==y?ZF:x<y?CF:0;}
        c->flags=(c->flags&~(uint64_t)ARITH)|f;c->defined_flags|=ARITH;return SE_OK;
    }
    SnCmpSlow64 r=sn_fp_compare_slow(a,b,bits,signal_qnan,c->mxcsr,c->flags&~(uint64_t)ARITH);
    if(r.rc){c->error=r.rc;return r.rc;}c->flags=r.flags;c->defined_flags|=ARITH;return SE_OK;
}
SN_INLINE int sn_ucomiss(SeNt*c,uint32_t a,uint32_t b){return sn_fp_compare(c,a,b,32,0);}
SN_INLINE int sn_comiss(SeNt*c,uint32_t a,uint32_t b){return sn_fp_compare(c,a,b,32,1);}
SN_INLINE int sn_ucomisd(SeNt*c,uint64_t a,uint64_t b){return sn_fp_compare(c,a,b,64,0);}
SN_INLINE int sn_comisd(SeNt*c,uint64_t a,uint64_t b){return sn_fp_compare(c,a,b,64,1);}
/* MINSS/MAXSS: first operand only when strictly less/greater, else the second (NaN, +-0). */
SN_INLINE int sn_minmaxss(SeNt*c,uint32_t a,uint32_t b,unsigned minimum,uint32_t*out){
    if(__builtin_expect(c->error,0))return c->error;
    if(__builtin_expect(sn_fp_mode_ok(c),1)){float x=sn_f32(a),y=sn_f32(b);*out=(minimum?x<y:x>y)?a:b;return SE_OK;}
    SnMinMaxSlow64 r=sn_minmaxss_slow(a,b,minimum,c->mxcsr);
    if(r.rc){c->error=r.rc;return r.rc;}*out=r.out;return SE_OK;
}
SN_INLINE int sn_divss(SeNt *c,uint32_t a,uint32_t b,uint32_t *result){
    uint64_t q;int rc=sn_fp_scalar(c,SE_FP_DIV32,a,b,&q);if(rc)return rc;*result=(uint32_t)q;return SE_OK;
}

/* ---- NT runtime glue (shared by every generated unit; defined in native_tier_rt64.c) ---- */
/* Non-local / mismatched return: same semantics as an se_ret prediction miss. */
int nt_bubble64(SeCpu *C,int rc,uint64_t resume);
/* A callee/import/slow statement returned 0 but left C->error set: Tier-0 stops at its next instruction
 * boundary (se_step); NT stops here (logged once per site class). */
int nt_error64(SeCpu *C,uint64_t pc);
/* Tail transfer to a non-NT target: nested dispatch with the activation's return prediction
 * (guest return address at the entry RSP rsp0, RSP after return rsp0+8). */
int nt_tail_dispatch64(SeCpu *C,uint64_t target,uint64_t rsp0);
/* Non-NT calls from NT code: the exact se_call protocol, plus a bounded log of error results and
 * resume mismatches (device arm N2c: a silent SE_TARGET inside an NT call chain). */
int nt_se_call64(SeCpu *C,uint64_t target,uint64_t resume);
/* R21 ntbridge1: bridge-bank direct call-out (opt-in generator flag --bridge-direct). The driver
 * installs ONE entry (se64_nt_set_bridge_call64) at arming, exactly like the import table; a call
 * site whose runtime target lies in a D3D11/DXGI bridge thunk bank asks it to run the call. The
 * entry performs the complete nt_se_call64/nt_tail_dispatch64 protocol with the dispatcher's
 * bridge route semantics (d3dtf gate+route) instead of the generic dispatch chain; anything it
 * does not serve comes back as "not served" and the site takes the unchanged se_call chain.
 * SE_NTBRIDGE_FALLBACK64 is the entry's private "not served" marker: it is not a guest-visible
 * status and never escapes either side. */
#define SE_NTBRIDGE_FALLBACK64 (-2147483647-1)
/* the arming-time handoff target (the driver dlsym's this like the import-table setter); the
 * entry itself is an exported data symbol the generated sites load directly (no wrapper hop) */
/* typedef form on purpose: nt_import_threads64.py's global-declaration scan misread the inline
 * function-pointer declarator as a global named uint64_t (147 import rows lost turn-free, 2026-11-15) */
typedef int (*SeNtBridgeFn64)(SeCpu *, uint64_t, uint64_t, uint64_t);
int se64_nt_set_bridge_call64(SeNtBridgeFn64 fn);
extern SeNtBridgeFn64 volatile se64_nt_bridge_fn64;
/* Bridge thunk banks (d3d11/guest_slots.h): [0x7005000000,0x7006004000) covers the d3d11 bank
 * (0x1000000) plus the CONTIGUOUS dxgi bank (0x4000); [0x700a000000,0x7011000000) is overflow
 * bank 1 (objects 4096..32767) and [0x7030000000,0x7038000000) is overflow bank 2 (32768..65535),
 * cleanly avoiding WinHTTP (0x7012) and SKSE (0x7020). Misaligned or unclassified targets inside
 * these ranges are rejected by the driver entry's own classify (fail closed to the generic chain). */
SN_INLINE int se64_nt_bridge_range64(uint64_t t){
    return (t-UINT64_C(0x7005000000)<UINT64_C(0x1004000))||(t-UINT64_C(0x700a000000)<UINT64_C(0x7000000))||(t-UINT64_C(0x7030000000)<UINT64_C(0x8000000));
}
#define se_call(c_,t_,r_) nt_se_call64((c_),(t_),(r_))
/* Cooperative scheduling at loop back-edges (plan 4.10): NT code has no per-instruction safepoint. The back-edge
 * charges the loop's instruction count to C->steps (approximate step accounting) and enters the existing
 * scheduler safepoint only when the turn deadline passed; no guest state is published (the activation's
 * locals simply stay in this host frame while the thread waits for the turn). */
#include "execution_state64.h"
int nt_poll_slow64(SeCpu *C);
SN_INLINE int nt_poll64(SeCpu *C,unsigned k){
    C->steps+=k;
    const SeExecutionTurn *t=(const SeExecutionTurn*)C->execution_context;
    if(__builtin_expect(t&&(t->parallel||C->steps<t->next_yield)&&C->steps<=C->step_limit,1))return 0;
    return nt_poll_slow64(C);
}
/* Explicit stop at an NT instruction (diagnostic rip; registers of the NT activation are not published). */
__attribute__((cold)) static inline int nt_stop64(SeCpu *C,uint64_t pc,int code){C->rip=pc;C->error=code?code:SE_TARGET;return C->error;}
#if defined(__clang__)
#define NT_MUSTTAIL __attribute__((musttail))
#else
#define NT_MUSTTAIL
#endif
#ifndef NT_FN
#define NT_FN
#endif
#define NT_LIKELY(x) __builtin_expect(!!(x),1)
#define NT_UNLIKELY(x) __builtin_expect(!!(x),0)
/* R21 ntbridge1 site helper: 1 = served (*rc_out = the callee result; the stack/prediction
 * protocol is already finished exactly like se_call's / nt_tail_dispatch64's), 0 = not served
 * (guest state untouched: the site takes the unchanged se_call / nt_tail_dispatch64 chain).
 * Inlined into every --bridge-direct site: one acquire load of the exported entry pointer the
 * driver's arming handoff installed (se64_nt_set_bridge_call64), no wrapper hop. */
SN_INLINE int se64_nt_bridge_try64(SeCpu *C, uint64_t target, uint64_t resume, uint64_t rsp0, int *rc_out) {
    SeNtBridgeFn64 fn = __atomic_load_n(&se64_nt_bridge_fn64, __ATOMIC_ACQUIRE);
    if (NT_UNLIKELY(!fn)) return 0;
    int rc = fn(C, target, resume, rsp0);
    if (rc == SE_NTBRIDGE_FALLBACK64) return 0;
    *rc_out = rc;
    return 1;
}
/* Indirect call targets (plan 4.5): one uint32 per 16 bytes of the NT entry range -> 1 + index of the first
 * entry in that bucket (0 = none); exact address check, a second entry in the same bucket is checked too.
 * Miss = not an NT entry (or a rare 3+ entry bucket) -> the existing se_call/dispatch route. */
typedef int (*SeNtFn64)(SeCpu*);
extern const uint32_t se_nt_bucket64[] __attribute__((visibility("hidden")));
extern const uint64_t se_nt_entry_addr64[] __attribute__((visibility("hidden")));
extern const SeNtFn64 se_nt_entry_fn64[] __attribute__((visibility("hidden")));
extern const uint64_t se_nt_bucket_lo64 __attribute__((visibility("hidden")));
extern const uint64_t se_nt_bucket_count64 __attribute__((visibility("hidden")));
extern const uint32_t se_nt_fn_count64 __attribute__((visibility("hidden")));
SN_INLINE SeNtFn64 nt_lookup_fast64(uint64_t t){
    uint64_t k=(t-se_nt_bucket_lo64)>>4;
    if(NT_UNLIKELY(k>=se_nt_bucket_count64))return 0;
    uint32_t i=se_nt_bucket64[k];
    if(!i)return 0;
    if(se_nt_entry_addr64[i-1]==t)return se_nt_entry_fn64[i-1];
    if(i<se_nt_fn_count64&&se_nt_entry_addr64[i]==t)return se_nt_entry_fn64[i];
    return 0;
}
#ifdef __cplusplus
}
#endif
#endif
