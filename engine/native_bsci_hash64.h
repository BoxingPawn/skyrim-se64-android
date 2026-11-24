/* Opt-in native route for the exact original BSTCaseInsensitiveStringMap
 * case-insensitive string hash at guest 0x140142480 (83 bytes, 0x140142480..
 * 0x1401424d4). The routine is a pure library leaf: it reads the bucket count
 * dword at [this+8], folds every key byte through the unchanged accepted
 * UCRT "C"-locale tolower import contract (SE_CRT_TOLOWER), accumulates
 * h = h*0x21 + (signed char)fold(byte) with 32-bit wrap, then divides h
 * by the bucket count and returns the remainder. No import replacement, no
 * game state, no locale assumption beyond the established startup C locale.
 *
 * Call sites stay unchanged: when the opt-in is disabled (default) or the
 * preflight rejects (bytes outside the tolower contract, zero bucket count,
 * missing NUL, insufficient step budget, unbacked regions, observers), the
 * caller falls back to the ordinary translated/lifted body with no state
 * touched. Reproducing the function call also reproduces its measurable
 * side effects exactly: the two caller-shadow-space saves at [rsp+8]/[rsp+0x10],
 * the rax/rdx quotient/remainder registers, the restored rbx/rsi/rdi, the
 * untouched caller rcx (matching the accepted typed-import contract for
 * tolower, which does not model rcx clobbering), and the flag state of the
 * final `add rsp,0x20`, rebuilt through the same se_add helper the lift uses.
 */
#ifndef SE64_NATIVE_BSCI_HASH64_H
#define SE64_NATIVE_BSCI_HASH64_H
#include "execution_state64.h"
#include "nativelib_copy64.h"
#include <stdlib.h>
#ifndef SE64_NATIVE_BSCI_HASH_DEFAULT64
#define SE64_NATIVE_BSCI_HASH_DEFAULT64 0
#endif
#if SE64_NATIVE_BSCI_HASH_DEFAULT64 != 0 && SE64_NATIVE_BSCI_HASH_DEFAULT64 != 1
#error "native bsci hash default must be 0 or 1"
#endif
#ifndef SE64_NATIVE_BSCI_HASH_DIAGNOSTICS
#define SE64_NATIVE_BSCI_HASH_DIAGNOSTICS 0
#endif
#if SE64_NATIVE_BSCI_HASH_DIAGNOSTICS
#include <stdio.h>
static uint64_t se_bsci_hash_hits64,se_bsci_hash_bytes64,se_bsci_hash_rejects64;
static void se_bsci_hash_event64(size_t bytes,uint64_t reject){
 if(!bytes)se_bsci_hash_rejects64+=reject;
 else{se_bsci_hash_hits64+=(reject?0:1);se_bsci_hash_bytes64+=bytes;}
}
static __attribute__((destructor)) void se_bsci_hash_report64(void){
 if(se_bsci_hash_hits64)fprintf(stderr,"native_bsci_hash64 hits=%llu bytes=%llu\n",(unsigned long long)se_bsci_hash_hits64,(unsigned long long)se_bsci_hash_bytes64);
 if(se_bsci_hash_rejects64)fprintf(stderr,"native_bsci_hash64 rejects=%llu\n",(unsigned long long)se_bsci_hash_rejects64);
}
#else
static inline void se_bsci_hash_event64(size_t bytes,uint64_t reject){(void)bytes;(void)reject;}
#endif
extern int se_execution_safepoint_dispatch64(SeCpu*) __attribute__((weak));

/* Guest prologue (10 instructions through the entry test/branch) + 9
 * instructions per consumed byte (the tolower call is one guest CALL dispatched
 * by the accepted typed-import contract, which charges no extra steps;
 * se_crt_return charges none) + the 9-instruction epilogue through ret.
 * Charge matches the interpreter path instruction for instruction. */
#define SE_BSCI_HASH_PROLOGUE_STEPS64 10u
#define SE_BSCI_HASH_ITERATION_STEPS64 9u
#define SE_BSCI_HASH_EPILOGUE_STEPS64 9u
/* Any single hash key above this length retains the lift (no guest-visible
 * limit exists; the bound only keeps this route's preflight bounded). */
