/* Win64 SetRect: full64 output pointer, four signed32 coordinate payloads.
 * Store the supplied coordinates unchanged, including empty/inverted rects.
 */
#ifndef SE64_RECT64_H
#define SE64_RECT64_H
#include "crt.h"
static inline int se_set_rect_import(SeCpu*c){
 uint64_t output=se_winarg(c,0);uint32_t values[4];for(unsigned i=0;i<4;++i)values[i]=(uint32_t)se_winarg(c,i+1);if(c->error)return c->error;
 if(!se_ptr(c,output,16,1))return c->error;
 for(unsigned i=0;i<4;++i)se_store(c,output+4*i,values[i],4);
 return c->error?c->error:se_crt_return(c,1);
}
#endif
