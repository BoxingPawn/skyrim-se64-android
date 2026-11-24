/* ARM64 NDK compile-only probe for the generation-reuse registries
 * (round21:se64-glm-reuse): no host execution, no execution.h dependency. */
#include <stdlib.h>
#include "events.h"
#include "semaphore.h"
#include "threads.h"
int se_arm_reuse_probe(SeEvents*e,SeSemaphores*s,SeThreads*t,uint64_t h){
 if(se_event_range(h))return (int)(se_event_handle(3,7)-SE_EVENT_BASE);
 if(se_sem_range(h))return (int)se_sem_handle(5,9);
 if(se_thread_range(h))return (int)se_thread_handle(11,13);
 return se_events_setup(e)+se_sem_setup(s)+se_threads_setup(t,0x10000,0,0);
}
