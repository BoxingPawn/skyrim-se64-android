/* MS three-argument strtok_s for valid narrow C-locale byte strings.
 * All pointers, including *context and returned tokens, are guest64 values.
 * No host pointer escapes. Invalid-parameter-handler execution, _l and wide/
 * multibyte variants are unsupported and stop explicitly. Source bound1MiB,
 * delimiter bound260 are declared runtime limits, not UCRT size semantics.
 */
#ifndef SE64_STRING_TOKEN64_H
#define SE64_STRING_TOKEN64_H
#include "crt.h"
static inline uint8_t se_token_read(SeCpu*c,uint64_t base,size_t offset){
 if(base+offset<base){c->error=SE_MEMORY;return 0;}return (uint8_t)se_load(c,base+offset,1);
}
static inline int se_strtok_s_import(SeCpu*c){
 uint64_t source=se_winarg(c,0),delimiters=se_winarg(c,1),context=se_winarg(c,2);if(c->error)return c->error;
 if(!delimiters||!context)return c->error=SE_TARGET;
 if(!se_ptr(c,context,8,1))return c->error;
 if(!source){source=se_load(c,context,8);if(c->error)return c->error;if(!source)return c->error=SE_TARGET;}
 uint8_t map[256]={0};size_t n;
 for(n=0;n<260;++n){uint8_t ch=se_token_read(c,delimiters,n);if(c->error)return c->error;if(!ch)break;map[ch]=1;}
 if(n==260)return c->error=SE_TARGET;
 size_t offset=0;uint8_t ch=0;
 for(;offset<1048576;++offset){ch=se_token_read(c,source,offset);if(c->error)return c->error;if(!ch||!map[ch])break;}
 if(offset==1048576)return c->error=SE_TARGET;
 uint64_t token=source+offset;
 if(!ch){se_store(c,context,token,8);return c->error?c->error:se_crt_return(c,0);}
 for(;offset<1048576;++offset){ch=se_token_read(c,source,offset);if(c->error)return c->error;if(!ch||map[ch])break;}
 if(offset==1048576)return c->error=SE_TARGET;
 if(ch){se_store(c,source+offset,0,1);++offset;if(source+offset<source)return c->error=SE_MEMORY;}
 se_store(c,context,source+offset,8);return c->error?c->error:se_crt_return(c,token);
}
#endif
