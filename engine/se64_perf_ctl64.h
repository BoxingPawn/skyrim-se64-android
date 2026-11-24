/* Lock-free 64-byte shared performance & live-visual control block (nt85).
 *
 * Mapped at <runDir>/se64-perf-ctl.shm (or $SE64_PERF_CTL_SHM) by:
 *   - libmain.so (creates/initializes, writes ADPF/thermal/affinity/effective_fps)
 *   - libse64_driver_exec.so (reads live color_grade & effective_fps, increments VFS neg-cache stats)
 *   - Java Se64PerfCtlBridge (live-switches color_grade from In-Game Side-Drawer, reads live telemetry)
 *
 * Pure C99, zero extra dependencies, strictly fail-safe (returns defaults if unmapped). */
#ifndef SE64_PERF_CTL64_H
#define SE64_PERF_CTL64_H

#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define SE64_PERF_CTL_MAGIC   UINT32_C(0x53455043) /* 'SEPC' */
#define SE64_PERF_CTL_VERSION 1u
#define SE64_PERF_CTL_BYTES   64u

#define SE64_COLOR_GRADE_OFF       0u
#define SE64_COLOR_GRADE_NATURAL   1u
#define SE64_COLOR_GRADE_CINEMATIC 2u
#define SE64_COLOR_GRADE_VIVID     3u
#define SE64_COLOR_GRADE_MAX       3u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t color_grade;         /* 0=Off, 1=Natural, 2=Cinematic, 3=Vivid */
    uint32_t effective_fps;       /* 0=use base_fps/env, else live thermal-capped FPS (1..240) */
    uint32_t base_fps;            /* configured max FPS cap (0=uncapped, 30, 40, 60...) */
    uint32_t thermal_step;        /* 0=normal, 1=step-down(40), 2=step-down(30) */
    uint32_t thermal_headroom_u;  /* float IEEE-754 bits of AThermal_getThermalHeadroom(10); 0xBF800000 (-1.0f) if N/A */
    uint32_t adpf_active;         /* 1 if ADPF hint session is active */
    uint32_t affinity_applied_lo; /* applied CPU affinity mask (low 32 bits) */
    uint32_t vfs_neg_hits;        /* saved ENOENT overlay lookups */
    uint32_t vfs_neg_stores;      /* cached missing overlay paths */
    uint32_t reserved[5];
} Se64PerfCtlShm64;

_Static_assert(sizeof(Se64PerfCtlShm64) == SE64_PERF_CTL_BYTES, "Se64PerfCtlShm64 size");

static inline uint32_t se64_perf_ctl_float_to_u32(float f) {
    uint32_t u = 0;
    memcpy(&u, &f, sizeof u);
    return u;
}

static inline float se64_perf_ctl_u32_to_float(uint32_t u) {
    float f = 0.0f;
    memcpy(&f, &u, sizeof f);
    return f;
}

static inline uint32_t se64_perf_ctl_parse_color_env(const char *v) {
    if (!v || !*v) return 0u;
    if (v[0] >= '0' && v[0] <= '3' && v[1] == '\0') return (uint32_t)(v[0] - '0');
    return 0u;
}

