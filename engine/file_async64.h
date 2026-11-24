/* round21:se64-glm-routes2 KERNEL32 ReadFileEx/WriteFileEx over the shared
 * SeFile64 handle registries. Declared profile: the transfer itself is
 * performed synchronously on FILE_FLAG_OVERLAPPED regular-file handles
 * with pread/pwrite at the byte offset taken from the
 * caller's OVERLAPPED (x64 layout: Offset@+16, OffsetHigh@+20, hEvent@+24);
 * overlapped I/O never moves the registry file cursor (documented Windows
 * behaviour) and the shared-cursor race that motivated locked plain ReadFile
 * does not arise. There is no *lpNumberOfBytes* argument (unlike ReadFile).
 * The legacy entry records completions without delivering them. file_apc64.h
 * binds transfers to certified per-thread APC queues and alertable waits. Return value: TRUE means the request was accepted (and here already
 * performed); failures map like plain ReadFile/WriteFile (6 invalid handle,
 * 5 access denied / general device, 112 ENOSPC). NULL overlapped or NULL
 * completion routine is outside the declared profile: explicit stop, guest
 * state untouched. Queue storage grows fromSE_FILE_ASYNC_MAX64 inline records before I/O;
 * allocation/index exhaustion stops explicitly, never drops a completion. */
#ifndef SE64_FILE_ASYNC64_H
#define SE64_FILE_ASYNC64_H
#include "file_handles64.h"
#include <limits.h>
enum{SE_FILE_ASYNC_MAX64=64};
typedef struct{uint64_t routine,overlapped;uint32_t transferred;uint32_t failure;int write;}SeFileAsyncWait64;
typedef struct{SeFileAsyncWait64 initial[SE_FILE_ASYNC_MAX64],*waits;unsigned count,capacity;}SeFileAsync64;
/* Zero-init is sufficient. Keep the common one-completion adapter inline;
 * grow only before I/O, never after changing a file or OVERLAPPED. */
