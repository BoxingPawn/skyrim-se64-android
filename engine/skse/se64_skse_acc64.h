/* SE64-SKSE64 Native ARM64 Alternate Conversation Camera (2.4.5 AE + Cinematic Presets)
 * + Universal Joy-of-Perspective 1st-Person Body ARMA Compatibility Guard.
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 *
 * 1. Alternate Conversation Camera:
 *    - Parses <runDir>/Mods/SKSE/Plugins/AlternateConversationCamera.ini (UTF-8 BOM / CRLF safe),
 *      supporting all 24 settings including Cinematic Conversation Camera Preset 4.
 *    - On Dialogue Menu open: saves worldFOV, 1stPersonFOV, 3rd-person over-shoulder offset,
 *      camera POV state, and headtracking bit; smoothly transitions over fCameraSpeed ms:
 *        * bLockOn: smoothly aims camera onto speaker's "NPC Head [Head]" bone (fallback pos+118).
 *        * u1stZoom / u3rdZoom / uDragonZoom: smooth FOV lerp onto target.
 *        * iAddOverShoulderPosX/Y/Z: smooth 3rd-person over-the-shoulder offset.
 *        * bForceFirstPerson / bForceThirdPerson: POV switch & clean restore on exit.
 *        * bHeadTracking: enables player headtracking bit (actor+0xcc bit 3).
 *        * bHideDialogueMenu: hides _root.DialogueMenu_mc.TopicListHolder while NPC speaks (eMenuState==1).
 *        * bLetterBox / uLetterBoxThickness / uLetterBoxSpeed: animated cinematic black bars inside
 *          HUD Menu (depth 3, strictly behind Dialogue Menu depth 5 so subtitles & choices stay readable).
 *    - Smooth ease-out and full state restoration on Dialogue Menu close.
 *
 * 2. Universal Joy-of-Perspective 1st-Person Body ARMA Guard:
 *    - When Joy of Perspective.esp is active, late-loading mods (e.g. Immersive Sounds - Compendium.esp
 *      which touches 51 vanilla cuirass ARMAs for sound sets) or unpatched armor mods (Immersive Armors,
 *      AE Creation Club, TAWOBA) leave arms-only MOD4/MOD5 meshes on Body-slot (slot 32) ARMAs, making
 *      the player's torso invisible in 1st person.
 *    - Once after TESDataHandler finishes loading, clears arms-only MOD4/MOD5 on Body-slot ARMAs that
 *      have valid 3rd-person MOD2/MOD3 meshes (preserving all sound sets and non-body slots like gloves).
 */
#ifndef SE64_SKSE_ACC64_H
#define SE64_SKSE_ACC64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Se64AccConfig64 {
    float    camera_speed_ms;      /* fCameraSpeed (default 500, min 100) */
    uint8_t  lock_on;              /* bLockOn */
    uint8_t  force_first_person;   /* bForceFirstPerson */
    uint8_t  force_third_person;   /* bForceThirdPerson */
    uint8_t  smooth_transition;    /* bSmoothTransition */
    uint8_t  switch_target;        /* bSwitchTarget */
    int32_t  human_cam_off[3];     /* iHumanCamOffsetX/Y/Z */
    int32_t  creature_cam_off[3];  /* iCreatureCamOffsetX/Y/Z */
    uint8_t  head_tracking;        /* bHeadTracking */
    uint8_t  conversation_ht;      /* bConversationHT */
    uint8_t  letterbox;            /* bLetterBox */
    uint32_t letterbox_thickness;  /* uLetterBoxThickness (in 1080p px, default 175) */
    uint32_t letterbox_speed;      /* uLetterBoxSpeed (min 1, default 5) */
    int32_t  message_pos[2];       /* iMessagePosX/Y */
    uint8_t  hide_dialogue_menu;   /* bHideDialogueMenu */
    float    add_shoulder[3];      /* iAddOverShoulderPosX/Y/Z */
    float    zoom_1st;             /* u1stZoom (default 50) */
    float    zoom_3rd;             /* u3rdZoom (default 75) */
    float    zoom_dragon;          /* uDragonZoom (default 125) */
} Se64AccConfig64;

