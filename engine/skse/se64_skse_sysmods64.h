/* SE64-SKSE64 Native ARM64 System Mods Store
 * (Engine Fixes 7.0.21, Skyrim Priority SE AE 3.4.0, Media Keys Fix 1.0.2, CrashLogger 1.27.0)
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * - Parses EngineFixes.toml (strips BOM, sets RLIMIT_NOFILE for bMaxStdIO, optionally coordinates
 *   se64_ctdfixes_set64(2) when EngineFixes is installed & SE64_CTDFIXES != "0", cleans orphan cosaves).
 * - Parses PriorityMod.toml and applies best-effort POSIX nice level via setpriority().
 * - Parses MediaKeysFix.ini (strips UTF-8 BOM EF BB BF).
 * - Writes structured SKSE-style crash diagnostics under <runDir>/logs/crash-se64-<ts>.log.
 */
#ifndef SE64_SKSE_SYSMODS64_H
#define SE64_SKSE_SYSMODS64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include "se64_skse_skee64.h"
#include <dirent.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_ENGINEFIXES_VERSION_CODE = 70021,
    SE64_PRIORITY_VERSION_CODE    = 30400,
    SE64_MEDIAKEYS_VERSION_CODE   = 10002,
    SE64_CRASHLOG_VERSION_CODE    = 12700,
    SE64_ACTORLIMIT_VERSION_CODE  = 900,
    SE64_SCRAMBLED_VERSION_CODE   = 2100,
    SE64_HIPGUARD_VERSION_CODE    = 712,
    SE64_SRD_VERSION_CODE         = 10504,
    SE64_AMR_VERSION_CODE         = 10503
};

typedef struct Se64SysModsStore64 {
    pthread_mutex_t mu;
    uint8_t         initialized;
    char            run_dir[SE64_SKSE_STOR_MAX_PATH];

    /* EngineFixes.toml */
    uint8_t         ef_found;
    uint8_t         ef_verbose_log;
    uint8_t         ef_clean_cosaves;
    uint8_t         ef_double_perk;
    uint8_t         ef_cell_init;
    uint8_t         ef_anim_signed;
    uint8_t         ef_vert_look;
    uint8_t         ef_max_stdio;
    uint8_t         ef_waterflow_anim;
    uint8_t         ef_enable_achievements;
    uint8_t         ef_ref_handle_warn;
    uint8_t         ef_all_fixes_on;
    int32_t         ef_save_max_mb;
    float           ef_waterflow_speed;
    float           ef_sleep_wait_mod;
    uint32_t        ef_nofile_applied;

    /* PriorityMod.toml */
    uint8_t         prio_found;
    uint8_t         prio_enabled;
    int32_t         prio_level;       /* 0..5, default 4 (High) */
    uint8_t         prio_dyn_enabled;
    int32_t         prio_dyn_idle;
    int32_t         prio_last_nice;

    /* MediaKeysFix.ini */
    uint8_t         mk_found;
    uint8_t         mk_disable_win_key;
    uint8_t         mk_disable_dead_keys;
    uint8_t         mk_bg_access;

    /* ActorLimitFix.json */
    uint8_t         alf_found;
    uint8_t         alf_replace_static;
    int32_t         alf_morph_limit;
    int32_t         alf_mover_limit;

    /* ScrambledBugs.json */
    uint8_t         sb_found;
    uint8_t         sb_activate_furniture;
    uint8_t         sb_impact_crash;
    uint8_t         sb_quick_shot;
    float           sb_quick_shot_speed;
    uint32_t        sb_fixes_enabled;

    /* HipGuard.ini */
    uint8_t         hg_found;
    uint8_t         hg_enabled;
    int32_t         hg_mod_key;
    int32_t         hg_toggle_key;

    /* AnimationMotionRevolution.ini & SoundRecordDistributor */
    uint8_t         amr_found;
    int32_t         amr_log_level;
    uint8_t         srd_found;
    uint32_t        srd_rule_files;

    /* CrashLogger diagnostics */
    uint32_t        crash_logs_written;
    uint32_t        cosaves_cleaned;
    char            last_crash_path[512];
} Se64SysModsStore64;

