/* Instruction-sequence litmus TU for check_nt_tsoacq64.py: every function is one litmus
 * thread (or ordering probe) written with the GENERATED header's sn_load/sn_store/
 * sn_vload/sn_vstore, compiled -O2 for aarch64; the check disassembles each function and
 * demands the guest accesses appear as ordered forms (LDAPR/LDAPUR loads, STLR/STLUR
 * stores) in PROGRAM order where x86-TSO forbids reordering (MP, LB, 2+2W, 16B halves,
 * around call-outs and fences). No game bytes. */
#include "runtime.h"
#include "native_tier64.h"
#define X(a) ((uint64_t)(uintptr_t)(a))
extern void lit_callout(void);
uint64_t lit_sink[8];
/* MP writer / reader (forbidden: r1=1,r2=0) */
void lit_mp_w(uint64_t *x, uint64_t *y){sn_store(0,X(x),1,8);sn_store(0,X(y),1,8);}
uint64_t lit_mp_r(uint64_t *x, uint64_t *y){uint64_t f=sn_load(0,X(y),8);uint64_t d=sn_load(0,X(x),8);return f*2+d;}
/* SB (allowed): only ordered forms required */
uint64_t lit_sb(uint64_t *x, uint64_t *y){sn_store(0,X(x),1,8);return sn_load(0,X(y),8);}
/* LB (forbidden: both loads see 1): load must stay before the store */
void lit_lb(uint64_t *x, uint64_t *y){uint64_t r=sn_load(0,X(y),8);sn_store(0,X(x),1,8);lit_sink[0]=r;}
/* 2+2W writer: stores in order */
void lit_22w(uint64_t *x, uint64_t *y){sn_store(0,X(x),1,8);sn_store(0,X(y),2,8);}
/* widths: byte/half/word load then store */
uint64_t lit_widths(uint8_t *p){uint64_t a=sn_load(0,X(p),1);uint64_t b=sn_load(0,X(p+2),2);uint64_t c=sn_load(0,X(p+4),4);
    sn_store(0,X(p+8),a,1);sn_store(0,X(p+10),b,2);sn_store(0,X(p+12),c,4);return a+b+c;}
/* offsets (LDAPUR/STLUR when FEAT_LRCPC2 is enabled) */
uint64_t lit_off(uint64_t *p){uint64_t a=sn_load(0,X(p+3),8);sn_store(0,X(p+5),a,8);return a;}
/* 16-byte vector access: both halves ordered, lo before hi */
void lit_v16(uint8_t *s, uint8_t *d){uint8_t v[16];sn_vload(0,X(s),v,16);sn_vstore(0,X(d),v,16);}
/* call-out between a store and a load: neither may cross the call */
uint64_t lit_call(uint64_t *x, uint64_t *y){sn_store(0,X(x),1,8);lit_callout();return sn_load(0,X(y),8);}
/* MFENCE between store and load: dmb ish between them */
uint64_t lit_fence(SeCpu *c, uint64_t *x, uint64_t *y){sn_store(0,X(x),1,8);se_fence(c,1);return sn_load(0,X(y),8);}
/* non-atomic locals around ordered accesses must not drag guest accesses out of order */
uint64_t lit_mix(uint64_t *x, uint64_t *y, uint64_t *loc){loc[0]=7;uint64_t a=sn_load(0,X(x),8);loc[1]=a;sn_store(0,X(y),a,8);loc[2]=a+1;return loc[0];}
