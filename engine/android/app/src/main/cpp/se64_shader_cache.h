#ifndef SE64_SHADER_CACHE_H
#define SE64_SHADER_CACHE_H

/* DXVK 1.9.2 state cache configuration; no guest CPU or rendering changes.
 * The default path is the persistent run root itself, retaining old caches.
 * Compiler-thread overrides are opt-in and never replace a user's config; the owned config always
 * disables DXVK float controls (Adreno miscompilation, 2026-11-19).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SE64_SHADER_CACHE_WRITE
#define SE64_SHADER_CACHE_WRITE write
#endif

typedef struct {
    char cache_path[1024];
    char config_path[1200];
    unsigned compiler_threads; /* zero = DXVK auto (five on eight CPUs). */
    unsigned max_frame_latency; /* pace120: SE64_DXVK_MAX_FRAME_LATENCY 1..3, zero = DXVK default (unset) */
    unsigned relaxed_barriers;  /* pace120: SE64_DXVK_RELAXED_BARRIERS=1 -> d3d11.relaxedBarriers = True */
    unsigned cached_dynamic;    /* dxvkopt: SE64_DXVK_CACHED_DYN=1 -> d3d11.apitraceMode = True (Adreno Type 6 coherent+cached) */
    unsigned min_flush_us;      /* dxvkopt: SE64_DXVK_FLUSH_US 1000..32000 -> d3d11.minFlushIntervalUs = N */
    int writable;
} Se64ShaderCache;

static inline int se64_shader_cache_threads(const char *text, unsigned *threads)
{
    if (!text || !*text) { *threads = 0; return 0; }
    if (text[0] < '1' || text[0] > '8' || text[1]) { errno = EINVAL; return -1; }
    *threads = (unsigned)(text[0] - '0');
    return 0;
}

/* pace120 opt-in extras. Unset/"0" relaxed = nothing added: config bytes AND file name stay exactly the
 * pre-pace120 ones. Malformed values are EINVAL (the caller keeps DXVK's own configuration). */
static inline int se64_shader_cache_extras(const char *latency, const char *relaxed,
                                           unsigned *max_frame_latency, unsigned *relaxed_barriers)
{
    *max_frame_latency = 0; *relaxed_barriers = 0;
    if (latency && *latency) {
        if (latency[0] < '1' || latency[0] > '3' || latency[1]) { errno = EINVAL; return -1; }
        *max_frame_latency = (unsigned)(latency[0] - '0');
    }
    if (relaxed && *relaxed) {
        if ((relaxed[0] != '0' && relaxed[0] != '1') || relaxed[1]) { errno = EINVAL; return -1; }
        *relaxed_barriers = (unsigned)(relaxed[0] - '0');
    }
    return 0;
}

/* dxvkopt opt-in extras: cached dynamic buffers (d3d11.apitraceMode = True in DXVK 1.9.2) and
 * implicit-flush batching interval (d3d11.minFlushIntervalUs = 1000..32000). Both default OFF. */
static inline int se64_shader_cache_dxvkopt(const char *cached_dyn, const char *flush_us,
                                            unsigned *cached_dynamic, unsigned *min_flush_us)
{
    *cached_dynamic = 0; *min_flush_us = 0;
    if (cached_dyn && *cached_dyn) {
        if ((cached_dyn[0] != '0' && cached_dyn[0] != '1') || cached_dyn[1]) { errno = EINVAL; return -1; }
        *cached_dynamic = (unsigned)(cached_dyn[0] - '0');
    }
    if (flush_us && *flush_us) {
        unsigned v = 0;
        const char *p = flush_us;
        if (*p == '0') { errno = EINVAL; return -1; }
        for (; *p; ++p) {
            if (*p < '0' || *p > '9') { errno = EINVAL; return -1; }
            v = v * 10u + (unsigned)(*p - '0');
            if (v > 32000u) { errno = EINVAL; return -1; }
        }
        if (v < 1000u) { errno = EINVAL; return -1; }
        *min_flush_us = v;
    }
    return 0;
}

