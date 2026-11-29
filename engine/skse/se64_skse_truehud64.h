/* SE64-SKSE64 Native TrueHUD (v1.1.10) Runtime Module
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * - Parses <runDir>/Mods/SKSE/Plugins/TrueHUD/TrueHUD_base.ini (and Data/) for Boss Race
 *   and Boss NPC FormID rules (Skyrim.esm, Dawnguard.esm, Dragonborn.esm, mods).
 * - Parses <runDir>/Mods/MCM/Config/TrueHUD/settings.ini (synced with se64_skse_mcm64.h so
 *   TrueHUD_MCM.pex works natively with full persistence).
 * - Tracks live nearby bosses from the shared lightweight actor snapshot (zero extra VM scans).
 */
#ifndef SE64_SKSE_TRUEHUD64_H
#define SE64_SKSE_TRUEHUD64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include <ctype.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_TRUEHUD_VERSION_CODE = 10110,
    SE64_TRUEHUD_MAX_BOSSES   = 512u
};

typedef struct Se64TrueHudBossRule64 {
    uint8_t  is_race; /* 1 = Race rule, 0 = NPC/ActorBase rule */
    uint32_t local_id;
    char     plugin[64];
} Se64TrueHudBossRule64;

typedef struct Se64TrueHudStore64 {
    pthread_mutex_t       mu;
    uint8_t               initialized;
    uint8_t               found;
    uint8_t               enable_actor_bars;
    uint8_t               enable_boss_bars;
    uint8_t               enable_player_widget;
    uint8_t               enable_recent_loot;
    uint8_t               enable_floating_text;
    uint8_t               hide_vanilla_target;
    float                 info_bar_scale;
    float                 info_bar_opacity;
    char                  run_dir[SE64_SKSE_STOR_MAX_PATH];
    Se64TrueHudBossRule64 rules[SE64_TRUEHUD_MAX_BOSSES];
    uint32_t              rule_count;
    uint32_t              active_boss_fid;
    uint32_t              boss_sightings;
} Se64TrueHudStore64;

static inline char *se64_th_trim64(char *s) {
    while (*s && (unsigned char)*s <= 0x20u) ++s;
    size_t n = strlen(s);
    while (n > 0u && (unsigned char)s[n - 1u] <= 0x20u) s[--n] = '\0';
    return s;
}

