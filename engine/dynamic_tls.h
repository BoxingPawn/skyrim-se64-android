/* Win32 dynamic TLS, independent of PE static GS:58 TLS. One native key owns
 * a growable vector per native thread; guest indexes never consume one native
 * pthread key each (Android's key budget is unrelated to Windows's).
 * The documented Windows limit is 1,088 indexes, not TLS_MINIMUM_AVAILABLE=64:
 * https://learn.microsoft.com/windows/win32/procthread/thread-local-storage
 * Reallocation generations make an existing thread observe zero in a newly
 * allocated slot. Native rows are unlinked/freed by their thread destructor.
 * Join all users before owner-phase destroy. No TEB-inline/FLS emulation. */
#ifndef SE64_DYNAMIC_TLS_H
#define SE64_DYNAMIC_TLS_H
#include "win64.h"
#include <stdlib.h>
_Static_assert(sizeof(uintptr_t)==8,"64-bit opaque TLS values required");
enum {SE_DTLS_MAX=64,SE_DTLS_WINDOWS_INDEXES=1088}; /* MAX is the prefix snapshot width */
enum {SE_DTLS_ALLOC,SE_DTLS_FREE,SE_DTLS_GET,SE_DTLS_SET};
typedef struct{uint64_t value,generation;}SeTlsValue64;
struct SeDynamicTls;
typedef struct SeTlsRow64{struct SeDynamicTls*owner;struct SeTlsRow64*next;SeTlsValue64*values;unsigned capacity;}SeTlsRow64;
typedef struct SeDynamicTls{pthread_mutex_t gate;pthread_key_t row_key;
 unsigned active[SE_DTLS_WINDOWS_INDEXES];uint64_t generation[SE_DTLS_WINDOWS_INDEXES];SeTlsRow64*rows;
 int locked; /* 1 = every operation under the gate (pre-2026-11-25 behaviour, live A/B switch) */
}SeDynamicTls;
/* A/B switch, read once at setup: env SE64_DTLS_LOCKED=1 or run-dir file se64.dtlslock next to se64.ctl. */
static inline int se_dtls_locked_probe64(void){
 const char*e=getenv("SE64_DTLS_LOCKED");if(e&&e[0]=='1'&&!e[1])return 1;
 static const char*const names[2]={"SE64_LIVECTL_FILE","SE64_LIVECTL_FILE_ALT"};
 for(unsigned i=0;i<2;++i){
  const char*p=getenv(names[i]);size_t n=p?strlen(p):0;
  if(n<8||n>480||strcmp(p+n-8,"se64.ctl"))continue;
  char path[512];memcpy(path,p,n-8);memcpy(path+n-8,"se64.dtlslock",14);
  if(!access(path,R_OK))return 1;
 }
 return 0;
}
/* active[]/generation[] are written only under gate (release stores) and read
 * lock-free by the Get/Set fast path (acquire loads): an Alloc publishes the
 * new generation BEFORE active=1, so a reader that sees the slot active also
 * sees its generation. A row is touched only by its own thread (plus
 * destroy-after-join), so Get and in-capacity Set need no lock. Measured
 * 2026-11-25 on the Odin: the global gate cost the JobThreads ~11 % of their
 * cycles in futex contention (NonPI::MutexLockWithTimeout under se_dtls_import). */
