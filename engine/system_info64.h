/* Explicit Win64 SYSTEM_INFO,48 bytes. Architecture/type/level describe the
 * declared AMD64 guest CPU, never a claim that the physical Android CPU is x86.
 * Native provider covers one <=64-processor group with4KiB pages, matching the
 * current guest VM backend. CPU groups/native Windows kernel are unsupported.
 */
#ifndef SE64_SYSTEM_INFO64_H
#define SE64_SYSTEM_INFO64_H
#include <unistd.h>
#include "crt.h"
typedef struct{uint64_t minimum,maximum,active_mask;uint32_t processors,page_size,granularity;uint16_t level,revision;}SeSystemInfo64;
static inline int se_posix_guest_system_info64(SeSystemInfo64*out){
 long processors=sysconf(_SC_NPROCESSORS_ONLN),page=sysconf(_SC_PAGESIZE);
 if(!out||processors<1||processors>64||page!=4096)return 0;
 *out=(SeSystemInfo64){UINT64_C(0x10000),UINT64_C(0x7ffffffeffff),processors==64?UINT64_MAX:(UINT64_C(1)<<(unsigned)processors)-1,(uint32_t)processors,4096,65536,6,0x0603};return 1;
}
static inline int se_get_system_info_import(SeCpu*c,const SeSystemInfo64*state){
 uint64_t out=se_winarg(c,0);if(c->error)return c->error;
 if(!state||state->page_size!=4096||state->granularity!=65536||!state->minimum||state->minimum>state->maximum||state->maximum>UINT64_C(0x7fffffffffff)||!state->processors||state->processors>64||__builtin_popcountll(state->active_mask)!=state->processors)return c->error=SE_TARGET;
 if(!se_ptr(c,out,48,1))return c->error;
 se_store(c,out,9,2);se_store(c,out+2,0,2);se_store(c,out+4,state->page_size,4);
 se_store(c,out+8,state->minimum,8);se_store(c,out+16,state->maximum,8);se_store(c,out+24,state->active_mask,8);
 se_store(c,out+32,state->processors,4);se_store(c,out+36,8664,4);se_store(c,out+40,state->granularity,4);
 se_store(c,out+44,state->level,2);se_store(c,out+46,state->revision,2);return c->error?c->error:se_crt_return(c,0);
}
#endif
