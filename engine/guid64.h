/* ole32 HRESULT CoCreateGuid(GUID*): RFC 4122 version-4 random GUID from native
 * getrandom() (like UuidCreate's random GUIDs). Byte layout: Data1 u32, Data2 u16, Data3 u16
 * (version nibble 4 in Data3 bits 12..15), Data4[8] (variant 10xx in Data4[0]).
 * NULL -> E_INVALIDARG 0x80070057. Entropy failure is an explicit stop. */
#ifndef SE64_GUID64_H
#define SE64_GUID64_H
#include "crt.h"
#include <sys/random.h>
static inline int se_cocreateguid_import64(SeCpu*c){
 if(c->error)return c->error;uint64_t out=se_winarg(c,0);if(c->error)return c->error;
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 if(!out){c->r[0]=UINT32_C(0x80070057);c->rip=ret;c->r[4]+=8;return SE_OK;}
 if(!se_ptr(c,out,16,1))return c->error;
 uint8_t g[16];if(getrandom(g,16,0)!=16)return c->error=SE_TARGET;
 g[7]=(uint8_t)((g[7]&0x0f)|0x40); /* Data3 little-endian high byte: version 4 */
 g[8]=(uint8_t)((g[8]&0x3f)|0x80); /* Data4[0]: RFC 4122 variant */
 for(unsigned i=0;i<16;++i)se_store(c,out+i,g[i],1);
 c->r[0]=0;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
