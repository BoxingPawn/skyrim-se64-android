/* Process-local native window-class registry, serialized by the guest gate.
 * Win64 WNDCLASSA layout. ASCII local classes, zero extra/menu/icon/cursor,
 * redraw styles and owned stock brush only. No window creation/painting.
 */
#ifndef SE64_WINDOW_CLASSES64_H
#define SE64_WINDOW_CLASSES64_H
#include "window_lookup64.h"
#include "stock_objects64.h"
#include "win64.h"
typedef struct{uint16_t atom;uint32_t style;uint64_t procedure,instance,background;char name[256];}SeWindowClass64;
typedef struct{size_t count;SeWindowClass64 classes[16];}SeWindowClasses64;
static inline const SeWindowClass64*se_window_class_atom64(const SeWindowClasses64*s,uint16_t atom){
 if(!s||s->count>16)return NULL;for(size_t i=0;i<s->count;++i)if(s->classes[i].atom==atom)return s->classes+i;return NULL;
}
static inline int se_register_class_a_import(SeCpu*c,SeWindowClasses64*s,const SeStockObjects64*stock){
 uint64_t address=se_winarg(c,0);if(c->error)return c->error;if(!s||s->count>=16)return c->error=SE_TARGET;
 if(!se_ptr(c,address,72,0))return c->error;
 uint32_t style=(uint32_t)se_load(c,address,4),class_extra=(uint32_t)se_load(c,address+16,4),window_extra=(uint32_t)se_load(c,address+20,4);
 uint64_t proc=se_load(c,address+8,8),instance=se_load(c,address+24,8),icon=se_load(c,address+32,8),cursor=se_load(c,address+40,8),brush=se_load(c,address+48,8),menu=se_load(c,address+56,8),name=se_load(c,address+64,8);if(c->error)return c->error;
 if((style&~UINT32_C(3))||class_extra||window_extra||!proc||icon||cursor||menu||name<=UINT16_MAX||(brush&&!se_stock_brush64(stock,brush)))return c->error=SE_TARGET;
 SeWindowClass64 value={.atom=(uint16_t)(0xc001+s->count),.style=style,.procedure=proc,.instance=instance,.background=brush};if(se_window_ascii(c,name,value.name))return c->error;if(!value.name[0])return c->error=SE_TARGET;
 for(size_t i=0;i<s->count;++i)if(s->classes[i].instance==instance&&se_window_case_equal(c,value.name,s->classes[i].name)){se_win_error(c,1410);return c->error?c->error:se_crt_return(c,0);}
 if(c->error)return c->error;
 s->classes[s->count++]=value;return se_crt_return(c,value.atom);
}
#endif