static inline char *se64_sysmods_strip_bom_and_trim64(char *s) {
    if (!s) return s;
    unsigned char *u = (unsigned char *)s;
    if (u[0] == 0xefu && u[1] == 0xbbu && u[2] == 0xbfu) s += 3;
    return se64_skee_trim64(s);
}

static inline int se64_sysmods_parse_bool64(const char *v) {
    if (!v || !v[0]) return 0;
    return (se64_skse_strcasecmp64(v, "true") == 0 || strcmp(v, "1") == 0 ||
            se64_skse_strcasecmp64(v, "yes") == 0 || se64_skse_strcasecmp64(v, "on") == 0) ? 1 : 0;
}

static inline void se64_sysmods_parse_ef_toml_unlocked64(Se64SysModsStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 512u * 1024u, NULL);
    if (!raw) return;
    st->ef_found = 1u;
    char section[64] = {0};
    char *p = raw;
    if ((unsigned char)p[0] == 0xefu && (unsigned char)p[1] == 0xbbu && (unsigned char)p[2] == 0xbfu) {
        p += 3;
    }
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *hash = strchr(p, '#'); if (hash) *hash = '\0';
        char *line = se64_skee_trim64(p);
        if (line[0] == '[') {
            size_t ln = strlen(line);
            if (ln >= 2u && line[ln - 1u] == ']') { line[ln - 1u] = '\0'; ++line; }
            snprintf(section, sizeof(section), "%.63s", se64_skee_trim64(line));
        } else if (line[0]) {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_skee_trim64(line);
                char *v = se64_skee_trim64(eq + 1);
                int bv = se64_sysmods_parse_bool64(v);
                if (se64_skse_strcasecmp64(section, "General") == 0) {
                    if (se64_skse_strcasecmp64(k, "bVerboseLogging") == 0) st->ef_verbose_log = (uint8_t)bv;
                    else if (se64_skse_strcasecmp64(k, "bCleanSKSECoSaves") == 0) st->ef_clean_cosaves = (uint8_t)bv;
                } else if (se64_skse_strcasecmp64(section, "Fixes") == 0) {
                    if (se64_skse_strcasecmp64(k, "bDoublePerkApply") == 0) st->ef_double_perk = (uint8_t)bv;
                    else if (se64_skse_strcasecmp64(k, "bCellInit") == 0) st->ef_cell_init = (uint8_t)bv;
                    else if (se64_skse_strcasecmp64(k, "bAnimationLoadSignedCrash") == 0) st->ef_anim_signed = (uint8_t)bv;
                    else if (se64_skse_strcasecmp64(k, "bVerticalLookSensitivity") == 0) st->ef_vert_look = (uint8_t)bv;
                } else if (se64_skse_strcasecmp64(section, "Patches") == 0) {
                    if (se64_skse_strcasecmp64(k, "iSaveGameMaxSize") == 0) st->ef_save_max_mb = (int32_t)strtol(v, NULL, 10);
                    else if (se64_skse_strcasecmp64(k, "bMaxStdIO") == 0) st->ef_max_stdio = (uint8_t)bv;
                    else if (se64_skse_strcasecmp64(k, "bEnableAchievementsWithMods") == 0) st->ef_enable_achievements = (uint8_t)bv;
                    else if (se64_skse_strcasecmp64(k, "bWaterflowAnimation") == 0) st->ef_waterflow_anim = (uint8_t)bv;
                    else if (se64_skse_strcasecmp64(k, "fWaterflowSpeed") == 0) st->ef_waterflow_speed = strtof(v, NULL);
                    else if (se64_skse_strcasecmp64(k, "fSleepWaitTimeModifier") == 0) st->ef_sleep_wait_mod = strtof(v, NULL);
                } else if (se64_skse_strcasecmp64(section, "Warnings") == 0) {
                    if (se64_skse_strcasecmp64(k, "bRefHandleLimit") == 0) st->ef_ref_handle_warn = (uint8_t)bv;
                }
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_sysmods_parse_prio_toml_unlocked64(Se64SysModsStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 128u * 1024u, NULL);
    if (!raw) return;
    st->prio_found = 1u;
    char section[64] = {0};
    char *p = raw;
    if ((unsigned char)p[0] == 0xefu && (unsigned char)p[1] == 0xbbu && (unsigned char)p[2] == 0xbfu) {
        p += 3;
    }
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *hash = strchr(p, '#'); if (hash) *hash = '\0';
        char *line = se64_skee_trim64(p);
        if (line[0] == '[') {
            size_t ln = strlen(line);
            if (ln >= 2u && line[ln - 1u] == ']') { line[ln - 1u] = '\0'; ++line; }
            snprintf(section, sizeof(section), "%.63s", se64_skee_trim64(line));
        } else if (line[0]) {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_skee_trim64(line);
                char *v = se64_skee_trim64(eq + 1);
                if (se64_skse_strcasecmp64(section, "PriorityMod") == 0) {
                    if (se64_skse_strcasecmp64(k, "enabled") == 0) st->prio_enabled = (uint8_t)se64_sysmods_parse_bool64(v);
                    else if (se64_skse_strcasecmp64(k, "priority") == 0) st->prio_level = (int32_t)strtol(v, NULL, 10);
                } else if (se64_skse_strcasecmp64(section, "DynamicPriority") == 0) {
                    if (se64_skse_strcasecmp64(k, "enabled") == 0) st->prio_dyn_enabled = (uint8_t)se64_sysmods_parse_bool64(v);
                    else if (se64_skse_strcasecmp64(k, "idle_priority") == 0) st->prio_dyn_idle = (int32_t)strtol(v, NULL, 10);
                }
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_sysmods_parse_mk_ini_unlocked64(Se64SysModsStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 64u * 1024u, NULL);
    if (!raw) return;
    st->mk_found = 1u;
    char *p = raw;
    if ((unsigned char)p[0] == 0xefu && (unsigned char)p[1] == 0xbbu && (unsigned char)p[2] == 0xbfu) {
        p += 3;
    }
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *semi = strchr(p, ';'); if (semi) *semi = '\0';
        char *line = se64_sysmods_strip_bom_and_trim64(p);
        if (line[0] && line[0] != '[') {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_skee_trim64(line);
                char *v = se64_skee_trim64(eq + 1);
                int bv = se64_sysmods_parse_bool64(v);
                if (se64_skse_strcasecmp64(k, "DisableWindowsKey") == 0) st->mk_disable_win_key = (uint8_t)bv;
                else if (se64_skse_strcasecmp64(k, "DisableDeadKeys") == 0) st->mk_disable_dead_keys = (uint8_t)bv;
                else if (se64_skse_strcasecmp64(k, "BackgroundAccess") == 0) st->mk_bg_access = (uint8_t)bv;
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline int se64_sysmods_nice_for_level64(int32_t level) {
    switch (level) {
        case 0: return 10;   /* Idle */
        case 1: return 5;    /* Below Normal */
        case 2: return 0;    /* Normal */
        case 3: return -4;   /* Above Normal */
        case 4: return -8;   /* High */
        case 5: return -10;  /* Realtime (capped safely on POSIX) */
        default: return 0;
    }
}

static inline void se64_sysmods_apply_priority64(Se64SysModsStore64 *st, int32_t level) {
    if (!st) return;
    if (level < -1) level = -1;
    if (level > 5) level = 5;
    st->prio_level = level;
    if (level < 0) return;
    int target_nice = se64_sysmods_nice_for_level64(level);
    /* Best-effort: Android/Linux non-root processes ignore negative nice gracefully without error. */
    if (setpriority(PRIO_PROCESS, 0, target_nice) == 0) {
        st->prio_last_nice = target_nice;
    } else {
        st->prio_last_nice = getpriority(PRIO_PROCESS, 0);
    }
}

static inline uint32_t se64_sysmods_clean_orphan_cosaves64(Se64SysModsStore64 *st, const char *saves_dir) {
    if (!st || !saves_dir || !saves_dir[0]) return 0u;
    DIR *d = opendir(saves_dir);
    if (!d) return 0u;
    uint32_t removed = 0u;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        size_t ln = strlen(ent->d_name);
        size_t stem_len = 0u;
        if (ln > 5u && se64_skse_strcasecmp64(ent->d_name + ln - 5u, ".skse") == 0) {
            stem_len = ln - 5u;
        } else if (ln > 9u && se64_skse_strcasecmp64(ent->d_name + ln - 9u, ".se64stor") == 0) {
            stem_len = ln - 9u;
        }
        if (stem_len == 0u || stem_len >= 400u) continue;
        char ess_path[1024], co_path[1024];
        snprintf(ess_path, sizeof(ess_path), "%s/%.*s.ess", saves_dir, (int)stem_len, ent->d_name);
        snprintf(co_path, sizeof(co_path), "%s/%s", saves_dir, ent->d_name);
        struct stat sb;
        if (stat(ess_path, &sb) != 0) {
            if (unlink(co_path) == 0) ++removed;
        }
    }
    closedir(d);
    st->cosaves_cleaned += removed;
    return removed;
}

static inline int se64_sysmods_write_crash_report64(
    Se64SysModsStore64 *st, const char *reason, uint64_t rip, uint64_t rsp, uint32_t last_fn_id, uint32_t mod_flags
) {
    if (!st || !st->initialized) return -1;
    char logs_dir[1024];
    snprintf(logs_dir, sizeof(logs_dir), "%.900s/logs", st->run_dir);
    (void)se64_skse_mkdirs64(logs_dir);

    time_t now = time(NULL);
    uint32_t idx = ++st->crash_logs_written;
    char out_path[1024];
    snprintf(out_path, sizeof(out_path), "%.900s/crash-se64-%lld-%u.log",
             logs_dir, (long long)now, idx);

    char body[2048];
    snprintf(body, sizeof(body),
             "Skyrim SE64 ARM64 CrashLogger (v1.27.0 native)\n"
             "Reason: %s\n"
             "RIP: 0x%016llx\n"
             "RSP: 0x%016llx\n"
             "LastPapyrusFnID: %u\n"
             "EngineFixesAllOn: %u\n"
             "PriorityLevel: %d (nice=%d)\n"
             "ModFlags: 0x%08x\n",
             (reason && reason[0]) ? reason : "ManualDiagnosticSnapshot",
             (unsigned long long)rip, (unsigned long long)rsp,
             last_fn_id, (unsigned)st->ef_all_fixes_on,
             (int)st->prio_level, (int)st->prio_last_nice, mod_flags);

    if (se64_skse_atomic_write64(out_path, body, strlen(body)) != 0) return -1;
    snprintf(st->last_crash_path, sizeof(st->last_crash_path), "%.511s", out_path);
    return 0;
}

static inline void se64_sysmods_parse_alf_json_unlocked64(Se64SysModsStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 64u * 1024u, NULL);
    if (!raw) return;
    st->alf_found = 1u;
    const char *p = strstr(raw, "\"morphLimit\"");
    if (p) { p = strchr(p, ':'); if (p) st->alf_morph_limit = (int32_t)strtol(p + 1, NULL, 10); }
    p = strstr(raw, "\"moverLimit\"");
    if (p) { p = strchr(p, ':'); if (p) st->alf_mover_limit = (int32_t)strtol(p + 1, NULL, 10); }
    p = strstr(raw, "\"replaceStaticArray\"");
    if (p) { p = strchr(p, ':'); if (p) { while (*p && *p != 't' && *p != 'f') ++p; st->alf_replace_static = (*p == 't') ? 1u : 0u; } }
    free(raw);
}

static inline void se64_sysmods_parse_sb_json_unlocked64(Se64SysModsStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 128u * 1024u, NULL);
    if (!raw) return;
    st->sb_found = 1u;
    static const char *const kFixes[] = {
        "activateFurniture", "actorValuePercentage", "enchantmentCost", "harvestedFlags",
        "hitEffectRaceCondition", "impactEffectCrash", "isCurrentSpell", "killCamera",
        "leftHandPowerAttacks", "magicEffectFlags", "modifyArmorWeightPerkEntryPoint",
        "powerCooldowns", "projectileFadeDuration", "quickShot", "terrainDecals",
        "trainingMenu", "weaponCharge"
    };
    uint32_t cnt = 0u;
    for (size_t i = 0u; i < sizeof(kFixes) / sizeof(kFixes[0]); ++i) {
        char pat[64];
        snprintf(pat, sizeof(pat), "\"%s\"", kFixes[i]);
        const char *p = strstr(raw, pat);
        if (p) {
            p = strchr(p + strlen(pat), ':');
            if (p) {
                ++p;
                while (*p == ' ' || *p == '\t') ++p;
                if (strncmp(p, "true", 4) == 0) {
                    ++cnt;
                    if (strcmp(kFixes[i], "activateFurniture") == 0) st->sb_activate_furniture = 1u;
                    else if (strcmp(kFixes[i], "impactEffectCrash") == 0) st->sb_impact_crash = 1u;
                    else if (strcmp(kFixes[i], "quickShot") == 0) st->sb_quick_shot = 1u;
                }
            }
        }
    }
    st->sb_fixes_enabled = cnt;
    const char *qs = strstr(raw, "\"quickShotPlaybackSpeed\"");
    if (qs) { qs = strchr(qs, ':'); if (qs) st->sb_quick_shot_speed = strtof(qs + 1, NULL); }
    free(raw);
}

