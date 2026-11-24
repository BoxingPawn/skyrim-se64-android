/* Observed top-level caption/no-menu window request and Win64 callbacks.
 * Native window binding is owned by the platform, outside this pure ABI layer.
 */
#ifndef SE64_WINDOW_REQUEST64_H
#define SE64_WINDOW_REQUEST64_H
#include "window_classes64.h"
typedef struct{uint64_t args[12];uint32_t style;int32_t x,y,width,height;const SeWindowClass64*class_record;char title[256];}SeWindowRequest64;
static inline int se_window_request64(SeCpu*c,const SeWindowClasses64*classes,SeWindowRequest64*out){
 if(!classes||classes->count>16||!out)return c->error=SE_TARGET;memset(out,0,sizeof(*out));
 for(unsigned i=0;i<12;++i)out->args[i]=se_winarg(c,i);if(c->error)return c->error;
 out->style=(uint32_t)out->args[3];out->x=(int32_t)out->args[4];out->y=(int32_t)out->args[5];out->width=(int32_t)out->args[6];out->height=(int32_t)out->args[7];
 if((uint32_t)out->args[0]||(out->style&~UINT32_C(0x10000000))!=UINT32_C(0xc00000)||out->args[8]||out->args[9]||out->width<1||out->height<1||out->width>8192||out->height>8192)return c->error=SE_TARGET;
 uint64_t name=out->args[1],instance=out->args[10];char text[256];if(name>UINT16_MAX&&se_window_ascii(c,name,text))return c->error;
 for(size_t i=0;i<classes->count;++i){const SeWindowClass64*item=classes->classes+i;
  if(item->instance==instance&&((name&&name<=UINT16_MAX&&item->atom==name)||(name>UINT16_MAX&&se_window_case_equal(c,text,item->name)))){out->class_record=item;break;}
 }
 if(c->error)return c->error;if(!out->class_record)return c->error=SE_TARGET;
 if(out->args[2]&&se_window_ascii(c,out->args[2],out->title))return c->error;
 return 0;
}
static inline int se_create_struct64(SeCpu*c,const SeWindowRequest64*r,uint64_t address){
 if(!r||!se_ptr(c,address,96,1))return c->error?c->error:(c->error=SE_TARGET);
 for(unsigned i=0;i<96;i+=8)se_store(c,address+i,0,8);
 se_store(c,address,r->args[11],8);se_store(c,address+8,r->args[10],8);se_store(c,address+16,r->args[9],8);se_store(c,address+24,r->args[8],8);
 se_store(c,address+32,(uint32_t)r->height,4);se_store(c,address+36,(uint32_t)r->width,4);se_store(c,address+40,(uint32_t)r->y,4);se_store(c,address+44,(uint32_t)r->x,4);se_store(c,address+48,r->style,4);
 se_store(c,address+56,r->args[2],8);se_store(c,address+64,r->args[1],8);se_store(c,address+72,(uint32_t)r->args[0],4);
 se_store(c,address+88,(uint32_t)r->width,4);se_store(c,address+92,(uint32_t)r->height,4);return c->error;
}
static inline int se_window_message64(SeCpu*c,uint64_t procedure,uint64_t hwnd,uint32_t message,uint64_t wparam,uint64_t lparam,uint64_t*result){
 uint64_t arguments[4]={c->r[1],c->r[2],c->r[8],c->r[9]};c->r[1]=hwnd;c->r[2]=message;c->r[8]=wparam;c->r[9]=lparam;
 int rc=se_crt_callback(c,procedure);if(rc)return rc;*result=c->r[0];c->r[1]=arguments[0];c->r[2]=arguments[1];c->r[8]=arguments[2];c->r[9]=arguments[3];return 0;
}
#endif
