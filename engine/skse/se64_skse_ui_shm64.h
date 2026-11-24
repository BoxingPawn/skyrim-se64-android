/* SE64-SKSE64 Native ARM64 SKSE Menu Framework (v3.23) + imGui Icons (v1.2.0) + skse-ui.shm
 *
 * Pure C11 + POSIX (no _Thread_local / __thread, no weak undefined symbols).
 * Parses SKSE/Plugins/SKSEMenuFramework.ini and discovers Interface/ImGuiIcons/Icons/<icon>.png.
 * Opens lock-free 4096-byte shared memory <runDir>/skse-ui.shm matching Se64SkseUiShmBridge.java
 * byte-for-byte with ZERO extra JNI exports. Strictly opt-in: does not create skse-ui.shm unless
 * SKSE Menu Framework, Prisma UI, Physique Wheel, or imGui Icons is installed (or force_shm=1).
 */
#ifndef SE64_SKSE_UI_SHM64_H
#define SE64_SKSE_UI_SHM64_H

#include "se64_skse_offsets64.h"
#include "se64_skse_storage64.h"
#include "se64_skse_skee64.h"
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SE64_SMF_VERSION_CODE = 32300,
    SE64_SKUI_SHM_MAGIC   = 0x534B5549u, /* 'SKUI' */
    SE64_SKUI_SHM_VERSION = 1u,
    SE64_SKUI_SHM_SIZE    = 4096u
};

enum Se64SkuiCmdKind {
    SE64_SKUI_CMD_NONE           = 0u,
    SE64_SKUI_CMD_PW_PREVIEW     = 1u, /* fargs[0..8] = morphs[0..8] */
    SE64_SKUI_CMD_PW_COMMIT      = 2u, /* fargs[0..8] = morphs[0..8] */
    SE64_SKUI_CMD_SET_TOGGLE     = 3u, /* iargs[0] = toggle_id (0..7), iargs[1] = 0|1 */
    SE64_SKUI_CMD_SET_FLOAT      = 4u, /* iargs[0] = param_id (0=wind_str,1=awww_str), fargs[0] */
    SE64_SKUI_CMD_SET_PRIORITY   = 5u, /* iargs[0] = priority_level (0..5) */
    SE64_SKUI_CMD_FSMP_RESET     = 6u,
    SE64_SKUI_CMD_WRITE_CRASHLOG = 7u
};

enum Se64SkuiToggleId {
    SE64_SKUI_TOG_FSMP_ENABLED  = 0,
    SE64_SKUI_TOG_FSMP_WIND     = 1,
    SE64_SKUI_TOG_CBPC_ENABLED  = 2,
    SE64_SKUI_TOG_MPF_ENABLED   = 3,
    SE64_SKUI_TOG_CNO_METRIC    = 4,
    SE64_SKUI_TOG_AWWW_ENABLED  = 5,
    SE64_SKUI_TOG_ENGFIX_ALL    = 6,
    SE64_SKUI_TOG_PW_WEIGHT_LNK = 7
};

/* Live Skyrim engine context flags published in Se64SkseUiShm64.flags (offset 20)
 * for situational/context-aware Android touch controls (mirrors Se64SkseUiShmBridge.CTX_*). */
enum Se64SkuiGameCtxFlags {
    SE64_CTX_MAIN_MENU    = (1u << 0),
    SE64_CTX_LOADING      = (1u << 1),
    SE64_CTX_DIALOGUE     = (1u << 2),
    SE64_CTX_INVENTORY    = (1u << 3),
    SE64_CTX_MAP          = (1u << 4),
    SE64_CTX_LOCKPICK     = (1u << 5),
    SE64_CTX_TEXT_INPUT   = (1u << 6),
    SE64_CTX_WEAPON_DRAWN = (1u << 7),
    SE64_CTX_SNEAKING     = (1u << 8),
    SE64_CTX_IN_WORLD     = (1u << 9),
    SE64_CTX_VALID        = (1u << 15)
};

typedef struct Se64SkseUiCmd64 {
    uint32_t kind;
    int32_t  iargs[4];
    float    fargs[12];
    char     text[256];
} Se64SkseUiCmd64;

