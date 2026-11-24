/* KERNEL32 GetLogicalProcessorInformation(PSYSTEM_LOGICAL_PROCESSOR_INFORMATION, PDWORD) for the declared SE64
 * CPU profile: N logical CPUs, each its own ProcessorCore (Flags=0, no SMT), one NUMA node, one package, no cache
 * entries. Entry = 32 bytes {ULONG_PTR mask; DWORD relationship; DWORD pad; 16-byte union}. Order: cores, NUMA, package.
 * Original consumer: SkyrimSE 0x140cf8920 counts RelationProcessorCore entries; the JobThread count is
 * min(32, cores) (0x140cf84b0), so a missing export means ZERO JobThreads and every queued JobList waits forever.
 * Windows semantics: buffer NULL or *len too small -> FALSE, *len = needed, ERROR_INSUFFICIENT_BUFFER(122), nothing written;
 * else entries written, *len = needed, TRUE. NULL length pointer / bad guest pointers / N outside 1..64 stop explicitly
 * (guest state unchanged). No claim about Windows cache or SMT topology. */
#ifndef SE64_LOGICAL_PROCESSOR_INFO64_H
#define SE64_LOGICAL_PROCESSOR_INFO64_H
#include "abi.h"
#include "crt.h"
#include "win64.h"
#include <stdlib.h>
#define SE_LPI_ENTRY64 32u
typedef struct{unsigned cpus;}SeLogicalProcessors64;
/* Diagnostic cold-start profile only. Legacy omits the export, reproducing
 * the pre-LPI provider; it does not change GetSystemInfo or fake API failure. */
static inline int se_lpi_profile64(const char *value){
 if(!value||!*value||!strcmp(value,"current"))return 0;
 return !strcmp(value,"legacy")?1:-1;
}
static inline int se_lpi_export_profile64(SeWin*w,const char*value){
 int profile=se_lpi_profile64(value);
 if(profile<0)return 0;
 return profile==1?1:se_win_export(w,"GetLogicalProcessorInformation",UINT64_C(0x7001010030));
}
static inline uint64_t se_lpi_mask64(unsigned n){return n>=64?~UINT64_C(0):(UINT64_C(1)<<n)-1;}
static inline int se_get_logical_processor_information_import64(SeCpu*c,const SeLogicalProcessors64*p){
 if(!p)return c->error=SE_TARGET;
 return se_win_logical_processor_information(c,p->cpus);
}
#endif
