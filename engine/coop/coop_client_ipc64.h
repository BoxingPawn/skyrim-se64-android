#ifndef SE64_COOP_CLIENT_IPC64_H
#define SE64_COOP_CLIENT_IPC64_H
/* SE64 Co-op Client Phase C1a: Non-Blocking Client IPC Transport (AF_UNIX SOCK_STREAM).
 *
 * Pure C11, zero external libraries, zero dynamic heap allocation.
 * Wire framing:
 *   u32 LE payload_len (0..=65536) | u8 kind | u8 payload[payload_len]
 *
 * Reuses the exact packed U0 PlayerState/NpcState binary datagram layout from
 * tools/coop/docs/PROTOCOL.md §6 and crates/coop-proto/src/datagram.rs so
 * coop-client-sidecar can forward straight to se64-coop-server:0.2.
 *
 * Fully non-blocking (SOCK_NONBLOCK, MSG_DONTWAIT | MSG_NOSIGNAL), exponential
 * reconnect backoff without stalling the game frame, bounded TX/RX buffers with
 * explicit drop counters (never drops control frames silently).
 * Default OFF when disabled = 0 syscalls, 0 overhead.
 */

#include "coop_interp64.h"
#include "coop_invite_uri64.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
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

#define SE64_COOP_CIPC_HDR_LEN           5u      /* u32 LE payload_len | u8 kind */
#define SE64_COOP_CIPC_MAX_PAYLOAD       65536u
#define SE64_COOP_CIPC_MAX_FRAME         (SE64_COOP_CIPC_HDR_LEN + SE64_COOP_CIPC_MAX_PAYLOAD)
#define SE64_COOP_CIPC_TX_BUF_CAP        (SE64_COOP_CIPC_MAX_FRAME * 2u)
#define SE64_COOP_CIPC_RX_RING_CAP       64u
#define SE64_COOP_CIPC_DEFAULT_BUDGET    64u
#define SE64_COOP_CIPC_MAX_DATAGRAM      1100u
#define SE64_COOP_CIPC_MAX_NPCS_PER_DG   12u
#define SE64_COOP_CIPC_MAX_CHAT          256u
#define SE64_COOP_CIPC_MAX_PLATFORM      32u
#define SE64_COOP_CIPC_MAX_BUILD_ID      64u
#define SE64_COOP_CIPC_MAX_PATH          512u
#define SE64_COOP_CIPC_BG3_MAX_CHOICES   16u
#define SE64_COOP_CIPC_BG3_MAX_LISTENERS 8u
#define SE64_COOP_CIPC_BG3_MAX_NPC_NAME  64u
#define SE64_COOP_CIPC_BG3_MAX_PROMPT    160u
#define SE64_COOP_CIPC_BG3_MAX_SUBTITLE  512u
#define SE64_COOP_CIPC_MAX_ARMOR_SLOTS   32u
#define SE64_COOP_CIPC_MAX_HEAD_PARTS    16u
#define SE64_COOP_CIPC_MAX_TINTS         32u
#define SE64_COOP_CIPC_MAX_MORPH_BYTES   2048u
#define SE64_COOP_CIPC_MAX_APPEAR_NAME   64u
#define SE64_COOP_CIPC_MAX_ANIM_EVENT_ID 1024u
#define SE64_COOP_CIPC_PROTO_MAJOR       1u
#define SE64_COOP_CIPC_PROTO_MINOR       0u

/* U0 Datagram tags & flags (PROTOCOL.md §6, datagram.rs). */
enum Se64CoopU0Tag64 {
    SE64_COOP_U0_TAG_PLAYER_STATE = 1u,
    SE64_COOP_U0_TAG_NPC_STATE    = 2u,
    SE64_COOP_U0_TAG_CLOCK_PING   = 3u,
    SE64_COOP_U0_TAG_CLOCK_PONG   = 4u
};

enum Se64CoopU0Flags64 {
    SE64_COOP_U0_FLAG_IN_INTERIOR  = (1u << 0),
    SE64_COOP_U0_FLAG_SNEAKING     = (1u << 1),
    SE64_COOP_U0_FLAG_SPRINTING    = (1u << 2),
    SE64_COOP_U0_FLAG_WEAPON_DRAWN = (1u << 3),
    SE64_COOP_U0_FLAG_MOUNTED      = (1u << 4),
    SE64_COOP_U0_FLAG_SWIMMING     = (1u << 5),
    SE64_COOP_U0_FLAG_DEAD         = (1u << 6),
    SE64_COOP_U0_FLAG_IN_DIALOGUE  = (1u << 7)
};

/* Client -> Sidecar frame kinds (0x01..0x17). */
enum Se64CoopCipcC2sKind64 {
    SE64_COOP_CIPC_C2S_HELLO             = 0x01u,
    SE64_COOP_CIPC_C2S_PLAYER_STATE      = 0x02u,
    SE64_COOP_CIPC_C2S_CELL_CHANGE       = 0x03u,
    SE64_COOP_CIPC_C2S_CHAT_SEND         = 0x04u,
    SE64_COOP_CIPC_C2S_REVIVE            = 0x05u,
    SE64_COOP_CIPC_C2S_JOIN_READY        = 0x06u,
    SE64_COOP_CIPC_C2S_LEAVE             = 0x07u,
    SE64_COOP_CIPC_C2S_BG3_SESSION_START = 0x08u,
    SE64_COOP_CIPC_C2S_BG3_LINE          = 0x09u,
    SE64_COOP_CIPC_C2S_BG3_CHOICES       = 0x0Au,
    SE64_COOP_CIPC_C2S_BG3_VOTE          = 0x0Bu,
    SE64_COOP_CIPC_C2S_BG3_CHOICE_PICKED = 0x0Cu,
    SE64_COOP_CIPC_C2S_BG3_LISTEN_TOGGLE = 0x0Du,
    SE64_COOP_CIPC_C2S_BG3_SESSION_END   = 0x0Eu,
    SE64_COOP_CIPC_C2S_EQUIPMENT         = 0x0Fu,
    SE64_COOP_CIPC_C2S_APPEARANCE        = 0x10u,
    SE64_COOP_CIPC_C2S_ANIM_EVENT        = 0x11u,
    SE64_COOP_CIPC_C2S_SPELL_CAST        = 0x12u,
    SE64_COOP_CIPC_C2S_NPC_STATE_BATCH   = 0x13u,
    SE64_COOP_CIPC_C2S_HIT_REQUEST       = 0x14u,
    SE64_COOP_CIPC_C2S_HEALTH_UPDATE     = 0x15u,
    SE64_COOP_CIPC_C2S_DEATH             = 0x16u,
    SE64_COOP_CIPC_C2S_WORLD_TIME        = 0x17u,
    SE64_COOP_CIPC_C2S_QUEST_STAGE       = 0x18u,
    SE64_COOP_CIPC_C2S_REF_STATE         = 0x19u,
    SE64_COOP_CIPC_C2S_ACTIVATE_REQUEST  = 0x1Au,
    SE64_COOP_CIPC_C2S_PICKUP_REQUEST    = 0x1Bu,
    SE64_COOP_CIPC_C2S_CONTAINER_OPEN    = 0x1Cu,
    SE64_COOP_CIPC_C2S_CONTAINER_DELTA   = 0x1Du,
    SE64_COOP_CIPC_C2S_CONTAINER_CLOSE   = 0x1Eu,
    SE64_COOP_CIPC_C2S_SNAPSHOT_UPLOAD   = 0x1Fu
};

/* Sidecar -> Client frame kinds (0x81..0x9E). */
enum Se64CoopCipcS2cKind64 {
    SE64_COOP_CIPC_S2C_WELCOME             = 0x81u,
    SE64_COOP_CIPC_S2C_REMOTE_PLAYER_STATE = 0x82u,
    SE64_COOP_CIPC_S2C_NPC_STATE_BATCH     = 0x83u,
    SE64_COOP_CIPC_S2C_WORLD_DELTA         = 0x84u,
    SE64_COOP_CIPC_S2C_CHAT_RECV           = 0x85u,
    SE64_COOP_CIPC_S2C_ITEM_GRANT_RECV     = 0x86u,
    SE64_COOP_CIPC_S2C_LEASH_STATUS        = 0x87u,
    SE64_COOP_CIPC_S2C_MEMBER_UPDATE       = 0x88u,
    SE64_COOP_CIPC_S2C_PARTY_WIPE          = 0x89u,
    SE64_COOP_CIPC_S2C_BG3_SESSION_START   = 0x8Au,
    SE64_COOP_CIPC_S2C_BG3_LINE            = 0x8Bu,
    SE64_COOP_CIPC_S2C_BG3_CHOICES         = 0x8Cu,
    SE64_COOP_CIPC_S2C_BG3_VOTE            = 0x8Du,
    SE64_COOP_CIPC_S2C_BG3_CHOICE_PICKED   = 0x8Eu,
    SE64_COOP_CIPC_S2C_BG3_SESSION_END     = 0x8Fu,
    SE64_COOP_CIPC_S2C_BG3_LISTEN_TOGGLE   = 0x90u,
    SE64_COOP_CIPC_S2C_EQUIPMENT           = 0x91u,
    SE64_COOP_CIPC_S2C_APPEARANCE          = 0x92u,
    SE64_COOP_CIPC_S2C_ANIM_EVENT          = 0x93u,
    SE64_COOP_CIPC_S2C_SPELL_CAST          = 0x94u,
    SE64_COOP_CIPC_S2C_HIT_REQUEST         = 0x95u,
    SE64_COOP_CIPC_S2C_HEALTH_UPDATE       = 0x96u,
    SE64_COOP_CIPC_S2C_DEATH               = 0x97u,
    SE64_COOP_CIPC_S2C_REF_STATE           = 0x98u,
    SE64_COOP_CIPC_S2C_ACTIVATE_REQUEST    = 0x99u,
    SE64_COOP_CIPC_S2C_PICKUP_REQUEST      = 0x9Au,
    SE64_COOP_CIPC_S2C_CONTAINER_DELTA     = 0x9Bu,
    SE64_COOP_CIPC_S2C_JOIN_GROUP_OFFER    = 0x9Cu,
    SE64_COOP_CIPC_S2C_CONTAINER_LEASE     = 0x9Du,
    SE64_COOP_CIPC_S2C_SNAPSHOT_STATUS     = 0x9Eu
};

#define SE64_COOP_CIPC_MAX_CONT_DELTAS 32u

typedef struct Se64CoopContainerItemDelta64 {
    uint32_t item_form_id;
    uint32_t item_plugin_index;
    int32_t  delta;
} Se64CoopContainerItemDelta64;

enum Se64CoopReviveAction64 {
    SE64_COOP_REVIVE_DOWNED  = 0u,
    SE64_COOP_REVIVE_START   = 1u,
    SE64_COOP_REVIVE_CANCEL  = 2u,
    SE64_COOP_REVIVE_DONE    = 3u,
    SE64_COOP_REVIVE_GIVE_UP = 4u
};

enum Se64CoopReviveMethod64 {
    SE64_COOP_REVIVE_METHOD_SPELL  = 0u,
    SE64_COOP_REVIVE_METHOD_SCROLL = 1u
};

enum Se64CoopWorldDeltaKind64 {
    SE64_COOP_WDELTA_QUEST_STAGE = 1u,
    SE64_COOP_WDELTA_WORLD_TIME  = 2u
};

enum Se64CoopMemberEvent64 {
    SE64_COOP_MEMBER_JOIN   = 0u,
    SE64_COOP_MEMBER_LEAVE  = 1u,
    SE64_COOP_MEMBER_UPDATE = 2u
};

enum Se64CoopMemberRole64 {
    SE64_COOP_CIPC_ROLE_GUEST     = 0u,
    SE64_COOP_CIPC_ROLE_AUTHORITY = 1u,
    SE64_COOP_CIPC_ROLE_JOINING   = 2u,
    SE64_COOP_ROLE_GUEST          = 0u,
    SE64_COOP_ROLE_JOINING        = 2u
};

enum Se64CoopPartyWipeAction64 {
    SE64_COOP_WIPE_RESPAWN_ALL   = 0u,
    SE64_COOP_WIPE_ROLLBACK_SOLO = 1u
};

enum Se64CoopCipcState64 {
    SE64_COOP_CIPC_DISABLED     = 0u,
    SE64_COOP_CIPC_DISCONNECTED = 1u,
    SE64_COOP_CIPC_CONNECTING   = 2u,
    SE64_COOP_CIPC_CONNECTED    = 3u
};

enum Se64CoopCipcErr64 {
    SE64_COOP_CIPC_OK                =   0,
    SE64_COOP_CIPC_ERR_ARG           =  -1,
    SE64_COOP_CIPC_ERR_TOO_LARGE     =  -2,
    SE64_COOP_CIPC_ERR_UNKNOWN_KIND  =  -3,
    SE64_COOP_CIPC_ERR_SHORT         =  -4,
    SE64_COOP_CIPC_ERR_TRAILING      =  -5,
    SE64_COOP_CIPC_ERR_BAD_UTF8      =  -6,
    SE64_COOP_CIPC_ERR_BAD_ENUM      =  -7,
    SE64_COOP_CIPC_ERR_BAD_COUNT     =  -8,
    SE64_COOP_CIPC_ERR_BAD_FLOAT     =  -9,
    SE64_COOP_CIPC_ERR_WOULDBLOCK    = -10,
    SE64_COOP_CIPC_ERR_NOT_CONNECTED = -11,
    SE64_COOP_CIPC_ERR_IO            = -12
};

/* ------------------------------------------------------------------------- U0 structs */

typedef struct Se64CoopU0AnimVar64 {
    uint8_t  index;
    uint16_t value;
} Se64CoopU0AnimVar64;

typedef struct Se64CoopU0PlayerState64 {
    uint8_t             proto_minor;
    uint16_t            sender_slot;
    uint32_t            tick;
    uint64_t            sample_time_us;
    uint32_t            cell_form_id;
    uint8_t             flags;
    float               pos[3];
    float               rot_z;
    float               rot_x;
    int16_t             vel_cms[3]; /* cm/s */
    uint8_t             move_dir;
    uint8_t             speed;
    uint16_t            anim_state_id;
    uint8_t             n_anim_vars;
    Se64CoopU0AnimVar64 anim_vars[SE64_COOP_MAX_ANIM_VARS];
    uint16_t            health_pct;
    uint16_t            magicka_pct;
    uint16_t            stamina_pct;
} Se64CoopU0PlayerState64;

typedef struct Se64CoopU0NpcEntry64 {
    uint32_t               net_id;
    Se64CoopU0PlayerState64 state;
} Se64CoopU0NpcEntry64;

