/* Persistent Android player storage. The strict-prefix fixture continues using
 * ./Documents and ./LocalAppData; bind these buffers once, before releasing
 * the guest turn at the post-prefix checkpoint. No guest state is changed.
 * The caller supplies an app-owned, already-created private profile root.
 * Existing files, other profiles and legacy run backups are never replaced. */
#ifndef SE64_ANDROID_SAVE_PROFILE64_H
#define SE64_ANDROID_SAVE_PROFILE64_H
#include <dirent.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
enum { SE64_PROFILE_PATH_MAX=1024 };
/* Every failed syscall is reported before cleanup can replace errno. Directory
 * fsync is unsupported by some Android filesystems/policies; tolerate only that
 * operation on a verified directory. Regular-file flushes remain mandatory. */
static inline void se64_profile_identity64(const char*root){
 int saved=errno;char cwd[SE64_PROFILE_PATH_MAX]="(unavailable)",context[256]="(unavailable)";
 (void)getcwd(cwd,sizeof cwd);
 int fd=open("/proc/self/attr/current",O_RDONLY|O_CLOEXEC);
 if(fd>=0){ssize_t n=read(fd,context,sizeof context-1);if(n>0){context[n]=0;context[strcspn(context,"\r\n")]=0;}close(fd);}
 fprintf(stderr,"persistent_save_profile_begin pid=%lu uid=%lu euid=%lu gid=%lu context=%s cwd=%s root=%s fixture=.\n",(unsigned long)getpid(),(unsigned long)getuid(),(unsigned long)geteuid(),(unsigned long)getgid(),context,cwd,root?root:"(unset)");errno=saved;
}
static inline int se64_profile_error64(const char*op,const char*path){
 int saved=errno;fprintf(stderr,"persistent_save_profile_syscall_failed op=%s path=%s errno=%d uid=%lu euid=%lu gid=%lu\n",op,path?path:"(fd)",saved,(unsigned long)getuid(),(unsigned long)geteuid(),(unsigned long)getgid());errno=saved;return -1;
}
static inline int se64_profile_dir64(int parent,const char*name){
 if(mkdirat(parent,name,0700)&&errno!=EEXIST)return se64_profile_error64("mkdirat",name);
 int fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0)return se64_profile_error64("openat_directory",name);return fd;
}
static inline int se64_profile_sync64(int fd){int r;do{r=fsync(fd);}while(r&&errno==EINTR);return r;}
static inline int se64_profile_syncdir64(int fd){
 struct stat st;if(fstat(fd,&st))return se64_profile_error64("fstat_sync_directory",NULL);
 if(!S_ISDIR(st.st_mode)){errno=ENOTDIR;return se64_profile_error64("sync_directory_type",NULL);}
 if(!se64_profile_sync64(fd))return 0;
 if(errno==EINVAL||errno==EACCES){
  int saved=errno;fprintf(stderr,"persistent_save_profile_directory_sync_unavailable errno=%d file_flushes_required=1\n",saved);errno=saved;return 0;
 }
 return se64_profile_error64("fsync_directory",NULL);
}
/* Android policies/filesystems can deny hard links even within app storage.
 * Prefer atomic no-replace rename; fall back only when that operation is
 * unsupported, never to a check-then-overwriting rename. Return 1 for EEXIST. */
static inline int se64_profile_publish64(int dest,const char*temp,const char*name){
#ifdef SYS_renameat2
 if(!syscall(SYS_renameat2,dest,temp,dest,name,1u))return 0; /* RENAME_NOREPLACE */
 if(errno==EEXIST)return 1;
 if(errno!=ENOSYS&&errno!=EINVAL&&errno!=EOPNOTSUPP)
  return se64_profile_error64("rename_seed_no_replace",name);
#endif
 if(linkat(dest,temp,dest,name,0))return errno==EEXIST?1:se64_profile_error64("link_seed_no_replace",name);
 return 0;
}
/* Seed only absent default INI files from the just-executed owned fixture.
 * An existing profile INI always wins, including spelling variations. */
