/* Native WritePrivateProfileStringA on ordinary ASCII INI files under the
 * declared WRITABLE folder mappings (no registry IniFileMapping, BOM/Unicode,
 * Windows-directory default path or shared profile cache). Semantics:
 * key+value set (existing key line rewritten as "key=value"; a missing key is
 * inserted after the last non-comment entry line of the first matching section; a
 * missing section is appended as "[section]" CRLF "key=value" CRLF), NULL value
 * deletes the key, NULL key deletes the section with its entries. Lookup is
 * ASCII case-insensitive with surrounding blanks ignored, like the reader.
 * Untouched lines keep their original bytes. Exact Windows placement of new
 * entries/blank lines is a declared profile, not a byte oracle. NULL section
 * (cache flush), non-ASCII input/content, files >1MiB and unmapped paths stop.
 * Missing parent directory: FALSE/ERROR_PATH_NOT_FOUND. Read-only mappings
 * answer FALSE/ERROR_ACCESS_DENIED. Skyrim profile writes use save_scope64.
 * Return/TEB destinations are validated before native changes. Returns TRUE. */
#ifndef SE64_INI_WRITE64_H
#define SE64_INI_WRITE64_H
#include "ini_missing_int64.h"
typedef struct{size_t start,end,a,b;}SeIniLine64; /* raw [start,end) incl. LF; trimmed [a,b) */
static inline int se_ini_text_a(SeCpu*c,uint64_t address,char*out,size_t capacity){
 for(size_t i=0;i<capacity;++i){unsigned x=(unsigned)se_load(c,address+i,1);if(c->error)return c->error;if(x>127||x=='\r'||x=='\n')return c->error=SE_TARGET;out[i]=(char)x;if(!x)return 0;}
 return c->error=SE_TARGET;
}
static inline int se_ini_write_string_a_import(SeCpu*c,const SeFolders64*folders){
 uint64_t section_guest=se_winarg(c,0),key_guest=se_winarg(c,1),value_guest=se_winarg(c,2),filename=se_winarg(c,3);if(c->error)return c->error;
 if(!folders||!section_guest||!filename)return c->error=SE_TARGET;
 char section[256],key[256],value[4096];if(se_ini_name(c,section_guest,section))return c->error;
 if(key_guest&&se_ini_name(c,key_guest,key))return c->error;
 if(key_guest&&value_guest&&se_ini_text_a(c,value_guest,value,sizeof(value)))return c->error;
 if(strchr(section,']')||(key_guest&&strchr(key,'=')))return c->error=SE_TARGET;
 if(!se_ptr(c,c->r[4],8,0))return c->error;
 if(c->gs_base&&(c->gs_base>UINT64_MAX-0x68||!se_ptr(c,c->gs_base+0x68,4,1)))return c->error=SE_MEMORY;
 char name[260];size_t name_length;
 for(name_length=0;name_length<sizeof name;++name_length){
  if(filename+name_length<filename)return c->error=SE_MEMORY;
  name[name_length]=(char)se_load(c,filename+name_length,1);if(c->error)return c->error;if(!name[name_length])break;
 }
 if(name_length==sizeof name)return c->error=SE_TARGET;
 if(se_prefs_override64_match(c,filename)){static unsigned dropped;if(__atomic_fetch_add(&dropped,1,__ATOMIC_RELAXED)<8)fprintf(stderr,"nt64 control prefs_override write_dropped section=%s key=%s\n",section,key_guest?key:"(NULL)");return se_crt_return(c,1);}if(c->error)return c->error;
 if(se_save_scope_route64(c,name,SE_SAVE_PATH_WRITE))return c->error;
 SeFolders64 mapping=*folders;mapping.flags|=SE_FOLDER_ASCII_CASEFOLD;char leaf[260];uint32_t error;const SeFolder64*matched=NULL;
 int parent=se_folder_parent_path_map(c,&mapping,name,leaf,&error,&matched);
 if(c->error)return c->error;if(parent<0){if(error!=3)return c->error=SE_TARGET;se_win_error(c,3);return se_crt_return(c,0);}
 if(!matched->writable){close(parent);se_win_error(c,5);return c->error?c->error:se_crt_return(c,0);}
 uint8_t*data=NULL;size_t size=0;int fd=openat(parent,leaf,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0&&errno!=ENOENT){close(parent);return c->error=SE_TARGET;}
 if(fd>=0){struct stat st;if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size<0||st.st_size>1048576){close(fd);close(parent);return c->error=SE_TARGET;}
  if(!(st.st_mode&0222)){close(fd);close(parent);se_win_error(c,5);return c->error?c->error:se_crt_return(c,0);}
  size=(size_t)st.st_size;data=malloc(size+1);if(!data){close(fd);close(parent);return c->error=SE_MEMORY;}
  for(size_t off=0;off<size;){ssize_t n=read(fd,data+off,size-off);if(n<0&&errno==EINTR)continue;if(n<=0){free(data);close(fd);close(parent);return c->error=SE_TARGET;}off+=(size_t)n;}
  close(fd);for(size_t i=0;i<size;++i)if(!data[i]||data[i]>127){free(data);close(parent);return c->error=SE_TARGET;}}
 /* Locate the first matching section, its last non-blank line, and the key line. */
 size_t sec_start=SIZE_MAX,sec_end=SIZE_MAX,last_entry=SIZE_MAX,key_start=SIZE_MAX,key_end=SIZE_MAX;int in=0,done=0;
 for(size_t start=0;start<size&&!done;){size_t end=start;while(end<size&&data[end]!='\n')++end;size_t next=end+(end<size);
  size_t a=start,b=end;while(a<b&&(data[a]==' '||data[a]=='\t'||data[a]=='\r'))++a;while(b>a&&(data[b-1]==' '||data[b-1]=='\t'||data[b-1]=='\r'))--b;
  if(a<b&&data[a]=='['){size_t close_at=a+1;while(close_at<b&&data[close_at]!=']')++close_at;
   if(in){sec_end=start;done=1;break;}
   if(close_at<b&&se_ini_equal(data+a+1,close_at-a-1,section)){in=1;sec_start=start;last_entry=next;}}
  else if(in){if(a<b&&data[a]!=';')last_entry=next;
   if(a<b&&data[a]!=';'&&key_start==SIZE_MAX&&key_guest){size_t eq=a;while(eq<b&&data[eq]!='=')++eq;if(eq<b){size_t l=eq;while(l>a&&(data[l-1]==' '||data[l-1]=='\t'))--l;if(se_ini_equal(data+a,l-a,key)){key_start=start;key_end=next;}}}}
  start=next;}
 if(in&&sec_end==SIZE_MAX)sec_end=size;
 /* Compose replacement [cut_start,cut_end) -> insert. */
 /* Include space for BOTH the section header and the key/value line. */
 char line[sizeof(value)+sizeof(key)+sizeof(section)+16];size_t line_length=0;if(key_guest&&value_guest)line_length=(size_t)snprintf(line,sizeof(line),"%s=%s\r\n",key,value);
 size_t cut_start=size,cut_end=size;const char*insert=line;size_t insert_length=0;char header[256+8];
 if(!key_guest){if(in){cut_start=sec_start;cut_end=sec_end;}}                       /* delete section */
 else if(!value_guest){if(key_start!=SIZE_MAX){cut_start=key_start;cut_end=key_end;}} /* delete key */
 else if(key_start!=SIZE_MAX){cut_start=key_start;cut_end=key_end;insert_length=line_length;}
 else if(in){size_t at=last_entry;int need_newline=at>0&&data[at-1]!='\n';cut_start=cut_end=at;
  if(need_newline){memmove(line+2,line,line_length);line[0]='\r';line[1]='\n';line_length+=2;}insert_length=line_length;}
 else{int need_newline=size>0&&data[size-1]!='\n';size_t h=(size_t)snprintf(header,sizeof(header),"%s[%s]\r\n",need_newline?"\r\n":"",section);
  memmove(line+h,line,line_length);memcpy(line,header,h);line_length+=h;insert_length=line_length;}
 int changed=cut_start!=cut_end||insert_length;
 if(changed||fd<0){
  if(!changed&&fd<0){free(data);close(parent);return se_crt_return(c,1);} /* deleting from a missing file: nothing to write */
  int out=openat(parent,leaf,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW|O_CLOEXEC,0644);if(out<0){free(data);close(parent);return c->error=SE_TARGET;}
  struct{const void*p;size_t n;}parts[3]={{data,cut_start},{insert,insert_length},{data?data+cut_end:NULL,size-cut_end}};
  for(unsigned i=0;i<3;++i)for(size_t off=0;off<parts[i].n;){ssize_t n=write(out,(const uint8_t*)parts[i].p+off,parts[i].n-off);if(n<0&&errno==EINTR)continue;if(n<=0){close(out);free(data);close(parent);return c->error=SE_TARGET;}off+=(size_t)n;}
  if(close(out)){free(data);close(parent);return c->error=SE_TARGET;}
 }
 free(data);close(parent);return se_crt_return(c,1);
}
#endif
