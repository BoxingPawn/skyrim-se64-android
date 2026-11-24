/* Bounded original CRT startup slice; its exact stop is recorded in oracle.json. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sched.h>
#include "thread64.h"
#include "platform_posix.h"
#include "translated.c"
/* EXTRA_INCLUDES */
/* CONSTANTS */
static const uint64_t globals[]={/* GLOBALS */};
static const uint64_t roots[]={/* ROOTS */};
static _Thread_local uint64_t fixture[6];
static uint64_t fixture_time(void *p){(void)p;return fixture[5]^UINT64_C(0x1234567812345678);}
static uint64_t fixture_thread(void *p){(void)p;return (uint32_t)fixture[5];}
static uint64_t fixture_process(void *p){(void)p;return (uint32_t)(fixture[5]>>32);}
static uint64_t fixture_counter(void *p){(void)p;return fixture[5]^UINT64_C(0x8765432187654321);}
/* Feature profiles are test injections. Profile 0 selects the conservative
 * AMD64/SSE2 CRT path; no AVX feature is advertised by a production backend. */
static int fixture_cpuid(void *p,uint32_t leaf,uint32_t sub,uint32_t v[4]){
    (void)p;(void)sub;unsigned n=(unsigned)(fixture[1]&7);memset(v,0,16);
    if(leaf==0){v[0]=n==0||n==3?1:7;v[1]=n==3?0x68747541:0x756e6547;v[2]=n==3?0x444d4163:0x6c65746e;v[3]=n==3?0x69746e65:0x49656e69;}
    if(leaf==1){v[0]=n==1?0x106c0:n==2?0x30660:0x663;v[3]=0x078bfbff;v[2]=n>=4?1u<<20:0;if(n>=5)v[2]|=(1u<<27)|(1u<<28);}
    if(leaf==7&&n==7)v[1]=(1u<<9)|(1u<<5);
    return 1;
}
static int fixture_xgetbv(void *p,uint32_t index,uint64_t *v){(void)p;if(index)return 0;*v=(fixture[1]&7)==5?2:6;return 1;}
static int dispatch(SeCpu *c,uint64_t target){
    SePlatform p={NULL,fixture_time,fixture_thread,fixture_process,fixture_counter};
    switch(target){
/* DISPATCH */
    default:c->rip=target;return c->error=SE_TARGET;
    }
}
static void initialize(SeCpu *c,SeRegion *r,size_t n,uint64_t identity){
    memset(c,0,sizeof(*c));c->regions=r;c->region_count=n;c->flags=2;c->defined_flags=ARITH;
    c->dispatch=dispatch;c->call_limit=64;c->step_limit=UINT64_C(1000000000);c->mxcsr=0x1f80;
    c->cpuid=fixture_cpuid;c->xgetbv=fixture_xgetbv;
    for(unsigned i=0;i<16;++i)c->r[i]=fixture[5]+i*UINT64_C(0x9e3779b97f4a7c15);
    c->r[0]=0;c->r[1]=fixture[4];c->r[4]=r[1].base+0x2008;
    se_store(c,c->r[4],UINT64_C(0x7000000000),8);
    se_thread64(c,UINT64_C(0x400000000),identity,r[1].base,UINT64_C(0x400000100));
    /* EXTRA_INITIALIZE */
}
typedef struct {uint8_t *image;size_t size;unsigned id,iterations;} Job;
static uint64_t protected_count;
static _Atomic unsigned inside,violations,ready,go;
static void *worker(void *arg){
    Job *j=arg;uint8_t stack[16384]={0},teb[4096]={0};
    SeRegion r[]={{IMAGE_BASE,j->size,j->image,1},{UINT64_C(0x300000000)+j->id*UINT64_C(0x10000),sizeof(stack),stack,1},{UINT64_C(0x400000000),sizeof(teb),teb,1}};
    SeCpu c;memset(fixture,0,sizeof(fixture));initialize(&c,r,3,UINT64_C(0x300004000)+j->id*UINT64_C(0x10000));
    atomic_fetch_add(&ready,1);while(!atomic_load(&go))sched_yield();
    for(unsigned i=0;i<j->iterations;++i){
        c.r[4]=r[1].base+0x2008;c.error=0;c.steps=0;
        if(dispatch(&c,ACQUIRE)||c.rip!=UINT64_C(0x7000000000)||(c.r[0]&255))abort();
        if(atomic_fetch_add(&inside,1))atomic_fetch_add(&violations,1);
        ++protected_count;
        /* Nested acquisition by the SAME guest thread must return true. */
        c.r[4]=r[1].base+0x2008;
        if(dispatch(&c,ACQUIRE)||(c.r[0]&255)!=1)abort();
        c.r[1]=1;c.r[4]=r[1].base+0x2008;
        if(dispatch(&c,RELEASE))abort();
        if((i&31)==0)sched_yield();
        atomic_fetch_sub(&inside,1);c.r[1]=0;c.r[4]=r[1].base+0x2008;
        if(dispatch(&c,RELEASE))abort();
    }
    return NULL;
}
static int threaded(uint8_t *bytes,size_t size){
    enum {N=4,ITER=5000};pthread_t threads[N];Job jobs[N];
    SeRegion r={IMAGE_BASE,size,bytes,1};SeCpu c={0};c.regions=&r;c.region_count=1;
    se_store(&c,ENABLE,1,4);se_store(&c,OWNER,0,8);
    for(unsigned i=0;i<N;++i){jobs[i]=(Job){bytes,size,i,ITER};if(pthread_create(&threads[i],NULL,worker,&jobs[i]))return 8;}
    while(atomic_load(&ready)!=N)sched_yield();atomic_store(&go,1);
    for(unsigned i=0;i<N;++i)if(pthread_join(threads[i],NULL))return 8;
    uint64_t owner=se_load(&c,OWNER,8);
    int passed=protected_count==N*ITER&&!atomic_load(&violations)&&!owner;
    printf("{\"passed\":%s,\"threads\":%u,\"outer_acquisitions\":%u,\"nested_acquisitions\":%u,\"protected_count\":%llu,\"violations\":%u,\"final_owner\":%llu}\n",
           passed?"true":"false",N,N*ITER,N*ITER,(unsigned long long)protected_count,atomic_load(&violations),(unsigned long long)owner);
    return passed?0:9;
}
int main(int argc,char **argv){
    if(argc!=3&&argc!=4)return 2;FILE *image=fopen(argv[1],"rb");if(!image)return 3;
    if(fseek(image,0,SEEK_END))return 3;long size=ftell(image);if(size<=0||fseek(image,0,SEEK_SET))return 3;
    uint8_t *bytes=malloc((size_t)size),stack[16384],teb[4096] /* EXTRA_BUFFERS */;
    if(!bytes||fread(bytes,1,(size_t)size,image)!=(size_t)size)return 3;fclose(image);
    if(argc==3){if(strcmp(argv[2],"--threads"))return 2;int rc=threaded(bytes,(size_t)size);free(bytes);return rc;}
    FILE *input=fopen(argv[2],"rb"),*output=fopen(argv[3],"wb");if(!input||!output)return 3;
    enum {G=sizeof(globals)/sizeof(globals[0])};uint64_t original[G];
    SeRegion r[]={{IMAGE_BASE,(uint64_t)size,bytes,1},{UINT64_C(0x300000000),sizeof(stack),stack,1},{UINT64_C(0x400000000),sizeof(teb),teb,1} /* EXTRA_REGIONS */};
    SeCpu c;initialize(&c,r,sizeof(r)/sizeof(r[0]),UINT64_C(0x300004000));
    for(unsigned i=0;i<G;++i)original[i]=se_load(&c,globals[i],8);
    while(1){
        size_t n=fread(fixture,1,sizeof(fixture),input);if(!n)break;if(n!=sizeof(fixture)||fixture[0]>=sizeof(roots)/sizeof(roots[0]))return 4;
        memset(stack,0,sizeof(stack));memset(teb,0,sizeof(teb));initialize(&c,r,sizeof(r)/sizeof(r[0]),UINT64_C(0x300004000));
        c.step_limit=4096;
        for(unsigned i=0;i<G;++i)se_store(&c,globals[i],original[i],8);
        se_store(&c,ENABLE,fixture[2],4);se_store(&c,OWNER,fixture[3],8);
        int rc=dispatch(&c,roots[fixture[0]]);
        uint64_t result[20+G];result[0]=(uint64_t)rc;result[1]=c.rip;result[2]=c.flags;result[3]=c.defined_flags;
        memcpy(result+4,c.r,sizeof(c.r));for(unsigned i=0;i<G;++i)result[20+i]=se_load(&c,globals[i],8);
        if(fwrite(result,1,sizeof(result),output)!=sizeof(result)||fwrite(stack,1,sizeof(stack),output)!=sizeof(stack)||fwrite(teb,1,sizeof(teb),output)!=sizeof(teb))return 5;
        /* EXTRA_OUTPUT */
    }
    /* EXTRA_FINALIZE */
    free(bytes);fclose(input);return fclose(output)?5:0;
}
