/* Win64 _splitpath_s for valid nonaliasing ASCII/C-locale paths.
 * Nine full64 arguments; optional output pairs, ERANGE/all-buffer clearing.
 * Invalid-parameter-handler execution, multibyte locales and wide variant
 * remain explicit stops. Source bound4096 is this provider's declared limit.
 */
#ifndef SE64_SPLITPATH64_H
#define SE64_SPLITPATH64_H
#include "crt.h"
static inline int se_splitpath_s_import(SeCpu*c,SeCrt*crt){
 uint64_t source=se_winarg(c,0),outputs[4],capacity[4];
 for(unsigned i=0;i<4;++i){outputs[i]=se_winarg(c,1+2*i);capacity[i]=se_winarg(c,2+2*i);}if(c->error)return c->error;
 if(!source)return c->error=SE_TARGET;
 for(unsigned i=0;i<4;++i)if((outputs[i]==0)!=(capacity[i]==0))return c->error=SE_TARGET;
 uint8_t text[4096];size_t length;
 for(length=0;length<sizeof(text);++length){
  if(source+length<source)return c->error=SE_MEMORY;
  text[length]=(uint8_t)se_load(c,source+length,1);if(c->error)return c->error;
  if(text[length]>=128)return c->error=SE_TARGET;if(!text[length])break;
 }
 if(length==sizeof(text))return c->error=SE_TARGET;
 size_t begin[4]={0},sizes[4]={0},start=0,last_slash=0,last_dot=length;
 if(length>=2&&text[1]==':'){sizes[0]=2;start=2;}
 for(size_t i=start;i<length;++i){if(text[i]=='/'||text[i]=='\\')last_slash=i+1;else if(text[i]=='.')last_dot=i;}
 begin[1]=start;sizes[1]=last_slash?last_slash-start:0;begin[2]=last_slash?last_slash:start;
 if(last_dot<begin[2])last_dot=length;
 sizes[2]=last_dot-begin[2];begin[3]=last_dot;sizes[3]=length-last_dot;
 int range=0;
 for(unsigned i=0;i<4;++i)if(outputs[i]){
  if(capacity[i]<=sizes[i]){range=1;break;}
  uint8_t*destination=se_ptr(c,outputs[i],sizes[i]+1,1);if(!destination)return c->error;
  memcpy(destination,text+begin[i],sizes[i]);destination[sizes[i]]=0;
 }
 if(range){
  for(unsigned i=0;i<4;++i)if(outputs[i])se_store(c,outputs[i],0,1);
  se_store(c,crt->base+CRT_ERRNO,34,4);
 }
 return c->error?c->error:se_crt_return(c,range?34:0);
}
#endif
