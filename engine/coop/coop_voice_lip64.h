#ifndef SE64_COOP_VOICE_LIP64_H
#define SE64_COOP_VOICE_LIP64_H
/* SE64 Co-op Live Character Lip-Sync (3D Proximity Voice -> Skyrim SE BSFaceGenAnimationData).
 *
 * Pure C11, zero malloc, strictly opt-in (0 syscalls when coop disabled or shm absent).
 * Reads <runDir>/coop-voice-lip.shm ("SEVL" v1, 128 B) written by coop-client-sidecar whenever
 * a nearby remote player speaks, smooths 3-band phoneme envelopes (open / round / fricative),
 * and writes Skyrim SE's native 16-phoneme BSFaceGenKeyframeMultiple on each spawned puppet.
 *
 * Binary-verified GOG 1.6.1179.0 SkyrimSE.exe offsets (ImageBase 0x140000000):
 *   - Actor::GetFaceGenAnimationData()         = vtable + 0x318 (verified 0x1409ebba0, 0x1409e96d0)
 *   - BSFaceGenAnimationData::phenomeKeyFrame  = +0x080 (merged into +0x140 in Update 0x14041dd62)
 *       +0x090: float*   values
 *       +0x098: uint32_t count (must equal 16)
 *       +0x09C: uint8_t  isUpdated (0 = dirty, forces Update() to copy into +0x140)
 *   - BSFaceGenAnimationData::update           = +0x217 (uint8_t, 1 = re-upload face morphs)
 */

#include "coop_active_actor64.h"

#include <fcntl.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SE64_COOP_VOICE_LIP_FILE_NAME      "coop-voice-lip.shm"
#define SE64_COOP_VOICE_LIP_MAX_PATH       512u
#define SE64_COOP_VOICE_LIP_MAGIC          UINT32_C(0x4C564553) /* "SEVL" LE */
#define SE64_COOP_VOICE_LIP_VERSION        UINT32_C(1)
#define SE64_COOP_VOICE_LIP_SIZE           128u
#define SE64_COOP_VOICE_LIP_SLOTS          4u
#define SE64_COOP_VOICE_LIP_RETRY_NS       UINT64_C(1000000000) /* 1 s lazy open retry */
#define SE64_COOP_VOICE_LIP_STALE_NS       UINT64_C(260000000)  /* 260 ms silence timeout */

/* Binary-verified GOG 1.6.1179.0 offsets */
#define SE64_COOP_VT_OFF_GET_FACEGEN_ANIM  0x318u
#define SE64_COOP_OFF_FG_PHENOME_VALUES    0x090u
#define SE64_COOP_OFF_FG_PHENOME_COUNT     0x098u
#define SE64_COOP_OFF_FG_PHENOME_UPDATED   0x09cu
#define SE64_COOP_OFF_FG_DIRTY             0x217u
#define SE64_COOP_FG_PHONEME_COUNT         16u

typedef struct Se64CoopVoiceLipSlotState64 {
    uint64_t last_seen_ms;
    uint64_t last_change_ns;
    uint64_t last_tick_ns;
    float    env_open;
    float    env_round;
    float    env_fric;
    uint8_t  mouth_active;
    uint64_t cached_refr_va;
    uint64_t cached_fg_va;
} Se64CoopVoiceLipSlotState64;

typedef struct Se64CoopVoiceLip64 {
    char                         shm_path[SE64_COOP_VOICE_LIP_MAX_PATH];
    int                          shm_fd;
    const uint8_t               *shm_map;
    uint64_t                     last_open_try_ns;
    uint64_t                     frames_applied;
    uint64_t                     frames_cleared;
    Se64CoopVoiceLipSlotState64  slots[SE64_COOP_VOICE_LIP_SLOTS];
} Se64CoopVoiceLip64;

