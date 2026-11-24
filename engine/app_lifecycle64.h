/* Android parent -> native exec child lifecycle. This is host output policy,
 * never guest CPU suspension. One serialized UI producer; audio service and
 * Present readers. Immutable identity plus one lock-free publication word
 * gives a coherent generation/flags snapshot, including rapid loss/regain.
 * No environment means the historical HOST/offscreen profile is unchanged. */
#ifndef SE64_APP_LIFECYCLE64_H
#define SE64_APP_LIFECYCLE64_H
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <pthread.h>
#include <errno.h>
#define SE_APP_LIFECYCLE_MAGIC64 UINT32_C(0x4c433634)
#define SE_APP_RESUMED64 1u
#define SE_APP_FOCUSED64 2u
#define SE_APP_SURFACE64 4u
#define SE_APP_ACTIVE64 7u
typedef struct {
 uint32_t magic,version,size,producer_pid;
 uint32_t publication,padding;
 uint64_t read_operations,read_bytes;
 uint32_t reserved[6];
} SeAppLifecycle64;
#if defined(__cplusplus)
static_assert(sizeof(SeAppLifecycle64)==64,"lifecycle wire ABI");
static_assert(__atomic_always_lock_free(8,0),"process-shared progress words");
static_assert(__atomic_always_lock_free(4,0),"process-shared lifecycle word");
#else
_Static_assert(sizeof(SeAppLifecycle64)==64,"lifecycle wire ABI");
_Static_assert(__atomic_always_lock_free(8,0),"process-shared progress words");
_Static_assert(__atomic_always_lock_free(4,0),"process-shared lifecycle word");
#endif
static inline int se_app_lifecycle_valid64(const SeAppLifecycle64*s){
 return s&&__atomic_load_n(&s->magic,__ATOMIC_ACQUIRE)==SE_APP_LIFECYCLE_MAGIC64&&s->version==1&&s->size==sizeof *s&&s->producer_pid;
}
static inline void se_app_lifecycle_init64(SeAppLifecycle64*s,uint32_t pid,uint32_t flags){
 memset(s,0,sizeof *s);s->version=1;s->size=sizeof *s;s->producer_pid=pid;
 __atomic_store_n(&s->publication,8u|(flags&SE_APP_ACTIVE64),__ATOMIC_RELAXED);
 __atomic_store_n(&s->magic,SE_APP_LIFECYCLE_MAGIC64,__ATOMIC_RELEASE);
}
/* Caller serializes UI publications. Counter wraps independently of flags. */
static inline int se_app_lifecycle_publish64(SeAppLifecycle64*s,uint32_t flags){
 if(!se_app_lifecycle_valid64(s)||(flags&~SE_APP_ACTIVE64))return -1;
 uint32_t old=__atomic_load_n(&s->publication,__ATOMIC_RELAXED);
 if((old&SE_APP_ACTIVE64)==flags)return 0;
 __atomic_store_n(&s->publication,((old+8u)&~SE_APP_ACTIVE64)|flags,__ATOMIC_RELEASE);return 1;
}
static inline int se_app_lifecycle_snapshot64(const SeAppLifecycle64*s,uint32_t*out){
 if(!out||!se_app_lifecycle_valid64(s))return -1;
 *out=__atomic_load_n(&s->publication,__ATOMIC_ACQUIRE);return 0;
}
static inline int se_app_lifecycle_active_word64(uint32_t word){return (word&SE_APP_ACTIVE64)==SE_APP_ACTIVE64;}
typedef struct {const SeAppLifecycle64*shared;int configured,failed;} SeAppLifecycleReader64;
static inline void se_app_lifecycle_close64(SeAppLifecycleReader64*r){
 if(r->shared)munmap((void*)r->shared,sizeof *r->shared);memset(r,0,sizeof *r);
}
static inline int se_app_lifecycle_open64(SeAppLifecycleReader64*r){
 if(r->configured)return r->failed?-1:!!r->shared;
 r->configured=1;const char*path=getenv("SE64_APP_LIFECYCLE_SHM");if(!path||!*path)return 0;
 int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);struct stat st;
 if(fd<0){r->failed=1;return -1;}
 if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size!=(off_t)sizeof(SeAppLifecycle64)){close(fd);r->failed=1;return -1;}
 void*m=mmap(NULL,sizeof(SeAppLifecycle64),PROT_READ,MAP_SHARED,fd,0);close(fd);
 if(m==MAP_FAILED){r->failed=1;return -1;}
 if(!se_app_lifecycle_valid64((const SeAppLifecycle64*)m)){munmap(m,sizeof(SeAppLifecycle64));r->failed=1;return -1;}
 r->shared=(const SeAppLifecycle64*)m;return 1;
}
static inline int se_app_lifecycle_read64(const SeAppLifecycleReader64*r,uint32_t*out){
 if(!out||r->failed)return -1;
 if(!r->shared){*out=SE_APP_ACTIVE64;return 0;}
 return se_app_lifecycle_snapshot64(r->shared,out);
}
/* Optional boot progress. This changes no guest result/state and preserves
 * native errno. The environment is fixed before native threads start. Each
 * translation unit maps once; all mappings increment the same shared words.
 * Count successful nonempty Win32 ReadFile/ReadFileEx and mmap-fast reads,
 * including repeated reads. It is NOT a unique-file or completion count. */
static SeAppLifecycle64*se_app_progress_shared64;
static pthread_once_t se_app_progress_once64=PTHREAD_ONCE_INIT;
static void se_app_progress_init64(void){
 const char*path=getenv("SE64_APP_LIFECYCLE_SHM");if(!path||!*path)return;
 int fd=open(path,O_RDWR|O_CLOEXEC|O_NOFOLLOW);if(fd<0)return;struct stat st;
 if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size!=(off_t)sizeof(SeAppLifecycle64)){close(fd);return;}
 void*m=mmap(NULL,sizeof(SeAppLifecycle64),PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);close(fd);
 if(m==MAP_FAILED)return;
 if(!se_app_lifecycle_valid64((const SeAppLifecycle64*)m)){munmap(m,sizeof(SeAppLifecycle64));return;}
 se_app_progress_shared64=(SeAppLifecycle64*)m;
}
static inline void se_app_read_progress64(uint32_t bytes){
 if(!bytes)return;int saved_errno=errno;pthread_once(&se_app_progress_once64,se_app_progress_init64);
 if(se_app_progress_shared64){
  __atomic_fetch_add(&se_app_progress_shared64->read_bytes,(uint64_t)bytes,__ATOMIC_RELAXED);
  __atomic_fetch_add(&se_app_progress_shared64->read_operations,UINT64_C(1),__ATOMIC_RELEASE);
 }
 errno=saved_errno;
}
#endif
