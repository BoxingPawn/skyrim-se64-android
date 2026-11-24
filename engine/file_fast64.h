/* Opt-in fast serving layer for read-only Data files (BSA/ESM/ESP/ccc).
 * One whole-file MAP_PRIVATE view per opened reader handle; ReadFile becomes a
 * memcpy from resident page-cache pages: no per-read syscall, no per-read
 * capture copy. Byte-equal to file_handles64.h (the syscall layer):
 * same TRUE/FALSE results, same LastError policy (set on failure, preserved on
 * success), same EOF/partial-read and SetFilePointerEx semantics. The per-entry
 * cursor is authoritative; SetFilePointerEx also lseeks the fd so fstat-based
 * imports stay coherent, reads never touch the fd. Readahead via MADV_WILLNEED
 * windows after each read (SE64_FILE_FAST_READAHEAD bytes, default 8MiB, 0=off).
 * The capture copies of the diagnostic profile must be gated OFF in this fast
 * profile (se_file_fast_capture_enabled(), default off); the overlay itself is
 * root-owned routing. Writers/overlapped/devices stay stops.
 * se_file_fast_attach_token: post-prefix driver routing attaches an ALREADY
 * ISSUED syscall-layer token (over a dup of its fd, at the live offset) so
 * armed ReadFile/GetFileSizeEx serve from the map without re-opening. */
#ifndef SE64_FILE_FAST64_H
#define SE64_FILE_FAST64_H
#include "file_handles64.h"
#include <sys/mman.h>
#include <unistd.h>
#include <errno.h>
enum{SE_FILE_FAST64_MAX=SE_FILE64_MAX,SE_FILE_FAST64_WINDOW=8u<<20};
typedef struct{
 uint64_t token;int fd;uint8_t*map;uint64_t length;uint64_t cursor;
 /* Opt-in SE64_FAST_READFILE=1 / se64.fastread per-entry watermarked readahead & cached policy.
  * Zero-initialized by default; untouched when fast_read == 0 (byte-identical legacy path). */
 uint64_t ra_start,ra_end,ra_window,page_size,seq_bytes;
 int fast_read,drop_pages;
}SeFileFast64Entry;
typedef struct{pthread_mutex_t gate;SeFileFast64Entry files[SE_FILE_FAST64_MAX];uint64_t sequence;unsigned count;}SeFileFast64;
static inline uint64_t se_file_fast_readahead_bytes(void);
static inline int se_file_fast_readfile_opt64(void){
 const char*e=getenv("SE64_FAST_READFILE");
 if(e&&*e)return e[0]=='1'&&!e[1];
 static const char*const names[2]={"SE64_LIVECTL_FILE","SE64_LIVECTL_FILE_ALT"};
 for(unsigned i=0;i<2;++i){
  const char*p=getenv(names[i]);size_t n=p?strlen(p):0;
  if(n<8||n>480||strcmp(p+n-8,"se64.ctl"))continue;
  char path[512];memcpy(path,p,n-8);memcpy(path+n-8,"se64.fastread",14);
  FILE*f=fopen(path,"r");if(!f)continue;
  char ch=0;size_t got=fread(&ch,1,1,f);fclose(f);
  return got==1&&ch=='1';
 }
 return 0;
}
static inline void se_file_fast_init_entry_opt64(SeFileFast64Entry*e){
 if(!e||!se_file_fast_readfile_opt64())return;
 e->fast_read=1;
 e->ra_window=se_file_fast_readahead_bytes();
 const char*dp=getenv("SE64_FILE_FAST_DROP_PAGES");
 e->drop_pages=(dp&&!strcmp(dp,"1"))?1:0;
 long pg=sysconf(_SC_PAGESIZE);
 e->page_size=(pg>0&&(pg&(pg-1))==0)?(uint64_t)pg:UINT64_C(4096);
 e->ra_start=0;e->ra_end=0;e->seq_bytes=0;
}
static inline int se_file_fast_setup(SeFileFast64*s){
 if(!s)return-1;memset(s,0,sizeof(*s));return pthread_mutex_init(&s->gate,NULL);
}
static inline void se_file_fast_destroy(SeFileFast64*s){
 if(!s)return;
 for(unsigned i=0;i<s->count;++i){if(s->files[i].map&&s->files[i].map!=MAP_FAILED)munmap(s->files[i].map,s->files[i].length);close(s->files[i].fd);}
 pthread_mutex_destroy(&s->gate);memset(s,0,sizeof(*s));
}
static inline int se_file_fast_index(SeFileFast64*s,uint64_t token){for(unsigned i=0;i<s->count;++i)if(s->files[i].token==token)return(int)i;return-1;}
/* The fd alone cannot encode guest OVERLAPPED/NO_BUFFERING after a native
 * buffered fallback. Callers must exclude those guest modes from BOTH attach
 * APIs using the registry flags; checking native O_DIRECT is only a backstop.
 * Attach a freshly opened read-only regular fd (caller validated the open like
 * the reader profile in file_handles64.h). Allocates the next full64 token. */