typedef struct Se64AccStore64 {
    uint8_t         initialized;
    uint8_t         ini_found;
    uint8_t         jop_enabled;
    uint8_t         jop_patched;
    uint32_t        jop_patched_count;
    uint32_t        jop_last_arr_size;
    char            run_dir[SE64_SKSE_STOR_MAX_PATH];
    char            ini_path[SE64_SKSE_STOR_MAX_PATH];
    int64_t         ini_mtime;
    Se64AccConfig64 cfg;

    /* Live dialogue camera state machine */
    uint8_t         in_dialogue;
    uint8_t         restoring;
    uint8_t         saved_valid;
    uint8_t         switched_pov;
    uint8_t         saved_pov_is_3rd;
    uint8_t         saved_ht_bit;
    uint8_t         saved_shoulder_valid;
    uint8_t         topic_hidden;
    uint8_t         idle_ang_valid;
    uint8_t         aim_active;
    uint8_t         enter_frames;
    uint8_t         gs_tuned;
    float           idle_pitch;
    float           idle_yaw;
    float           start_pitch;
    float           start_yaw;
    float           cur_aim_pitch;
    float           cur_aim_yaw;
    float           saved_free_rot[2];
    float           blend;               /* 0.0 -> 1.0 */
    float           lb_frac;             /* letterbox 0.0 -> 1.0 */
    float           saved_world_fov;
    float           saved_1st_fov;
    float           saved_shoulder[3];
    uint32_t        cached_speaker_handle;
    uint64_t        cached_speaker_va;
    uint64_t        hud_lb_movie_va;
    uint64_t        hud_in_world_since_ns;
    uint8_t         hud_lb_created;
    uint8_t         hud_lb_visible;
    float           last_lb_bar_h;
    uint64_t        last_step_ns;
    uint64_t        last_ini_check_ns;
    uint64_t        last_menu_hide_ns;
} Se64AccStore64;

static inline void se64_acc_config_defaults64(Se64AccConfig64 *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->camera_speed_ms      = 500.0f;
    cfg->lock_on              = 1u;
    cfg->force_first_person   = 0u;
    cfg->force_third_person   = 1u;
    cfg->smooth_transition    = 1u;
    cfg->switch_target        = 1u;
    cfg->human_cam_off[0]     = 0;
    cfg->human_cam_off[1]     = 5;
    cfg->human_cam_off[2]     = 5;
    cfg->creature_cam_off[0]  = 0;
    cfg->creature_cam_off[1]  = 0;
    cfg->creature_cam_off[2]  = 15;
    cfg->head_tracking        = 1u;
    cfg->conversation_ht      = 1u;
    cfg->letterbox            = 1u;
    cfg->letterbox_thickness  = 175u;
    cfg->letterbox_speed      = 5u;
    cfg->message_pos[0]       = -601;
    cfg->message_pos[1]       = -400;
    cfg->hide_dialogue_menu   = 1u;
    cfg->add_shoulder[0]      = 30.0f;
    cfg->add_shoulder[1]      = 0.0f;
    cfg->add_shoulder[2]      = 0.0f;
    cfg->zoom_1st             = 50.0f;
    cfg->zoom_3rd             = 75.0f;
    cfg->zoom_dragon          = 125.0f;
}

static inline int se64_acc_ieq64(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        ++a; ++b;
    }
    return *a == '\0' && *b == '\0';
}

