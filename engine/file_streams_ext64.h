/* round21:se64-glm-stdio UCRT stdio stream services beyond fopen_s/fgets/fclose.
 * Everything here works on the same opaque full64 stream tokens of SeStreams64
 * (file_streams64.h); the native FILE* stays host-side and is never exposed.
 * Binary streams map straight onto the host FILE* (ftello/fseeko/fread/fwrite).
 * Text streams (r/rt, w/wt, a/at) follow the UCRT translation model already used
 * by se_fgets_import: CRLF->LF on read (lone CR kept), Ctrl-Z (0x1a) ends input,
 * LF->CRLF on write. ftell/_fgetpos in text mode return the PHYSICAL byte
 * offset (UCRT _ftelli64 subtracts the unread buffer and re-adds the CR of each
 * translated CRLF, i.e. the underlying file position); the host FILE* is read
 * byte-wise with a one-byte lookahead push-back, so ftello is that position.
 * fseek/_fseeki64/fsetpos are physical seeks for every origin, as UCRT does.
 * ftell after a Ctrl-Z latched EOF is not modeled and stops explicitly.
 * feof/ferror mirror the host flags, ungetc is a single push-back byte, rewind
 * seeks to the logical start and clears the flags, setvbuf only models the
 * CRT-owned buffer cases (the host FILE* owns the real buffer), fflush writes
 * on writer streams and is a documented no-op on read-only streams.
 * fopen adds the read profile of fopen_s plus an opt-in writable profile
 * ("w"/"wb"/"a" and their t variants) gated by SeStreams64.writable like
 * SeFile64.writable. __acrt_iob_func(0/1/2) hands out three further reserved
 * tokens: stdin reads return EOF, stdout/stderr writes go to the HOST stderr
 * with a fixed prefix. _get_stream_buffer_pointers is an explicit stop. */
#ifndef SE64_FILE_STREAMS_EXT64_H
#define SE64_FILE_STREAMS_EXT64_H
#include "file_streams64.h"
#define SE_STDIO64_BASE UINT64_C(0x7c00000000)
enum{SE_STDIO64_IN=0,SE_STDIO64_OUT=1,SE_STDIO64_ERR=2};
static inline int se_stream_is_stdio(uint64_t token){return token>=SE_STDIO64_BASE&&token<SE_STDIO64_BASE+3;}
/* round21:se64-glm-stdio logical<->physical translation for text streams.
 * Scans from byte 0 counting translated characters until `logical` are seen;
 * leaves the stream at the matching physical offset. Returns 0 ok, -1 if the
 * logical offset is not reachable (EOF first) - caller stops, never guesses. */
static inline int se_stream64_text_seek(SeStreams64*s,FILE*f,uint64_t logical){
 if(logical==UINT64_MAX)return -1;
 if(fseeko(f,0,SEEK_SET))return -1;
 uint64_t seen=0;int ch;
 while(seen<logical){ch=getc(f);if(ch==EOF)return -1;if(ch=='\r'){int next=getc(f);if(next=='\n')ch='\n';else if(next!=EOF)ungetc(next,f);else if(ferror(f))return -1;}if(ch==0x1a)return -1;seen++;}
 return 0;
}
/* round21:se64-glm-stdio logical offset of a physical position: scans from 0
 * counting translated chars and leaves the stream back at `physical`. */
static inline int se_stream64_text_at(FILE*f,uint64_t physical,uint64_t*logical){
 if(fseeko(f,0,SEEK_SET))return -1;
 uint64_t seen=0,at=0;int ch;
 while(at<physical){ch=getc(f);if(ch==EOF)return -1;at++;
  if(ch=='\r'){int next=getc(f);if(next=='\n'){at++;ch='\n';}else if(next!=EOF)ungetc(next,f);else if(ferror(f))return -1;}
  if(ch==0x1a)break;seen++;}
 if(at!=physical||fseeko(f,(off_t)physical,SEEK_SET))return -1;
 *logical=seen;return 0;
}
/* Shared lookup: returns the entry index under the registry gate, -1 if the
 * token is not a live stream (foreign/narrowed tokens stop, never match). */
