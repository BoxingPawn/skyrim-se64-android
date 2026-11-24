/* KERNEL32 debug output as host-side diagnostics: OutputDebugStringA/W write a
 * bounded copy of the guest string to host stderr with a fixed prefix. Guest
 * memory, registers (RAX preserved), flags and LastError stay untouched.
 * DebugBreak is a real trap in the original process: explicit stop.
 * round21:se64-glm-k32res
 */
#ifndef SE64_DEBUG64_H
#define SE64_DEBUG64_H
#include "abi.h"
#include <stdio.h>
enum{SE_DEBUG_MAX64=4096};
static inline int se_output_debug_string_a_import(SeCpu*c){
 uint64_t text=se_winarg(c,0);if(c->error)return c->error;
 /* one write per message (stderr is unbuffered; per-char fputc was a hot path) */
 static char line[SE_DEBUG_MAX64+16];size_t used=0;memcpy(line,"SE64 ODS-A: ",12);used=12;
 if(text)for(size_t n=0;n<SE_DEBUG_MAX64;++n){uint64_t a=text+n;if(a<text)return c->error=SE_MEMORY;
  int ch=(int)se_load(c,a,1);if(c->error)return c->error;if(!ch)break;line[used++]=(char)ch;}
 line[used++]='\n';fwrite(line,1,used,stderr);
 return c->error?c->error:se_crt_return(c,c->r[0]); /* VOID: preserve RAX */
}
static inline int se_output_debug_string_w_import(SeCpu*c){
 uint64_t text=se_winarg(c,0);if(c->error)return c->error;
 static char line[SE_DEBUG_MAX64+16];size_t used=0;memcpy(line,"SE64 ODS-W: ",12);used=12;
 if(text)for(size_t n=0;n<SE_DEBUG_MAX64;++n){uint64_t a=text+n*2;if(a<text)return c->error=SE_MEMORY;
  uint64_t ch=se_load(c,a,2);if(c->error)return c->error;if(!ch)break;
  line[used++]=ch>=0x20&&ch<0x7f?(char)ch:'?';} /* host console is not the guest code page */
 line[used++]='\n';fwrite(line,1,used,stderr);
 return c->error?c->error:se_crt_return(c,c->r[0]);
}
static inline int se_debug_break_import(SeCpu*c){
 if(c->error)return c->error;
 return c->error=SE_TARGET; /* a real breakpoint exception: declared stop */
}
#endif