static inline char *se64_acc_trim64(char *s) {
    while (*s && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')) ++s;
    size_t n = strlen(s);
    while (n > 0u && (s[n - 1u] == ' ' || s[n - 1u] == '\t' || s[n - 1u] == '\r' || s[n - 1u] == '\n')) {
        s[--n] = '\0';
    }
    return s;
}

static inline int se64_acc_parse_ini_buf64(Se64AccConfig64 *cfg, const char *buf, size_t len) {
    se64_acc_config_defaults64(cfg);
    if (!buf || len == 0u) return -1;
    size_t pos = 0u;
    if (len >= 3u && (unsigned char)buf[0] == 0xefu && (unsigned char)buf[1] == 0xbbu && (unsigned char)buf[2] == 0xbfu) {
        pos = 3u;
    }
    int parsed = 0;
    char line[512];
    while (pos < len) {
        size_t l = 0u;
        while (pos < len && buf[pos] != '\n') {
            if (l + 1u < sizeof(line)) line[l++] = buf[pos];
            ++pos;
        }
        if (pos < len && buf[pos] == '\n') ++pos;
        line[l] = '\0';
        char *p = se64_acc_trim64(line);
        if (!p[0] || p[0] == ';' || p[0] == '#' || p[0] == '[') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = se64_acc_trim64(p);
        char *val = se64_acc_trim64(eq + 1);
        /* Strip trailing inline comment */
        char *cm = strchr(val, ';');
        if (cm) { *cm = '\0'; val = se64_acc_trim64(val); }
        if (!key[0] || !val[0]) continue;

        double dv = strtod(val, NULL);
        long   iv = strtol(val, NULL, 10);
        if (se64_acc_ieq64(key, "fCameraSpeed")) {
            float f = (float)dv;
            if (f < 100.0f) f = 100.0f;
            if (f > 5000.0f) f = 5000.0f;
            cfg->camera_speed_ms = f;
            ++parsed;
        } else if (se64_acc_ieq64(key, "bLockOn")) {
            cfg->lock_on = (iv != 0) ? 1u : 0u; ++parsed;
        } else if (se64_acc_ieq64(key, "bForceFirstPerson")) {
            cfg->force_first_person = (iv != 0) ? 1u : 0u; ++parsed;
        } else if (se64_acc_ieq64(key, "bForceThirdPerson")) {
            cfg->force_third_person = (iv != 0) ? 1u : 0u; ++parsed;
        } else if (se64_acc_ieq64(key, "bSmoothTransition")) {
            cfg->smooth_transition = (iv != 0) ? 1u : 0u; ++parsed;
        } else if (se64_acc_ieq64(key, "bSwitchTarget")) {
            cfg->switch_target = (iv != 0) ? 1u : 0u; ++parsed;
        } else if (se64_acc_ieq64(key, "iHumanCamOffsetX")) {
            cfg->human_cam_off[0] = (int32_t)iv; ++parsed;
        } else if (se64_acc_ieq64(key, "iHumanCamOffsetY")) {
            cfg->human_cam_off[1] = (int32_t)iv; ++parsed;
        } else if (se64_acc_ieq64(key, "iHumanCamOffsetZ")) {
            cfg->human_cam_off[2] = (int32_t)iv; ++parsed;
        } else if (se64_acc_ieq64(key, "iCreatureCamOffsetX")) {
            cfg->creature_cam_off[0] = (int32_t)iv; ++parsed;
        } else if (se64_acc_ieq64(key, "iCreatureCamOffsetY")) {
            cfg->creature_cam_off[1] = (int32_t)iv; ++parsed;
        } else if (se64_acc_ieq64(key, "iCreatureCamOffsetZ")) {
            cfg->creature_cam_off[2] = (int32_t)iv; ++parsed;
        } else if (se64_acc_ieq64(key, "bHeadTracking")) {
            cfg->head_tracking = (iv != 0) ? 1u : 0u; ++parsed;
        } else if (se64_acc_ieq64(key, "bConversationHT")) {
            cfg->conversation_ht = (iv != 0) ? 1u : 0u; ++parsed;
        } else if (se64_acc_ieq64(key, "bLetterBox")) {
            cfg->letterbox = (iv != 0) ? 1u : 0u; ++parsed;
        } else if (se64_acc_ieq64(key, "uLetterBoxThickness")) {
            if (iv < 0) iv = 0;
            if (iv > 450) iv = 450;
            cfg->letterbox_thickness = (uint32_t)iv; ++parsed;
        } else if (se64_acc_ieq64(key, "uLetterBoxSpeed")) {
            if (iv < 1) iv = 1;
            if (iv > 50) iv = 50;
            cfg->letterbox_speed = (uint32_t)iv; ++parsed;
        } else if (se64_acc_ieq64(key, "iMessagePosX")) {
            cfg->message_pos[0] = (int32_t)iv; ++parsed;
        } else if (se64_acc_ieq64(key, "iMessagePosY")) {
            cfg->message_pos[1] = (int32_t)iv; ++parsed;
        } else if (se64_acc_ieq64(key, "bHideDialogueMenu")) {
            cfg->hide_dialogue_menu = (iv != 0) ? 1u : 0u; ++parsed;
        } else if (se64_acc_ieq64(key, "iAddOverShoulderPosX")) {
            cfg->add_shoulder[0] = (float)dv; ++parsed;
        } else if (se64_acc_ieq64(key, "iAddOverShoulderPosY")) {
            cfg->add_shoulder[1] = (float)dv; ++parsed;
        } else if (se64_acc_ieq64(key, "iAddOverShoulderPosZ")) {
            cfg->add_shoulder[2] = (float)dv; ++parsed;
        } else if (se64_acc_ieq64(key, "u1stZoom")) {
            float f = (float)dv;
            if (f < 25.0f) f = 25.0f;
            if (f > 130.0f) f = 130.0f;
            cfg->zoom_1st = f; ++parsed;
        } else if (se64_acc_ieq64(key, "u3rdZoom")) {
            float f = (float)dv;
            if (f < 25.0f) f = 25.0f;
            if (f > 130.0f) f = 130.0f;
            cfg->zoom_3rd = f; ++parsed;
        } else if (se64_acc_ieq64(key, "uDragonZoom")) {
            float f = (float)dv;
            if (f < 40.0f) f = 40.0f;
            if (f > 150.0f) f = 150.0f;
            cfg->zoom_dragon = f; ++parsed;
        }
    }
    if (cfg->force_first_person) cfg->force_third_person = 0u;
    return parsed > 0 ? 0 : -1;
}

static inline int se64_acc_load_ini_file64(Se64AccStore64 *st, const char *path) {
    struct stat sb;
    if (stat(path, &sb) != 0 || sb.st_size <= 0 || sb.st_size > 262144) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char *buf = (char *)malloc((size_t)sb.st_size + 1u);
    if (!buf) { fclose(f); return 0; }
    size_t got = fread(buf, 1u, (size_t)sb.st_size, f);
    fclose(f);
    buf[got] = '\0';
    int rc = se64_acc_parse_ini_buf64(&st->cfg, buf, got);
    free(buf);
    if (rc == 0) {
        st->ini_found = 1u;
        st->ini_mtime = (int64_t)sb.st_mtime;
        snprintf(st->ini_path, sizeof(st->ini_path), "%s", path);
        return 1;
    }
    return 0;
}

static inline int se64_acc_detect_jop_plugin64(const char *run_dir) {
    char ppath[SE64_SKSE_STOR_MAX_PATH];
    snprintf(ppath, sizeof(ppath), "%s/se64.plugins", run_dir);
    FILE *f = fopen(ppath, "rb");
    if (!f) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        char *p = se64_acc_trim64(line);
        if (p[0] == '*') ++p;
        if (se64_acc_ieq64(p, "Joy of Perspective.esp")) { found = 1; break; }
    }
    fclose(f);
    return found;
}

