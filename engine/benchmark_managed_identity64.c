/* Authored scalar steady-state workload, not a game/FPS benchmark.
 * Diagnostic resolve/native/raw modes intentionally omit some guarantees and
 * must never be used by generated code. See docs/DIRECTMEM64.md. */
#define _GNU_SOURCE
#include "managed_identity64.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/resource.h>
#include <inttypes.h>
#define BASE UINT64_C(0x210000000)
static uint64_t ns(void){struct timespec t;clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t);return(uint64_t)t.tv_sec*1000000000+t.tv_nsec;}
static uint64_t faults(void){struct rusage r;getrusage(RUSAGE_SELF,&r);return r.ru_minflt;}
static uint64_t raw_load(uint8_t*p,unsigned n){return n==8?__atomic_load_n((uint64_t*)(void*)p,SE_ID_LOAD_ORDER64):__atomic_load_n(p,SE_ID_LOAD_ORDER64);}
static void raw_store(uint8_t*p,uint64_t v,unsigned n){if(n==8)__atomic_store_n((uint64_t*)(void*)p,v,SE_ID_STORE_ORDER64);else __atomic_store_n(p,(uint8_t)v,SE_ID_STORE_ORDER64);}
#define LOOP(NAME,LOAD,STORE) \
static __attribute__((noinline)) uint64_t NAME(SeCpu*c,SeManagedAccess64*t,uint64_t reps,unsigned regions,unsigned alternate,unsigned width){ \
 uint64_t sum=0;for(uint64_t i=0;i<reps;++i){uint64_t a=BASE+((alternate?(i*17)%regions:0)<<16)+((i&127)*8);uint64_t v=(LOAD);sum+=v;STORE;}return sum;}
LOOP(checked,se_load(c,a,width),se_store(c,a,v+1,width))
LOOP(managed,se_managed_ctx_load64(t,c,a,width),se_managed_ctx_store64(t,c,a,v+1,width))
LOOP(native,se_identity_native_load64(c,a,width),se_identity_native_store64(c,a,v+1,width))
LOOP(raw,raw_load((void*)(uintptr_t)a,width),raw_store((void*)(uintptr_t)a,v+1,width))
static __attribute__((noinline)) uint64_t resolve(SeCpu*c,SeManagedAccess64*t,uint64_t reps,unsigned regions,unsigned alternate,unsigned width){
 uint64_t sum=0;for(uint64_t i=0;i<reps;++i){uint64_t a=BASE+((alternate?(i*17)%regions:0)<<16)+((i&127)*8);
 uint8_t*p=se_identity_ptr_ctx64(t,c,a,width,0);uint64_t v=raw_load(p,width);sum+=v;p=se_identity_ptr_ctx64(t,c,a,width,1);raw_store(p,v+1,width);}return sum;
}
int main(int argc,char**argv){
 if(argc!=6)return 2;const char*mode=argv[1];unsigned count=strtoul(argv[2],0,0),alternate=strtoul(argv[3],0,0),width=strtoul(argv[4],0,0);uint64_t reps=strtoull(argv[5],0,0);
 if(!count||count>4096||(width!=1&&width!=8))return 2;
 uint64_t begin=ns(),initial_faults=faults();if(se_identity_fault_install64()||se_identity_start64(1,UINT64_C(0x4000000000)))return 3;
 SeRegion*r=calloc(count,sizeof(*r));if(!r)return 3;for(unsigned i=0;i<count;++i){uint64_t base=BASE+((uint64_t)i<<16);uint8_t*p=se_identity_alloc64(base,4096,PROT_READ|PROT_WRITE);if(p==MAP_FAILED)return 3;memset(p,0,4096);r[i]=(SeRegion){base,4096,p,1};}
 SeCpu c={.regions=r,.region_count=count};if(se_identity_bind_cpu64(&c))return 3;SeManagedAccess64 t=se_managed_access_capture64();
 uint64_t setup=ns()-begin,setup_faults=faults()-initial_faults;
 uint64_t(*loop)(SeCpu*,SeManagedAccess64*,uint64_t,unsigned,unsigned,unsigned)=NULL;
 if(!strcmp(mode,"checked"))loop=checked;else if(!strcmp(mode,"managed"))loop=managed;else if(!strcmp(mode,"native"))loop=native;else if(!strcmp(mode,"raw"))loop=raw;else if(!strcmp(mode,"resolve"))loop=resolve;else return 2;
 loop(&c,&t,10000,count,alternate,width);for(unsigned i=0;i<count;++i)memset(r[i].data,0,4096);
 initial_faults=faults();begin=ns();uint64_t sum=loop(&c,&t,reps,count,alternate,width);uint64_t elapsed=ns()-begin,minor=faults()-initial_faults;
 printf("{\"mode\":\"%s\",\"regions\":%u,\"alternate\":%u,\"width\":%u,\"iterations\":%"PRIu64",\"cpu_ns\":%"PRIu64",\"setup_cpu_ns\":%"PRIu64",\"setup_minor_faults\":%"PRIu64",\"loop_minor_faults\":%"PRIu64",\"sum\":%"PRIu64",\"error\":%d}\n",mode,count,alternate,width,reps,elapsed,setup,setup_faults,minor,sum,c.error);
 for(unsigned i=0;i<count;++i)if(se_identity_release64(r[i].data,4096))return 4;free(r);if(se_identity_finish64()||se_identity_fault_remove64())return 4;return c.error?1:0;
}
