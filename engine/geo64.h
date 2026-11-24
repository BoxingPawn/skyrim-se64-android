/* KERNEL32 geography profile: a fixed declared location, United States (GeoID
 * 244, ISO US/USA, RFC-1766 en-US). GetUserGeoID answers only
 * GEOCLASS_NATION; GetGeoInfoW answers only the SYSGEOTYPE string types listed
 * below for that one GeoID. Every other class/type is an explicit stop rather
 * than a fabricated string.
 * round21:se64-glm-k32res
 */
#ifndef SE64_GEO64_H
#define SE64_GEO64_H
#include "abi.h"
enum{SE_GEOCLASS_NATION=0x10,SE_GEO_NATION=1,SE_GEO_ISO2=4,SE_GEO_ISO3=5,SE_GEO_RFC1766=6,SE_GEOID_US=244};
static inline const char*se_geo_text64(uint32_t type,uint32_t location){
 if(location!=SE_GEOID_US)return NULL;
 switch(type){case SE_GEO_NATION:return "244";case SE_GEO_ISO2:return "US";case SE_GEO_ISO3:return "USA";case SE_GEO_RFC1766:return "en-US";default:return NULL;}
}
static inline int se_get_user_geo_id_import(SeCpu*c){
 uint32_t klass=(uint32_t)se_winarg(c,0);if(c->error)return c->error;
 if(klass!=SE_GEOCLASS_NATION)return c->error=SE_TARGET; /* GEOCLASS_LANGUAGE profile undeclared */
 return se_crt_return(c,SE_GEOID_US); /* LastError untouched on success */
}
static inline int se_get_geo_info_w_import(SeCpu*c){
 uint32_t location=(uint32_t)se_winarg(c,0),type=(uint32_t)se_winarg(c,1),cch=(uint32_t)se_winarg(c,3),language=(uint16_t)se_winarg(c,4); /* LANGID is a WORD; callers store only 16 bits of the slot */
 uint64_t buffer=se_winarg(c,2);if(c->error)return c->error;
 if(language&&language!=0x409)return c->error=SE_TARGET; /* en-US strings only */
 const char*text=se_geo_text64(type,location);
 if(!text)return c->error=SE_TARGET;
 size_t length=strlen(text)+1; /* characters including the terminator */
 if(!buffer||!cch){if(buffer&&!cch)return c->error=SE_TARGET;return se_crt_return(c,(uint32_t)length);} /* size query */
 if(cch<length){se_win_error(c,122);return c->error?c->error:se_crt_return(c,0);} /* ERROR_INSUFFICIENT_BUFFER */
 for(size_t i=0;i<length;++i){if(buffer+i*2<buffer)return c->error=SE_MEMORY;se_store(c,buffer+i*2,(uint16_t)(unsigned char)text[i],2);if(c->error)return c->error;}
 return se_crt_return(c,(uint32_t)length);
}
#endif
