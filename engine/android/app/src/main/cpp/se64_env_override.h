#ifndef SE64_ENV_OVERRIDE_H
#define SE64_ENV_OVERRIDE_H

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../../../script_events64.h"
#include "../../../../../native_sched64.h"
#include "../../../../../core_plan64.h"

typedef void (*Se64EnvOverrideLog)(void *ctx, const char *line, const char *status);
typedef int (*Se64EnvOverrideSet)(void *ctx, const char *key, const char *value);

static inline int se64_env_decimal(const char *s, uint64_t min, uint64_t max)
{
    uint64_t n = 0;
    if (!s || !*s) return 0;
    for (; *s; ++s) {
        unsigned d;
        if (*s < '0' || *s > '9') return 0;
        d = (unsigned)(*s - '0');
        if (n > (UINT64_MAX - d) / 10) return 0;
        n = n * 10 + d;
    }
    return n >= min && n <= max;
}

static inline int se64_env_wxh(const char *s, uint64_t min_w, uint64_t max_w, uint64_t min_h, uint64_t max_h)
{
    uint64_t w = 0, h = 0;
    if (!s || *s < '1' || *s > '9') return 0;
    while (*s >= '0' && *s <= '9') {
        w = w * 10 + (uint64_t)(*s++ - '0');
        if (w > max_w) return 0;
    }
    if (*s++ != 'x' || *s < '1' || *s > '9') return 0;
    while (*s >= '0' && *s <= '9') {
        h = h * 10 + (uint64_t)(*s++ - '0');
        if (h > max_h) return 0;
    }
    return !*s && w >= min_w && h >= min_h;
}

/* Strict non-negative decimal float in [0.0, 2.0] for SE64_PRESENT_AHB_FSR_SHARP
 * (AMD FSR1 RCAS stops: 0.0 = max sharpening, 0.2 = default, 2.0 = minimal). */
static inline int se64_env_fsr_sharp(const char *s)
{
    unsigned frac = 0;
    int is_two;
    if (!s || (*s != '0' && *s != '1' && *s != '2')) return 0;
    is_two = (*s == '2');
    ++s;
    if (!*s) return 1;
    if (*s++ != '.' || !*s) return 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || ++frac > 4) return 0;
        if (is_two && *s != '0') return 0;
    }
    return 1;
}

