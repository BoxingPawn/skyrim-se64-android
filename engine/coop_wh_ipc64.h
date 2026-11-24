#ifndef SE64_COOP_WH_IPC64_H
#define SE64_COOP_WH_IPC64_H
/* SE64 World-Host IPC Client (WH-IPC v1, Phase H1.4).
 *
 * Pure C11, zero external dependencies, POSIX Unix domain sockets (AF_UNIX, SOCK_STREAM).
 * Implements the exact binary wire contract specified in tools/coop/docs/WH-IPC.md and
 * tools/coop/crates/coop-wh-sidecar/src/ipc.rs:
 *   - 12-byte little-endian frame header: u32 payload_len (0..=65536), u16 msg_type,
 *     u16 version (1), u32 seq (monotonic per-direction starting at 1).
 *   - Default OFF when SE64_WH_IPC_SOCKET is unset or empty: zero allocations, zero syscalls.
 *   - Strictly non-blocking connect, reconnect (exponential backoff), partial read/write
 *     handling, MSG_DONTWAIT | MSG_NOSIGNAL, safe to poll once per Present / simulation tick.
 *   - Fail-closed validation of header version, payload cap, message type, enums, counts,
 *     UTF-8 strings, truncation, and trailing bytes. */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- protocol constants */

#define SE64_WH_IPC_VERSION             1u
#define SE64_WH_IPC_HDR_LEN             12u
#define SE64_WH_IPC_MAX_PAYLOAD         65536u
#define SE64_WH_IPC_MAX_FRAME           (SE64_WH_IPC_HDR_LEN + SE64_WH_IPC_MAX_PAYLOAD)
#define SE64_WH_IPC_MAX_BATCH_STATES    64u
#define SE64_WH_IPC_MAX_ITEMS           256u
#define SE64_WH_IPC_MAX_STR             4096u
#define SE64_WH_IPC_MAX_DATAGRAM        1100u
#define SE64_WH_IPC_TX_BUF_CAP          (SE64_WH_IPC_MAX_FRAME * 2u)
#define SE64_WH_IPC_DEFAULT_POLL_BUDGET 64u
#define SE64_WH_IPC_ENV_SOCKET          "SE64_WH_IPC_SOCKET"

/* Error codes (0 = success, negative = error). */
enum Se64WhIpcErr64 {
    SE64_WH_IPC_OK                =   0,
    SE64_WH_IPC_ERR_ARG           =  -1,
    SE64_WH_IPC_ERR_BAD_VERSION   =  -2,
    SE64_WH_IPC_ERR_TOO_LARGE     =  -3,
    SE64_WH_IPC_ERR_UNKNOWN_TYPE  =  -4,
    SE64_WH_IPC_ERR_SHORT         =  -5,
    SE64_WH_IPC_ERR_TRAILING      =  -6,
    SE64_WH_IPC_ERR_BAD_UTF8      =  -7,
    SE64_WH_IPC_ERR_BAD_ENUM      =  -8,
    SE64_WH_IPC_ERR_BAD_COUNT     =  -9,
    SE64_WH_IPC_ERR_WOULDBLOCK    = -10,
    SE64_WH_IPC_ERR_NOT_CONNECTED = -11,
    SE64_WH_IPC_ERR_IO            = -12
};

/* Sidecar -> Driver message types (0x0101..0x0108). */
enum Se64WhSidecarMsgType64 {
    SE64_WH_MSG_LEASE_GRANTED        = 0x0101u,
    SE64_WH_MSG_LEASE_REVOKED        = 0x0102u,
    SE64_WH_MSG_PLAYER_JOINED        = 0x0103u,
    SE64_WH_MSG_PLAYER_LEFT          = 0x0104u,
    SE64_WH_MSG_PLAYER_STATE_BATCH   = 0x0105u,
    SE64_WH_MSG_CLIENT_INTENT        = 0x0106u,
    SE64_WH_MSG_LOAD_SNAPSHOT        = 0x0107u,
    SE64_WH_MSG_CHECKPOINT_COMMITTED = 0x0108u
};

/* Driver -> Sidecar message types (0x0201..0x0208). */
enum Se64WhDriverMsgType64 {
    SE64_WH_MSG_READY              = 0x0201u,
    SE64_WH_MSG_TICK_ACK           = 0x0202u,
    SE64_WH_MSG_WORLD_STATE_DELTA  = 0x0203u,
    SE64_WH_MSG_CHECKPOINT_READY   = 0x0204u,
    SE64_WH_MSG_CONTAINER_GRANT    = 0x0205u,
    SE64_WH_MSG_CONTAINER_DELTA    = 0x0206u,
    SE64_WH_MSG_NPC_STATE_DATAGRAM = 0x0207u,
    SE64_WH_MSG_PLAYER_GRANT_ITEM  = 0x0208u
};

/* LeaseRevoked reason codes (0..=6). */
enum Se64WhRevokeReason64 {
    SE64_WH_REVOKE_LOST                      = 0u,
    SE64_WH_REVOKE_HANDOVER_LEAVING          = 1u,
    SE64_WH_REVOKE_HANDOVER_BACKGROUND       = 2u,
    SE64_WH_REVOKE_HANDOVER_BETTER_DEVICE    = 3u,
    SE64_WH_REVOKE_HANDOVER_ADMIN            = 4u,
    SE64_WH_REVOKE_HANDOVER_WORLD_HOST_ONLINE = 5u,
    SE64_WH_REVOKE_SHUTDOWN_SIGTERM          = 6u
};

/* MemberKind values. */
enum Se64WhMemberKind64 {
    SE64_WH_MEMBER_PLAYER     = 0u,
    SE64_WH_MEMBER_WORLD_HOST = 1u
};

/* PlayerLeft reason values (pb::LeftReason). */
enum Se64WhLeftReason64 {
    SE64_WH_LEFT_QUIT     = 0u,
    SE64_WH_LEFT_TIMEOUT  = 1u,
    SE64_WH_LEFT_KICK     = 2u,
    SE64_WH_LEFT_REPLACED = 3u,
    SE64_WH_LEFT_SHUTDOWN = 4u
};

/* ClientIntent kinds (1..=9). */
enum Se64WhIntentKind64 {
    SE64_WH_INTENT_CONTAINER_OPEN = 1u,
    SE64_WH_INTENT_CONTAINER_TAKE = 2u,
    SE64_WH_INTENT_QUEST_TRIGGER  = 3u,
    SE64_WH_INTENT_REVIVE         = 4u,
    SE64_WH_INTENT_CHAT           = 5u,
    SE64_WH_INTENT_HIT            = 6u,
    SE64_WH_INTENT_ACTIVATE       = 7u,
    SE64_WH_INTENT_PICKUP         = 8u,
    SE64_WH_INTENT_DIALOGUE_LOCK  = 9u
};

/* Revive subkinds (0..=2). */
enum Se64WhReviveSubkind64 {
    SE64_WH_REVIVE_START  = 0u,
    SE64_WH_REVIVE_CANCEL = 1u,
    SE64_WH_REVIVE_DONE   = 2u
};

/* PlayerGrantItem source values (pb::GrantSource). */
enum Se64WhGrantSource64 {
    SE64_WH_GRANT_OTHER       = 0u,
    SE64_WH_GRANT_DIALOGUE    = 1u,
    SE64_WH_GRANT_QUEST_STAGE = 2u,
    SE64_WH_GRANT_CONTAINER   = 3u,
    SE64_WH_GRANT_KILL        = 4u,
    SE64_WH_GRANT_ADMIN       = 5u
};

/* Client connection states. */
enum Se64WhIpcState64 {
    SE64_WH_IPC_DISABLED     = 0u,
    SE64_WH_IPC_DISCONNECTED = 1u,
    SE64_WH_IPC_CONNECTING   = 2u,
    SE64_WH_IPC_CONNECTED    = 3u
};

/* ------------------------------------------------------------------------- wire structs */

typedef struct Se64WhHdr64 {
    uint32_t payload_len;
    uint16_t msg_type;
    uint16_t version;
    uint32_t seq;
} Se64WhHdr64;