static inline uint32_t se64_vlip_le32_(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static inline uint64_t se64_vlip_le64_(const uint8_t *p) {
    return (uint64_t)se64_vlip_le32_(p) | ((uint64_t)se64_vlip_le32_(p + 4) << 32);
}

static inline void se64_coop_voice_lip_init64(Se64CoopVoiceLip64 *vl) {
    if (!vl) return;
    memset(vl, 0, sizeof(*vl));
    vl->shm_fd = -1;
}

static inline void se64_coop_voice_lip_close64(Se64CoopVoiceLip64 *vl) {
    if (!vl) return;
    if (vl->shm_map) {
        munmap((void *)vl->shm_map, SE64_COOP_VOICE_LIP_SIZE);
        vl->shm_map = NULL;
    }
    if (vl->shm_fd >= 0) {
        close(vl->shm_fd);
        vl->shm_fd = -1;
    }
}

static inline void se64_coop_voice_lip_set_path64(Se64CoopVoiceLip64 *vl, const char *path) {
    if (!vl) return;
    se64_coop_voice_lip_close64(vl);
    vl->shm_path[0] = '\0';
    vl->last_open_try_ns = 0u;
    if (!path || path[0] == '\0') return;
    size_t n = strlen(path);
    if (n >= sizeof(vl->shm_path)) n = sizeof(vl->shm_path) - 1u;
    memcpy(vl->shm_path, path, n);
    vl->shm_path[n] = '\0';
}

static inline int se64_vlip_try_open_(Se64CoopVoiceLip64 *vl, uint64_t now_ns) {
    if (vl->shm_map) return 1;
    if (vl->shm_path[0] == '\0') return 0;
    if (vl->last_open_try_ns != 0u && now_ns >= vl->last_open_try_ns &&
        (now_ns - vl->last_open_try_ns) < SE64_COOP_VOICE_LIP_RETRY_NS) {
        return 0;
    }
    vl->last_open_try_ns = now_ns;
    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int fd = open(vl->shm_path, flags);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < SE64_COOP_VOICE_LIP_SIZE) {
        close(fd);
        return 0;
    }
    void *m = mmap(NULL, SE64_COOP_VOICE_LIP_SIZE, PROT_READ, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) {
        close(fd);
        return 0;
    }
    vl->shm_fd  = fd;
    vl->shm_map = (const uint8_t *)m;
    return 1;
}

static inline uint64_t se64_vlip_resolve_facegen_(SeCpu *c,
                                                  Se64CoopVoiceLipSlotState64 *st,
                                                  uint64_t refr_va) {
    if (!c || !st || !refr_va) return 0u;
    if (st->cached_refr_va == refr_va && st->cached_fg_va != 0u) {
        /* Quick sanity check that count is still 16 before using cached pointer */
        uint32_t cnt = 0u;
        if (se64_wh_try_load_u32(c, st->cached_fg_va + SE64_COOP_OFF_FG_PHENOME_COUNT, &cnt) &&
            cnt == SE64_COOP_FG_PHONEME_COUNT) {
            return st->cached_fg_va;
        }
        st->cached_fg_va = 0u;
    }
    uint64_t vt_va = 0u, fn_va = 0u;
    if (!se64_wh_try_load_u64(c, refr_va, &vt_va) || !vt_va) return 0u;
    if (!se64_wh_try_load_u64(c, vt_va + SE64_COOP_VT_OFF_GET_FACEGEN_ANIM, &fn_va) || !fn_va) {
        return 0u;
    }
    Se64CoopWin64Call64 call;
    memset(&call, 0, sizeof(call));
    call.va        = fn_va;
    call.arg_count = 1u;
    call.iargs[0]  = refr_va;
    uint64_t fg_va = 0u;
    if (se64_coop_guest_call64(c, &call, &fg_va) != SE64_WH_OK || !fg_va) {
        return 0u;
    }
    st->cached_refr_va = refr_va;
    st->cached_fg_va   = fg_va;
    return fg_va;
}

static inline int se64_vlip_write_phonemes_(SeCpu *c, uint64_t fg_va, const float ph[16]) {
    if (!c || !fg_va || !ph) return 0;
    uint64_t vals_va = 0u;
    uint32_t count = 0u;
    if (!se64_wh_try_load_u64(c, fg_va + SE64_COOP_OFF_FG_PHENOME_VALUES, &vals_va) || !vals_va) {
        return 0;
    }
    if (!se64_wh_try_load_u32(c, fg_va + SE64_COOP_OFF_FG_PHENOME_COUNT, &count) ||
        count != SE64_COOP_FG_PHONEME_COUNT) {
        return 0;
    }
    for (uint32_t i = 0u; i < SE64_COOP_FG_PHONEME_COUNT; ++i) {
        float w = ph[i];
        if (!isfinite(w) || w < 0.0f) w = 0.0f;
        if (w > 1.0f) w = 1.0f;
        uint32_t bits = 0u;
        memcpy(&bits, &w, 4u);
        if (!se64_coop_try_store_u32(c, vals_va + (uint64_t)i * 4u, bits)) {
            return 0;
        }
    }
    (void)se64_coop_try_store_u8(c, fg_va + SE64_COOP_OFF_FG_PHENOME_UPDATED, 0u);
    (void)se64_coop_try_store_u8(c, fg_va + SE64_COOP_OFF_FG_DIRTY, 1u);
    return 1;
}

static inline float se64_vlip_smooth_(float cur, float target, float dt_s) {
    float tau = (target > cur) ? 0.035f : 0.115f;
    float a = dt_s / (tau + dt_s);
    if (a < 0.0f) a = 0.0f;
    if (a > 1.0f) a = 1.0f;
    return cur + a * (target - cur);
}

