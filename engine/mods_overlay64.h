/* Opt-in Data mods overlay + managed Plugins.txt (default OFF).
 *
 * Arming (once, post strict prefix, after the persistent profile bind):
 *   overlay dir = $SE64_MODS_DIR, else "./Mods" when the run-dir switch file
 *   "./se64.mods" exists; otherwise nothing changes (no log noise beyond one line).
 * The overlay mirrors Data: Mods/Foo.esp, Mods/Foo.bsa, Mods/meshes/... are seen
 * by the original engine as Data\Foo.esp ... (directory64.h resolution, overlay
 * wins over the original file; FindFirstFileA merges both listings). The
 * original Data tree is never written.
 *
 * Plugin activation: when the list file ($SE64_MODS_PLUGINS, else
 * "./se64.plugins") exists, the profile Plugins.txt (LocalAppData of the bound
 * profile) is rewritten atomically: the original header plus "*Name" per listed
 * plugin, in list order. A plugin is accepted only if it exists in Data or the
 * overlay as a regular non-symlink file and each TES4 MAST is a vanilla master,
 * a Skyrim.ccc entry or an earlier accepted plugin AND exists. Refused plugins
 * are logged and left out, so a missing master cannot crash the load. Without a
 * list file the profile Plugins.txt (maintained by the game) is left untouched.
 * Vanilla masters and Creation Club entries stay implicit (the engine loads
 * them before Plugins.txt entries in their original order). */
#ifndef SE64_MODS_OVERLAY64_H
#define SE64_MODS_OVERLAY64_H
#include "directory64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
enum{SE_MODS64_MAX=1024,SE_MODS64_FULL_MAX=254,SE_MODS64_MASTERS=64};
static int se_mods64_name_in_dir(const char*dir,const char*name){
 DIR*d=opendir(dir);if(!d)return 0;struct dirent*e;int hit=0;
 while((e=readdir(d)))if(se_folder_ascii_equal(e->d_name,name)){
  struct stat st;if(!fstatat(dirfd(d),e->d_name,&st,AT_SYMLINK_NOFOLLOW)&&S_ISREG(st.st_mode)){hit=1;break;}
 }
 closedir(d);return hit;
}
/* Opens Data\name from the overlay (preferred) or the original Data directory.
 * Regular non-symlink files only; writes the actual on-disk basename to actual_out. */
