/* SE64 Android CPU performance profile helper implementation.
 * HOST (non-Android) builds compile every function; Android-only facilities
 * return SE64_PERF_UNSUPPORTED there so the HOST contract can observe the
 * degradation. On Android every facility is runtime-guarded by the device API
 * level (ro.build.version.sdk), never assumed from compile-time macros. */
#define _GNU_SOURCE /* CPU_SET/sched_setaffinity/SCHED_BATCH in glibc sched.h */
#include "android_perf64.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/mman.h>
#include <sys/param.h>
#include <sys/utsname.h>
#include <sched.h>

#ifdef __ANDROID__
#include <jni.h>
#include <sys/system_properties.h>
#include <android/performance_hint.h>
/* NDK r27.2 thermal.h references AThermalHeadroomThreshold without a C
 * typedef (the type is declared as `struct AThermalHeadroomThreshold`), so a
 * plain C include does not compile. Pre-declare the alias; the SDK is
 * read-only and newer NDKs fix the header. */
typedef enum AThermalStatus AThermalStatus;
typedef struct AThermalHeadroomThreshold AThermalHeadroomThreshold;
#include <android/thermal.h>
#endif

/* ---------- small bounded text helpers ---------- */

/* Read one whole sysfs/proc file (they are tiny). Returns 0 on success. */
static int se64_perf_read_file64(const char* path, char* buf, size_t n)
{
    FILE* f = fopen(path, "r");
    if (!f)
        return -1;
    size_t got = fread(buf, 1, n - 1, f);
    int bad = ferror(f);
    fclose(f);
    if (bad)
        return -1;
    buf[got] = 0;
    return 0;
}

/* Parse a cpu list like "0-7" or "0-3,6-7" into ascending cpu numbers.
 * Returns count, or -1 on malformed input. Max 256 cpus. */
static int se64_perf_parse_cpu_list64(const char* s, int* out, int max)
{
    int n = 0;
    for (;;) {
        while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
            s++;
        if (!*s)
            break;
        char* end = 0;
        long a = strtol(s, &end, 10);
        if (end == s || a < 0)
            return -1;
        long b = a;
        s = end;
        if (*s == '-') {
            b = strtol(s + 1, &end, 10);
            if (end == s + 1 || b < a || b > 255)
                return -1;
            s = end;
        }
        if (a > 255)
            return -1;
        for (long c = a; c <= b; c++) {
            if (n >= max)
                return -1;
            out[n++] = (int)c;
        }
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s == ',')
            s++;
        else if (*s && *s != '\n' && *s != '\r')
            return -1;
    }
    return n;
}

/* ---------- topology ---------- */