static inline int se64_shader_cache_setup(const char *root, const char *thread_text,
                                          Se64ShaderCache *report)
{
    char probe[1200], config[512], user_config[1200];
    const char *path = getenv("DXVK_STATE_CACHE_PATH");
    int fd, n, saved;
    struct stat st;
    memset(report, 0, sizeof *report);
    if (!root || root[0] != '/' || !root[1]) { errno = EINVAL; return -1; }
    if (se64_shader_cache_threads(thread_text, &report->compiler_threads)) return -1;
    if (se64_shader_cache_extras(getenv("SE64_DXVK_MAX_FRAME_LATENCY"), getenv("SE64_DXVK_RELAXED_BARRIERS"),
                                 &report->max_frame_latency, &report->relaxed_barriers)) return -1;
    if (se64_shader_cache_dxvkopt(getenv("SE64_DXVK_CACHED_DYN"), getenv("SE64_DXVK_FLUSH_US"),
                                  &report->cached_dynamic, &report->min_flush_us)) return -1;
    if (!path || !*path) path = root;
    if (!path || !*path || path[0] != '/' || strlen(path) >= sizeof report->cache_path) {
        errno = EINVAL; return -1;
    }
    strcpy(report->cache_path, path);
    /* Never create an unexpected custom path. The sanctioned run root exists. */
    if (stat(path, &st) || !S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }
    n = snprintf(probe, sizeof probe, "%s/.se64-cache-probe-XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof probe) { errno = ENAMETOOLONG; return -1; }
    fd = mkstemp(probe);
    if (fd < 0) return -1;
    saved = close(fd);
    if (unlink(probe)) return -1;
    if (saved) return -1;
    report->writable = 1;
    /* Explicit path survives changes to cwd and reuses the existing files.
     * This does not turn a state cache into a compiled Vulkan binary cache. */
    if ((!getenv("DXVK_STATE_CACHE_PATH") || !*getenv("DXVK_STATE_CACHE_PATH")) &&
        setenv("DXVK_STATE_CACHE_PATH", path, 1)) return -1;
    /* DXVK 1.9.2 writes duplicate <exe>_d3d11.log and <exe>_dxgi.log files in $PWD
     * whenever DXVK_LOG_PATH is unset, while ALSO writing every line to stderr
     * (-> logs/driver.log). Default to "none" to avoid redundant FUSE OBB I/O;
     * explicit user/developer DXVK_LOG_PATH overrides still win. */
    if ((!getenv("DXVK_LOG_PATH") || !*getenv("DXVK_LOG_PATH")) &&
        setenv("DXVK_LOG_PATH", "none", 1)) return -1;
    /* 2026-11-19 (V1 root cause): the config is ALWAYS written now, also for DXVK's automatic compiler-thread
     * count, because it carries d3d11.floatControls = False: DXVK's SPIR-V float-control execution modes are
     * miscompiled by the Qualcomm Adreno driver (Odin 3: the sun shadow-mask PS wrote nothing, lit shaders
     * behaved unshadowed = pale surfaces, first-person colour pass missed its EQUAL depth prepass = flat axe).
     * A user's own <root>/dxvk.conf still wins (EEXIST, nothing set; DXVK then reads $PWD/dxvk.conf). */
    n = snprintf(user_config, sizeof user_config, "%s/dxvk.conf", root);
    if (n < 0 || (size_t)n >= sizeof user_config) { errno = ENAMETOOLONG; return -1; }
    if (getenv("DXVK_CONFIG_FILE") || !lstat(user_config, &st) || errno != ENOENT) {
        errno = EEXIST; return -1;
    }
    if (report->compiler_threads)
        snprintf(config, sizeof config,
                 "dxvk.enableStateCache = True\ndxvk.numCompilerThreads = %u\nd3d11.floatControls = False\n",
                 report->compiler_threads);
    else
        snprintf(config, sizeof config, "dxvk.enableStateCache = True\nd3d11.floatControls = False\n");
    if (report->max_frame_latency || report->relaxed_barriers ||
        report->cached_dynamic || report->min_flush_us) {
        size_t at = strlen(config);
        if (report->max_frame_latency)
            at += (size_t)snprintf(config + at, sizeof config - at, "dxgi.maxFrameLatency = %u\n", report->max_frame_latency);
        if (report->relaxed_barriers)
            at += (size_t)snprintf(config + at, sizeof config - at, "d3d11.relaxedBarriers = True\n");
        if (report->cached_dynamic)
            at += (size_t)snprintf(config + at, sizeof config - at, "d3d11.apitraceMode = True\n");
        if (report->min_flush_us)
            snprintf(config + at, sizeof config - at, "d3d11.minFlushIntervalUs = %u\n", report->min_flush_us);
        if (report->cached_dynamic || report->min_flush_us)
            n = snprintf(report->config_path, sizeof report->config_path,
                         "%s/.se64-dxvk-v2-t%u-l%u-r%u-c%u-f%u.conf", path,
                         report->compiler_threads, report->max_frame_latency,
                         report->relaxed_barriers, report->cached_dynamic, report->min_flush_us);
        else
            n = snprintf(report->config_path, sizeof report->config_path, "%s/.se64-dxvk-v2-t%u-l%u-r%u.conf", path,
                         report->compiler_threads, report->max_frame_latency, report->relaxed_barriers);
    } else
        n = snprintf(report->config_path, sizeof report->config_path,
                     "%s/.se64-dxvk-v2-t%u.conf", path, report->compiler_threads);
    if (n < 0 || (size_t)n >= sizeof report->config_path) { errno = ENAMETOOLONG; return -1; }
    /* Unique owned config: do not truncate any existing file or follow links. */
    fd = open(report->config_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        char old[sizeof config];
        size_t total = 0, expect = strlen(config);
        ssize_t count;
        if (errno != EEXIST) return -1;
        fd = open(report->config_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0) return -1;
        if (fstat(fd, &st) || !S_ISREG(st.st_mode)) { close(fd); errno = EINVAL; return -1; }
        while (total < sizeof old) {
            count = read(fd, old + total, sizeof old - total);
            if (count > 0) { total += (size_t)count; continue; }
            if (count < 0 && errno == EINTR) continue;
            if (count < 0) { close(fd); errno = EIO; return -1; }
            break;
        }
        saved = close(fd);
        if (saved || total != expect || memcmp(old, config, expect)) {
            errno = EEXIST; return -1;
        }
    } else {
        size_t length = strlen(config), at = 0;
        int write_err = 0;
        while (at < length) {
            ssize_t written = SE64_SHADER_CACHE_WRITE(fd, config + at, length - at);
            if (written > 0) { at += (size_t)written; continue; }
            if (written < 0 && errno == EINTR) continue;
            write_err = 1;
            break;
        }
        saved = close(fd);
        if (write_err || at != length || saved) {
            /* Never leave a partial/0-byte owned config behind: on the next launch
             * it would trip EEXIST, skip DXVK_CONFIG_FILE, and revert DXVK to
             * d3d11.floatControls = True (broken Adreno shadows / pale surfaces). */
            (void)unlink(report->config_path);
            errno = EIO;
            return -1;
        }
    }
    return setenv("DXVK_CONFIG_FILE", report->config_path, 1);
}

#endif
