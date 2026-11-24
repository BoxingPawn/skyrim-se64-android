/* Authored checked scalar worker loop; contains no original instructions. */
#include "runtime.h"
uint64_t worker_hint64(uint64_t value){uint64_t old=se_region_hint;se_region_hint=value;return old;}
void worker_shadow64(SeShadowPlatform64*shadow){se_shadow_active64=shadow;}
int worker_run64(SeCpu*c,uint64_t count,unsigned kind){
    for(uint64_t i=0;i<count;++i){
        c->rip=0x1000;se_instruction_observe64(c,c->rip);if(se_step(c))return c->error;
        unsigned k=kind?((unsigned)(i*17)&(unsigned)(c->region_count-1)):0;
        uint64_t a=c->regions[k].base+((i*8)&63);
        uint64_t v=se_load(c,a,8);if(c->error)return c->error;
        c->rip=0x1003;se_instruction_observe64(c,c->rip);if(se_step(c))return c->error;
        c->r[0]=c->r[0]*UINT64_C(0x9e3779b97f4a7c15)+v;
        c->rip=0x1006;se_instruction_observe64(c,c->rip);if(se_step(c))return c->error;
        se_store(c,a+64,v+c->r[0],8);if(c->error)return c->error;
    }
    return c->error;
}