typedef struct Se64CoopU0NpcBatch64 {
    uint8_t              proto_minor;
    uint16_t             sender_slot;
    uint32_t             tick;
    uint8_t              count;
    Se64CoopU0NpcEntry64 entries[SE64_COOP_CIPC_MAX_NPCS_PER_DG];
} Se64CoopU0NpcBatch64;

/* ------------------------------------------------------------------------- IPC event structs */

typedef struct Se64CoopClientHello64 {
    uint8_t  can_be_authority;
    uint16_t device_score;
    uint8_t  compat_hash[32];
    char     invite_uri[SE64_COOP_URI_MAX_LEN + 1u];
    char     world_name[SE64_COOP_WORLD_MAX];
    char     display_name[SE64_COOP_NAME_MAX];
    char     platform[SE64_COOP_CIPC_MAX_PLATFORM];
    char     build_id[SE64_COOP_CIPC_MAX_BUILD_ID];
} Se64CoopClientHello64;

typedef struct Se64CoopBg3ChoiceWire64 {
    uint32_t topic_form_id;
    uint32_t topic_plugin_index;
    uint32_t topic_info_form_id;
    uint32_t topic_info_plugin_index;
    uint8_t  said_before;
    char     prompt_text[SE64_COOP_CIPC_BG3_MAX_PROMPT + 1u];
} Se64CoopBg3ChoiceWire64;

typedef struct Se64CoopClientEvent64 {
    uint8_t kind; /* enum Se64CoopCipcS2cKind64 */
    union {
        struct {
            uint32_t player_id;
            uint16_t slot;
            uint32_t authority_id;
            uint64_t lease_epoch;
            uint64_t server_time_us;
            uint8_t  has_character;
            char     world_name[SE64_COOP_WORLD_MAX];
            char     snapshot_path[SE64_COOP_CIPC_MAX_PATH];
        } welcome;
        struct {
            uint32_t               player_id;
            Se64CoopU0PlayerState64 state;
        } remote_player;
        Se64CoopU0NpcBatch64 npc_batch;
        struct {
            uint8_t  delta_kind; /* enum Se64CoopWorldDeltaKind64 */
            uint64_t delta_seq;
            uint32_t quest_form_id;
            uint32_t quest_plugin_index;
            uint16_t quest_stage;
            float    game_hour;
            uint32_t days_passed;
            float    timescale;
            uint32_t weather_form_id;
        } world_delta;
        struct {
            uint32_t sender_player_id;
            uint64_t server_time_us;
            char     sender_name[SE64_COOP_NAME_MAX];
            char     text[SE64_COOP_CIPC_MAX_CHAT + 1u];
        } chat;
        struct {
            uint64_t grant_id;
            uint32_t form_id;
            uint32_t plugin_index;
            int32_t  count;
            uint8_t  source;
            uint32_t quest_form_id;
        } item_grant;
        struct {
            uint8_t  active;
            uint8_t  frozen_view;
            uint32_t warning_seconds;
            uint32_t group_cell_form_id;
            float    group_pos[3];
        } leash;
        struct {
            uint8_t  event_kind; /* enum Se64CoopMemberEvent64 */
            uint32_t player_id;
            uint16_t slot;
            uint8_t  role; /* enum Se64CoopMemberRole64 */
            uint8_t  downed;
            uint32_t rtt_ms;
            char     name[SE64_COOP_NAME_MAX];
            char     platform[SE64_COOP_CIPC_MAX_PLATFORM];
        } member;
        struct {
            uint64_t checkpoint_rev;
            uint8_t  action; /* enum Se64CoopPartyWipeAction64 */
        } party_wipe;
        struct {
            uint64_t session_id;
            uint32_t npc_form_id;
            uint32_t npc_plugin_index;
            uint32_t speaker_player_id;
            uint8_t  auto_listen_nearby;
            uint8_t  listener_count;
            uint32_t listener_player_ids[SE64_COOP_CIPC_BG3_MAX_LISTENERS];
            char     npc_name[SE64_COOP_CIPC_BG3_MAX_NPC_NAME + 1u];
        } bg3_session_start;
        struct {
            uint64_t session_id;
            uint32_t npc_form_id;
            uint32_t npc_plugin_index;
            uint32_t speaker_player_id;
            uint32_t topic_form_id;
            uint32_t topic_plugin_index;
            uint32_t topic_info_form_id;
            uint32_t topic_info_plugin_index;
            uint32_t response_index;
            uint32_t duration_ms;
            uint32_t emotion_type;
            char     subtitle_text[SE64_COOP_CIPC_BG3_MAX_SUBTITLE + 1u];
        } bg3_line;
        struct {
            uint64_t                session_id;
            uint32_t                npc_form_id;
            uint32_t                npc_plugin_index;
            uint8_t                 choice_count;
            Se64CoopBg3ChoiceWire64 choices[SE64_COOP_CIPC_BG3_MAX_CHOICES];
        } bg3_choices;
        struct {
            uint64_t session_id;
            uint32_t voter_player_id;
            uint32_t topic_form_id;
            uint32_t topic_plugin_index;
            uint32_t topic_info_form_id;
            uint32_t topic_info_plugin_index;
        } bg3_vote;
        struct {
            uint64_t session_id;
            uint32_t speaker_player_id;
            uint32_t topic_form_id;
            uint32_t topic_plugin_index;
            uint32_t topic_info_form_id;
            uint32_t topic_info_plugin_index;
            char     prompt_text[SE64_COOP_CIPC_BG3_MAX_PROMPT + 1u];
        } bg3_choice_picked;
        struct {
            uint64_t session_id;
            uint32_t npc_form_id;
            uint32_t npc_plugin_index;
            uint32_t speaker_player_id;
        } bg3_session_end;
        struct {
            uint64_t session_id;
            uint32_t npc_form_id;
            uint32_t npc_plugin_index;
            uint32_t player_id;
            uint8_t  listening;
        } bg3_listen_toggle;
        struct {
            uint32_t player_id;
            uint32_t right_fid;
            uint32_t left_fid;
            uint32_t ammo_fid;
            uint32_t shout_fid;
            uint32_t revision;
            uint8_t  armor_count;
            uint32_t armor_fids[SE64_COOP_CIPC_MAX_ARMOR_SLOTS];
        } equipment;
        struct {
            uint32_t player_id;
            uint32_t race_fid;
            uint8_t  female;
            uint8_t  head_part_count;
            uint8_t  tint_count;
            float    weight;
            float    height;
            uint32_t hair_fid;
            uint32_t eyes_fid;
            uint32_t hair_color;
            uint32_t skin_color;
            uint32_t blob_version;
            uint16_t morph_len;
            char     name[SE64_COOP_CIPC_MAX_APPEAR_NAME + 1u];
            uint32_t head_part_fids[SE64_COOP_CIPC_MAX_HEAD_PARTS];
            uint32_t tint_rgba[SE64_COOP_CIPC_MAX_TINTS];
            uint8_t  facegen_morphs[SE64_COOP_CIPC_MAX_MORPH_BYTES];
        } appearance;
        struct {
            uint32_t player_id;
            uint32_t event_id;
            uint32_t flags;
            uint32_t form_id;
            uint32_t tick;
        } anim_event;
        struct {
            uint32_t caster_id;
            uint32_t spell_fid;
            uint32_t hand;
            uint32_t phase;
            float    tx;
            float    ty;
            float    tz;
            uint32_t target_id;
            uint32_t tick;
        } spell_cast;
        struct {
            uint32_t attacker_player_id;
            uint32_t target_net_id;
            uint32_t weapon_fid;
            uint32_t weapon_plugin_index;
            float    damage;
            uint32_t flags;
            uint32_t tick;
        } hit_request;
        struct {
            uint32_t target_net_id;
            float    health;
            float    health_max;
            uint32_t tick;
        } health_update;
        struct {
            uint32_t target_net_id;
            uint32_t killer_id;
            uint32_t tick;
        } death;
        struct {
            uint32_t ref_form_id;
            uint32_t ref_plugin_index;
            uint8_t  enabled;
            uint8_t  deleted;
            uint8_t  lock_level;
            uint16_t open_state;
            float    pos[3];
        } ref_state;
        struct {
            uint32_t requester_player_id;
            uint32_t ref_form_id;
            uint32_t ref_plugin_index;
            uint32_t kind;
        } activate_request;
        struct {
            uint32_t requester_player_id;
            uint32_t ref_form_id;
            uint32_t ref_plugin_index;
        } pickup_request;
        struct {
            uint32_t container_form_id;
            uint32_t container_plugin_index;
            uint32_t by_player;
            uint8_t  item_count;
            Se64CoopContainerItemDelta64 items[SE64_COOP_CIPC_MAX_CONT_DELTAS];
        } container_delta;
        struct {
            uint32_t lead_player_id;
            uint32_t target_cell_form_id;
            uint32_t target_cell_plugin_index;
            float    target_pos[3];
            uint32_t door_ref_form_id;
            uint32_t door_ref_plugin_index;
        } join_group_offer;
        struct {
            uint32_t container_form_id;
            uint32_t container_plugin_index;
            uint32_t holder_player_id;
            uint8_t  granted;
        } container_lease;
        struct {
            uint64_t rev;
            uint64_t covers_delta_seq;
            uint8_t  flags; /* bit0 = committed, bit1 = load_required */
            char     path[SE64_COOP_CIPC_MAX_PATH];
        } snapshot_status;
    } u;
} Se64CoopClientEvent64;

typedef struct Se64CoopCipcStats64 {
    uint64_t frames_tx;
    uint64_t frames_rx;
    uint64_t bytes_tx;
    uint64_t bytes_rx;
    uint64_t bad_frames;
    uint64_t reconnects;
    uint64_t disconnects;
    uint64_t ctrl_tx_drops;
    uint64_t state_tx_drops;
    uint64_t rx_ring_drops;
    uint64_t tx_eagain;
} Se64CoopCipcStats64;

typedef struct Se64CoopClientIpc64 {
    uint8_t             enabled;
    uint8_t             state; /* enum Se64CoopCipcState64 */
    uint8_t             ever_connected;
    uint8_t             external_fd;
    int                 fd;
    char                socket_path[SE64_COOP_SOCKET_MAX];
    uint32_t            reconnect_min_ms;
    uint32_t            reconnect_max_ms;
    uint32_t            backoff_ms;
    uint64_t            next_connect_ns;
    uint32_t            poll_budget;
    uint32_t            tx_cap;
    Se64CoopCipcStats64 stats;

    /* Stream framing buffers (zero malloc). */
    uint32_t rx_len;
    uint32_t rx_expected;
    uint32_t rx_payload_len;
    uint8_t  rx_kind;
    uint32_t tx_off;
    uint32_t tx_len;
    uint8_t  rx_buf[SE64_COOP_CIPC_MAX_FRAME];
    uint8_t  tx_buf[SE64_COOP_CIPC_TX_BUF_CAP];

    /* Bounded RX decoded event ring. */
    uint32_t              rx_ring_head;
    uint32_t              rx_ring_tail;
    uint32_t              rx_ring_count;
    Se64CoopClientEvent64 rx_ring[SE64_COOP_CIPC_RX_RING_CAP];
} Se64CoopClientIpc64;

/* ------------------------------------------------------------------------- internal LE helpers */

