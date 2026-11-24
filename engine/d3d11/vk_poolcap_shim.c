/* HOST lavapipe-only LD_PRELOAD shim: enforce VkDescriptorPoolCreateInfo::maxSets.
 *
 * Root cause of the HOST "LEVEL1 loading" crash (L1CRASH, 2026-11-08): Mesa lavapipe
 * 25.2 never fails vkAllocateDescriptorSets when a pool is "full". DXVK only rotates
 * (tracks + later resets/recycles) its descriptor pool when an allocation FAILS, so on
 * lavapipe one pool grows forever and is never reset. Every lavapipe descriptor set is a
 * separate 4 KiB memfd mapping, so ~1e6 sets hit vm.max_map_count, mmap fails and
 * lavapipe's unchecked memset(MAP_FAILED) segfaults. Conforming drivers return
 * VK_ERROR_OUT_OF_POOL_MEMORY once maxSets is reached; this shim does the same.
 *
 * It interposes vkGetInstanceProcAddr/vkGetDeviceProcAddr (DXVK links libvulkan directly and
 * resolves every device function through them) and wraps the five descriptor-pool entry
 * points. State lives per VkDescriptorPool handle. Not needed for hardware drivers.
 * Enable: LD_PRELOAD=<dir>/libse64_vk_poolcap.so (SE64_VK_POOLCAP=0 disables). */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define SLOTS 8192u /* live descriptor pools; DXVK recycles a handful */
typedef struct{uint64_t pool;uint32_t max_sets,used;}Pool;
static Pool pools[SLOTS];
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int enabled=-1;

static PFN_vkGetInstanceProcAddr real_gipa;
static PFN_vkGetDeviceProcAddr real_gdpa;
static PFN_vkCreateDescriptorPool real_create;
static PFN_vkDestroyDescriptorPool real_destroy;
static PFN_vkAllocateDescriptorSets real_alloc;
static PFN_vkFreeDescriptorSets real_free;
static PFN_vkResetDescriptorPool real_reset;