static inline int se_file_async_reserve64(SeCpu*c,SeFileAsync64*a){
 if(!a)return c->error=SE_TARGET;
 if(!a->waits){a->waits=a->initial;a->capacity=SE_FILE_ASYNC_MAX64;}
 if(a->count<a->capacity)return 0;
 if(a->capacity>(unsigned)INT_MAX/2)return c->error=SE_TARGET;
 unsigned capacity=a->capacity*2;SeFileAsyncWait64*next=calloc(capacity,sizeof*next);
 if(!next)return c->error=SE_MEMORY;
 memcpy(next,a->waits,a->count*sizeof*next);if(a->waits!=a->initial)free(a->waits);
 a->waits=next;a->capacity=capacity;return 0;
}
static inline void se_file_async_destroy64(SeFileAsync64*a){if(a->waits&&a->waits!=a->initial)free(a->waits);memset(a,0,sizeof*a);}
/* Guest OVERLAPPED offset: 64-bit little-endian read of Offset|OffsetHigh. */
static inline int se_file_async_offset(SeCpu*c,uint64_t overlapped,uint64_t*out){
 uint32_t low=(uint32_t)se_load(c,overlapped+16,4),high=(uint32_t)se_load(c,overlapped+20,4);if(c->error)return c->error;
 uint64_t value=(uint64_t)low|((uint64_t)high<<32);if(value>INT64_MAX)return c->error=SE_TARGET;
 *out=value;return SE_OK;
}
static inline int se_file_async_record(SeCpu*c,SeFileAsync64*async,uint64_t routine,uint64_t overlapped,uint32_t transferred,uint32_t failure,int write){
 if(se_file_async_reserve64(c,async))return c->error;
 async->waits[async->count++]=(SeFileAsyncWait64){routine,overlapped,transferred,failure,write};
 return SE_OK;
}
static inline int se_read_file_ex_import(SeCpu*c,SeFile64*s,SeFileAsync64*async){
 uint64_t token=se_winarg(c,0),buffer=se_winarg(c,1),overlapped=se_winarg(c,3),routine=se_winarg(c,4);uint32_t count=(uint32_t)se_winarg(c,2);if(c->error)return c->error;
 if(!s||!async||!overlapped||!routine)return c->error=SE_TARGET; /* documented-required pointers */
 uint8_t*ov=se_ptr(c,overlapped,32,1);if(!ov||!se_ptr(c,c->r[4],8,0))return c->error;
 if(c->gs_base&&(c->gs_base>UINT64_MAX-0x68||!se_ptr(c,c->gs_base+0x68,4,1)))return c->error=SE_MEMORY;
 uint64_t where;if(se_file_async_offset(c,overlapped,&where))return c->error;
 if(count>(uint64_t)INT64_MAX-where)return c->error=SE_TARGET;
 if(se_file_async_reserve64(c,async))return c->error; /* before I/O or buffer writes */
 uint8_t*output=count?se_ptr(c,buffer,count,1):NULL;if(c->error)return c->error;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_file64_index(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return se_file64_return(c,0,6);}
 if(!s->files[index].overlapped){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 int direct=s->files[index].no_buffering;
 /* Opt-in argument-only diagnostics: no guest writes, callbacks or routing
  * changes. Keep all tuple fields in one record so a rejected unbuffered
  * original request can be distinguished from a native backend failure. */
 const char*trace=getenv("SE64_TRACE_FILE_ASYNC");
 if(trace&&*trace&&strcmp(trace,"0")){
  uint64_t internal=0,high=0,event=0;
  memcpy(&internal,ov,8);memcpy(&high,ov+8,8);memcpy(&event,ov+24,8);
  fprintf(stderr,"file_async_request64 write=0 handle=0x%llx buffer=0x%llx count=%u offset=0x%llx overlapped=0x%llx routine=0x%llx Internal=0x%llx InternalHigh=0x%llx hEvent=0x%llx no_buffering=%d buffer_mod512=%u count_mod512=%u offset_mod512=%u device_buffer_alignment=%u\n",
   (unsigned long long)token,(unsigned long long)buffer,count,(unsigned long long)where,
   (unsigned long long)overlapped,(unsigned long long)routine,(unsigned long long)internal,
   (unsigned long long)high,(unsigned long long)event,direct,(unsigned)(buffer&511u),
   (unsigned)(count&511u),(unsigned)(where&511u),(unsigned)(SE_FILE64_BUFFER_ALIGNMENT_MASK64+1u));
 }
 /* Declared guest volume: 512-byte logical sectors, independently declared
  * device buffer alignment (default DWORD, native Windows20348 mask3). Native pages
  * backing an aligned guest address need not themselves be sector aligned;
  * an aligned native bounce allocation keeps both contracts independent.
  * Native direct-I/O constraints may be stricter than this guest contract. */
 if(direct&&((where&511u)||(count&511u)||(count&&(buffer&SE_FILE64_BUFFER_ALIGNMENT_MASK64)))){
  pthread_mutex_unlock(&s->gate);return se_file64_return(c,0,87);
 }
 void*transfer=output;
 if(direct&&count&&posix_memalign(&transfer,4096,count)){
  pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;
 }
 ssize_t n=0;if(count)do{n=pread(s->files[index].fd,transfer,count,(off_t)where);}while(n<0&&errno==EINTR);
 int backend_stop=0;
 if(direct&&n<0&&se_file64_direct_unavailable(errno)){
  int fd=s->files[index].fd,flags=fcntl(fd,F_GETFL),native_direct=se_file64_direct_flag();
  if(flags<0)backend_stop=1;
  else if(native_direct&&(flags&native_direct)){
   /* Preserve this open file description (inode, cursor, flags and lifetime),
    * rather than reopening a pathname that could have changed. The registry
    * gate serializes the mode change against all its reads/dup/close calls. */
   if(fcntl(fd,F_SETFL,flags&~native_direct)<0)backend_stop=1;
   else do{n=pread(fd,transfer,count,(off_t)where);}while(n<0&&errno==EINTR);
  }
 }
 if(direct&&count){if(n>0)memcpy(output,transfer,(size_t)n);free(transfer);}
 pthread_mutex_unlock(&s->gate);
 if(backend_stop)return c->error=SE_TARGET;
 if(n<0)return se_file64_return(c,0,5);
 if(!n&&count)return se_file64_return(c,0,38); /* starts at/beyond EOF */
 se_store(c,overlapped,0,8);se_store(c,overlapped+8,(uint32_t)n,8);
 if(se_file_async_record(c,async,routine,overlapped,(uint32_t)n,0,0))return c->error;
 se_app_read_progress64((uint32_t)n);
 se_win_error(c,0);return se_crt_return(c,1);
}
static inline int se_write_file_ex_import(SeCpu*c,SeFile64*s,SeFileAsync64*async){
 uint64_t token=se_winarg(c,0),buffer=se_winarg(c,1),overlapped=se_winarg(c,3),routine=se_winarg(c,4);uint32_t count=(uint32_t)se_winarg(c,2);if(c->error)return c->error;
 if(!s||!async||!overlapped||!routine)return c->error=SE_TARGET;
 if(!se_ptr(c,overlapped,32,1)||!se_ptr(c,c->r[4],8,0))return c->error;
 if(c->gs_base&&(c->gs_base>UINT64_MAX-0x68||!se_ptr(c,c->gs_base+0x68,4,1)))return c->error=SE_MEMORY;
 uint64_t where;if(se_file_async_offset(c,overlapped,&where))return c->error;
 if(count>(uint64_t)INT64_MAX-where)return c->error=SE_TARGET;
 if(se_file_async_reserve64(c,async))return c->error; /* before I/O or buffer writes */
 const uint8_t*input=count?se_ptr(c,buffer,count,0):NULL;if(c->error)return c->error;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_file64_index(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return se_file64_return(c,0,6);}
 if(!s->files[index].overlapped){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 if(!s->files[index].writer){pthread_mutex_unlock(&s->gate);return se_file64_return(c,0,5);}
 size_t done=0;while(done<count){ssize_t n=pwrite(s->files[index].fd,input+done,count-done,(off_t)where+(off_t)done);if(n<0&&errno==EINTR)continue;if(n<=0)break;done+=(size_t)n;}
 pthread_mutex_unlock(&s->gate);
 if(done<count)return se_file64_return(c,0,errno==ENOSPC?112:5);
 se_store(c,overlapped,0,8);se_store(c,overlapped+8,count,8);
 if(se_file_async_record(c,async,routine,overlapped,count,0,1))return c->error;
 se_win_error(c,0);return se_crt_return(c,1);
}
#endif
