/* Growable process-local object name table for named Win32 events, mutexes and
 * semaphores. Names are normalized to UTF-16 units; narrow names must be ASCII
 * (other codepages are outside the profile: explicit stop, never a wrong
 * mapping). The existing declared bridge profile compares ASCII case-insensitively;
 * a wide name L"Foo" and a narrow name "Foo" denote the same entry. Duplicate
 * create returns the existing handle with LastError 183 (ERROR_ALREADY_EXISTS);
 * open of an absent name returns NULL with LastError 2 (ERROR_FILE_NOT_FOUND).
 * There is no reference counting, no kernel/global/session namespace, no
 * security descriptors and no inheritance: those stay outside the profile. */
#ifndef SE64_OBJECT_NAMES64_H
#define SE64_OBJECT_NAMES64_H
#include "mutex64.h"
#include "semaphore.h"
enum{SE_NAMES_MAX=256,SE_NAME_UNITS=260};
enum{SE_NAME_KIND_EVENT=1,SE_NAME_KIND_MUTEX=2,SE_NAME_KIND_SEMAPHORE=3};
typedef struct{uint16_t units[SE_NAME_UNITS];unsigned length,kind;uint64_t handle;}SeNameEntry;
typedef struct SeNameExtra64{SeNameEntry entry;struct SeNameExtra64*next;}SeNameExtra64;
typedef struct{pthread_mutex_t gate;SeNameEntry entries[SE_NAMES_MAX];SeNameExtra64*extra;}SeNames;
static inline int se_names_setup(SeNames*t){memset(t,0,sizeof(*t));return pthread_mutex_init(&t->gate,NULL);}
static inline int se_names_destroy(SeNames*t){while(t->extra){SeNameExtra64*n=t->extra;t->extra=n->next;free(n);}return pthread_mutex_destroy(&t->gate);}
static inline uint16_t se_name_fold64(uint16_t u){
 return u>='A'&&u<='Z'?(uint16_t)(u-'A'+'a'):u;
}
/* NULL is an unnamed object (no table entry). Reads guest memory only while
 * the caller holds its execution turn. */
static inline int se_name_read64(SeCpu*c,uint64_t address,int wide,uint16_t*units,unsigned*length){
 *length=0;
 if(!address)return SE_OK;
 for(unsigned i=0;i<SE_NAME_UNITS;++i){
  if(!se_ptr(c,address+(uint64_t)i*(wide?2u:1u),wide?2u:1u,0))return c->error;
  uint16_t u=wide?(uint16_t)se_load(c,address+(uint64_t)i*2,2):(uint16_t)se_load(c,address+i,1);
  if(!u){*length=i;return SE_OK;}
  if(!wide&&u>0x7f)return c->error=SE_TARGET; /* non-ASCII narrow: no codepage mapping */
  units[i]=u;
 }
 return c->error=SE_TARGET; /* longer than the bounded table: out of profile */
}
/* Must be called without the gate held. */
static inline int se_name_matches64(const SeNameEntry*e,const uint16_t*units,unsigned length,unsigned kind){
 if(e->kind!=kind||e->length!=length)return 0;
 unsigned j=0;while(j<length&&se_name_fold64(e->units[j])==se_name_fold64(units[j]))++j;return j==length;
}
static inline SeNameEntry*se_name_find64(SeNames*t,const uint16_t*units,unsigned length,unsigned kind){
 pthread_mutex_lock(&t->gate);SeNameEntry*found=NULL;
 for(unsigned i=0;i<SE_NAMES_MAX;++i)if(se_name_matches64(&t->entries[i],units,length,kind)){found=&t->entries[i];break;}
 if(!found)for(SeNameExtra64*n=t->extra;n;n=n->next)if(se_name_matches64(&n->entry,units,length,kind)){found=&n->entry;break;}
 pthread_mutex_unlock(&t->gate);return found;
}
/* Publish in storage reserved by the import's preflight. Native nodes never
 * move while duplicate/open helpers hold a returned entry pointer. */
