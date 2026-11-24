/* Completion APC binding for existing synchronous pread/pwrite profile.
 * Reserve before any transfer so a full queue cannot change files/buffers.
 * Completion arguments: DWORD error, DWORD bytes, full64 OVERLAPPED pointer.
 * STATUS_SUCCESS/InternalHigh are populated by file_async64.h; hEvent and
 * Offset/OffsetHigh remain caller-owned. Async transfer/cancellation/IOCP and
 * device handles are outside this regular-file profile. */
#ifndef SE64_FILE_APC64_H
#define SE64_FILE_APC64_H
#include "apc64.h"
#include "file_async64.h"
static inline int se_file_ex_apc_import64(SeCpu*c,SeFile64*files,SeApc64*apcs,int write){
 uint64_t owner,routine=se_winarg(c,4);if(c->error)return c->error;
 if(se_apc_owner64(c,apcs,&owner))return c->error;
 int slot=se_apc_reserve64(apcs,owner,routine);if(slot<0)return c->error=SE_TARGET;
 SeFileAsync64 pending={0};
 int rc=write?se_write_file_ex_import(c,files,&pending):se_read_file_ex_import(c,files,&pending);
 if(rc||!c->r[0]){se_apc_cancel64(apcs,(unsigned)slot);return rc;}
 if(pending.count!=1){se_apc_cancel64(apcs,(unsigned)slot);return c->error=SE_TARGET;}
 const uint64_t args[3]={pending.waits[0].failure,pending.waits[0].transferred,pending.waits[0].overlapped};
 return se_apc_commit64(c,apcs,(unsigned)slot,args);
}
#endif
