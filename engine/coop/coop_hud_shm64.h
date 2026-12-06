#ifndef SE64_COOP_HUD_SHM64_H
#define SE64_COOP_HUD_SHM64_H
/* SE64 Co-op Lock-Free Shared-Memory HUD & Command Bridge (C11).
 *
 * Pure C11, zero external libraries, zero dynamic heap allocation.
 * Portable fixed-layout little-endian POD shared memory usable by BOTH:
 *   - Android Java UI (`CoopShmBridge.java` via `FileChannel.map` + `ByteOrder.LITTLE_ENDIAN`)
 *   - Linux SDL / headless C clients
 *
 * Files in `<runDir>`:
 *   - `coop-hud.shm`: Engine -> UI (4096-byte seqlock-protected `Se64CoopHudShm`)
 *   - `coop-cmd.shm`: UI -> Engine (4096-byte lock-free SPSC ring `Se64CoopCmdShm`)
 *
 * Opt-in contract: neither file is created or mapped when `$R/se64.coop` is absent.
 */

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- ABI constants */

#define SE64_COOP_SHM_MAGIC          UINT32_C(0x5345434F) /* 'SECO' */
#define SE64_COOP_SHM_VERSION        UINT32_C(1)
#define SE64_COOP_SHM_KIND_HUD       UINT32_C(1)
#define SE64_COOP_SHM_KIND_CMD       UINT32_C(2)
#define SE64_COOP_HUD_SHM_SIZE       4096u
#define SE64_COOP_CMD_SHM_SIZE       4096u

#define SE64_COOP_HUD_FILE_NAME      "coop-hud.shm"
#define SE64_COOP_CMD_FILE_NAME      "coop-cmd.shm"

#define SE64_COOP_HUD_MAX_MEMBERS    4u
#define SE64_COOP_HUD_WORLD_CAP      64u
#define SE64_COOP_HUD_ERROR_CAP      128u
#define SE64_COOP_HUD_NAME_CAP       25u
#define SE64_COOP_HUD_NPC_NAME_CAP   65u
#define SE64_COOP_HUD_SUBTITLE_CAP   256u
#define SE64_COOP_HUD_MAX_CHOICES    12u
#define SE64_COOP_HUD_CHOICE_CAP     128u
#define SE64_COOP_HUD_CHAT_RING      8u
#define SE64_COOP_HUD_CHAT_TEXT_CAP  160u
#define SE64_COOP_HUD_SLOT_NONE      0xFFu
#define SE64_COOP_HUD_NO_PICK        (-1)
#define SE64_COOP_HUD_READ_RETRIES   64u
#define SE64_COOP_HUD_HP_UNKNOWN     0xFFu
#define SE64_COOP_HUD_DIST_UNKNOWN   0xFFFFu

/* Bitflags for Se64CoopHudMember.status_flags (0 when written by legacy writer). */
#define SE64_COOP_MFLAG_HAS_TELEMETRY UINT8_C(0x01)
#define SE64_COOP_MFLAG_SAME_CELL     UINT8_C(0x02)
#define SE64_COOP_MFLAG_IN_INTERIOR   UINT8_C(0x04)
#define SE64_COOP_MFLAG_IN_DIALOGUE   UINT8_C(0x08)
#define SE64_COOP_MFLAG_WEAPON_DRAWN  UINT8_C(0x10)
#define SE64_COOP_MFLAG_SNEAKING      UINT8_C(0x20)
#define SE64_COOP_MFLAG_HAS_DISTANCE  UINT8_C(0x40)

#define SE64_COOP_CMD_RING_CAP       16u
#define SE64_COOP_CMD_RING_MASK      (SE64_COOP_CMD_RING_CAP - 1u)
#define SE64_COOP_CMD_TEXT_CAP       160u

/* ------------------------------------------------------------------------- enums */

enum Se64CoopConnState {
    SE64_COOP_CONN_DISABLED   = 0u,
    SE64_COOP_CONN_CONNECTING = 1u,
    SE64_COOP_CONN_CONNECTED  = 2u,
    SE64_COOP_CONN_ERROR      = 3u
};

enum Se64CoopMemberRole {
    SE64_COOP_ROLE_NONE      = 0u,
    SE64_COOP_ROLE_CLIENT    = 1u,
    SE64_COOP_ROLE_AUTHORITY = 2u,
    SE64_COOP_ROLE_WORLDHOST = 3u
};

