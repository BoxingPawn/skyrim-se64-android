/* Private per-run evidence. Fixed 112-byte little-endian records:
 * index, status, word-count, up to 11 zero-padded qwords. No guest bytes
 * enter source control. Payload read captures remain separate and complete.
 * A write/flush failure terminates the diagnostic rather than lose evidence.
 * Callers serialize a stream under the process execution turn. */
#ifndef SE64_TRACE_STREAM64_H
#define SE64_TRACE_STREAM64_H
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
typedef struct{FILE*file;}SeTraceStream64;
static inline void se_trace_append64(SeTraceStream64*s,const char*path,uint64_t index,int status,const uint64_t*words,unsigned count){
 if(count>11)_Exit(13);
 if(!s->file){
  /* Per-run evidence file. A run that was killed (Android force-stop, SIGKILL) leaves the old
   * file behind; the next start must not die silently with exit 13 at its first traced call
   * (observed on the Tab S8 2026-11-08). Keep the old bytes for forensics, rotate to '.prev'
   * once, and never follow a symlink or clobber a non-regular file. */
  int fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
  if(fd<0&&errno==EEXIST){struct stat st;char previous[192];size_t length=strlen(path);
   if(lstat(path,&st)||!S_ISREG(st.st_mode)||length+6>sizeof previous)_Exit(13);
   memcpy(previous,path,length);memcpy(previous+length,".prev",6);
   if(rename(path,previous))_Exit(13);
   fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
  }
  if(fd<0)_Exit(13);
  s->file=fdopen(fd,"wb");
  if(!s->file){close(fd);_Exit(13);}
 }
 uint64_t values[14]={index,(uint64_t)(int64_t)status,count};unsigned char bytes[112];
 for(unsigned i=0;i<count;++i)values[i+3]=words[i];
 for(unsigned i=0;i<14;++i)for(unsigned j=0;j<8;++j)bytes[8*i+j]=(unsigned char)(values[i]>>(8*j));
 if(fwrite(bytes,1,sizeof bytes,s->file)!=sizeof bytes||fflush(s->file))_Exit(13);
}
static inline int se_trace_close64(SeTraceStream64*s){int rc=s->file?fclose(s->file):0;s->file=NULL;return rc;}
#endif
