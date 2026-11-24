/* Isolated original SE64 manager, not the complete initializer/game prefix.
 * Original manager/Wait wrapper/Resume loop run on an actual native thread;
 * resumed workers are native contract callbacks, NOT original Skyrim workers.
 * Shared object writes are owned by the sole guest manager; main observes
 * only after completion. This deliberately does not claim general x86 TSO.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <sched.h>
#include "threads.h"
#include "thread64.h"
#include "translated.c"
#define require(x) do{if(!(x)){fprintf(stderr,"manager line%d: %s\n",__LINE__,#x);abort();}}while(0)
#define IMAGE_BASE UINT64_C(0x140000000)
#define MANAGER UINT64_C(0x140d029e0)
#define WORKER UINT64_C(0x140d02a10)
#define OBJECT UINT64_C(0x1432724c0)
#define THREAD_STACK UINT64_C(0x600000000)
/* SERVICES */
typedef struct{
 SeThreads threads;SeEvents events;SeCpu providers;
 uint8_t *image;size_t image_size;_Alignas(8)uint8_t object[256];
 uint8_t record[10000];size_t record_size;atomic_uint workers_done;
}Context;
static int dispatch(SeCpu*c,uint64_t pc){
 Context*t=c->platform_context;c->rip=pc;
 switch(pc){
 /* DISPATCH */
 case WAIT:return se_event_import(c,&t->events,SE_EVENT_WAIT);
 case RESUME:return se_thread_import(c,&t->threads,SE_THREAD_RESUME);
 case EXIT:return se_thread_exit_import(c);
 default:c->rip=pc;return c->error=SE_TARGET;
 }
}
static void append(Context*t,const void*p,size_t n){require(t->record_size+n<=sizeof(t->record));memcpy(t->record+t->record_size,p,n);t->record_size+=n;}
static int invoke(void*raw,uint64_t start,uint64_t parameter,uint32_t id,uint32_t*exit_code){
 Context*t=raw;
 if(start==WORKER){require(parameter>=UINT64_C(0x100000000)&&parameter<UINT64_C(0x100000006));*exit_code=(uint32_t)parameter+100;atomic_fetch_add(&t->workers_done,1);return SE_OK;}
 require(start==MANAGER&&parameter==OBJECT);
 uint8_t stack[4096]={0},teb[4096]={0},tls[128]={0},vector[16]={0},source[16];for(unsigned i=0;i<16;++i)source[i]=(uint8_t)(i*7+1);
 SeRegion regions[]={{OBJECT,sizeof(t->object),t->object,1},{IMAGE_BASE,t->image_size,t->image,0},{THREAD_STACK,sizeof(stack),stack,1},{THREAD_STACK+0x2000,sizeof(teb),teb,1},{THREAD_STACK+0x4000,sizeof(tls),tls,1},{THREAD_STACK+0x5000,sizeof(vector),vector,1},{THREAD_STACK+0x6000,sizeof(source),source,0}};
 SeThreadLayout l={.teb=regions[3].base,.stack_base=THREAD_STACK+sizeof(stack),.stack_limit=THREAD_STACK,.tls_vector=regions[5].base,.tls_data=regions[4].base,.tls_source=regions[6].base,.process_id=0x1234,.tls_raw=16,.tls_zero=16,.tls_slots=2,.tls_index=0};
 SeCpu c;require(!se_thread_cpu(&c,&t->providers,regions,7,&l,id,start,parameter,UINT64_C(0x7fffffff10)));
 int rc=dispatch(&c,start);require(rc==SE_GUEST_THREAD_EXIT&&c.rip==EXIT);*exit_code=(uint32_t)c.r[1];
 append(t,c.r,sizeof(c.r));append(t,c.xmm,sizeof(c.xmm));uint64_t flags=c.flags&(ARITH&~AF);append(t,&flags,8);append(t,&c.rip,8);append(t,&c.mxcsr,4);append(t,&c.last_error,4);append(t,exit_code,4);append(t,&c.gs_base,8);
 append(t,stack,sizeof(stack));append(t,teb,sizeof(teb));append(t,tls,sizeof(tls));append(t,vector,sizeof(vector));return SE_OK;
}
static void wait_event(Context*t){struct timespec end,now;clock_gettime(CLOCK_MONOTONIC,&end);end.tv_sec+=5;for(;;){pthread_mutex_lock(&t->events.gate);unsigned n=t->events.events[0].waiters;pthread_mutex_unlock(&t->events.gate);if(n)return;clock_gettime(CLOCK_MONOTONIC,&now);require(now.tv_sec<end.tv_sec||(now.tv_sec==end.tv_sec&&now.tv_nsec<end.tv_nsec));sched_yield();}}
int main(int argc,char**argv){
 if(argc!=3)return 2;FILE*image=fopen(argv[1],"rb"),*output=fopen(argv[2],"wb");require(image&&output);require(!fseek(image,0,SEEK_END));long size=ftell(image);require(size>0&&!fseek(image,0,SEEK_SET));uint8_t*bytes=malloc((size_t)size);require(bytes&&fread(bytes,1,(size_t)size,image)==(size_t)size);fclose(image);
 for(unsigned delayed=0;delayed<2;++delayed)for(unsigned count=0;count<=6;++count){
  Context t={0};t.image=bytes;t.image_size=(size_t)size;t.providers.platform_context=&t;t.providers.dispatch=dispatch;t.providers.step_limit=4096;t.providers.call_limit=64;
  require(!se_threads_setup(&t.threads,0x10000,invoke,&t)&&!se_events_setup(&t.events));SeRegion object={OBJECT,sizeof(t.object),t.object,1};SeCpu c={.regions=&object,.region_count=1};
  uint64_t event=se_event_create(&c,&t.events,0,0,!delayed,0);se_store(&c,OBJECT+0x10,event,8);se_store(&c,OBJECT+0x18,1,4);se_store(&c,OBJECT+0x2c,count,4);uint64_t workers[6];
  for(unsigned i=0;i<count;++i){workers[i]=se_thread_create(&c,&t.threads,0,0,WORKER,UINT64_C(0x100000000)+i,4,0);require(workers[i]);se_store(&c,OBJECT+0x30+i*8,workers[i],8);}
  uint64_t manager=se_thread_create(&c,&t.threads,0,0,MANAGER,OBJECT,0,0);require(manager&&!c.error);
  if(delayed){wait_event(&t);require(!atomic_load(&t.workers_done));require(se_event_operation(&c,&t.events,SE_EVENT_SET,event,0));}
  require(se_thread_operation(&c,&t.threads,SE_THREAD_WAIT,manager,5000)==0&&!c.error);
  for(unsigned i=0;i<count;++i)require(se_thread_operation(&c,&t.threads,SE_THREAD_WAIT,workers[i],5000)==0&&!c.error);
  require(atomic_load(&t.workers_done)==count&&se_load(&c,OBJECT+0x18,4)==0);
  require(t.record_size&&fwrite(t.record,1,t.record_size,output)==t.record_size&&fwrite(t.object,1,sizeof(t.object),output)==sizeof(t.object));uint64_t state[129];se_events_snapshot(&t.events,state);require(fwrite(state,8,129,output)==129);
  require(!se_threads_destroy(&t.threads)&&!se_events_destroy(&t.events));
 }
 free(bytes);require(!fclose(output));return 0;
}
