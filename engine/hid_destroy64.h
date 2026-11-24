/* Observed SetupDiDestroyDeviceInfoList: release one owned, active query-set
 * handle. This profile owns metadata only, not a native OS device list. Other
 * handle kinds/dead aliases/unmaterialized profiles stop explicitly. */
#ifndef SE64_HID_DESTROY64_H
#define SE64_HID_DESTROY64_H
#include "hid_sets64.h"
static inline int se_hid_destroy_device_info_list_import(SeCpu*c,SeHidSets64*p){
 uint64_t handle=se_winarg(c,0);if(c->error)return c->error;
 SeHidSet64*s=se_hid_set64(p,handle);
 if(!s||s->flags!=0x16||!s->hid_empty_verified)return c->error=SE_TARGET;
 /* Validate the genuine guest return before irreversible invalidation. No
  * LastError/TEB write is needed on the successful BOOL return. */
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 s->active=0;
 return se_crt_return(c,1);
}
#endif