enum Se64CoopWipeAction {
    SE64_COOP_WIPE_NONE              = 0u,
    SE64_COOP_WIPE_RESPAWN_INN       = 1u,
    SE64_COOP_WIPE_RELOAD_CHECKPOINT = 2u
};

enum Se64CoopCmdKind {
    SE64_COOP_CMD_NONE              = 0u,
    SE64_COOP_CMD_SEND_CHAT         = 1u, /* text = UTF-8 chat line */
    SE64_COOP_CMD_BG3_VOTE          = 2u, /* arg0 = choice_idx (0..11 or -1), arg1 = dlg_session_id */
    SE64_COOP_CMD_BG3_LISTEN_TOGGLE = 3u, /* arg0 = 0 (hide) | 1 (listen) */
    SE64_COOP_CMD_GIVE_UP           = 4u, /* bleedout give-up request */
    SE64_COOP_CMD_LEAVE_COOP        = 5u, /* clean disconnect from co-op session */
    SE64_COOP_CMD_GIVE_ITEM         = 6u, /* arg0 = count (>0), arg1 = form_id, flags = target_player_id, text = item_name */
    SE64_COOP_CMD_FOLLOW_GROUP      = 7u, /* follow party leader through load door / leash cell */
    SE64_COOP_CMD_SAVE_CHECKPOINT   = 8u, /* authority: save clean checkpoint .ess & upload snapshot */
    SE64_COOP_CMD_REVIVE_ALLY       = 9u, /* arg1 = target_player_id (0 = auto-pick nearest downed ally) */
    SE64_COOP_CMD_TELEPORT_TO_PLAYER = 10u, /* arg1 = target_player_id (0 = auto-pick first remote partner) */
    SE64_COOP_CMD_OPEN_NATIVE_MENU   = 11u, /* open native Skyrim MessageBoxMenu Co-op menu */
    SE64_COOP_CMD_INTERACT_PARTNER   = 12u  /* in-world A/E: revive nearby downed ally OR crosshair partner menu */
};

/* ------------------------------------------------------------------------- POD structs */

typedef struct Se64CoopHudMember {
    uint32_t player_id;
    uint16_t rtt_ms;
    uint8_t  slot;                         /* 0..3 */
    uint8_t  downed;                       /* 0 | 1 */
    uint8_t  role;                         /* Se64CoopMemberRole */
    uint8_t  online;                       /* 0 | 1 */
    uint8_t  health_pct;                   /* 0..100 when HAS_TELEMETRY; 255 = unknown */
    uint8_t  status_flags;                 /* SE64_COOP_MFLAG_* bitmask */
    char     name[SE64_COOP_HUD_NAME_CAP]; /* NUL-terminated UTF-8 */
    uint8_t  bearing_octant;               /* 0=unknown, 1..8 = N/NE/E/SE/S/SW/W/NW rel to local yaw */
    uint16_t distance_m;                   /* meters when HAS_DISTANCE; 0xFFFF = unknown */
} Se64CoopHudMember;

typedef struct Se64CoopHudChoice {
    char    prompt[SE64_COOP_HUD_CHOICE_CAP]; /* NUL-terminated UTF-8 */
    uint8_t said_before;                      /* 0 | 1 */
    uint8_t vote_mask;                        /* bit (1u << slot) for slots 0..3 */
    uint8_t pad[2];
} Se64CoopHudChoice;

typedef struct Se64CoopHudChatMsg {
    uint32_t seq;                                   /* 1-based monotonic seq; 0 = empty */
    uint32_t sender_id;
    char     sender_name[SE64_COOP_HUD_NAME_CAP];   /* NUL-terminated UTF-8 */
    uint8_t  pad0[3];
    char     text[SE64_COOP_HUD_CHAT_TEXT_CAP];     /* NUL-terminated UTF-8 */
} Se64CoopHudChatMsg;