typedef struct Se64WhItemDelta64 {
    uint32_t form_id;
    uint32_t plugin_index;
    int32_t  delta;
} Se64WhItemDelta64;

typedef struct Se64WhContainerItem64 {
    uint32_t form_id;
    uint32_t plugin_index;
    int32_t  count;
    uint8_t  quest_item;
} Se64WhContainerItem64;

typedef struct Se64WhPlayerStateEntry64 {
    uint32_t       player_id;
    uint16_t       slot;
    uint32_t       tick;
    uint16_t       raw_len;
    const uint8_t *raw_state; /* points into rx_buf; valid during callback */
} Se64WhPlayerStateEntry64;

typedef struct Se64WhClientIntent64 {
    uint32_t sender_player_id;
    uint8_t  kind; /* enum Se64WhIntentKind64 */
    union {
        struct {
            uint32_t form_id;
            uint32_t plugin_index;
        } container_open;
        struct {
            uint32_t          container_form_id;
            uint32_t          container_plugin_index;
            uint64_t          revision;
            uint16_t          count;
            Se64WhItemDelta64 items[SE64_WH_IPC_MAX_ITEMS];
        } container_take;
        struct {
            uint32_t    quest_form_id;
            uint32_t    quest_plugin_index;
            uint32_t    stage;
            const char *reason; /* UTF-8, NUL-terminated when delivered via poll64 */
            uint16_t    reason_len;
        } quest_trigger;
        struct {
            uint8_t  subkind; /* enum Se64WhReviveSubkind64 */
            uint32_t reviver_pid;
            uint32_t target_pid;
            uint8_t  method;
            float    health_pct;
        } revive;
        struct {
            const char *text; /* UTF-8, NUL-terminated when delivered via poll64 */
            uint16_t    text_len;
        } chat;
        struct {
            uint32_t target_net_id;
            uint32_t weapon_form_id;
            uint32_t weapon_plugin_index;
            float    damage_est;
            uint32_t flags;
            uint32_t tick;
        } hit;
        struct {
            uint32_t ref_form_id;
            uint32_t ref_plugin_index;
            uint32_t kind;
        } activate;
        struct {
            uint32_t ref_form_id;
            uint32_t ref_plugin_index;
        } pickup;
        struct {
            uint32_t npc_form_id;
            uint32_t npc_plugin_index;
        } dialogue_lock;
    } u;
} Se64WhClientIntent64;

typedef struct Se64WhEvent64 {
    uint16_t msg_type; /* enum Se64WhSidecarMsgType64 */
    uint32_t seq;
    union {
        struct {
            uint64_t epoch;
            uint64_t last_delta_seq;
            uint8_t  load_snapshot_first;
        } lease_granted;
        struct {
            uint64_t epoch;
            uint8_t  reason; /* enum Se64WhRevokeReason64 */
            uint32_t deadline_ms;
        } lease_revoked;
        struct {
            uint32_t    player_id;
            uint16_t    slot;
            uint8_t     kind; /* enum Se64WhMemberKind64 */
            const char *name; /* UTF-8, NUL-terminated when delivered via poll64 */
            uint16_t    name_len;
        } player_joined;
        struct {
            uint32_t player_id;
            uint8_t  reason; /* enum Se64WhLeftReason64 */
        } player_left;
        struct {
            uint16_t                 count;
            Se64WhPlayerStateEntry64 states[SE64_WH_IPC_MAX_BATCH_STATES];
        } player_state_batch;
        Se64WhClientIntent64 client_intent;
        struct {
            uint64_t    rev;
            uint64_t    covers_delta_seq;
            uint8_t     sha256[32];
            const char *path; /* UTF-8, NUL-terminated when delivered via poll64 */
            uint16_t    path_len;
        } load_snapshot;
        struct {
            uint64_t rev;
            uint64_t covers_delta_seq;
        } checkpoint_committed;
    } u;
} Se64WhEvent64;

typedef void (*Se64WhEventFn64)(const Se64WhEvent64 *ev, void *user);

typedef struct Se64WhStats64 {
    uint64_t frames_tx;
    uint64_t frames_rx;
    uint64_t bad_frames;
    uint64_t reconnects;
    uint64_t eagain_drops;
    uint64_t disconnects;
    uint64_t bytes_tx;
    uint64_t bytes_rx;
    uint64_t tx_eagain_queued;
} Se64WhStats64;

typedef struct Se64WhIpc64 {
    uint8_t       enabled;
    uint8_t       state; /* enum Se64WhIpcState64 */
    uint8_t       ever_connected;
    uint8_t       external_fd;
    int           fd;
    char          socket_path[108];
    uint32_t      tx_seq;
    uint32_t      last_rx_seq;
    uint32_t      reconnect_min_ms;
    uint32_t      reconnect_max_ms;
    uint32_t      backoff_ms;
    uint64_t      next_connect_ns;
    uint32_t      poll_budget;
    uint32_t      tx_cap;
    /* Mirrored lease / lifecycle state updated on receive & disconnect. */
    uint64_t      lease_epoch;
    uint64_t      last_delta_seq;
    uint8_t       load_snapshot_first;
    uint8_t       shutdown_requested;
    uint8_t       revoke_reason;
    uint32_t      revoke_deadline_ms;
    Se64WhStats64 stats;
    /* Stream framing buffers (zero dynamic allocation). */
    uint32_t      rx_len;
    uint32_t      rx_expected;
    Se64WhHdr64   rx_hdr;
    uint32_t      tx_off;
    uint32_t      tx_len;
    uint8_t       rx_buf[SE64_WH_IPC_MAX_FRAME + 1u];
    uint8_t       tx_buf[SE64_WH_IPC_TX_BUF_CAP];
} Se64WhIpc64;

/* ------------------------------------------------------------------------- internal LE helpers */

