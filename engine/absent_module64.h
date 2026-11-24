/* Declared "module absent" profile for exactly named optional Windows DLLs
 * (currently imm32.dll, the IME helper): LoadLibraryA returns NULL with
 * ERROR_MOD_NOT_FOUND(126), as when the DLL is missing. The original caller
 * owns its fallback; no DLL, IME or text-input service is claimed. */
#ifndef SE64_ABSENT_MODULE64_H
#define SE64_ABSENT_MODULE64_H
#include "crt.h"
#include "win64.h"
/* 1 when the ASCII NUL-terminated name at address equals expected (lowercase)
 * case-insensitively, 0 when it is a different name, -1 on guest stop. */
static inline int se_absent_module_name_is64(SeCpu*c,uint64_t address,const char*expected){
 if(c->error||!address||!expected)return c->error?-1:0;
 size_t length=strlen(expected);
 for(size_t n=0;n<=length;++n){
  if(address>UINT64_MAX-n){c->error=SE_MEMORY;return -1;}
  unsigned ch=(unsigned)se_load(c,address+n,1);if(c->error)return -1;
  if(ch>='A'&&ch<='Z')ch+='a'-'A';
  if(ch!=(unsigned char)expected[n])return 0;
 }
 return 1;
}
static inline int se_absent_module_load_library_a64(SeCpu*c){
 if(c->error)return c->error;
 if(c->r[4]>UINT64_MAX-8)return c->error=SE_MEMORY;
 uint64_t resume=se_load(c,c->r[4],8);if(c->error)return c->error;
 se_win_error(c,126);c->r[0]=0;c->rip=resume;c->r[4]+=8;return SE_OK;
}
#endif