typedef struct Se64CoopHudPayload {
    /* Connection & party summary */
    uint32_t          conn_state;
    uint32_t          local_player_id;
    uint32_t          authority_id;
    uint16_t          rtt_ms;
    uint8_t           local_slot;
    uint8_t           online_count;
    char              world_name[SE64_COOP_HUD_WORLD_CAP];
    char              error_text[SE64_COOP_HUD_ERROR_CAP];
    Se64CoopHudMember members[SE64_COOP_HUD_MAX_MEMBERS];

    /* Leash state */
    uint8_t           leash_active;
    uint8_t           leash_frozen_view;
    uint16_t          leash_warning_seconds;

    /* Downed / Revive / Pending grants */
    uint8_t           local_downed;
    uint8_t           party_wipe_action;
    uint16_t          bleedout_seconds_left;
    uint32_t          pending_grants;

    /* BG3 shared dialogue panel state */
    uint32_t          dlg_session_id;
    uint8_t           dlg_active;
    uint8_t           dlg_is_speaker;
    uint8_t           dlg_is_listening;
    uint8_t           dlg_choice_count;
    int32_t           dlg_picked_idx;
    char              dlg_speaker_name[SE64_COOP_HUD_NAME_CAP];
    uint8_t           dlg_pad0[3];
    char              dlg_npc_name[SE64_COOP_HUD_NPC_NAME_CAP];
    uint8_t           dlg_pad1[3];
    char              dlg_subtitle[SE64_COOP_HUD_SUBTITLE_CAP];
    Se64CoopHudChoice dlg_choices[SE64_COOP_HUD_MAX_CHOICES];

    /* Chat ring (last 8 messages, oldest -> newest in chat_ring[0..chat_count-1]) */
    uint32_t           chat_total_seq;
    uint32_t           chat_count;
    Se64CoopHudChatMsg chat_ring[SE64_COOP_HUD_CHAT_RING];
} Se64CoopHudPayload;

typedef struct Se64CoopHudShm {
    uint32_t          magic;
    uint32_t          version;
    uint32_t          struct_kind;
    uint32_t          struct_size;
    _Atomic uint32_t  seq;          /* even = stable, odd = writer active */
    uint32_t          reserved0;
    uint64_t          updated_ms;
    Se64CoopHudPayload payload;
    /* Backward-compatible extension inside former reserved_tail[160] (offsets 3936..4095). */
    uint8_t           join_offer_active;                     /* @ 3936: 0 | 1 */
    uint8_t           join_offer_pad0[3];                    /* @ 3937 */
    uint32_t          join_offer_cell_id;                    /* @ 3940 */
    char              join_offer_lead_name[SE64_COOP_HUD_NAME_CAP]; /* @ 3944 (25 B) */
    uint8_t           join_offer_pad1[3];                    /* @ 3969 */
    uint32_t          snapshot_rev;                          /* @ 3972 */
    uint32_t          revive_target_id;                      /* @ 3976: active revive channel target pid (0=idle) */
    uint8_t           revive_progress_pct;                   /* @ 3980: 0..100 */
    uint8_t           revive_pad[3];                         /* @ 3981..3983 */
    uint8_t           reserved_tail[112];                    /* @ 3984..4095 */
} Se64CoopHudShm;

typedef struct Se64CoopCmdEntry {
    uint32_t kind;
    int32_t  arg0;
    uint32_t arg1;
    uint32_t flags;
    char     text[SE64_COOP_CMD_TEXT_CAP];
} Se64CoopCmdEntry;

typedef struct Se64CoopCmdShm {
    uint32_t         magic;
    uint32_t         version;
    uint32_t         struct_kind;
    uint32_t         struct_size;
    _Atomic uint32_t head;          /* consumer index (engine) */
    _Atomic uint32_t tail;          /* producer index (UI) */
    uint32_t         capacity;      /* SE64_COOP_CMD_RING_CAP (16) */
    uint32_t         dropped_count;
    Se64CoopCmdEntry entries[SE64_COOP_CMD_RING_CAP];
    uint8_t          reserved_tail[1248];
} Se64CoopCmdShm;

/* ------------------------------------------------------------------------- ABI layout invariants */

