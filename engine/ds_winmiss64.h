/* OPT-IN diagnostic reporter for the memory-access machinery (se64-ds-winmiss).
 *
 * Build with -DSE64_REGION_STATS64 and include this header in the driver TU
 * (e.g. `gcc -include ds_winmiss64.h`). It never changes guest semantics: it only
 * reads the relaxed diagnostics counters declared in region_epoch64.h (per-cause
 * epoch bumps, successful region map/free, maximum live region count).
 *
 *   SE64_WINMISS_STATS=<seconds>   start one native reporter thread printing every N s
 *   se_winmiss_report64("tag")     print one line from the calling thread
 *
 * A TU that also includes region_sites64.h (the benchmark/contract harness compiling
 * real generated bodies) gets the per-thread site-window row appended (miss cause,
 * fill result). Absent the macro this header emits no code.
 */
#ifndef DS_WINMISS64_H
#define DS_WINMISS64_H
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>
#include "region_epoch64.h"
static const char *const se_winmiss_epoch_names64[SE_EPOCH_CAUSE_N]=
    {"other","map","free","vm","observer","bind","stack","lane"};
static inline void se_winmiss_report_epoch64(const char *tag){
#ifdef SE64_REGION_STATS64
    uint64_t cause[SE_EPOCH_CAUSE_N];uint64_t total=0;
    for(int i=0;i<SE_EPOCH_CAUSE_N;++i){cause[i]=__atomic_load_n(&se_epoch_cause64[i],__ATOMIC_RELAXED);total+=cause[i];}
    fprintf(stderr,"winmiss %s epoch=%llu bumps=%llu",tag?tag:"tick",
            (unsigned long long)se_mem_epoch_load64(),(unsigned long long)total);
    for(int i=0;i<SE_EPOCH_CAUSE_N;++i)fprintf(stderr," %s=%llu",se_winmiss_epoch_names64[i],(unsigned long long)cause[i]);
    fprintf(stderr," map_ok=%llu free_ok=%llu regions_max=%llu\n",
            (unsigned long long)__atomic_load_n(&se_epoch_map_ok64,__ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&se_epoch_free_ok64,__ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&se_epoch_regions_max64,__ATOMIC_RELAXED));
    fflush(stderr);
#else
    (void)tag;
#endif
}
#ifdef SE64_REGION_STATS64
/* Site-window counters of the CALLING native thread (each thread and module keeps its own).
 * The index names mirror the enum in region_sites64.h (SE_RS_N=11). */
extern __thread uint64_t se_region_stats64[11];
static inline void se_winmiss_report_sites64(const char *tag){
    static const char *const names[11]={"hit_exact","miss_epoch","miss_other","fill_ok",
        "fill_nowin","fill_gate","fill_observer","fill_geom","fill_hint","win_keep","win_keep_miss"};
    fprintf(stderr,"winmiss-sites %s",tag?tag:"tick");
    for(int i=0;i<11;++i)fprintf(stderr," %s=%llu",names[i],
            (unsigned long long)__atomic_load_n(&se_region_stats64[i],__ATOMIC_RELAXED));
    fputc('\n',stderr);fflush(stderr);
}
#define se_winmiss_have_sites64 1
#endif
static inline void se_winmiss_report64(const char *tag){
    se_winmiss_report_epoch64(tag);
#ifdef SE64_REGION_STATS64
    se_winmiss_report_sites64(tag);
#else
    (void)tag;
#endif
}
#ifdef SE64_REGION_STATS64
static void *se_winmiss_thread64(void *arg){
    long sec=(long)(intptr_t)arg;if(sec<=0)sec=15;
    for(;;){struct timespec ts={sec,0};while(nanosleep(&ts,&ts)){}
        char tag[32];snprintf(tag,sizeof tag,"t+%lds",(long)(time(NULL)%1000000));se_winmiss_report64(tag);}
    return NULL;
}
/* Started from a library constructor so the diagnostic needs no call site; only when the
 * environment asks for it. A thread that fails to start changes nothing else. */
__attribute__((constructor)) static void se_winmiss_start64(void){
    const char *s=getenv("SE64_WINMISS_STATS");if(!s||!*s)return;
    long sec=strtol(s,NULL,10);pthread_t th;
    if(pthread_create(&th,NULL,se_winmiss_thread64,(void*)(intptr_t)(sec>0?sec:15))==0)pthread_detach(th);
}
#endif
#endif
