/* Per-run WIC paths. The driver cwd is its owned run directory. Screenshot
 * root writes go to ./Screenshots/run-XXXXXX; the more specific Game/Data mapping stays
 * read-only and uses the existing original-data root. No GOG directory mkdir.
 */
#ifndef SE64_WIC_PATHS64_H
#define SE64_WIC_PATHS64_H
#include "folders64.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
typedef struct {
 SeFolder64 mappings[8];SeFolders64 folders;
 char data_guest[260],data_native[4096],screenshots[64];
} SeWicPaths64;
static inline int se_wic_paths_setup64(SeCpu*c,SeWicPaths64*s,const SeFolder64*game,const SeFolders64*profile){
 if(c->error)return c->error;
 if(!s||!game||!game->guest_path||!game->native_directory||!profile||!profile->folders||profile->count>6)return c->error=SE_TARGET;
 size_t g=strnlen(game->guest_path,260),n=strnlen(game->native_directory,4096);
 if(g<3||g>254||n==0||n>4090||game->guest_path[g-1]=='\\'||game->native_directory[n-1]=='/')return c->error=SE_TARGET;
 /* Created lazily, after the serialized strict prefix. Never accept a
  * symlink in place of the owned screenshot directory. */
 if(mkdir("./Screenshots",0700)&&errno!=EEXIST)return c->error=SE_TARGET;
 struct stat st;if(lstat("./Screenshots",&st)||!S_ISDIR(st.st_mode))return c->error=SE_TARGET;
 memcpy(s->screenshots,"./Screenshots/run-XXXXXX",sizeof "./Screenshots/run-XXXXXX");
 if(!mkdtemp(s->screenshots))return c->error=SE_TARGET;
 memcpy(s->data_guest,game->guest_path,g);memcpy(s->data_guest+g,"\\Data",6);
 memcpy(s->data_native,game->native_directory,n);memcpy(s->data_native+n,"/Data",6);
 size_t k=0;for(;k<profile->count;++k){s->mappings[k]=profile->folders[k];s->mappings[k].writable=1;}
 s->mappings[k++]=(SeFolder64){0,game->guest_path,s->screenshots,1};
 s->mappings[k++]=(SeFolder64){0,s->data_guest,s->data_native,0};
 s->folders=(SeFolders64){s->mappings,k,SE_FOLDER_ASCII_CASEFOLD|SE_FOLDER_LONGEST_PREFIX};
 return 0;
}
#endif
