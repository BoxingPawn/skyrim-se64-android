/* ADVAPI32 registry as a process-local in-memory tree, initially empty.
 * Predefined HKEY_* roots are constants; RegCreateKeyExA creates/opens nested
 * keys under them and returns opaque full64 handles. Values are REG_SZ,
 * REG_DWORD and REG_BINARY with a bounded payload; nothing is persisted to a
 * real native registry. Enum/delete/tree/flush/key-query APIs stay stops.
 * round21:se64-glm-k32res
 */
#ifndef SE64_REGISTRY64_H
#define SE64_REGISTRY64_H
#include "abi.h"
#include <pthread.h>
enum{SE_REG_KEYS64=64,SE_REG_VALUES64=8,SE_REG_NAME64=256,SE_REG_DATA64=512,
     SE_REG_SZ=1,SE_REG_BINARY=3,SE_REG_DWORD=4,SE_REG_ROOTS=5};
#define SE_REG_HANDLE_BASE64 UINT64_C(0x7a00000000)
enum{SE_HKEY_CLASSES_ROOT=0x80000000,SE_HKEY_CURRENT_USER=0x80000001,SE_HKEY_LOCAL_MACHINE=0x80000002,
     SE_HKEY_USERS=0x80000003,SE_HKEY_CURRENT_CONFIG=0x80000005};
typedef struct{char name[SE_REG_NAME64];uint32_t type,size;uint8_t data[SE_REG_DATA64];}SeRegValue64;
typedef struct{uint64_t parent;uint64_t self;char name[SE_REG_NAME64];SeRegValue64 values[SE_REG_VALUES64];unsigned value_count;unsigned used;}SeRegKey64;
/* round21:se64-vb-threads: the registry is process state shared by every
 * guest thread; all four imports below serialize on this gate. Zero-filled
 * storage is a valid gate on Linux and Android (static initializer is all
 * zero bytes), so the driver's zero-initialized instance also works;
 * se_registry_setup64 makes that explicit. */