typedef struct Se64SkseUiShm64 {
    /* Header (32 B, offsets 0..31) */
    uint32_t         magic;
    uint32_t         version;
    _Atomic uint32_t seq;          /* Engine snapshot seqlock: even=stable, odd=writing */
    _Atomic uint32_t cmd_seq;      /* Incremented by UI after writing command slot */
    _Atomic uint32_t cmd_ack;      /* Updated by Engine to cmd_seq after consuming */
    uint32_t         flags;
    uint64_t         updated_ms;

    /* Engine -> UI Snapshot (offsets 32..2047) */
    uint32_t         smf_toggle_key_dx;      /* 32 */
    uint8_t          smf_freeze_time;        /* 36 */
    uint8_t          smf_blur_bg;            /* 37 */
    uint8_t          smf_theme_id;           /* 38: 0=skyrimDefault, 1=classic, 2=modern */
    uint8_t          pad0;                   /* 39 */

    uint8_t          fsmp_enabled;           /* 40 */
    uint8_t          fsmp_wind_enabled;      /* 41 */
    uint8_t          cbpc_enabled;           /* 42 */
    uint8_t          mpf_enabled;            /* 43 */
    uint8_t          cno_metric;             /* 44 */
    uint8_t          awww_enabled;           /* 45 */
    uint8_t          engfix_all_on;          /* 46 */
    uint8_t          pw_weight_link;         /* 47 */

    float            fsmp_wind_strength;     /* 48 */
    float            awww_face_strength;     /* 52 */
    int32_t          priority_level;         /* 56 */
    uint32_t         oar_rules_count;        /* 60 */
    uint32_t         mpf_actors_applied;     /* 64 */
    uint32_t         addrlib_entries;        /* 68 */
    uint32_t         imgui_icons_count;      /* 72 */
    uint32_t         pw_tri_sets;            /* 76 */

    float            pw_morphs[9];           /* 80..115 */
    uint32_t         pw_revision;            /* 116 */
    uint32_t         pw_actor_fid;           /* 120 */

    char             smf_toggle_key_str[16]; /* 124 */
    char             smf_theme_name[32];     /* 140 */
    char             active_prisma_view[128];/* 172 */
    char             status_line[256];       /* 300 */
    uint8_t          snap_pad[2048u - 556u]; /* 556..2047 */

    /* UI -> Engine Command Slot (offsets 2048..4095) */
    uint32_t         cmd_kind;               /* 2048 */
    int32_t          cmd_iargs[4];           /* 2052 */
    float            cmd_fargs[12];          /* 2068 */
    char             cmd_text[256];          /* 2116 */
    uint8_t          cmd_pad[4096u - 2372u]; /* 2372..4095 */
} Se64SkseUiShm64;

_Static_assert(sizeof(Se64SkseUiShm64) == 4096u, "Se64SkseUiShm64 exact 4096B size");
_Static_assert(offsetof(Se64SkseUiShm64, seq) == 8u, "seq offset");
_Static_assert(offsetof(Se64SkseUiShm64, cmd_seq) == 12u, "cmd_seq offset");
_Static_assert(offsetof(Se64SkseUiShm64, cmd_ack) == 16u, "cmd_ack offset");
_Static_assert(offsetof(Se64SkseUiShm64, updated_ms) == 24u, "updated_ms offset");
_Static_assert(offsetof(Se64SkseUiShm64, fsmp_enabled) == 40u, "fsmp_enabled offset");
_Static_assert(offsetof(Se64SkseUiShm64, fsmp_wind_strength) == 48u, "fsmp_wind_strength offset");
_Static_assert(offsetof(Se64SkseUiShm64, pw_morphs) == 80u, "pw_morphs offset");
_Static_assert(offsetof(Se64SkseUiShm64, smf_toggle_key_str) == 124u, "smf_toggle_key_str offset");
_Static_assert(offsetof(Se64SkseUiShm64, active_prisma_view) == 172u, "active_prisma_view offset");
_Static_assert(offsetof(Se64SkseUiShm64, status_line) == 300u, "status_line offset");
_Static_assert(offsetof(Se64SkseUiShm64, cmd_kind) == 2048u, "cmd_kind offset");
_Static_assert(offsetof(Se64SkseUiShm64, cmd_text) == 2116u, "cmd_text offset");

