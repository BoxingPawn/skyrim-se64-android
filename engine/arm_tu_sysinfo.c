/* ARM64 NDK compile probe for the k32sysinfo family (driver include order). */
#include "crt.h"
#include "slist64.h"
#include "sysinfo_live64.h"
int probe(SeCpu*c,SeSysinfoTick64*t,uint64_t*v){
 return se_slist_init_import64(c)+se_slist_push_import64(c)+se_slist_pop_import64(c)
  +se_slist_flush_import64(c)+se_slist_depth_import64(c)
  +se_system_time_as_filetime_import64(c,*v)
  +!se_sysinfo_tick64_provider(t,v)+(int)SE_SLIST_DEPTH64(*v);
}
