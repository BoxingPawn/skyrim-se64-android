/* Native platform-frame mapping for the observed caption/no-menu request.
 * Insets come from a real owned native window. This is a declared native
 * surface profile, not Windows desktop-theme/nonclient metric conformance.
 */
#ifndef SE64_WINDOW_GEOMETRY64_H
#define SE64_WINDOW_GEOMETRY64_H
#include "crt.h"
typedef struct{void*native_window;int32_t left,top,right,bottom;}SeWindowFrame64;
static inline int se_adjust_window_rect_import(SeCpu*c,const SeWindowFrame64*frame){
 uint64_t output=se_winarg(c,0);uint32_t style=(uint32_t)se_winarg(c,1),menu=(uint32_t)se_winarg(c,2);if(c->error)return c->error;
 if(!frame||!frame->native_window||style!=UINT32_C(0xc00000)||menu||frame->left<0||frame->top<0||frame->right<0||frame->bottom<0)return c->error=SE_TARGET;
 if(!se_ptr(c,output,16,1))return c->error;
 int64_t result[4];for(unsigned i=0;i<4;++i)result[i]=(int32_t)se_load(c,output+4*i,4);if(c->error)return c->error;
 result[0]-=frame->left;result[1]-=frame->top;result[2]+=frame->right;result[3]+=frame->bottom;
 for(unsigned i=0;i<4;++i)if(result[i]<INT32_MIN||result[i]>INT32_MAX)return c->error=SE_TARGET;
 for(unsigned i=0;i<4;++i)se_store(c,output+4*i,(uint32_t)result[i],4);
 return c->error?c->error:se_crt_return(c,1);
}
#endif
