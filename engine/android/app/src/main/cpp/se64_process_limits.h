/* Native implementation limits, independent of guest-visible Windows limits.
 * Prefer the HOST budgets, capped by the actual OS hard limits. Guest main and
 * child execution use explicit 256 MiB pthread stacks; RLIMIT_STACK covers the
 * launcher/exec main only (supported floor: Android's existing 8 MiB stack).
 * NOFILE floor 8192 covers the observed HOST retained-body fd high-water 4750
 * plus >3400 headroom; Android uses one AOT bundle, not one fd per JIT body.
 * This is a supported startup profile, not a bound on all future gameplay.
 * See docs/SE64-PROCESS-LIMITS.md for evidence and unsupported limits. */
#ifndef SE64_PROCESS_LIMITS_H
#define SE64_PROCESS_LIMITS_H
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/resource.h>
#include <unistd.h>
#define SE64_NATIVE_STACK_BYTES ((rlim_t)256 * 1024 * 1024)
#define SE64_NATIVE_NOFILE ((rlim_t)65536)
#define SE64_NATIVE_STACK_MIN ((rlim_t)8 * 1024 * 1024)
#define SE64_NATIVE_NOFILE_MIN ((rlim_t)8192)
static inline int se64_raise_limit(int resource, rlim_t desired, rlim_t minimum) {
    struct rlimit value;
    if (getrlimit(resource, &value)) return errno;
    if (desired < minimum) return EINVAL;
    if (value.rlim_max < minimum) return EPERM;
    rlim_t target = desired < value.rlim_max ? desired : value.rlim_max;
    if (value.rlim_cur >= target) return 0;
    value.rlim_cur = target;
    return setrlimit(resource, &value) ? errno : 0;
}
static inline int se64_process_limits_prepare(int log_fd) {
    int stack_rc = se64_raise_limit(RLIMIT_STACK, SE64_NATIVE_STACK_BYTES, SE64_NATIVE_STACK_MIN);
    int file_rc = se64_raise_limit(RLIMIT_NOFILE, SE64_NATIVE_NOFILE, SE64_NATIVE_NOFILE_MIN);
    struct rlimit stack = {0,0}, files = {0,0};
    int sr = getrlimit(RLIMIT_STACK, &stack), fr = getrlimit(RLIMIT_NOFILE, &files);
    dprintf(log_fd, "se64_process_limits stack_soft=%llu stack_hard=%llu nofile_soft=%llu nofile_hard=%llu child_stack_bytes=%llu stack_rc=%d nofile_rc=%d\n",
            (unsigned long long)stack.rlim_cur, (unsigned long long)stack.rlim_max,
            (unsigned long long)files.rlim_cur, (unsigned long long)files.rlim_max,
            (unsigned long long)SE64_NATIVE_STACK_BYTES, stack_rc, file_rc);
    return stack_rc ? stack_rc : file_rc ? file_rc : (sr || fr) ? EIO : 0;
}
static inline int se64_driver_stack_attr(pthread_attr_t *attr) {
    int rc = pthread_attr_init(attr);
    if (rc) return rc;
    rc = pthread_attr_setstacksize(attr, (size_t)SE64_NATIVE_STACK_BYTES);
    if (rc) pthread_attr_destroy(attr);
    return rc;
}
#endif
