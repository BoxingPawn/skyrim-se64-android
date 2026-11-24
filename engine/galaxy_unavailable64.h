/* Explicit native-platform profile: no Galaxy backend is registered.
 * Report a real unavailable-backend error; never claim SDK initialization,
 * authentication, achievements or online services succeeded. This is an
 * independent bounded API contract, NOT execution of Galaxy64.dll.
 * IError GetName/GetMsg/GetType follow the documented three-slot interface.
 * Context is per guest thread; sharing one context across threads is unsupported.
 */
#ifndef SE64_GALAXY_UNAVAILABLE64_H
#define SE64_GALAXY_UNAVAILABLE64_H
#include "crt.h"
#define SE_GALAXY_ERROR_BYTES 256
#define SE_GALAXY_ERROR_NAME UINT64_C(0x7001100000)
#define SE_GALAXY_ERROR_MSG UINT64_C(0x7001100010)
#define SE_GALAXY_ERROR_TYPE UINT64_C(0x7001100020)
typedef struct {uint64_t base,options,attempts,queries;unsigned failed;}SeGalaxyUnavailable64;
static inline void se_galaxy_unavailable_setup(SeGalaxyUnavailable64*s,uint64_t base,uint8_t bytes[SE_GALAXY_ERROR_BYTES]){
 memset(bytes,0,SE_GALAXY_ERROR_BYTES);uint64_t words[4]={base+8,SE_GALAXY_ERROR_NAME,SE_GALAXY_ERROR_MSG,SE_GALAXY_ERROR_TYPE};
 for(unsigned i=0;i<4;++i)for(unsigned j=0;j<8;++j)bytes[i*8+j]=(uint8_t)(words[i]>>(j*8));
 memcpy(bytes+32,"IRuntimeError",14);memcpy(bytes+64,"Native Galaxy backend is not registered.",sizeof("Native Galaxy backend is not registered."));*s=(SeGalaxyUnavailable64){.base=base};
}
static inline int se_galaxy_unavailable_init_import(SeCpu*c,SeGalaxyUnavailable64*s){
 uint64_t options=se_winarg(c,0);if(c->error)return c->error;
 if(!s||s->attempts||!s->base||s->base>UINT64_MAX-SE_GALAXY_ERROR_BYTES)return c->error=SE_TARGET;
 if(!options||!se_ptr(c,options,58,0)||!se_ptr(c,s->base,SE_GALAXY_ERROR_BYTES,0))return c->error?c->error:(c->error=SE_TARGET);
 for(unsigned i=0;i<3;++i)if(!se_load(c,options+8*i,8))return c->error?c->error:(c->error=SE_TARGET);
 for(unsigned i=3;i<7;++i)if(se_load(c,options+8*i,8))return c->error?c->error:(c->error=SE_TARGET);
 if(se_load(c,options+56,2)||c->error)return c->error?c->error:(c->error=SE_TARGET);
 s->options=options;s->attempts=1;s->failed=1;return se_crt_return(c,0);
}
static inline int se_galaxy_unavailable_get_error_import(SeCpu*c,SeGalaxyUnavailable64*s){
 if(!s||s->queries==UINT64_MAX)return c->error=SE_TARGET;
 ++s->queries;return se_crt_return(c,s->failed?s->base:0);
}
static inline int se_galaxy_unavailable_error_import(SeCpu*c,SeGalaxyUnavailable64*s,unsigned slot){
 uint64_t object=se_winarg(c,0);if(c->error)return c->error;
 if(!s||!s->failed||object!=s->base||slot>2)return c->error=SE_TARGET;
 return se_crt_return(c,slot==0?s->base+32:slot==1?s->base+64:3); /* documented RUNTIME_ERROR */
}
#endif