static inline int se_file_fast_attach(SeFileFast64*s,int fd,uint64_t*token){
 int native_flags=fcntl(fd,F_GETFL);
 if(native_flags<0||(native_flags&se_file64_direct_flag()))return-1;
 struct stat status;
 if(fstat(fd,&status)||!S_ISREG(status.st_mode)||status.st_size<0)return-1;
 if(pthread_mutex_lock(&s->gate))return-2;
 if(s->count==SE_FILE_FAST64_MAX||s->sequence==UINT32_MAX){pthread_mutex_unlock(&s->gate);return-3;}
 uint8_t*map=(uint8_t*)mmap(NULL,(size_t)status.st_size,PROT_READ,MAP_PRIVATE,fd,0);
 if(map==MAP_FAILED){pthread_mutex_unlock(&s->gate);return-1;}
 uint64_t next=SE_FILE64_BASE+(++s->sequence);
 SeFileFast64Entry*e=&s->files[s->count++];
 *e=(SeFileFast64Entry){.token=next,.fd=fd,.map=map,.length=(uint64_t)status.st_size,.cursor=0};
 se_file_fast_init_entry_opt64(e);
 pthread_mutex_unlock(&s->gate);if(token)*token=next;return 0;
}
/* Attach a CALLER-OWNED token (the syscall layer's full64 handle from
 * se_file64_open_joined) over an INDEPENDENT descriptor of the same open
 * file: the caller passes a dup() of the registry fd, so the two layers have
 * independent close lifetimes but share the open-file description (offset).
 * `cursor` is the caller's authoritative position (lseek(fd,0,SEEK_CUR) at
 * attach time), so a handle that was already read/seeked through the syscall
 * layer before its first fast-routed call continues at the same byte.
 * Regular read-only files only; -3 table full or token already present. */
static inline int se_file_fast_attach_token(SeFileFast64*s,int fd,uint64_t token,uint64_t cursor){
 int native_flags=fcntl(fd,F_GETFL);
 if(native_flags<0||(native_flags&se_file64_direct_flag()))return-1;
 struct stat status;
 if(!s||fd<0||fstat(fd,&status)||!S_ISREG(status.st_mode)||status.st_size<0)return-1;
 if(pthread_mutex_lock(&s->gate))return-2;
 if(s->count==SE_FILE_FAST64_MAX||se_file_fast_index(s,token)>=0){pthread_mutex_unlock(&s->gate);return-3;}
 uint8_t*map=(uint8_t*)mmap(NULL,(size_t)status.st_size,PROT_READ,MAP_PRIVATE,fd,0);
 if(map==MAP_FAILED){pthread_mutex_unlock(&s->gate);return-1;}
 SeFileFast64Entry*e=&s->files[s->count++];
 *e=(SeFileFast64Entry){.token=token,.fd=fd,.map=map,.length=(uint64_t)status.st_size,.cursor=cursor};
 se_file_fast_init_entry_opt64(e);
 pthread_mutex_unlock(&s->gate);return 0;
}
/* Fast profile gates. Capture copies stay off unless the root-owned diagnostic
 * overlay opts in explicitly; readahead windows default 8MiB. */
static inline int se_file_fast_capture_enabled(void){const char*e=getenv("SE64_FILE_FAST_CAPTURE");return e&&e[0]=='1';}
static inline uint64_t se_file_fast_readahead_bytes(void){
 const char*e=getenv("SE64_FILE_FAST_READAHEAD");if(!e||!*e)return SE_FILE_FAST64_WINDOW;
 char*end=NULL;unsigned long long v=strtoull(e,&end,10);return end&&end!=e&&v<=UINT32_MAX?(uint64_t)v:0;
}
static inline void se_file_fast_readahead(const SeFileFast64Entry*e){
 uint64_t window=se_file_fast_readahead_bytes(),remain=e->length>e->cursor?e->length-e->cursor:0;
 if(!window||!remain)return;
 size_t span=(size_t)(remain<window?remain:window);
 (void)madvise(e->map+e->cursor,span,MADV_WILLNEED);
}
/* Opt-in for immutable read-only assets: retire complete consumed native pages
 * from this mapping's working set after copying them into guest memory. The
 * kernel file cache is retained; seeking back refaults the same original bytes.
 * Never apply this to guest/anonymous memory or use global fadvise eviction.
 * A partial current/EOF page stays mapped. Failure is only a missed RAM hint;
 * preserve host errno as well as all guest-visible ReadFile results/state. */