static inline void se64_sysmods_parse_hg_ini_unlocked64(Se64SysModsStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 64u * 1024u, NULL);
    if (!raw) return;
    st->hg_found = 1u;
    st->hg_enabled = 1u;
    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *semi = strchr(p, ';'); if (semi) *semi = '\0';
        char *line = se64_sysmods_strip_bom_and_trim64(p);
        if (line[0] && line[0] != '[') {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_skee_trim64(line);
                char *v = se64_skee_trim64(eq + 1);
                if (se64_skse_strcasecmp64(k, "Modifier") == 0) st->hg_mod_key = (int32_t)strtol(v, NULL, 10);
                else if (se64_skse_strcasecmp64(k, "Toggle") == 0) st->hg_toggle_key = (int32_t)strtol(v, NULL, 10);
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_sysmods_parse_amr_ini_unlocked64(Se64SysModsStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 32u * 1024u, NULL);
    if (!raw) return;
    st->amr_found = 1u;
    const char *p = strstr(raw, "uLogLevel");
    if (p) { p = strchr(p, '='); if (p) st->amr_log_level = (int32_t)strtol(p + 1, NULL, 10); }
    free(raw);
}

static inline void se64_sysmods_scan_srd_unlocked64(Se64SysModsStore64 *st, const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        size_t ln = strlen(ent->d_name);
        if (ln > 9u && se64_skse_strcasecmp64(ent->d_name + ln - 9u, "_srd.json") == 0) {
            st->srd_found = 1u;
            st->srd_rule_files++;
        }
    }
    closedir(d);
}

