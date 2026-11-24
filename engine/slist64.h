/* Win64 SLIST_HEADER family: real atomic LIFO on guest memory.
 * Documented x64 HeaderX64 16-byte layout: QWORD0 = Next pointer; QWORD1 =
 * Depth WORD at +8, Sequence WORD at +10 (padding +12..15). The Next-word
 * lock CAS is the linearization point of every push/pop/flush, so list ORDER
 * is linearizable over the sequentially-consistent 8-byte guest atomics;
 * Depth/Sequence are advisory diagnostics repaired under the same loop.
 * Only InitializeSListHead is imported by the original EXE (census
 * census-k32sysinfo.tsv); push/pop/flush/depth complete the same family
 * contract. Persistent contention (64 lost CAS rounds under the one-guest-
 * thread-at-a-time turn model) is a declared SE_TARGET stop, never invented.
 */
#ifndef SE64_SLIST64_H
#define SE64_SLIST64_H
#include "crt.h"
#define SE_SLIST_DEPTH64(h1) ((uint32_t)((h1)&0xFFFFu))
#define SE_SLIST_SEQUENCE64(h1) ((uint32_t)(((h1)>>16)&0xFFFFu))
#define SE_SLIST_SECOND64(depth,sequence) ((uint64_t)((depth)&0xFFFFu)|((uint64_t)((sequence)&0xFFFFu)<<16))
static inline int se_slist_head_ok64(SeCpu *c,uint64_t head,int write){
    if(head&15){c->error=SE_ALIGNMENT;return 0;}
    return se_ptr(c,head,16,write)!=NULL;
}
/* VOID InitializeSListHead(PSLIST_HEADER): all 16 bytes zero (Next=NULL,
 * Depth=0, Sequence=0). */
static inline int se_slist_init_import64(SeCpu *c){
    uint64_t head=se_winarg(c,0);if(c->error)return c->error;
    if(!se_slist_head_ok64(c,head,1))return c->error;
    se_store(c,head,0,8);se_store(c,head+8,0,8);
    if(c->error)return c->error;return se_crt_return(c,0);
}
static inline int se_slist_second64(SeCpu *c,uint64_t head,uint64_t expect,uint64_t next){
    /* Advisory Depth/Sequence repair; loses only if the header changed concurrently. */
    return se_atomic(c,head+8,expect,next,8,0)==expect&&!c->error;
}
static inline int se_slist_push_import64(SeCpu *c){
    uint64_t head=se_winarg(c,0),entry=se_winarg(c,1);if(c->error)return c->error;
    if(entry&15){c->error=SE_ALIGNMENT;return c->error;}
    if(!se_ptr(c,entry,8,1))return c->error;
    if(!se_slist_head_ok64(c,head,1))return c->error;
    for(unsigned attempt=0;attempt<64;++attempt){
        uint64_t first=se_load(c,head,8),second=se_load(c,head+8,8);
        if(c->error)return c->error;
        se_store(c,entry,first,8);if(c->error)return c->error;   /* entry->Next = old first */
        uint64_t updated=second+UINT64_C(0x10001);               /* Depth+1, Sequence+1 */
        if(se_atomic(c,head,first,entry,8,0)!=first||c->error)continue; /* someone pushed first: retry */
        (void)se_slist_second64(c,head,second,updated);
        return se_crt_return(c,first);                            /* previous first entry */
    }
    return c->error=SE_TARGET;                                    /* unresolved contention profile */
}
static inline int se_slist_pop_import64(SeCpu *c){
    uint64_t head=se_winarg(c,0);if(c->error)return c->error;
    if(!se_slist_head_ok64(c,head,1))return c->error;
    for(unsigned attempt=0;attempt<64;++attempt){
        uint64_t first=se_load(c,head,8),second=se_load(c,head+8,8);
        if(c->error)return c->error;
        if(!first)return se_crt_return(c,0);                      /* empty: NULL, no state change */
        uint64_t next=se_load(c,first,8);if(c->error)return c->error;
        uint32_t depth=SE_SLIST_DEPTH64(second);
        uint64_t updated=second+UINT64_C(0x10000)-(depth?UINT64_C(1):0); /* Depth-1 (if any), Sequence+1 */
        if(se_atomic(c,head,first,next,8,0)!=first||c->error)continue;
        (void)se_slist_second64(c,head,second,updated);
        return se_crt_return(c,first);
    }
    return c->error=SE_TARGET;
}
static inline int se_slist_flush_import64(SeCpu *c){
    uint64_t head=se_winarg(c,0);if(c->error)return c->error;
    if(!se_slist_head_ok64(c,head,1))return c->error;
    uint64_t first=se_atomic(c,head,0,0,8,1);                     /* exchange Next with NULL */
    if(c->error)return c->error;
    uint64_t second=se_load(c,head+8,8);if(c->error)return c->error;
    (void)se_slist_second64(c,head,second,second&~UINT64_C(0xFFFF)); /* Depth=0, keep Sequence+padding */
    return se_crt_return(c,first);
}
static inline int se_slist_depth_import64(SeCpu *c){
    uint64_t head=se_winarg(c,0);if(c->error)return c->error;
    if(!se_slist_head_ok64(c,head,0))return c->error;
    uint64_t second=se_load(c,head+8,8);if(c->error)return c->error;
    return se_crt_return(c,SE_SLIST_DEPTH64(second));
}
#endif
