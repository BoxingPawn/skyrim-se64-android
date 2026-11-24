/* SE64-SKSE64 Native ARM64 Compass Navigation Overhaul (v2.2.0, CompassNavigationOverhaul.dll)
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Parses SKSE/Plugins/CompassNavigationOverhaul.ini, formats metric/imperial distances & height
 * differences, and pushes CNO Scaleform settings onto HUDMenu's GFxMovieView instance.
 */
#ifndef SE64_SKSE_CNO64_H
#define SE64_SKSE_CNO64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include "se64_skse_scaleform64.h"
#include "se64_skse_skee64.h"
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_CNO_VERSION_CODE = 20200
};

typedef struct Se64CnoStore64 {
    pthread_mutex_t mu;
    uint8_t         initialized;
    uint8_t         ini_found;
    uint8_t         use_metric_units;
    uint8_t         show_undiscovered_markers;
    uint8_t         undiscovered_unknown;
    uint8_t         undiscovered_unknown_info;
    uint8_t         show_enemy_markers;
    uint8_t         show_enemy_names;
    uint8_t         show_objective_as_target;
    uint8_t         show_other_objectives_count;
    uint8_t         show_interior_markers;
    uint8_t         show_in_exteriors;
    uint8_t         show_in_interiors;
    uint8_t         hide_in_combat;
    float           angle_show_details;
    float           angle_keep_details;
    float           focus_delay_s;
    float           quest_pos_x;
    float           quest_pos_y;
    float           quest_max_height;
    uint64_t        last_injected_movie;
    uint32_t        hud_inject_count;
    char            run_dir[SE64_SKSE_STOR_MAX_PATH];
} Se64CnoStore64;

static inline void se64_cno_parse_ini_unlocked64(Se64CnoStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, NULL);
    if (!raw) return;
    st->ini_found = 1u;
    char section[64] = {0};
    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *semi = strchr(p, ';'); if (semi) *semi = '\0';
        char *line = se64_skee_trim64(p);
        if (line[0] == '[') {
            size_t ln = strlen(line);
            if (ln >= 2u && line[ln - 1u] == ']') { line[ln - 1u] = '\0'; ++line; }
            snprintf(section, sizeof(section), "%s", se64_skee_trim64(line));
        } else if (line[0]) {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_skee_trim64(line);
                char *v = se64_skee_trim64(eq + 1);
                int b = (se64_skse_strcasecmp64(v, "true") == 0 || strcmp(v, "1") == 0) ? 1 : 0;
                if (se64_skse_strcasecmp64(k, "bUseMetricUnits") == 0) st->use_metric_units = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "bShowUndiscoveredLocationMarkers") == 0) st->show_undiscovered_markers = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "bUndiscoveredMeansUnknownMarkers") == 0) st->undiscovered_unknown = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "bUndiscoveredMeansUnknownInfo") == 0) st->undiscovered_unknown_info = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "bShowEnemyMarkers") == 0) st->show_enemy_markers = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "bShowEnemyNameUnderMarker") == 0) st->show_enemy_names = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "bShowObjectiveAsTarget") == 0) st->show_objective_as_target = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "bShowOtherObjectivesCount") == 0) st->show_other_objectives_count = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "bShowInteriorMarkers") == 0) st->show_interior_markers = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "bShowInExteriors") == 0) st->show_in_exteriors = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "bShowInInteriors") == 0) st->show_in_interiors = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "bHideInCombat") == 0) st->hide_in_combat = (uint8_t)b;
                else if (se64_skse_strcasecmp64(k, "fAngleToShowMarkerDetails") == 0) st->angle_show_details = strtof(v, NULL);
                else if (se64_skse_strcasecmp64(k, "fAngleToKeepMarkerDetailsShown") == 0) st->angle_keep_details = strtof(v, NULL);
                else if (se64_skse_strcasecmp64(k, "fFocusingDelayToShow") == 0) st->focus_delay_s = strtof(v, NULL);
                else if (se64_skse_strcasecmp64(k, "fPositionX") == 0) st->quest_pos_x = strtof(v, NULL);
                else if (se64_skse_strcasecmp64(k, "fPositionY") == 0) st->quest_pos_y = strtof(v, NULL);
                else if (se64_skse_strcasecmp64(k, "fMaxHeight") == 0) st->quest_max_height = strtof(v, NULL);
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline int se64_cno_init64(Se64CnoStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->show_enemy_markers = 1u;
    st->show_enemy_names = 1u;
    st->show_objective_as_target = 1u;
    st->show_other_objectives_count = 1u;
    st->show_interior_markers = 1u;
    st->show_in_exteriors = 1u;
    st->show_in_interiors = 1u;
    st->hide_in_combat = 1u;
    st->angle_show_details = 10.0f;
    st->angle_keep_details = 35.0f;
    st->focus_delay_s = 0.07f;
    st->quest_pos_x = 0.008f;
    st->quest_pos_y = 0.125f;
    st->quest_max_height = 0.675f;

    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    static const char *const kRoots[2] = { "Data", "Mods" };
    for (int i = 0; i < 2; ++i) {
        char p[1024];
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/CompassNavigationOverhaul.ini", st->run_dir, kRoots[i]);
        se64_cno_parse_ini_unlocked64(st, p);
    }
    st->initialized = 1u;
    return 0;
}

