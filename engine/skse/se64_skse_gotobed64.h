/* SE64-SKSE64 Native Go to Bed SE (v2.0.7) Runtime Module
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * - Parses and persists <runDir>/Mods/SKSE/Plugins/gotobed/settings.json.
 * - Implements all 11 exact Papyrus natives from Gotobed.bsa:
 *     gtb_settings: Get/SetSleepKey, Get/SetSleepModKey, Get/SetServeTimeKey,
 *                   Get/SetServeTimeModKey, Write
 *     gtb_diagutil: GetJCApiStatus (returns 1 = OK)
 *     gtb_uiutil:   ShowSleepWaitMenu(Bool a_sleep)
 */
#ifndef SE64_SKSE_GOTOBED64_H
#define SE64_SKSE_GOTOBED64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_GOTOBED_VERSION_CODE = 20007
};

typedef struct Se64GotobedStore64 {
    pthread_mutex_t mu;
    uint8_t         initialized;
    uint8_t         found;
    int32_t         sleep_key;
    int32_t         sleep_mod_key;
    int32_t         serve_time_key;
    int32_t         serve_time_mod_key;
    uint8_t         multi_marker_fix;
    uint8_t         vanilla_sleep_outfit;
    char            run_dir[SE64_SKSE_STOR_MAX_PATH];
    char            settings_path[SE64_SKSE_STOR_MAX_PATH];
} Se64GotobedStore64;

static inline int32_t se64_gtb_find_int_key64(const char *raw, const char *key, int32_t def) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(raw, pat);
    if (!p) return def;
    p = strchr(p + strlen(pat), ':');
    if (!p) return def;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    return (int32_t)strtol(p, NULL, 10);
}

static inline uint8_t se64_gtb_find_bool_key64(const char *raw, const char *key, uint8_t def) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(raw, pat);
    if (!p) return def;
    p = strchr(p + strlen(pat), ':');
    if (!p) return def;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (strncmp(p, "true", 4) == 0) return 1u;
    if (strncmp(p, "false", 5) == 0) return 0u;
    return def;
}

static inline int se64_gotobed_write_unlocked64(const Se64GotobedStore64 *st) {
    if (!st || !st->settings_path[0]) return -1;
    char dir[SE64_SKSE_STOR_MAX_PATH];
    snprintf(dir, sizeof(dir), "%s/Mods/SKSE/Plugins/gotobed", st->run_dir);
    (void)se64_skse_mkdirs64(dir);
    char body[512];
    int n = snprintf(body, sizeof(body),
                     "{\n"
                     "    \"fixes\": {\n"
                     "        \"multipleMarkersReservation\": %s\n"
                     "    },\n"
                     "    \"keys\": {\n"
                     "        \"serveTime\": %d,\n"
                     "        \"serveTimeMod\": %d,\n"
                     "        \"sleep\": %d,\n"
                     "        \"sleepMod\": %d\n"
                     "    },\n"
                     "    \"vanillaSleepOutfit\": %s\n"
                     "}\n",
                     st->multi_marker_fix ? "true" : "false",
                     (int)st->serve_time_key, (int)st->serve_time_mod_key,
                     (int)st->sleep_key, (int)st->sleep_mod_key,
                     st->vanilla_sleep_outfit ? "true" : "false");
    if (n <= 0) return -1;
    return se64_skse_atomic_write64(st->settings_path, body, (size_t)n);
}

static inline int se64_gotobed_init64(Se64GotobedStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->sleep_key = -1;
    st->sleep_mod_key = -1;
    st->serve_time_key = -1;
    st->serve_time_mod_key = -1;
    st->multi_marker_fix = 1u;
    st->vanilla_sleep_outfit = 1u;

    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';
    snprintf(st->settings_path, sizeof(st->settings_path),
             "%s/Mods/SKSE/Plugins/gotobed/settings.json", st->run_dir);

    static const char *const kRoots[2] = { "Data", "Mods" };
    for (int i = 0; i < 2; ++i) {
        char p[1024];
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/gotobed/settings.json", st->run_dir, kRoots[i]);
        char *raw = se64_skse_read_entire_file64(p, 64u * 1024u, NULL);
        if (!raw) {
            snprintf(p, sizeof(p), "%s/%s/skse/plugins/gotobed/settings.json", st->run_dir, kRoots[i]);
            raw = se64_skse_read_entire_file64(p, 64u * 1024u, NULL);
        }
        if (raw) {
            st->found = 1u;
            st->sleep_key = se64_gtb_find_int_key64(raw, "sleep", st->sleep_key);
            st->sleep_mod_key = se64_gtb_find_int_key64(raw, "sleepMod", st->sleep_mod_key);
            st->serve_time_key = se64_gtb_find_int_key64(raw, "serveTime", st->serve_time_key);
            st->serve_time_mod_key = se64_gtb_find_int_key64(raw, "serveTimeMod", st->serve_time_mod_key);
            st->multi_marker_fix = se64_gtb_find_bool_key64(raw, "multipleMarkersReservation", st->multi_marker_fix);
            st->vanilla_sleep_outfit = se64_gtb_find_bool_key64(raw, "vanillaSleepOutfit", st->vanilla_sleep_outfit);
            free(raw);
        }
    }

    st->initialized = 1u;
    if (st->found) {
        fprintf(stderr, "[SE64-SKSE] Go to bed 2.0.7 loaded: sleepKey=%d serveKey=%d multiMarker=%u\n",
                (int)st->sleep_key, (int)st->serve_time_key, (unsigned)st->multi_marker_fix);
    }
    return 0;
}

static inline void se64_gotobed_destroy64(Se64GotobedStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_GOTOBED64_H */