int se64_perf_topology64(SePerfTopology64* t, const char* sysfs_root)
{
    if (!t || !sysfs_root || !*sysfs_root)
        return SE64_PERF_EINVAL;
    memset(t, 0, sizeof(*t));

    char path[512];
    char buf[256];
    snprintf(path, sizeof(path), "%s/devices/system/cpu/present", sysfs_root);
    if (se64_perf_read_file64(path, buf, sizeof(buf)))
        return SE64_PERF_ENOENT;
    int cpus[256];
    int ncpu = se64_perf_parse_cpu_list64(buf, cpus, 256);
    if (ncpu <= 0)
        return SE64_PERF_ENOENT;
    t->ncpu = ncpu;

    /* Per-CPU max frequency; offline/no-cpufreq CPUs keep freq 0 and join no
     * cluster. Adjacent CPUs with equal freq form one cluster. */
    uint32_t freq[256];
    for (int i = 0; i < ncpu; i++) {
        snprintf(path, sizeof(path), "%s/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq",
                 sysfs_root, cpus[i]);
        char fbuf[64];
        if (se64_perf_read_file64(path, fbuf, sizeof(fbuf)) || fbuf[0] < '0' || fbuf[0] > '9') {
            freq[i] = 0;
            continue;
        }
        char* end = 0;
        unsigned long v = strtoul(fbuf, &end, 10);
        if (end == fbuf || v > 0xFFFFFFFFul)
            return SE64_PERF_EINVAL;
        freq[i] = (uint32_t)v;
    }

    /* Distinct frequencies ascending, cluster model limited to three levels. */
    uint32_t levels[4];
    int nlev = 0;
    for (int i = 0; i < ncpu; i++) {
        if (!freq[i])
            continue;
        int j = 0;
        for (; j < nlev; j++)
            if (levels[j] == freq[i])
                break;
        if (j == nlev) {
            if (nlev >= 3)
                return SE64_PERF_EINVAL; /* >3 frequency levels unmodelled */
            levels[nlev++] = freq[i];
        }
    }
    if (!nlev)
        return SE64_PERF_ENOENT; /* no cpufreq info at all */
    for (int i = 0; i < nlev; i++) /* insertion sort ascending */
        for (int j = i + 1; j < nlev; j++)
            if (levels[j] < levels[i]) {
                uint32_t tmp = levels[i];
                levels[i] = levels[j];
                levels[j] = tmp;
            }
    t->nfreq = nlev;

    /* Adjacency grouping over the ascending present list. */
    SePerfCluster64 groups[256];
    int ngrp = 0;
    for (int i = 0; i < ncpu;) {
        if (!freq[i]) {
            i++;
            continue;
        }
        int first = i;
        while (i + 1 < ncpu && cpus[i + 1] == cpus[i] + 1 && freq[i + 1] == freq[i])
            i++;
        groups[ngrp].first = cpus[first];
        groups[ngrp].count = i - first + 1;
        groups[ngrp].max_freq_khz = freq[first];
        ngrp++;
        i++;
    }

    /* Map clusters onto little/mid/big by frequency rank. The lowest rank is
     * always little; the highest is big when nlev >= 2. */
    for (int g = 0; g < ngrp; g++) {
        int rank = 0;
        for (int i = 0; i < nlev; i++)
            if (levels[i] < groups[g].max_freq_khz)
                rank++;
        if (rank == 0)
            t->little = groups[g];
        else if (nlev >= 3 && rank == 1)
            t->mid = groups[g];
        else
            t->big = groups[g];
    }
    return SE64_PERF_OK;
}

uint64_t se64_perf_cluster_mask64(const SePerfCluster64* c)
{
    if (!c || c->count <= 0)
        return 0;
    uint64_t m = 0;
    for (int i = 0; i < c->count && c->first + i < 64; i++)
        m |= UINT64_C(1) << (c->first + i);
    return m;
}

uint64_t se64_perf_topology_mask64(const SePerfTopology64* t)
{
    if (!t)
        return 0;
    return se64_perf_cluster_mask64(&t->little) | se64_perf_cluster_mask64(&t->mid) |
           se64_perf_cluster_mask64(&t->big);
}

/* ---------- affinity ---------- */

static int se64_perf_cpu_mask_to_set64(uint64_t m, cpu_set_t* set)
{
    CPU_ZERO(set);
    if (m == 0)
        return SE64_PERF_EINVAL;
    for (int i = 0; i < 64; i++)
        if (m & (UINT64_C(1) << i))
            CPU_SET(i, set);
    return SE64_PERF_OK;
}

static uint64_t se64_perf_set_to_cpu_mask64(const cpu_set_t* set)
{
    uint64_t m = 0;
    for (int i = 0; i < 64; i++)
        if (CPU_ISSET(i, set))
            m |= UINT64_C(1) << i;
    return m;
}

uint64_t se64_perf_allowed_cpus64(void)
{
    char buf[16384];
    if (se64_perf_read_file64("/proc/self/status", buf, sizeof(buf)))
        return 0;
    char* line = strstr(buf, "Cpus_allowed_list:");
    if (!line)
        return 0;
    line += strlen("Cpus_allowed_list:");
    /* Parse only this line: later status lines (Mems_allowed_list) also hold
     * numbers and must not leak into the mask. */
    char* nl = strchr(line, '\n');
    if (nl)
        *nl = 0;
    int cpus[256];
    int n = se64_perf_parse_cpu_list64(line, cpus, 256);
    if (n <= 0)
        return 0;
    uint64_t m = 0;
    for (int i = 0; i < n; i++)
        if (cpus[i] < 64)
            m |= UINT64_C(1) << cpus[i];
    return m;
}