static inline void se64_cno_destroy64(Se64CnoStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline void se64_cno_format_distance64(
    const Se64CnoStore64 *st, float game_units, char *out, size_t out_sz
) {
    if (!out || !out_sz) return;
    if (game_units < 0.0f) game_units = 0.0f;
    int metric = (st && st->use_metric_units) ? 1 : 0;
    if (metric) {
        double meters = (double)game_units / 70.0;
        if (meters >= 1000.0) {
            snprintf(out, out_sz, "%.1f km", meters / 1000.0);
        } else {
            snprintf(out, out_sz, "%ld m", lround(meters));
        }
    } else {
        double feet = (double)game_units / 21.336;
        if (feet >= 5280.0) {
            snprintf(out, out_sz, "%.1f mi", feet / 5280.0);
        } else {
            snprintf(out, out_sz, "%ld ft", lround(feet));
        }
    }
}

static inline int se64_cno_inject_hud_movie64(
    Se64CnoStore64 *st, Se64SkseScaleformCtx64 *sf, SeCpu *c, uint64_t movie_va
) {
    if (!st || !st->initialized || !sf || !c || c->error != SE_OK || !movie_va) return -1;
    if (st->last_injected_movie == movie_va) return 0;
    uint64_t movie_vtbl = 0u;
    if (!se64_wh_try_load_u64(c, movie_va, &movie_vtbl) || !movie_vtbl) return -1;
    uint64_t create_obj_fn = 0u, set_var_fn = 0u;
    if (!se64_wh_try_load_u64(c, movie_vtbl + SE64_SKSE_VT_GFX_CREATE_OBJECT, &create_obj_fn) ||
        !se64_wh_try_load_u64(c, movie_vtbl + SE64_SKSE_VT_GFX_SET_VARIABLE, &set_var_fn) ||
        !create_obj_fn || !set_var_fn) {
        return -1;
    }

    uint64_t cno_obj_va = se64_skse_guest_arena_alloc64(sf, c, SE64_SKSE_SIZE_GFXVALUE);
    uint64_t tmp_val_va = se64_skse_guest_arena_alloc64(sf, c, SE64_SKSE_SIZE_GFXVALUE);
    uint64_t g_cno_str  = se64_skse_guest_alloc_str64(sf, c, "_global.CompassNavigationOverhaul");
    if (!cno_obj_va || !tmp_val_va || !g_cno_str) return -1;

    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = create_obj_fn;
    call.arg_count = 3u;
    call.iargs[0]  = movie_va;
    call.iargs[1]  = cno_obj_va;
    call.iargs[2]  = 0u;
    if (se64_coop_guest_call64(c, &call, NULL) != SE64_WH_OK) return -1;

    (void)se64_skse_gfx_write_bool64(c, tmp_val_va, st->use_metric_units ? 1 : 0);
    (void)se64_skse_gfx_set_member64(sf, c, cno_obj_va, "useMetricUnits", tmp_val_va);
    (void)se64_skse_gfx_write_bool64(c, tmp_val_va, st->show_objective_as_target ? 1 : 0);
    (void)se64_skse_gfx_set_member64(sf, c, cno_obj_va, "showObjectiveAsTarget", tmp_val_va);
    (void)se64_skse_gfx_write_number64(c, tmp_val_va, (double)st->angle_show_details);
    (void)se64_skse_gfx_set_member64(sf, c, cno_obj_va, "angleToShowMarkerDetails", tmp_val_va);

    memset(&call, 0, sizeof(call));
    call.va        = set_var_fn;
    call.arg_count = 4u;
    call.iargs[0]  = movie_va;
    call.iargs[1]  = g_cno_str;
    call.iargs[2]  = cno_obj_va;
    call.iargs[3]  = 0u;
    int rc = se64_coop_guest_call64(c, &call, NULL);
    se64_skse_gfx_release_val64(c, cno_obj_va);
    if (rc == SE64_WH_OK) {
        st->last_injected_movie = movie_va;
        st->hud_inject_count++;
        return 0;
    }
    return -1;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_CNO64_H */
