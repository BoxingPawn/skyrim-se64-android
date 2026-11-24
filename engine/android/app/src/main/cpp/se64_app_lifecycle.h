/* JNI lifecycle producer. JNI remains usable while SDL's event thread is
 * paused waiting for a surface. Only the UI thread changes flags; the input
 * mutex also serializes setup with any early callback. */
#include "app_lifecycle64.h"
static SeAppLifecycle64*se64_app_shared;
static uint32_t se64_app_flags;
static int se64_app_open(const char*directory){
 char path[640];int n=snprintf(path,sizeof path,"%s/app-lifecycle.bin",directory);
 if(n<0||(size_t)n>=sizeof path)return -1;
 /* Do not truncate a mapped inode left by an old process. */
 if(unlink(path)&&errno!=ENOENT)return -1;
 int fd=open(path,O_RDWR|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
 if(fd<0)return -1;
 if(ftruncate(fd,sizeof(SeAppLifecycle64))){close(fd);return -1;}
 void*m=mmap(NULL,sizeof(SeAppLifecycle64),PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);close(fd);
 if(m==MAP_FAILED)return -1;
 pthread_mutex_lock(&se64_player_lock);se64_app_shared=m;
 se_app_lifecycle_init64(se64_app_shared,(uint32_t)getpid(),se64_app_flags);
 pthread_mutex_unlock(&se64_player_lock);
 return setenv("SE64_APP_LIFECYCLE_SHM",path,1);
}
JNIEXPORT void JNICALL
Java_com_plum_se64_Se64Activity_nativeSetAppLifecycle(JNIEnv*env,jclass cls,jint flags){
 (void)env;(void)cls;if((uint32_t)flags&~SE_APP_ACTIVE64){LOGE("invalid lifecycle flags %d",flags);return;}
 pthread_mutex_lock(&se64_player_lock);se64_app_flags=(uint32_t)flags;
 if(se64_app_shared&&se_app_lifecycle_publish64(se64_app_shared,se64_app_flags)<0)LOGE("lifecycle companion corrupt");
 pthread_mutex_unlock(&se64_player_lock);
 se64_player_set_focus(se_app_lifecycle_active_word64((uint32_t)flags));
}
static void se64_app_back_key(int down){
 pthread_mutex_lock(&se64_player_lock);
 SePlayerEvent64 event={.kind=SE_PLAYER_KEY64,.code=SDL_SCANCODE_ESCAPE,.a=!!down};
 if(se64_player_shared&&se_player_push64(se64_player_shared,event)<0)LOGE("Back input queue failed");
 pthread_mutex_unlock(&se64_player_lock);
}
JNIEXPORT void JNICALL
Java_com_plum_se64_Se64Activity_nativeBackKey(JNIEnv*env,jclass cls,jboolean down){(void)env;(void)cls;se64_app_back_key(down);}
JNIEXPORT void JNICALL
Java_com_plum_se64_Se64Activity_nativeBackPressed(JNIEnv*env,jclass cls){(void)env;(void)cls;se64_app_back_key(1);se64_app_back_key(0);}

JNIEXPORT jlongArray JNICALL
Java_com_plum_se64_Se64Activity_nativeReadProgress(JNIEnv*env,jclass cls){
 (void)cls;jlong values[2]={0,0};
 if(se64_app_shared){values[0]=(jlong)__atomic_load_n(&se64_app_shared->read_operations,__ATOMIC_ACQUIRE);values[1]=(jlong)__atomic_load_n(&se64_app_shared->read_bytes,__ATOMIC_RELAXED);}
 jlongArray out=(*env)->NewLongArray(env,2);if(out)(*env)->SetLongArrayRegion(env,out,0,2,values);return out;
}
