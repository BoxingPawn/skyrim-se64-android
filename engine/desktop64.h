/* Declared native-platform session data, not Win32 desktop enumeration.
 * Android/non-RDP launch profiles supply remote_session=0. Only the metric
 * actually requested by this startup path is admitted; display dimensions,
 * window creation and all other system metrics remain open.
 */
#ifndef SE64_DESKTOP64_H
#define SE64_DESKTOP64_H
#include "crt.h"
typedef struct{uint32_t remote_session;}SeDesktop64;
static inline int se_system_metric_import(SeCpu*c,const SeDesktop64*desktop){
 int32_t metric=(int32_t)se_winarg(c,0);if(c->error)return c->error;
 if(!desktop||metric!=0x1000)return c->error=SE_TARGET;
 return se_crt_return(c,desktop->remote_session!=0);
}
#endif