typedef struct Se64SkseUiStore64 {
    pthread_mutex_t mu;
    uint8_t         initialized;
    uint8_t         smf_found;
    uint8_t         imgui_found;
    uint8_t         shm_mapped;
    uint8_t         smf_freeze_time;
    uint8_t         smf_blur_bg;
    uint8_t         smf_theme_id;
    uint32_t        smf_toggle_key_dx;
    uint32_t        double_press_ms;
    uint32_t        imgui_icons_count;
    uint32_t        commands_processed;
    uint32_t        live_ctx_flags;
    int             shm_fd;
    Se64SkseUiShm64 *shm;
    char            run_dir[SE64_SKSE_STOR_MAX_PATH];
    char            shm_path[1024];
    char            smf_toggle_key_str[16];
    char            smf_theme_name[32];
} Se64SkseUiStore64;

static inline uint32_t se64_skui_map_keyname_to_dx64(const char *k) {
    if (!k || !k[0]) return 0x3bu;
    if (se64_skse_strcasecmp64(k, "F1") == 0) return 0x3bu;
    if (se64_skse_strcasecmp64(k, "F2") == 0) return 0x3cu;
    if (se64_skse_strcasecmp64(k, "F3") == 0) return 0x3du;
    if (se64_skse_strcasecmp64(k, "F4") == 0) return 0x3eu;
    if (se64_skse_strcasecmp64(k, "INSERT") == 0) return 0xd2u;
    if (se64_skse_strcasecmp64(k, "HOME") == 0) return 0xc7u;
    return 0x3bu;
}

static inline void se64_skui_parse_smf_ini_unlocked64(Se64SkseUiStore64 *st, const char *path) {
    char *raw = se64_skse_read_entire_file64(path, 128u * 1024u, NULL);
    if (!raw) return;
    st->smf_found = 1u;
    char *p = raw;
    while (*p) {
        char *eol = p; while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        char sv = *eol; *eol = '\0';
        char *semi = strchr(p, ';'); if (semi) *semi = '\0';
        char *line = se64_skee_trim64(p);
        if (line[0] && line[0] != '[') {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = se64_skee_trim64(line);
                char *v = se64_skee_trim64(eq + 1);
                if (se64_skse_strcasecmp64(k, "ToggleKey") == 0 && v[0]) {
                    snprintf(st->smf_toggle_key_str, sizeof(st->smf_toggle_key_str), "%.15s", v);
                    st->smf_toggle_key_dx = se64_skui_map_keyname_to_dx64(v);
                } else if (se64_skse_strcasecmp64(k, "DoublePressThreshold") == 0) {
                    st->double_press_ms = (uint32_t)strtoul(v, NULL, 10);
                } else if (se64_skse_strcasecmp64(k, "FreezeTimeOnMenu") == 0) {
                    st->smf_freeze_time = (se64_skse_strcasecmp64(v, "true") == 0 || strcmp(v, "1") == 0) ? 1u : 0u;
                } else if (se64_skse_strcasecmp64(k, "BlurBackgroundOnMenu") == 0) {
                    st->smf_blur_bg = (se64_skse_strcasecmp64(v, "true") == 0 || strcmp(v, "1") == 0) ? 1u : 0u;
                } else if (se64_skse_strcasecmp64(k, "MenuStyle") == 0 && v[0]) {
                    snprintf(st->smf_theme_name, sizeof(st->smf_theme_name), "%.31s", v);
                    if (se64_skse_strcasecmp64(v, "CLASSIC") == 0) st->smf_theme_id = 1u;
                    else if (se64_skse_strcasecmp64(v, "MODERN") == 0) st->smf_theme_id = 2u;
                    else st->smf_theme_id = 0u;
                }
            }
        }
        p = sv ? (eol + 1) : eol;
    }
    free(raw);
}