_Static_assert(sizeof(Se64CoopHudMember)  == 40u,   "Se64CoopHudMember ABI size");
_Static_assert(offsetof(Se64CoopHudMember, health_pct)   == 10u, "HudMember.health_pct offset");
_Static_assert(offsetof(Se64CoopHudMember, status_flags) == 11u, "HudMember.status_flags offset");
_Static_assert(offsetof(Se64CoopHudMember, name)         == 12u, "HudMember.name offset");
_Static_assert(offsetof(Se64CoopHudMember, bearing_octant) == 37u, "HudMember.bearing_octant offset");
_Static_assert(offsetof(Se64CoopHudMember, distance_m)   == 38u, "HudMember.distance_m offset");
_Static_assert(sizeof(Se64CoopHudChoice)  == 132u,  "Se64CoopHudChoice ABI size");
_Static_assert(sizeof(Se64CoopHudChatMsg) == 196u,  "Se64CoopHudChatMsg ABI size");
_Static_assert(sizeof(Se64CoopHudPayload) == 3904u, "Se64CoopHudPayload ABI size");
_Static_assert(sizeof(Se64CoopHudShm)     == 4096u, "Se64CoopHudShm ABI size");
_Static_assert(sizeof(Se64CoopCmdEntry)   == 176u,  "Se64CoopCmdEntry ABI size");
_Static_assert(sizeof(Se64CoopCmdShm)     == 4096u, "Se64CoopCmdShm ABI size");

_Static_assert(offsetof(Se64CoopHudShm, seq)        == 16u, "HudShm.seq offset");
_Static_assert(offsetof(Se64CoopHudShm, updated_ms) == 24u, "HudShm.updated_ms offset");
_Static_assert(offsetof(Se64CoopHudShm, payload)    == 32u, "HudShm.payload offset");
_Static_assert(offsetof(Se64CoopHudShm, join_offer_active)    == 3936u, "HudShm.join_offer_active offset");
_Static_assert(offsetof(Se64CoopHudShm, join_offer_cell_id)   == 3940u, "HudShm.join_offer_cell_id offset");
_Static_assert(offsetof(Se64CoopHudShm, join_offer_lead_name) == 3944u, "HudShm.join_offer_lead_name offset");
_Static_assert(offsetof(Se64CoopHudShm, snapshot_rev)         == 3972u, "HudShm.snapshot_rev offset");
_Static_assert(offsetof(Se64CoopHudShm, revive_target_id)     == 3976u, "HudShm.revive_target_id offset");
_Static_assert(offsetof(Se64CoopHudShm, revive_progress_pct)  == 3980u, "HudShm.revive_progress_pct offset");

_Static_assert(offsetof(Se64CoopHudPayload, world_name)        == 16u,   "world_name offset");
_Static_assert(offsetof(Se64CoopHudPayload, error_text)        == 80u,   "error_text offset");
_Static_assert(offsetof(Se64CoopHudPayload, members)           == 208u,  "members offset");
_Static_assert(offsetof(Se64CoopHudPayload, leash_active)      == 368u,  "leash_active offset");
_Static_assert(offsetof(Se64CoopHudPayload, local_downed)      == 372u,  "local_downed offset");
_Static_assert(offsetof(Se64CoopHudPayload, pending_grants)    == 376u,  "pending_grants offset");
_Static_assert(offsetof(Se64CoopHudPayload, dlg_session_id)    == 380u,  "dlg_session_id offset");
_Static_assert(offsetof(Se64CoopHudPayload, dlg_active)        == 384u,  "dlg_active offset");
_Static_assert(offsetof(Se64CoopHudPayload, dlg_picked_idx)    == 388u,  "dlg_picked_idx offset");
_Static_assert(offsetof(Se64CoopHudPayload, dlg_speaker_name)  == 392u,  "dlg_speaker_name offset");
_Static_assert(offsetof(Se64CoopHudPayload, dlg_npc_name)      == 420u,  "dlg_npc_name offset");
_Static_assert(offsetof(Se64CoopHudPayload, dlg_subtitle)      == 488u,  "dlg_subtitle offset");
_Static_assert(offsetof(Se64CoopHudPayload, dlg_choices)       == 744u,  "dlg_choices offset");
_Static_assert(offsetof(Se64CoopHudPayload, chat_total_seq)    == 2328u, "chat_total_seq offset");
_Static_assert(offsetof(Se64CoopHudPayload, chat_count)        == 2332u, "chat_count offset");
_Static_assert(offsetof(Se64CoopHudPayload, chat_ring)         == 2336u, "chat_ring offset");

_Static_assert(offsetof(Se64CoopCmdShm, head)          == 16u, "CmdShm.head offset");
_Static_assert(offsetof(Se64CoopCmdShm, tail)          == 20u, "CmdShm.tail offset");
_Static_assert(offsetof(Se64CoopCmdShm, capacity)      == 24u, "CmdShm.capacity offset");
_Static_assert(offsetof(Se64CoopCmdShm, dropped_count) == 28u, "CmdShm.dropped_count offset");
_Static_assert(offsetof(Se64CoopCmdShm, entries)       == 32u, "CmdShm.entries offset");