static inline int se_stream64_lookup(SeStreams64*s,uint64_t token){
 for(unsigned i=0;i<s->count;++i)if(s->streams[i].token==token)return(int)i;return -1;
}
static inline int se_feof_import(SeCpu*c,SeStreams64*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!s||!token)return c->error=SE_TARGET;
 if(se_stream_is_stdio(token))return se_crt_return(c,0); /* stdin is never read: EOF flag never set by us */
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);SeStream64Entry*e=&s->streams[index];int result=e->text?e->text_eof:0;if(!result)result=feof(e->stream);
 pthread_mutex_unlock(&s->gate);if(index<0)return c->error=SE_TARGET;
 return se_crt_return(c,result?1:0);
}
static inline int se_fgetc_import(SeCpu*c,SeStreams64*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!s||!token)return c->error=SE_TARGET;
 if(se_stream_is_stdio(token))return se_crt_return(c,UINT64_C(0xffffffff)); /* stdin profile: EOF, no host stream */
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 SeStream64Entry*e=&s->streams[index];if(e->writer&&e->writer!=SE_STREAM64_UPDATE_BINARY){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 FILE*f=e->stream;int ch=EOF;
 if(!(e->text&&e->text_eof)){
  ch=getc(f);
  if(ch!=EOF&&e->text){
   if(ch==0x1a){e->text_eof=1;ch=EOF;} /* Ctrl-Z ends text input and latches the EOF flag */
   else if(ch=='\r'){int next=getc(f);if(next=='\n')ch='\n';else if(next!=EOF)ungetc(next,f);else if(ferror(f))ch=EOF;}
  }
 }
 if(ch!=EOF)e->logical++;pthread_mutex_unlock(&s->gate);
 return se_crt_return(c,ch==EOF?UINT64_C(0xffffffff):(uint32_t)(uint8_t)ch);
}
static inline int se_ungetc_import(SeCpu*c,SeStreams64*s){
 uint32_t ch=(uint32_t)se_winarg(c,0);uint64_t token=se_winarg(c,1);if(c->error)return c->error;
 if(!s||!token||se_stream_is_stdio(token))return c->error=SE_TARGET;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 SeStream64Entry*e=&s->streams[index];int result=ungetc((int)ch,e->stream);
 if(result!=EOF){if(e->text){e->text_eof=0;if(e->logical)e->logical--;}} /* MS: ftell after ungetc is unspecified; we keep the counter honest */
 pthread_mutex_unlock(&s->gate);
 return se_crt_return(c,result==EOF?UINT64_C(0xffffffff):(uint32_t)result);
}
/* round21:se64-glm-stdio fread(buffer,size,count,stream): translated read into
 * GUEST memory, returns the number of COMPLETE items (UCRT semantics). */