static inline unsigned se_dtls_active_load64(SeDynamicTls*t,unsigned i){return __atomic_load_n(&t->active[i],__ATOMIC_ACQUIRE);}
static inline uint64_t se_dtls_generation_load64(SeDynamicTls*t,unsigned i){return __atomic_load_n(&t->generation[i],__ATOMIC_ACQUIRE);}
#if defined(__aarch64__) && !defined(SE64_NO_LOCAL_EXEC_TLS)
static __thread SeTlsRow64 *se_dtls_tls_row64 __attribute__((tls_model("local-exec")));
static __thread SeDynamicTls *se_dtls_tls_owner64 __attribute__((tls_model("local-exec")));
#else
static __thread SeTlsRow64 *se_dtls_tls_row64;
static __thread SeDynamicTls *se_dtls_tls_owner64;
#endif
static inline void se_dtls_row_destroy64(void*raw){
 SeTlsRow64*r=raw;if(!r)return;SeDynamicTls*t=r->owner;
 if(se_dtls_tls_row64==r){se_dtls_tls_row64=NULL;se_dtls_tls_owner64=NULL;}
 pthread_mutex_lock(&t->gate);SeTlsRow64**link=&t->rows;
 while(*link&&*link!=r)link=&(*link)->next;
 if(*link)*link=r->next;
 pthread_mutex_unlock(&t->gate);free(r->values);free(r);
}
static inline int se_dtls_setup(SeDynamicTls*t){
 if(se_dtls_tls_owner64==t){se_dtls_tls_row64=NULL;se_dtls_tls_owner64=NULL;}
 memset(t,0,sizeof(*t));t->locked=se_dtls_locked_probe64();int rc=pthread_mutex_init(&t->gate,NULL);if(rc)return rc;
 rc=pthread_key_create(&t->row_key,se_dtls_row_destroy64);if(rc)pthread_mutex_destroy(&t->gate);return rc;
}
static inline int se_dtls_destroy(SeDynamicTls*t){
 /* pthread_key_delete does not run destructors; explicitly release the
  * owner's remaining row after all other threads have joined. */
 if(se_dtls_tls_owner64==t){se_dtls_tls_row64=NULL;se_dtls_tls_owner64=NULL;}
 int rc=pthread_setspecific(t->row_key,NULL);if(rc)return rc;
 rc=pthread_key_delete(t->row_key);if(rc)return rc;
 while(t->rows){SeTlsRow64*r=t->rows;t->rows=r->next;free(r->values);free(r);}
 return pthread_mutex_destroy(&t->gate);
}
static inline SeTlsRow64*se_dtls_row_get64(SeDynamicTls*t){
 if(__builtin_expect(se_dtls_tls_owner64==t&&se_dtls_tls_row64!=NULL,1))return se_dtls_tls_row64;
 SeTlsRow64*r=pthread_getspecific(t->row_key);
 if(r){se_dtls_tls_row64=r;se_dtls_tls_owner64=t;}
 return r;
}
/* Own-thread row only; safe with or without the gate. No allocation on GetValue. */
static inline uint64_t se_dtls_value64(SeDynamicTls*t,unsigned index){
 SeTlsRow64*r=se_dtls_row_get64(t);
 return r&&index<r->capacity&&r->values[index].generation==se_dtls_generation_load64(t,index)?r->values[index].value:0;
}
static inline int se_dtls_set64(SeDynamicTls*t,unsigned index,uint64_t value){
 SeTlsRow64*r=se_dtls_row_get64(t);int fresh=!r;
 if(fresh){r=calloc(1,sizeof(*r));if(!r)return ENOMEM;r->owner=t;}
 if(index>=r->capacity){
  unsigned capacity=r->capacity?r->capacity:SE_DTLS_MAX;
  while(capacity<=index){capacity*=2;if(capacity>SE_DTLS_WINDOWS_INDEXES)capacity=SE_DTLS_WINDOWS_INDEXES;}
  SeTlsValue64*values=realloc(r->values,(size_t)capacity*sizeof(*values));
  if(!values){if(fresh)free(r);return ENOMEM;}
  memset(values+r->capacity,0,(capacity-r->capacity)*sizeof(*values));r->values=values;r->capacity=capacity;
 }
 if(fresh){int rc=pthread_setspecific(t->row_key,r);if(rc){free(r->values);free(r);return rc;}r->next=t->rows;t->rows=r;se_dtls_tls_row64=r;se_dtls_tls_owner64=t;}
 r->values[index]=(SeTlsValue64){value,se_dtls_generation_load64(t,index)};return 0;
}
__attribute__((noinline)) static uint64_t se_dtls_operation_slow64(SeCpu*c,SeDynamicTls*t,unsigned api,uint32_t index,uint64_t value){
 uint64_t result=0;pthread_mutex_lock(&t->gate);
 if(api==SE_DTLS_ALLOC){
  for(index=0;index<SE_DTLS_WINDOWS_INDEXES&&__atomic_load_n(&t->active[index],__ATOMIC_RELAXED);++index){}
  /* The API maximum is genuine. Its precise failure LastError is not pinned
   * by the Microsoft contract: keep an explicit, named stop at exhaustion. */
  if(index==SE_DTLS_WINDOWS_INDEXES){pthread_mutex_unlock(&t->gate);return se_capacity_stop64(c,"tls_windows_index_exhaustion_unverified",index,SE_DTLS_WINDOWS_INDEXES,1);}
  uint64_t generation=__atomic_load_n(&t->generation[index],__ATOMIC_RELAXED);
  if(generation==UINT64_MAX){pthread_mutex_unlock(&t->gate);return se_capacity_stop64(c,"tls_generation_tokens",UINT64_MAX,UINT64_MAX,1);}
  __atomic_store_n(&t->generation[index],generation+1,__ATOMIC_RELEASE);__atomic_store_n(&t->active[index],1u,__ATOMIC_RELEASE);result=index;
 }else if(index>=SE_DTLS_WINDOWS_INDEXES||!__atomic_load_n(&t->active[index],__ATOMIC_RELAXED)){
  /* Get/Set on an unallocated in-range slot have no supported contract. */
  if(index<SE_DTLS_WINDOWS_INDEXES&&api!=SE_DTLS_FREE)c->error=SE_TARGET;
  else se_win_error(c,87);
 }else if(api==SE_DTLS_GET){result=se_dtls_value64(t,index);se_win_error(c,0);}
 else if(api==SE_DTLS_SET){
  if(se_dtls_set64(t,index,value))se_win_error(c,8);else result=1;
 }else if(api==SE_DTLS_FREE){__atomic_store_n(&t->active[index],0u,__ATOMIC_RELEASE);result=1;}
 else c->error=SE_TARGET;
 pthread_mutex_unlock(&t->gate);return result;
}
static inline uint64_t se_dtls_operation(SeCpu*c,SeDynamicTls*t,unsigned api,uint32_t index,uint64_t value){
 /* Lock-free fast path: allocated slot, existing row of sufficient capacity.
  * Everything else (errors, first Set on a thread, row growth, Alloc/Free)
  * takes the out-of-line gated slow path so fast Get/Set stays lean & zero-spill. */
 if(__builtin_expect(!t->locked&&(api==SE_DTLS_GET||api==SE_DTLS_SET)&&index<SE_DTLS_WINDOWS_INDEXES&&se_dtls_active_load64(t,index),1)){
  if(api==SE_DTLS_GET){uint64_t v=se_dtls_value64(t,index);se_win_error(c,0);return v;}
  SeTlsRow64*r=se_dtls_row_get64(t);
  if(__builtin_expect(r&&index<r->capacity,1)){r->values[index]=(SeTlsValue64){value,se_dtls_generation_load64(t,index)};return 1;}
 }
 return se_dtls_operation_slow64(c,t,api,index,value);
}
static inline int se_dtls_import(SeCpu*c,SeDynamicTls*t,unsigned api){
 uint32_t index=api==SE_DTLS_ALLOC?0:(uint32_t)se_winarg(c,0);uint64_t value=api==SE_DTLS_SET?se_winarg(c,1):0;if(c->error)return c->error;
 uint64_t result=se_dtls_operation(c,t,api,index,value);if(c->error)return c->error;return se_crt_return(c,result);
}
/* Fixed legacy-prefix serialization; not a whole expanded-process snapshot. */
static inline void se_dtls_snapshot(SeDynamicTls*t,uint64_t*out){
 pthread_mutex_lock(&t->gate);
 for(unsigned i=0;i<SE_DTLS_MAX;++i){unsigned a=__atomic_load_n(&t->active[i],__ATOMIC_RELAXED);*out++=a;*out++=a?se_dtls_value64(t,i):0;}
 pthread_mutex_unlock(&t->gate);
}
#endif
