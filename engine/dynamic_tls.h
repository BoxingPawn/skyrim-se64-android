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
}SeDynamicTls;
static inline void se_dtls_row_destroy64(void*raw){
 SeTlsRow64*r=raw;if(!r)return;SeDynamicTls*t=r->owner;
 pthread_mutex_lock(&t->gate);SeTlsRow64**link=&t->rows;
 while(*link&&*link!=r)link=&(*link)->next;
 if(*link)*link=r->next;
 pthread_mutex_unlock(&t->gate);free(r->values);free(r);
}
static inline int se_dtls_setup(SeDynamicTls*t){
 memset(t,0,sizeof(*t));int rc=pthread_mutex_init(&t->gate,NULL);if(rc)return rc;
 rc=pthread_key_create(&t->row_key,se_dtls_row_destroy64);if(rc)pthread_mutex_destroy(&t->gate);return rc;
}
static inline int se_dtls_destroy(SeDynamicTls*t){
 /* pthread_key_delete does not run destructors; explicitly release the
  * owner's remaining row after all other threads have joined. */
 int rc=pthread_setspecific(t->row_key,NULL);if(rc)return rc;
 rc=pthread_key_delete(t->row_key);if(rc)return rc;
 while(t->rows){SeTlsRow64*r=t->rows;t->rows=r->next;free(r->values);free(r);}
 return pthread_mutex_destroy(&t->gate);
}
/* Caller holds the registry gate. No allocation on GetValue. */
static inline uint64_t se_dtls_value64(SeDynamicTls*t,unsigned index){
 SeTlsRow64*r=pthread_getspecific(t->row_key);
 return r&&index<r->capacity&&r->values[index].generation==t->generation[index]?r->values[index].value:0;
}
static inline int se_dtls_set64(SeDynamicTls*t,unsigned index,uint64_t value){
 SeTlsRow64*r=pthread_getspecific(t->row_key);int fresh=!r;
 if(fresh){r=calloc(1,sizeof(*r));if(!r)return ENOMEM;r->owner=t;}
 if(index>=r->capacity){
  unsigned capacity=r->capacity?r->capacity:SE_DTLS_MAX;
  while(capacity<=index){capacity*=2;if(capacity>SE_DTLS_WINDOWS_INDEXES)capacity=SE_DTLS_WINDOWS_INDEXES;}
  SeTlsValue64*values=realloc(r->values,(size_t)capacity*sizeof(*values));
  if(!values){if(fresh)free(r);return ENOMEM;}
  memset(values+r->capacity,0,(capacity-r->capacity)*sizeof(*values));r->values=values;r->capacity=capacity;
 }
 if(fresh){int rc=pthread_setspecific(t->row_key,r);if(rc){free(r->values);free(r);return rc;}r->next=t->rows;t->rows=r;}
 r->values[index]=(SeTlsValue64){value,t->generation[index]};return 0;
}
static inline uint64_t se_dtls_operation(SeCpu*c,SeDynamicTls*t,unsigned api,uint32_t index,uint64_t value){
 uint64_t result=0;pthread_mutex_lock(&t->gate);
 if(api==SE_DTLS_ALLOC){
  for(index=0;index<SE_DTLS_WINDOWS_INDEXES&&t->active[index];++index){}
  /* The API maximum is genuine. Its precise failure LastError is not pinned
   * by the Microsoft contract: keep an explicit, named stop at exhaustion. */
  if(index==SE_DTLS_WINDOWS_INDEXES){pthread_mutex_unlock(&t->gate);return se_capacity_stop64(c,"tls_windows_index_exhaustion_unverified",index,SE_DTLS_WINDOWS_INDEXES,1);}
  if(t->generation[index]==UINT64_MAX){pthread_mutex_unlock(&t->gate);return se_capacity_stop64(c,"tls_generation_tokens",UINT64_MAX,UINT64_MAX,1);}
  ++t->generation[index];t->active[index]=1;result=index;
 }else if(index>=SE_DTLS_WINDOWS_INDEXES||!t->active[index]){
  /* Get/Set on an unallocated in-range slot have no supported contract. */
  if(index<SE_DTLS_WINDOWS_INDEXES&&api!=SE_DTLS_FREE)c->error=SE_TARGET;
  else se_win_error(c,87);
 }else if(api==SE_DTLS_GET){result=se_dtls_value64(t,index);se_win_error(c,0);}
 else if(api==SE_DTLS_SET){
  if(se_dtls_set64(t,index,value))se_win_error(c,8);else result=1;
 }else if(api==SE_DTLS_FREE){t->active[index]=0;result=1;}
 else c->error=SE_TARGET;
 pthread_mutex_unlock(&t->gate);return result;
}
static inline int se_dtls_import(SeCpu*c,SeDynamicTls*t,unsigned api){
 uint32_t index=api==SE_DTLS_ALLOC?0:(uint32_t)se_winarg(c,0);uint64_t value=api==SE_DTLS_SET?se_winarg(c,1):0;if(c->error)return c->error;
 uint64_t result=se_dtls_operation(c,t,api,index,value);if(c->error)return c->error;return se_crt_return(c,result);
}
/* Fixed legacy-prefix serialization; not a whole expanded-process snapshot. */
static inline void se_dtls_snapshot(SeDynamicTls*t,uint64_t*out){
 pthread_mutex_lock(&t->gate);
 for(unsigned i=0;i<SE_DTLS_MAX;++i){*out++=t->active[i];*out++=t->active[i]?se_dtls_value64(t,i):0;}
 pthread_mutex_unlock(&t->gate);
}
#endif