static FILE*se_mods64_open_plugin(const char*data_dir,const char*name,char actual_out[260]){
 const char*dirs[2]={se_data_overlay64.dir,data_dir};
 for(int k=0;k<2;++k){DIR*d=opendir(dirs[k]);if(!d)continue;struct dirent*e;int fd=-1;char actual[260]={0};
  while((e=readdir(d)))if(se_folder_ascii_equal(e->d_name,name)){
   size_t L=strlen(e->d_name);if(L<260){
    int t=openat(dirfd(d),e->d_name,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    struct stat st;if(t>=0&&!fstat(t,&st)&&S_ISREG(st.st_mode)){fd=t;memcpy(actual,e->d_name,L+1);break;}
    if(t>=0)close(t);
   }
  }
  closedir(d);if(fd>=0){FILE*f=fdopen(fd,"rb");if(f){if(actual_out)memcpy(actual_out,actual,sizeof actual);return f;}close(fd);}
 }
 return NULL;
}
/* TES4 header masters. Returns master count, -1 not a plugin, -2 compressed header, -3 malformed. */
static int se_mods64_masters(FILE*f,char masters[][260],int cap,uint32_t*flags_out){
 uint8_t h[24];if(fread(h,1,24,f)!=24||memcmp(h,"TES4",4))return -1;
 uint32_t size=h[4]|h[5]<<8|h[6]<<16|(uint32_t)h[7]<<24,flags=h[8]|h[9]<<8|h[10]<<16|(uint32_t)h[11]<<24;*flags_out=flags;
 if(flags&0x40000)return -2;if(size>(1u<<20))return -3;
 uint8_t*b=malloc(size?size:1);if(!b)return -3;if(fread(b,1,size,f)!=size){free(b);return -3;}
 int n=0;uint32_t big=0,o=0;
 while(o+6<=size){uint32_t len=b[o+4]|b[o+5]<<8;if(big){len=big;big=0;}
  if(!memcmp(b+o,"XXXX",4)&&len==4&&o+10<=size){big=b[o+6]|b[o+7]<<8|b[o+8]<<16|(uint32_t)b[o+9]<<24;o+=10;continue;}
  if(len>size-o-6){free(b);return -3;}
  if(!memcmp(b+o,"MAST",4)){if(n==cap||!len||len>=260||b[o+6+len-1]!=0||!b[o+6]){free(b);return -3;}memcpy(masters[n],b+o+6,len);++n;}
  o+=6+len;}
 free(b);if(o!=size)return -3;return n;
}
static int se_mods64_in_list(char list[][260],int count,const char*name){for(int i=0;i<count;++i)if(se_folder_ascii_equal(list[i],name))return 1;return 0;}
/* Returns accepted plugin count (>=0), -1 when the profile file could not be written. */
static int se_mods64_write_plugins(const char*game_native,const char*local_native,const char*list_path){
 FILE*in=fopen(list_path,"r");if(!in)return 0;
 static char accepted[SE_MODS64_MAX][260];int count=0,full_count=0;
 static char ccc[SE_MODS64_MAX][260];int ccc_count=0;char line[512],path[1024];
 snprintf(path,sizeof path,"%s/Skyrim.ccc",game_native);FILE*cf=fopen(path,"r");
 if(cf){while(ccc_count<SE_MODS64_MAX&&fgets(line,sizeof line,cf)){line[strcspn(line,"\r\n")]=0;if(line[0]&&strlen(line)<260)strcpy(ccc[ccc_count++],line);}fclose(cf);}
 static const char*const vanilla[]={"Skyrim.esm","Update.esm","Dawnguard.esm","HearthFires.esm","Dragonborn.esm"};
 char data_dir[1024];snprintf(data_dir,sizeof data_dir,"%s/Data",game_native);
 int first_line=1;
 while(fgets(line,sizeof line,in)){
  char*p=line;
  if(first_line){first_line=0;if((unsigned char)p[0]==0xEF&&(unsigned char)p[1]==0xBB&&(unsigned char)p[2]==0xBF)p+=3;}
  while(*p==' '||*p=='\t'||*p=='*')++p;p[strcspn(p,"\r\n")]=0;size_t L=strlen(p);while(L&&(p[L-1]==' '||p[L-1]=='\t'))p[--L]=0;
  if(!L||*p=='#')continue;
  int ascii=L<260;for(size_t i=0;i<L&&ascii;++i)if((unsigned char)p[i]<32||(unsigned char)p[i]>126||strchr("\\/:*?\"<>|",p[i]))ascii=0;
  const char*ext=L>4?p+L-4:"";
  if(!ascii||!(se_folder_ascii_equal(ext,".esp")||se_folder_ascii_equal(ext,".esm")||se_folder_ascii_equal(ext,".esl"))){fprintf(stderr,"mods_plugin refused name=%s reason=bad_name\n",p);continue;}
  int vanilla_hit=0;for(unsigned i=0;i<5;++i)if(se_folder_ascii_equal(p,vanilla[i]))vanilla_hit=1;
  if(vanilla_hit||se_mods64_in_list(ccc,ccc_count,p)||se_mods64_in_list(accepted,count,p)){fprintf(stderr,"mods_plugin skipped name=%s reason=implicit_or_duplicate\n",p);continue;}
  if(count==SE_MODS64_MAX){fprintf(stderr,"mods_plugin refused name=%s reason=list_full\n",p);continue;}
  char actual[260]={0};FILE*f=se_mods64_open_plugin(data_dir,p,actual);if(!f){fprintf(stderr,"mods_plugin refused name=%s reason=missing_file\n",p);continue;}
  static char masters[SE_MODS64_MASTERS][260];uint32_t flags=0;int m=se_mods64_masters(f,masters,SE_MODS64_MASTERS,&flags);fclose(f);
  if(m<0){fprintf(stderr,"mods_plugin refused name=%s reason=header_%d\n",p,m);continue;}
  const char*missing=NULL;
  for(int i=0;i<m&&!missing;++i){int known=se_mods64_in_list(accepted,count,masters[i])||se_mods64_in_list(ccc,ccc_count,masters[i]);
   for(unsigned v=0;v<5;++v)if(se_folder_ascii_equal(masters[i],vanilla[v]))known=1;
   if(!known||!(se_mods64_name_in_dir(se_data_overlay64.dir,masters[i])||se_mods64_name_in_dir(data_dir,masters[i])))missing=masters[i];}
  if(missing){fprintf(stderr,"mods_plugin refused name=%s reason=missing_master master=%s\n",p,missing);continue;}
  int is_esl=!!(flags&0x200);
  if(!is_esl&&full_count>=SE_MODS64_FULL_MAX){fprintf(stderr,"mods_plugin refused name=%s reason=full_slots_full\n",p);continue;}
  if(!is_esl)++full_count;
  strcpy(accepted[count++],actual[0]?actual:p);
  fprintf(stderr,"mods_plugin accepted index=%d name=%s masters=%d flags=0x%x esm=%u esl=%u full=%d\n",count,accepted[count-1],m,flags,!!(flags&1),is_esl,full_count);
 }
 fclose(in);
 char dir[1024],tmp[1100],final_path[1100];snprintf(dir,sizeof dir,"%s/Skyrim Special Edition GOG",local_native);
 if(mkdir(dir,0700)&&errno!=EEXIST){fprintf(stderr,"mods_plugins_txt_failed mkdir errno=%d\n",errno);return -1;}
 snprintf(final_path,sizeof final_path,"%s/Plugins.txt",dir);snprintf(tmp,sizeof tmp,"%s/Plugins.txt.se64tmp",dir);
 FILE*out=fopen(tmp,"wb");if(!out){fprintf(stderr,"mods_plugins_txt_failed open errno=%d\n",errno);return -1;}
 fputs("# This file is used by Skyrim to keep track of your downloaded content.\r\n# Please do not modify this file.\r\n",out);
 for(int i=0;i<count;++i)fprintf(out,"*%s\r\n",accepted[i]);
 int werr=ferror(out)||fflush(out);
 if(fclose(out))werr=1;
 if(werr||rename(tmp,final_path)){fprintf(stderr,"mods_plugins_txt_failed write errno=%d\n",errno);unlink(tmp);return -1;}
 fprintf(stderr,"mods_plugins_txt written=%s plugins=%d\n",final_path,count);return count;
}
static void se_mods_overlay64_arm(const char*game_native,const char*local_native){
 const char*dir=getenv("SE64_MODS_DIR");struct stat st;
 if(!dir||!*dir){if(stat("./se64.mods",&st))return;dir="./Mods";}
 if(stat(dir,&st)||!S_ISDIR(st.st_mode)||strlen(dir)>=sizeof se_data_overlay64.dir||strlen(game_native)>=sizeof se_data_overlay64.game){fprintf(stderr,"mods_overlay64 off reason=bad_dir dir=%s\n",dir);return;}
 strcpy(se_data_overlay64.dir,dir);strcpy(se_data_overlay64.game,game_native);
 se_vfs_neg_clear64();
 __atomic_store_n(&se_data_overlay64.armed,1,__ATOMIC_RELEASE);
 fprintf(stderr,"mods_overlay64 armed dir=%s game=%s\n",dir,game_native);
 const char*list=getenv("SE64_MODS_PLUGINS");if(!list||!*list)list="./se64.plugins";
 if(!stat(list,&st)&&S_ISREG(st.st_mode))(void)se_mods64_write_plugins(game_native,local_native,list);
 else fprintf(stderr,"mods_plugins_txt untouched (no list %s)\n",list);
}
#endif
