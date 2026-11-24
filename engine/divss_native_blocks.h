/* Hardware DIVSS oracle. Guest addressing/RET are explicit harness adapters. */
#include "runtime.h"
static int native_divide(SeCpu*c,unsigned left,unsigned right,int memory,int offset){
 uint8_t source[16],result[16];memcpy(source,c->xmm[right],16);
 if(memory){uint32_t v=(uint32_t)se_load(c,c->r[1]+offset,4);memcpy(source,&v,4);}
 if(c->error)return c->error;
 uint32_t saved,after;uint64_t flags;
 __asm__ volatile("stmxcsr %0":"=m"(saved));
 __asm__ volatile("ldmxcsr %5;movups %3,%%xmm0;movups %4,%%xmm1;pushq %6;popfq;divss %%xmm1,%%xmm0;pushfq;popq %0;stmxcsr %1;movups %%xmm0,%2":"=r"(flags),"=m"(after),"=m"(result):"m"(c->xmm[left]),"m"(source),"m"(c->mxcsr),"r"(c->flags):"xmm0","xmm1","cc","memory");
 __asm__ volatile("ldmxcsr %0"::"m"(saved));
 if((flags^c->flags)&ARITH)abort();
 c->mxcsr=after;memcpy(c->xmm[left],result,16);c->rip=se_load(c,c->r[4],8);c->r[4]+=8;return c->error;
}
static int se_f_1000(SeCpu*c){return native_divide(c,0,1,0,0);}
static int se_f_1010(SeCpu*c){return native_divide(c,15,8,0,0);}
static int se_f_1020(SeCpu*c){return native_divide(c,2,0,1,0);}
static int se_f_1030(SeCpu*c){return native_divide(c,15,0,1,4);}
static int se_dispatch(SeCpu*c,uint64_t a){(void)a;return c->error=SE_TARGET;}