static inline int se64_profile_seed64(int source,int dest,const char*name){
 int in=-1,out=-1,result=-1,saved,created=0;struct stat st;char buf[4096],temp[80];
 /* directory64.h's casefold resolver is deliberately not a dependency here;
  * enumerate names so first seeding cannot introduce a case alias. */
 int scan=openat(dest,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
 if(scan<0)return se64_profile_error64("open_seed_directory",name);
 DIR*d=fdopendir(scan);if(!d){saved=errno;close(scan);errno=saved;return se64_profile_error64("fdopendir_seed",name);}
 struct dirent*entry;int exists=0;
 saved=0;for(;;){errno=0;entry=readdir(d);if(!entry){saved=errno;break;}if(!strcasecmp(entry->d_name,name)){exists=1;break;}}
 if(closedir(d)&&!saved)saved=errno;
 if(saved){errno=saved;return se64_profile_error64("read_seed_directory",name);}if(exists)return 0;
 in=openat(source,name,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
 if(in<0)return errno==ENOENT?0:se64_profile_error64("open_fixture_ini",name);
 if(fstat(in,&st)){se64_profile_error64("fstat_fixture_ini",name);goto done;}
 if(!S_ISREG(st.st_mode)||st.st_size<0||st.st_size>65536){errno=EINVAL;se64_profile_error64("fixture_ini_type_size",name);goto done;}
 for(unsigned i=0;i<100;++i){
  snprintf(temp,sizeof temp,".se64-seed-%ld-%u",(long)getpid(),i);
  out=openat(dest,temp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
  if(out>=0){created=1;break;}if(errno!=EEXIST){se64_profile_error64("create_seed_temp",temp);goto done;}
 }
 if(out<0){se64_profile_error64("seed_temp_collision_limit",name);goto done;}
 off_t remaining=st.st_size;
 while(remaining){ssize_t n=read(in,buf,remaining<(off_t)sizeof buf?(size_t)remaining:sizeof buf);
  if(n<0&&errno==EINTR)continue;if(n<=0){if(!n)errno=EIO;se64_profile_error64("read_fixture_ini",name);goto done;}
  for(ssize_t off=0;off<n;){ssize_t k=write(out,buf+off,(size_t)(n-off));if(k<0&&errno==EINTR)continue;if(k<=0){if(!k)errno=EIO;se64_profile_error64("write_seed_temp",name);goto done;}off+=k;}
  remaining-=n;
 }
 if(se64_profile_sync64(out)){se64_profile_error64("fsync_seed_file",name);goto done;}
 if(close(out)){out=-1;se64_profile_error64("close_seed_temp",name);goto done;}out=-1;
 if(se64_profile_publish64(dest,temp,name)<0)goto done;
 /* Successful rename consumed temp; link or EEXIST leaves it to remove. */
 if(unlinkat(dest,temp,0)&&errno!=ENOENT){se64_profile_error64("unlink_seed_temp",name);goto done;}created=0;
 if(se64_profile_syncdir64(dest))goto done;
 result=0;
done:saved=errno;if(out>=0)close(out);if(in>=0)close(in);
 if(created)unlinkat(dest,temp,0);
 errno=saved;return result;
}
/* Both outputs remain byte-identical on failure and when root is unset.
 * root must be absolute and canonical (no dot or empty components). */
static inline int se64_profile_bind64(const char*root,const char*fixture,
                                     char documents[SE64_PROFILE_PATH_MAX],char local[SE64_PROFILE_PATH_MAX]){
 int base=-1,docs=-1,app=-1,games=-1,game=-1,saves=-1,source=-1,result=-1,saved;
 char docpath[SE64_PROFILE_PATH_MAX],apppath[SE64_PROFILE_PATH_MAX];
 if(!root||!*root)return 0;
 size_t n=strnlen(root,SE64_PROFILE_PATH_MAX);
 if(n<2||n>=SE64_PROFILE_PATH_MAX||root[0]!='/'||root[n-1]=='/'||!fixture){errno=EINVAL;return -1;}
 for(size_t i=1;i<n;){size_t j=i;while(j<n&&root[j]!='/')++j;size_t k=j-i;
  if(!k||(k==1&&root[i]=='.')||(k==2&&root[i]=='.'&&root[i+1]=='.')){errno=EINVAL;return -1;}i=j+1;
 }
 if(snprintf(docpath,sizeof docpath,"%s/Documents",root)>=(int)sizeof docpath||snprintf(apppath,sizeof apppath,"%s/LocalAppData",root)>=(int)sizeof apppath){errno=ENAMETOOLONG;return -1;}
 base=open(root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(base<0){se64_profile_error64("open_profile_root",root);goto done;}
 docs=se64_profile_dir64(base,"Documents");if(docs<0)goto done;
 app=se64_profile_dir64(base,"LocalAppData");if(app<0)goto done;
 games=se64_profile_dir64(docs,"My Games");if(games<0)goto done;
 static const char*const editions[]={"Skyrim Special Edition","Skyrim Special Edition GOG"};
 for(unsigned i=0;i<2;++i){
  int appgame=se64_profile_dir64(app,editions[i]);if(appgame<0)goto done;
  int synced=se64_profile_syncdir64(appgame);int syncerror=errno;close(appgame);if(synced){errno=syncerror;goto done;}
  game=se64_profile_dir64(games,editions[i]);if(game<0)goto done;
  saves=se64_profile_dir64(game,"Saves");if(saves<0)goto done;
  if(se64_profile_syncdir64(saves)||se64_profile_syncdir64(game))goto done;close(saves);saves=-1;
  char path[SE64_PROFILE_PATH_MAX];
  if(snprintf(path,sizeof path,"%s/Documents/My Games/%s",fixture,editions[i])>=(int)sizeof path){errno=ENAMETOOLONG;goto done;}
  source=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
  if(source<0&&errno!=ENOENT){se64_profile_error64("open_fixture_ini_directory",path);goto done;}
  if(source>=0){
   if(se64_profile_seed64(source,game,"Skyrim.INI")||se64_profile_seed64(source,game,"SkyrimPrefs.ini"))goto done;
   close(source);source=-1;
  }
  close(game);game=-1;
 }
 if(se64_profile_syncdir64(games)||se64_profile_syncdir64(docs)||se64_profile_syncdir64(app)||se64_profile_syncdir64(base))goto done;
 memcpy(documents,docpath,strlen(docpath)+1);memcpy(local,apppath,strlen(apppath)+1);result=1;
done:saved=errno;if(source>=0)close(source);if(saves>=0)close(saves);if(game>=0)close(game);if(games>=0)close(games);if(app>=0)close(app);if(docs>=0)close(docs);if(base>=0)close(base);errno=saved;return result;
}
#endif