static inline uint16_t se64_wh_get_le16_(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t se64_wh_get_le32_(const uint8_t *p) {
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static inline uint64_t se64_wh_get_le64_(const uint8_t *p) {
    return (uint64_t)se64_wh_get_le32_(p) | ((uint64_t)se64_wh_get_le32_(p + 4) << 32);
}

static inline float se64_wh_get_f32_(const uint8_t *p) {
    uint32_t bits = se64_wh_get_le32_(p);
    float f = 0.0f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static inline void se64_wh_put_le16_(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void se64_wh_put_le32_(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void se64_wh_put_le64_(uint8_t *p, uint64_t v) {
    se64_wh_put_le32_(p, (uint32_t)(v & 0xffffffffu));
    se64_wh_put_le32_(p + 4, (uint32_t)(v >> 32));
}

static inline void se64_wh_put_f32_(uint8_t *p, float f) {
    uint32_t bits = 0;
    memcpy(&bits, &f, sizeof(bits));
    se64_wh_put_le32_(p, bits);
}

/* RFC 3629 strict UTF-8 validation. */
static inline int se64_wh_utf8_valid64(const uint8_t *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        uint8_t b0 = s[i];
        if (b0 < 0x80u) {
            i += 1u;
        } else if (b0 >= 0xc2u && b0 <= 0xdfu) {
            if (i + 1u >= len || (s[i + 1u] & 0xc0u) != 0x80u) return 0;
            i += 2u;
        } else if (b0 >= 0xe0u && b0 <= 0xefu) {
            if (i + 2u >= len) return 0;
            uint8_t b1 = s[i + 1u], b2 = s[i + 2u];
            if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u) return 0;
            if (b0 == 0xe0u && b1 < 0xa0u) return 0; /* overlong */
            if (b0 == 0xedu && b1 >= 0xa0u) return 0; /* UTF-16 surrogates */
            i += 3u;
        } else if (b0 >= 0xf0u && b0 <= 0xf4u) {
            if (i + 3u >= len) return 0;
            uint8_t b1 = s[i + 1u], b2 = s[i + 2u], b3 = s[i + 3u];
            if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u || (b3 & 0xc0u) != 0x80u) return 0;
            if (b0 == 0xf0u && b1 < 0x90u) return 0; /* overlong */
            if (b0 == 0xf4u && b1 > 0x8fu) return 0; /* > U+10FFFF */
            i += 4u;
        } else {
            return 0;
        }
    }
    return 1;
}

typedef struct Se64WhRd_ {
    const uint8_t *b;
    size_t         len;
    size_t         pos;
} Se64WhRd_;

static inline int se64_wh_rd_take_(Se64WhRd_ *r, size_t n, const uint8_t **out) {
    if (n > r->len - r->pos) return SE64_WH_IPC_ERR_SHORT;
    *out = r->b + r->pos;
    r->pos += n;
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_rd_u8_(Se64WhRd_ *r, uint8_t *out) {
    const uint8_t *p = NULL;
    int rc = se64_wh_rd_take_(r, 1u, &p);
    if (rc != SE64_WH_IPC_OK) return rc;
    *out = p[0];
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_rd_u16_(Se64WhRd_ *r, uint16_t *out) {
    const uint8_t *p = NULL;
    int rc = se64_wh_rd_take_(r, 2u, &p);
    if (rc != SE64_WH_IPC_OK) return rc;
    *out = se64_wh_get_le16_(p);
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_rd_u32_(Se64WhRd_ *r, uint32_t *out) {
    const uint8_t *p = NULL;
    int rc = se64_wh_rd_take_(r, 4u, &p);
    if (rc != SE64_WH_IPC_OK) return rc;
    *out = se64_wh_get_le32_(p);
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_rd_i32_(Se64WhRd_ *r, int32_t *out) {
    uint32_t u = 0;
    int rc = se64_wh_rd_u32_(r, &u);
    if (rc != SE64_WH_IPC_OK) return rc;
    memcpy(out, &u, sizeof(*out));
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_rd_u64_(Se64WhRd_ *r, uint64_t *out) {
    const uint8_t *p = NULL;
    int rc = se64_wh_rd_take_(r, 8u, &p);
    if (rc != SE64_WH_IPC_OK) return rc;
    *out = se64_wh_get_le64_(p);
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_rd_f32_(Se64WhRd_ *r, float *out) {
    const uint8_t *p = NULL;
    int rc = se64_wh_rd_take_(r, 4u, &p);
    if (rc != SE64_WH_IPC_OK) return rc;
    *out = se64_wh_get_f32_(p);
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_rd_str_(Se64WhRd_ *r, const char **out_ptr, uint16_t *out_len) {
    uint16_t slen = 0;
    const uint8_t *p = NULL;
    int rc = se64_wh_rd_u16_(r, &slen);
    if (rc != SE64_WH_IPC_OK) return rc;
    if (slen > SE64_WH_IPC_MAX_STR) return SE64_WH_IPC_ERR_TOO_LARGE;
    rc = se64_wh_rd_take_(r, slen, &p);
    if (rc != SE64_WH_IPC_OK) return rc;
    if (!se64_wh_utf8_valid64(p, slen)) return SE64_WH_IPC_ERR_BAD_UTF8;
    *out_ptr = (const char *)p;
    *out_len = slen;
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_is_sidecar_type64(uint16_t t) {
    return t >= SE64_WH_MSG_LEASE_GRANTED && t <= SE64_WH_MSG_CHECKPOINT_COMMITTED;
}

static inline int se64_wh_is_driver_type64(uint16_t t) {
    return t >= SE64_WH_MSG_READY && t <= SE64_WH_MSG_PLAYER_GRANT_ITEM;
}

/* ------------------------------------------------------------------------- header & payload codec */

static inline int se64_wh_ipc_encode_hdr64(uint8_t out[SE64_WH_IPC_HDR_LEN],
                                           uint32_t payload_len,
                                           uint16_t msg_type,
                                           uint32_t seq) {
    if (!out) return SE64_WH_IPC_ERR_ARG;
    if (payload_len > SE64_WH_IPC_MAX_PAYLOAD) return SE64_WH_IPC_ERR_TOO_LARGE;
    se64_wh_put_le32_(out + 0u, payload_len);
    se64_wh_put_le16_(out + 4u, msg_type);
    se64_wh_put_le16_(out + 6u, (uint16_t)SE64_WH_IPC_VERSION);
    se64_wh_put_le32_(out + 8u, seq);
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_ipc_decode_hdr64(const uint8_t hdr[SE64_WH_IPC_HDR_LEN],
                                           Se64WhHdr64 *out) {
    if (!hdr || !out) return SE64_WH_IPC_ERR_ARG;
    uint32_t payload_len = se64_wh_get_le32_(hdr + 0u);
    uint16_t msg_type    = se64_wh_get_le16_(hdr + 4u);
    uint16_t version     = se64_wh_get_le16_(hdr + 6u);
    uint32_t seq         = se64_wh_get_le32_(hdr + 8u);
    if (version != SE64_WH_IPC_VERSION) return SE64_WH_IPC_ERR_BAD_VERSION;
    if (payload_len > SE64_WH_IPC_MAX_PAYLOAD) return SE64_WH_IPC_ERR_TOO_LARGE;
    if (!se64_wh_is_sidecar_type64(msg_type) && !se64_wh_is_driver_type64(msg_type)) {
        return SE64_WH_IPC_ERR_UNKNOWN_TYPE;
    }
    out->payload_len = payload_len;
    out->msg_type    = msg_type;
    out->version     = version;
    out->seq         = seq;
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_ipc_decode_sidecar_payload64(uint16_t msg_type,
                                                       uint32_t seq,
                                                       const uint8_t *payload,
                                                       size_t payload_len,
                                                       Se64WhEvent64 *ev) {
    if (!ev || (!payload && payload_len > 0u)) return SE64_WH_IPC_ERR_ARG;
    if (payload_len > SE64_WH_IPC_MAX_PAYLOAD) return SE64_WH_IPC_ERR_TOO_LARGE;
    memset(ev, 0, sizeof(*ev));
    ev->msg_type = msg_type;
    ev->seq = seq;

    Se64WhRd_ r;
    r.b = payload;
    r.len = payload_len;
    r.pos = 0u;
    int rc = SE64_WH_IPC_OK;

    switch (msg_type) {
    case SE64_WH_MSG_LEASE_GRANTED: {
        uint8_t load_first = 0;
        if ((rc = se64_wh_rd_u64_(&r, &ev->u.lease_granted.epoch)) != 0) return rc;
        if ((rc = se64_wh_rd_u64_(&r, &ev->u.lease_granted.last_delta_seq)) != 0) return rc;
        if ((rc = se64_wh_rd_u8_(&r, &load_first)) != 0) return rc;
        if (load_first > 1u) return SE64_WH_IPC_ERR_BAD_ENUM;
        ev->u.lease_granted.load_snapshot_first = load_first;
        break;
    }
    case SE64_WH_MSG_LEASE_REVOKED: {
        uint8_t reason = 0;
        if ((rc = se64_wh_rd_u64_(&r, &ev->u.lease_revoked.epoch)) != 0) return rc;
        if ((rc = se64_wh_rd_u8_(&r, &reason)) != 0) return rc;
        if (reason > SE64_WH_REVOKE_SHUTDOWN_SIGTERM) return SE64_WH_IPC_ERR_BAD_ENUM;
        if ((rc = se64_wh_rd_u32_(&r, &ev->u.lease_revoked.deadline_ms)) != 0) return rc;
        ev->u.lease_revoked.reason = reason;
        break;
    }
    case SE64_WH_MSG_PLAYER_JOINED: {
        if ((rc = se64_wh_rd_u32_(&r, &ev->u.player_joined.player_id)) != 0) return rc;
        if ((rc = se64_wh_rd_u16_(&r, &ev->u.player_joined.slot)) != 0) return rc;
        if ((rc = se64_wh_rd_u8_(&r, &ev->u.player_joined.kind)) != 0) return rc;
        if ((rc = se64_wh_rd_str_(&r, &ev->u.player_joined.name, &ev->u.player_joined.name_len)) != 0) return rc;
        break;
    }
    case SE64_WH_MSG_PLAYER_LEFT: {
        if ((rc = se64_wh_rd_u32_(&r, &ev->u.player_left.player_id)) != 0) return rc;
        if ((rc = se64_wh_rd_u8_(&r, &ev->u.player_left.reason)) != 0) return rc;
        break;
    }
    case SE64_WH_MSG_PLAYER_STATE_BATCH: {
        uint16_t count = 0;
        if ((rc = se64_wh_rd_u16_(&r, &count)) != 0) return rc;
        if (count > SE64_WH_IPC_MAX_BATCH_STATES) return SE64_WH_IPC_ERR_BAD_COUNT;
        ev->u.player_state_batch.count = count;
        for (uint16_t i = 0; i < count; ++i) {
            Se64WhPlayerStateEntry64 *e = &ev->u.player_state_batch.states[i];
            if ((rc = se64_wh_rd_u32_(&r, &e->player_id)) != 0) return rc;
            if ((rc = se64_wh_rd_u16_(&r, &e->slot)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &e->tick)) != 0) return rc;
            if ((rc = se64_wh_rd_u16_(&r, &e->raw_len)) != 0) return rc;
            if (e->raw_len > SE64_WH_IPC_MAX_DATAGRAM) return SE64_WH_IPC_ERR_TOO_LARGE;
            if ((rc = se64_wh_rd_take_(&r, e->raw_len, &e->raw_state)) != 0) return rc;
        }
        break;
    }
    case SE64_WH_MSG_CLIENT_INTENT: {
        Se64WhClientIntent64 *ci = &ev->u.client_intent;
        if ((rc = se64_wh_rd_u32_(&r, &ci->sender_player_id)) != 0) return rc;
        if ((rc = se64_wh_rd_u8_(&r, &ci->kind)) != 0) return rc;
        switch (ci->kind) {
        case SE64_WH_INTENT_CONTAINER_OPEN:
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.container_open.form_id)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.container_open.plugin_index)) != 0) return rc;
            break;
        case SE64_WH_INTENT_CONTAINER_TAKE: {
            uint16_t count = 0;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.container_take.container_form_id)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.container_take.container_plugin_index)) != 0) return rc;
            if ((rc = se64_wh_rd_u64_(&r, &ci->u.container_take.revision)) != 0) return rc;
            if ((rc = se64_wh_rd_u16_(&r, &count)) != 0) return rc;
            if (count > SE64_WH_IPC_MAX_ITEMS) return SE64_WH_IPC_ERR_BAD_COUNT;
            ci->u.container_take.count = count;
            for (uint16_t i = 0; i < count; ++i) {
                Se64WhItemDelta64 *it = &ci->u.container_take.items[i];
                if ((rc = se64_wh_rd_u32_(&r, &it->form_id)) != 0) return rc;
                if ((rc = se64_wh_rd_u32_(&r, &it->plugin_index)) != 0) return rc;
                if ((rc = se64_wh_rd_i32_(&r, &it->delta)) != 0) return rc;
            }
            break;
        }
        case SE64_WH_INTENT_QUEST_TRIGGER:
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.quest_trigger.quest_form_id)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.quest_trigger.quest_plugin_index)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.quest_trigger.stage)) != 0) return rc;
            if ((rc = se64_wh_rd_str_(&r, &ci->u.quest_trigger.reason, &ci->u.quest_trigger.reason_len)) != 0) return rc;
            break;
        case SE64_WH_INTENT_REVIVE: {
            uint8_t sub = 0;
            if ((rc = se64_wh_rd_u8_(&r, &sub)) != 0) return rc;
            if (sub > SE64_WH_REVIVE_DONE) return SE64_WH_IPC_ERR_BAD_ENUM;
            ci->u.revive.subkind = sub;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.revive.reviver_pid)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.revive.target_pid)) != 0) return rc;
            if ((rc = se64_wh_rd_u8_(&r, &ci->u.revive.method)) != 0) return rc;
            if ((rc = se64_wh_rd_f32_(&r, &ci->u.revive.health_pct)) != 0) return rc;
            break;
        }
        case SE64_WH_INTENT_CHAT:
            if ((rc = se64_wh_rd_str_(&r, &ci->u.chat.text, &ci->u.chat.text_len)) != 0) return rc;
            break;
        case SE64_WH_INTENT_HIT:
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.hit.target_net_id)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.hit.weapon_form_id)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.hit.weapon_plugin_index)) != 0) return rc;
            if ((rc = se64_wh_rd_f32_(&r, &ci->u.hit.damage_est)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.hit.flags)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.hit.tick)) != 0) return rc;
            break;
        case SE64_WH_INTENT_ACTIVATE:
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.activate.ref_form_id)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.activate.ref_plugin_index)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.activate.kind)) != 0) return rc;
            break;
        case SE64_WH_INTENT_PICKUP:
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.pickup.ref_form_id)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.pickup.ref_plugin_index)) != 0) return rc;
            break;
        case SE64_WH_INTENT_DIALOGUE_LOCK:
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.dialogue_lock.npc_form_id)) != 0) return rc;
            if ((rc = se64_wh_rd_u32_(&r, &ci->u.dialogue_lock.npc_plugin_index)) != 0) return rc;
            break;
        default:
            return SE64_WH_IPC_ERR_BAD_ENUM;
        }
        break;
    }
    case SE64_WH_MSG_LOAD_SNAPSHOT: {
        const uint8_t *sha = NULL;
        if ((rc = se64_wh_rd_u64_(&r, &ev->u.load_snapshot.rev)) != 0) return rc;
        if ((rc = se64_wh_rd_u64_(&r, &ev->u.load_snapshot.covers_delta_seq)) != 0) return rc;
        if ((rc = se64_wh_rd_take_(&r, 32u, &sha)) != 0) return rc;
        memcpy(ev->u.load_snapshot.sha256, sha, 32u);
        if ((rc = se64_wh_rd_str_(&r, &ev->u.load_snapshot.path, &ev->u.load_snapshot.path_len)) != 0) return rc;
        break;
    }
    case SE64_WH_MSG_CHECKPOINT_COMMITTED: {
        if ((rc = se64_wh_rd_u64_(&r, &ev->u.checkpoint_committed.rev)) != 0) return rc;
        if ((rc = se64_wh_rd_u64_(&r, &ev->u.checkpoint_committed.covers_delta_seq)) != 0) return rc;
        break;
    }
    default:
        return SE64_WH_IPC_ERR_UNKNOWN_TYPE;
    }

    if (r.pos != r.len) return SE64_WH_IPC_ERR_TRAILING;
    return SE64_WH_IPC_OK;
}