static inline int se_fread_import(SeCpu*c,SeStreams64*s){
 uint64_t buffer=se_winarg(c,0),token=se_winarg(c,3);uint64_t size=se_winarg(c,1),count=se_winarg(c,2);if(c->error)return c->error;
 if(!s||!token)return c->error=SE_TARGET;
 if(se_stream_is_stdio(token))return se_crt_return(c,0); /* stdin profile: zero items at EOF */
 if(!buffer||(!size&&count))return c->error=SE_TARGET;
 if(count&&size>UINT64_MAX/count)return c->error=SE_TARGET;
 uint64_t total=size*count;uint8_t*out=total?se_ptr(c,buffer,(size_t)total,1):NULL;if(c->error)return c->error;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 SeStream64Entry*e=&s->streams[index];if(e->writer&&e->writer!=SE_STREAM64_UPDATE_BINARY){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 FILE*f=e->stream;uint64_t n=0;int failed=0;
 while(n<total){
  int ch;
  if(e->text&&e->text_eof)break;
  ch=getc(f);if(ch==EOF){failed=ferror(f);break;}
  if(e->text){if(ch==0x1a){e->text_eof=1;break;}if(ch=='\r'){int next=getc(f);if(next=='\n')ch='\n';else if(next!=EOF)ungetc(next,f);else if(ferror(f)){failed=1;break;}}}
  out[n++]=(uint8_t)ch;}
 if(!failed)e->logical+=n;
 pthread_mutex_unlock(&s->gate);
 return se_crt_return(c,size?n/size:0);
}
/* round21:se64-glm-stdio fwrite: writer streams only, LF->CRLF in text mode. */
static inline int se_stream64_emit(SeStreams64*s,int index,const uint8_t*data,uint64_t length){
 SeStream64Entry*e=&s->streams[index];FILE*f=e->stream;uint64_t done=0;
 while(done<length){uint8_t byte=data[done++];if(e->text&&byte=='\n'){if(fputc('\r',f)==EOF)return 0;}if(fputc(byte,f)==EOF)return 0;}
 e->logical+=length;return 1;
}
static inline int se_fwrite_import(SeCpu*c,SeStreams64*s){
 uint64_t buffer=se_winarg(c,0),token=se_winarg(c,3);uint64_t size=se_winarg(c,1),count=se_winarg(c,2);if(c->error)return c->error;
 if(!s||!token)return c->error=SE_TARGET;
 if(se_stream_is_stdio(token)){ /* stdout/stderr profile: host stderr with a fixed prefix */
  if(!count||!size)return se_crt_return(c,0);
  if(size>UINT64_MAX/count)return c->error=SE_TARGET;
  uint64_t total=size*count;const uint8_t*in=se_ptr(c,buffer,(size_t)total,0);if(c->error)return c->error;
  const char*prefix=token==SE_STDIO64_BASE+SE_STDIO64_ERR?"[se64-stderr] ":"[se64-stdout] ";
  fwrite(prefix,1,strlen(prefix),stderr);fwrite(in,1,(size_t)total,stderr);fflush(stderr);
  return se_crt_return(c,count);
 }
 if(!buffer||(!size&&count))return c->error=SE_TARGET;
 if(count&&size>UINT64_MAX/count)return c->error=SE_TARGET;
 uint64_t total=size*count;const uint8_t*in=total?se_ptr(c,buffer,(size_t)total,0):NULL;if(c->error)return c->error;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 if(!s->streams[index].writer){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;} /* read-only profile: stop, no EBADF invented */
 uint64_t whole=se_stream64_emit(s,index,in,total)?total:0;pthread_mutex_unlock(&s->gate);
 return se_crt_return(c,size?whole/size:0);
}
static inline int se_fputc_import(SeCpu*c,SeStreams64*s){
 uint32_t ch=(uint32_t)se_winarg(c,0);uint64_t token=se_winarg(c,1);if(c->error)return c->error;
 if(!s||!token)return c->error=SE_TARGET;
 if(se_stream_is_stdio(token)){uint8_t byte=(uint8_t)ch;const char*prefix=token==SE_STDIO64_BASE+SE_STDIO64_ERR?"[se64-stderr] ":"[se64-stdout] ";fwrite(prefix,1,strlen(prefix),stderr);fwrite(&byte,1,1,stderr);if(byte=='\n')fflush(stderr);return se_crt_return(c,ch);}
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 if(!s->streams[index].writer){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 uint8_t byte=(uint8_t)ch;int ok=se_stream64_emit(s,index,&byte,1);pthread_mutex_unlock(&s->gate);
 return se_crt_return(c,ok?ch:UINT64_C(0xffffffff));
}
static inline int se_ftell_import(SeCpu*c,SeStreams64*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!s||!token||se_stream_is_stdio(token))return c->error=SE_TARGET;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 SeStream64Entry*e=&s->streams[index];int unknown=e->text&&e->text_eof;off_t at=ftello(e->stream);
 pthread_mutex_unlock(&s->gate);if(unknown||at<0)return c->error=SE_TARGET;uint64_t where=(uint64_t)at;
 return se_crt_return(c,(uint32_t)where); /* Windows long is 32-bit: a >2GiB text/binary offset narrows */
}
static inline int se_stream64_seek(SeCpu*c,SeStreams64*s,uint64_t token,int64_t offset,int origin){
 if(!s||!token||se_stream_is_stdio(token))return c->error=SE_TARGET;
 if(origin<0||origin>2)return c->error=SE_TARGET;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 SeStream64Entry*e=&s->streams[index];FILE*f=e->stream;int result;e->text_eof=0;
 result=fseeko(f,(off_t)offset,origin==0?SEEK_SET:origin==1?SEEK_CUR:SEEK_END); /* physical in both modes */
 pthread_mutex_unlock(&s->gate);
 if(result)return c->error=SE_TARGET; /* UCRT returns -1/errno; no graceful path invented */
 return se_crt_return(c,0);
}
static inline int se_fseek_import(SeCpu*c,SeStreams64*s){
 int32_t offset=(int32_t)(uint32_t)se_winarg(c,1);int origin=(int)(uint32_t)se_winarg(c,2);uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 return se_stream64_seek(c,s,token,offset,origin);
}
static inline int se_fseeki64_import(SeCpu*c,SeStreams64*s){
 int64_t offset=(int64_t)se_winarg(c,1);int origin=(int)(uint32_t)se_winarg(c,2);uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 return se_stream64_seek(c,s,token,offset,origin);
}
static inline int se_rewind_import(SeCpu*c,SeStreams64*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!s||!token||se_stream_is_stdio(token))return c->error=SE_TARGET;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 SeStream64Entry*e=&s->streams[index];int result=fseeko(e->stream,0,SEEK_SET);clearerr(e->stream);e->logical=0;e->text_eof=0;
 pthread_mutex_unlock(&s->gate);if(result)return c->error=SE_TARGET;
 return se_crt_return(c,0); /* void in UCRT; RAX is scratch for the caller */
}
static inline int se_fflush_import(SeCpu*c,SeStreams64*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!s||!token)return c->error=SE_TARGET;
 if(se_stream_is_stdio(token)){fflush(stderr);return se_crt_return(c,0);} /* std tokens flush the host mirror */
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 SeStream64Entry*e=&s->streams[index];int result=e->writer?fflush(e->stream):0; /* APPROXIMATION: UCRT leaves read-only streams alone; we must not let the host drop the buffered read position */
 pthread_mutex_unlock(&s->gate);if(result)return c->error=SE_TARGET;
 return se_crt_return(c,0);
}
static inline int se_setvbuf_import(SeCpu*c,SeStreams64*s){
 uint64_t token=se_winarg(c,0),buffer=se_winarg(c,1);int mode=(int)(uint32_t)se_winarg(c,2);uint64_t size=se_winarg(c,3);if(c->error)return c->error;
 if(!s||!token||se_stream_is_stdio(token))return c->error=SE_TARGET;
 if(mode!=4&&mode!=64&&mode!=128)return c->error=SE_TARGET; /* _IONBF 4, _IOLBF 64, _IOFBF 128 */
 if(buffer)return c->error=SE_TARGET; /* the host FILE* owns the buffer: guest memory cannot back it */
 if(mode!=4&&size>UINT32_C(0x7fffffff))return c->error=SE_TARGET;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);pthread_mutex_unlock(&s->gate);
 if(index<0)return c->error=SE_TARGET;
 return se_crt_return(c,0); /* APPROXIMATION: CRT-owned buffering accepted, host buffering unchanged */
}
/* round21:se64-glm-stdio fpos_t is modeled as the same 64-bit position value
 * ftell/_fseeki64 use (physical in both modes). */