static inline void se64_skui_count_imgui_icons_unlocked64(Se64SkseUiStore64 *st, const char *root_sub) {
    char idir[1024];
    snprintf(idir, sizeof(idir), "%s/%s/Interface/ImGuiIcons/Icons", st->run_dir, root_sub);
    DIR *d = opendir(idir);
    if (!d) return;
    st->imgui_found = 1u;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        size_t ln = strlen(ent->d_name);
        if (ln >= 5u && se64_skse_strcasecmp64(ent->d_name + ln - 4u, ".png") == 0) {
            st->imgui_icons_count++;
        }
    }
    closedir(d);
}

static inline int se64_skui_open_shm_unlocked64(Se64SkseUiStore64 *st) {
    if (st->shm_mapped && st->shm) return 0;
    snprintf(st->shm_path, sizeof(st->shm_path), "%.960s/skse-ui.shm", st->run_dir);
    int fd = open(st->shm_path, O_CREAT | O_RDWR, 0644);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)SE64_SKUI_SHM_SIZE) != 0) {
        close(fd);
        return -1;
    }
    void *p = mmap(NULL, SE64_SKUI_SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        close(fd);
        return -1;
    }
    st->shm_fd = fd;
    st->shm = (Se64SkseUiShm64 *)p;
    st->shm_mapped = 1u;
    if (st->shm->magic != SE64_SKUI_SHM_MAGIC || st->shm->version != SE64_SKUI_SHM_VERSION) {
        memset(st->shm, 0, sizeof(*st->shm));
        st->shm->magic = SE64_SKUI_SHM_MAGIC;
        st->shm->version = SE64_SKUI_SHM_VERSION;
        atomic_store_explicit(&st->shm->seq, 0u, memory_order_release);
        atomic_store_explicit(&st->shm->cmd_seq, 0u, memory_order_release);
        atomic_store_explicit(&st->shm->cmd_ack, 0u, memory_order_release);
    }
    return 0;
}

static inline int se64_skui_init64(
    Se64SkseUiStore64 *st, const char *run_dir, int has_prisma_or_pw, int force_shm
) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->shm_fd = -1;
    st->smf_freeze_time = 1u;
    st->smf_blur_bg = 1u;
    st->smf_toggle_key_dx = 0x3bu;
    st->double_press_ms = 300u;
    snprintf(st->smf_toggle_key_str, sizeof(st->smf_toggle_key_str), "F1");
    snprintf(st->smf_theme_name, sizeof(st->smf_theme_name), "SKYRIMDEFAULT");

    const char *rd = (run_dir && run_dir[0]) ? run_dir : ".";
    snprintf(st->run_dir, sizeof(st->run_dir), "%s", rd);
    size_t rlen = strlen(st->run_dir);
    if (rlen > 1u && st->run_dir[rlen - 1u] == '/') st->run_dir[rlen - 1u] = '\0';

    static const char *const kRoots[2] = { "Data", "Mods" };
    for (int i = 0; i < 2; ++i) {
        char ini[1024];
        snprintf(ini, sizeof(ini), "%s/%s/SKSE/Plugins/SKSEMenuFramework.ini", st->run_dir, kRoots[i]);
        se64_skui_parse_smf_ini_unlocked64(st, ini);
        se64_skui_count_imgui_icons_unlocked64(st, kRoots[i]);
    }

    if (st->smf_found || st->imgui_found || has_prisma_or_pw || force_shm) {
        (void)se64_skui_open_shm_unlocked64(st);
    }
    st->initialized = 1u;
    return 0;
}

static inline int se64_skui_poll_command64(Se64SkseUiStore64 *st, Se64SkseUiCmd64 *out_cmd) {
    if (!st || !st->initialized || !st->shm_mapped || !st->shm || !out_cmd) return 0;
    uint32_t cs = atomic_load_explicit(&st->shm->cmd_seq, memory_order_acquire);
    uint32_t ack = atomic_load_explicit(&st->shm->cmd_ack, memory_order_relaxed);
    if (cs == ack) return 0;
    atomic_thread_fence(memory_order_acquire);
    out_cmd->kind = st->shm->cmd_kind;
    memcpy(out_cmd->iargs, st->shm->cmd_iargs, sizeof(out_cmd->iargs));
    memcpy(out_cmd->fargs, st->shm->cmd_fargs, sizeof(out_cmd->fargs));
    snprintf(out_cmd->text, sizeof(out_cmd->text), "%.255s", st->shm->cmd_text);
    atomic_store_explicit(&st->shm->cmd_ack, cs, memory_order_release);
    st->commands_processed++;
    return 1;
}

