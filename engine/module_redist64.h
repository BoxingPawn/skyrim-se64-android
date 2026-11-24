/* Post-prefix module queries over the declared single guest image plus the
 * pinned redistributable guest images (tools/se64/redist64.py): GetModuleHandleA,
 * GetModuleFileNameA and LoadLibraryW. Module names that are not present return
 * NULL with ERROR_MOD_NOT_FOUND(126), exactly as Windows does for an absent
 * module (the declared absent-module profile of absent_module64.h). Present
 * redist names yield their pinned guest image base: the image bytes are mapped
 * and executed by the existing lifted-guest thunk path, never by a PE loader
 * here. No DLL initialization, no unloading and no Windows directory string is
 * claimed for the resident native provider. round21:se64-glm-k32mod
 */
#ifndef SE64_MODULE_REDIST64_H
#define SE64_MODULE_REDIST64_H
#include "crt.h"
#include "win64.h"
#include "module_file64.h"
#include "kernel_module64.h"
typedef struct{uint64_t base;const char*name;}SeModuleRedistImage64;
typedef struct{
 uint64_t image_base;               /* original guest EXE base */
 const char*image_filename,*image_directory; /* logical EXE path and redist directory */
 const SeModuleRedistImage64*images;/* pinned redistributable guest images (lowercase names) */
 size_t image_count;
 SeKernelModule64*provider;         /* resident native provider, may be NULL */
}SeModuleRedistQuery64;
/* Guest NUL-terminated ASCII/wide module name, ASCII-folded to lowercase, into
 * out (capacity >= 2). Non-ASCII names and names longer than capacity-1 are
 * outside the declared profile. */
static inline int se_module_redist_name_a64(SeCpu*c,uint64_t address,char*out,size_t capacity){
 if(c->error||!out||capacity<2)return c->error?c->error:(c->error=SE_TARGET);
 if(!address)return c->error=SE_TARGET;
 for(size_t i=0;i<capacity-1;++i){
  if(address>UINT64_MAX-i)return c->error=SE_MEMORY;
  unsigned ch=(unsigned)se_load(c,address+i,1);if(c->error)return c->error;
  if(ch>127)return c->error=SE_TARGET;
  if(ch>='A'&&ch<='Z')ch+='a'-'A';
  out[i]=(char)ch;if(!ch)return SE_OK;
 }
 return c->error=SE_TARGET;
}
static inline int se_module_redist_name_w64(SeCpu*c,uint64_t address,char*out,size_t capacity){
 if(c->error||!out||capacity<2)return c->error?c->error:(c->error=SE_TARGET);
 if(!address)return c->error=SE_TARGET;
 for(size_t i=0;i<capacity-1;++i){
  if(address>UINT64_MAX-2*i)return c->error=SE_MEMORY;
  unsigned ch=(unsigned)se_load(c,address+2*i,2);if(c->error)return c->error;
  if(ch>127)return c->error=SE_TARGET;
  if(ch>='A'&&ch<='Z')ch+='a'-'A';
  out[i]=(char)ch;if(!ch)return SE_OK;
 }
 return c->error=SE_TARGET;
}
/* The resident native provider aliases admitted by kernel_module64.h. */
static inline int se_module_redist_native64(const char*lower){
 return lower&&(!strcmp(lower,"kernel32")||!strcmp(lower,"kernel32.dll")||!strcmp(lower,"kernelbase.dll")||!strcmp(lower,"api-ms-win-core-synch-l1-2-0.dll"));
}
static inline const SeModuleRedistImage64*se_module_redist_find64(const SeModuleRedistQuery64*state,const char*lower){
 if(!state||!lower||!state->images)return NULL;
 for(size_t i=0;i<state->image_count;++i)
  if(state->images[i].base&&state->images[i].name&&state->images[i].name[0]&&!strcmp(state->images[i].name,lower))return state->images+i;
 return NULL;
}
/* GetModuleHandleA: NULL borrows the original image base; present names return
 * the pinned image base or the resident native provider handle; absent names
 * fail with ERROR_MOD_NOT_FOUND(126) and no handle. */
static inline int se_module_redist_handle_a64(SeCpu*c,const SeModuleRedistQuery64*state){
 uint64_t name=se_winarg(c,0);if(c->error)return c->error;
 if(!state||!state->image_base||!state->image_filename)return c->error=SE_TARGET;
 if(!name)return se_crt_return(c,state->image_base);
 char lower[128];int rc=se_module_redist_name_a64(c,name,lower,sizeof(lower));if(rc)return rc;
 const SeModuleRedistImage64*image=se_module_redist_find64(state,lower);
 if(image)return se_crt_return(c,image->base);
 if(se_module_redist_native64(lower)){
  if(!state->provider||!state->provider->registry)return c->error=SE_TARGET;
  return se_kernel_get_module_a_import(c,state->provider); /* borrow: no reference acquired */
 }
 se_win_error(c,126);return c->error?c->error:se_crt_return(c,0);
}
/* GetModuleFileNameA: the original image or a pinned redist image resolve to
 * their declared logical path with the module_file64.h truncation contract.
 * Every other handle (including the resident native provider: no Windows
 * system directory is declared) stops. */
static inline int se_module_redist_file_name_a64(SeCpu*c,const SeModuleRedistQuery64*state){
 uint64_t handle=se_winarg(c,0);if(c->error)return c->error;
 if(!state||!state->image_base||!state->image_filename||!state->image_directory)return c->error=SE_TARGET;
 if(!handle||handle==state->image_base){SeModuleFile64 exe={state->image_base,state->image_filename};return se_module_filename_a_import(c,&exe);}
 if(!state->images)return c->error=SE_TARGET;
 size_t directory=strnlen(state->image_directory,1025);
 if(!directory||directory>1024||state->image_directory[directory-1]=='\\')return c->error=SE_TARGET;
 for(size_t i=0;i<state->image_count;++i){
  const SeModuleRedistImage64*image=state->images+i;
  if(handle!=image->base)continue;
  size_t leaf=strnlen(image->name,64);
  if(!leaf||leaf>=64||directory+1+leaf>=1024)return c->error=SE_TARGET;
  char path[1100];memcpy(path,state->image_directory,directory);path[directory]='\\';memcpy(path+directory+1,image->name,leaf+1);
  SeModuleFile64 file={image->base,path};return se_module_filename_a_import(c,&file);
 }
 return c->error=SE_TARGET;
}
/* LoadLibraryW: present redist names return the pinned guest image base (the
 * lifted-guest thunk path owns mapping/execution, so no reference is acquired
 * and the image is never unloaded); the resident native provider is borrowed
 * with a balanced reference (kernel_module64.h FreeLibrary); absent names fail
 * with ERROR_MOD_NOT_FOUND(126). */
static inline int se_module_redist_load_library_w64(SeCpu*c,const SeModuleRedistQuery64*state){
 uint64_t name=se_winarg(c,0);if(c->error)return c->error;
 if(!state||!state->provider||!state->provider->registry||!state->images)return c->error=SE_TARGET;
 if(!name)return c->error=SE_TARGET; /* LoadLibraryW(NULL) is not in the profile */
 char lower[128];int rc=se_module_redist_name_w64(c,name,lower,sizeof(lower));if(rc)return rc;
 const SeModuleRedistImage64*image=se_module_redist_find64(state,lower);
 if(image)return se_crt_return(c,image->base);
 if(!se_module_redist_native64(lower)){se_win_error(c,126);return c->error?c->error:se_crt_return(c,0);}
 return se_kernel_load_library_w_import(c,state->provider);
}
#endif
