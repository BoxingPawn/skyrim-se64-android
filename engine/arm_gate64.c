/* ARM64 compile gate: the body-shaped TU with both opt-in switches on. */
#define SE64_REGION_EPOCH64 1
#define SE64_REGION_FAST64 1
#define SE64_EPOCH_APPEND64 1
#define SE64_REGION_WIN_KEEP64 1
#define SE64_REGION_STATS64 1
#define SE64_REGION_INDEX 1
#include "region_site_access64.h"
#include "heap64.h"
#include "ds_winmiss64.h"
unsigned long se_arm_gate64(SeBodyTls64*t,SeRegionWin64*w,SeCpu*c,uint64_t a,uint64_t v){
    if(se_region_site_se_load(t,w,c,a,8))se_region_site_se_store(t,w,c,a,v,4);
    return (unsigned long)se_mem_epoch_load64();
}