static int on(void){if(enabled<0){const char*v=getenv("SE64_VK_POOLCAP");enabled=!(v&&v[0]=='0'&&!v[1]);}return enabled;}
static Pool*find(uint64_t h,int create){
 uint32_t i=(uint32_t)((h>>4)*2654435761u)&(SLOTS-1);
 for(uint32_t n=0;n<SLOTS;++n,i=(i+1)&(SLOTS-1)){
  if(pools[i].pool==h)return &pools[i];
  if(!pools[i].pool&&create){pools[i].pool=h;return &pools[i];}
  if(!pools[i].pool&&!create)return NULL;
 }
 return NULL;
}
/* Open addressing without tombstones is wrong for erase; erase by backward-shift re-insert. */
static void erase(uint64_t h){
 uint32_t i=(uint32_t)((h>>4)*2654435761u)&(SLOTS-1);
 for(uint32_t n=0;n<SLOTS;++n,i=(i+1)&(SLOTS-1)){
  if(pools[i].pool==h){
   pools[i].pool=0;
   for(uint32_t j=(i+1)&(SLOTS-1);pools[j].pool;j=(j+1)&(SLOTS-1)){Pool t=pools[j];pools[j].pool=0;Pool*d=find(t.pool,1);if(d)*d=t;}
   return;
  }
  if(!pools[i].pool)return;
 }
}
static VKAPI_ATTR VkResult VKAPI_CALL w_create(VkDevice d,const VkDescriptorPoolCreateInfo*ci,const VkAllocationCallbacks*a,VkDescriptorPool*out){
 VkResult r=real_create(d,ci,a,out);
 if(r==VK_SUCCESS&&on()){pthread_mutex_lock(&lock);Pool*p=find((uint64_t)*out,1);if(p){p->max_sets=ci->maxSets;p->used=0;}pthread_mutex_unlock(&lock);}
 return r;
}
static VKAPI_ATTR void VKAPI_CALL w_destroy(VkDevice d,VkDescriptorPool pool,const VkAllocationCallbacks*a){
 if(on()){pthread_mutex_lock(&lock);erase((uint64_t)pool);pthread_mutex_unlock(&lock);}
 real_destroy(d,pool,a);
}
static VKAPI_ATTR VkResult VKAPI_CALL w_alloc(VkDevice d,const VkDescriptorSetAllocateInfo*ai,VkDescriptorSet*sets){
 if(on()){
  pthread_mutex_lock(&lock);Pool*p=find((uint64_t)ai->descriptorPool,0);
  if(p&&(uint64_t)p->used+ai->descriptorSetCount>p->max_sets){pthread_mutex_unlock(&lock);
   for(uint32_t i=0;i<ai->descriptorSetCount;++i)sets[i]=VK_NULL_HANDLE; /* spec: failed allocation returns null handles */
   return VK_ERROR_OUT_OF_POOL_MEMORY;}
  pthread_mutex_unlock(&lock);
 }
 VkResult r=real_alloc(d,ai,sets);
 if(r==VK_SUCCESS&&on()){pthread_mutex_lock(&lock);Pool*p=find((uint64_t)ai->descriptorPool,0);if(p)p->used+=ai->descriptorSetCount;pthread_mutex_unlock(&lock);}
 return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_free(VkDevice d,VkDescriptorPool pool,uint32_t n,const VkDescriptorSet*sets){
 VkResult r=real_free(d,pool,n,sets);
 if(r==VK_SUCCESS&&on()){uint32_t live=0;for(uint32_t i=0;i<n;++i)if(sets[i])++live;pthread_mutex_lock(&lock);Pool*p=find((uint64_t)pool,0);if(p)p->used=p->used>live?p->used-live:0;pthread_mutex_unlock(&lock);}
 return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL w_reset(VkDevice d,VkDescriptorPool pool,VkDescriptorPoolResetFlags f){
 VkResult r=real_reset(d,pool,f);
 if(r==VK_SUCCESS&&on()){pthread_mutex_lock(&lock);Pool*p=find((uint64_t)pool,0);if(p)p->used=0;pthread_mutex_unlock(&lock);}
 return r;
}
/* Return a wrapper when `name` is one of ours and the real function exists. */
static PFN_vkVoidFunction wrap(const char*name,PFN_vkVoidFunction fn){
 if(!fn||!on())return fn;
 if(!strcmp(name,"vkCreateDescriptorPool")){real_create=(PFN_vkCreateDescriptorPool)fn;return(PFN_vkVoidFunction)w_create;}
 if(!strcmp(name,"vkDestroyDescriptorPool")){real_destroy=(PFN_vkDestroyDescriptorPool)fn;return(PFN_vkVoidFunction)w_destroy;}
 if(!strcmp(name,"vkAllocateDescriptorSets")){real_alloc=(PFN_vkAllocateDescriptorSets)fn;return(PFN_vkVoidFunction)w_alloc;}
 if(!strcmp(name,"vkFreeDescriptorSets")){real_free=(PFN_vkFreeDescriptorSets)fn;return(PFN_vkVoidFunction)w_free;}
 if(!strcmp(name,"vkResetDescriptorPool")){real_reset=(PFN_vkResetDescriptorPool)fn;return(PFN_vkVoidFunction)w_reset;}
 return fn;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL se64_poolcap_gdpa(VkDevice d,const char*name){
 return wrap(name,real_gdpa(d,name));
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance i,const char*name){
 if(!real_gipa)real_gipa=(PFN_vkGetInstanceProcAddr)dlsym(RTLD_NEXT,"vkGetInstanceProcAddr");
 PFN_vkVoidFunction fn=real_gipa(i,name);
 if(fn&&on()&&!strcmp(name,"vkGetDeviceProcAddr")){real_gdpa=(PFN_vkGetDeviceProcAddr)fn;return(PFN_vkVoidFunction)se64_poolcap_gdpa;}
 return wrap(name,fn);
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice d,const char*name){
 if(!real_gdpa)real_gdpa=(PFN_vkGetDeviceProcAddr)dlsym(RTLD_NEXT,"vkGetDeviceProcAddr");
 return wrap(name,real_gdpa(d,name));
}