static inline int se64_sysmods_init64(Se64SysModsStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->ef_double_perk = 1u;
    st->ef_cell_init = 1u;
    st->ef_anim_signed = 1u;
    st->ef_vert_look = 1u;
    st->ef_max_stdio = 1u;
    st->ef_waterflow_anim = 1u;
    st->ef_enable_achievements = 1u;
    st->ef_ref_handle_warn = 1u;
    st->ef_save_max_mb = 128;
    st->ef_waterflow_speed = 20.0f;
    st->ef_sleep_wait_mod = 1.0f;
    st->prio_enabled = 1u;
    st->prio_level = 4;
    st->prio_dyn_idle = 1;
    st->mk_disable_win_key = 1u;
    st->alf_morph_limit = 128;
    st->alf_mover_limit = 256;
    st->sb_quick_shot_speed = 2.0f;

    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    static const char *const kRoots[2] = { "Data", "Mods" };
    for (int i = 0; i < 2; ++i) {
        char p[1024];
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/EngineFixes.toml", st->run_dir, kRoots[i]);
        se64_sysmods_parse_ef_toml_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/PriorityMod.toml", st->run_dir, kRoots[i]);
        se64_sysmods_parse_prio_toml_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/MediaKeysFix.ini", st->run_dir, kRoots[i]);
        se64_sysmods_parse_mk_ini_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/ActorLimitFix.json", st->run_dir, kRoots[i]);
        se64_sysmods_parse_alf_json_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/ScrambledBugs.json", st->run_dir, kRoots[i]);
        se64_sysmods_parse_sb_json_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/HipGuard.ini", st->run_dir, kRoots[i]);
        se64_sysmods_parse_hg_ini_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/AnimationMotionRevolution.ini", st->run_dir, kRoots[i]);
        se64_sysmods_parse_amr_ini_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/SoundDistributor", st->run_dir, kRoots[i]);
        se64_sysmods_scan_srd_unlocked64(st, p);
        snprintf(p, sizeof(p), "%s/%s/SKSE/Plugins/SoundRecordDistributor", st->run_dir, kRoots[i]);
        struct stat sb_srd;
        if (stat(p, &sb_srd) == 0 && S_ISDIR(sb_srd.st_mode)) st->srd_found = 1u;
    }

    if (st->alf_found || st->sb_found || st->hg_found || st->amr_found || st->srd_found) {
        fprintf(stderr,
                "[SE64-SKSE] SysMods+: ActorLimitFix=%u(morph=%d,mover=%d) ScrambledBugs=%u(fixes=%u) "
                "HipGuard=%u AMR=%u SRD=%u(rules=%u)\n",
                (unsigned)st->alf_found, (int)st->alf_morph_limit, (int)st->alf_mover_limit,
                (unsigned)st->sb_found, (unsigned)st->sb_fixes_enabled,
                (unsigned)st->hg_found, (unsigned)st->amr_found,
                (unsigned)st->srd_found, (unsigned)st->srd_rule_files);
    }

    if (st->ef_found && st->ef_max_stdio) {
        struct rlimit rl;
        if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
            rlim_t target = 8192u;
            if (rl.rlim_max != RLIM_INFINITY && target > rl.rlim_max) target = rl.rlim_max;
            if (rl.rlim_cur < target) {
                rl.rlim_cur = target;
                (void)setrlimit(RLIMIT_NOFILE, &rl);
                (void)getrlimit(RLIMIT_NOFILE, &rl);
            }
            st->ef_nofile_applied = (uint32_t)rl.rlim_cur;
        }
    }

    if (st->ef_found && (st->ef_double_perk || st->ef_cell_init || st->ef_anim_signed || st->ef_vert_look)) {
        const char *env_ctf = getenv("SE64_CTDFIXES");
        if (!env_ctf || strcmp(env_ctf, "0") != 0) {
            st->ef_all_fixes_on = 1u;
#ifdef SE64_CTDFIXES64_H
            se64_ctdfixes_set64(2);
#endif
        }
    }

    if (st->prio_found && st->prio_enabled) {
        se64_sysmods_apply_priority64(st, st->prio_level);
    }

    if (st->ef_found && st->ef_clean_cosaves) {
        const char *saves = getenv("SE64_SAVES_DIR");
        if (saves && saves[0]) (void)se64_sysmods_clean_orphan_cosaves64(st, saves);
    }

    st->initialized = 1u;
    return 0;
}

static inline void se64_sysmods_destroy64(Se64SysModsStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_SYSMODS64_H */