static inline uint16_t se64_cipc_get_le16_(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t se64_cipc_get_le32_(const uint8_t *p) {
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static inline uint64_t se64_cipc_get_le64_(const uint8_t *p) {
    return (uint64_t)se64_cipc_get_le32_(p) | ((uint64_t)se64_cipc_get_le32_(p + 4u) << 32);
}

static inline float se64_cipc_get_f32_(const uint8_t *p) {
    uint32_t bits = se64_cipc_get_le32_(p);
    float f = 0.0f;
    memcpy(&f, &bits, 4u);
    return f;
}

static inline void se64_cipc_put_le16_(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void se64_cipc_put_le32_(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void se64_cipc_put_le64_(uint8_t *p, uint64_t v) {
    se64_cipc_put_le32_(p, (uint32_t)(v & 0xffffffffu));
    se64_cipc_put_le32_(p + 4u, (uint32_t)(v >> 32));
}

static inline void se64_cipc_put_f32_(uint8_t *p, float f) {
    uint32_t bits = 0u;
    memcpy(&bits, &f, 4u);
    se64_cipc_put_le32_(p, bits);
}

static inline uint64_t se64_cipc_now_ns_(void) {
    struct timespec ts;
#ifdef CLOCK_MONOTONIC
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
#else
    if (timespec_get(&ts, TIME_UTC) == 0) return 0u;
#endif
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

typedef struct Se64CipcRd_ {
    const uint8_t *b;
    size_t         len;
    size_t         pos;
} Se64CipcRd_;

static inline int se64_cipc_rd_take_(Se64CipcRd_ *r, size_t n, const uint8_t **out) {
    if (n > r->len - r->pos) return SE64_COOP_CIPC_ERR_SHORT;
    *out = r->b + r->pos;
    r->pos += n;
    return SE64_COOP_CIPC_OK;
}

static inline int se64_cipc_rd_u8_(Se64CipcRd_ *r, uint8_t *out) {
    const uint8_t *p = NULL;
    int rc = se64_cipc_rd_take_(r, 1u, &p);
    if (rc != 0) return rc;
    *out = p[0];
    return 0;
}

static inline int se64_cipc_rd_u16_(Se64CipcRd_ *r, uint16_t *out) {
    const uint8_t *p = NULL;
    int rc = se64_cipc_rd_take_(r, 2u, &p);
    if (rc != 0) return rc;
    *out = se64_cipc_get_le16_(p);
    return 0;
}

static inline int se64_cipc_rd_u32_(Se64CipcRd_ *r, uint32_t *out) {
    const uint8_t *p = NULL;
    int rc = se64_cipc_rd_take_(r, 4u, &p);
    if (rc != 0) return rc;
    *out = se64_cipc_get_le32_(p);
    return 0;
}

static inline int se64_cipc_rd_i32_(Se64CipcRd_ *r, int32_t *out) {
    uint32_t u = 0u;
    int rc = se64_cipc_rd_u32_(r, &u);
    if (rc != 0) return rc;
    memcpy(out, &u, 4u);
    return 0;
}

static inline int se64_cipc_rd_u64_(Se64CipcRd_ *r, uint64_t *out) {
    const uint8_t *p = NULL;
    int rc = se64_cipc_rd_take_(r, 8u, &p);
    if (rc != 0) return rc;
    *out = se64_cipc_get_le64_(p);
    return 0;
}

static inline int se64_cipc_rd_f32_(Se64CipcRd_ *r, float *out) {
    const uint8_t *p = NULL;
    int rc = se64_cipc_rd_take_(r, 4u, &p);
    if (rc != 0) return rc;
    *out = se64_cipc_get_f32_(p);
    return 0;
}

static inline int se64_cipc_rd_str_into_(Se64CipcRd_ *r, char *dst, size_t dst_cap,
                                         size_t max_len, int reject_ctrl) {
    uint16_t slen = 0u;
    const uint8_t *p = NULL;
    int rc = se64_cipc_rd_u16_(r, &slen);
    if (rc != 0) return rc;
    if ((size_t)slen > max_len || (size_t)slen >= dst_cap) return SE64_COOP_CIPC_ERR_TOO_LARGE;
    rc = se64_cipc_rd_take_(r, slen, &p);
    if (rc != 0) return rc;
    if (!se64_coop_uri_utf8_valid_(p, slen)) return SE64_COOP_CIPC_ERR_BAD_UTF8;
    if (reject_ctrl && se64_coop_uri_has_ctrl_((const char *)p, slen)) {
        return SE64_COOP_CIPC_ERR_BAD_UTF8;
    }
    if (slen > 0u) memcpy(dst, p, slen);
    dst[slen] = '\0';
    return 0;
}

/* ------------------------------------------------------------------------- U0 packed codecs */

/* Encode packed U0 PlayerState body (50 B + 3*n_anim_vars, exact PROTOCOL.md §6 layout). */
static inline int se64_coop_u0_encode_ps_body64(uint8_t *out, size_t cap,
                                                const Se64CoopU0PlayerState64 *ps,
                                                size_t *out_len) {
    if (!out || !ps || !out_len) return SE64_COOP_CIPC_ERR_ARG;
    if (ps->n_anim_vars > SE64_COOP_MAX_ANIM_VARS) return SE64_COOP_CIPC_ERR_BAD_COUNT;
    for (unsigned i = 0u; i < 3u; ++i) {
        if (!isfinite(ps->pos[i]) || fabsf(ps->pos[i]) > SE64_COOP_INTERP_MAX_COORD) {
            return SE64_COOP_CIPC_ERR_BAD_FLOAT;
        }
    }
    if (!isfinite(ps->rot_z) || !isfinite(ps->rot_x)) return SE64_COOP_CIPC_ERR_BAD_FLOAT;
    if (ps->health_pct > 10000u || ps->magicka_pct > 10000u || ps->stamina_pct > 10000u) {
        return SE64_COOP_CIPC_ERR_BAD_ENUM;
    }

    size_t need = 50u + (size_t)ps->n_anim_vars * 3u;
    if (need > cap) return SE64_COOP_CIPC_ERR_TOO_LARGE;

    se64_cipc_put_le64_(out + 0u, ps->sample_time_us);
    se64_cipc_put_le32_(out + 8u, ps->cell_form_id);
    out[12u] = ps->flags;
    se64_cipc_put_f32_(out + 13u, ps->pos[0]);
    se64_cipc_put_f32_(out + 17u, ps->pos[1]);
    se64_cipc_put_f32_(out + 21u, ps->pos[2]);
    se64_cipc_put_f32_(out + 25u, ps->rot_z);
    se64_cipc_put_f32_(out + 29u, ps->rot_x);
    for (unsigned i = 0u; i < 3u; ++i) {
        uint16_t vu = 0u;
        memcpy(&vu, &ps->vel_cms[i], 2u);
        se64_cipc_put_le16_(out + 33u + i * 2u, vu);
    }
    out[39u] = ps->move_dir;
    out[40u] = ps->speed;
    se64_cipc_put_le16_(out + 41u, ps->anim_state_id);
    out[43u] = ps->n_anim_vars;
    size_t pos = 44u;
    for (uint8_t i = 0u; i < ps->n_anim_vars; ++i) {
        out[pos++] = ps->anim_vars[i].index;
        se64_cipc_put_le16_(out + pos, ps->anim_vars[i].value);
        pos += 2u;
    }
    se64_cipc_put_le16_(out + pos + 0u, ps->health_pct);
    se64_cipc_put_le16_(out + pos + 2u, ps->magicka_pct);
    se64_cipc_put_le16_(out + pos + 4u, ps->stamina_pct);
    *out_len = need;
    return SE64_COOP_CIPC_OK;
}

static inline int se64_coop_u0_decode_ps_body_(Se64CipcRd_ *r, Se64CoopU0PlayerState64 *out) {
    const uint8_t *head = NULL;
    int rc = se64_cipc_rd_take_(r, 44u, &head);
    if (rc != 0) return rc;

    out->sample_time_us = se64_cipc_get_le64_(head + 0u);
    out->cell_form_id   = se64_cipc_get_le32_(head + 8u);
    out->flags          = head[12u];
    out->pos[0]         = se64_cipc_get_f32_(head + 13u);
    out->pos[1]         = se64_cipc_get_f32_(head + 17u);
    out->pos[2]         = se64_cipc_get_f32_(head + 21u);
    out->rot_z          = se64_cipc_get_f32_(head + 25u);
    out->rot_x          = se64_cipc_get_f32_(head + 29u);
    for (unsigned i = 0u; i < 3u; ++i) {
        if (!isfinite(out->pos[i]) || fabsf(out->pos[i]) > SE64_COOP_INTERP_MAX_COORD) {
            return SE64_COOP_CIPC_ERR_BAD_FLOAT;
        }
        uint16_t vu = se64_cipc_get_le16_(head + 33u + i * 2u);
        memcpy(&out->vel_cms[i], &vu, 2u);
    }
    if (!isfinite(out->rot_z) || !isfinite(out->rot_x)) return SE64_COOP_CIPC_ERR_BAD_FLOAT;
    out->move_dir      = head[39u];
    out->speed         = head[40u];
    out->anim_state_id = se64_cipc_get_le16_(head + 41u);
    out->n_anim_vars   = head[43u];
    if (out->n_anim_vars > SE64_COOP_MAX_ANIM_VARS) return SE64_COOP_CIPC_ERR_BAD_COUNT;

    for (uint8_t i = 0u; i < out->n_anim_vars; ++i) {
        const uint8_t *vp = NULL;
        rc = se64_cipc_rd_take_(r, 3u, &vp);
        if (rc != 0) return rc;
        out->anim_vars[i].index = vp[0];
        out->anim_vars[i].value = se64_cipc_get_le16_(vp + 1u);
    }

    const uint8_t *tail = NULL;
    rc = se64_cipc_rd_take_(r, 6u, &tail);
    if (rc != 0) return rc;
    out->health_pct  = se64_cipc_get_le16_(tail + 0u);
    out->magicka_pct = se64_cipc_get_le16_(tail + 2u);
    out->stamina_pct = se64_cipc_get_le16_(tail + 4u);
    if (out->health_pct > 10000u || out->magicka_pct > 10000u || out->stamina_pct > 10000u) {
        return SE64_COOP_CIPC_ERR_BAD_ENUM;
    }
    return SE64_COOP_CIPC_OK;
}

/* Encode complete packed U0 PlayerState datagram (8 B header + body, 58..82 B). */
static inline int se64_coop_u0_encode_player_dgram64(uint8_t *out, size_t cap,
                                                     const Se64CoopU0PlayerState64 *ps,
                                                     size_t *out_len) {
    if (!out || !ps || !out_len || cap < 58u) return SE64_COOP_CIPC_ERR_ARG;
    out[0u] = (uint8_t)SE64_COOP_U0_TAG_PLAYER_STATE;
    out[1u] = ps->proto_minor;
    se64_cipc_put_le16_(out + 2u, ps->sender_slot);
    se64_cipc_put_le32_(out + 4u, ps->tick);
    size_t blen = 0u;
    int rc = se64_coop_u0_encode_ps_body64(out + 8u, cap - 8u, ps, &blen);
    if (rc != 0) return rc;
    if (8u + blen > SE64_COOP_CIPC_MAX_DATAGRAM) return SE64_COOP_CIPC_ERR_TOO_LARGE;
    *out_len = 8u + blen;
    return SE64_COOP_CIPC_OK;
}

/* Strictly decode complete packed U0 PlayerState datagram. */
static inline int se64_coop_u0_decode_player_dgram64(const uint8_t *raw, size_t raw_len,
                                                     Se64CoopU0PlayerState64 *out) {
    if (!raw || !out || raw_len < 8u) return SE64_COOP_CIPC_ERR_SHORT;
    if (raw_len > SE64_COOP_CIPC_MAX_DATAGRAM) return SE64_COOP_CIPC_ERR_TOO_LARGE;
    if (raw[0u] != (uint8_t)SE64_COOP_U0_TAG_PLAYER_STATE) return SE64_COOP_CIPC_ERR_BAD_ENUM;
    memset(out, 0, sizeof(*out));
    out->proto_minor = raw[1u];
    out->sender_slot = se64_cipc_get_le16_(raw + 2u);
    out->tick        = se64_cipc_get_le32_(raw + 4u);
    Se64CipcRd_ r;
    r.b = raw + 8u;
    r.len = raw_len - 8u;
    r.pos = 0u;
    int rc = se64_coop_u0_decode_ps_body_(&r, out);
    if (rc != 0) return rc;
    if (r.pos != r.len) return SE64_COOP_CIPC_ERR_TRAILING;
    return SE64_COOP_CIPC_OK;
}

/* Encode complete packed U0 NpcState datagram (tag=2, 1..=12 entries, <= 1100 B). */
static inline int se64_coop_u0_encode_npc_dgram64(uint8_t *out, size_t cap,
                                                  const Se64CoopU0NpcBatch64 *batch,
                                                  size_t *out_len) {
    if (!out || !batch || !out_len || cap < 9u) return SE64_COOP_CIPC_ERR_ARG;
    if (batch->count == 0u || batch->count > SE64_COOP_CIPC_MAX_NPCS_PER_DG) {
        return SE64_COOP_CIPC_ERR_BAD_COUNT;
    }
    out[0u] = (uint8_t)SE64_COOP_U0_TAG_NPC_STATE;
    out[1u] = batch->proto_minor;
    se64_cipc_put_le16_(out + 2u, batch->sender_slot);
    se64_cipc_put_le32_(out + 4u, batch->tick);
    out[8u] = batch->count;
    size_t pos = 9u;
    for (uint8_t i = 0u; i < batch->count; ++i) {
        if (pos + 4u > cap || pos + 4u > SE64_COOP_CIPC_MAX_DATAGRAM) {
            return SE64_COOP_CIPC_ERR_TOO_LARGE;
        }
        se64_cipc_put_le32_(out + pos, batch->entries[i].net_id);
        pos += 4u;
        size_t blen = 0u;
        int rc = se64_coop_u0_encode_ps_body64(out + pos, cap - pos, &batch->entries[i].state, &blen);
        if (rc != 0) return rc;
        pos += blen;
        if (pos > SE64_COOP_CIPC_MAX_DATAGRAM) return SE64_COOP_CIPC_ERR_TOO_LARGE;
    }
    *out_len = pos;
    return SE64_COOP_CIPC_OK;
}

/* Strictly decode complete packed U0 NpcState datagram (tag=2, 1..=12 entries). */
static inline int se64_coop_u0_decode_npc_dgram64(const uint8_t *raw, size_t raw_len,
                                                  Se64CoopU0NpcBatch64 *out) {
    if (!raw || !out || raw_len < 9u) return SE64_COOP_CIPC_ERR_SHORT;
    if (raw_len > SE64_COOP_CIPC_MAX_DATAGRAM) return SE64_COOP_CIPC_ERR_TOO_LARGE;
    if (raw[0u] != (uint8_t)SE64_COOP_U0_TAG_NPC_STATE) return SE64_COOP_CIPC_ERR_BAD_ENUM;
    memset(out, 0, sizeof(*out));
    out->proto_minor = raw[1u];
    out->sender_slot = se64_cipc_get_le16_(raw + 2u);
    out->tick        = se64_cipc_get_le32_(raw + 4u);
    uint8_t count = raw[8u];
    if (count == 0u || count > SE64_COOP_CIPC_MAX_NPCS_PER_DG) return SE64_COOP_CIPC_ERR_BAD_COUNT;
    out->count = count;

    Se64CipcRd_ r;
    r.b = raw + 9u;
    r.len = raw_len - 9u;
    r.pos = 0u;
    for (uint8_t i = 0u; i < count; ++i) {
        int rc = se64_cipc_rd_u32_(&r, &out->entries[i].net_id);
        if (rc != 0) return rc;
        out->entries[i].state.proto_minor = out->proto_minor;
        out->entries[i].state.sender_slot = out->sender_slot;
        out->entries[i].state.tick        = out->tick;
        rc = se64_coop_u0_decode_ps_body_(&r, &out->entries[i].state);
        if (rc != 0) return rc;
    }
    if (r.pos != r.len) return SE64_COOP_CIPC_ERR_TRAILING;
    return SE64_COOP_CIPC_OK;
}

/* Helper: convert packed U0 PlayerState into interpolation sample. */
static inline void se64_coop_u0_to_interp_sample64(const Se64CoopU0PlayerState64 *ps,
                                                   Se64CoopEntitySample64 *out) {
    memset(out, 0, sizeof(*out));
    out->sample_time_us = ps->sample_time_us;
    out->cell_form_id   = ps->cell_form_id;
    out->flags          = ps->flags;
    out->pos[0]         = ps->pos[0];
    out->pos[1]         = ps->pos[1];
    out->pos[2]         = ps->pos[2];
    out->rot_z          = ps->rot_z;
    out->rot_x          = ps->rot_x;
    out->vel[0]         = (float)ps->vel_cms[0] * SE64_COOP_INTERP_CM_TO_UNITS;
    out->vel[1]         = (float)ps->vel_cms[1] * SE64_COOP_INTERP_CM_TO_UNITS;
    out->vel[2]         = (float)ps->vel_cms[2] * SE64_COOP_INTERP_CM_TO_UNITS;
    out->move_dir       = ps->move_dir;
    out->speed          = ps->speed;
    out->anim_state_id  = ps->anim_state_id;
    out->n_anim_vars    = ps->n_anim_vars;
    for (uint8_t i = 0u; i < ps->n_anim_vars && i < SE64_COOP_MAX_ANIM_VARS; ++i) {
        out->anim_var_idx[i] = ps->anim_vars[i].index;
        out->anim_var_val[i] = ps->anim_vars[i].value;
    }
    out->health_pct  = ps->health_pct;
    out->magicka_pct = ps->magicka_pct;
    out->stamina_pct = ps->stamina_pct;
}

/* ------------------------------------------------------------------------- frame codec */

static inline int se64_coop_cipc_is_s2c_kind64(uint8_t k) {
    return k >= (uint8_t)SE64_COOP_CIPC_S2C_WELCOME &&
           k <= (uint8_t)SE64_COOP_CIPC_S2C_SNAPSHOT_STATUS;
}

static inline int se64_coop_cipc_is_c2s_kind64(uint8_t k) {
    return k >= (uint8_t)SE64_COOP_CIPC_C2S_HELLO &&
           k <= (uint8_t)SE64_COOP_CIPC_C2S_SNAPSHOT_UPLOAD;
}

static inline int se64_coop_cipc_encode_hdr64(uint8_t hdr[SE64_COOP_CIPC_HDR_LEN],
                                              uint32_t payload_len,
                                              uint8_t kind) {
    if (!hdr) return SE64_COOP_CIPC_ERR_ARG;
    if (payload_len > SE64_COOP_CIPC_MAX_PAYLOAD) return SE64_COOP_CIPC_ERR_TOO_LARGE;
    se64_cipc_put_le32_(hdr, payload_len);
    hdr[4u] = kind;
    return SE64_COOP_CIPC_OK;
}

static inline int se64_coop_cipc_decode_s2c_payload64(uint8_t kind,
                                                      const uint8_t *payload,
                                                      size_t payload_len,
                                                      Se64CoopClientEvent64 *ev) {
    if (!ev || (!payload && payload_len > 0u)) return SE64_COOP_CIPC_ERR_ARG;
    if (payload_len > SE64_COOP_CIPC_MAX_PAYLOAD) return SE64_COOP_CIPC_ERR_TOO_LARGE;
    memset(ev, 0, sizeof(*ev));
    ev->kind = kind;

    Se64CipcRd_ r;
    r.b = payload;
    r.len = payload_len;
    r.pos = 0u;
    int rc = 0;

    switch (kind) {
    case SE64_COOP_CIPC_S2C_WELCOME:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.welcome.player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u16_(&r, &ev->u.welcome.slot)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.welcome.authority_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.welcome.lease_epoch)) != 0) return rc;
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.welcome.server_time_us)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.welcome.has_character)) != 0) return rc;
        if (ev->u.welcome.has_character > 1u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
        if ((rc = se64_cipc_rd_str_into_(&r, ev->u.welcome.world_name,
                                         sizeof(ev->u.welcome.world_name),
                                         SE64_COOP_WORLD_MAX - 1u, 1)) != 0) return rc;
        if ((rc = se64_cipc_rd_str_into_(&r, ev->u.welcome.snapshot_path,
                                         sizeof(ev->u.welcome.snapshot_path),
                                         SE64_COOP_CIPC_MAX_PATH - 1u, 1)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_REMOTE_PLAYER_STATE: {
        uint16_t raw_len = 0u;
        const uint8_t *raw = NULL;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.remote_player.player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u16_(&r, &raw_len)) != 0) return rc;
        if ((rc = se64_cipc_rd_take_(&r, raw_len, &raw)) != 0) return rc;
        if ((rc = se64_coop_u0_decode_player_dgram64(raw, raw_len,
                                                     &ev->u.remote_player.state)) != 0) {
            return rc;
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_NPC_STATE_BATCH: {
        uint16_t raw_len = 0u;
        const uint8_t *raw = NULL;
        if ((rc = se64_cipc_rd_u16_(&r, &raw_len)) != 0) return rc;
        if ((rc = se64_cipc_rd_take_(&r, raw_len, &raw)) != 0) return rc;
        if ((rc = se64_coop_u0_decode_npc_dgram64(raw, raw_len, &ev->u.npc_batch)) != 0) {
            return rc;
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_WORLD_DELTA: {
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.world_delta.delta_kind)) != 0) return rc;
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.world_delta.delta_seq)) != 0) return rc;
        if (ev->u.world_delta.delta_kind == SE64_COOP_WDELTA_QUEST_STAGE) {
            if ((rc = se64_cipc_rd_u32_(&r, &ev->u.world_delta.quest_form_id)) != 0) return rc;
            if ((rc = se64_cipc_rd_u32_(&r, &ev->u.world_delta.quest_plugin_index)) != 0) return rc;
            if ((rc = se64_cipc_rd_u16_(&r, &ev->u.world_delta.quest_stage)) != 0) return rc;
        } else if (ev->u.world_delta.delta_kind == SE64_COOP_WDELTA_WORLD_TIME) {
            if ((rc = se64_cipc_rd_f32_(&r, &ev->u.world_delta.game_hour)) != 0) return rc;
            if ((rc = se64_cipc_rd_u32_(&r, &ev->u.world_delta.days_passed)) != 0) return rc;
            if ((rc = se64_cipc_rd_f32_(&r, &ev->u.world_delta.timescale)) != 0) return rc;
            if ((rc = se64_cipc_rd_u32_(&r, &ev->u.world_delta.weather_form_id)) != 0) return rc;
            if (!isfinite(ev->u.world_delta.game_hour) ||
                ev->u.world_delta.game_hour < 0.0f || ev->u.world_delta.game_hour > 24.0f ||
                !isfinite(ev->u.world_delta.timescale) ||
                ev->u.world_delta.timescale < 0.0f || ev->u.world_delta.timescale > 10000.0f) {
                return SE64_COOP_CIPC_ERR_BAD_FLOAT;
            }
        } else {
            return SE64_COOP_CIPC_ERR_BAD_ENUM;
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_CHAT_RECV:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.chat.sender_player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.chat.server_time_us)) != 0) return rc;
        if ((rc = se64_cipc_rd_str_into_(&r, ev->u.chat.sender_name,
                                         sizeof(ev->u.chat.sender_name),
                                         SE64_COOP_NAME_MAX - 1u, 1)) != 0) return rc;
        if ((rc = se64_cipc_rd_str_into_(&r, ev->u.chat.text,
                                         sizeof(ev->u.chat.text),
                                         SE64_COOP_CIPC_MAX_CHAT, 1)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_ITEM_GRANT_RECV:
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.item_grant.grant_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.item_grant.form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.item_grant.plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_i32_(&r, &ev->u.item_grant.count)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.item_grant.source)) != 0) return rc;
        if (ev->u.item_grant.source > 5u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.item_grant.quest_form_id)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_LEASH_STATUS:
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.leash.active)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.leash.frozen_view)) != 0) return rc;
        if (ev->u.leash.active > 1u || ev->u.leash.frozen_view > 1u) {
            return SE64_COOP_CIPC_ERR_BAD_ENUM;
        }
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.leash.warning_seconds)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.leash.group_cell_form_id)) != 0) return rc;
        for (unsigned i = 0u; i < 3u; ++i) {
            if ((rc = se64_cipc_rd_f32_(&r, &ev->u.leash.group_pos[i])) != 0) return rc;
            if (!isfinite(ev->u.leash.group_pos[i]) ||
                fabsf(ev->u.leash.group_pos[i]) > SE64_COOP_INTERP_MAX_COORD) {
                return SE64_COOP_CIPC_ERR_BAD_FLOAT;
            }
        }
        break;

    case SE64_COOP_CIPC_S2C_MEMBER_UPDATE:
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.member.event_kind)) != 0) return rc;
        if (ev->u.member.event_kind > SE64_COOP_MEMBER_UPDATE) return SE64_COOP_CIPC_ERR_BAD_ENUM;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.member.player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u16_(&r, &ev->u.member.slot)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.member.role)) != 0) return rc;
        if (ev->u.member.role > SE64_COOP_ROLE_JOINING) return SE64_COOP_CIPC_ERR_BAD_ENUM;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.member.downed)) != 0) return rc;
        if (ev->u.member.downed > 1u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.member.rtt_ms)) != 0) return rc;
        if ((rc = se64_cipc_rd_str_into_(&r, ev->u.member.name,
                                         sizeof(ev->u.member.name),
                                         SE64_COOP_NAME_MAX - 1u, 1)) != 0) return rc;
        if ((rc = se64_cipc_rd_str_into_(&r, ev->u.member.platform,
                                         sizeof(ev->u.member.platform),
                                         SE64_COOP_CIPC_MAX_PLATFORM - 1u, 1)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_PARTY_WIPE:
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.party_wipe.checkpoint_rev)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.party_wipe.action)) != 0) return rc;
        if (ev->u.party_wipe.action > SE64_COOP_WIPE_ROLLBACK_SOLO) {
            return SE64_COOP_CIPC_ERR_BAD_ENUM;
        }
        break;

    case SE64_COOP_CIPC_S2C_BG3_SESSION_START:
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.bg3_session_start.session_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_session_start.npc_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_session_start.npc_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_session_start.speaker_player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.bg3_session_start.auto_listen_nearby)) != 0) return rc;
        if (ev->u.bg3_session_start.auto_listen_nearby > 1u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.bg3_session_start.listener_count)) != 0) return rc;
        if (ev->u.bg3_session_start.listener_count > SE64_COOP_CIPC_BG3_MAX_LISTENERS) {
            return SE64_COOP_CIPC_ERR_BAD_COUNT;
        }
        for (uint8_t i = 0u; i < ev->u.bg3_session_start.listener_count; ++i) {
            if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_session_start.listener_player_ids[i])) != 0) {
                return rc;
            }
        }
        if ((rc = se64_cipc_rd_str_into_(&r, ev->u.bg3_session_start.npc_name,
                                         sizeof(ev->u.bg3_session_start.npc_name),
                                         SE64_COOP_CIPC_BG3_MAX_NPC_NAME, 1)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_BG3_LINE:
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.bg3_line.session_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_line.npc_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_line.npc_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_line.speaker_player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_line.topic_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_line.topic_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_line.topic_info_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_line.topic_info_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_line.response_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_line.duration_ms)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_line.emotion_type)) != 0) return rc;
        if ((rc = se64_cipc_rd_str_into_(&r, ev->u.bg3_line.subtitle_text,
                                         sizeof(ev->u.bg3_line.subtitle_text),
                                         SE64_COOP_CIPC_BG3_MAX_SUBTITLE, 1)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_BG3_CHOICES:
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.bg3_choices.session_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_choices.npc_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_choices.npc_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.bg3_choices.choice_count)) != 0) return rc;
        if (ev->u.bg3_choices.choice_count > SE64_COOP_CIPC_BG3_MAX_CHOICES) {
            return SE64_COOP_CIPC_ERR_BAD_COUNT;
        }
        for (uint8_t i = 0u; i < ev->u.bg3_choices.choice_count; ++i) {
            Se64CoopBg3ChoiceWire64 *ch = &ev->u.bg3_choices.choices[i];
            if ((rc = se64_cipc_rd_u32_(&r, &ch->topic_form_id)) != 0) return rc;
            if ((rc = se64_cipc_rd_u32_(&r, &ch->topic_plugin_index)) != 0) return rc;
            if ((rc = se64_cipc_rd_u32_(&r, &ch->topic_info_form_id)) != 0) return rc;
            if ((rc = se64_cipc_rd_u32_(&r, &ch->topic_info_plugin_index)) != 0) return rc;
            if ((rc = se64_cipc_rd_u8_(&r, &ch->said_before)) != 0) return rc;
            if (ch->said_before > 1u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
            if ((rc = se64_cipc_rd_str_into_(&r, ch->prompt_text,
                                             sizeof(ch->prompt_text),
                                             SE64_COOP_CIPC_BG3_MAX_PROMPT, 1)) != 0) return rc;
        }
        break;

    case SE64_COOP_CIPC_S2C_BG3_VOTE:
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.bg3_vote.session_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_vote.voter_player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_vote.topic_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_vote.topic_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_vote.topic_info_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_vote.topic_info_plugin_index)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_BG3_CHOICE_PICKED:
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.bg3_choice_picked.session_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_choice_picked.speaker_player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_choice_picked.topic_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_choice_picked.topic_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_choice_picked.topic_info_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_choice_picked.topic_info_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_str_into_(&r, ev->u.bg3_choice_picked.prompt_text,
                                         sizeof(ev->u.bg3_choice_picked.prompt_text),
                                         SE64_COOP_CIPC_BG3_MAX_PROMPT, 1)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_BG3_SESSION_END:
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.bg3_session_end.session_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_session_end.npc_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_session_end.npc_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_session_end.speaker_player_id)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_BG3_LISTEN_TOGGLE:
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.bg3_listen_toggle.session_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_listen_toggle.npc_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_listen_toggle.npc_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.bg3_listen_toggle.player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.bg3_listen_toggle.listening)) != 0) return rc;
        if (ev->u.bg3_listen_toggle.listening > 1u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
        break;

    case SE64_COOP_CIPC_S2C_EQUIPMENT:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.equipment.player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.equipment.right_fid)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.equipment.left_fid)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.equipment.ammo_fid)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.equipment.shout_fid)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.equipment.revision)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.equipment.armor_count)) != 0) return rc;
        if (ev->u.equipment.armor_count > SE64_COOP_CIPC_MAX_ARMOR_SLOTS) {
            return SE64_COOP_CIPC_ERR_BAD_COUNT;
        }
        for (uint8_t i = 0u; i < ev->u.equipment.armor_count; ++i) {
            if ((rc = se64_cipc_rd_u32_(&r, &ev->u.equipment.armor_fids[i])) != 0) return rc;
        }
        break;

    case SE64_COOP_CIPC_S2C_APPEARANCE: {
        uint8_t reserved = 0u, name_len = 0u;
        const uint8_t *raw = NULL;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.appearance.player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.appearance.race_fid)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.appearance.female)) != 0) return rc;
        if (ev->u.appearance.female > 1u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.appearance.head_part_count)) != 0) return rc;
        if (ev->u.appearance.head_part_count > SE64_COOP_CIPC_MAX_HEAD_PARTS) {
            return SE64_COOP_CIPC_ERR_BAD_COUNT;
        }
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.appearance.tint_count)) != 0) return rc;
        if (ev->u.appearance.tint_count > SE64_COOP_CIPC_MAX_TINTS) {
            return SE64_COOP_CIPC_ERR_BAD_COUNT;
        }
        if ((rc = se64_cipc_rd_u8_(&r, &reserved)) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.appearance.weight)) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.appearance.height)) != 0) return rc;
        if (!isfinite(ev->u.appearance.weight) || !isfinite(ev->u.appearance.height)) {
            return SE64_COOP_CIPC_ERR_BAD_FLOAT;
        }
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.appearance.hair_fid)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.appearance.eyes_fid)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.appearance.hair_color)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.appearance.skin_color)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.appearance.blob_version)) != 0) return rc;
        if ((rc = se64_cipc_rd_u16_(&r, &ev->u.appearance.morph_len)) != 0) return rc;
        if (ev->u.appearance.morph_len > SE64_COOP_CIPC_MAX_MORPH_BYTES) {
            return SE64_COOP_CIPC_ERR_TOO_LARGE;
        }
        if ((rc = se64_cipc_rd_u8_(&r, &name_len)) != 0) return rc;
        if (name_len > SE64_COOP_CIPC_MAX_APPEAR_NAME) return SE64_COOP_CIPC_ERR_TOO_LARGE;
        if ((rc = se64_cipc_rd_take_(&r, name_len, &raw)) != 0) return rc;
        if (name_len > 0u) {
            if (!se64_coop_uri_utf8_valid_(raw, name_len) ||
                se64_coop_uri_has_ctrl_((const char *)raw, name_len)) {
                return SE64_COOP_CIPC_ERR_BAD_UTF8;
            }
            memcpy(ev->u.appearance.name, raw, name_len);
        }
        ev->u.appearance.name[name_len] = '\0';
        for (uint8_t i = 0u; i < ev->u.appearance.head_part_count; ++i) {
            if ((rc = se64_cipc_rd_u32_(&r, &ev->u.appearance.head_part_fids[i])) != 0) return rc;
        }
        for (uint8_t i = 0u; i < ev->u.appearance.tint_count; ++i) {
            if ((rc = se64_cipc_rd_u32_(&r, &ev->u.appearance.tint_rgba[i])) != 0) return rc;
        }
        if (ev->u.appearance.morph_len > 0u) {
            if ((rc = se64_cipc_rd_take_(&r, ev->u.appearance.morph_len, &raw)) != 0) return rc;
            memcpy(ev->u.appearance.facegen_morphs, raw, ev->u.appearance.morph_len);
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_ANIM_EVENT:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.anim_event.player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.anim_event.event_id)) != 0) return rc;
        if (ev->u.anim_event.event_id > SE64_COOP_CIPC_MAX_ANIM_EVENT_ID) {
            return SE64_COOP_CIPC_ERR_BAD_ENUM;
        }
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.anim_event.flags)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.anim_event.form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.anim_event.tick)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_SPELL_CAST:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.spell_cast.caster_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.spell_cast.spell_fid)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.spell_cast.hand)) != 0) return rc;
        if (ev->u.spell_cast.hand > 3u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.spell_cast.phase)) != 0) return rc;
        if (ev->u.spell_cast.phase > 2u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.spell_cast.tx)) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.spell_cast.ty)) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.spell_cast.tz)) != 0) return rc;
        if (!isfinite(ev->u.spell_cast.tx) || !isfinite(ev->u.spell_cast.ty) ||
            !isfinite(ev->u.spell_cast.tz)) {
            return SE64_COOP_CIPC_ERR_BAD_FLOAT;
        }
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.spell_cast.target_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.spell_cast.tick)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_HIT_REQUEST:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.hit_request.attacker_player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.hit_request.target_net_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.hit_request.weapon_fid)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.hit_request.weapon_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.hit_request.damage)) != 0) return rc;
        if (!isfinite(ev->u.hit_request.damage) || ev->u.hit_request.damage < 0.0f ||
            ev->u.hit_request.damage > 100000.0f) {
            return SE64_COOP_CIPC_ERR_BAD_FLOAT;
        }
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.hit_request.flags)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.hit_request.tick)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_HEALTH_UPDATE:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.health_update.target_net_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.health_update.health)) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.health_update.health_max)) != 0) return rc;
        if (!isfinite(ev->u.health_update.health) || ev->u.health_update.health < 0.0f ||
            !isfinite(ev->u.health_update.health_max) || ev->u.health_update.health_max <= 0.0f) {
            return SE64_COOP_CIPC_ERR_BAD_FLOAT;
        }
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.health_update.tick)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_DEATH:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.death.target_net_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.death.killer_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.death.tick)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_REF_STATE: {
        uint8_t flags = 0u;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.ref_state.ref_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.ref_state.ref_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &flags)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.ref_state.lock_level)) != 0) return rc;
        if ((rc = se64_cipc_rd_u16_(&r, &ev->u.ref_state.open_state)) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.ref_state.pos[0])) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.ref_state.pos[1])) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.ref_state.pos[2])) != 0) return rc;
        if (!isfinite(ev->u.ref_state.pos[0]) || !isfinite(ev->u.ref_state.pos[1]) ||
            !isfinite(ev->u.ref_state.pos[2])) {
            return SE64_COOP_CIPC_ERR_BAD_FLOAT;
        }
        ev->u.ref_state.enabled = (flags & 1u) ? 1u : 0u;
        ev->u.ref_state.deleted = (flags & 2u) ? 1u : 0u;
        break;
    }

    case SE64_COOP_CIPC_S2C_ACTIVATE_REQUEST:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.activate_request.requester_player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.activate_request.ref_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.activate_request.ref_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.activate_request.kind)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_PICKUP_REQUEST:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.pickup_request.requester_player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.pickup_request.ref_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.pickup_request.ref_plugin_index)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_CONTAINER_DELTA: {
        uint8_t cnt = 0u;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.container_delta.container_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.container_delta.container_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.container_delta.by_player)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &cnt)) != 0) return rc;
        if (cnt > SE64_COOP_CIPC_MAX_CONT_DELTAS) return SE64_COOP_CIPC_ERR_TOO_LARGE;
        ev->u.container_delta.item_count = cnt;
        for (uint8_t i = 0u; i < cnt; ++i) {
            uint32_t raw_d = 0u;
            if ((rc = se64_cipc_rd_u32_(&r, &ev->u.container_delta.items[i].item_form_id)) != 0) return rc;
            if ((rc = se64_cipc_rd_u32_(&r, &ev->u.container_delta.items[i].item_plugin_index)) != 0) return rc;
            if ((rc = se64_cipc_rd_u32_(&r, &raw_d)) != 0) return rc;
            ev->u.container_delta.items[i].delta = (int32_t)raw_d;
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_JOIN_GROUP_OFFER:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.join_group_offer.lead_player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.join_group_offer.target_cell_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.join_group_offer.target_cell_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.join_group_offer.target_pos[0])) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.join_group_offer.target_pos[1])) != 0) return rc;
        if ((rc = se64_cipc_rd_f32_(&r, &ev->u.join_group_offer.target_pos[2])) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.join_group_offer.door_ref_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.join_group_offer.door_ref_plugin_index)) != 0) return rc;
        if (!isfinite(ev->u.join_group_offer.target_pos[0]) ||
            !isfinite(ev->u.join_group_offer.target_pos[1]) ||
            !isfinite(ev->u.join_group_offer.target_pos[2])) {
            return SE64_COOP_CIPC_ERR_BAD_FLOAT;
        }
        break;

    case SE64_COOP_CIPC_S2C_CONTAINER_LEASE:
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.container_lease.container_form_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.container_lease.container_plugin_index)) != 0) return rc;
        if ((rc = se64_cipc_rd_u32_(&r, &ev->u.container_lease.holder_player_id)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.container_lease.granted)) != 0) return rc;
        break;

    case SE64_COOP_CIPC_S2C_SNAPSHOT_STATUS:
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.snapshot_status.rev)) != 0) return rc;
        if ((rc = se64_cipc_rd_u64_(&r, &ev->u.snapshot_status.covers_delta_seq)) != 0) return rc;
        if ((rc = se64_cipc_rd_u8_(&r, &ev->u.snapshot_status.flags)) != 0) return rc;
        if ((rc = se64_cipc_rd_str_into_(&r, ev->u.snapshot_status.path,
                                         sizeof(ev->u.snapshot_status.path),
                                         SE64_COOP_CIPC_MAX_PATH - 1u, 1)) != 0) return rc;
        break;

    default:
        return SE64_COOP_CIPC_ERR_UNKNOWN_KIND;
    }

    if (r.pos != r.len) return SE64_COOP_CIPC_ERR_TRAILING;
    return SE64_COOP_CIPC_OK;
}