static inline void se_file_fast_drop_read_pages64(const SeFileFast64Entry*e,uint64_t offset,uint64_t bytes){
 const char*opt=getenv("SE64_FILE_FAST_DROP_PAGES");
 if(!opt||strcmp(opt,"1")||!bytes||!e||!e->map||e->map==MAP_FAILED||offset>e->length||bytes>e->length-offset)return;
 int saved_errno=errno;long native_page=sysconf(_SC_PAGESIZE);
 if(native_page>0){
  uint64_t page=(uint64_t)native_page;
  /* mmap supplies a native-page-aligned base; keep all advice inside it. */
  uint64_t begin=offset/page*page,end=(offset+bytes)/page*page;
  if(end>begin&&end<=SIZE_MAX)(void)madvise(e->map+(size_t)begin,(size_t)(end-begin),MADV_DONTNEED);
 }
 errno=saved_errno;
}
static inline void se_file_fast_drop_cached_pages64(const SeFileFast64Entry*e,uint64_t offset,uint64_t bytes){
 if(!bytes||!e||!e->map||e->map==MAP_FAILED||offset>e->length||bytes>e->length-offset||!e->page_size)return;
 int saved_errno=errno;uint64_t page=e->page_size;
 uint64_t begin=(offset/page)*page,end=((offset+bytes)/page)*page;
 if(end>begin&&end<=SIZE_MAX)(void)madvise(e->map+(size_t)begin,(size_t)(end-begin),MADV_DONTNEED);
 errno=saved_errno;
}
/* Opt-in (SE64_FAST_READFILE=1 / se64.fastread) adaptive, page-aligned, non-overlapping
 * sliding-window MADV_WILLNEED: suppresses readahead on random <64 KiB BSA probes and
 * issues at most one page-aligned MADV_WILLNEED per half-window on sequential streams. */
static inline void se_file_fast_madvise_window64(SeFileFast64Entry*e){
 if(!e->ra_window||e->cursor>=e->length||e->seq_bytes<UINT64_C(65536))return;
 uint64_t page=e->page_size?e->page_size:UINT64_C(4096);
 uint64_t win=(e->seq_bytes<=e->ra_window/4u)?(e->seq_bytes*4u):e->ra_window;
 if(win<UINT64_C(262144))win=UINT64_C(262144);
 if(win>e->ra_window)win=e->ra_window;
 uint64_t advised=(e->ra_end>e->ra_start)?(e->ra_end-e->ra_start):0;
 uint64_t half=advised?(advised>>1):(win>>1);
 if(half<page)half=page;
 int need=(e->cursor<e->ra_start)||(e->cursor>=e->ra_end)||
          (e->ra_end<e->length&&e->ra_end-e->cursor<=half);
 if(!need)return;
 uint64_t cur_page=e->cursor&~(page-1u);
 uint64_t start=(e->cursor>=e->ra_start&&e->cursor<e->ra_end&&e->ra_end>=cur_page)?e->ra_end:cur_page;
 uint64_t want_end=(win>e->length-e->cursor)?e->length:(e->cursor+win);
 uint64_t end=(want_end<e->length)?((want_end+page-1u)&~(page-1u)):e->length;
 if(end>e->length)end=e->length;
 if(end>start&&end<=SIZE_MAX){
  int saved_errno=errno;
  (void)madvise(e->map+(size_t)start,(size_t)(end-start),MADV_WILLNEED);
  errno=saved_errno;
 }
 e->ra_start=cur_page;e->ra_end=end;
}
/* ReadFile: TRUE with partial/zero counts at EOF, LastError preserved on
 * success, ERROR_INVALID_HANDLE(6) for unknown tokens. */
