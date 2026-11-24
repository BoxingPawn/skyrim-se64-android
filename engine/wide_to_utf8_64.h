/* Typed Win64 WideCharToMultiByte(CP_UTF8=65001, 0, src, cch, dst, cb, NULL, NULL):
 * UTF-16LE to UTF-8; valid pairs encode one code point, unpaired surrogates
 * become U+FFFD (EF BF BD; Vista+ behaviour without WC_ERR_INVALID_CHARS).
 * cch=-1 converts through and including the NUL; cb=0 returns the required
 * byte count without writing. LastError is unchanged on success. Other code
 * pages/flags, non-NULL default-char pointers (ERROR 87), cch 0 or < -1, NULL
 * source, insufficient output (ERROR 122, buffer contents unspecified) and
 * inputs over 1M units stop before any write. */
#ifndef SE64_WIDE_TO_UTF8_64_H
#define SE64_WIDE_TO_UTF8_64_H
#include "runtime.h"
#include "abi.h"
static inline unsigned se_utf8_encode64(uint32_t cp,uint8_t out[4]){
 if(cp<0x80){out[0]=(uint8_t)cp;return 1;}
 if(cp<0x800){out[0]=(uint8_t)(0xc0|cp>>6);out[1]=(uint8_t)(0x80|(cp&63));return 2;}
 if(cp<0x10000){out[0]=(uint8_t)(0xe0|cp>>12);out[1]=(uint8_t)(0x80|((cp>>6)&63));out[2]=(uint8_t)(0x80|(cp&63));return 3;}
 out[0]=(uint8_t)(0xf0|cp>>18);out[1]=(uint8_t)(0x80|((cp>>12)&63));out[2]=(uint8_t)(0x80|((cp>>6)&63));out[3]=(uint8_t)(0x80|(cp&63));return 4;
}
/* Walk once: count bytes, optionally write. Returns 0 on guest fault. */
static inline int se_utf16_walk64(SeCpu*c,uint64_t src,uint64_t units,uint64_t dst,uint64_t*bytes){
 uint64_t total=0;
 for(uint64_t i=0;i<units;){uint32_t u=(uint32_t)se_load(c,src+2*i,2);if(c->error)return 0;uint32_t cp=u;uint64_t used=1;
  if(u>=0xd800&&u<0xdc00&&i+1<units){uint32_t v=(uint32_t)se_load(c,src+2*i+2,2);if(c->error)return 0;if(v>=0xdc00&&v<0xe000){cp=0x10000+((u-0xd800)<<10)+(v-0xdc00);used=2;}else cp=0xfffd;}
  else if(u>=0xd800&&u<0xe000)cp=0xfffd;
  uint8_t enc[4];unsigned n=se_utf8_encode64(cp,enc);if(dst)for(unsigned k=0;k<n;++k)se_store(c,dst+total+k,enc[k],1);if(c->error)return 0;total+=n;i+=used;}
 *bytes=total;return 1;
}
static inline int se_wide_to_utf8_import64(SeCpu*c){
 if(c->error)return c->error;
 uint32_t page=(uint32_t)c->r[1],flags=(uint32_t)c->r[2];int32_t cch=(int32_t)(uint32_t)c->r[9];uint64_t src=c->r[8];
 uint64_t dst=se_winarg(c,4),def=se_winarg(c,6),used=se_winarg(c,7);int32_t cb=(int32_t)(uint32_t)se_winarg(c,5);
 uint64_t ret=se_load(c,c->r[4],8);if(c->error)return c->error;
 if(page!=65001||flags||def||used||!src||cch==0||cch<-1||cb<0||(cb&&!dst))return c->error=SE_TARGET;
 uint64_t units;
 if(cch==-1){for(units=0;;++units){if(units>=(1u<<20))return c->error=SE_TARGET;uint32_t u=(uint32_t)se_load(c,src+2*units,2);if(c->error)return c->error;if(!u){++units;break;}}}
 else units=(uint64_t)cch;
 if(units>(1u<<20))return c->error=SE_TARGET;
 uint64_t need;SeCpu probe=*c;if(!se_utf16_walk64(&probe,src,units,0,&need))return c->error=probe.error;
 if(need>INT32_MAX)return c->error=SE_TARGET;
 if(cb){if(need>(uint64_t)cb)return c->error=SE_TARGET;if(!se_ptr(c,dst,need,1))return c->error;uint64_t wrote;if(!se_utf16_walk64(c,src,units,dst,&wrote))return c->error;}
 c->r[0]=need;c->rip=ret;c->r[4]+=8;return SE_OK;
}
#endif