/* ------------------------------------------------------------------------- socket lifecycle */

static inline int se64_cipc_set_nonblock_(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) return -1;
    if (fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) return -1;
    int fdfl = fcntl(fd, F_GETFD, 0);
    if (fdfl >= 0) (void)fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);
    return 0;
}

static inline void se64_cipc_drop_conn_(Se64CoopClientIpc64 *c, int count_disconnect) {
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    if (count_disconnect && c->state == SE64_COOP_CIPC_CONNECTED) {
        ++c->stats.disconnects;
    }
    c->state       = SE64_COOP_CIPC_DISCONNECTED;
    c->rx_len      = 0u;
    c->rx_expected = 0u;
    c->tx_off      = 0u;
    c->tx_len      = 0u;
    if (!c->external_fd) {
        uint32_t wait_ms = c->backoff_ms ? c->backoff_ms : c->reconnect_min_ms;
        c->next_connect_ns = wait_ms ? (se64_cipc_now_ns_() + (uint64_t)wait_ms * UINT64_C(1000000)) : 0u;
        if (c->reconnect_max_ms > 0u) {
            uint32_t nb = wait_ms ? (wait_ms * 2u) : c->reconnect_min_ms;
            if (nb > c->reconnect_max_ms) nb = c->reconnect_max_ms;
            c->backoff_ms = nb;
        }
    }
}

