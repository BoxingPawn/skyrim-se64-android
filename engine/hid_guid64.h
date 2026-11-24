/* Public Windows HID interface-class GUID only. This creates no device,
 * descriptor, enumeration result or physical-input capability. */
#ifndef SE64_HID_GUID64_H
#define SE64_HID_GUID64_H
#include "crt.h"
static inline int se_hid_guid_import(SeCpu*c){
 uint64_t output=se_winarg(c,0);if(c->error)return c->error;
 uint8_t*p=se_ptr(c,output,16,1);if(!p||!se_ptr(c,c->r[4],8,0))return c->error;
 /* {4D1E55B2-F16F-11CF-88CB-001111000030}, Win64 GUID byte layout. */
 static const uint8_t guid[16]={0xb2,0x55,0x1e,0x4d,0x6f,0xf1,0xcf,0x11,0x88,0xcb,0,0x11,0x11,0,0,0x30};
 memcpy(p,guid,16);return se_crt_return(c,c->r[0]);
}
#endif