static inline void se64_vlip_build_phonemes_(float open, float round, float fric, float out[16]) {
    memset(out, 0, 16u * sizeof(float));
    float big = (open > 0.35f) ? ((open - 0.35f) * 1.15f) : 0.0f;
    if (big > 1.0f) big = 1.0f;
    out[0]  = open * 0.85f;                      /* Aah */
    out[1]  = big;                               /* BigAah */
    out[3]  = fric * 0.65f;                      /* ChJSh */
    out[4]  = fric * 0.25f;                      /* DST */
    out[5]  = open * (1.0f - round) * 0.35f;     /* Eee */
    out[6]  = open * 0.30f;                      /* Eh */
    out[7]  = fric * 0.85f;                      /* FV */
    out[11] = round * 0.75f;                     /* Oh */
    out[12] = round * 0.85f;                     /* OohQ */
    out[14] = fric * 0.30f;                      /* Th */
    out[15] = round * 0.55f;                     /* W */
}

/* Per-frame lip-sync tick for all active remote player puppets. */
static inline void se64_coop_voice_lip_tick64(Se64CoopVoiceLip64 *vl,
                                              SeCpu *c,
                                              const Se64CoopActiveWorld64 *act,
                                              uint64_t now_ns) {
    if (!vl || !c || !c->dispatch || !act || !act->enabled) return;
    if (!se64_vlip_try_open_(vl, now_ns)) return;

    const uint8_t *m = vl->shm_map;
    if (se64_vlip_le32_(m + 0u) != SE64_COOP_VOICE_LIP_MAGIC ||
        se64_vlip_le32_(m + 4u) != SE64_COOP_VOICE_LIP_VERSION) {
        return;
    }

    for (uint32_t slot = 0u; slot < SE64_COOP_VOICE_LIP_SLOTS && slot < SE64_COOP_MAX_REMOTE_PLAYERS; ++slot) {
        const Se64CoopActivePuppet64 *p = &act->puppets[slot];
        Se64CoopVoiceLipSlotState64 *st = &vl->slots[slot];
        if (!p->active || !p->refr_va) {
            st->env_open = st->env_round = st->env_fric = 0.0f;
            st->mouth_active = 0u;
            st->cached_refr_va = 0u;
            st->cached_fg_va = 0u;
            continue;
        }

        const uint8_t *rec = m + 32u + (size_t)slot * 24u;
        uint64_t upd_ms = se64_vlip_le64_(rec + 0u);
        uint8_t  spk    = rec[12];
        uint8_t  open_b = rec[14];
        uint8_t  rnd_b  = rec[15];
        uint8_t  frc_b  = rec[16];

        if (upd_ms != st->last_seen_ms) {
            st->last_seen_ms   = upd_ms;
            st->last_change_ns = now_ns;
        }

        int fresh = (upd_ms != 0u && st->last_change_ns != 0u &&
                     now_ns >= st->last_change_ns &&
                     (now_ns - st->last_change_ns) <= SE64_COOP_VOICE_LIP_STALE_NS &&
                     spk != 0u);

        float tgt_open  = fresh ? ((float)open_b / 255.0f) : 0.0f;
        float tgt_round = fresh ? ((float)rnd_b  / 255.0f) : 0.0f;
        float tgt_fric  = fresh ? ((float)frc_b  / 255.0f) : 0.0f;

        float dt_s = 0.016f;
        if (st->last_tick_ns != 0u && now_ns > st->last_tick_ns) {
            dt_s = (float)(now_ns - st->last_tick_ns) * 1.0e-9f;
            if (dt_s < 0.001f) dt_s = 0.001f;
            if (dt_s > 0.250f) dt_s = 0.250f;
        }
        st->last_tick_ns = now_ns;

        st->env_open  = se64_vlip_smooth_(st->env_open,  tgt_open,  dt_s);
        st->env_round = se64_vlip_smooth_(st->env_round, tgt_round, dt_s);
        st->env_fric  = se64_vlip_smooth_(st->env_fric,  tgt_fric,  dt_s);

        int nonzero = (st->env_open > 0.012f || st->env_round > 0.012f || st->env_fric > 0.012f);
        if (!nonzero && !st->mouth_active) {
            continue;
        }

        uint64_t fg_va = se64_vlip_resolve_facegen_(c, st, p->refr_va);
        if (!fg_va) continue;

        float ph[16];
        if (nonzero) {
            se64_vlip_build_phonemes_(st->env_open, st->env_round, st->env_fric, ph);
            if (se64_vlip_write_phonemes_(c, fg_va, ph)) {
                st->mouth_active = 1u;
                ++vl->frames_applied;
            }
        } else {
            memset(ph, 0, sizeof(ph));
            if (se64_vlip_write_phonemes_(c, fg_va, ph)) {
                st->env_open = st->env_round = st->env_fric = 0.0f;
                st->mouth_active = 0u;
                ++vl->frames_cleared;
            }
        }
    }
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_COOP_VOICE_LIP64_H */