/* ------------------------------------------------------------------------- string helpers */

/* Copy UTF-8 string into fixed buffer, stripping ASCII control characters (<0x20, 0x7F)
 * and avoiding splits inside multi-byte UTF-8 sequences. Always NUL-terminates. */
static inline void se64_coop_shm_copy_utf8(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t max_out = cap - 1u;
    size_t out = 0u;
    for (size_t i = 0u; src[i] != '\0' && out < max_out; ++i) {
        unsigned char b = (unsigned char)src[i];
        if (b < 0x20u || b == 0x7Fu) {
            if (b == '\t' || b == '\n' || b == '\r') {
                dst[out++] = ' ';
            }
            continue;
        }
        dst[out++] = (char)b;
    }
    /* Trim trailing incomplete UTF-8 multi-byte sequence if truncated. */
    if (out > 0u && ((unsigned char)dst[out - 1u] & 0x80u) != 0u) {
        size_t start = out - 1u;
        while (start > 0u && (((unsigned char)dst[start] & 0xC0u) == 0x80u)) {
            --start;
        }
        unsigned char lead = (unsigned char)dst[start];
        size_t need = 1u;
        if ((lead & 0xE0u) == 0xC0u)      need = 2u;
        else if ((lead & 0xF0u) == 0xE0u) need = 3u;
        else if ((lead & 0xF8u) == 0xF0u) need = 4u;
        else                              need = 0u; /* orphan continuation/invalid */
        if (need == 0u || (out - start) < need) {
            out = start;
        }
    }
    dst[out] = '\0';
    if (out + 1u < cap) {
        memset(dst + out + 1u, 0, cap - out - 1u);
    }
}

/* ------------------------------------------------------------------------- HUD seqlock API */

static inline void se64_coop_hud_payload_reset(Se64CoopHudPayload *p) {
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->local_slot = SE64_COOP_HUD_SLOT_NONE;
    p->dlg_picked_idx = SE64_COOP_HUD_NO_PICK;
    for (unsigned i = 0u; i < SE64_COOP_HUD_MAX_MEMBERS; ++i) {
        p->members[i].health_pct = (uint8_t)SE64_COOP_HUD_HP_UNKNOWN;
        p->members[i].distance_m = (uint16_t)SE64_COOP_HUD_DIST_UNKNOWN;
    }
}

static inline void se64_coop_hud_shm_init(Se64CoopHudShm *shm) {
    if (!shm) return;
    memset(shm, 0, sizeof(*shm));
    shm->magic       = SE64_COOP_SHM_MAGIC;
    shm->version     = SE64_COOP_SHM_VERSION;
    shm->struct_kind = SE64_COOP_SHM_KIND_HUD;
    shm->struct_size = SE64_COOP_HUD_SHM_SIZE;
    se64_coop_hud_payload_reset(&shm->payload);
    atomic_store_explicit(&shm->seq, 0u, memory_order_release);
}

static inline int se64_coop_hud_shm_header_valid(const Se64CoopHudShm *shm) {
    return shm != NULL
        && shm->magic       == SE64_COOP_SHM_MAGIC
        && shm->version     == SE64_COOP_SHM_VERSION
        && shm->struct_kind == SE64_COOP_SHM_KIND_HUD
        && shm->struct_size == SE64_COOP_HUD_SHM_SIZE;
}

