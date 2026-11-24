/* SE64-SKSE64 Native ARM64 powerofthree's Tweaks (po3_Tweaks v1.18.0) Store & INI Parser
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Loads <runDir>/Data/SKSE/Plugins/po3_Tweaks.ini and <runDir>/Mods/SKSE/Plugins/po3_Tweaks.ini
 * and serves po3_Tweaks.IsTweakInstalled(asTweak).
 */
#ifndef SE64_SKSE_PO3TWEAKS64_H
#define SE64_SKSE_PO3TWEAKS64_H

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
    SE64_PO3TW_MAX_ENTRIES = 96u
};

typedef struct Se64Po3TweakEntry64 {
    uint8_t used;
    char    display_name[64];
    char    ini_key[64];
    int32_t value;
} Se64Po3TweakEntry64;

typedef struct Se64Po3TweaksStore64 {
    pthread_mutex_t    mu;
    uint8_t            initialized;
    char               run_dir[SE64_SKSE_STOR_MAX_PATH];
    Se64Po3TweakEntry64 entries[SE64_PO3TW_MAX_ENTRIES];
    uint32_t           count;
} Se64Po3TweaksStore64;

static inline char *se64_po3tw_trim64(char *s) {
    if (!s) return (char *)"";
    while (*s && ((unsigned char)*s <= 0x20u)) ++s;
    size_t len = strlen(s);
    while (len > 0u && ((unsigned char)s[len - 1u] <= 0x20u)) s[--len] = '\0';
    return s;
}

static inline void se64_po3tw_seed_unlocked64(
    Se64Po3TweaksStore64 *st, const char *display_name, const char *ini_key, int32_t def_val
) {
    if (!st || st->count >= SE64_PO3TW_MAX_ENTRIES) return;
    Se64Po3TweakEntry64 *e = &st->entries[st->count++];
    e->used = 1u;
    snprintf(e->display_name, sizeof(e->display_name), "%s", display_name ? display_name : "");
    snprintf(e->ini_key, sizeof(e->ini_key), "%s", ini_key ? ini_key : "");
    e->value = def_val;
}

static inline void se64_po3tw_parse_ini_unlocked64(Se64Po3TweaksStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 512u * 1024u, NULL);
    if (!raw) return;
    char *p = raw;
    while (*p) {
        char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char saved = *eol;
        *eol = '\0';
        char *line = se64_po3tw_trim64(p);
        if (line[0] && line[0] != ';' && line[0] != '#' && line[0] != '[') {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_po3tw_trim64(line);
                char *v = se64_po3tw_trim64(eq + 1);
                if (k[0]) {
                    int32_t iv = 0;
                    if (se64_skse_strcasecmp64(v, "true") == 0) iv = 1;
                    else if (se64_skse_strcasecmp64(v, "false") == 0) iv = 0;
                    else iv = (int32_t)strtol(v, NULL, 10);

                    int found = 0;
                    for (uint32_t i = 0u; i < st->count; ++i) {
                        if ((st->entries[i].ini_key[0] &&
                             se64_skse_strcasecmp64(st->entries[i].ini_key, k) == 0) ||
                            (st->entries[i].display_name[0] &&
                             se64_skse_strcasecmp64(st->entries[i].display_name, k) == 0)) {
                            st->entries[i].value = iv;
                            found = 1;
                            break;
                        }
                    }
                    if (!found && st->count < SE64_PO3TW_MAX_ENTRIES) {
                        se64_po3tw_seed_unlocked64(st, k, k, iv);
                    }
                }
            }
        }
        p = saved ? (eol + 1) : eol;
    }
    free(raw);
}

