/* App-class references must originate in a Java call, not FindClass on a
 * newly attached pthread (whose loader only knows boot classes). One global
 * class lives for the process; initialization happens before worker creation. */
#ifndef SE64_JAVA_NOTIFY64_H
#define SE64_JAVA_NOTIFY64_H
#include <jni.h>
typedef struct Se64JavaNotify64 {
 JavaVM *vm; jclass activity; jmethodID started, exited;
} Se64JavaNotify64;
static inline int se64_java_notify_init64(Se64JavaNotify64 *n,JNIEnv *env,jclass cls){
 if(n->activity)return 0;
 JavaVM *vm=NULL;if((*env)->GetJavaVM(env,&vm)!=JNI_OK)return -1;
 jmethodID start=(*env)->GetStaticMethodID(env,cls,"driverStarted","()V");
 if(!start){(*env)->ExceptionClear(env);return -1;}
 jmethodID end=(*env)->GetStaticMethodID(env,cls,"driverExit","(IIIJJ)V");
 if(!end){(*env)->ExceptionClear(env);return -1;}
 jclass global=(jclass)(*env)->NewGlobalRef(env,cls);
 if(!global){(*env)->ExceptionClear(env);return -1;}
 n->vm=vm;n->started=start;n->exited=end;n->activity=global;return 0;
}
static inline int se64_java_notify64(Se64JavaNotify64 *n,int exiting,int kind,int code,int sig,jlong ms,jlong frame){
 JNIEnv *env=NULL;int attached=0,result=-1;
 if(!n->activity||!n->vm)return -1;
 if((*n->vm)->GetEnv(n->vm,(void**)&env,JNI_VERSION_1_6)!=JNI_OK){
  if((*n->vm)->AttachCurrentThread(n->vm,&env,NULL)!=JNI_OK)return -1;
  attached=1;
 }
 if(exiting)(*env)->CallStaticVoidMethod(env,n->activity,n->exited,(jint)kind,(jint)code,(jint)sig,ms,frame);
 else (*env)->CallStaticVoidMethod(env,n->activity,n->started);
 if((*env)->ExceptionCheck(env))(*env)->ExceptionClear(env);else result=0;
 if(attached)(*n->vm)->DetachCurrentThread(n->vm);
 return result;
}
#endif