/* Single-writer seqlock publish (with backward-compatible tail extension + revive channel). */
static inline int se64_coop_hud_shm_write_ext2(
    Se64CoopHudShm *shm, const Se64CoopHudPayload *src, uint64_t now_ms,
    uint8_t join_offer_active, uint32_t join_offer_cell_id,
    const char *join_offer_lead_name, uint32_t snapshot_rev,
    uint32_t revive_target_id, uint8_t revive_progress_pct
) {
    if (!shm || !src) return 0;
    if (!se64_coop_hud_shm_header_valid(shm)) {
        se64_coop_hud_shm_init(shm);
    }
    uint32_t s = atomic_load_explicit(&shm->seq, memory_order_relaxed);
    if ((s & 1u) != 0u) {
        s += 1u; /* recover cleanly from an interrupted prior writer */
    }
    atomic_store_explicit(&shm->seq, s + 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);

    shm->updated_ms = now_ms;
    memcpy(&shm->payload, src, sizeof(Se64CoopHudPayload));
    shm->join_offer_active  = join_offer_active ? 1u : 0u;
    shm->join_offer_cell_id = join_offer_cell_id;
    se64_coop_shm_copy_utf8(shm->join_offer_lead_name, sizeof(shm->join_offer_lead_name),
                            join_offer_lead_name ? join_offer_lead_name : "");
    shm->snapshot_rev        = snapshot_rev;
    shm->revive_target_id    = revive_target_id;
    shm->revive_progress_pct = (revive_progress_pct > 100u) ? 100u : revive_progress_pct;

    /* Enforce hard NUL-termination & bounds inside the shared snapshot. */
    shm->payload.world_name[SE64_COOP_HUD_WORLD_CAP - 1u] = '\0';
    shm->payload.error_text[SE64_COOP_HUD_ERROR_CAP - 1u] = '\0';
    if (shm->payload.online_count > SE64_COOP_HUD_MAX_MEMBERS) {
        shm->payload.online_count = (uint8_t)SE64_COOP_HUD_MAX_MEMBERS;
    }
    for (unsigned i = 0u; i < SE64_COOP_HUD_MAX_MEMBERS; ++i) {
        Se64CoopHudMember *m = &shm->payload.members[i];
        m->name[SE64_COOP_HUD_NAME_CAP - 1u] = '\0';
        if ((m->status_flags & SE64_COOP_MFLAG_HAS_TELEMETRY) != 0u &&
            m->health_pct != SE64_COOP_HUD_HP_UNKNOWN && m->health_pct > 100u) {
            m->health_pct = 100u;
        }
    }
    if (shm->payload.dlg_choice_count > SE64_COOP_HUD_MAX_CHOICES) {
        shm->payload.dlg_choice_count = (uint8_t)SE64_COOP_HUD_MAX_CHOICES;
    }
    shm->payload.dlg_speaker_name[SE64_COOP_HUD_NAME_CAP - 1u] = '\0';
    shm->payload.dlg_npc_name[SE64_COOP_HUD_NPC_NAME_CAP - 1u] = '\0';
    shm->payload.dlg_subtitle[SE64_COOP_HUD_SUBTITLE_CAP - 1u] = '\0';
    for (unsigned i = 0u; i < SE64_COOP_HUD_MAX_CHOICES; ++i) {
        shm->payload.dlg_choices[i].prompt[SE64_COOP_HUD_CHOICE_CAP - 1u] = '\0';
        shm->payload.dlg_choices[i].vote_mask &= 0x0Fu;
    }
    if (shm->payload.chat_count > SE64_COOP_HUD_CHAT_RING) {
        shm->payload.chat_count = SE64_COOP_HUD_CHAT_RING;
    }
    for (unsigned i = 0u; i < SE64_COOP_HUD_CHAT_RING; ++i) {
        shm->payload.chat_ring[i].sender_name[SE64_COOP_HUD_NAME_CAP - 1u] = '\0';
        shm->payload.chat_ring[i].text[SE64_COOP_HUD_CHAT_TEXT_CAP - 1u] = '\0';
    }

    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&shm->seq, s + 2u, memory_order_release);
    return 1;
}

static inline int se64_coop_hud_shm_write_ext(
    Se64CoopHudShm *shm, const Se64CoopHudPayload *src, uint64_t now_ms,
    uint8_t join_offer_active, uint32_t join_offer_cell_id,
    const char *join_offer_lead_name, uint32_t snapshot_rev
) {
    return se64_coop_hud_shm_write_ext2(shm, src, now_ms,
                                        join_offer_active, join_offer_cell_id,
                                        join_offer_lead_name, snapshot_rev, 0u, 0u);
}

static inline int se64_coop_hud_shm_write(
    Se64CoopHudShm *shm, const Se64CoopHudPayload *src, uint64_t now_ms
) {
    return se64_coop_hud_shm_write_ext2(shm, src, now_ms, 0u, 0u, NULL, 0u, 0u, 0u);
}

/* Lock-free seqlock snapshot reader.
 * Returns: 1 = consistent snapshot copied, 0 = writer busy/retries exhausted, -1 = invalid header/args. */