static inline void se64_cipc_mark_connected_(Se64CoopClientIpc64 *c) {
    c->state           = SE64_COOP_CIPC_CONNECTED;
    c->rx_len          = 0u;
    c->rx_expected     = 0u;
    c->tx_off          = 0u;
    c->tx_len          = 0u;
    c->backoff_ms      = c->reconnect_min_ms;
    c->next_connect_ns = 0u;
    if (c->ever_connected) {
        ++c->stats.reconnects;
    } else {
        c->ever_connected = 1u;
    }
}

static inline void se64_cipc_try_connect_(Se64CoopClientIpc64 *c) {
    if (!c->enabled || c->external_fd || c->state == SE64_COOP_CIPC_CONNECTED) return;

    if (c->state == SE64_COOP_CIPC_CONNECTING && c->fd >= 0) {
        struct pollfd pfd;
        pfd.fd = c->fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        if (poll(&pfd, 1, 0) <= 0) return;
        int so_err = 0;
        socklen_t slen = (socklen_t)sizeof(so_err);
        if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) < 0 || so_err != 0) {
            se64_cipc_drop_conn_(c, 0);
            return;
        }
        se64_cipc_mark_connected_(c);
        return;
    }

    if (c->next_connect_ns != 0u && se64_cipc_now_ns_() < c->next_connect_ns) {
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
        se64_cipc_drop_conn_(c, 0);
        return;
    }
    if (se64_cipc_set_nonblock_(fd) != 0) {
        close(fd);
        se64_cipc_drop_conn_(c, 0);
        return;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t plen = strlen(c->socket_path);
    if (plen == 0u || plen >= sizeof(addr.sun_path)) {
        close(fd);
        se64_cipc_drop_conn_(c, 0);
        return;
    }
    memcpy(addr.sun_path, c->socket_path, plen + 1u);

    int crc = connect(fd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr));
    if (crc == 0) {
        c->fd = fd;
        se64_cipc_mark_connected_(c);
    } else if (errno == EINPROGRESS || errno == EAGAIN) {
        c->fd = fd;
        c->state = SE64_COOP_CIPC_CONNECTING;
    } else {
        close(fd);
        se64_cipc_drop_conn_(c, 0);
    }
}

static inline int se64_coop_cipc_init_path64(Se64CoopClientIpc64 *c, const char *socket_path) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    memset(c, 0, sizeof(*c));
    c->fd               = -1;
    c->poll_budget      = SE64_COOP_CIPC_DEFAULT_BUDGET;
    c->tx_cap           = SE64_COOP_CIPC_TX_BUF_CAP;
    c->reconnect_min_ms = 100u;
    c->reconnect_max_ms = 2000u;
    c->backoff_ms       = 100u;
    if (!socket_path || socket_path[0] == '\0') {
        c->enabled = 0u;
        c->state   = SE64_COOP_CIPC_DISABLED;
        return SE64_COOP_CIPC_OK;
    }
    size_t len = strlen(socket_path);
    struct sockaddr_un tmp;
    if (len >= sizeof(tmp.sun_path) || len >= sizeof(c->socket_path)) {
        return SE64_COOP_CIPC_ERR_ARG;
    }
    memcpy(c->socket_path, socket_path, len + 1u);
    c->enabled = 1u;
    c->state   = SE64_COOP_CIPC_DISCONNECTED;
    se64_cipc_try_connect_(c);
    return SE64_COOP_CIPC_OK;
}

static inline int se64_coop_cipc_init_fd64(Se64CoopClientIpc64 *c, int fd) {
    if (!c || fd < 0) return SE64_COOP_CIPC_ERR_ARG;
    memset(c, 0, sizeof(*c));
    c->fd          = fd;
    c->enabled     = 1u;
    c->external_fd = 1u;
    c->poll_budget = SE64_COOP_CIPC_DEFAULT_BUDGET;
    c->tx_cap      = SE64_COOP_CIPC_TX_BUF_CAP;
    if (se64_cipc_set_nonblock_(fd) != 0) {
        c->fd = -1;
        c->enabled = 0u;
        c->state = SE64_COOP_CIPC_DISABLED;
        return SE64_COOP_CIPC_ERR_IO;
    }
    se64_cipc_mark_connected_(c);
    return SE64_COOP_CIPC_OK;
}

static inline void se64_coop_cipc_close64(Se64CoopClientIpc64 *c) {
    if (!c || !c->enabled) return;
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    c->enabled       = 0u;
    c->state         = SE64_COOP_CIPC_DISABLED;
    c->rx_len        = 0u;
    c->rx_expected   = 0u;
    c->tx_off        = 0u;
    c->tx_len        = 0u;
    c->rx_ring_head  = 0u;
    c->rx_ring_tail  = 0u;
    c->rx_ring_count = 0u;
}

static inline int se64_coop_cipc_is_connected64(const Se64CoopClientIpc64 *c) {
    return (c && c->enabled && c->state == SE64_COOP_CIPC_CONNECTED && c->fd >= 0) ? 1 : 0;
}

/* ------------------------------------------------------------------------- non-blocking TX/RX */

static inline int se64_coop_cipc_flush64(Se64CoopClientIpc64 *c) {
    if (!c || !c->enabled) return SE64_COOP_CIPC_OK;
    if (c->state != SE64_COOP_CIPC_CONNECTED || c->fd < 0) return SE64_COOP_CIPC_ERR_NOT_CONNECTED;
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
            ++c->stats.tx_eagain;
            break;
        } else {
            se64_cipc_drop_conn_(c, 1);
            return SE64_COOP_CIPC_ERR_IO;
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
    return SE64_COOP_CIPC_OK;
}