static inline int se64_env_watch_mem(const char *s)
{
    unsigned entries = 0;
    if (!s || !*s) return 0;
    while (*s) {
        uint64_t addr = 0, len = 0;
        unsigned digits = 0;
        int base = 10;
        if (s[0] == '0' && s[1] == 'x') { base = 16; s += 2; }
        while ((base == 10 && *s >= '0' && *s <= '9') ||
               (base == 16 && ((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f') || (*s >= 'A' && *s <= 'F')))) {
            unsigned d = (*s >= '0' && *s <= '9') ? (unsigned)(*s - '0') :
                         (*s >= 'a' && *s <= 'f') ? (unsigned)(*s - 'a' + 10) : (unsigned)(*s - 'A' + 10);
            if (addr > (UINT64_MAX - d) / (unsigned)base) return 0;
            addr = addr * (unsigned)base + d; ++s; ++digits;
        }
        if (!digits || *s++ != ':') return 0;
        digits = 0; base = 10;
        while (*s >= '0' && *s <= '9') {
            unsigned d = (unsigned)(*s++ - '0');
            if (len > (UINT64_MAX - d) / 10) return 0;
            len = len * 10 + d; ++digits;
        }
        if (!digits || !len || len > 4096 || addr > UINT64_MAX - len || ++entries > 16) return 0;
        if (!*s) break;
        if (*s++ != ',' || !*s) return 0;
    }
    return 1;
}

static inline int se64_env_rel_path(const char *s)
{
    size_t n = 0;
    if (!s || !*s || s[0] == '/' || s[0] == '\\') return 0;
    for (const char *p = s; *p; ++p, ++n) {
        unsigned char c = (unsigned char)*p;
        if (n >= 128 || c < 33 || c > 126 || strchr("\\:;\"'*?<>|", c)) return 0;
    }
    for (const char *p = s; *p; ) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (!len || (len == 2 && p[0] == '.' && p[1] == '.')) return 0;
        if (!slash) break;
        if (!slash[1]) return 0;
        p = slash + 1;
    }
    return 1;
}

/* App-owned removable-storage OBB path for SE64_MODS_DIR only:
 * /storage/<UUID>/Android/obb/com.plum.se64/<relpath> (no .., no shell chars). */
static inline int se64_env_sd_obb_mods_path(const char *s)
{
    static const char pfx[] = "/storage/";
    static const char mid[] = "/Android/obb/com.plum.se64/";
    size_t pfx_len = sizeof pfx - 1, mid_len = sizeof mid - 1;
    if (!s || strncmp(s, pfx, pfx_len)) return 0;
    const char *u = s + pfx_len;
    const char *sl = strchr(u, '/');
    if (!sl) return 0;
    size_t ulen = (size_t)(sl - u);
    if (ulen < 4 || ulen > 32) return 0;
    for (size_t i = 0; i < ulen; ++i) {
        unsigned char c = (unsigned char)u[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-')) return 0;
    }
    if (strncmp(sl, mid, mid_len)) return 0;
    return se64_env_rel_path(sl + mid_len);
}

static inline int se64_env_override_valid(const char *key, const char *value)
{
    if (!strcmp(key, "SE64_NATIVE_CPUS")) {
        SeNativeSched64 v; return se_native_sched_parse64(&v, value, NULL) == 0;
    }
    if (!strcmp(key, "SE64_CORE_PLAN")) {
        SeCorePlan64 plan; return se_core_plan_parse64(value, &plan) == 0;
    }
    if (!strcmp(key, "SE64_NATIVE_UCLAMP_MIN")) {
        SeNativeSched64 v; return se_native_sched_parse64(&v, NULL, value) == 0;
    }
    if (!strcmp(key, "SE64_PREFS_PROFILE"))
        return !strcmp(value, "default") || !strcmp(value, "low-1280x800") || !strcmp(value, "low-1600x1000");
    if (!strcmp(key, "SE64_PAPYRUS_BUDGET_MS")) return value[0] != '0' && strlen(value) <= 4 && se64_env_decimal(value, 1, 1000);
    if (!strcmp(key, "SE64_PAPYRUS_POSTLOAD_MS")) return value[0] != '0' && strlen(value) <= 5 && se64_env_decimal(value, 1, 60000);
    if (!strcmp(key, "SE64_SCRIPT_EVENTS")) { SeScriptEvents64 script; return se_script_parse64(&script, value) == 0; }
    if (!strcmp(key, "SE64_SCRIPT_KEYS")) {
        if (!*value) return 1;
        const char *p=value;
        for (;;) { uint64_t at,sc,down;
            if (se_script_number64(&p,&at) || *p++!=':' || se_script_number64(&p,&sc) || sc<1 || sc>=512 ||
                *p++!=':' || se_script_number64(&p,&down) || down>1) return 0;
            if (!*p) return 1;
            if (*p++!=',' || !*p) return 0;
        }
    }
    if (!strcmp(key, "SE64_D3D11_CAPTURE_FRAME")) return se64_env_decimal(value, 1, UINT64_C(1000000000));
    if (!strcmp(key, "SE64_D3D11_CAPTURE_GEOMETRY")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_AUDIO_CALLBACK_MODE")) return !strcmp(value, "thread") || !strcmp(value, "creator");
    if (!strcmp(key, "SE64_MANAGED_IDENTITY")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_HWMEM") || !strcmp(key, "SE64_HWMEM_VERIFY") || !strcmp(key, "SE64_HWMEM_AUDIT")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_CARTPOSE_DIAG")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_ANDROID_AUDIO")) return !strcmp(value, "aaudio") || !strcmp(value, "null");
    if (!strcmp(key, "SE64_DXVK_COMPILER_THREADS")) return se64_env_decimal(value, 1, 8) && strlen(value) == 1;
    if (!strcmp(key, "SE64_VK_DRIVER")) {
        return !strcmp(value, "auto") || !strcmp(value, "turnip")
            || !strcmp(value, "system") || !strcmp(value, "custom");
    }
    if (!strcmp(key, "SE64_VK_DRIVER_DIR")) {
        size_t n = strlen(value);
        return n >= 2 && n < 384 && value[0] == '/' && !strstr(value, "..");
    }
    if (!strcmp(key, "SE64_VK_DRIVER_LIB")) {
        size_t n = strlen(value);
        return n >= 4 && n < 128 && !strchr(value, '/') && !strstr(value, "..");
    }
    if (!strcmp(key, "SE64_VK_DRIVER_NAME")) {
        size_t n = strlen(value);
        return n >= 1 && n < 128 && !strchr(value, '\n') && !strchr(value, '\r');
    }
    if (!strcmp(key, "DXVK_STATE_CACHE")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* The existing fast-read gate is presence-based: only admit 1, never a
     * misleading FAST_FILE_READS=0. Page retirement itself accepts 0/1. */
    if (!strcmp(key, "SE64_FAST_FILE_READS")) return !strcmp(value, "1");
    if (!strcmp(key, "SE64_D3D11_MMAP_UPLOADS")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_FILE_FAST_DROP_PAGES")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_TIME_SCALE")) return se64_env_decimal(value, 1, UINT64_C(1000000000));
    /* Portable per-thread turn accounting is already in the driver. Native
     * PC sampling mode2 is HOST x86-only and is deliberately not exposed. */
    if (!strcmp(key, "SE64_TURN_PROFILE")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* Existing native diagnostics: per-guest/native turn phases are written
     * to the run's contention.jsonl; audio period/guest-step accounting is
     * bounded on stderr. Neither enables a scheduler or audio policy. */
    if (!strcmp(key, "SE64_CONTENTION") || !strcmp(key, "SE64_AUDIO_PACING_DIAG") ||
        !strcmp(key, "SE64_BODY_DIAGNOSTIC") || !strcmp(key, "SE64_DISPATCH_TRACE"))
        return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_WATCH_S")) return se64_env_decimal(value, 0, 86400);
    /* Live control-file poller (docs/SE64-LIVECTL.md): only the opt-in arm is
     * user-settable; se64_main.c derives the poll targets (app-private primary
     * SE64_LIVECTL_FILE plus run-dir SE64_LIVECTL_FILE_ALT), both forced after
     * overrides so they are never se64.env-settable. */
    if (!strcmp(key, "SE64_LIVECTL")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* dispatch-path switches (docs/SE64-DISPATCH-PATH.md): exactly 0|1 like the
     * runtime gates parse them (dispatch_fast64.h / stopdump_driver64.c).
     * SE64_STOPDUMP (0|1, default 1 = stop-dump diagnostics on): 0 closes the
     * stop ring/signature capture and the per-stop jsonl dumps; a stop still
     * prints its unconditional se64_fatalstop + child_frontier lines. 0 is the
     * play profile: the direct-call gate binds and the dispatch diet applies
     * (child_stop_before64/child_stop_result64 early-out). */
    if (!strcmp(key, "SE64_DISPATCH_FAST") || !strcmp(key, "SE64_STOP_ARGS") ||
        !strcmp(key, "SE64_STOPDUMP") ||
        !strcmp(key, "SE64_FAST_THUNKS"))  /* fast_thunks64.h: 0|1, unset = unchanged path */
        return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_QUIET_XAUDIO") || !strcmp(key, "SE64_BLOCK_OBSERVER_GUARD")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* Quiet driver log family (drvlog64.h): hot per-call stderr prints become
     * first-occurrence/every-2^k/error-gated and stderr gets one 64 KiB
     * buffer flushed at most once per second + on every stop/fatal/exit. */
    if (!strcmp(key, "SE64_QUIET_LOG")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_SYNC_TRACE") || !strcmp(key, "SE64_PRESENT_VSYNC") ||
        !strcmp(key, "SE64_CS_RETAIN_TURN")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* Opt-in Present pacing floor (docs PRESENT-PACING-GLUE.md): a Present must not
     * return earlier than N ms after the previous Present returned. Pure wall-clock
     * scheduling change: unset = off, 1..100000 ms, everything else is rejected. */
    if (!strcmp(key, "SE64_PRESENT_MIN_INTERVAL_MS")) return se64_env_decimal(value, 1, 100000);
    /* Opt-in perf sampler (perfstats64.h): SE64_PERF_S starts the racy counter
     * dump (seconds 0..86400, unset/0 = off), SE64_PERF_TIMING=1 additionally
     * measures native wall time per outermost dispatch (needs SE64_PERF_S). */
    if (!strcmp(key, "SE64_PERF_S")) return se64_env_decimal(value, 0, 86400);
    if (!strcmp(key, "SE64_PERF_TIMING")) return !strcmp(value, "1");
    /* Opt-in lane/sync options (docs/SE64-LANE-SYNC.md); the driver reads exactly "1" and
     * everything else is off. SE64_LANE_IMPORTS only has an effect with the all-v2 parallel
     * route active (SE64_PARALLEL_THREADS=all-v2 ...); SE64_LANE_V3 and SE64_LANE_D3D11 additionally need SE64_LANE_IMPORTS=1. */
    if (!strcmp(key, "SE64_SYNC_WAKE_ONE") || !strcmp(key, "SE64_LANE_IMPORTS") ||
        !strcmp(key, "SE64_SLEEP0_BACKOFF") || !strcmp(key, "SE64_LANE_STATS") ||
        !strcmp(key, "SE64_STT_BACKOFF") || !strcmp(key, "SE64_TURN_PREEMPT_FIRST") ||
        !strcmp(key, "SE64_LANE_V3") || !strcmp(key, "SE64_LANE_D3D11")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_WATCH_MEM")) return se64_env_watch_mem(value);
    if (!strcmp(key, "SE64_TURN_PRIORITY"))
        return (!strcmp(value, "-2") || !strcmp(value, "-1") || !strcmp(value, "0") ||
                !strcmp(value, "1") || !strcmp(value, "2"));
    if (!strcmp(key, "SE64_TURN_POLICY")) return !strcmp(value, "fifo") || !strcmp(value, "main-v1") || !strcmp(value, "main-v1-ab") || !strcmp(value, "main-first");
    if (!strcmp(key, "SE64_TURN_QUANTUM")) return se64_env_decimal(value, 1024, UINT64_C(1073741824));
    /* main-first slice budgets (SE64_TURN_POLICY=main-first only): scheduling
     * length only, same 1024..2^30 range as the ordinary quantum. */
    if (!strcmp(key, "SE64_TURN_WORKER_QUANTUM") || !strcmp(key, "SE64_TURN_MAINWAIT_QUANTUM"))
        return se64_env_decimal(value, 1024, UINT64_C(1073741824));
    if (!strcmp(key, "SE64_PARALLEL_THREADS"))
        return !strcmp(value, "workers") || !strcmp(value, "jobs") || !strcmp(value, "workers+jobs") || !strcmp(value,"all-v2");
    if (!strcmp(key, "SE64_PARALLEL_IMPORTS")) return !strcmp(value, "bil-v1") || !strcmp(value,"bil-v2");
    if (!strcmp(key, "SE64_PARALLEL_DISPATCH")) return !strcmp(value,"guest-v1");
    if (!strcmp(key, "SE64_PARALLEL_EPOCH")) return !strcmp(value, "quiescent-v1") || !strcmp(value,"quiescent-v2");
    if (!strcmp(key, "SE64_SPINWAIT_YIELD")) return !strcmp(value, "pause-v1");
    if (!strcmp(key, "SE64_PRESENT_AHB")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* audiostutter1 mixer/AAudio tunables, all default OFF. */
    if (!strcmp(key, "SE64_AUDIO_TARGET_QUANTA")) return se64_env_decimal(value, 2, 16) && strlen(value) <= 2;
    if (!strcmp(key, "SE64_AAUDIO_BUFFER_BURSTS")) return !strcmp(value, "max") || (se64_env_decimal(value, 1, 64) && strlen(value) <= 2);
    if (!strcmp(key, "SE64_AUDIO_REFILL") || !strcmp(key, "SE64_AUDIO_STATS")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_AUDIO_PRIO")) {
        if (!strncmp(value, "fifo:", 5)) return se64_env_decimal(value + 5, 1, 99) && strlen(value + 5) <= 2;
        if (!strncmp(value, "nice:-", 6)) return se64_env_decimal(value + 6, 1, 20) && strlen(value + 6) <= 2;
        if (!strncmp(value, "nice:", 5)) return se64_env_decimal(value + 5, 0, 19) && strlen(value + 5) <= 2;
        return 0;
    }
    /* pace120: display refresh vote for the AHB layer (Hz), turn-free present grid cap (fps), owned DXVK
     * config extras. All default OFF (unset = byte-identical behaviour and DXVK config). */
    if (!strcmp(key, "SE64_DISPLAY_HZ")) return se64_env_decimal(value, 30, 240) && value[0] != '0';
    if (!strcmp(key, "SE64_PRESENT_FPS_CAP")) return se64_env_decimal(value, 1, 240) && value[0] != '0';
    if (!strcmp(key, "SE64_DXVK_MAX_FRAME_LATENCY")) return se64_env_decimal(value, 1, 3) && strlen(value) == 1;
    if (!strcmp(key, "SE64_DXVK_RELAXED_BARRIERS")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_DXVK_CACHED_DYN")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_DXVK_FLUSH_US")) return value[0] != '0' && strlen(value) <= 5 && se64_env_decimal(value, 1000, 32000);
    if (!strcmp(key, "SE64_PRESENT_AHB_PREROT")) return !strcmp(value, "0") || !strcmp(value, "1") || !strcmp(value, "90") || !strcmp(value, "270");
    if (!strcmp(key, "SE64_PRESENT_AHB_STRETCH")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_PRESENT_AHB_ASYNC_FENCE")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* fsr1: opt-in AMD FSR 1.0 (EASU+RCAS) + output AHB size + guest render resolution. All default OFF. */
    if (!strcmp(key, "SE64_PRESENT_AHB_FSR")) return !strcmp(value, "0") || !strcmp(value, "1") || !strcmp(value, "2");
    if (!strcmp(key, "SE64_PRESENT_AHB_FSR_SHARP")) return se64_env_fsr_sharp(value);
    if (!strcmp(key, "SE64_PRESENT_AHB_OUT_SIZE")) return se64_env_wxh(value, 320, 16384, 200, 16384);
    if (!strcmp(key, "SE64_RENDER_RES")) return se64_env_wxh(value, 320, 3840, 200, 2160);
    /* Opt-in Data mods overlay (mods_overlay64.h): relative run-dir paths, or for SE64_MODS_DIR
     * also the app-owned removable-SD OBB directory (/storage/<UUID>/Android/obb/com.plum.se64/<rel>). */
    if (!strcmp(key, "SE64_MODS_DIR")) return se64_env_rel_path(value) || se64_env_sd_obb_mods_path(value);
    if (!strcmp(key, "SE64_MODS_PLUGINS")) return se64_env_rel_path(value);
    /* qolfix: limsleep is default ON (byte-verified); SE64_LIMSLEEP=0 opts out cleanly. */
    if (!strcmp(key, "SE64_LIMSLEEP")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* audiodiet: opt-in null-mixer, reverb bypass, mixer-only CPU affinity, and portable null output. All default OFF. */
    if (!strcmp(key, "SE64_AUDIO_NULL_MIXER") || !strcmp(key, "SE64_REVERB_BYPASS"))
        return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_AUDIO_CPUS")) {
        SeNativeMask64 mask; return se_native_cpuset_parse64(value, &mask) == 0;
    }
    if (!strcmp(key, "SE64_AUDIO_OUTPUT")) return !strcmp(value, "null");
    /* engfixes: opt-in provably-exact native hot-function kernels (0|1, default OFF). */
    if (!strcmp(key, "SE64_ENGFIXES")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* mnfix: exact native kernels for d3dx9_42 + world 3x4 upload (0=off, 1=ordered, 2=fenced). */
    if (!strcmp(key, "SE64_MNFIX")) return value[0] >= '0' && value[0] <= '2' && value[1] == '\0';
    /* brlock: asymmetric owner-thread Dekker fast lock for bridge_lock (default ON; 1 disables). */
    if (!strcmp(key, "SE64_BRLOCK_OFF")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* syncfast: lock-free atomic + Linux futex fast path for SeSemaphore & SeEvent (default ON; 0 disables). */
    if (!strcmp(key, "SE64_SYNC_FAST")) return !strcmp(value, "0") || !strcmp(value, "1");
    if (!strcmp(key, "SE64_SYNC_FAST_SPIN_US")) return strlen(value) <= 3 && (value[0] != '0' || !value[1]) && se64_env_decimal(value, 0, 500);
    /* routefast: hot NT -> D3D11 bridge call-out & route wrapper diet (default ON; 0 disables). */
    if (!strcmp(key, "SE64_ROUTE_FAST")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* jobspin: opt-in adaptive backoff for NT turn-free Sleep(0)/SwitchToThread spin storms (0=off default, 1..1000 us). */
    if (!strcmp(key, "SE64_JOB_BACKOFF_US")) return strlen(value) <= 4 && (value[0] != '0' || !value[1]) && se64_env_decimal(value, 0, 1000);
    /* bootload / bootload2: opt-in O(1) D3D11 adopt/slot registry, background NT dlopen preload,
     * pre-bundle NT band reservation, and watermarked mmap ReadFile (0|1, default OFF). */
    if (!strcmp(key, "SE64_D3D11_FAST_ADOPT") || !strcmp(key, "SE64_NT_PRELOAD") ||
        !strcmp(key, "SE64_EARLY_BANDS_FIRST") || !strcmp(key, "SE64_FAST_READFILE"))
        return !strcmp(value, "0") || !strcmp(value, "1");
    /* SE64_PHYSICAL_PAD=0 ignores physical game controllers (stuck/held stick); 1 or unset = normal. */
    if (!strcmp(key, "SE64_PHYSICAL_PAD")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* ntlib A/B: SE64_NT_LIB selects which packaged NT library the driver dlopens. Basename only
     * (dlopen resolves it in the APK nativeLibraryDir): "libse64native" + [a-z0-9_]{0,24} + ".so". */
    if (!strcmp(key, "SE64_NT_LIB")) {
        size_t n = strlen(value), i;
        if (n < 16 || n > 40 || strncmp(value, "libse64native", 13) || strcmp(value + n - 3, ".so")) return 0;
        for (i = 13; i < n - 3; ++i)
            if (!((value[i] >= 'a' && value[i] <= 'z') || (value[i] >= '0' && value[i] <= '9') || value[i] == '_')) return 0;
        return 1;
    }
    /* ctdfixes: SSE Engine Fixes stability/gameplay fixes (se64_ctdfixes64.h):
     * 0 = all OFF (vanilla), unset = strictly-safer SaveGameMaxSize 128 MiB ON, 1 = all 6 fixes ON. */
    if (!strcmp(key, "SE64_CTDFIXES")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* coop: opt-in active in-world puppet / mirrored-NPC / BG3 listener controller (0|1). */
    if (!strcmp(key, "SE64_COOP_ACTIVE_ACTORS")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* skse: native SE64-SKSE64 Papyrus + Scaleform + Storage/Json/Console/Mfg/FuzRoDoh bridge (0|1). */
    if (!strcmp(key, "SE64_SKSE")) return !strcmp(value, "0") || !strcmp(value, "1");
    /* nt85: Cinematic Color Grading (0=Off, 1=Natural, 2=Cinematic, 3=Vivid), ADPF, Thermal Step-Down, Affinity, VFS Neg-Cache. */
    if (!strcmp(key, "SE64_COLOR_GRADE")) return value[0] >= '0' && value[0] <= '3' && value[1] == '\0';
    if (!strcmp(key, "SE64_THERMAL_STEPDOWN") || !strcmp(key, "SE64_PERF_ADPF") ||
        !strcmp(key, "SE64_PERF_AFFINITY") || !strcmp(key, "SE64_VFS_NEG_CACHE"))
        return !strcmp(value, "0") || !strcmp(value, "1");
    return 0;
}

/* Parse one KEY=VALUE per line. Empty lines and # comments are accepted;
 * whitespace, duplicate keys, unknown keys, overlong lines, and bad values
 * are rejected. At most one value for each whitelisted key is applied. */
static inline unsigned se64_env_override_file(const char *path,
                                              Se64EnvOverrideSet set_value,
                                              Se64EnvOverrideLog log_line,
                                              void *ctx)
{
    static const char *const keys[] = {
        "SE64_NATIVE_CPUS", "SE64_NATIVE_UCLAMP_MIN", "SE64_CORE_PLAN",
        "SE64_PREFS_PROFILE", "SE64_PAPYRUS_BUDGET_MS", "SE64_PAPYRUS_POSTLOAD_MS",
        "SE64_BODY_DIAGNOSTIC", "SE64_DISPATCH_TRACE",
        "SE64_MANAGED_IDENTITY", "SE64_HWMEM", "SE64_HWMEM_VERIFY", "SE64_HWMEM_AUDIT", "SE64_TIME_SCALE", "SE64_TURN_PROFILE", "SE64_CONTENTION", "SE64_AUDIO_PACING_DIAG", "SE64_WATCH_S", "SE64_WATCH_MEM", "SE64_SYNC_TRACE",
        "SE64_TURN_PRIORITY", "SE64_TURN_POLICY", "SE64_PRESENT_VSYNC", "SE64_TURN_QUANTUM", "SE64_PRESENT_MIN_INTERVAL_MS", "SE64_PERF_S", "SE64_PERF_TIMING",
        "SE64_PARALLEL_THREADS", "SE64_PARALLEL_IMPORTS", "SE64_PARALLEL_EPOCH", "SE64_PARALLEL_DISPATCH", "SE64_SPINWAIT_YIELD", "SE64_ANDROID_AUDIO", "SE64_AUDIO_CALLBACK_MODE", "SE64_SCRIPT_EVENTS", "SE64_SCRIPT_KEYS",
        "SE64_DXVK_COMPILER_THREADS", "DXVK_STATE_CACHE", "SE64_BLOCK_OBSERVER_GUARD", "SE64_QUIET_XAUDIO", "SE64_QUIET_LOG",
        "SE64_FAST_FILE_READS", "SE64_FILE_FAST_DROP_PAGES", "SE64_CS_RETAIN_TURN", "SE64_D3D11_MMAP_UPLOADS", "SE64_CARTPOSE_DIAG",
        "SE64_D3D11_CAPTURE_FRAME", "SE64_D3D11_CAPTURE_GEOMETRY",
        "SE64_SYNC_WAKE_ONE", "SE64_LANE_IMPORTS", "SE64_SLEEP0_BACKOFF", "SE64_LANE_STATS",
        "SE64_STT_BACKOFF", "SE64_TURN_PREEMPT_FIRST", "SE64_DISPATCH_FAST", "SE64_STOP_ARGS", "SE64_STOPDUMP", "SE64_FAST_THUNKS",
        "SE64_LANE_V3", "SE64_LANE_D3D11", "SE64_LIVECTL", "SE64_PRESENT_AHB", "SE64_PRESENT_AHB_PREROT", "SE64_PRESENT_AHB_STRETCH", "SE64_PRESENT_AHB_ASYNC_FENCE",
        "SE64_AUDIO_TARGET_QUANTA", "SE64_AAUDIO_BUFFER_BURSTS", "SE64_AUDIO_REFILL", "SE64_AUDIO_STATS", "SE64_AUDIO_PRIO",
        "SE64_DISPLAY_HZ", "SE64_PRESENT_FPS_CAP", "SE64_DXVK_MAX_FRAME_LATENCY", "SE64_DXVK_RELAXED_BARRIERS",
        "SE64_PRESENT_AHB_FSR", "SE64_PRESENT_AHB_FSR_SHARP", "SE64_PRESENT_AHB_OUT_SIZE", "SE64_RENDER_RES",
        "SE64_MODS_DIR", "SE64_MODS_PLUGINS",
        "SE64_LIMSLEEP",
        "SE64_AUDIO_NULL_MIXER", "SE64_REVERB_BYPASS", "SE64_AUDIO_CPUS", "SE64_AUDIO_OUTPUT",
        "SE64_DXVK_CACHED_DYN", "SE64_DXVK_FLUSH_US",
        "SE64_ENGFIXES", "SE64_MNFIX", "SE64_CTDFIXES", "SE64_NT_LIB", "SE64_PHYSICAL_PAD",
        "SE64_BRLOCK_OFF",
        "SE64_SYNC_FAST", "SE64_SYNC_FAST_SPIN_US",
        "SE64_ROUTE_FAST",
        "SE64_JOB_BACKOFF_US",
        "SE64_D3D11_FAST_ADOPT", "SE64_NT_PRELOAD", "SE64_EARLY_BANDS_FIRST", "SE64_FAST_READFILE",
        "SE64_COOP_ACTIVE_ACTORS", "SE64_SKSE",
        "SE64_COLOR_GRADE", "SE64_THERMAL_STEPDOWN", "SE64_PERF_ADPF", "SE64_PERF_AFFINITY", "SE64_VFS_NEG_CACHE"
    };
    unsigned char seen[sizeof keys / sizeof keys[0]] = {0};
    char line[16384];
    unsigned applied = 0;
    FILE *f = fopen(path, "r");
    if (!f) {
        if (log_line) log_line(ctx, path, "unavailable");
        return 0;
    }
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line), i;
        char *eq, *value;
        const char *status = "rejected";
        if (n && line[n - 1] == '\n') line[--n] = 0;
        if (n && line[n - 1] == '\r') line[--n] = 0;
        if (n == sizeof line - 1 && line[n - 1] != '\n') {
            int c; while ((c = fgetc(f)) != '\n' && c != EOF) {}
            if (log_line) log_line(ctx, "<overlong>", "rejected");
            continue;
        }
        if (!n || line[0] == '#') continue;
        eq = strchr(line, '=');
        if (!eq || eq == line || strchr(eq + 1, '=')) {
            if (log_line) log_line(ctx, line, status);
            continue;
        }
        *eq = 0; value = eq + 1;
        for (i = 0; i < sizeof keys / sizeof keys[0]; ++i)
            if (!strcmp(line, keys[i])) break;
        if (i < sizeof keys / sizeof keys[0] && !seen[i] && se64_env_override_valid(line, value)) {
            seen[i] = 1;
            if (set_value && set_value(ctx, line, value) == 0) {
                status = "applied"; ++applied;
            } else status = "setenv-failed";
        }
        if (log_line) {
            *eq = '=';
            log_line(ctx, line, status);
        }
    }
    if (ferror(f) && log_line) log_line(ctx, path, "read-error");
    fclose(f);
    return applied;
}

#endif