static inline int se64_coop_hud_shm_read(
    const Se64CoopHudShm *shm,
    Se64CoopHudPayload *dst,
    uint64_t *out_updated_ms,
    uint32_t *out_seq
) {
    if (!shm || !dst || !se64_coop_hud_shm_header_valid(shm)) return -1;
    for (unsigned attempt = 0u; attempt < SE64_COOP_HUD_READ_RETRIES; ++attempt) {
        uint32_t s1 = atomic_load_explicit(&shm->seq, memory_order_acquire);
        if ((s1 & 1u) != 0u) continue;
        uint64_t ts = shm->updated_ms;
        memcpy(dst, &shm->payload, sizeof(Se64CoopHudPayload));
        atomic_thread_fence(memory_order_acquire);
        uint32_t s2 = atomic_load_explicit(&shm->seq, memory_order_acquire);
        if (s1 == s2) {
            if (out_updated_ms) *out_updated_ms = ts;
            if (out_seq)        *out_seq        = s1;
            return 1;
        }
    }
    return 0;
}

/* Append a chat line to the payload's 8-entry rolling chat ring (oldest at [0], newest at [chat_count-1]). */
static inline uint32_t se64_coop_hud_push_chat(
    Se64CoopHudPayload *p,
    uint32_t sender_id,
    const char *sender_name,
    const char *text
) {
    if (!p) return 0u;
    uint32_t next_seq = p->chat_total_seq + 1u;
    if (next_seq == 0u) next_seq = 1u;
    p->chat_total_seq = next_seq;
    if (p->chat_count >= SE64_COOP_HUD_CHAT_RING) {
        memmove(&p->chat_ring[0], &p->chat_ring[1],
                (SE64_COOP_HUD_CHAT_RING - 1u) * sizeof(Se64CoopHudChatMsg));
        p->chat_count = SE64_COOP_HUD_CHAT_RING;
    } else {
        p->chat_count += 1u;
    }
    Se64CoopHudChatMsg *slot = &p->chat_ring[p->chat_count - 1u];
    memset(slot, 0, sizeof(*slot));
    slot->seq = next_seq;
    slot->sender_id = sender_id;
    se64_coop_shm_copy_utf8(slot->sender_name, sizeof(slot->sender_name), sender_name);
    se64_coop_shm_copy_utf8(slot->text, sizeof(slot->text), text);
    return next_seq;
}

/* ------------------------------------------------------------------------- Command SPSC ring API */

static inline void se64_coop_cmd_shm_init(Se64CoopCmdShm *shm) {
    if (!shm) return;
    memset(shm, 0, sizeof(*shm));
    shm->magic       = SE64_COOP_SHM_MAGIC;
    shm->version     = SE64_COOP_SHM_VERSION;
    shm->struct_kind = SE64_COOP_SHM_KIND_CMD;
    shm->struct_size = SE64_COOP_CMD_SHM_SIZE;
    shm->capacity    = SE64_COOP_CMD_RING_CAP;
    atomic_store_explicit(&shm->head, 0u, memory_order_release);
    atomic_store_explicit(&shm->tail, 0u, memory_order_release);
}

static inline int se64_coop_cmd_shm_header_valid(const Se64CoopCmdShm *shm) {
    return shm != NULL
        && shm->magic       == SE64_COOP_SHM_MAGIC
        && shm->version     == SE64_COOP_SHM_VERSION
        && shm->struct_kind == SE64_COOP_SHM_KIND_CMD
        && shm->struct_size == SE64_COOP_CMD_SHM_SIZE
        && shm->capacity    == SE64_COOP_CMD_RING_CAP;
}

/* Producer push (UI -> Engine).
 * Returns: 1 = pushed, 0 = ring full (dropped_count incremented), -1 = invalid header/args. */
static inline int se64_coop_cmd_shm_push(Se64CoopCmdShm *shm, const Se64CoopCmdEntry *cmd) {
    if (!shm || !cmd || !se64_coop_cmd_shm_header_valid(shm)) return -1;
    uint32_t t = atomic_load_explicit(&shm->tail, memory_order_relaxed);
    uint32_t h = atomic_load_explicit(&shm->head, memory_order_acquire);
    if ((uint32_t)(t - h) >= SE64_COOP_CMD_RING_CAP) {
        shm->dropped_count += 1u;
        return 0;
    }
    Se64CoopCmdEntry *slot = &shm->entries[t & SE64_COOP_CMD_RING_MASK];
    memset(slot, 0, sizeof(*slot));
    slot->kind  = cmd->kind;
    slot->arg0  = cmd->arg0;
    slot->arg1  = cmd->arg1;
    slot->flags = cmd->flags;
    se64_coop_shm_copy_utf8(slot->text, sizeof(slot->text), cmd->text);
    atomic_store_explicit(&shm->tail, t + 1u, memory_order_release);
    return 1;
}