static inline Se64PerfCtlShm64 *se64_perf_ctl_map_path(const char *path, int create) {
    int flags = create ? (O_RDWR | O_CREAT | O_CLOEXEC) : (O_RDWR | O_CLOEXEC);
    int fd;
    struct stat st;
    void *p;
    if (!path || !*path) return NULL;
    fd = open(path, flags, 0644);
    if (fd < 0) return NULL;
    if (create) {
        if (ftruncate(fd, (off_t)sizeof(Se64PerfCtlShm64)) != 0) {
            close(fd);
            return NULL;
        }
        (void)fchmod(fd, 0644);
    } else {
        if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(Se64PerfCtlShm64)) {
            close(fd);
            return NULL;
        }
    }
    p = mmap(NULL, sizeof(Se64PerfCtlShm64), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return NULL;
    {
        Se64PerfCtlShm64 *s = (Se64PerfCtlShm64 *)p;
        if (create && (__atomic_load_n(&s->magic, __ATOMIC_ACQUIRE) != SE64_PERF_CTL_MAGIC ||
                       __atomic_load_n(&s->version, __ATOMIC_ACQUIRE) != SE64_PERF_CTL_VERSION)) {
            memset(s, 0, sizeof *s);
            s->thermal_headroom_u = se64_perf_ctl_float_to_u32(-1.0f);
            s->version = SE64_PERF_CTL_VERSION;
            __atomic_store_n(&s->magic, SE64_PERF_CTL_MAGIC, __ATOMIC_RELEASE);
        } else if (!create && (__atomic_load_n(&s->magic, __ATOMIC_ACQUIRE) != SE64_PERF_CTL_MAGIC ||
                               __atomic_load_n(&s->version, __ATOMIC_ACQUIRE) != SE64_PERF_CTL_VERSION)) {
            munmap(p, sizeof(Se64PerfCtlShm64));
            return NULL;
        }
        return s;
    }
}

/* Process-local lazy handle for driver / helper use (tries $SE64_PERF_CTL_SHM, then ./se64-perf-ctl.shm). */
static inline Se64PerfCtlShm64 *se64_perf_ctl_lazy(void) {
    static Se64PerfCtlShm64 *g_ctl = NULL;
    static int g_tried = 0;
    if (__builtin_expect(__atomic_load_n(&g_tried, __ATOMIC_ACQUIRE), 1)) return g_ctl;
    if (__atomic_exchange_n(&g_tried, 1, __ATOMIC_ACQ_REL) == 0) {
        const char *envp = getenv("SE64_PERF_CTL_SHM");
        Se64PerfCtlShm64 *m = (envp && *envp) ? se64_perf_ctl_map_path(envp, 0) : NULL;
        if (!m) m = se64_perf_ctl_map_path("./se64-perf-ctl.shm", 0);
        __atomic_store_n(&g_ctl, m, __ATOMIC_RELEASE);
    }
    return __atomic_load_n(&g_ctl, __ATOMIC_ACQUIRE);
}

static inline uint32_t se64_perf_ctl_read_color_grade(void) {
    Se64PerfCtlShm64 *s = se64_perf_ctl_lazy();
    if (s) {
        uint32_t g = __atomic_load_n(&s->color_grade, __ATOMIC_RELAXED);
        return g <= SE64_COLOR_GRADE_MAX ? g : 0u;
    }
    {
        static int env_cached = -1;
        if (env_cached < 0) env_cached = (int)se64_perf_ctl_parse_color_env(getenv("SE64_COLOR_GRADE"));
        return (uint32_t)env_cached;
    }
}

static inline uint32_t se64_perf_ctl_read_effective_fps(int *has_shm) {
    Se64PerfCtlShm64 *s = se64_perf_ctl_lazy();
    if (!s) {
        if (has_shm) *has_shm = 0;
        return 0u;
    }
    if (has_shm) *has_shm = 1;
    {
        uint32_t fps = __atomic_load_n(&s->effective_fps, __ATOMIC_RELAXED);
        return (fps <= 240u) ? fps : 0u;
    }
}

static inline void se64_perf_ctl_inc_vfs_hit(void) {
    Se64PerfCtlShm64 *s = se64_perf_ctl_lazy();
    if (s) (void)__atomic_fetch_add(&s->vfs_neg_hits, 1u, __ATOMIC_RELAXED);
}

static inline void se64_perf_ctl_inc_vfs_store(void) {
    Se64PerfCtlShm64 *s = se64_perf_ctl_lazy();
    if (s) (void)__atomic_fetch_add(&s->vfs_neg_stores, 1u, __ATOMIC_RELAXED);
}

#endif