static inline int se64_cipc_queue_frame_(Se64CoopClientIpc64 *c,
                                         const uint8_t *frame,
                                         size_t len,
                                         int is_control) {
    if (!c || !c->enabled) return SE64_COOP_CIPC_OK;
    if (c->state != SE64_COOP_CIPC_CONNECTED || c->fd < 0) {
        if (is_control) ++c->stats.ctrl_tx_drops;
        else            ++c->stats.state_tx_drops;
        return SE64_COOP_CIPC_ERR_NOT_CONNECTED;
    }
    if (c->tx_len > c->tx_off) {
        int frc = se64_coop_cipc_flush64(c);
        if (frc != SE64_COOP_CIPC_OK) {
            if (is_control) ++c->stats.ctrl_tx_drops;
            else            ++c->stats.state_tx_drops;
            return frc;
        }
    }
    uint32_t cap = c->tx_cap;
    if (cap == 0u || cap > SE64_COOP_CIPC_TX_BUF_CAP) cap = SE64_COOP_CIPC_TX_BUF_CAP;
    if (len > (size_t)(cap - c->tx_len)) {
        if (is_control) ++c->stats.ctrl_tx_drops;
        else            ++c->stats.state_tx_drops;
        return SE64_COOP_CIPC_ERR_WOULDBLOCK;
    }
    memcpy(c->tx_buf + c->tx_len, frame, len);
    c->tx_len += (uint32_t)len;
    ++c->stats.frames_tx;
    return se64_coop_cipc_flush64(c);
}

static inline int se64_coop_cipc_poll64(Se64CoopClientIpc64 *c) {
    if (!c || !c->enabled) return 0;

    if (c->state != SE64_COOP_CIPC_CONNECTED) {
        se64_cipc_try_connect_(c);
        if (c->state != SE64_COOP_CIPC_CONNECTED) return 0;
    }

    if (c->tx_len > c->tx_off) {
        if (se64_coop_cipc_flush64(c) != SE64_COOP_CIPC_OK) return 0;
    }

    int received = 0;
    uint32_t budget = c->poll_budget ? c->poll_budget : SE64_COOP_CIPC_DEFAULT_BUDGET;

    while ((uint32_t)received < budget && c->state == SE64_COOP_CIPC_CONNECTED && c->fd >= 0) {
        uint32_t target = (c->rx_expected == 0u) ? SE64_COOP_CIPC_HDR_LEN : c->rx_expected;
        while (c->rx_len < target) {
            size_t want = (size_t)(target - c->rx_len);
            ssize_t n = recv(c->fd, c->rx_buf + c->rx_len, want, MSG_DONTWAIT);
            if (n > 0) {
                c->rx_len += (uint32_t)n;
                c->stats.bytes_rx += (uint64_t)n;
            } else if (n == 0) {
                se64_cipc_drop_conn_(c, 1);
                return received;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return received;
            } else {
                se64_cipc_drop_conn_(c, 1);
                return received;
            }
        }

        if (c->rx_expected == 0u) {
            uint32_t plen = se64_cipc_get_le32_(c->rx_buf);
            uint8_t kind  = c->rx_buf[4u];
            if (plen > SE64_COOP_CIPC_MAX_PAYLOAD || !se64_coop_cipc_is_s2c_kind64(kind)) {
                ++c->stats.bad_frames;
                se64_cipc_drop_conn_(c, 1);
                return received;
            }
            c->rx_payload_len = plen;
            c->rx_kind        = kind;
            c->rx_expected    = SE64_COOP_CIPC_HDR_LEN + plen;
            if (c->rx_len < c->rx_expected) {
                continue;
            }
        }

        Se64CoopClientEvent64 ev;
        int drc = se64_coop_cipc_decode_s2c_payload64(
            c->rx_kind,
            c->rx_buf + SE64_COOP_CIPC_HDR_LEN,
            c->rx_payload_len,
            &ev);
        if (drc != SE64_COOP_CIPC_OK) {
            ++c->stats.bad_frames;
            se64_cipc_drop_conn_(c, 1);
            return received;
        }

        ++c->stats.frames_rx;
        if (c->rx_ring_count < SE64_COOP_CIPC_RX_RING_CAP) {
            c->rx_ring[c->rx_ring_tail] = ev;
            c->rx_ring_tail = (c->rx_ring_tail + 1u) % SE64_COOP_CIPC_RX_RING_CAP;
            ++c->rx_ring_count;
        } else {
            ++c->stats.rx_ring_drops;
        }

        c->rx_len      = 0u;
        c->rx_expected = 0u;
        ++received;
    }

    return received;
}

static inline int se64_coop_cipc_pop_event64(Se64CoopClientIpc64 *c, Se64CoopClientEvent64 *out) {
    if (!c || !out || c->rx_ring_count == 0u) return 0;
    *out = c->rx_ring[c->rx_ring_head];
    c->rx_ring_head = (c->rx_ring_head + 1u) % SE64_COOP_CIPC_RX_RING_CAP;
    --c->rx_ring_count;
    return 1;
}

/* ------------------------------------------------------------------------- C2S send API */

static inline int se64_cipc_put_str_(uint8_t *dst, size_t cap, size_t *pos,
                                     const char *s, size_t max_len) {
    size_t slen = s ? strlen(s) : 0u;
    if (slen > max_len || *pos + 2u + slen > cap) return SE64_COOP_CIPC_ERR_TOO_LARGE;
    if (slen > 0u && (!se64_coop_uri_utf8_valid_((const uint8_t *)s, slen) ||
                      se64_coop_uri_has_ctrl_(s, slen))) {
        return SE64_COOP_CIPC_ERR_BAD_UTF8;
    }
    se64_cipc_put_le16_(dst + *pos, (uint16_t)slen);
    *pos += 2u;
    if (slen > 0u) {
        memcpy(dst + *pos, s, slen);
        *pos += slen;
    }
    return SE64_COOP_CIPC_OK;
}

static inline int se64_coop_cipc_send_hello64(Se64CoopClientIpc64 *c,
                                              const Se64CoopClientHello64 *hello) {
    if (!c || !hello) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 1024u];
    size_t pos = SE64_COOP_CIPC_HDR_LEN;
    buf[pos++] = (uint8_t)SE64_COOP_CIPC_PROTO_MAJOR;
    buf[pos++] = (uint8_t)SE64_COOP_CIPC_PROTO_MINOR;
    buf[pos++] = hello->can_be_authority ? 1u : 0u;
    se64_cipc_put_le16_(buf + pos, hello->device_score);
    pos += 2u;
    memcpy(buf + pos, hello->compat_hash, 32u);
    pos += 32u;

    int rc;
    if ((rc = se64_cipc_put_str_(buf, sizeof(buf), &pos, hello->invite_uri,
                                 SE64_COOP_URI_MAX_LEN)) != 0 ||
        (rc = se64_cipc_put_str_(buf, sizeof(buf), &pos, hello->world_name,
                                 SE64_COOP_WORLD_MAX - 1u)) != 0 ||
        (rc = se64_cipc_put_str_(buf, sizeof(buf), &pos, hello->display_name,
                                 SE64_COOP_NAME_MAX - 1u)) != 0 ||
        (rc = se64_cipc_put_str_(buf, sizeof(buf), &pos, hello->platform,
                                 SE64_COOP_CIPC_MAX_PLATFORM - 1u)) != 0 ||
        (rc = se64_cipc_put_str_(buf, sizeof(buf), &pos, hello->build_id,
                                 SE64_COOP_CIPC_MAX_BUILD_ID - 1u)) != 0) {
        return rc;
    }
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)(pos - SE64_COOP_CIPC_HDR_LEN),
                                (uint8_t)SE64_COOP_CIPC_C2S_HELLO);
    return se64_cipc_queue_frame_(c, buf, pos, 1);
}

static inline int se64_coop_cipc_send_player_state64(Se64CoopClientIpc64 *c,
                                                     const Se64CoopU0PlayerState64 *ps) {
    if (!c || !ps) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 128u];
    size_t dlen = 0u;
    int rc = se64_coop_u0_encode_player_dgram64(buf + SE64_COOP_CIPC_HDR_LEN,
                                                sizeof(buf) - SE64_COOP_CIPC_HDR_LEN,
                                                ps, &dlen);
    if (rc != 0) return rc;
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)dlen, (uint8_t)SE64_COOP_CIPC_C2S_PLAYER_STATE);
    return se64_cipc_queue_frame_(c, buf, SE64_COOP_CIPC_HDR_LEN + dlen, 0);
}

static inline int se64_coop_cipc_send_cell_change64(Se64CoopClientIpc64 *c,
                                                    uint32_t cell_form_id,
                                                    uint32_t plugin_index,
                                                    const float pos[3],
                                                    float rot_z,
                                                    uint8_t via_load_door,
                                                    uint32_t door_form_id,
                                                    uint32_t door_plugin_index) {
    if (!c || !pos) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    for (unsigned i = 0u; i < 3u; ++i) {
        if (!isfinite(pos[i])) return SE64_COOP_CIPC_ERR_BAD_FLOAT;
    }
    if (!isfinite(rot_z)) return SE64_COOP_CIPC_ERR_BAD_FLOAT;

    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 33u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p + 0u, cell_form_id);
    se64_cipc_put_le32_(p + 4u, plugin_index);
    se64_cipc_put_f32_(p + 8u, pos[0]);
    se64_cipc_put_f32_(p + 12u, pos[1]);
    se64_cipc_put_f32_(p + 16u, pos[2]);
    se64_cipc_put_f32_(p + 20u, rot_z);
    p[24u] = via_load_door ? 1u : 0u;
    se64_cipc_put_le32_(p + 25u, door_form_id);
    se64_cipc_put_le32_(p + 29u, door_plugin_index);
    se64_coop_cipc_encode_hdr64(buf, 33u, (uint8_t)SE64_COOP_CIPC_C2S_CELL_CHANGE);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

static inline int se64_coop_cipc_send_chat64(Se64CoopClientIpc64 *c, const char *text) {
    if (!c || !text) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    size_t tlen = strlen(text);
    if (tlen == 0u || tlen > SE64_COOP_CIPC_MAX_CHAT) return SE64_COOP_CIPC_ERR_TOO_LARGE;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 2u + SE64_COOP_CIPC_MAX_CHAT];
    size_t pos = SE64_COOP_CIPC_HDR_LEN;
    int rc = se64_cipc_put_str_(buf, sizeof(buf), &pos, text, SE64_COOP_CIPC_MAX_CHAT);
    if (rc != 0) return rc;
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)(pos - SE64_COOP_CIPC_HDR_LEN),
                                (uint8_t)SE64_COOP_CIPC_C2S_CHAT_SEND);
    return se64_cipc_queue_frame_(c, buf, pos, 1);
}

static inline int se64_coop_cipc_send_revive64(Se64CoopClientIpc64 *c,
                                               uint8_t action,
                                               uint32_t target_player_id,
                                               uint8_t method,
                                               float health_pct,
                                               const float pos_or_null[3],
                                               uint32_t bleedout_ms) {
    if (!c || action > SE64_COOP_REVIVE_GIVE_UP || method > SE64_COOP_REVIVE_METHOD_SCROLL) {
        return SE64_COOP_CIPC_ERR_ARG;
    }
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    if (!isfinite(health_pct) || health_pct < 0.0f || health_pct > 1.0f) {
        return SE64_COOP_CIPC_ERR_BAD_FLOAT;
    }
    float px = 0.0f, py = 0.0f, pz = 0.0f;
    if (pos_or_null) {
        if (!isfinite(pos_or_null[0]) || !isfinite(pos_or_null[1]) || !isfinite(pos_or_null[2])) {
            return SE64_COOP_CIPC_ERR_BAD_FLOAT;
        }
        px = pos_or_null[0];
        py = pos_or_null[1];
        pz = pos_or_null[2];
    }

    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 26u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    p[0u] = action;
    se64_cipc_put_le32_(p + 1u, target_player_id);
    p[5u] = method;
    se64_cipc_put_f32_(p + 6u, health_pct);
    se64_cipc_put_f32_(p + 10u, px);
    se64_cipc_put_f32_(p + 14u, py);
    se64_cipc_put_f32_(p + 18u, pz);
    se64_cipc_put_le32_(p + 22u, bleedout_ms);
    se64_coop_cipc_encode_hdr64(buf, 26u, (uint8_t)SE64_COOP_CIPC_C2S_REVIVE);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

static inline int se64_coop_cipc_send_join_ready64(Se64CoopClientIpc64 *c,
                                                   uint64_t loaded_snapshot_rev) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 8u];
    se64_cipc_put_le64_(buf + SE64_COOP_CIPC_HDR_LEN, loaded_snapshot_rev);
    se64_coop_cipc_encode_hdr64(buf, 8u, (uint8_t)SE64_COOP_CIPC_C2S_JOIN_READY);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

static inline int se64_coop_cipc_send_leave64(Se64CoopClientIpc64 *c, uint8_t reason) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 1u];
    buf[SE64_COOP_CIPC_HDR_LEN] = reason;
    se64_coop_cipc_encode_hdr64(buf, 1u, (uint8_t)SE64_COOP_CIPC_C2S_LEAVE);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* ------------------------------------------------------------------------- C2S BG3 Dialogue (0x08..0x0E) */

/* 0x08 Bg3DialogueSessionStart:
 *   [0..8] u64 session_id, [8..12] u32 npc_form_id, [12..16] u32 npc_plugin_index,
 *   [16] u8 auto_listen_nearby (0|1), [17..] str_u16 npc_name (<=64). */
static inline int se64_coop_cipc_send_bg3_session_start64(Se64CoopClientIpc64 *c,
                                                          uint64_t session_id,
                                                          uint32_t npc_form_id,
                                                          uint32_t npc_plugin_index,
                                                          uint8_t auto_listen_nearby,
                                                          const char *npc_name) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (auto_listen_nearby > 1u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 17u + 2u + SE64_COOP_CIPC_BG3_MAX_NPC_NAME];
    size_t pos = SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le64_(buf + pos, session_id);       pos += 8u;
    se64_cipc_put_le32_(buf + pos, npc_form_id);      pos += 4u;
    se64_cipc_put_le32_(buf + pos, npc_plugin_index); pos += 4u;
    buf[pos++] = auto_listen_nearby;
    int rc = se64_cipc_put_str_(buf, sizeof(buf), &pos, npc_name ? npc_name : "",
                                SE64_COOP_CIPC_BG3_MAX_NPC_NAME);
    if (rc != 0) return rc;
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)(pos - SE64_COOP_CIPC_HDR_LEN),
                                (uint8_t)SE64_COOP_CIPC_C2S_BG3_SESSION_START);
    return se64_cipc_queue_frame_(c, buf, pos, 1);
}

/* 0x09 Bg3DialogueLine:
 *   [0..8] session_id, [8..12] npc_form_id, [12..16] npc_plugin_index,
 *   [16..20] topic_form_id, [20..24] topic_plugin_index,
 *   [24..28] topic_info_form_id, [28..32] topic_info_plugin_index,
 *   [32..36] response_index, [36..40] duration_ms, [40..44] emotion_type,
 *   [44..] str_u16 subtitle_text (<=512). */
