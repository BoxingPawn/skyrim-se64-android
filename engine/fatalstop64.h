/* Labelled fatal line for terminal guest import paths (abort/exit/_exit/
 * _cexit/_c_exit/terminate/_endthread/_endthreadex/ExitThread/TerminateThread/
 * TerminateProcess/_register_thread_local_exe_atexit_callback/
 * _crt_at_quick_exit and the log-and-stop CRT failure imports routed through
 * child_typed_crt). One line on the host stderr sink, printed BEFORE the
 * existing stop/exit so the reported state is the caller's: import name,
 * caller RIP, guest tid (TEB ClientId.UniqueThread at gs_base+0x48), guest
 * LastError, host errno and the top 16 pinned-image .text return addresses
 * found scanning the guest stack upward from RSP (innermost first, bounded
 * window, scan stops at the first unreadable qword).
 *
 * Guest-visible semantics are untouched by construction: the helper never
 * writes *c, never calls se_store, and reads guest memory through a local
 * SeCpu copy with the memory observer detached (peek.platform_context=0),
 * so no observer callback and no error/status/region-hint side effect on the
 * real cpu. Contract: check_fatalstop64.c (independent reference scan,
 * full-field SeCpu preservation, boundary/cap/unmapped cases). The .text
 * window is the pinned GOG image (the only image prepare_pool_probe accepts).
 * round21:se64-glm-fatalstops */
#ifndef SE64_FATALSTOP64_H
#define SE64_FATALSTOP64_H
#include "runtime.h"
#include <stdio.h>
#include <errno.h>
#define SE64_FATALSTOP_TEXT_MIN UINT64_C(0x140001000)
#define SE64_FATALSTOP_TEXT_MAX UINT64_C(0x1416a0000)
#define SE64_FATALSTOP_RETURNS 16
#define SE64_FATALSTOP_SCAN_BYTES UINT64_C(0x40000)
static inline void se64_fatalstop64(SeCpu*c,const char*name){
    if(!c||!name)return;
    {SeCpu peek=*c;peek.error=0;peek.platform_context=0; /* read-only observer-free copy */
     uint64_t tid=se_load(&peek,peek.gs_base+UINT64_C(0x48),8); /* TEB ClientId.UniqueThread; 0 when unreadable */
     uint64_t stack[SE64_FATALSTOP_RETURNS];unsigned count=0;
     uint64_t rsp=peek.r[4];
     uint64_t limit=rsp>UINT64_MAX-SE64_FATALSTOP_SCAN_BYTES?UINT64_MAX:rsp+SE64_FATALSTOP_SCAN_BYTES;
     for(uint64_t a=rsp;a<limit&&count<SE64_FATALSTOP_RETURNS;a+=8){
         peek.error=0;
         uint64_t v=se_load(&peek,a,8);
         if(peek.error)break; /* unmapped/unreadable stack: keep what was found */
         if(v>=SE64_FATALSTOP_TEXT_MIN&&v<SE64_FATALSTOP_TEXT_MAX)stack[count++]=v;
     }
     fprintf(stderr,"se64_fatalstop name=%s rip=0x%llx tid=%llu last_error=%u errno=%d returns=%u",
             name,(unsigned long long)peek.rip,(unsigned long long)tid,peek.last_error,errno,count);
     for(unsigned i=0;i<count;++i){if(i)fputc(',',stderr);fprintf(stderr,"%s0x%llx",i?"":" ",(unsigned long long)stack[i]);}
     fputc('\n',stderr);fflush(stderr);}
}
#endif
