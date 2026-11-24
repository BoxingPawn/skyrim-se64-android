/* ARM64 NDK compile-only probe (se64-glm-scheduler): the FIFO ticket gate and
 * the bundle-dispatch cache headers must build for the Android driver TU. */
#include "execution.h"
#include "body_bundle64.h"
int se64_arm_exec_probe(SeCpu*c,SeExecution*p,SeExecutionTurn*t){
 if(se_execution_setup(p)||se_execution_bind(c,t,1024)||se_execution_enter(t))return 1;
 int rc=se_execution_yield_cpu(c,t);
 rc=rc?rc:se_execution_safepoint(c);
 se_execution_leave(t);se_execution_destroy(p);return rc;
}