/* Consumer pop (Engine).
 * Returns: 1 = popped, 0 = empty, -1 = invalid header/corrupt indices. */
static inline int se64_coop_cmd_shm_pop(Se64CoopCmdShm *shm, Se64CoopCmdEntry *out) {
    if (!shm || !out || !se64_coop_cmd_shm_header_valid(shm)) return -1;
    uint32_t h = atomic_load_explicit(&shm->head, memory_order_relaxed);
    uint32_t t = atomic_load_explicit(&shm->tail, memory_order_acquire);
    uint32_t used = (uint32_t)(t - h);
    if (used == 0u) return 0;
    if (used > SE64_COOP_CMD_RING_CAP) return -1;
    const Se64CoopCmdEntry *slot = &shm->entries[h & SE64_COOP_CMD_RING_MASK];
    memcpy(out, slot, sizeof(*out));
    out->text[SE64_COOP_CMD_TEXT_CAP - 1u] = '\0';
    atomic_store_explicit(&shm->head, h + 1u, memory_order_release);
    return 1;
}

static inline Se64CoopCmdEntry se64_coop_cmd_make_chat(const char *text) {
    Se64CoopCmdEntry e;
    memset(&e, 0, sizeof(e));
    e.kind = SE64_COOP_CMD_SEND_CHAT;
    se64_coop_shm_copy_utf8(e.text, sizeof(e.text), text);
    return e;
}

static inline Se64CoopCmdEntry se64_coop_cmd_make_bg3_vote(int32_t choice_idx, uint32_t dlg_session_id) {
    Se64CoopCmdEntry e;
    memset(&e, 0, sizeof(e));
    e.kind = SE64_COOP_CMD_BG3_VOTE;
    e.arg0 = choice_idx;
    e.arg1 = dlg_session_id;
    return e;
}

static inline Se64CoopCmdEntry se64_coop_cmd_make_bg3_listen(int listening) {
    Se64CoopCmdEntry e;
    memset(&e, 0, sizeof(e));
    e.kind = SE64_COOP_CMD_BG3_LISTEN_TOGGLE;
    e.arg0 = listening ? 1 : 0;
    return e;
}

static inline Se64CoopCmdEntry se64_coop_cmd_make_give_up(void) {
    Se64CoopCmdEntry e;
    memset(&e, 0, sizeof(e));
    e.kind = SE64_COOP_CMD_GIVE_UP;
    return e;
}

static inline Se64CoopCmdEntry se64_coop_cmd_make_leave(void) {
    Se64CoopCmdEntry e;
    memset(&e, 0, sizeof(e));
    e.kind = SE64_COOP_CMD_LEAVE_COOP;
    return e;
}

static inline Se64CoopCmdEntry se64_coop_cmd_make_give_item(
    uint32_t target_player_id, uint32_t form_id, int32_t count, const char *item_name
) {
    Se64CoopCmdEntry e;
    memset(&e, 0, sizeof(e));
    e.kind  = SE64_COOP_CMD_GIVE_ITEM;
    e.arg0  = count;
    e.arg1  = form_id;
    e.flags = target_player_id;
    se64_coop_shm_copy_utf8(e.text, sizeof(e.text), item_name ? item_name : "");
    return e;
}

static inline Se64CoopCmdEntry se64_coop_cmd_make_follow_group(void) {
    Se64CoopCmdEntry e;
    memset(&e, 0, sizeof(e));
    e.kind = SE64_COOP_CMD_FOLLOW_GROUP;
    return e;
}

static inline Se64CoopCmdEntry se64_coop_cmd_make_save_checkpoint(void) {
    Se64CoopCmdEntry e;
    memset(&e, 0, sizeof(e));
    e.kind = SE64_COOP_CMD_SAVE_CHECKPOINT;
    return e;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_COOP_HUD_SHM64_H */