static inline int se_name_publish64(SeNames*t,const uint16_t*units,unsigned length,unsigned kind,uint64_t handle){
 pthread_mutex_lock(&t->gate);SeNameEntry*e=NULL;
 for(unsigned i=0;i<SE_NAMES_MAX;++i)if(!t->entries[i].kind){e=&t->entries[i];break;}
 if(!e)for(SeNameExtra64*n=t->extra;n;n=n->next)if(!n->entry.kind){e=&n->entry;break;}
 if(e){memcpy(e->units,units,length*sizeof(uint16_t));e->length=length;e->kind=kind;e->handle=handle;}
 pthread_mutex_unlock(&t->gate);return e!=NULL;
}
/* Import mutations use the serialized process turn. Reserve metadata before
 * allocating a kernel object. Real native allocation failure returns NULL/8;
 * an already-published duplicate does not need any spare storage. */
static inline int se_name_capacity64(SeCpu*c,SeNames*t){
 pthread_mutex_lock(&t->gate);
 for(unsigned i=0;i<SE_NAMES_MAX;++i)if(!t->entries[i].kind){pthread_mutex_unlock(&t->gate);return 0;}
 for(SeNameExtra64*n=t->extra;n;n=n->next)if(!n->entry.kind){pthread_mutex_unlock(&t->gate);return 0;}
 SeNameExtra64*n=calloc(1,sizeof(*n));
 if(!n){pthread_mutex_unlock(&t->gate);se_win_error(c,8);return -1;}
 n->next=t->extra;t->extra=n;pthread_mutex_unlock(&t->gate);return 0;
}
/* CreateEventW/A path: unnamed creates stay in the plain registry, named ones
 * resolve through the table; a duplicate name yields the existing object. */
static inline uint64_t se_named_event_create64(SeCpu*c,SeEvents*events,SeNames*names,uint64_t security,uint32_t manual,uint32_t signaled,uint64_t address,int wide){
 uint16_t units[SE_NAME_UNITS];unsigned length=0;
 if(se_name_read64(c,address,wide,units,&length))return 0;
 if(!length)return se_event_create(c,events,security,manual,signaled,0);
 SeNameEntry*e=se_name_find64(names,units,length,SE_NAME_KIND_EVENT);
 if(e){se_win_error(c,183);return e->handle;}
 if(se_name_capacity64(c,names))return 0;
 uint64_t handle=se_event_create(c,events,security,manual,signaled,0);
 if(c->error||!handle)return 0;
 if(!se_name_publish64(names,units,length,SE_NAME_KIND_EVENT,handle)){
  SeCpu close={0};se_event_operation(&close,events,SE_EVENT_CLOSE,handle,0);return c->error=SE_TARGET;
 }
 return handle;
}
static inline uint64_t se_named_mutex_create64(SeCpu*c,SeMutexes64*mutexes,SeNames*names,uint64_t security,uint32_t owned,uint64_t address,int wide,uint64_t tid){
 uint16_t units[SE_NAME_UNITS];unsigned length=0;
 if(se_name_read64(c,address,wide,units,&length))return 0;
 if(!length)return se_mutex_create64(c,mutexes,security,owned,0,tid);
 SeNameEntry*e=se_name_find64(names,units,length,SE_NAME_KIND_MUTEX);
 if(e){se_win_error(c,183);return e->handle;}
 if(se_name_capacity64(c,names))return 0;
 uint64_t handle=se_mutex_create64(c,mutexes,security,owned,0,tid);
 if(c->error||!handle)return 0;
 if(!se_name_publish64(names,units,length,SE_NAME_KIND_MUTEX,handle)){
  SeCpu close={0};se_mutex_operation64(&close,mutexes,SE_MUTEX_CLOSE64,handle,0,tid);return c->error=SE_TARGET;
 }
 return handle;
}
/* OpenEventA/OpenMutexA(name): NULL name is the documented parameter error. */
static inline uint64_t se_named_open64(SeCpu*c,SeNames*names,uint64_t address,int wide,unsigned kind){
 uint16_t units[SE_NAME_UNITS];unsigned length=0;
 if(se_name_read64(c,address,wide,units,&length))return 0;
 if(!length){se_win_error(c,87);return 0;}
 SeNameEntry*e=se_name_find64(names,units,length,kind);
 if(!e){se_win_error(c,2);return 0;}
 return e->handle;
}
/* CreateSemaphoreA/W path: unnamed creates stay in the plain semaphore
 * registry (identical handle layout and error codes), named ones resolve
 * through the shared table; a duplicate name yields the existing object with
 * LastError 183 and never resets its count or maximum. */
