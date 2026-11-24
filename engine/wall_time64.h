/* _time64 success path: UTC seconds since1970, full64 return/optional output.
 * Clock/date failures stop explicitly; UCRT errno/error-path behavior is not
 * modeled. Injected original-start clocks and live POSIX clocks are separate.
 */
#ifndef SE64_WALL_TIME64_H
#define SE64_WALL_TIME64_H
#include <time.h>
#include "crt.h"
typedef int(*SeWallTime64)(void*,uint64_t*);
#define SE_WALL_TIME64_MAX UINT64_C(32535215999) /* End of3000 UTC. */
static inline int se_posix_wall_time64(void*unused,uint64_t*out){
 (void)unused;struct timespec t;
 if(clock_gettime(CLOCK_REALTIME,&t)||t.tv_sec<0||t.tv_nsec<0||t.tv_nsec>=1000000000||(uint64_t)t.tv_sec>SE_WALL_TIME64_MAX)return 0;
 *out=(uint64_t)t.tv_sec;return 1;
}
static inline int se_wall_time64_import(SeCpu*c,SeWallTime64 provider,void*state){
 uint64_t destination=se_winarg(c,0),result;if(c->error)return c->error;
 if(destination&&!se_ptr(c,destination,8,1))return c->error;
 if(!provider||!provider(state,&result)||result>SE_WALL_TIME64_MAX)return c->error=SE_TARGET;
 if(destination)se_store(c,destination,result,8);return c->error?c->error:se_crt_return(c,result);
}
#endif