static inline int se_file_fast_read_import(SeCpu*c,SeFileFast64*s){
 uint64_t token=se_winarg(c,0),buffer=se_winarg(c,1),count_output=se_winarg(c,3),overlapped=se_winarg(c,4);uint32_t count=(uint32_t)se_winarg(c,2);if(c->error)return c->error;
 if(!count_output)return c->error=SE_TARGET;
 uint8_t*cnt_ptr=se_ptr(c,count_output,4,1);if(!cnt_ptr)return c->error;
 memset(cnt_ptr,0,4);
 if(overlapped)return c->error=SE_TARGET;uint8_t*output=count?se_ptr(c,buffer,count,1):NULL;if(c->error)return c->error;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_file_fast_index(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return se_file64_return(c,0,6);}
 SeFileFast64Entry*e=&s->files[index];
 if(!e->map||e->map==MAP_FAILED){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 uint64_t avail=e->length>e->cursor?e->length-e->cursor:0;
 uint32_t n=count<avail?count:(uint32_t)avail;
 if(n){uint64_t offset=e->cursor;memcpy(output,e->map+offset,n);e->cursor+=n;
  if(e->fast_read){
   e->seq_bytes+=n;
   if(e->drop_pages)se_file_fast_drop_cached_pages64(e,offset,n);
   se_file_fast_madvise_window64(e);
  }else{
   se_file_fast_drop_read_pages64(e,offset,n);
   uint64_t window=se_file_fast_readahead_bytes(),remain=e->length>e->cursor?e->length-e->cursor:0;
   if(remain){size_t span=(size_t)(remain<window?remain:window);(void)madvise(e->map+e->cursor,span,MADV_WILLNEED);}
  }
 }
 pthread_mutex_unlock(&s->gate);
 memcpy(cnt_ptr,&n,4);se_app_read_progress64(n);return c->error?c->error:se_crt_return(c,1);
}
/* GetFileSizeEx: full64 length from the mapped entry, no fstat syscall. */
static inline int se_file_fast_size_import(SeCpu*c,SeFileFast64*s){
 uint64_t token=se_winarg(c,0),output=se_winarg(c,1);if(c->error)return c->error;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;int index=se_file_fast_index(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return se_file64_return(c,0,6);}
 uint64_t length=s->files[index].length;pthread_mutex_unlock(&s->gate);
 se_store(c,output,length,8);return c->error?c->error:se_crt_return(c,1);
}
/* SetFilePointerEx with the same profile as file_handles64.h; keeps the native
 * fd offset in sync so non-mmap imports (GetFileTime/fstat) stay coherent. */
static inline int se_file_fast_seek_import(SeCpu*c,SeFileFast64*s){
 uint64_t token=se_winarg(c,0),distance=se_winarg(c,1),output=se_winarg(c,2);uint32_t method=(uint32_t)se_winarg(c,3);if(c->error)return c->error;
 if(method>2)return se_file64_return(c,0,87);
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_file_fast_index(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return se_file64_return(c,0,6);}
 if(output&&!se_ptr(c,output,8,1)){pthread_mutex_unlock(&s->gate);return c->error;}
 SeFileFast64Entry*e=&s->files[index];uint64_t base=0,target;
 if(method==1)base=e->cursor;
 if(method==2)base=e->length;
 if(method&&distance>INT64_MAX){
  uint64_t magnitude=UINT64_C(0)-distance;
  if(magnitude>base){pthread_mutex_unlock(&s->gate);return se_file64_return(c,0,131);}
  target=base-magnitude;
 }else{
  if(distance>INT64_MAX||base>INT64_MAX-distance){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
  target=base+distance;
 }
 off_t actual=lseek(e->fd,(off_t)target,SEEK_SET);
 if(actual<0){pthread_mutex_unlock(&s->gate);return se_file64_return(c,0,5);}
 if(e->fast_read&&target!=e->cursor){
  e->seq_bytes=0;
  if(target<e->ra_start||target>=e->ra_end){e->ra_start=0;e->ra_end=0;}
 }
 e->cursor=target;pthread_mutex_unlock(&s->gate);
 if(output)se_store(c,output,(uint64_t)actual,8);
 return c->error?c->error:se_file64_return(c,1,0);
}
/* Remove only the mmap duplicate. This deliberately does not touch SeCpu:
 * the owning syscall-layer CloseHandle must still close the original token and
 * perform the one guest RET. Returns 1 on clean eviction, 2 after cleanup error, 0 if absent, -1 on lock error. */
static inline int se_file_fast_evict_token(SeFileFast64*s,uint64_t token){
 if(!s||pthread_mutex_lock(&s->gate))return-1;int index=se_file_fast_index(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return 0;}
 SeFileFast64Entry*e=&s->files[index];int result=munmap(e->map,(size_t)e->length);int closed=close(e->fd);
 s->files[index]=s->files[--s->count];pthread_mutex_unlock(&s->gate);return(result||closed)?2:1;
}
/* Standalone CloseHandle profile, for callers whose registry is only this layer. */
static inline int se_file_fast_close_import(SeCpu*c,SeFileFast64*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 int evicted=se_file_fast_evict_token(s,token);if(evicted<0)return c->error=SE_TRAP;
 if(!evicted)return se_file64_return(c,0,6);
 return se_file64_return(c,evicted==1,evicted==1?0:6);
}
#endif