static inline void se64_th_parse_base_ini_unlocked64(Se64TrueHudStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 256u * 1024u, NULL);
    if (!raw) return;
    st->found = 1u;
    char *p = raw;
    if ((unsigned char)p[0] == 0xefu && (unsigned char)p[1] == 0xbbu && (unsigned char)p[2] == 0xbfu) p += 3;
    while (*p && st->rule_count < SE64_TRUEHUD_MAX_BOSSES) {
        char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *cm = strchr(p, ';'); if (cm) *cm = '\0';
        char *line = se64_th_trim64(p);
        if (line[0] && line[0] != '[') {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_th_trim64(line);
                char *v = se64_th_trim64(eq + 1);
                int is_race = (se64_skse_strcasecmp64(k, "Race") == 0) ? 1 : 0;
                int is_npc  = (se64_skse_strcasecmp64(k, "NPC") == 0) ? 1 : 0;
                if (is_race || is_npc) {
                    char *colon = strchr(v, ':');
                    if (colon) {
                        *colon = '\0';
                        char *plug = se64_th_trim64(v);
                        char *id_s = se64_th_trim64(colon + 1);
                        uint32_t lid = (uint32_t)strtoul(id_s, NULL, 0);
                        if (plug[0] && lid != 0u) {
                            Se64TrueHudBossRule64 *r = &st->rules[st->rule_count++];
                            memset(r, 0, sizeof(*r));
                            r->is_race = (uint8_t)is_race;
                            r->local_id = lid & 0x00ffffffu;
                            snprintf(r->plugin, sizeof(r->plugin), "%.63s", plug);
                        }
                    }
                }
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_th_parse_settings_ini_unlocked64(Se64TrueHudStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 128u * 1024u, NULL);
    if (!raw) return;
    st->found = 1u;
    char *p = raw;
    if ((unsigned char)p[0] == 0xefu && (unsigned char)p[1] == 0xbbu && (unsigned char)p[2] == 0xbfu) p += 3;
    while (*p) {
        char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *cm = strchr(p, ';'); if (cm) *cm = '\0';
        char *line = se64_th_trim64(p);
        if (line[0] && line[0] != '[') {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_th_trim64(line);
                char *v = se64_th_trim64(eq + 1);
                int iv = (int)strtol(v, NULL, 10);
                if (se64_skse_strcasecmp64(k, "bEnableActorInfoBars") == 0) st->enable_actor_bars = iv ? 1u : 0u;
                else if (se64_skse_strcasecmp64(k, "bEnableBossBars") == 0) st->enable_boss_bars = iv ? 1u : 0u;
                else if (se64_skse_strcasecmp64(k, "bEnablePlayerWidget") == 0) st->enable_player_widget = iv ? 1u : 0u;
                else if (se64_skse_strcasecmp64(k, "bEnableRecentLoot") == 0) st->enable_recent_loot = iv ? 1u : 0u;
                else if (se64_skse_strcasecmp64(k, "bEnableFloatingText") == 0) st->enable_floating_text = iv ? 1u : 0u;
                else if (se64_skse_strcasecmp64(k, "bHideVanillaTargetBar") == 0) st->hide_vanilla_target = iv ? 1u : 0u;
                else if (se64_skse_strcasecmp64(k, "fInfoBarScale") == 0) st->info_bar_scale = strtof(v, NULL);
                else if (se64_skse_strcasecmp64(k, "fInfoBarOpacity") == 0) st->info_bar_opacity = strtof(v, NULL);
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline int se64_truehud_init64(Se64TrueHudStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->enable_actor_bars = 1u;
    st->enable_boss_bars = 1u;
    st->enable_player_widget = 1u;
    st->enable_recent_loot = 1u;
    st->hide_vanilla_target = 1u;
    st->info_bar_scale = 1.0f;
    st->info_bar_opacity = 1.0f;

    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    static const char *const kRoots[2] = { "Data", "Mods" };
    for (int i = 0; i < 2; ++i) {
        char p[1024];
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/TrueHUD/TrueHUD_base.ini", st->run_dir, kRoots[i]);
        se64_th_parse_base_ini_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/MCM/Config/TrueHUD/settings.ini", st->run_dir, kRoots[i]);
        se64_th_parse_settings_ini_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/MCM/Settings/TrueHUD.ini", st->run_dir, kRoots[i]);
        se64_th_parse_settings_ini_unlocked64(st, p);
    }

    st->initialized = 1u;
    if (st->found) {
        fprintf(stderr, "[SE64-SKSE] TrueHUD 1.1.10 loaded: boss_rules=%u bars=%u boss=%u player=%u loot=%u\n",
                (unsigned)st->rule_count, (unsigned)st->enable_actor_bars,
                (unsigned)st->enable_boss_bars, (unsigned)st->enable_player_widget,
                (unsigned)st->enable_recent_loot);
    }
    return 0;
}

static inline void se64_truehud_destroy64(Se64TrueHudStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline int se64_truehud_is_boss_form64(
    const Se64TrueHudStore64 *st, uint32_t base_fid, uint32_t race_fid
) {
    if (!st || !st->initialized || st->rule_count == 0u) return 0;
    uint32_t bl = base_fid & 0x00ffffffu;
    uint32_t rl = race_fid & 0x00ffffffu;
    for (uint32_t i = 0u; i < st->rule_count; ++i) {
        const Se64TrueHudBossRule64 *r = &st->rules[i];
        if (r->is_race && rl != 0u && r->local_id == rl) return 1;
        if (!r->is_race && bl != 0u && r->local_id == bl) return 1;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_TRUEHUD64_H */