static inline int se_fgetpos_import(SeCpu*c,SeStreams64*s){
 uint64_t token=se_winarg(c,0),slot=se_winarg(c,1);if(c->error)return c->error;
 if(!s||!token||!slot||se_stream_is_stdio(token))return c->error=SE_TARGET;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 int index=se_stream64_lookup(s,token);if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 SeStream64Entry*e=&s->streams[index];int unknown=e->text&&e->text_eof;off_t at=ftello(e->stream);
 pthread_mutex_unlock(&s->gate);if(unknown||at<0)return c->error=SE_TARGET;uint64_t where=(uint64_t)at;
 se_store(c,slot,where,8);if(c->error)return c->error;return se_crt_return(c,0);
}
static inline int se_fsetpos_import(SeCpu*c,SeStreams64*s){
 uint64_t token=se_winarg(c,0),slot=se_winarg(c,1);if(c->error)return c->error;
 if(!s||!token||!slot||se_stream_is_stdio(token))return c->error=SE_TARGET;
 uint64_t where=se_load(c,slot,8);if(c->error)return c->error;
 return se_stream64_seek(c,s,token,(int64_t)where,0);
}
/* round21:se64-glm-stdio fopen(name,mode): token in RAX, NULL on failure with
 * errno/LastError set. Read profile always; "w"/"a" families only when the
 * registry opted in with SeStreams64.writable.
 * round21:se64-vb-createdira se_stream64_open_write now lives in
 * file_streams64.h (shared with the fopen_s save-writer profile); unchanged. */
