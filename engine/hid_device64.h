/* Declared profile: NO HID devices are present. Consistent with hid_sets64.h
 * (SetupDiGetClassDevsW HID set is proved empty by a native inventory) and
 * hid_destroy64.h: interfaces are never enumerated, so every handle handed to
 * the HID class DLL is invalid. HidD_* therefore return FALSE with
 * ERROR_INVALID_HANDLE (6) and never touch an argument buffer; HidP_* return
 * HIDP_STATUS_INVALID_PREPARSED_DATA and leave LastError alone. A live
 * SeHidSets64 token is a DeviceInfoSet, never a HID device or preparsed-data
 * handle, so it takes the same invalid-handle path. Nothing here enumerates,
 * opens or invents a device, descriptor or input report. */
#ifndef SE64_HID_DEVICE64_H
#define SE64_HID_DEVICE64_H
#include "win64.h"
enum{SE_HIDD_ERROR_INVALID_HANDLE=6};
#define SE_HIDP_STATUS_INVALID_PREPARSED_DATA UINT64_C(0xc0110001)
static inline int se_hidd_invalid_handle_import(SeCpu*c){
 se_win_error(c,SE_HIDD_ERROR_INVALID_HANDLE);
 return c->error?c->error:se_crt_return(c,0);
}
/* HidD_GetAttributes(HidDevice, Attributes): 12-byte HIDD_ATTRIBUTES stays untouched. */
static inline int se_hidd_get_attributes_import(SeCpu*c){
 uint64_t attributes=se_winarg(c,1);if(c->error)return c->error;
 if(!se_ptr(c,attributes,12,1))return c->error; /* required out parameter */
 return se_hidd_invalid_handle_import(c);
}
/* HidD_GetPreparsedData(HidDevice, PreparsedData*): slot untouched on failure. */
static inline int se_hidd_get_preparsed_data_import(SeCpu*c){
 uint64_t slot=se_winarg(c,1);if(c->error)return c->error;
 if(!se_ptr(c,slot,8,1))return c->error;
 return se_hidd_invalid_handle_import(c);
}
/* HidD_FreePreparsedData(PreparsedData): no token was ever handed out. */
static inline int se_hidd_free_preparsed_data_import(SeCpu*c){
 if(c->error)return c->error; /* argument is the token value itself, no dereference */
 return se_hidd_invalid_handle_import(c);
}
/* HidD_GetFeature/SetFeature(HidDevice, Buffer, Length): report buffer untouched. */
static inline int se_hidd_feature_import(SeCpu*c){
 uint64_t buffer=se_winarg(c,1);uint32_t length=(uint32_t)se_winarg(c,2);if(c->error)return c->error;
 if(!length||length>UINT32_C(4096))return c->error=SE_TARGET; /* outside the observed report profile */
 if(!se_ptr(c,buffer,length,0))return c->error; /* readable report buffer, never written */
 return se_hidd_invalid_handle_import(c);
}
/* HidD_GetProductString/GetManufacturerString/GetSerialNumberString: buffer untouched. */
static inline int se_hidd_string_import(SeCpu*c){
 uint64_t buffer=se_winarg(c,1);uint32_t length=(uint32_t)se_winarg(c,2);if(c->error)return c->error;
 if(length%2||!length||length>4096)return c->error=SE_TARGET; /* byte count of a WCHAR buffer */
 if(!se_ptr(c,buffer,length,1))return c->error;
 return se_hidd_invalid_handle_import(c);
}
/* HidP_GetCaps(PreparsedData, Capabilities): 64-byte HIDP_CAPS untouched. */
static inline int se_hidp_get_caps_import(SeCpu*c){
 uint64_t caps=se_winarg(c,1);if(c->error)return c->error;
 if(!se_ptr(c,caps,64,1))return c->error;
 return se_crt_return(c,SE_HIDP_STATUS_INVALID_PREPARSED_DATA); /* HidP_* do not use LastError */
}
/* HidP_GetValueCaps(ReportType, ValueCaps, ValueCapsLength, PreparsedData). */
static inline int se_hidp_get_value_caps_import(SeCpu*c){
 uint32_t type=(uint32_t)se_winarg(c,0);uint64_t length=se_winarg(c,2);if(c->error)return c->error;
 if(!type||type>3)return c->error=SE_TARGET; /* 1 input, 2 output, 3 feature */
 if(!se_ptr(c,length,2,1))return c->error;
 return se_crt_return(c,SE_HIDP_STATUS_INVALID_PREPARSED_DATA);
}
#endif