static inline int se64_po3_tweaks_init64(Se64Po3TweaksStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    /* Seed official po3_Tweaks.psc Fix / Tweak / Experimental keys */
    se64_po3tw_seed_unlocked64(st, "Distant Ref Load Crash",            "bDistantRefLoadCrash",            1);
    se64_po3tw_seed_unlocked64(st, "Map Marker Placement Fix",          "bMapMarkerPlacementFix",          1);
    se64_po3tw_seed_unlocked64(st, "Restore 'Can't Be Taken Book' Flag","bRestoreCantTakeBook",            1);
    se64_po3tw_seed_unlocked64(st, "Projectile Range Fix",              "bProjectileRangeFix",             1);
    se64_po3tw_seed_unlocked64(st, "CombatToNormal Dialogue Fix",       "bCombatToNormalDialogueFix",      1);
    se64_po3tw_seed_unlocked64(st, "Cast Added Spells on Load",         "bCastAddedSpellsOnLoad",          1);
    se64_po3tw_seed_unlocked64(st, "Cast No-Death-Dispel Spells on Load","bCastNoDeathDispelSpellsOnLoad", 1);
    se64_po3tw_seed_unlocked64(st, "IsFurnitureAnimType Fix",           "bIsFurnitureAnimTypeFix",         1);
    se64_po3tw_seed_unlocked64(st, "Light Attach Crash",                "bLightAttachCrash",               1);
    se64_po3tw_seed_unlocked64(st, "No Conjuration Spell Absorb",       "bNoConjurationSpellAbsorb",       1);
    se64_po3tw_seed_unlocked64(st, "EffectShader Z-Buffer Fix",         "bEffectShaderZBufferFix",         1);
    se64_po3tw_seed_unlocked64(st, "ToggleCollision Fix",               "bToggleCollisionFix",             1);
    se64_po3tw_seed_unlocked64(st, "Skinned Decal Delete",              "bSkinnedDecalDelete",             1);
    se64_po3tw_seed_unlocked64(st, "Jumping Bonus Fix",                 "bJumpingBonusFix",                1);
    se64_po3tw_seed_unlocked64(st, "Toggle Global AI Fix",              "bToggleGlobalAIFix",              1);
    se64_po3tw_seed_unlocked64(st, "Use Furniture In Combat",           "bUseFurnitureInCombat",           1);
    se64_po3tw_seed_unlocked64(st, "Offensive Spell AI",                "bOffensiveSpellAI",               1);
    se64_po3tw_seed_unlocked64(st, "Load EditorIDs",                    "bLoadEditorIDs",                  1);
    se64_po3tw_seed_unlocked64(st, "Breathing Sounds",                  "bBreathingSounds",                1);
    se64_po3tw_seed_unlocked64(st, "Faction Stealing",                  "bFactionStealing",                0);
    se64_po3tw_seed_unlocked64(st, "Voice Modulation",                  "bVoiceModulation",                0);
    se64_po3tw_seed_unlocked64(st, "Game Time Affects Sounds",          "bGameTimeAffectsSounds",          0);
    se64_po3tw_seed_unlocked64(st, "Dynamic Snow Material",             "bDynamicSnowMaterial",            0);
    se64_po3tw_seed_unlocked64(st, "Disable Water Ripples On Hover",    "bDisableWaterRipplesOnHover",     0);
    se64_po3tw_seed_unlocked64(st, "Screenshot Notification To Console","bScreenshotToConsole",            0);
    se64_po3tw_seed_unlocked64(st, "No Attack Messages",                "bNoAttackMessages",               0);
    se64_po3tw_seed_unlocked64(st, "Sit To Wait",                       "bSitToWait",                      0);
    se64_po3tw_seed_unlocked64(st, "Disable God Mode",                  "iDisableGodMode",                 0);
    se64_po3tw_seed_unlocked64(st, "No Hostile Spell Absorb",           "bNoHostileSpellAbsorb",           0);
    se64_po3tw_seed_unlocked64(st, "Grabbing Is Stealing",              "bGrabbingIsStealing",             0);
    se64_po3tw_seed_unlocked64(st, "Load Door Activate Prompt",         "iLoadDoorActivatePrompt",         0);
    se64_po3tw_seed_unlocked64(st, "No Poison Prompt",                  "bNoPoisonPrompt",                 0);
    se64_po3tw_seed_unlocked64(st, "Silent Sneak Power Attacks",        "bSilentSneakPowerAttacks",        0);
    se64_po3tw_seed_unlocked64(st, "Fast RandomInt()",                  "bFastRandomInt",                  1);
    se64_po3tw_seed_unlocked64(st, "Fast RandomFloat()",                "bFastRandomFloat",                1);
    se64_po3tw_seed_unlocked64(st, "Clean Orphaned ActiveEffects",      "bCleanOrphanedActiveEffects",     1);
    se64_po3tw_seed_unlocked64(st, "Update GameHour Timers",            "bUpdateGameHourTimers",           0);
    se64_po3tw_seed_unlocked64(st, "Stack Dump Timeout Modifier",       "bModifySuspendedStackFlushTimeout", 0);
    se64_po3tw_seed_unlocked64(st, "First Person SetAlpha Fix",         "bFirstPersonSetAlphaFix",         1);
    se64_po3tw_seed_unlocked64(st, "Left Handed Weapon Enchantment Node Fix", "bLeftHandedWeaponEnchantmentNodeFix", 1);

    char p1[1024], p2[1024];
    snprintf(p1, sizeof(p1), "%s/Data/SKSE/Plugins/po3_Tweaks.ini", st->run_dir);
    se64_po3tw_parse_ini_unlocked64(st, p1);
    snprintf(p2, sizeof(p2), "%s/Mods/SKSE/Plugins/po3_Tweaks.ini", st->run_dir);
    se64_po3tw_parse_ini_unlocked64(st, p2);

    st->initialized = 1u;
    return 0;
}

static inline void se64_po3_tweaks_destroy64(Se64Po3TweaksStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    st->initialized = 0u;
    st->count = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

static inline int se64_po3_is_tweak_installed64(Se64Po3TweaksStore64 *st, const char *name) {
    if (!st || !st->initialized || !name || !name[0]) return 0;
    int installed = 0;
    pthread_mutex_lock(&st->mu);
    for (uint32_t i = 0u; i < st->count; ++i) {
        if ((st->entries[i].display_name[0] &&
             se64_skse_strcasecmp64(st->entries[i].display_name, name) == 0) ||
            (st->entries[i].ini_key[0] &&
             se64_skse_strcasecmp64(st->entries[i].ini_key, name) == 0)) {
            installed = (st->entries[i].value != 0) ? 1 : 0;
            break;
        }
    }
    pthread_mutex_unlock(&st->mu);
    return installed;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_PO3TWEAKS64_H */