#define SE_BSCI_HASH_MAX_KEY64 4096u

static inline int se_bsci_hash_enabled64(void){
    static int enabled=-1;
    int n=__atomic_load_n(&enabled,__ATOMIC_RELAXED);
    if(n<0){const char*s=getenv("SE64_NATIVE_BSCI_HASH64");n=s&&!strcmp(s,"1")?1:SE64_NATIVE_BSCI_HASH_DEFAULT64;__atomic_store_n(&enabled,n,__ATOMIC_RELAXED);}
    return n;
}

/* Serial profile only: preflight any step/turn quota strictly before a
 * scheduler yield, mirroring the native checksum loop policy. */
static inline int se_bsci_hash_capacity64(SeCpu*c,uint64_t steps){
    if(!steps||c->error||c->steps>c->step_limit)return 0;
    SeShadowPlatform64*s=se_shadow_platform64(c);
    if(s&&(s->observer||s->trace))return 0;
    if(c->steps+steps<c->steps||c->steps+steps>c->step_limit)return 0;
    if(c->safepoint){
        if(!se_execution_safepoint_dispatch64||c->safepoint!=se_execution_safepoint_dispatch64)return 0;
        SeExecutionTurn*t=(SeExecutionTurn*)c->execution_context;
        if(!t||t->parallel||!t->held||!t->quantum||t->next_yield<=c->steps)return 0;
        if(c->steps+steps>=t->next_yield)return 0;
    }
    return 1;
}

/* Exact native reproduction of guest 0x140142480..0x1401424d4. Return 1 when
 * the whole call (through its ret) executed natively; 0 = untouched state,
 * caller keeps the ordinary body path. */
