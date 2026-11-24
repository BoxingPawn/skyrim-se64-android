/* Win64 MEMORYSTATUSEX bridge. Explicit wire offsets, no host ABI casts.
 * Guest virtual/commit budgets must be supplied by the embedding address
 * manager. This reports status only: no reservation/allocation is implied.
 */
#ifndef SE64_MEMORY_STATUS_H
#define SE64_MEMORY_STATUS_H
#include <sys/resource.h>
#include <stdio.h>
#include <inttypes.h>
#include "win64.h"
typedef struct {
    uint32_t load;
    uint64_t physical,available_physical,commit,available_commit,virtual_size,available_virtual;
} SeMemorySnapshot;
typedef struct {void *context;int (*query)(void *,SeMemorySnapshot *);} SeMemoryStatus;
typedef struct {uint64_t commit_limit,commit_used,virtual_size,available_virtual;} SeMemoryBudget;
static inline int se_memory_status(SeCpu *c,SeMemoryStatus *p,uint64_t address){
    if(!se_ptr(c,address,64,1))return 0;
    if(se_load(c,address,4)!=64){se_win_error(c,87);return 0;}
    SeMemorySnapshot s={0};
    if(!p||!p->query||!p->query(p->context,&s)||!s.physical||s.load>100||
       s.available_physical>s.physical||s.available_commit>s.commit||s.available_virtual>s.virtual_size){
        se_win_error(c,8);return 0;
    }
    se_store(c,address+4,s.load,4);se_store(c,address+8,s.physical,8);
    se_store(c,address+16,s.available_physical,8);se_store(c,address+24,s.commit,8);
    se_store(c,address+32,s.available_commit,8);se_store(c,address+40,s.virtual_size,8);
    se_store(c,address+48,s.available_virtual,8);se_store(c,address+56,0,8);
    return !c->error;
}
static inline int se_memory_status_import(SeCpu *c,SeMemoryStatus *p){
    int result=se_memory_status(c,p,se_winarg(c,0));
    if(c->error)return c->error;return se_crt_return(c,(uint64_t)result);
}
/* Linux/Android system snapshot plus explicit guest limits. MemAvailable
 * includes reclaimable pages; CommitLimit/Committed_AS describe system commit.
 * RLIMIT_AS is an additional upper bound, not a promise that malloc succeeds.
 * An embedder must incorporate its own/cgroup limits in commit_limit. No
 * fabricated virtual range is used when an address manager is not configured.
 */
static inline int se_posix_memory_status(void *context,SeMemorySnapshot *s){
    SeMemoryBudget *b=context;
    if(!b||!b->commit_limit||b->commit_used>b->commit_limit||!b->virtual_size||b->available_virtual>b->virtual_size)return 0;
    FILE *f=fopen("/proc/meminfo","r");if(!f)return 0;
    uint64_t total=0,available=0,limit=0,used=0;unsigned found=0;char line[256],key[64],unit[8];uint64_t value;
    while(fgets(line,sizeof(line),f)){
        if(sscanf(line,"%63s %" SCNu64 " %7s",key,&value,unit)!=3||strcmp(unit,"kB")||value>UINT64_MAX/1024)continue;
        value*=1024;
        if(!strcmp(key,"MemTotal:")){total=value;found|=1;}
        else if(!strcmp(key,"MemAvailable:")){available=value;found|=2;}
        else if(!strcmp(key,"CommitLimit:")){limit=value;found|=4;}
        else if(!strcmp(key,"Committed_AS:")){used=value;found|=8;}
    }
    int bad=ferror(f);fclose(f);if(bad||found!=15||!total||available>total)return 0;
    uint64_t cap=b->commit_limit;struct rlimit r;
    if(getrlimit(RLIMIT_AS,&r))return 0;
    if(r.rlim_cur!=RLIM_INFINITY&&(uint64_t)r.rlim_cur<cap)cap=(uint64_t)r.rlim_cur;
    uint64_t free_commit=limit>used?limit-used:0;
    uint64_t own_available=cap>b->commit_used?cap-b->commit_used:0;
    *s=(SeMemorySnapshot){(uint32_t)(100.0L*(long double)(total-available)/(long double)total),total,available,
        cap<limit?cap:limit,own_available<free_commit?own_available:free_commit,b->virtual_size,b->available_virtual};
    if(s->available_commit>s->commit)s->available_commit=s->commit;
    return 1;
}
#endif