/* ------------------------------------------------------------------------- Driver->Sidecar encoders */

static inline int se64_wh_ipc_encode_ready64(uint8_t *out, size_t cap, uint32_t seq,
                                             const char *world_name, const char *build_id,
                                             size_t *out_len) {
    if (!out || !world_name || !build_id || !out_len) return SE64_WH_IPC_ERR_ARG;
    size_t wlen = strlen(world_name);
    size_t blen = strlen(build_id);
    if (wlen > SE64_WH_IPC_MAX_STR || blen > SE64_WH_IPC_MAX_STR) return SE64_WH_IPC_ERR_TOO_LARGE;
    if (!se64_wh_utf8_valid64((const uint8_t *)world_name, wlen) ||
        !se64_wh_utf8_valid64((const uint8_t *)build_id, blen)) {
        return SE64_WH_IPC_ERR_BAD_UTF8;
    }
    size_t plen = 2u + wlen + 2u + blen;
    if (plen > SE64_WH_IPC_MAX_PAYLOAD || SE64_WH_IPC_HDR_LEN + plen > cap) return SE64_WH_IPC_ERR_TOO_LARGE;
    int rc = se64_wh_ipc_encode_hdr64(out, (uint32_t)plen, (uint16_t)SE64_WH_MSG_READY, seq);
    if (rc != 0) return rc;
    uint8_t *p = out + SE64_WH_IPC_HDR_LEN;
    se64_wh_put_le16_(p, (uint16_t)wlen); p += 2u;
    if (wlen) { memcpy(p, world_name, wlen); p += wlen; }
    se64_wh_put_le16_(p, (uint16_t)blen); p += 2u;
    if (blen) { memcpy(p, build_id, blen); }
    *out_len = SE64_WH_IPC_HDR_LEN + plen;
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_ipc_encode_tick_ack64(uint8_t *out, size_t cap, uint32_t seq,
                                                uint64_t tick, float sim_hz, uint32_t actors_active,
                                                size_t *out_len) {
    if (!out || !out_len) return SE64_WH_IPC_ERR_ARG;
    const size_t plen = 16u;
    if (SE64_WH_IPC_HDR_LEN + plen > cap) return SE64_WH_IPC_ERR_TOO_LARGE;
    int rc = se64_wh_ipc_encode_hdr64(out, (uint32_t)plen, (uint16_t)SE64_WH_MSG_TICK_ACK, seq);
    if (rc != 0) return rc;
    uint8_t *p = out + SE64_WH_IPC_HDR_LEN;
    se64_wh_put_le64_(p + 0u, tick);
    se64_wh_put_f32_(p + 8u, sim_hz);
    se64_wh_put_le32_(p + 12u, actors_active);
    *out_len = SE64_WH_IPC_HDR_LEN + plen;
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_ipc_encode_world_state_delta64(uint8_t *out, size_t cap, uint32_t seq,
                                                         uint32_t msg_type,
                                                         const uint8_t *data, uint32_t data_len,
                                                         size_t *out_len) {
    if (!out || !out_len || (!data && data_len > 0u)) return SE64_WH_IPC_ERR_ARG;
    if (data_len > SE64_WH_IPC_MAX_PAYLOAD - 8u) return SE64_WH_IPC_ERR_TOO_LARGE;
    size_t plen = 8u + (size_t)data_len;
    if (SE64_WH_IPC_HDR_LEN + plen > cap) return SE64_WH_IPC_ERR_TOO_LARGE;
    int rc = se64_wh_ipc_encode_hdr64(out, (uint32_t)plen, (uint16_t)SE64_WH_MSG_WORLD_STATE_DELTA, seq);
    if (rc != 0) return rc;
    uint8_t *p = out + SE64_WH_IPC_HDR_LEN;
    se64_wh_put_le32_(p + 0u, msg_type);
    se64_wh_put_le32_(p + 4u, data_len);
    if (data_len) memcpy(p + 8u, data, data_len);
    *out_len = SE64_WH_IPC_HDR_LEN + plen;
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_ipc_encode_checkpoint_ready64(uint8_t *out, size_t cap, uint32_t seq,
                                                        uint64_t covers_delta_seq, const char *path,
                                                        size_t *out_len) {
    if (!out || !path || !out_len) return SE64_WH_IPC_ERR_ARG;
    size_t slen = strlen(path);
    if (slen > SE64_WH_IPC_MAX_STR) return SE64_WH_IPC_ERR_TOO_LARGE;
    if (!se64_wh_utf8_valid64((const uint8_t *)path, slen)) return SE64_WH_IPC_ERR_BAD_UTF8;
    size_t plen = 8u + 2u + slen;
    if (plen > SE64_WH_IPC_MAX_PAYLOAD || SE64_WH_IPC_HDR_LEN + plen > cap) return SE64_WH_IPC_ERR_TOO_LARGE;
    int rc = se64_wh_ipc_encode_hdr64(out, (uint32_t)plen, (uint16_t)SE64_WH_MSG_CHECKPOINT_READY, seq);
    if (rc != 0) return rc;
    uint8_t *p = out + SE64_WH_IPC_HDR_LEN;
    se64_wh_put_le64_(p + 0u, covers_delta_seq);
    se64_wh_put_le16_(p + 8u, (uint16_t)slen);
    if (slen) memcpy(p + 10u, path, slen);
    *out_len = SE64_WH_IPC_HDR_LEN + plen;
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_ipc_encode_container_grant64(uint8_t *out, size_t cap, uint32_t seq,
                                                       uint32_t container_form_id,
                                                       uint32_t container_plugin_index,
                                                       uint32_t holder_pid,
                                                       uint32_t requester_pid,
                                                       uint8_t granted,
                                                       uint64_t revision,
                                                       const Se64WhContainerItem64 *contents,
                                                       uint16_t count,
                                                       size_t *out_len) {
    if (!out || !out_len || (!contents && count > 0u)) return SE64_WH_IPC_ERR_ARG;
    if (count > SE64_WH_IPC_MAX_ITEMS) return SE64_WH_IPC_ERR_BAD_COUNT;
    size_t plen = 27u + (size_t)count * 13u;
    if (plen > SE64_WH_IPC_MAX_PAYLOAD || SE64_WH_IPC_HDR_LEN + plen > cap) return SE64_WH_IPC_ERR_TOO_LARGE;
    int rc = se64_wh_ipc_encode_hdr64(out, (uint32_t)plen, (uint16_t)SE64_WH_MSG_CONTAINER_GRANT, seq);
    if (rc != 0) return rc;
    uint8_t *p = out + SE64_WH_IPC_HDR_LEN;
    se64_wh_put_le32_(p + 0u, container_form_id);
    se64_wh_put_le32_(p + 4u, container_plugin_index);
    se64_wh_put_le32_(p + 8u, holder_pid);
    se64_wh_put_le32_(p + 12u, requester_pid);
    p[16u] = granted ? 1u : 0u;
    se64_wh_put_le64_(p + 17u, revision);
    se64_wh_put_le16_(p + 25u, count);
    p += 27u;
    for (uint16_t i = 0; i < count; ++i) {
        uint32_t cnt_u = 0;
        memcpy(&cnt_u, &contents[i].count, sizeof(cnt_u));
        se64_wh_put_le32_(p + 0u, contents[i].form_id);
        se64_wh_put_le32_(p + 4u, contents[i].plugin_index);
        se64_wh_put_le32_(p + 8u, cnt_u);
        p[12u] = contents[i].quest_item ? 1u : 0u;
        p += 13u;
    }
    *out_len = SE64_WH_IPC_HDR_LEN + plen;
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_ipc_encode_container_delta64(uint8_t *out, size_t cap, uint32_t seq,
                                                       uint32_t container_form_id,
                                                       uint32_t container_plugin_index,
                                                       uint32_t by_player,
                                                       uint64_t revision,
                                                       const Se64WhItemDelta64 *items,
                                                       uint16_t count,
                                                       size_t *out_len) {
    if (!out || !out_len || (!items && count > 0u)) return SE64_WH_IPC_ERR_ARG;
    if (count > SE64_WH_IPC_MAX_ITEMS) return SE64_WH_IPC_ERR_BAD_COUNT;
    size_t plen = 22u + (size_t)count * 12u;
    if (plen > SE64_WH_IPC_MAX_PAYLOAD || SE64_WH_IPC_HDR_LEN + plen > cap) return SE64_WH_IPC_ERR_TOO_LARGE;
    int rc = se64_wh_ipc_encode_hdr64(out, (uint32_t)plen, (uint16_t)SE64_WH_MSG_CONTAINER_DELTA, seq);
    if (rc != 0) return rc;
    uint8_t *p = out + SE64_WH_IPC_HDR_LEN;
    se64_wh_put_le32_(p + 0u, container_form_id);
    se64_wh_put_le32_(p + 4u, container_plugin_index);
    se64_wh_put_le32_(p + 8u, by_player);
    se64_wh_put_le64_(p + 12u, revision);
    se64_wh_put_le16_(p + 20u, count);
    p += 22u;
    for (uint16_t i = 0; i < count; ++i) {
        uint32_t d_u = 0;
        memcpy(&d_u, &items[i].delta, sizeof(d_u));
        se64_wh_put_le32_(p + 0u, items[i].form_id);
        se64_wh_put_le32_(p + 4u, items[i].plugin_index);
        se64_wh_put_le32_(p + 8u, d_u);
        p += 12u;
    }
    *out_len = SE64_WH_IPC_HDR_LEN + plen;
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_ipc_encode_npc_state_datagram64(uint8_t *out, size_t cap, uint32_t seq,
                                                          uint32_t tick,
                                                          const uint8_t *raw_datagram, uint16_t len,
                                                          size_t *out_len) {
    if (!out || !out_len || (!raw_datagram && len > 0u)) return SE64_WH_IPC_ERR_ARG;
    if (len > SE64_WH_IPC_MAX_DATAGRAM) return SE64_WH_IPC_ERR_TOO_LARGE;
    size_t plen = 6u + (size_t)len;
    if (SE64_WH_IPC_HDR_LEN + plen > cap) return SE64_WH_IPC_ERR_TOO_LARGE;
    int rc = se64_wh_ipc_encode_hdr64(out, (uint32_t)plen, (uint16_t)SE64_WH_MSG_NPC_STATE_DATAGRAM, seq);
    if (rc != 0) return rc;
    uint8_t *p = out + SE64_WH_IPC_HDR_LEN;
    se64_wh_put_le32_(p + 0u, tick);
    se64_wh_put_le16_(p + 4u, len);
    if (len) memcpy(p + 6u, raw_datagram, len);
    *out_len = SE64_WH_IPC_HDR_LEN + plen;
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_ipc_encode_player_grant_item64(uint8_t *out, size_t cap, uint32_t seq,
                                                         uint32_t target_pid,
                                                         uint32_t form_id,
                                                         uint32_t plugin_index,
                                                         int32_t count,
                                                         uint8_t source,
                                                         uint64_t client_grant_key,
                                                         size_t *out_len) {
    if (!out || !out_len) return SE64_WH_IPC_ERR_ARG;
    const size_t plen = 25u;
    if (SE64_WH_IPC_HDR_LEN + plen > cap) return SE64_WH_IPC_ERR_TOO_LARGE;
    int rc = se64_wh_ipc_encode_hdr64(out, (uint32_t)plen, (uint16_t)SE64_WH_MSG_PLAYER_GRANT_ITEM, seq);
    if (rc != 0) return rc;
    uint8_t *p = out + SE64_WH_IPC_HDR_LEN;
    uint32_t cnt_u = 0;
    memcpy(&cnt_u, &count, sizeof(cnt_u));
    se64_wh_put_le32_(p + 0u, target_pid);
    se64_wh_put_le32_(p + 4u, form_id);
    se64_wh_put_le32_(p + 8u, plugin_index);
    se64_wh_put_le32_(p + 12u, cnt_u);
    p[16u] = source;
    se64_wh_put_le64_(p + 17u, client_grant_key);
    *out_len = SE64_WH_IPC_HDR_LEN + plen;
    return SE64_WH_IPC_OK;
}

/* ------------------------------------------------------------------------- socket & lifecycle */

static inline uint64_t se64_wh_now_ns_(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static inline int se64_wh_set_nonblock_cloexec_(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) return -1;
    if (fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) return -1;
    int fdfl = fcntl(fd, F_GETFD, 0);
    if (fdfl >= 0) (void)fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);
    return 0;
}

static inline void se64_wh_drop_conn_(Se64WhIpc64 *c, int count_disconnect) {
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    if (count_disconnect && c->state == SE64_WH_IPC_CONNECTED) {
        ++c->stats.disconnects;
    }
    c->state = SE64_WH_IPC_DISCONNECTED;
    c->rx_len = 0u;
    c->rx_expected = 0u;
    c->tx_off = 0u;
    c->tx_len = 0u;
    c->lease_epoch = 0u;
    if (!c->external_fd) {
        uint32_t wait_ms = c->backoff_ms ? c->backoff_ms : c->reconnect_min_ms;
        c->next_connect_ns = wait_ms ? (se64_wh_now_ns_() + (uint64_t)wait_ms * 1000000ull) : 0u;
        if (c->reconnect_max_ms > 0u) {
            uint32_t next_b = wait_ms ? (wait_ms * 2u) : c->reconnect_min_ms;
            if (next_b > c->reconnect_max_ms) next_b = c->reconnect_max_ms;
            c->backoff_ms = next_b;
        }
    }
}

static inline void se64_wh_mark_connected_(Se64WhIpc64 *c) {
    c->state = SE64_WH_IPC_CONNECTED;
    c->tx_seq = 1u;
    c->last_rx_seq = 0u;
    c->rx_len = 0u;
    c->rx_expected = 0u;
    c->tx_off = 0u;
    c->tx_len = 0u;
    c->backoff_ms = c->reconnect_min_ms;
    c->next_connect_ns = 0u;
    if (c->ever_connected) {
        ++c->stats.reconnects;
    } else {
        c->ever_connected = 1u;
    }
}

static inline void se64_wh_try_connect_(Se64WhIpc64 *c) {
    if (!c->enabled || c->external_fd) return;
    if (c->state == SE64_WH_IPC_CONNECTED) return;

    if (c->state == SE64_WH_IPC_CONNECTING && c->fd >= 0) {
        struct pollfd pfd;
        pfd.fd = c->fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        int prc = poll(&pfd, 1, 0);
        if (prc <= 0) return;
        int so_err = 0;
        socklen_t slen = (socklen_t)sizeof(so_err);
        if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) < 0 || so_err != 0) {
            se64_wh_drop_conn_(c, 0);
            return;
        }
        se64_wh_mark_connected_(c);
        return;
    }

    if (c->next_connect_ns != 0u && se64_wh_now_ns_() < c->next_connect_ns) {
        return;
    }

    int stype = SOCK_STREAM;
#ifdef SOCK_NONBLOCK
    stype |= SOCK_NONBLOCK;
#endif
#ifdef SOCK_CLOEXEC
    stype |= SOCK_CLOEXEC;
#endif
    int fd = socket(AF_UNIX, stype, 0);
    if (fd < 0) {
        se64_wh_drop_conn_(c, 0);
        return;
    }
    if (se64_wh_set_nonblock_cloexec_(fd) != 0) {
        close(fd);
        se64_wh_drop_conn_(c, 0);
        return;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t plen = strlen(c->socket_path);
    if (plen == 0u || plen >= sizeof(addr.sun_path)) {
        close(fd);
        se64_wh_drop_conn_(c, 0);
        return;
    }
    memcpy(addr.sun_path, c->socket_path, plen + 1u);

    int crc = connect(fd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr));
    if (crc == 0) {
        c->fd = fd;
        se64_wh_mark_connected_(c);
    } else if (errno == EINPROGRESS || errno == EAGAIN) {
        c->fd = fd;
        c->state = SE64_WH_IPC_CONNECTING;
    } else {
        close(fd);
        se64_wh_drop_conn_(c, 0);
    }
}

static inline int se64_wh_ipc_init_path64(Se64WhIpc64 *c, const char *socket_path) {
    if (!c) return SE64_WH_IPC_ERR_ARG;
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->poll_budget = SE64_WH_IPC_DEFAULT_POLL_BUDGET;
    c->tx_cap = SE64_WH_IPC_TX_BUF_CAP;
    c->reconnect_min_ms = 100u;
    c->reconnect_max_ms = 2000u;
    c->backoff_ms = 100u;
    if (!socket_path || socket_path[0] == '\0') {
        c->enabled = 0u;
        c->state = SE64_WH_IPC_DISABLED;
        return SE64_WH_IPC_OK;
    }
    size_t len = strlen(socket_path);
    struct sockaddr_un tmp;
    if (len >= sizeof(tmp.sun_path) || len >= sizeof(c->socket_path)) {
        c->enabled = 0u;
        c->state = SE64_WH_IPC_DISABLED;
        return SE64_WH_IPC_ERR_ARG;
    }
    memcpy(c->socket_path, socket_path, len + 1u);
    c->enabled = 1u;
    c->state = SE64_WH_IPC_DISCONNECTED;
    se64_wh_try_connect_(c);
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_ipc_init_env64(Se64WhIpc64 *c) {
    if (!c) return SE64_WH_IPC_ERR_ARG;
    const char *path = getenv(SE64_WH_IPC_ENV_SOCKET);
    return se64_wh_ipc_init_path64(c, path);
}

static inline int se64_wh_ipc_init_fd64(Se64WhIpc64 *c, int fd) {
    if (!c || fd < 0) return SE64_WH_IPC_ERR_ARG;
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    c->enabled = 1u;
    c->external_fd = 1u;
    c->poll_budget = SE64_WH_IPC_DEFAULT_POLL_BUDGET;
    c->tx_cap = SE64_WH_IPC_TX_BUF_CAP;
    if (se64_wh_set_nonblock_cloexec_(fd) != 0) {
        c->fd = -1;
        c->enabled = 0u;
        c->state = SE64_WH_IPC_DISABLED;
        return SE64_WH_IPC_ERR_IO;
    }
    se64_wh_mark_connected_(c);
    return SE64_WH_IPC_OK;
}

static inline void se64_wh_ipc_close64(Se64WhIpc64 *c) {
    if (!c || !c->enabled) return;
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    c->enabled = 0u;
    c->state = SE64_WH_IPC_DISABLED;
    c->rx_len = 0u;
    c->rx_expected = 0u;
    c->tx_off = 0u;
    c->tx_len = 0u;
    c->lease_epoch = 0u;
}

static inline int se64_wh_ipc_is_enabled64(const Se64WhIpc64 *c) {
    return (c && c->enabled) ? 1 : 0;
}

static inline int se64_wh_ipc_is_connected64(const Se64WhIpc64 *c) {
    return (c && c->enabled && c->state == SE64_WH_IPC_CONNECTED && c->fd >= 0) ? 1 : 0;
}

/* ------------------------------------------------------------------------- non-blocking TX/RX */

static inline int se64_wh_ipc_flush64(Se64WhIpc64 *c) {
    if (!c || !c->enabled) return SE64_WH_IPC_OK;
    if (c->state != SE64_WH_IPC_CONNECTED || c->fd < 0) return SE64_WH_IPC_ERR_NOT_CONNECTED;
    int sflags = MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
    sflags |= MSG_NOSIGNAL;
#endif
    while (c->tx_off < c->tx_len) {
        size_t rem = (size_t)(c->tx_len - c->tx_off);
        ssize_t n = send(c->fd, c->tx_buf + c->tx_off, rem, sflags);
        if (n > 0) {
            c->tx_off += (uint32_t)n;
            c->stats.bytes_tx += (uint64_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            ++c->stats.tx_eagain_queued;
            break;
        } else {
            se64_wh_drop_conn_(c, 1);
            return SE64_WH_IPC_ERR_IO;
        }
    }
    if (c->tx_off == c->tx_len) {
        c->tx_off = 0u;
        c->tx_len = 0u;
    } else if (c->tx_off > 0u) {
        uint32_t rem = c->tx_len - c->tx_off;
        memmove(c->tx_buf, c->tx_buf + c->tx_off, rem);
        c->tx_off = 0u;
        c->tx_len = rem;
    }
    return SE64_WH_IPC_OK;
}

static inline int se64_wh_queue_frame_(Se64WhIpc64 *c, const uint8_t *frame, size_t len) {
    if (!c || !c->enabled) return SE64_WH_IPC_OK;
    if (c->state != SE64_WH_IPC_CONNECTED || c->fd < 0) return SE64_WH_IPC_ERR_NOT_CONNECTED;
    /* Try draining pending bytes before checking available space. */
    if (c->tx_len > c->tx_off) {
        int frc = se64_wh_ipc_flush64(c);
        if (frc != SE64_WH_IPC_OK) return frc;
    }
    uint32_t cap = c->tx_cap;
    if (cap == 0u || cap > SE64_WH_IPC_TX_BUF_CAP) cap = SE64_WH_IPC_TX_BUF_CAP;
    if (len > (size_t)(cap - c->tx_len)) {
        ++c->stats.eagain_drops;
        return SE64_WH_IPC_ERR_WOULDBLOCK;
    }
    memcpy(c->tx_buf + c->tx_len, frame, len);
    c->tx_len += (uint32_t)len;
    ++c->tx_seq;
    if (c->tx_seq == 0u) c->tx_seq = 1u;
    ++c->stats.frames_tx;
    return se64_wh_ipc_flush64(c);
}

static inline int se64_wh_ipc_poll64(Se64WhIpc64 *c, Se64WhEventFn64 cb, void *user) {
    if (!c || !c->enabled) return 0;

    if (c->state != SE64_WH_IPC_CONNECTED) {
        se64_wh_try_connect_(c);
        if (c->state != SE64_WH_IPC_CONNECTED) return 0;
    }

    /* Drain outbound buffer first. */
    if (c->tx_len > c->tx_off) {
        if (se64_wh_ipc_flush64(c) != SE64_WH_IPC_OK) return 0;
    }

    int dispatched = 0;
    uint32_t budget = c->poll_budget ? c->poll_budget : SE64_WH_IPC_DEFAULT_POLL_BUDGET;

    while ((uint32_t)dispatched < budget && c->state == SE64_WH_IPC_CONNECTED && c->fd >= 0) {
        uint32_t target = (c->rx_expected == 0u) ? SE64_WH_IPC_HDR_LEN : c->rx_expected;
        while (c->rx_len < target) {
            size_t want = (size_t)(target - c->rx_len);
            ssize_t n = recv(c->fd, c->rx_buf + c->rx_len, want, MSG_DONTWAIT);
            if (n > 0) {
                c->rx_len += (uint32_t)n;
                c->stats.bytes_rx += (uint64_t)n;
            } else if (n == 0) {
                se64_wh_drop_conn_(c, 1);
                return dispatched;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return dispatched;
            } else {
                se64_wh_drop_conn_(c, 1);
                return dispatched;
            }
        }

        if (c->rx_expected == 0u) {
            int hrc = se64_wh_ipc_decode_hdr64(c->rx_buf, &c->rx_hdr);
            if (hrc != SE64_WH_IPC_OK || !se64_wh_is_sidecar_type64(c->rx_hdr.msg_type)) {
                ++c->stats.bad_frames;
                se64_wh_drop_conn_(c, 1);
                return dispatched;
            }
            c->rx_expected = SE64_WH_IPC_HDR_LEN + c->rx_hdr.payload_len;
            if (c->rx_len < c->rx_expected) {
                continue;
            }
        }

        /* Complete frame received; NUL-terminate right after payload for convenient C string views. */
        c->rx_buf[c->rx_expected] = '\0';
        Se64WhEvent64 ev;
        int drc = se64_wh_ipc_decode_sidecar_payload64(
            c->rx_hdr.msg_type,
            c->rx_hdr.seq,
            c->rx_buf + SE64_WH_IPC_HDR_LEN,
            c->rx_hdr.payload_len,
            &ev);
        if (drc != SE64_WH_IPC_OK) {
            ++c->stats.bad_frames;
            se64_wh_drop_conn_(c, 1);
            return dispatched;
        }

        ++c->stats.frames_rx;
        c->last_rx_seq = c->rx_hdr.seq;

        /* Update mirrored lease/shutdown state before callback. */
        if (ev.msg_type == SE64_WH_MSG_LEASE_GRANTED) {
            c->lease_epoch = ev.u.lease_granted.epoch;
            c->last_delta_seq = ev.u.lease_granted.last_delta_seq;
            c->load_snapshot_first = ev.u.lease_granted.load_snapshot_first;
        } else if (ev.msg_type == SE64_WH_MSG_LEASE_REVOKED) {
            c->lease_epoch = 0u;
            c->revoke_reason = ev.u.lease_revoked.reason;
            c->revoke_deadline_ms = ev.u.lease_revoked.deadline_ms;
            if (ev.u.lease_revoked.reason == SE64_WH_REVOKE_SHUTDOWN_SIGTERM) {
                c->shutdown_requested = 1u;
            }
        }

        if (cb) {
            cb(&ev, user);
        }

        c->rx_len = 0u;
        c->rx_expected = 0u;
        ++dispatched;
    }

    return dispatched;
}

/* ------------------------------------------------------------------------- high-level Send API */

static inline int se64_wh_ipc_send_ready64(Se64WhIpc64 *c,
                                           const char *world_name,
                                           const char *build_id) {
    if (!c || !c->enabled) return SE64_WH_IPC_OK;
    if (c->state != SE64_WH_IPC_CONNECTED) return SE64_WH_IPC_ERR_NOT_CONNECTED;
    uint8_t tmp[SE64_WH_IPC_HDR_LEN + 4u + SE64_WH_IPC_MAX_STR * 2u];
    size_t flen = 0u;
    int rc = se64_wh_ipc_encode_ready64(tmp, sizeof(tmp), c->tx_seq, world_name, build_id, &flen);
    if (rc != SE64_WH_IPC_OK) return rc;
    return se64_wh_queue_frame_(c, tmp, flen);
}

static inline int se64_wh_ipc_send_tick_ack64(Se64WhIpc64 *c,
                                              uint64_t tick,
                                              float sim_hz,
                                              uint32_t actors_active) {
    if (!c || !c->enabled) return SE64_WH_IPC_OK;
    if (c->state != SE64_WH_IPC_CONNECTED) return SE64_WH_IPC_ERR_NOT_CONNECTED;
    uint8_t tmp[SE64_WH_IPC_HDR_LEN + 16u];
    size_t flen = 0u;
    int rc = se64_wh_ipc_encode_tick_ack64(tmp, sizeof(tmp), c->tx_seq, tick, sim_hz, actors_active, &flen);
    if (rc != SE64_WH_IPC_OK) return rc;
    return se64_wh_queue_frame_(c, tmp, flen);
}

static inline int se64_wh_ipc_send_world_state_delta64(Se64WhIpc64 *c,
                                                       uint32_t msg_type,
                                                       const uint8_t *data,
                                                       uint32_t data_len) {
    if (!c || !c->enabled) return SE64_WH_IPC_OK;
    if (c->state != SE64_WH_IPC_CONNECTED) return SE64_WH_IPC_ERR_NOT_CONNECTED;
    if (!data && data_len > 0u) return SE64_WH_IPC_ERR_ARG;
    if (data_len > SE64_WH_IPC_MAX_PAYLOAD - 8u) return SE64_WH_IPC_ERR_TOO_LARGE;
    /* Encode directly into tx_buf after draining so we don't put 64 KiB on the caller stack. */
    if (c->tx_len > c->tx_off) {
        int frc = se64_wh_ipc_flush64(c);
        if (frc != SE64_WH_IPC_OK) return frc;
    }
    size_t need = SE64_WH_IPC_HDR_LEN + 8u + (size_t)data_len;
    uint32_t cap = c->tx_cap;
    if (cap == 0u || cap > SE64_WH_IPC_TX_BUF_CAP) cap = SE64_WH_IPC_TX_BUF_CAP;
    if (need > (size_t)(cap - c->tx_len)) {
        ++c->stats.eagain_drops;
        return SE64_WH_IPC_ERR_WOULDBLOCK;
    }
    size_t flen = 0u;
    int rc = se64_wh_ipc_encode_world_state_delta64(
        c->tx_buf + c->tx_len, (size_t)(cap - c->tx_len), c->tx_seq, msg_type, data, data_len, &flen);
    if (rc != SE64_WH_IPC_OK) return rc;
    c->tx_len += (uint32_t)flen;
    ++c->tx_seq;
    if (c->tx_seq == 0u) c->tx_seq = 1u;
    ++c->stats.frames_tx;
    return se64_wh_ipc_flush64(c);
}

static inline int se64_wh_ipc_send_checkpoint_ready64(Se64WhIpc64 *c,
                                                      uint64_t covers_delta_seq,
                                                      const char *path) {
    if (!c || !c->enabled) return SE64_WH_IPC_OK;
    if (c->state != SE64_WH_IPC_CONNECTED) return SE64_WH_IPC_ERR_NOT_CONNECTED;
    uint8_t tmp[SE64_WH_IPC_HDR_LEN + 10u + SE64_WH_IPC_MAX_STR];
    size_t flen = 0u;
    int rc = se64_wh_ipc_encode_checkpoint_ready64(tmp, sizeof(tmp), c->tx_seq, covers_delta_seq, path, &flen);
    if (rc != SE64_WH_IPC_OK) return rc;
    return se64_wh_queue_frame_(c, tmp, flen);
}

static inline int se64_wh_ipc_send_container_grant64(Se64WhIpc64 *c,
                                                     uint32_t container_form_id,
                                                     uint32_t container_plugin_index,
                                                     uint32_t holder_pid,
                                                     uint32_t requester_pid,
                                                     uint8_t granted,
                                                     uint64_t revision,
                                                     const Se64WhContainerItem64 *contents,
                                                     uint16_t count) {
    if (!c || !c->enabled) return SE64_WH_IPC_OK;
    if (c->state != SE64_WH_IPC_CONNECTED) return SE64_WH_IPC_ERR_NOT_CONNECTED;
    uint8_t tmp[SE64_WH_IPC_HDR_LEN + 27u + SE64_WH_IPC_MAX_ITEMS * 13u];
    size_t flen = 0u;
    int rc = se64_wh_ipc_encode_container_grant64(
        tmp, sizeof(tmp), c->tx_seq,
        container_form_id, container_plugin_index, holder_pid, requester_pid, granted, revision,
        contents, count, &flen);
    if (rc != SE64_WH_IPC_OK) return rc;
    return se64_wh_queue_frame_(c, tmp, flen);
}

static inline int se64_wh_ipc_send_container_delta64(Se64WhIpc64 *c,
                                                     uint32_t container_form_id,
                                                     uint32_t container_plugin_index,
                                                     uint32_t by_player,
                                                     uint64_t revision,
                                                     const Se64WhItemDelta64 *items,
                                                     uint16_t count) {
    if (!c || !c->enabled) return SE64_WH_IPC_OK;
    if (c->state != SE64_WH_IPC_CONNECTED) return SE64_WH_IPC_ERR_NOT_CONNECTED;
    uint8_t tmp[SE64_WH_IPC_HDR_LEN + 22u + SE64_WH_IPC_MAX_ITEMS * 12u];
    size_t flen = 0u;
    int rc = se64_wh_ipc_encode_container_delta64(
        tmp, sizeof(tmp), c->tx_seq,
        container_form_id, container_plugin_index, by_player, revision,
        items, count, &flen);
    if (rc != SE64_WH_IPC_OK) return rc;
    return se64_wh_queue_frame_(c, tmp, flen);
}

static inline int se64_wh_ipc_send_npc_state_datagram64(Se64WhIpc64 *c,
                                                        uint32_t tick,
                                                        const uint8_t *raw_datagram,
                                                        uint16_t len) {
    if (!c || !c->enabled) return SE64_WH_IPC_OK;
    if (c->state != SE64_WH_IPC_CONNECTED) return SE64_WH_IPC_ERR_NOT_CONNECTED;
    uint8_t tmp[SE64_WH_IPC_HDR_LEN + 6u + SE64_WH_IPC_MAX_DATAGRAM];
    size_t flen = 0u;
    int rc = se64_wh_ipc_encode_npc_state_datagram64(tmp, sizeof(tmp), c->tx_seq, tick, raw_datagram, len, &flen);
    if (rc != SE64_WH_IPC_OK) return rc;
    return se64_wh_queue_frame_(c, tmp, flen);
}

static inline int se64_wh_ipc_send_player_grant_item64(Se64WhIpc64 *c,
                                                       uint32_t target_pid,
                                                       uint32_t form_id,
                                                       uint32_t plugin_index,
                                                       int32_t count,
                                                       uint8_t source,
                                                       uint64_t client_grant_key) {
    if (!c || !c->enabled) return SE64_WH_IPC_OK;
    if (c->state != SE64_WH_IPC_CONNECTED) return SE64_WH_IPC_ERR_NOT_CONNECTED;
    uint8_t tmp[SE64_WH_IPC_HDR_LEN + 25u];
    size_t flen = 0u;
    int rc = se64_wh_ipc_encode_player_grant_item64(
        tmp, sizeof(tmp), c->tx_seq,
        target_pid, form_id, plugin_index, count, source, client_grant_key, &flen);
    if (rc != SE64_WH_IPC_OK) return rc;
    return se64_wh_queue_frame_(c, tmp, flen);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_COOP_WH_IPC64_H */
