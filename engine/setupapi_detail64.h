/* SetupDiGetDeviceInterfaceDetailW, consistent with the hid_sets64.h
 * projection: the only accepted DeviceInfoSet is a native-inventory-proved
 * empty HID set, so no interface exists to detail. Windows reports
 * ERROR_NO_MORE_ITEMS (259) for a detail request that matches no enumerated
 * interface in the set; that is what this profile returns. Buffers,
 * RequiredSize and the optional DeviceInfoData are never written. An unknown
 * set handle is ERROR_INVALID_HANDLE (6); a bad interface-data record
 * (cbSize != sizeof SP_DEVICE_INTERFACE_DATA on x64) is
 * ERROR_INVALID_USER_BUFFER (1780). */
#ifndef SE64_SETUPAPI_DETAIL64_H
#define SE64_SETUPAPI_DETAIL64_H
#include "crt.h"
#include "hid_sets64.h"
enum{SE_SETUPAPI_NO_MORE_ITEMS=259,SE_SETUPAPI_INVALID_HANDLE=6,SE_SETUPAPI_INVALID_USER_BUFFER=1780};
static inline int se_setupapi_detail_fail(SeCpu*c,uint32_t code){
 se_win_error(c,code);return c->error?c->error:se_crt_return(c,0);
}
static inline int se_setupdi_get_device_interface_detail_w_import(SeCpu*c,SeHidSets64*sets){
 uint64_t handle=se_winarg(c,0),interface=se_winarg(c,1),detail=se_winarg(c,2);
 uint32_t size=(uint32_t)se_winarg(c,3);uint64_t required=se_winarg(c,4),device=se_winarg(c,5);
 if(c->error)return c->error;
 if(!sets)return c->error=SE_TRAP;
 if(!se_ptr(c,interface,32,0))return c->error; /* SP_DEVICE_INTERFACE_DATA, read only */
 if(required&&!se_ptr(c,required,4,1))return c->error;
 if(device&&!se_ptr(c,device,804,1))return c->error; /* SP_DEVINFO_DATA with fixed-size reserved block */
 if(size&&!se_ptr(c,detail,size,1))return c->error; /* caller-declared detail buffer */
 SeHidSet64*set=se_hid_set64(sets,handle);
 if(!set||!set->hid_empty_verified)return se_setupapi_detail_fail(c,SE_SETUPAPI_INVALID_HANDLE);
 if(se_load(c,interface,4)!=32)return se_setupapi_detail_fail(c,SE_SETUPAPI_INVALID_USER_BUFFER);
 return se_setupapi_detail_fail(c,SE_SETUPAPI_NO_MORE_ITEMS); /* proved-empty set: no interface to detail */
}
#endif