typedef struct{SeRegKey64 keys[SE_REG_KEYS64];unsigned count;uint64_t sequence;pthread_mutex_t gate;}SeRegistry64;
static inline int se_registry_setup64(SeRegistry64*registry){
 if(!registry)return EINVAL;
 memset(registry,0,sizeof(*registry));
 return pthread_mutex_init(&registry->gate,NULL);
}
static inline int se_registry_root64(uint64_t key){
 switch((uint32_t)key){case SE_HKEY_CLASSES_ROOT:case SE_HKEY_CURRENT_USER:case SE_HKEY_LOCAL_MACHINE:
  case SE_HKEY_USERS:case SE_HKEY_CURRENT_CONFIG:return key<=UINT32_MAX;default:return 0;}
}
static inline SeRegKey64*se_registry_open64(SeRegistry64*registry,uint64_t handle){
 for(unsigned i=0;i<registry->count;++i)if(registry->keys[i].used&&registry->keys[i].self==handle)return registry->keys+i;
 return NULL;
}
static inline int se_registry_error(SeCpu*c,uint64_t value,uint32_t error){
 if(error)se_win_error(c,error);return c->error?c->error:se_crt_return(c,value);
}
static inline int se_reg_name(SeCpu*c,uint64_t guest,char name[SE_REG_NAME64]){
 if(!guest){name[0]=0;return 0;} /* NULL value name: the key's default value */
 for(size_t n=0;n<SE_REG_NAME64;++n){
  if(guest+n<guest)return c->error=SE_MEMORY,-1;name[n]=(char)se_load(c,guest+n,1);
  if(c->error)return -1;if(!name[n])return 0;
 }
 return c->error=SE_TARGET,-1;
}
static inline int se_reg_create_key_ex_a_import_locked(SeCpu*c,SeRegistry64*registry){
 uint64_t parent=se_winarg(c,0),subkey=se_winarg(c,1),reserved=se_winarg(c,2),cls=se_winarg(c,3),
  options=se_winarg(c,4),access=se_winarg(c,5),security=se_winarg(c,6),result=se_winarg(c,7),disposition=se_winarg(c,8);
 if(c->error)return c->error;
 if(!registry||!subkey||!result||reserved||cls||security||options)return c->error=SE_TARGET;
 uint32_t mask=(uint32_t)access;
 if(mask&&mask!=0x00020019u&&mask!=0x00020006u&&mask!=0x000f003fu)return c->error=SE_TARGET; /* KEY_READ/WRITE/ALL_ACCESS */
 char path[SE_REG_NAME64];
 if(se_reg_name(c,subkey,path))return c->error;
 if(!se_registry_root64(parent)&&!se_registry_open64(registry,parent))return c->error=SE_TARGET; /* foreign handles stop */
 if(disposition&&!se_ptr(c,disposition,4,1))return c->error;
 if(!se_ptr(c,result,8,1))return c->error;
 uint64_t current=parent;uint32_t created=1;size_t start=0,length=strlen(path);
 while(start<=length){
  size_t end=start;while(end<length&&path[end]!='\\')++end;size_t span=end-start;
  if(!span||span>=SE_REG_NAME64)return c->error=SE_TARGET;
  char component[SE_REG_NAME64];memcpy(component,path+start,span);component[span]=0;
  SeRegKey64*existing=NULL;
  for(unsigned i=0;i<registry->count;++i)if(registry->keys[i].used&&registry->keys[i].parent==current&&!strcmp(registry->keys[i].name,component)){existing=registry->keys+i;break;}
  if(existing){current=existing->self;created=2;}
  else{
   if(registry->count>=SE_REG_KEYS64||registry->sequence==UINT32_MAX)return c->error=SE_TARGET;
   SeRegKey64*key=registry->keys+registry->count;memset(key,0,sizeof*key);
   key->self=SE_REG_HANDLE_BASE64+(++registry->sequence);key->parent=current;key->used=1;
   memcpy(key->name,component,span+1);current=key->self;created=1;++registry->count;
  }
  if(end>=length)break;start=end+1;
 }
 se_store(c,result,current,8);if(disposition)se_store(c,disposition,created,4);
 return c->error?c->error:se_registry_error(c,0,0); /* ERROR_SUCCESS */
}
static inline int se_reg_set_value_ex_a_import_locked(SeCpu*c,SeRegistry64*registry){
 uint64_t handle=se_winarg(c,0),name_guest=se_winarg(c,1),reserved=se_winarg(c,2),type_guest=se_winarg(c,3),data=se_winarg(c,4);
 uint32_t type=(uint32_t)type_guest,size=(uint32_t)se_winarg(c,5);
 if(c->error)return c->error;
 if(!registry||reserved)return c->error=SE_TARGET;
 if(type!=SE_REG_SZ&&type!=SE_REG_BINARY&&type!=SE_REG_DWORD)return c->error=SE_TARGET;
 SeRegKey64*key=se_registry_open64(registry,handle);
 if(!key)return c->error=SE_TARGET; /* only keys created here; predefined roots have no writable values in this profile */
 char name[SE_REG_NAME64];if(se_reg_name(c,name_guest,name))return c->error;
 if(!size||size>SE_REG_DATA64)return c->error=SE_TARGET;
 if(type==SE_REG_DWORD&&size!=4)return c->error=SE_TARGET;
 if(type==SE_REG_SZ&&(!data||!se_ptr(c,data,size,0)))return c->error; /* REG_SZ payload includes the terminator */
 if(!data)return c->error=SE_TARGET;
 SeRegValue64*slot=NULL;
 for(unsigned i=0;i<key->value_count;++i)if(!strcmp(key->values[i].name,name)){slot=key->values+i;break;}
 if(!slot){if(key->value_count>=SE_REG_VALUES64)return c->error=SE_TARGET;slot=key->values+key->value_count++;memset(slot,0,sizeof*slot);memcpy(slot->name,name,strlen(name)+1);}
 uint8_t*source=se_ptr(c,data,size,0);if(!source)return c->error;
 memcpy(slot->data,source,size);slot->type=type;slot->size=size;
 return se_registry_error(c,0,0); /* ERROR_SUCCESS, LastError untouched */
}
static inline int se_reg_query_value_ex_a_import_locked(SeCpu*c,SeRegistry64*registry){
 uint64_t handle=se_winarg(c,0),name_guest=se_winarg(c,1),reserved=se_winarg(c,2),type_out=se_winarg(c,3),data=se_winarg(c,4),size_out=se_winarg(c,5);
 if(c->error)return c->error;
 if(!registry||!size_out||reserved)return c->error=SE_TARGET;
 SeRegKey64*key=se_registry_open64(registry,handle);
 if(!key)return c->error=SE_TARGET;
 char name[SE_REG_NAME64];if(se_reg_name(c,name_guest,name))return c->error;
 SeRegValue64*value=NULL;
 for(unsigned i=0;i<key->value_count;++i)if(!strcmp(key->values[i].name,name)){value=key->values+i;break;}
 if(!value)return se_registry_error(c,2,2); /* ERROR_FILE_NOT_FOUND */
 if(!se_ptr(c,size_out,4,1))return c->error;
 if(type_out&&!se_ptr(c,type_out,4,1))return c->error;
 uint32_t capacity=(uint32_t)se_load(c,size_out,4);if(c->error)return c->error;
 if(!data){se_store(c,size_out,value->size,4);if(type_out)se_store(c,type_out,value->type,4);return c->error?c->error:se_registry_error(c,0,0);} /* size query */
 if(capacity<value->size){se_store(c,size_out,value->size,4);if(type_out)se_store(c,type_out,value->type,4);
  if(c->error)return c->error;return se_registry_error(c,234,234);} /* ERROR_MORE_DATA, required size reported */
 uint8_t*out=se_ptr(c,data,value->size,1);if(!out)return c->error;
 memcpy(out,value->data,value->size);se_store(c,size_out,value->size,4);if(type_out)se_store(c,type_out,value->type,4);
 return c->error?c->error:se_registry_error(c,0,0);
}
static inline int se_reg_close_key_import_locked(SeCpu*c,SeRegistry64*registry){
 uint64_t handle=se_winarg(c,0);if(c->error)return c->error;
 if(!registry)return c->error=SE_TARGET;
 if(se_registry_root64(handle))return se_registry_error(c,0,0); /* predefined roots are constants: no-op success */
 SeRegKey64*key=se_registry_open64(registry,handle);
 if(!key)return c->error=SE_TARGET;
 key->used=0;key->self=0; /* children of a closed key become unreachable, like a real close */
 return se_registry_error(c,0,0);
}
/* round21:se64-vb-threads: public imports lock the shared registry. */
static inline int se_reg_create_key_ex_a_import(SeCpu*c,SeRegistry64*registry){
 pthread_mutex_lock(&registry->gate);
 int rc=se_reg_create_key_ex_a_import_locked(c,registry);
 pthread_mutex_unlock(&registry->gate);return rc;
}
static inline int se_reg_set_value_ex_a_import(SeCpu*c,SeRegistry64*registry){
 pthread_mutex_lock(&registry->gate);
 int rc=se_reg_set_value_ex_a_import_locked(c,registry);
 pthread_mutex_unlock(&registry->gate);return rc;
}
static inline int se_reg_query_value_ex_a_import(SeCpu*c,SeRegistry64*registry){
 pthread_mutex_lock(&registry->gate);
 int rc=se_reg_query_value_ex_a_import_locked(c,registry);
 pthread_mutex_unlock(&registry->gate);return rc;
}
static inline int se_reg_close_key_import(SeCpu*c,SeRegistry64*registry){
 pthread_mutex_lock(&registry->gate);
 int rc=se_reg_close_key_import_locked(c,registry);
 pthread_mutex_unlock(&registry->gate);return rc;
}
#endif