static inline int se64_acc_init64(Se64AccStore64 *st, const char *run_dir) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    se64_acc_config_defaults64(&st->cfg);
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", (run_dir && run_dir[0]) ? run_dir : ".");
    st->initialized = 1u;

    const char *cands[4] = {
        "%s/Mods/SKSE/Plugins/AlternateConversationCamera.ini",
        "%s/Mods/skse/plugins/AlternateConversationCamera.ini",
        "%s/SKSE/Plugins/AlternateConversationCamera.ini",
        "%s/AlternateConversationCamera.ini"
    };
    char p[SE64_SKSE_STOR_MAX_PATH];
    for (int i = 0; i < 4; ++i) {
        snprintf(p, sizeof(p), cands[i], st->run_dir);
        if (se64_acc_load_ini_file64(st, p)) break;
    }

    st->jop_enabled = (uint8_t)se64_acc_detect_jop_plugin64(st->run_dir);
    if (st->ini_found) {
        fprintf(stderr,
                "[SE64-SKSE] AlternateConversationCamera loaded (%s): speed=%.0fms lockon=%u "
                "force1st=%u force3rd=%u smooth=%u zoom=%.0f/%.0f/%.0f shoulder=(%.0f,%.0f,%.0f) "
                "letterbox=%u(%upx,spd=%u) hideMenu=%u ht=%u\n",
                st->ini_path, (double)st->cfg.camera_speed_ms, (unsigned)st->cfg.lock_on,
                (unsigned)st->cfg.force_first_person, (unsigned)st->cfg.force_third_person,
                (unsigned)st->cfg.smooth_transition,
                (double)st->cfg.zoom_1st, (double)st->cfg.zoom_3rd, (double)st->cfg.zoom_dragon,
                (double)st->cfg.add_shoulder[0], (double)st->cfg.add_shoulder[1], (double)st->cfg.add_shoulder[2],
                (unsigned)st->cfg.letterbox, (unsigned)st->cfg.letterbox_thickness,
                (unsigned)st->cfg.letterbox_speed, (unsigned)st->cfg.hide_dialogue_menu,
                (unsigned)st->cfg.head_tracking);
    }
    if (st->jop_enabled) {
        fprintf(stderr, "[SE64-SKSE] Joy of Perspective active: universal 1st-person body ARMA guard armed\n");
    }
    return 0;
}

