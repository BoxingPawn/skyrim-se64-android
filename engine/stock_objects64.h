/* Native logical stock brush for the actually observed BLACK_BRUSH profile.
 * Opaque full64 handles resolve to this immutable native object, never guest
 * pointers. Other stock types stop. No window creation/painting claim.
 */
#ifndef SE64_STOCK_OBJECTS64_H
#define SE64_STOCK_OBJECTS64_H
#include "crt.h"
typedef struct{uint64_t handle;uint32_t style,colorref;}SeNativeStockBrush64;
typedef struct{SeNativeStockBrush64 black_brush;}SeStockObjects64;
static inline const SeNativeStockBrush64*se_stock_brush64(const SeStockObjects64*s,uint64_t handle){
 if(!s||!handle||handle!=s->black_brush.handle)return NULL;return &s->black_brush;
}
static inline int se_get_stock_object_import(SeCpu*c,const SeStockObjects64*s){
 int32_t index=(int32_t)se_winarg(c,0);if(c->error)return c->error;
 if(index!=4||!s||!s->black_brush.handle||s->black_brush.style||s->black_brush.colorref)return c->error=SE_TARGET;
 return se_crt_return(c,s->black_brush.handle);
}
#endif