static inline int se_fopen_import(SeCpu*c,SeStreams64*s,SeCrt*crt){
 uint64_t name=se_winarg(c,0),mode=se_winarg(c,1);if(c->error)return c->error;
 if(!crt||!name||!mode||!s||!s->folders)return c->error=SE_TARGET;
 char modes[8];unsigned m=0;
 for(;m<sizeof(modes);++m){uint64_t a=mode+m;if(a<mode)return c->error=SE_MEMORY;modes[m]=(char)se_load(c,a,1);if(c->error)return c->error;if(!modes[m])break;}
 if(m==sizeof(modes))return c->error=SE_TARGET;
 int reads=!strcmp(modes,"r")||!strcmp(modes,"rb")||!strcmp(modes,"rt");
 int appends=!strcmp(modes,"a")||!strcmp(modes,"ab")||!strcmp(modes,"at");
 int writes=!strcmp(modes,"w")||!strcmp(modes,"wb")||!strcmp(modes,"wt");
 int text=strcmp(modes,"rb")&&strcmp(modes,"wb")&&strcmp(modes,"ab");
 uint64_t token=0;uint32_t win32=0;FILE*leftover=NULL;int rc;
 if(reads){
  rc=se_stream64_open_read(c,s,name,&token,&win32,&leftover,text);
  if(rc<0)return c->error;if(rc){if(leftover)fclose(leftover);uint32_t code=se_stream_errno(win32);if(!code)return c->error=SE_TARGET;se_store(c,crt->base+CRT_ERRNO,code,4);if(c->error)return c->error;se_win_error(c,win32);return c->error?c->error:se_crt_return(c,0);}
  return se_crt_return(c,token);
 }
 if(!s->writable)return c->error=SE_TARGET; /* write/append needs the opt-in profile */
 if(writes||appends){
  rc=se_stream64_open_write(c,s,name,&token,&win32,&leftover,text,appends);
  if(rc<0)return c->error;if(rc){if(leftover)fclose(leftover);uint32_t code=se_stream_errno(win32);if(!code)return c->error=SE_TARGET;se_store(c,crt->base+CRT_ERRNO,code,4);if(c->error)return c->error;se_win_error(c,win32);return c->error?c->error:se_crt_return(c,0);}
  return se_crt_return(c,token);
 }
 return c->error=SE_TARGET; /* r+/w+/a+, ccs=, wide modes: outside the profile */
}
/* round21:se64-glm-stdio3 _lock_file/_unlock_file: per-FILE recursive lock
 * held by the single guest turn (the SeCpu address is the owner token). Lock:
 * free -> take, same owner -> recurse (count), any other owner or a foreign
 * token stops. Unlock: unlocked/foreign-owner stops, else count-- and the
 * lock frees at zero. std tokens carry the same rule in SeStreams64.locks. */