static inline int se64_coop_cipc_send_bg3_line64(Se64CoopClientIpc64 *c,
                                                 uint64_t session_id,
                                                 uint32_t npc_form_id,
                                                 uint32_t npc_plugin_index,
                                                 uint32_t topic_form_id,
                                                 uint32_t topic_plugin_index,
                                                 uint32_t topic_info_form_id,
                                                 uint32_t topic_info_plugin_index,
                                                 uint32_t response_index,
                                                 uint32_t duration_ms,
                                                 uint32_t emotion_type,
                                                 const char *subtitle_text) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 44u + 2u + SE64_COOP_CIPC_BG3_MAX_SUBTITLE];
    size_t pos = SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le64_(buf + pos, session_id);              pos += 8u;
    se64_cipc_put_le32_(buf + pos, npc_form_id);             pos += 4u;
    se64_cipc_put_le32_(buf + pos, npc_plugin_index);        pos += 4u;
    se64_cipc_put_le32_(buf + pos, topic_form_id);           pos += 4u;
    se64_cipc_put_le32_(buf + pos, topic_plugin_index);      pos += 4u;
    se64_cipc_put_le32_(buf + pos, topic_info_form_id);      pos += 4u;
    se64_cipc_put_le32_(buf + pos, topic_info_plugin_index); pos += 4u;
    se64_cipc_put_le32_(buf + pos, response_index);          pos += 4u;
    se64_cipc_put_le32_(buf + pos, duration_ms);             pos += 4u;
    se64_cipc_put_le32_(buf + pos, emotion_type);            pos += 4u;
    int rc = se64_cipc_put_str_(buf, sizeof(buf), &pos, subtitle_text ? subtitle_text : "",
                                SE64_COOP_CIPC_BG3_MAX_SUBTITLE);
    if (rc != 0) return rc;
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)(pos - SE64_COOP_CIPC_HDR_LEN),
                                (uint8_t)SE64_COOP_CIPC_C2S_BG3_LINE);
    return se64_cipc_queue_frame_(c, buf, pos, 1);
}

/* 0x0A Bg3DialogueChoices:
 *   [0..8] session_id, [8..12] npc_form_id, [12..16] npc_plugin_index,
 *   [16] choice_count (0..=16), [17..] choice_count entries:
 *   { u32 topic_form_id, u32 topic_plugin_index, u32 topic_info_form_id,
 *     u32 topic_info_plugin_index, u8 said_before (0|1), str_u16 prompt_text (<=160) }. */
static inline int se64_coop_cipc_send_bg3_choices64(Se64CoopClientIpc64 *c,
                                                    uint64_t session_id,
                                                    uint32_t npc_form_id,
                                                    uint32_t npc_plugin_index,
                                                    uint8_t choice_count,
                                                    const Se64CoopBg3ChoiceWire64 *choices) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (choice_count > SE64_COOP_CIPC_BG3_MAX_CHOICES) return SE64_COOP_CIPC_ERR_BAD_COUNT;
    if (choice_count > 0u && !choices) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 17u +
                SE64_COOP_CIPC_BG3_MAX_CHOICES * (17u + 2u + SE64_COOP_CIPC_BG3_MAX_PROMPT)];
    size_t pos = SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le64_(buf + pos, session_id);       pos += 8u;
    se64_cipc_put_le32_(buf + pos, npc_form_id);      pos += 4u;
    se64_cipc_put_le32_(buf + pos, npc_plugin_index); pos += 4u;
    buf[pos++] = choice_count;
    for (uint8_t i = 0u; i < choice_count; ++i) {
        const Se64CoopBg3ChoiceWire64 *ch = &choices[i];
        if (ch->said_before > 1u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
        se64_cipc_put_le32_(buf + pos, ch->topic_form_id);           pos += 4u;
        se64_cipc_put_le32_(buf + pos, ch->topic_plugin_index);      pos += 4u;
        se64_cipc_put_le32_(buf + pos, ch->topic_info_form_id);      pos += 4u;
        se64_cipc_put_le32_(buf + pos, ch->topic_info_plugin_index); pos += 4u;
        buf[pos++] = ch->said_before;
        int rc = se64_cipc_put_str_(buf, sizeof(buf), &pos, ch->prompt_text,
                                    SE64_COOP_CIPC_BG3_MAX_PROMPT);
        if (rc != 0) return rc;
    }
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)(pos - SE64_COOP_CIPC_HDR_LEN),
                                (uint8_t)SE64_COOP_CIPC_C2S_BG3_CHOICES);
    return se64_cipc_queue_frame_(c, buf, pos, 1);
}

/* 0x0B Bg3DialogueVote (exact 24 B payload). */
static inline int se64_coop_cipc_send_bg3_vote64(Se64CoopClientIpc64 *c,
                                                 uint64_t session_id,
                                                 uint32_t topic_form_id,
                                                 uint32_t topic_plugin_index,
                                                 uint32_t topic_info_form_id,
                                                 uint32_t topic_info_plugin_index) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 24u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le64_(p +  0u, session_id);
    se64_cipc_put_le32_(p +  8u, topic_form_id);
    se64_cipc_put_le32_(p + 12u, topic_plugin_index);
    se64_cipc_put_le32_(p + 16u, topic_info_form_id);
    se64_cipc_put_le32_(p + 20u, topic_info_plugin_index);
    se64_coop_cipc_encode_hdr64(buf, 24u, (uint8_t)SE64_COOP_CIPC_C2S_BG3_VOTE);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x0C Bg3DialogueChoicePicked:
 *   [0..8] session_id, [8..12] topic_form_id, [12..16] topic_plugin_index,
 *   [16..20] topic_info_form_id, [20..24] topic_info_plugin_index,
 *   [24..] str_u16 prompt_text (<=160). */
static inline int se64_coop_cipc_send_bg3_choice_picked64(Se64CoopClientIpc64 *c,
                                                          uint64_t session_id,
                                                          uint32_t topic_form_id,
                                                          uint32_t topic_plugin_index,
                                                          uint32_t topic_info_form_id,
                                                          uint32_t topic_info_plugin_index,
                                                          const char *prompt_text) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 24u + 2u + SE64_COOP_CIPC_BG3_MAX_PROMPT];
    size_t pos = SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le64_(buf + pos, session_id);              pos += 8u;
    se64_cipc_put_le32_(buf + pos, topic_form_id);           pos += 4u;
    se64_cipc_put_le32_(buf + pos, topic_plugin_index);      pos += 4u;
    se64_cipc_put_le32_(buf + pos, topic_info_form_id);      pos += 4u;
    se64_cipc_put_le32_(buf + pos, topic_info_plugin_index); pos += 4u;
    int rc = se64_cipc_put_str_(buf, sizeof(buf), &pos, prompt_text ? prompt_text : "",
                                SE64_COOP_CIPC_BG3_MAX_PROMPT);
    if (rc != 0) return rc;
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)(pos - SE64_COOP_CIPC_HDR_LEN),
                                (uint8_t)SE64_COOP_CIPC_C2S_BG3_CHOICE_PICKED);
    return se64_cipc_queue_frame_(c, buf, pos, 1);
}

/* 0x0D Bg3DialogueListenToggle (exact 17 B payload). */
static inline int se64_coop_cipc_send_bg3_listen_toggle64(Se64CoopClientIpc64 *c,
                                                          uint64_t session_id,
                                                          uint32_t npc_form_id,
                                                          uint32_t npc_plugin_index,
                                                          uint8_t listening) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (listening > 1u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 17u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le64_(p +  0u, session_id);
    se64_cipc_put_le32_(p +  8u, npc_form_id);
    se64_cipc_put_le32_(p + 12u, npc_plugin_index);
    p[16u] = listening;
    se64_coop_cipc_encode_hdr64(buf, 17u, (uint8_t)SE64_COOP_CIPC_C2S_BG3_LISTEN_TOGGLE);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x0E Bg3DialogueSessionEnd (exact 16 B payload). */
static inline int se64_coop_cipc_send_bg3_session_end64(Se64CoopClientIpc64 *c,
                                                        uint64_t session_id,
                                                        uint32_t npc_form_id,
                                                        uint32_t npc_plugin_index) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 16u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le64_(p +  0u, session_id);
    se64_cipc_put_le32_(p +  8u, npc_form_id);
    se64_cipc_put_le32_(p + 12u, npc_plugin_index);
    se64_coop_cipc_encode_hdr64(buf, 16u, (uint8_t)SE64_COOP_CIPC_C2S_BG3_SESSION_END);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* ------------------------------------------------------------------------- C2S Puppet Visuals (0x0F..0x12) */

/* 0x0F Equipment (25 + 4*N B, N <= 32, exact tools/coop 9279901 layout). */
static inline int se64_coop_cipc_send_equipment64(Se64CoopClientIpc64 *c,
                                                  uint32_t player_id,
                                                  uint32_t right_fid,
                                                  uint32_t left_fid,
                                                  uint32_t ammo_fid,
                                                  uint32_t shout_fid,
                                                  uint32_t revision,
                                                  uint8_t armor_count,
                                                  const uint32_t *armor_fids) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (armor_count > SE64_COOP_CIPC_MAX_ARMOR_SLOTS) return SE64_COOP_CIPC_ERR_BAD_COUNT;
    if (armor_count > 0u && !armor_fids) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 25u + SE64_COOP_CIPC_MAX_ARMOR_SLOTS * 4u];
    size_t pos = SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(buf + pos, player_id); pos += 4u;
    se64_cipc_put_le32_(buf + pos, right_fid); pos += 4u;
    se64_cipc_put_le32_(buf + pos, left_fid);  pos += 4u;
    se64_cipc_put_le32_(buf + pos, ammo_fid);  pos += 4u;
    se64_cipc_put_le32_(buf + pos, shout_fid); pos += 4u;
    se64_cipc_put_le32_(buf + pos, revision);  pos += 4u;
    buf[pos++] = armor_count;
    for (uint8_t i = 0u; i < armor_count; ++i) {
        se64_cipc_put_le32_(buf + pos, armor_fids[i]);
        pos += 4u;
    }
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)(pos - SE64_COOP_CIPC_HDR_LEN),
                                (uint8_t)SE64_COOP_CIPC_C2S_EQUIPMENT);
    return se64_cipc_queue_frame_(c, buf, pos, 1);
}

/* 0x10 CharacterAppearance (43 B fixed header + name + head_parts + tints + morphs). */
static inline int se64_coop_cipc_send_appearance64(Se64CoopClientIpc64 *c,
                                                   uint32_t player_id,
                                                   uint32_t race_fid,
                                                   uint8_t female,
                                                   float weight,
                                                   float height,
                                                   uint32_t hair_fid,
                                                   uint32_t eyes_fid,
                                                   uint32_t hair_color,
                                                   uint32_t skin_color,
                                                   uint32_t blob_version,
                                                   const char *name,
                                                   uint8_t head_part_count,
                                                   const uint32_t *head_part_fids,
                                                   uint8_t tint_count,
                                                   const uint32_t *tint_rgba,
                                                   uint16_t morph_len,
                                                   const uint8_t *facegen_morphs) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (female > 1u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
    if (!isfinite(weight) || !isfinite(height)) return SE64_COOP_CIPC_ERR_BAD_FLOAT;
    if (head_part_count > SE64_COOP_CIPC_MAX_HEAD_PARTS ||
        tint_count > SE64_COOP_CIPC_MAX_TINTS) {
        return SE64_COOP_CIPC_ERR_BAD_COUNT;
    }
    if (morph_len > SE64_COOP_CIPC_MAX_MORPH_BYTES) return SE64_COOP_CIPC_ERR_TOO_LARGE;
    if ((head_part_count > 0u && !head_part_fids) ||
        (tint_count > 0u && !tint_rgba) ||
        (morph_len > 0u && !facegen_morphs)) {
        return SE64_COOP_CIPC_ERR_ARG;
    }
    size_t nlen = name ? strlen(name) : 0u;
    if (nlen > SE64_COOP_CIPC_MAX_APPEAR_NAME) nlen = SE64_COOP_CIPC_MAX_APPEAR_NAME;
    if (nlen > 0u && (!se64_coop_uri_utf8_valid_((const uint8_t *)name, nlen) ||
                      se64_coop_uri_has_ctrl_(name, nlen))) {
        return SE64_COOP_CIPC_ERR_BAD_UTF8;
    }
    if (!c->enabled) return SE64_COOP_CIPC_OK;

    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 43u + SE64_COOP_CIPC_MAX_APPEAR_NAME +
                SE64_COOP_CIPC_MAX_HEAD_PARTS * 4u + SE64_COOP_CIPC_MAX_TINTS * 4u +
                SE64_COOP_CIPC_MAX_MORPH_BYTES];
    size_t pos = SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(buf + pos, player_id);     pos += 4u;
    se64_cipc_put_le32_(buf + pos, race_fid);      pos += 4u;
    buf[pos++] = female;
    buf[pos++] = head_part_count;
    buf[pos++] = tint_count;
    buf[pos++] = 0u; /* reserved */
    se64_cipc_put_f32_(buf + pos, weight);         pos += 4u;
    se64_cipc_put_f32_(buf + pos, height);         pos += 4u;
    se64_cipc_put_le32_(buf + pos, hair_fid);      pos += 4u;
    se64_cipc_put_le32_(buf + pos, eyes_fid);      pos += 4u;
    se64_cipc_put_le32_(buf + pos, hair_color);    pos += 4u;
    se64_cipc_put_le32_(buf + pos, skin_color);    pos += 4u;
    se64_cipc_put_le32_(buf + pos, blob_version);  pos += 4u;
    se64_cipc_put_le16_(buf + pos, morph_len);     pos += 2u;
    buf[pos++] = (uint8_t)nlen;
    if (nlen > 0u) {
        memcpy(buf + pos, name, nlen);
        pos += nlen;
    }
    for (uint8_t i = 0u; i < head_part_count; ++i) {
        se64_cipc_put_le32_(buf + pos, head_part_fids[i]);
        pos += 4u;
    }
    for (uint8_t i = 0u; i < tint_count; ++i) {
        se64_cipc_put_le32_(buf + pos, tint_rgba[i]);
        pos += 4u;
    }
    if (morph_len > 0u) {
        memcpy(buf + pos, facegen_morphs, morph_len);
        pos += morph_len;
    }
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)(pos - SE64_COOP_CIPC_HDR_LEN),
                                (uint8_t)SE64_COOP_CIPC_C2S_APPEARANCE);
    return se64_cipc_queue_frame_(c, buf, pos, 1);
}