static inline int se_bsci_hash_call64(SeCpu*c){
    if(!se_bsci_hash_enabled64()||c->error)return 0;
    uint64_t stack=c->r[4],map=c->r[1],key=c->r[2];
    /* Readable return slot and caller shadow save slots, as the original
     * prologue requires; also writable [rsp+8..rsp+0x18) for its saves. */
    if(stack>UINT64_C(0xffffffffffff0000)||stack<0x28)return 0;
    size_t owner=0;
    uint8_t*frame=se_native_copy_span64(c,c->region_count_shared?*c->region_count_shared:c->region_count,stack,0x18,0,&owner);
    if(!frame||se_native_copy_metadata_alias64(c,frame,0x18,c->region_count_shared?*c->region_count_shared:c->region_count)){
#if SE64_NATIVE_BSCI_HASH_DIAGNOSTICS
        se_bsci_hash_event64(0,1);
#endif
        return 0;
    }
    if(!se_native_copy_span64(c,c->region_count_shared?*c->region_count_shared:c->region_count,stack+8,0x10,1,&owner)){
#if SE64_NATIVE_BSCI_HASH_DIAGNOSTICS
        se_bsci_hash_event64(0,1);
#endif
        return 0;
    }
    uint8_t*mapbytes=se_native_copy_span64(c,c->region_count_shared?*c->region_count_shared:c->region_count,map,0x10,0,&owner);
    if(!mapbytes||se_native_copy_metadata_alias64(c,mapbytes,0x10,c->region_count_shared?*c->region_count_shared:c->region_count)){
#if SE64_NATIVE_BSCI_HASH_DIAGNOSTICS
        se_bsci_hash_event64(0,1);
#endif
        return 0;
    }
    uint32_t divisor=*(const uint32_t*)(const void*)(mapbytes+8);
    if(!divisor){se_bsci_hash_event64(0,1);return 0;} /* guest #DE stays with the lift */
    uint8_t*scan=se_native_copy_span64(c,c->region_count_shared?*c->region_count_shared:c->region_count,key,SE_BSCI_HASH_MAX_KEY64,0,&owner);
    if(!scan||se_native_copy_metadata_alias64(c,scan,SE_BSCI_HASH_MAX_KEY64,c->region_count_shared?*c->region_count_shared:c->region_count)){
        se_bsci_hash_event64(0,1);return 0;
    }
    uint32_t h=0;size_t n=0;unsigned last_byte=0;
    for(;n<SE_BSCI_HASH_MAX_KEY64;++n){
        unsigned byte=scan[n];
        if(!byte)break;
        last_byte=byte;
        int32_t v=(int32_t)(int8_t)(uint8_t)byte;
        /* Accepted SE_CRT_TOLOWER contract: arguments outside -1..255 are
         * undefined and stop. Those keys retain the lift. */
        if(v<-1){se_bsci_hash_event64(0,1);return 0;}
        int32_t folded=v>='A'&&v<='Z'?v+('a'-'A'):v;
        int32_t acc=(int32_t)(((uint32_t)h)*UINT32_C(0x21))+(int32_t)(int8_t)(uint8_t)(uint32_t)folded;
#if SE64_BSCI_HASH_MUTANT==1
        acc=(int32_t)(((uint32_t)h)*UINT32_C(0x23))+(int32_t)(int8_t)(uint8_t)(uint32_t)folded;
#endif
#if SE64_BSCI_HASH_MUTANT==2
        acc=(int32_t)(((uint32_t)h)*UINT32_C(0x21))+(int32_t)(uint8_t)(uint32_t)folded;
#endif
        h=(uint32_t)acc;
    }
    if(n>=SE_BSCI_HASH_MAX_KEY64){se_bsci_hash_event64(0,1);return 0;} /* no NUL found: lift */
    /* Prologue through the entry branch is 10 instructions; a nonempty key
     * additionally executes the one alignment nop at 0x14014249e before the
     * first loop iteration. */
    uint64_t steps=SE_BSCI_HASH_PROLOGUE_STEPS64+(n?1u:0u)+(uint64_t)n*SE_BSCI_HASH_ITERATION_STEPS64+SE_BSCI_HASH_EPILOGUE_STEPS64;
    if(!se_bsci_hash_capacity64(c,steps)){se_bsci_hash_event64(0,1);return 0;}
    /* Preflight complete: from here the route only performs already-probed
     * writes and register updates; no scheduler yield intervenes. */
    uint64_t ret=0;{unsigned i;for(i=0;i<8;++i)ret|=(uint64_t)frame[i]<<(i*8);}
    uint64_t entry_rbx=c->r[3],entry_rsi=c->r[6];
    /* 32-bit unsigned divide of zero-extended h by the bucket dword. Flags of
     * the trailing `add rsp,0x20` are rebuilt through the shared helper, so
     * the final flag/defined-flag state matches the lifted body bit for bit. */
    c->r[0]=(uint64_t)h;c->r[2]=0;
    if(se_div(c,divisor,32))return 0;
    uint64_t quotient=c->r[0],remainder=c->r[2];
    if(remainder>UINT32_MAX||quotient>UINT32_MAX)return 0;
    /* div leaves EAX=quotient, EDX=remainder; `mov eax,edx` returns the
     * remainder and the quotient is simply discarded, so exit RDX is the
     * remainder as well. The guest movsx ecx,al writes the low 32 bits of
     * RCX, which zero-clears the upper 32 (x86-64 semantics), so exit RCX
     * is the 32-bit sign-extended value of the last folded input byte
     * (or the entry value for an empty key). */
#if SE64_BSCI_HASH_MUTANT==3
    c->r[0]=quotient; /* mutant: return the discarded quotient */
#else
    c->r[0]=remainder;
#endif
    c->r[2]=remainder;
    if(n)c->r[1]=(uint64_t)(uint32_t)(int32_t)(int8_t)(uint32_t)(uint8_t)last_byte;
    c->r[4]=stack+8;
    c->rip=ret;
    c->r[3]=entry_rbx;c->r[6]=entry_rsi;
    se_store(c,stack+8,entry_rbx,8);
    se_store(c,stack+0x10,entry_rsi,8);
    c->steps+=steps;
    /* Epilogue `add rsp,0x20` runs at rsp=S-0x28; its 64-bit SUM is S-8, and
     * it is the last flag-writing instruction before ret. */
    (void)se_add(c,stack-UINT64_C(0x28),0x20,64);
    se_region_hint=owner;
    se_bsci_hash_event64(n,0);
    return 1;
}
#endif
