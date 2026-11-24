/* Independent HOST instruction oracle for instruction_cases.py. No guest
 * function execution model: each isolated block is exactly one opcode + RET.
 * Native flags/accumulator/memory are measured; RET's fixture bookkeeping is
 * explicit. Build only on x86-64, with -mno-red-zone for pushfq/pop sequences. */
#include "runtime.h"
static int native_return(SeCpu *c){c->rip=se_load(c,c->r[4],8);c->r[4]+=8;return c->error;}
static int se_f_1000(SeCpu *c){
    uint32_t *m=(uint32_t *)(void *)se_ptr(c,c->r[1],4,1);if(!m)return c->error;
    uint64_t a=c->r[0],flags;uint32_t replacement=c->r[2];
    __asm__ volatile("lock cmpxchgl %k3,%1;pushfq;popq %2":"+a"(a),"+m"(*m),"=r"(flags):"r"(replacement):"memory","cc");
    c->r[0]=a;c->flags=flags;return native_return(c);
}
static int se_f_1010(SeCpu *c){
    uint32_t *m=(uint32_t *)(void *)se_ptr(c,c->r[1],4,1);if(!m)return c->error;
    uint64_t flags;
    __asm__ volatile("pushq %2;popfq;lock decl %0;pushfq;popq %1":"+m"(*m),"=r"(flags):"r"(c->flags):"memory","cc");
    c->flags=flags;return native_return(c);
}
static int se_f_1020(SeCpu *c){
    uint64_t flags;__asm__ volatile("pushq %1;popfq;lfence;pushfq;popq %0":"=r"(flags):"r"(c->flags):"memory","cc");
    c->flags=flags;return native_return(c);
}
static int se_f_1030(SeCpu *c){
    uint64_t flags;__asm__ volatile("pushq %1;popfq;mfence;pushfq;popq %0":"=r"(flags):"r"(c->flags):"memory","cc");
    c->flags=flags;return native_return(c);
}
static int se_dispatch(SeCpu *c,uint64_t a){(void)a;return c->error=SE_TARGET;}
static int se_f_1040(SeCpu *c){
    uint32_t *m=(uint32_t *)(void *)se_ptr(c,c->r[1],4,1);if(!m)return c->error;
    uint64_t flags;
    __asm__ volatile("pushq %2;popfq;lock incl %0;pushfq;popq %1":"+m"(*m),"=r"(flags):"r"(c->flags):"memory","cc");
    c->flags=flags;return native_return(c);
}
static int se_f_1050(SeCpu *c){
    uint64_t flags;__asm__ volatile("pushq %1;popfq;pause;pushfq;popq %0":"=r"(flags):"r"(c->flags):"memory","cc");
    c->flags=flags;return native_return(c);
}
static int se_f_1060(SeCpu *c){
    uint64_t flags;__asm__ volatile("pushq %1;popfq;sfence;pushfq;popq %0":"=r"(flags):"r"(c->flags):"memory","cc");
    c->flags=flags;return native_return(c);
}
static int native_xadd32(SeCpu*c,unsigned source){
    uint32_t *m=(uint32_t *)(void *)se_ptr(c,c->r[1]+8,4,1);if(!m)return c->error;
    uint32_t value=(uint32_t)c->r[source];uint64_t flags;
    __asm__ volatile("lock xaddl %k0,%1;pushfq;popq %2":"+r"(value),"+m"(*m),"=r"(flags)::"memory","cc");
    c->r[source]=value;c->flags=flags;return native_return(c);
}
static int se_f_1070(SeCpu*c){return native_xadd32(c,0);}
static int se_f_1080(SeCpu*c){return native_xadd32(c,1);}
static int se_f_1090(SeCpu*c){return native_xadd32(c,9);}
