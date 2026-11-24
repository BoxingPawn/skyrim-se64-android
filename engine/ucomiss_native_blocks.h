/* Independent hardware flag oracle; preserved guest state/RET are explicit. */
#include "runtime.h"
static int native_compare(SeCpu*c,unsigned left,unsigned right,int memory,int offset){
 uint32_t a=(uint32_t)se_lane(c->xmm[left],0,4),b=memory?(uint32_t)se_load(c,c->r[1]+offset,4):(uint32_t)se_lane(c->xmm[right],0,4);
 if(c->error)return c->error;
 uint32_t saved,control=0x1f80,after;uint64_t flags;
 __asm__ volatile("stmxcsr %0":"=m"(saved));
 __asm__ volatile("ldmxcsr %4;movd %k2,%%xmm0;movd %k3,%%xmm1;ucomiss %%xmm1,%%xmm0;pushfq;popq %0;stmxcsr %1":"=r"(flags),"=m"(after):"r"(a),"r"(b),"m"(control):"xmm0","xmm1","cc","memory");
 __asm__ volatile("ldmxcsr %0"::"m"(saved));
 if(after!=control)abort();
 c->flags=flags;c->rip=se_load(c,c->r[4],8);c->r[4]+=8;return c->error;
}
static int se_f_1000(SeCpu*c){return native_compare(c,0,1,0,0);}
static int se_f_1010(SeCpu*c){return native_compare(c,15,8,0,0);}
static int se_f_1020(SeCpu*c){return native_compare(c,2,0,1,0);}
static int se_f_1030(SeCpu*c){return native_compare(c,15,0,1,4);}
static int se_dispatch(SeCpu*c,uint64_t a){(void)a;return c->error=SE_TARGET;}