int se64_perf_setaffinity64(pid_t tid, uint64_t mask, uint64_t* applied, int* err)
{
    if (err)
        *err = 0;
    if (applied)
        *applied = 0;
    cpu_set_t set;
    int rc = se64_perf_cpu_mask_to_set64(mask, &set);
    if (rc)
        return rc;
    if (sched_setaffinity(tid, sizeof(set), &set) != 0) {
        if (err)
            *err = errno;
        return SE64_PERF_ESYS;
    }
    /* Report what the scheduler really applied: the kernel intersects with
     * the thread's cgroup cpuset and may migrate tasks regardless. */
    cpu_set_t got;
    if (sched_getaffinity(tid, sizeof(got), &got) != 0) {
        if (err)
            *err = errno;
        return SE64_PERF_ESYS;
    }
    for (int i = 64; i < CPU_SETSIZE; i++)
        if (CPU_ISSET(i, &got))
            return SE64_PERF_EINVAL; /* >64 allowed cpus unmodelled */
    if (applied)
        *applied = se64_perf_set_to_cpu_mask64(&got);
    return SE64_PERF_OK;
}

int se64_perf_sched_rt_probe64(pid_t tid, int* err)
{
    if (err)
        *err = 0;
    int old_policy = sched_getscheduler(tid);
    if (old_policy < 0) {
        if (err)
            *err = errno;
        return SE64_PERF_ESYS;
    }
    struct sched_param old_param;
    if (sched_getparam(tid, &old_param) != 0) {
        if (err)
            *err = errno;
        return SE64_PERF_ESYS;
    }
    struct sched_param rt = {.sched_priority = 1};
    if (sched_setscheduler(tid, SCHED_FIFO, &rt) != 0) {
        if (err)
            *err = errno;
        return SE64_PERF_ESYS; /* expected EPERM for apps / user-build shell */
    }
    int rc = sched_setscheduler(tid, old_policy, &old_param) == 0 ? SE64_PERF_OK : SE64_PERF_ESYS;
    if (rc != SE64_PERF_OK && err)
        *err = errno;
    return rc;
}

/* ---------- huge pages / arenas ---------- */

int se64_perf_arena_advise64(void* addr, size_t len, int* err)
{
    if (err)
        *err = 0;
    uintptr_t lo = ((uintptr_t)addr + 4095) & ~(uintptr_t)4095;
    uintptr_t hi = ((uintptr_t)addr + len) & ~(uintptr_t)4095;
    if (len == 0 || hi <= lo)
        return SE64_PERF_EINVAL;
    if (madvise((void*)lo, hi - lo, MADV_HUGEPAGE) != 0) {
        if (err)
            *err = errno;
        return SE64_PERF_ESYS;
    }
    return SE64_PERF_OK;
}

int se64_perf_thp_state64(char* mode, size_t n)
{
    char buf[256];
    if (se64_perf_read_file64("/sys/kernel/mm/transparent_hugepage/enabled", buf, sizeof(buf)))
        return SE64_PERF_ENOENT;
    /* Format: "[madvise] always never" - keep the bracketed token. */
    const char* b = strchr(buf, '[');
    const char* e = b ? strchr(b, ']') : 0;
    if (!b || !e || e - b - 1 <= 0) {
        if (n > 0)
            mode[0] = 0;
        return SE64_PERF_ENOENT;
    }
    size_t l = (size_t)(e - b - 1);
    if (l >= n)
        l = n - 1;
    memcpy(mode, b + 1, l);
    mode[l] = 0;
    return SE64_PERF_OK;
}

/* ---------- Android runtime ---------- */

int se64_perf_api_level64(void)
{
#ifdef __ANDROID__
    char v[32] = {0};
    if (__system_property_get("ro.build.version.sdk", v) <= 0)
        return 0;
    return atoi(v);
#else
    return 0;
#endif
}

struct SePerfHintSession64 {
#ifdef __ANDROID__
    APerformanceHintManager* manager;
    APerformanceHintSession* session;
#else
    char _unused;
#endif
};

#ifdef __ANDROID__

int se64_perf_adpf_session64(const pid_t* tids, int n, int64_t target_ns,
                             SePerfHintSession64** out)
{
    if (out)
        *out = 0;
    if (!tids || n <= 0 || n > 64 || target_ns <= 0)
        return SE64_PERF_EINVAL;
    if (se64_perf_api_level64() < 33)
        return SE64_PERF_UNSUPPORTED;
    APerformanceHintManager* m = APerformanceHint_getManager();
    if (!m)
        return SE64_PERF_ESTATE;
    int32_t ids[64];
    for (int i = 0; i < n; i++) {
        if (tids[i] <= 0)
            return SE64_PERF_EINVAL;
        ids[i] = (int32_t)tids[i];
    }
    APerformanceHintSession* s = APerformanceHint_createSession(m, ids, (size_t)n, target_ns);
    if (!s)
        return SE64_PERF_ESTATE;
    SePerfHintSession64* h = malloc(sizeof(*h));
    if (!h) {
        APerformanceHint_closeSession(s);
        return SE64_PERF_ESYS;
    }
    h->manager = m;
    h->session = s;
    *out = h;
    return SE64_PERF_OK;
}