static inline void se64_skui_publish_snapshot64(
    Se64SkseUiStore64 *st,
    uint8_t fsmp_on, uint8_t fsmp_wind_on, uint8_t cbpc_on, uint8_t mpf_on,
    uint8_t cno_metric, uint8_t awww_on, uint8_t engfix_all_on, uint8_t pw_weight_link,
    float fsmp_wind_str, float awww_face_str, int32_t priority_lvl,
    uint32_t oar_rules, uint32_t mpf_applied, uint32_t addrlib_cnt, uint32_t pw_tri_cnt,
    const float pw_morphs[9], uint32_t pw_rev, uint32_t pw_actor_fid,
    const char *active_view, const char *status_line, uint64_t now_ms
) {
    if (!st || !st->initialized || !st->shm_mapped || !st->shm) return;
    Se64SkseUiShm64 *m = st->shm;
    uint32_t s = atomic_load_explicit(&m->seq, memory_order_relaxed);
    if ((s & 1u) != 0u) ++s;
    atomic_store_explicit(&m->seq, s + 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);

    m->magic = SE64_SKUI_SHM_MAGIC;
    m->version = SE64_SKUI_SHM_VERSION;
    m->flags = st->live_ctx_flags;
    m->updated_ms = now_ms;
    m->smf_toggle_key_dx = st->smf_toggle_key_dx;
    m->smf_freeze_time = st->smf_freeze_time;
    m->smf_blur_bg = st->smf_blur_bg;
    m->smf_theme_id = st->smf_theme_id;
    m->fsmp_enabled = fsmp_on;
    m->fsmp_wind_enabled = fsmp_wind_on;
    m->cbpc_enabled = cbpc_on;
    m->mpf_enabled = mpf_on;
    m->cno_metric = cno_metric;
    m->awww_enabled = awww_on;
    m->engfix_all_on = engfix_all_on;
    m->pw_weight_link = pw_weight_link;
    m->fsmp_wind_strength = fsmp_wind_str;
    m->awww_face_strength = awww_face_str;
    m->priority_level = priority_lvl;
    m->oar_rules_count = oar_rules;
    m->mpf_actors_applied = mpf_applied;
    m->addrlib_entries = addrlib_cnt;
    m->imgui_icons_count = st->imgui_icons_count;
    m->pw_tri_sets = pw_tri_cnt;
    if (pw_morphs) memcpy(m->pw_morphs, pw_morphs, sizeof(m->pw_morphs));
    m->pw_revision = pw_rev;
    m->pw_actor_fid = pw_actor_fid;
    snprintf(m->smf_toggle_key_str, sizeof(m->smf_toggle_key_str), "%.15s", st->smf_toggle_key_str);
    snprintf(m->smf_theme_name, sizeof(m->smf_theme_name), "%.31s", st->smf_theme_name);
    snprintf(m->active_prisma_view, sizeof(m->active_prisma_view), "%.127s", active_view ? active_view : "");
    snprintf(m->status_line, sizeof(m->status_line), "%.255s", status_line ? status_line : "");

    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&m->seq, s + 2u, memory_order_release);
}

static inline void se64_skui_destroy64(Se64SkseUiStore64 *st) {
    if (!st || !st->initialized) return;
    pthread_mutex_lock(&st->mu);
    if (st->shm && st->shm_mapped) {
        munmap(st->shm, SE64_SKUI_SHM_SIZE);
    }
    if (st->shm_fd >= 0) close(st->shm_fd);
    st->shm = NULL;
    st->shm_fd = -1;
    st->shm_mapped = 0u;
    st->initialized = 0u;
    pthread_mutex_unlock(&st->mu);
    pthread_mutex_destroy(&st->mu);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_SKSE_UI_SHM64_H */