static inline uint64_t se_named_semaphore_create64(SeCpu*c,SeSemaphores*sems,SeNames*names,uint64_t security,int32_t initial,int32_t maximum,uint64_t address,int wide){
 uint16_t units[SE_NAME_UNITS];unsigned length=0;
 if(se_name_read64(c,address,wide,units,&length))return 0;
 if(!length)return se_sem_create(c,sems,security,initial,maximum,0);
 SeNameEntry*e=se_name_find64(names,units,length,SE_NAME_KIND_SEMAPHORE);
 if(e){se_win_error(c,183);return e->handle;}
 if(initial<0||maximum<=0||initial>maximum)return se_sem_create(c,sems,security,initial,maximum,0);
 if(se_name_capacity64(c,names))return 0;
 uint64_t handle=se_sem_create(c,sems,security,initial,maximum,0);
 if(c->error||!handle)return 0;
 if(!se_name_publish64(names,units,length,SE_NAME_KIND_SEMAPHORE,handle)){
  SeCpu close={0};se_sem_wait_close(&close,sems,SE_SEM_CLOSE,handle,0);return c->error=SE_TARGET;
 }
 return handle;
}
/* Guest-facing imports (Win64 argument order). */
static inline int se_create_event_w_import64(SeCpu*c,SeEvents*events,SeNames*names){
 uint64_t a=se_winarg(c,0),manual=se_winarg(c,1),initial=se_winarg(c,2),name=se_winarg(c,3);if(c->error)return c->error;
 uint64_t r=se_named_event_create64(c,events,names,a,(uint32_t)manual,(uint32_t)initial,name,1);
 if(c->error)return c->error;return se_crt_return(c,r);
}
static inline int se_create_mutex_a_import64(SeCpu*c,SeMutexes64*mutexes,SeNames*names){
 uint64_t a=se_winarg(c,0),owned=se_winarg(c,1),name=se_winarg(c,2);if(c->error)return c->error;
 uint64_t tid=0;if(se_mutex_thread_id64(c,mutexes,&tid))return c->error;
 uint64_t r=se_named_mutex_create64(c,mutexes,names,a,(uint32_t)owned!=0,name,0,tid);
 if(c->error)return c->error;return se_crt_return(c,r);
}
/* CreateSemaphoreA(security,initial,maximum,name). */
static inline int se_create_semaphore_a_import64(SeCpu*c,SeSemaphores*sems,SeNames*names){
 uint64_t a=se_winarg(c,0),initial=se_winarg(c,1),maximum=se_winarg(c,2),name=se_winarg(c,3);if(c->error)return c->error;
 uint64_t r=se_named_semaphore_create64(c,sems,names,a,(int32_t)initial,(int32_t)maximum,name,0);
 if(c->error)return c->error;return se_crt_return(c,r);
}
/* CreateSemaphoreW(security,initial,maximum,name): same table, wide units. */
static inline int se_create_semaphore_w_import64(SeCpu*c,SeSemaphores*sems,SeNames*names){
 uint64_t a=se_winarg(c,0),initial=se_winarg(c,1),maximum=se_winarg(c,2),name=se_winarg(c,3);if(c->error)return c->error;
 uint64_t r=se_named_semaphore_create64(c,sems,names,a,(int32_t)initial,(int32_t)maximum,name,1);
 if(c->error)return c->error;return se_crt_return(c,r);
}
/* OpenEvent/OpenMutex take (access, inherit, name). */
static inline int se_open_event_a_import64(SeCpu*c,SeNames*names){
 uint64_t name=se_winarg(c,2);if(c->error)return c->error;
 uint64_t r=se_named_open64(c,names,name,0,SE_NAME_KIND_EVENT);
 if(c->error)return c->error;return se_crt_return(c,r);
}
static inline int se_open_mutex_a_import64(SeCpu*c,SeNames*names){
 uint64_t name=se_winarg(c,2);if(c->error)return c->error;
 uint64_t r=se_named_open64(c,names,name,0,SE_NAME_KIND_MUTEX);
 if(c->error)return c->error;return se_crt_return(c,r);
}
#endif