int se64_perf_adpf_report64(SePerfHintSession64* s, int64_t target_ns, int64_t actual_ns)
{
    if (!s || !s->session || target_ns <= 0 || actual_ns <= 0)
        return SE64_PERF_EINVAL;
    /* NDK r27 returns 0 on success, non-zero on failure (EINVAL/..). */
    if (APerformanceHint_updateTargetWorkDuration(s->session, target_ns) != 0)
        return SE64_PERF_ESYS;
    if (APerformanceHint_reportActualWorkDuration(s->session, actual_ns) != 0)
        return SE64_PERF_ESYS;
    return SE64_PERF_OK;
}

int se64_perf_adpf_close64(SePerfHintSession64* s)
{
    if (!s || !s->session)
        return SE64_PERF_EINVAL;
    APerformanceHint_closeSession(s->session);
    free(s);
    return SE64_PERF_OK;
}

float se64_perf_thermal_headroom64(int forecast_seconds)
{
    if (se64_perf_api_level64() < 31)
        return -1.0f;
    if (forecast_seconds < 0)
        return -1.0f;
    AThermalManager* m = AThermal_acquireManager();
    if (!m)
        return -1.0f;
    float h = AThermal_getThermalHeadroom(m, forecast_seconds);
    AThermal_releaseManager(m);
    return h;
}

int se64_perf_sustained_mode64(void* jnienv_raw, void* activity, int enable)
{
    JNIEnv* env = (JNIEnv*)jnienv_raw;
    if (!env || !activity)
        return SE64_PERF_EINVAL;
    if (se64_perf_api_level64() < 24)
        return SE64_PERF_UNSUPPORTED;
    jclass cls = (*env)->GetObjectClass(env, (jobject)activity);
    if (!cls)
        return SE64_PERF_ESTATE;
    jmethodID get_window = (*env)->GetMethodID(env, cls, "getWindow", "()Landroid/view/Window;");
    if (!get_window)
        return SE64_PERF_ESTATE;
    jobject window = (*env)->CallObjectMethod(env, (jobject)activity, get_window);
    if (!window)
        return SE64_PERF_ESTATE;
    jclass wcls = (*env)->GetObjectClass(env, window);
    if (!wcls)
        return SE64_PERF_ESTATE;
    jmethodID set_mode = (*env)->GetMethodID(env, wcls, "setSustainedPerformanceMode", "(Z)V");
    if (!set_mode)
        return SE64_PERF_ESTATE;
    (*env)->CallVoidMethod(env, window, set_mode, (jboolean)(enable ? JNI_TRUE : JNI_FALSE));
    return SE64_PERF_OK;
}

#else /* !__ANDROID__ : documented HOST degradation */

int se64_perf_adpf_session64(const pid_t* tids, int n, int64_t target_ns,
                             SePerfHintSession64** out)
{
    (void)tids;
    (void)n;
    (void)target_ns;
    if (out)
        *out = 0;
    return SE64_PERF_UNSUPPORTED;
}

int se64_perf_adpf_report64(SePerfHintSession64* s, int64_t target_ns, int64_t actual_ns)
{
    (void)s;
    (void)target_ns;
    (void)actual_ns;
    return SE64_PERF_UNSUPPORTED;
}

int se64_perf_adpf_close64(SePerfHintSession64* s)
{
    (void)s;
    return SE64_PERF_UNSUPPORTED;
}

float se64_perf_thermal_headroom64(int forecast_seconds)
{
    (void)forecast_seconds;
    return -1.0f;
}

int se64_perf_sustained_mode64(void* jnienv_raw, void* activity, int enable)
{
    (void)jnienv_raw;
    (void)activity;
    (void)enable;
    return SE64_PERF_UNSUPPORTED;
}

#endif /* __ANDROID__ */
