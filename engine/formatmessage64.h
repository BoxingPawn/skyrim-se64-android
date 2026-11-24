/* FormatMessageA with FORMAT_MESSAGE_FROM_SYSTEM for a fixed documented table
 * of common Win32 codes (2,3,5,6,8,87,183). Unknown codes return 0 with
 * ERROR_MR_MID_NOT_FOUND (317) like the original. ALLOCATE_BUFFER allocates a
 * GMEM_FIXED block from the process heap (LocalAlloc semantics); inserts,
 * FROM_STRING/FROM_HMODULE, width masks and wide output stay explicit stops.
 * Profile languages are neutral/default and explicit US English (0/400/409).
 * https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-formatmessagea
 * round21:se64-glm-k32res
 */
#ifndef SE64_FORMATMESSAGE64_H
#define SE64_FORMATMESSAGE64_H
#include "winheap64.h"
enum{SE_FM_FROM_SYSTEM=0x1000,SE_FM_IGNORE_INSERTS=0x200,SE_FM_ALLOCATE_BUFFER=0x100,SE_FM_MAX_WIDTH_MASK=0xFF};
typedef struct{uint32_t code;const char*text;}SeMessage64;
static const SeMessage64 se_fm_messages64[]={
 {2,"The system cannot find the file specified.\r\n"},
 {3,"The system cannot find the path specified.\r\n"},
 {5,"Access is denied.\r\n"},
 {6,"The handle is invalid.\r\n"},
 {8,"Not enough memory resources are available to process this command.\r\n"},
 {87,"The parameter is incorrect.\r\n"},
 {183,"Cannot create a file when that file already exists.\r\n"},
};
static inline const char*se_fm_lookup64(uint32_t code){
 for(size_t i=0;i<sizeof se_fm_messages64/sizeof se_fm_messages64[0];++i)if(se_fm_messages64[i].code==code)return se_fm_messages64[i].text;
 return NULL;
}
static inline int se_fm_error64(SeCpu*c,uint32_t error){
 /* se_win_error also writes TEB.LastErrorValue; validate that cell before
  * mutating the CPU's mirrored LastError. */
 if(c->gs_base&&(c->gs_base>UINT64_MAX-0x68||!se_ptr(c,c->gs_base+0x68,4,1)))return c->error=SE_MEMORY;
 se_win_error(c,error);return c->error?c->error:se_crt_return(c,0);
}
static inline int se_format_message_a_import(SeCpu*c,SeCrt*crt,SeHeap*h){
 (void)crt; /* LocalAlloc shares heap storage, never UCRT errno or new-mode */
 uint64_t source=se_winarg(c,1),buffer=se_winarg(c,4),arguments=se_winarg(c,6);
 uint32_t flags=(uint32_t)se_winarg(c,0),message=(uint32_t)se_winarg(c,2),language=(uint32_t)se_winarg(c,3),size=(uint32_t)se_winarg(c,5);
 if(c->error)return c->error;
 uint32_t allow=SE_FM_FROM_SYSTEM|SE_FM_IGNORE_INSERTS|SE_FM_ALLOCATE_BUFFER;
 if(!(flags&SE_FM_FROM_SYSTEM)||(flags&~allow)||source||(arguments&&!(flags&SE_FM_IGNORE_INSERTS)))return c->error=SE_TARGET;
 if(language&&language!=0x400&&language!=0x409)return c->error=SE_TARGET; /* fixed en-US system table */
 if((flags&SE_FM_ALLOCATE_BUFFER)&&!h)return c->error=SE_TARGET;
 /* Preflight before allocating, changing LastError, or copying text. */
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 const char*text=se_fm_lookup64(message);
 if(!text)return se_fm_error64(c,317);
 size_t length=strlen(text);
 if(flags&SE_FM_ALLOCATE_BUFFER){
  if(!buffer)return c->error=SE_TARGET;
  if(!se_ptr(c,buffer,8,1))return c->error;
  uint64_t capacity=size>length+1?(size_t)size:length+1;
  uint64_t address=se_heap_malloc(c,NULL,h,capacity);if(c->error)return c->error;
  if(!address)return se_fm_error64(c,8);
  uint8_t*block=se_ptr(c,address,length+1,1);if(!block)return c->error;
  memcpy(block,text,length+1);se_store(c,buffer,address,8);
  return c->error?c->error:se_crt_return(c,(uint32_t)length);
 }
 if(!buffer)return c->error=SE_TARGET;
 if(size<length+1)return se_fm_error64(c,122); /* buffer untouched */
 uint8_t*block=se_ptr(c,buffer,length+1,1);if(!block)return c->error;
 memcpy(block,text,length+1);return se_crt_return(c,(uint32_t)length); /* chars without the null */
}
#endif