static inline void se64_acc_destroy64(Se64AccStore64 *st) {
    if (st) memset(st, 0, sizeof(*st));
}

/* Pure math helper (tested directly on HOST): compute Skyrim yaw/pitch from cam_pos -> target_pos
 * and step cur_pitch/cur_yaw smoothly toward target with shortest-arc yaw wrap. */
static inline void se64_acc_compute_aim64(
    const float cam_pos[3], const float tgt_pos[3],
    float *out_pitch, float *out_yaw
) {
    float dx = tgt_pos[0] - cam_pos[0];
    float dy = tgt_pos[1] - cam_pos[1];
    float dz = tgt_pos[2] - cam_pos[2];
    float dxy = sqrtf(dx * dx + dy * dy);
    if (dxy < 1e-3f) dxy = 1e-3f;
    /* Skyrim coordinates: +Y = North (yaw=0), +X = East (yaw=+PI/2), +Z = Up (pitch < 0 looks up) */
    float yaw   = atan2f(dx, dy);
    float pitch = -atan2f(dz, dxy);
    if (pitch < -1.15f) pitch = -1.15f;
    if (pitch >  1.15f) pitch =  1.15f;
    *out_pitch = pitch;
    *out_yaw   = yaw;
}

static inline float se64_acc_wrap_pi64(float a) {
    const float kPi = 3.14159265358979323846f;
    const float kTwoPi = 6.28318530717958647692f;
    while (a >  kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

static inline float se64_acc_smoothstep64(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

/* ACC u1stZoom/u3rdZoom/uDragonZoom are percentages of base FOV (100 = unchanged, 75 = 25% zoom-in, 125 = 25% zoom-out). */
static inline float se64_acc_target_fov64(float base_fov, float zoom_pct) {
    if (base_fov < 40.0f || base_fov > 130.0f) base_fov = 80.0f;
    float fov = base_fov * (zoom_pct * 0.01f);
    if (fov < 30.0f) fov = 30.0f;
    if (fov > 115.0f) fov = 115.0f;
    return fov;
}

/* ACC uLetterBoxThickness is total letterbox height in 1080p pixels (175 -> 2.12:1, Preset 4 234 -> 2.27:1).
 * Convert to per-bar height in Scaleform 1280x720 stage coordinates: (thickness / 2) * (720 / 1080) = thickness / 3. */
static inline float se64_acc_letterbox_bar_h720_64(uint32_t thickness, float lb_frac) {
    float s = se64_acc_smoothstep64(lb_frac);
    float max_h = (float)thickness / 3.0f;
    if (max_h > 180.0f) max_h = 180.0f;
    return max_h * s;
}

/* Hitch-proof smooth camera aim step:
 *  - During ease-in (blend < 1.0): follows owned cubic smoothstep curve start -> target, completely
 *    immune to vanilla Skyrim's choppy dialogue angle snap or load-frame hitches.
 *  - After arrival (blend >= 1.0): gently tracks moving NPC head from our own cur_aim state. */
static inline void se64_acc_step_aim_smooth64(
    float start_pitch, float start_yaw,
    float tgt_pitch, float tgt_yaw,
    float blend, float dt_s, int smooth,
    float *io_cur_pitch, float *io_cur_yaw
) {
    if (!smooth) {
        *io_cur_pitch = tgt_pitch;
        *io_cur_yaw   = tgt_yaw;
        return;
    }
    if (blend < 0.999f) {
        float s = se64_acc_smoothstep64(blend);
        *io_cur_pitch = start_pitch + (tgt_pitch - start_pitch) * s;
        *io_cur_yaw   = se64_acc_wrap_pi64(start_yaw + se64_acc_wrap_pi64(tgt_yaw - start_yaw) * s);
    } else {
        float a = 1.0f - expf(-dt_s * 6.0f);
        if (a < 0.02f) a = 0.02f;
        if (a > 0.35f) a = 0.35f;
        *io_cur_pitch = *io_cur_pitch + (tgt_pitch - *io_cur_pitch) * a;
        *io_cur_yaw   = se64_acc_wrap_pi64(*io_cur_yaw + se64_acc_wrap_pi64(tgt_yaw - *io_cur_yaw) * a);
    }
}

/* Universal Joy-of-Perspective 1st-person body ARMA guard:
 * Walks TESDataHandler->formArrays[102] (kARMA) once after load and clears arms-only MOD4/MOD5
 * on every Body-slot (bit 2 = 0x4) TESObjectARMA that has a valid 3rd-person body mesh (MOD2/MOD3).
 * Preserves 100% of Immersive Sounds - Compendium sound sets AND fixes Immersive Armors / AE CC / TAWOBA! */
static inline uint32_t se64_acc_patch_jop_armas64(Se64AccStore64 *st, SeCpu *c) {
    if (!st || !c || !st->jop_enabled) return 0u;
    uint64_t dh_va = 0u, empty_bs = 0u;
    if (!se64_wh_try_load_u64(c, SE64_SKSE_VA_TES_DATA_HANDLER, &dh_va) || !dh_va) return 0u;
    if (!se64_wh_try_load_u64(c, SE64_SKSE_VA_EMPTY_FIXED_STRING_DATA, &empty_bs) || !empty_bs) return 0u;

    uint64_t arr_data = 0u;
    uint32_t arr_size = 0u;
    if (!se64_wh_try_load_u64(c, dh_va + SE64_SKSE_OFF_DH_FORMA_ARMA + 0u, &arr_data) || !arr_data) return 0u;
    if (!se64_wh_try_load_u32(c, dh_va + SE64_SKSE_OFF_DH_FORMA_ARMA + 16u, &arr_size) || arr_size == 0u) return 0u;
    if (arr_size > 32768u) arr_size = 32768u;
    if (st->jop_patched && arr_size == st->jop_last_arr_size) return 0u;

    uint32_t patched = 0u, body_total = 0u;
    for (uint32_t i = 0u; i < arr_size; ++i) {
        uint64_t arma = 0u;
        if (!se64_wh_try_load_u64(c, arr_data + (uint64_t)i * 8u, &arma) || !arma) continue;
        uint64_t vt = 0u;
        if (!se64_wh_try_load_u64(c, arma, &vt) || vt != SE64_SKSE_VTBL_TESOBJECTARMA) continue;
        uint32_t biped_mask = 0u;
        if (!se64_wh_try_load_u32(c, arma + SE64_SKSE_OFF_ARMA_BIPED_MASK, &biped_mask)) continue;
        /* Only patch Body/Torso slot (slot 32 = bit 2 = 0x4); keep gloves/hands/hair/rings untouched */
        if ((biped_mask & 0x4u) == 0u) continue;
        ++body_total;

        uint64_t mod2 = 0u, mod3 = 0u, mod4 = 0u, mod5 = 0u;
        (void)se64_wh_try_load_u64(c, arma + SE64_SKSE_OFF_ARMA_MOD2, &mod2);
        (void)se64_wh_try_load_u64(c, arma + SE64_SKSE_OFF_ARMA_MOD3, &mod3);
        (void)se64_wh_try_load_u64(c, arma + SE64_SKSE_OFF_ARMA_MOD4, &mod4);
        (void)se64_wh_try_load_u64(c, arma + SE64_SKSE_OFF_ARMA_MOD5, &mod5);

        int did = 0;
        if (mod2 != 0u && mod2 != empty_bs && mod4 != 0u && mod4 != empty_bs) {
            if (se64_coop_try_store_u64(c, arma + SE64_SKSE_OFF_ARMA_MOD4, empty_bs)) {
                (void)se64_coop_try_store_u64(c, arma + SE64_SKSE_OFF_ARMA_MOD4 + 0x20u, 0u);
                (void)se64_coop_try_store_u32(c, arma + SE64_SKSE_OFF_ARMA_MOD4 + 0x28u, 0u);
                did = 1;
            }
        }
        if (mod3 != 0u && mod3 != empty_bs && mod5 != 0u && mod5 != empty_bs) {
            if (se64_coop_try_store_u64(c, arma + SE64_SKSE_OFF_ARMA_MOD5, empty_bs)) {
                (void)se64_coop_try_store_u64(c, arma + SE64_SKSE_OFF_ARMA_MOD5 + 0x20u, 0u);
                (void)se64_coop_try_store_u32(c, arma + SE64_SKSE_OFF_ARMA_MOD5 + 0x28u, 0u);
                did = 1;
            }
        }
        if (did) ++patched;
    }
    st->jop_patched = 1u;
    st->jop_patched_count += patched;
    st->jop_last_arr_size = arr_size;
    fprintf(stderr, "[SE64-SKSE] Joy of Perspective ARMA guard: patched %u/%u body ARMAs (total=%u) for full 1st-person body\n",
            (unsigned)patched, (unsigned)body_total, (unsigned)arr_size);
    return patched;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_ACC64_H */