/* 0x11 AnimEvent (20 B fixed). */
static inline int se64_coop_cipc_send_anim_event64(Se64CoopClientIpc64 *c,
                                                   uint32_t player_id,
                                                   uint32_t event_id,
                                                   uint32_t flags,
                                                   uint32_t form_id,
                                                   uint32_t tick) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (event_id > SE64_COOP_CIPC_MAX_ANIM_EVENT_ID) return SE64_COOP_CIPC_ERR_BAD_ENUM;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 20u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p +  0u, player_id);
    se64_cipc_put_le32_(p +  4u, event_id);
    se64_cipc_put_le32_(p +  8u, flags);
    se64_cipc_put_le32_(p + 12u, form_id);
    se64_cipc_put_le32_(p + 16u, tick);
    se64_coop_cipc_encode_hdr64(buf, 20u, (uint8_t)SE64_COOP_CIPC_C2S_ANIM_EVENT);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x12 SpellCast (36 B fixed). */
static inline int se64_coop_cipc_send_spell_cast64(Se64CoopClientIpc64 *c,
                                                   uint32_t caster_id,
                                                   uint32_t spell_fid,
                                                   uint32_t hand,
                                                   uint32_t phase,
                                                   float tx,
                                                   float ty,
                                                   float tz,
                                                   uint32_t target_id,
                                                   uint32_t tick) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (hand > 3u || phase > 2u) return SE64_COOP_CIPC_ERR_BAD_ENUM;
    if (!isfinite(tx) || !isfinite(ty) || !isfinite(tz)) return SE64_COOP_CIPC_ERR_BAD_FLOAT;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 36u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p +  0u, caster_id);
    se64_cipc_put_le32_(p +  4u, spell_fid);
    se64_cipc_put_le32_(p +  8u, hand);
    se64_cipc_put_le32_(p + 12u, phase);
    se64_cipc_put_f32_(p + 16u, tx);
    se64_cipc_put_f32_(p + 20u, ty);
    se64_cipc_put_f32_(p + 24u, tz);
    se64_cipc_put_le32_(p + 28u, target_id);
    se64_cipc_put_le32_(p + 32u, tick);
    se64_coop_cipc_encode_hdr64(buf, 36u, (uint8_t)SE64_COOP_CIPC_C2S_SPELL_CAST);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* ------------------------------------------------------------------------- C2S NPC / Combat / Time (0x13..0x17) */

/* 0x13 NpcStateBatch (unreliable U0 datagram, 9..=1100 B, drops cleanly on TX pressure). */
static inline int se64_coop_cipc_send_npc_batch64(Se64CoopClientIpc64 *c,
                                                  const Se64CoopU0NpcBatch64 *batch) {
    if (!c || !batch) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + SE64_COOP_CIPC_MAX_DATAGRAM];
    size_t dlen = 0u;
    int rc = se64_coop_u0_encode_npc_dgram64(buf + SE64_COOP_CIPC_HDR_LEN,
                                             SE64_COOP_CIPC_MAX_DATAGRAM, batch, &dlen);
    if (rc != 0) return rc;
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)dlen, (uint8_t)SE64_COOP_CIPC_C2S_NPC_STATE_BATCH);
    return se64_cipc_queue_frame_(c, buf, SE64_COOP_CIPC_HDR_LEN + dlen, 0);
}

/* 0x14 HitRequest (24 B fixed, guest -> authority combat damage report). */
static inline int se64_coop_cipc_send_hit_request64(Se64CoopClientIpc64 *c,
                                                    uint32_t target_net_id,
                                                    uint32_t weapon_fid,
                                                    uint32_t weapon_plugin_index,
                                                    float damage,
                                                    uint32_t flags,
                                                    uint32_t tick) {
    if (!c || target_net_id == 0u) return SE64_COOP_CIPC_ERR_ARG;
    if (!isfinite(damage) || damage < 0.0f || damage > 100000.0f) return SE64_COOP_CIPC_ERR_BAD_FLOAT;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 24u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p +  0u, target_net_id);
    se64_cipc_put_le32_(p +  4u, weapon_fid);
    se64_cipc_put_le32_(p +  8u, weapon_plugin_index);
    se64_cipc_put_f32_(p + 12u, damage);
    se64_cipc_put_le32_(p + 16u, flags);
    se64_cipc_put_le32_(p + 20u, tick);
    se64_coop_cipc_encode_hdr64(buf, 24u, (uint8_t)SE64_COOP_CIPC_C2S_HIT_REQUEST);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x15 HealthUpdate (16 B fixed, authority -> broadcast NPC/player health sync). */
static inline int se64_coop_cipc_send_health_update64(Se64CoopClientIpc64 *c,
                                                      uint32_t target_net_id,
                                                      float health,
                                                      float health_max,
                                                      uint32_t tick) {
    if (!c || target_net_id == 0u) return SE64_COOP_CIPC_ERR_ARG;
    if (!isfinite(health) || health < 0.0f || !isfinite(health_max) || health_max <= 0.0f) {
        return SE64_COOP_CIPC_ERR_BAD_FLOAT;
    }
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 16u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p +  0u, target_net_id);
    se64_cipc_put_f32_(p +  4u, health);
    se64_cipc_put_f32_(p +  8u, health_max);
    se64_cipc_put_le32_(p + 12u, tick);
    se64_coop_cipc_encode_hdr64(buf, 16u, (uint8_t)SE64_COOP_CIPC_C2S_HEALTH_UPDATE);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x16 Death (12 B fixed, authority -> broadcast NPC death). */
static inline int se64_coop_cipc_send_death64(Se64CoopClientIpc64 *c,
                                              uint32_t target_net_id,
                                              uint32_t killer_id,
                                              uint32_t tick) {
    if (!c || target_net_id == 0u) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 12u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p + 0u, target_net_id);
    se64_cipc_put_le32_(p + 4u, killer_id);
    se64_cipc_put_le32_(p + 8u, tick);
    se64_coop_cipc_encode_hdr64(buf, 12u, (uint8_t)SE64_COOP_CIPC_C2S_DEATH);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x17 WorldTime (16 B fixed, authority -> delta broadcast time/weather). */
static inline int se64_coop_cipc_send_world_time64(Se64CoopClientIpc64 *c,
                                                   float game_hour,
                                                   uint32_t days_passed,
                                                   float timescale,
                                                   uint32_t weather_form_id) {
    if (!c) return SE64_COOP_CIPC_ERR_ARG;
    if (!isfinite(game_hour) || game_hour < 0.0f || game_hour > 24.0f ||
        !isfinite(timescale) || timescale < 0.0f || timescale > 1000.0f) {
        return SE64_COOP_CIPC_ERR_BAD_FLOAT;
    }
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 16u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_f32_(p +  0u, game_hour);
    se64_cipc_put_le32_(p +  4u, days_passed);
    se64_cipc_put_f32_(p +  8u, timescale);
    se64_cipc_put_le32_(p + 12u, weather_form_id);
    se64_coop_cipc_encode_hdr64(buf, 16u, (uint8_t)SE64_COOP_CIPC_C2S_WORLD_TIME);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x18 QuestStage (10 B fixed, authority -> durable delta broadcast quest stage advance). */
static inline int se64_coop_cipc_send_quest_stage64(Se64CoopClientIpc64 *c,
                                                    uint32_t quest_form_id,
                                                    uint32_t quest_plugin_index,
                                                    uint16_t stage) {
    if (!c || quest_form_id == 0u) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 10u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p + 0u, quest_form_id);
    se64_cipc_put_le32_(p + 4u, quest_plugin_index);
    se64_cipc_put_le16_(p + 8u, stage);
    se64_coop_cipc_encode_hdr64(buf, 10u, (uint8_t)SE64_COOP_CIPC_C2S_QUEST_STAGE);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x19 RefState (24 B fixed, authority -> durable delta broadcast door/lock/pickup state). */
static inline int se64_coop_cipc_send_ref_state64(Se64CoopClientIpc64 *c,
                                                  uint32_t ref_form_id,
                                                  uint32_t ref_plugin_index,
                                                  uint8_t enabled,
                                                  uint8_t deleted,
                                                  uint8_t lock_level,
                                                  uint16_t open_state,
                                                  const float pos[3]) {
    if (!c || ref_form_id == 0u) return SE64_COOP_CIPC_ERR_ARG;
    float px = pos ? pos[0] : 0.0f;
    float py = pos ? pos[1] : 0.0f;
    float pz = pos ? pos[2] : 0.0f;
    if (!isfinite(px) || !isfinite(py) || !isfinite(pz)) return SE64_COOP_CIPC_ERR_BAD_FLOAT;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 24u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    uint8_t flags = (enabled ? 1u : 0u) | (deleted ? 2u : 0u);
    se64_cipc_put_le32_(p +  0u, ref_form_id);
    se64_cipc_put_le32_(p +  4u, ref_plugin_index);
    p[8u] = flags;
    p[9u] = lock_level;
    se64_cipc_put_le16_(p + 10u, open_state);
    se64_cipc_put_f32_(p + 12u, px);
    se64_cipc_put_f32_(p + 16u, py);
    se64_cipc_put_f32_(p + 20u, pz);
    se64_coop_cipc_encode_hdr64(buf, 24u, (uint8_t)SE64_COOP_CIPC_C2S_REF_STATE);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x1A ActivateRequest (12 B fixed, guest -> authority door/lock/activator sync). */
static inline int se64_coop_cipc_send_activate_request64(Se64CoopClientIpc64 *c,
                                                         uint32_t ref_form_id,
                                                         uint32_t ref_plugin_index,
                                                         uint32_t kind) {
    if (!c || ref_form_id == 0u) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 12u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p + 0u, ref_form_id);
    se64_cipc_put_le32_(p + 4u, ref_plugin_index);
    se64_cipc_put_le32_(p + 8u, kind);
    se64_coop_cipc_encode_hdr64(buf, 12u, (uint8_t)SE64_COOP_CIPC_C2S_ACTIVATE_REQUEST);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x1B PickupRequest (8 B fixed, guest -> authority world-item pickup sync). */
static inline int se64_coop_cipc_send_pickup_request64(Se64CoopClientIpc64 *c,
                                                       uint32_t ref_form_id,
                                                       uint32_t ref_plugin_index) {
    if (!c || ref_form_id == 0u) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 8u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p + 0u, ref_form_id);
    se64_cipc_put_le32_(p + 4u, ref_plugin_index);
    se64_coop_cipc_encode_hdr64(buf, 8u, (uint8_t)SE64_COOP_CIPC_C2S_PICKUP_REQUEST);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x1C ContainerOpen (8 B fixed, acquire server container lease). */
static inline int se64_coop_cipc_send_container_open64(Se64CoopClientIpc64 *c,
                                                       uint32_t container_form_id,
                                                       uint32_t container_plugin_index) {
    if (!c || container_form_id == 0u) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 8u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p + 0u, container_form_id);
    se64_cipc_put_le32_(p + 4u, container_plugin_index);
    se64_coop_cipc_encode_hdr64(buf, 8u, (uint8_t)SE64_COOP_CIPC_C2S_CONTAINER_OPEN);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x1D ContainerDelta (13 + 12*count B, authority -> durable delta OR guest -> authority). */
static inline int se64_coop_cipc_send_container_delta64(
    Se64CoopClientIpc64 *c,
    uint32_t container_form_id,
    uint32_t container_plugin_index,
    uint32_t by_player,
    const Se64CoopContainerItemDelta64 *items,
    uint8_t item_count
) {
    if (!c || container_form_id == 0u || !items || item_count == 0u ||
        item_count > SE64_COOP_CIPC_MAX_CONT_DELTAS) {
        return SE64_COOP_CIPC_ERR_ARG;
    }
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 13u + 12u * SE64_COOP_CIPC_MAX_CONT_DELTAS];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p + 0u, container_form_id);
    se64_cipc_put_le32_(p + 4u, container_plugin_index);
    se64_cipc_put_le32_(p + 8u, by_player);
    p[12u] = item_count;
    size_t off = 13u;
    for (uint8_t i = 0u; i < item_count; ++i) {
        se64_cipc_put_le32_(p + off + 0u, items[i].item_form_id);
        se64_cipc_put_le32_(p + off + 4u, items[i].item_plugin_index);
        se64_cipc_put_le32_(p + off + 8u, (uint32_t)items[i].delta);
        off += 12u;
    }
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)off, (uint8_t)SE64_COOP_CIPC_C2S_CONTAINER_DELTA);
    return se64_cipc_queue_frame_(c, buf, SE64_COOP_CIPC_HDR_LEN + off, 1);
}

/* 0x1E ContainerClose (8 B fixed, release server container lease). */
static inline int se64_coop_cipc_send_container_close64(Se64CoopClientIpc64 *c,
                                                        uint32_t container_form_id,
                                                        uint32_t container_plugin_index) {
    if (!c || container_form_id == 0u) return SE64_COOP_CIPC_ERR_ARG;
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 8u];
    uint8_t *p = buf + SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_le32_(p + 0u, container_form_id);
    se64_cipc_put_le32_(p + 4u, container_plugin_index);
    se64_coop_cipc_encode_hdr64(buf, 8u, (uint8_t)SE64_COOP_CIPC_C2S_CONTAINER_CLOSE);
    return se64_cipc_queue_frame_(c, buf, sizeof(buf), 1);
}

/* 0x1F SnapshotUpload (8 B game_time + path string, authority -> sidecar bulk .ess upload). */
static inline int se64_coop_cipc_send_snapshot_upload64(Se64CoopClientIpc64 *c,
                                                        float game_hour,
                                                        uint32_t days_passed,
                                                        const char *path) {
    if (!c || !path || path[0] == '\0') return SE64_COOP_CIPC_ERR_ARG;
    if (!isfinite(game_hour) || game_hour < 0.0f || game_hour > 24.0f) {
        return SE64_COOP_CIPC_ERR_BAD_FLOAT;
    }
    if (!c->enabled) return SE64_COOP_CIPC_OK;
    uint8_t buf[SE64_COOP_CIPC_HDR_LEN + 8u + 2u + SE64_COOP_CIPC_MAX_PATH];
    size_t pos = SE64_COOP_CIPC_HDR_LEN;
    se64_cipc_put_f32_(buf + pos, game_hour);   pos += 4u;
    se64_cipc_put_le32_(buf + pos, days_passed); pos += 4u;
    int rc = se64_cipc_put_str_(buf, sizeof(buf), &pos, path, SE64_COOP_CIPC_MAX_PATH - 1u);
    if (rc != 0) return rc;
    se64_coop_cipc_encode_hdr64(buf, (uint32_t)(pos - SE64_COOP_CIPC_HDR_LEN),
                                (uint8_t)SE64_COOP_CIPC_C2S_SNAPSHOT_UPLOAD);
    return se64_cipc_queue_frame_(c, buf, pos, 1);
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_COOP_CLIENT_IPC64_H */
