/* SE64 Android CPU performance profile helper (Tab S8 Ultra / Snapdragon 8 Gen 1).
 *
 * Scope: thread affinity for the guest main/render/loader threads, ADPF hint
 * sessions (android/performance_hint.h, API 33+), thermal headroom
 * (android/thermal.h, API 31+), Sustained Performance Mode via JNI (Window
 * method, API 24+), and huge-page advice for the guest arenas. Everything is
 * declared for HOST (x86-64 Linux) builds too; Android-only facilities return
 * SE64_PERF_UNSUPPORTED on HOST so contracts can run in the HOST container.
 * No invented success: every facility reports the applied/observed state or an
 * explicit error, and nothing loops or blocks.
 *
 * Documented platform constraints (see ANDROID-PERF.md):
 *  - sched_setaffinity is intersected with the thread's cgroup cpuset
 *    (top-app/foreground/background); an empty intersection fails EINVAL and
 *    the scheduler may also migrate/ignore an app's affinity. The helper always
 *    reports the mask actually applied by sched_getaffinity afterwards.
 *  - SCHED_FIFO/SCHED_RR require CAP_SYS_NICE: unavailable to apps and to
 *    adb shell on user builds. se64_perf_sched_rt_probe64 is a diagnostic
 *    probe that restores the previous policy, never a tuned policy.
 *  - Android 12+ discourages big-core pinning; the recommended path is ADPF. */
#ifndef SE64_ANDROID_PERF64_H
#define SE64_ANDROID_PERF64_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define SE64_PERF_OK           0
#define SE64_PERF_EINVAL      (-1)  /* bad argument or unmodelled width */
#define SE64_PERF_ENOENT      (-2)  /* required sysfs/proc node missing/unreadable */
#define SE64_PERF_ESYS        (-3)  /* syscall/libc failed; detail in *err (errno) */
#define SE64_PERF_UNSUPPORTED (-4)  /* not Android / Android API level too low */
#define SE64_PERF_ESTATE      (-5)  /* facility present but declined (JNI/JVM) */

typedef struct { int first; int count; uint32_t max_freq_khz; } SePerfCluster64;

/* Clusters are groups of adjacent present CPUs sharing one cpuinfo_max_freq.
 * little = lowest freq group, big = highest, mid = middle (count 0 when the
 * SoC exposes only two clusters). count 0 means "no such cluster on this SoC".
 * Snapdragon 8 Gen 1: little = 4x A510, mid = 3x A710, big = 1x X2. */
typedef struct {
    SePerfCluster64 little, mid, big;
    int ncpu;    /* CPUs in the parsed "present" list (may exceed mask width) */
    int nfreq;   /* distinct max frequencies found (1..3 modelled) */
} SePerfTopology64;

/* Parse <sysfs_root>/devices/system/cpu/present and per-CPU
 * cpufreq/cpuinfo_max_freq. sysfs_root is "/sys" on device, overridable for
 * contracts. Offline CPUs without a readable max freq are counted in ncpu but
 * excluded from clusters (max_freq_khz 0). */
int se64_perf_topology64(SePerfTopology64* t, const char* sysfs_root);

/* Bitmask of a cluster (0 when absent). Masks are limited to CPU 0..63;
 * SoCs with >64 CPUs return SE64_PERF_EINVAL from the setters. */
uint64_t se64_perf_cluster_mask64(const SePerfCluster64* c);

/* Union of little+mid+big (all parsed performance CPUs). */
uint64_t se64_perf_topology_mask64(const SePerfTopology64* t);

/* Caller's Cpus_allowed_list expanded to a mask (cgroup-effective ceiling). */
uint64_t se64_perf_allowed_cpus64(void);

/* sched_setaffinity for tid (0 = caller thread). On success *applied holds the
 * mask confirmed by sched_getaffinity (the cgroup may have clipped it). */
int se64_perf_setaffinity64(pid_t tid, uint64_t mask, uint64_t* applied, int* err);

/* One-shot SCHED_FIFO probe (priority 1) that immediately restores the
 * previous policy. Expected EPERM for apps / adb shell on user builds;
 * returns SE64_PERF_OK only if the kernel actually granted RT. */
int se64_perf_sched_rt_probe64(pid_t tid, int* err);

/* Transparent-huge-page advice for one guest arena. Page-aligns inward,
 * applies MADV_HUGEPAGE and reports errno through *err. */
int se64_perf_arena_advise64(void* addr, size_t len, int* err);

/* Current THP mode ("always"/"madvise"/"never" from the enabled file). */
int se64_perf_thp_state64(char* mode, size_t n);

/* Runtime Android API level (0 off-Android). */
int se64_perf_api_level64(void);

/* --- Android-only facilities; SE64_PERF_UNSUPPORTED on HOST --- */
typedef struct SePerfHintSession64 SePerfHintSession64;

/* ADPF hint session over the given thread ids (caller tid, 0). Requires
 * API 33+. target_ns is the initial target work duration. */
int se64_perf_adpf_session64(const pid_t* tids, int n, int64_t target_ns,
                             SePerfHintSession64** out);

/* Per-frame ADPF report: update target, then report actual duration. */
int se64_perf_adpf_report64(SePerfHintSession64* s, int64_t target_ns, int64_t actual_ns);
int se64_perf_adpf_close64(SePerfHintSession64* s);

/* PowerManager thermal headroom forecast (API 31+): 1.0 = thermal SEVERE.
 * Negative result on HOST / API < 31. */
float se64_perf_thermal_headroom64(int forecast_seconds);

/* Sustained Performance Mode: Window.setSustainedPerformanceMode on the given
 * activity (JNI). jnienv_raw is a JNIEnv*, activity a jobject. The method
 * returns void; success is defined as both JNI lookups resolving and the call
 * dispatching, so SE64_PERF_OK does NOT prove the mode engaged (the window may
 * decline while unfocused). Requires API 24+ and a focused window. */
int se64_perf_sustained_mode64(void* jnienv_raw, void* activity, int enable);
#endif