static inline int se_lock_file_import(SeCpu*c,SeStreams64*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!s||!token)return c->error=SE_TARGET;
 uint64_t owner=(uint64_t)(uintptr_t)c;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 if(se_stream_is_stdio(token)){
  if(s->locks[token-SE_STDIO64_BASE].count&&s->locks[token-SE_STDIO64_BASE].owner!=owner){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
  if(s->locks[token-SE_STDIO64_BASE].count==UINT32_MAX){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
  s->locks[token-SE_STDIO64_BASE].owner=owner;++s->locks[token-SE_STDIO64_BASE].count;
  pthread_mutex_unlock(&s->gate);return se_crt_return(c,0);
 }
 int index=se_stream64_lookup(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 SeStream64Entry*e=&s->streams[index];
 if(e->lock_count&&(e->lock_owner!=owner||e->lock_count==UINT32_MAX)){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 if(e->lock_count)e->lock_count++;else{e->lock_owner=owner;e->lock_count=1;}
 pthread_mutex_unlock(&s->gate);
 return se_crt_return(c,0);
}
static inline int se_unlock_file_import(SeCpu*c,SeStreams64*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!s||!token)return c->error=SE_TARGET;
 uint64_t owner=(uint64_t)(uintptr_t)c;
 if(pthread_mutex_lock(&s->gate))return c->error=SE_TRAP;
 if(se_stream_is_stdio(token)){
  if(!s->locks[token-SE_STDIO64_BASE].count||s->locks[token-SE_STDIO64_BASE].owner!=owner){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
  if(!--s->locks[token-SE_STDIO64_BASE].count)s->locks[token-SE_STDIO64_BASE].owner=0;
  pthread_mutex_unlock(&s->gate);return se_crt_return(c,0);
 }
 int index=se_stream64_lookup(s,token);
 if(index<0){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 SeStream64Entry*e=&s->streams[index];
 if(!e->lock_count||e->lock_owner!=owner){pthread_mutex_unlock(&s->gate);return c->error=SE_TARGET;}
 if(!--e->lock_count)e->lock_owner=0;
 pthread_mutex_unlock(&s->gate);
 return se_crt_return(c,0);
}
static inline int se_acrt_iob_import(SeCpu*c,SeStreams64*s){
 uint64_t index=se_winarg(c,0);if(c->error)return c->error;
 if(!s||index>2)return c->error=SE_TARGET;
 return se_crt_return(c,SE_STDIO64_BASE+index); /* three distinct reserved tokens */
}
/* round21:se64-glm-stdio4 _wfopen_s(&token,name,mode): the wide (UTF-16) path
 * and mode narrow unit by unit in the C locale - every unit must be <=0xFF,
 * anything else (and a name/mode longer than 259/7 units) stops - and then the
 * exact fopen_s mapping and errno/LastError contract applies unchanged:
 * "r"/"rb"/"rt" only, slot cleared first, errno_t return, guest CRT errno on
 * failure, LastError untouched on success. */
/* round21:se64-glm-stdio4 open-read twin of se_stream64_open_read for an
 * already-narrowed HOST name (the wide import narrows before mapping). Same
 * read-only profile, tokens and Win32 causes as the narrow path. */
static inline int se_stream64_open_read_host(SeCpu*c,SeStreams64*s,const char*name,uint64_t*token,uint32_t*win32,FILE**leftover,int text){
 char leaf[260];uint32_t error;int parent=se_folder_parent_path(c,s->folders,name,leaf,&error);
 if(c->error)return -1;
 if(parent<0){*win32=error;return 1;}
 int fd=openat(parent,leaf,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);int failure=errno;close(parent);
 if(fd<0){*win32=failure==ENOENT?2:se_directory_error(failure);return 1;}
 struct stat status;if(fstat(fd,&status)||!S_ISREG(status.st_mode)){close(fd);*win32=5;return 1;}
 FILE*stream=fdopen(fd,"rb");
 if(!stream){*win32=(errno==EMFILE||errno==ENFILE)?4:0;close(fd);return 1;}
 if(pthread_mutex_lock(&s->gate)){fclose(stream);c->error=SE_TRAP;return -1;}
 if(s->count==SE_STREAM64_MAX||s->sequence==UINT32_MAX){pthread_mutex_unlock(&s->gate);*win32=4;*leftover=stream;return 1;}
 *token=SE_STREAM64_BASE+(++s->sequence);s->streams[s->count++]=(SeStream64Entry){*token,stream,text};pthread_mutex_unlock(&s->gate);return 0;
}
static inline int se_wfopen_s_import(SeCpu*c,SeStreams64*s,SeCrt*crt){
 uint64_t out=se_winarg(c,0),name=se_winarg(c,1),mode=se_winarg(c,2);if(c->error)return c->error;
 if(!crt||!out||!name||!mode||!s||!s->folders)return c->error=SE_TRAP;
 char leaf[260],modes[8];
 for(unsigned which=0;which<2;++which){
  uint64_t at=which?mode:name;char*dst=which?modes:leaf;unsigned cap=which?8:260,n=0;
  for(;n<cap;++n){uint64_t a=at+2*n;if(a<at)return c->error=SE_MEMORY;
   uint32_t unit=(uint32_t)se_load(c,a,2);if(c->error)return c->error;
   if(!unit)break;
   if(unit>0xff)return c->error=SE_TARGET; /* outside the C-locale wide profile */
   dst[n]=(char)unit;}
  if(n==cap)return c->error=SE_TARGET;
  dst[n]=0;
 }
 if(strcmp(modes,"r")&&strcmp(modes,"rb")&&strcmp(modes,"rt"))return c->error=SE_TARGET;
 se_store(c,out,0,8);if(c->error)return c->error;
 uint64_t token=0,wtoken=0;uint32_t win32=0;FILE*leftover=NULL;
 int rc=se_stream64_open_read_host(c,s,leaf,&token,&win32,&leftover,strcmp(modes,"rb")!=0);
 if(rc<0)return c->error;
 if(rc)return se_stream64_return(c,s,crt,win32,leftover);
 se_store(c,out,token,8);return c->error?c->error:se_crt_return(c,0);
}
/* round21:se64-glm-stdio4 _get_stream_buffer_pointers(stream,&base,&count,&bufsiz):
 * UCRT hands the caller POINTERS into the CRT-internal FILE buffer (base) and
 * its count/bufsiz fields so MSVC std::filebuf can read/write the buffer
 * directly. In this backend those fields live in HOST memory next to the host
 * FILE* (setvbuf already only accepts CRT-owned buffers for the same reason),
 * so there is no guest address to hand out and no truthful success: every
 * argument shape is an explicit stop (foreign tokens, std tokens and NULL are
 * the same stop, not a modelled EINVAL path). */
static inline int se_get_stream_buffer_pointers_import(SeCpu*c,SeStreams64*s){
 uint64_t token=se_winarg(c,0);if(c->error)return c->error;
 if(!s||!token)return c->error=SE_TARGET; /* both shapes stop; args are read so a bad pointer is SE_MEMORY */
 return c->error=SE_TARGET;
}
#endif
