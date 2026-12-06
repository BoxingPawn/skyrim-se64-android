#ifndef SE64_COOP_CLIENT_LOOP64_H
#define SE64_COOP_CLIENT_LOOP64_H
/* SE64 Co-op Client Phase C1a: Present-Tick Loop & Read-Only Overlay HUD Snapshot.
 *
 * Pure C11, zero external libraries, zero dynamic heap allocation.
 * Combines:
 *   - coop_invite_uri64.h         (invite URI parser & opt-in se64.coop loader)
 *   - coop_interp64.h             (4-player + 64-NPC ring interpolation & 250 ms extrap)
 *   - coop_client_ipc64.h         (non-blocking AF_UNIX client IPC + packed U0 codecs)
 *   - coop_worldhost_offsets64.h  (52-pin fail-closed PE verification + safe player reader)
 *
 * Opt-in contract:
 *   - Default OFF when se64.coop / SE64_COOP_IPC_SOCKET is absent -> 0 syscalls, 0 overhead.
 *   - Adaptive PlayerState send rate (COOP-PLAN §3.5):
 *       * 30 Hz when weapon drawn / sprinting / fast movement
 *       * 20 Hz (or configured guest_hz) during normal movement
 *       *  5 Hz when idle
 *   - Exposes read-only flat Se64CoopHudState struct for Linux SDL & Android UI overlays.
 */

#include "coop_active_actor64.h"
#include "coop_client_ipc64.h"
#include "coop_dialogue_hooks64.h"
#include "coop_hud_shm64.h"
#include "coop_interp64.h"
#include "coop_invite_uri64.h"
#include "coop_revive64.h"
#include "coop_voice_lip64.h"

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#endif
#include "coop_worldhost_offsets64.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

#include <fcntl.h>
#include <math.h>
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

/* ------------------------------------------------------------------------- constants */

#define SE64_COOP_HUD_CHAT_LINES        8u
#define SE64_COOP_PENDING_GRANTS_CAP    32u
#define SE64_COOP_PENDING_QUESTS_CAP    16u
#define SE64_COOP_PENDING_TRADES_CAP    8u
#define SE64_COOP_NOTIFY_RING_CAP       12u
#define SE64_COOP_NOTIFY_MIN_GAP_NS     UINT64_C(650000000)  /* 650 ms between native Skyrim HUD toasts */
#define SE64_COOP_INWORLD_REVIVE_DIST   280.0f               /* ~4.0 m proximity for A/E native revive */

typedef struct Se64CoopNativeNotify64 {
    char text[200];
    char sound[48];
} Se64CoopNativeNotify64;

enum {
    SE64_COOP_NMENU_NONE    = 0u,
    SE64_COOP_NMENU_MAIN    = 1u,
    SE64_COOP_NMENU_PARTNER = 2u
};
#define SE64_COOP_INV_JSON_FILE_NAME    "coop-inv.json"
#define SE64_COOP_INV_PUBLISH_NS        UINT64_C(2000000000) /* 0.5 Hz when changed */
#define SE64_COOP_TRADE_WIRE_PREFIX     "[SE64TRADE]|"
#define SE64_COOP_TRADE_WIRE_PREFIX_LEN 12u
#define SE64_COOP_CLIENT_BUILD_ID       "se64-coop-client-c1a"
#define SE64_COOP_SHM_PUBLISH_NS        UINT64_C(100000000) /* 10 Hz HUD SHM publish */
#define SE64_COOP_ENV_HUD_SHM           "SE64_COOP_HUD_SHM"
#define SE64_COOP_ENV_CMD_SHM           "SE64_COOP_CMD_SHM"
#define SE64_COOP_ENV_SHM_DIR           "SE64_COOP_SHM_DIR"
#define SE64_COOP_ENV_BG3_TEST_TRIGGER  "SE64_COOP_BG3_TEST_TRIGGER"

#define SE64_COOP_ADAPT_COMBAT_HZ       30u
#define SE64_COOP_ADAPT_MOVE_HZ         30u
#define SE64_COOP_ADAPT_IDLE_HZ         10u
#define SE64_COOP_ADAPT_FAST_SPEED_U    300.0f  /* Skyrim units/s (~4.3 m/s run/sprint) */
#define SE64_COOP_ADAPT_MOVE_EPS_U      0.5f
#define SE64_COOP_ADAPT_ROT_EPS_RAD     0.01f
#define SE64_COOP_ADAPT_MOVE_HOLD_NS    UINT64_C(500000000) /* 500 ms before dropping to idle */
#define SE64_COOP_UNITS_TO_CMS          1.4285714f /* 100 cm / 70 Skyrim units */

#if defined(__ANDROID__) || defined(__aarch64__)
#define SE64_COOP_DEFAULT_PLATFORM      "android-arm64"
#else
#define SE64_COOP_DEFAULT_PLATFORM      "linux-x86_64"
#endif

enum Se64CoopClientLoopErr64 {
    SE64_COOP_CLOOP_OK               =  0,
    SE64_COOP_CLOOP_ERR_ARG          = -1,
    SE64_COOP_CLOOP_ERR_CONFIG       = -2,
    SE64_COOP_CLOOP_ERR_PIN_MISMATCH = -3,
    SE64_COOP_CLOOP_ERR_IPC          = -4
};

/* ------------------------------------------------------------------------- HUD snapshot structs */

typedef struct Se64CoopHudMember64 {
    uint8_t  occupied;
    uint8_t  role; /* enum Se64CoopMemberRole64 */
    uint8_t  downed;
    uint16_t slot;
    uint32_t player_id;
    uint32_t rtt_ms;
    char     name[SE64_COOP_NAME_MAX];
    char     platform[SE64_COOP_CIPC_MAX_PLATFORM];
} Se64CoopHudMember64;

typedef struct Se64CoopHudChatLine64 {
    uint32_t seq;
    uint32_t sender_player_id;
    uint64_t timestamp_us;
    char     sender_name[SE64_COOP_NAME_MAX];
    char     text[SE64_COOP_CIPC_MAX_CHAT + 1u];
} Se64CoopHudChatLine64;

typedef struct Se64CoopItemGrant64 {
    uint64_t grant_id;
    uint32_t form_id;
    uint32_t plugin_index;
    int32_t  count;
    uint8_t  source;
    uint32_t quest_form_id;
} Se64CoopItemGrant64;

/* Flat, self-contained, read-only HUD snapshot (zero pointers; safe to memcpy to UI thread). */
typedef struct Se64CoopHudState {
    uint8_t  enabled;
    uint8_t  connected;
    uint8_t  welcomed;
    uint8_t  hud_visible;
    uint8_t  is_authority;
    uint8_t  pins_verified;
    uint8_t  current_send_hz;
    uint8_t  online_count;

    uint32_t local_player_id;
    uint16_t local_slot;
    uint32_t authority_player_id;
    uint64_t lease_epoch;
    char     world_name[SE64_COOP_WORLD_MAX];

    Se64CoopHudMember64 roster[SE64_COOP_MAX_REMOTE_PLAYERS];

    uint8_t  leash_active;
    uint8_t  frozen_view;
    uint32_t leash_warning_seconds;
    uint32_t group_cell_form_id;
    float    group_pos[3];

    uint8_t  party_wipe_active;
    uint8_t  party_wipe_action;
    uint64_t party_wipe_checkpoint_rev;

    uint8_t               chat_count; /* 0..SE64_COOP_HUD_CHAT_LINES */
    uint32_t              chat_total_seq;
    Se64CoopHudChatLine64 chat_lines[SE64_COOP_HUD_CHAT_LINES];

    uint32_t pending_item_grants;
    uint32_t last_quest_form_id;
    uint16_t last_quest_stage;
    float    world_game_hour;
    uint32_t world_days_passed;

    uint32_t remote_players_active;
    uint32_t npcs_active;

    /* Opt-in active in-world actor controller telemetry (0 when active_actors=0). */
    uint8_t  active_actors_enabled;
    uint8_t  esp_found;
    uint16_t esp_esl_slot;
    uint32_t puppets_active;
    uint32_t mirrored_npcs_active;
    uint64_t quest_stages_applied;

    /* Phase C3 Downed / Bleedout / Revive telemetry. */
    uint8_t  local_downed;
    uint8_t  essential_armed;
    uint8_t  party_wipe_banner;
    uint32_t bleedout_remaining_s;

    /* BG3 Shared Co-op Dialogue HUD & telemetry (flat, memcpy-safe). */
    uint8_t                bg3_pins_verified;
    uint64_t               bg3_session_id;
    uint64_t               bg3_say_calls;
    uint64_t               bg3_say_ok_calls;
    uint64_t               bg3_sub_show_calls;
    uint64_t               bg3_sub_hide_calls;
    Se64CoopBg3DialogueHud bg3_hud;

    /* Packet & interpolation telemetry. */
    uint64_t packets_tx;
    uint64_t packets_rx;
    uint64_t state_tx;
    uint64_t state_rx;
    uint64_t npc_batches_rx;
    uint64_t ctrl_tx_drops;
    uint64_t state_tx_drops;
    uint64_t interp_interpolated;
    uint64_t interp_extrapolated;
    uint64_t interp_snapped;
    uint64_t interp_rejected;
    uint64_t lod_drops;
    uint64_t shm_hud_writes;
    uint64_t shm_cmds_processed;
} Se64CoopHudState;

typedef struct Se64CoopPendingQuestStage64 {
    uint32_t quest_form_id;
    uint16_t stage;
} Se64CoopPendingQuestStage64;

typedef struct Se64CoopPendingTrade64 {
    uint32_t target_player_id;
    uint32_t form_id;
    int32_t  count;
    char     item_name[64];
} Se64CoopPendingTrade64;

typedef struct Se64CoopBg3ClientState64 {
    uint8_t  pins_checked;
    uint8_t  pins_ok;
    size_t   pin_failed_index;

    uint64_t session_id;
    uint32_t npc_form_id;
    uint32_t npc_plugin_index;
    uint32_t speaker_player_id;
    uint8_t  speaker_session_active;
    uint8_t  local_in_dialogue;
    char     npc_name[SE64_COOP_CIPC_BG3_MAX_NPC_NAME + 1u];

    /* Speaker-side change tracking */
    uint32_t               last_line_topic_id;
    uint32_t               last_line_info_id;
    uint32_t               response_index;
    char                   last_line_subtitle[SE64_COOP_DLG_SUBTITLE_CAP];
    uint32_t               last_choice_count;
    uint64_t               last_choices_hash;
    Se64CoopDialogueChoice last_choices[SE64_COOP_DLG_MAX_CHOICES];
    uint8_t                has_selected_choice;
    uint32_t               selected_topic_id;
    uint32_t               selected_info_id;
    char                   selected_prompt[SE64_COOP_DLG_PROMPT_CAP];
    uint32_t               last_picked_topic_id;
    uint32_t               last_picked_info_id;
    uint8_t                was_speaking;

    /* Listener-side wire plugin indices for voting back exact FormIDs */
    uint32_t choice_topic_plugins[SE64_COOP_BG3_MAX_HUD_CHOICES];
    uint32_t choice_info_plugins[SE64_COOP_BG3_MAX_HUD_CHOICES];

    /* Pending listener playback latched from S2C 0x8B/0x8F/0x90 */
    uint8_t  pending_play_line;
    uint32_t pending_npc_form_id;
    uint32_t pending_topic_form_id;
    uint32_t pending_info_form_id;
    char     pending_subtitle[SE64_COOP_CIPC_BG3_MAX_SUBTITLE + 1u];

    uint8_t  pending_hide_subtitle;
    uint8_t  subtitle_active;
    uint8_t  ini_saved;
    uint8_t  prev_ini_gen;
    uint8_t  prev_ini_dlg;
    uint64_t last_sub_npc_va;

    uint8_t  last_say_ret;
    uint32_t last_sub_count;
    uint64_t say_calls;
    uint64_t say_ok_calls;
    uint64_t sub_show_calls;
    uint64_t sub_hide_calls;
    uint64_t play_errors;

    /* Opt-in E2E test trigger (gated strictly behind SE64_COOP_BG3_TEST_TRIGGER; default OFF). */
    char     test_trigger_path[SE64_COOP_CIPC_MAX_PATH];
    uint8_t  test_trigger_active;
    uint64_t test_trigger_last_ns;
} Se64CoopBg3ClientState64;

/* ------------------------------------------------------------------------- client loop struct */

typedef struct Se64CoopClientLoop64 {
    uint8_t enabled;
    uint8_t ipc_initialized;
    uint8_t pins_checked;
    uint8_t pins_ok;
    uint8_t pin_failed;
    size_t  pin_failed_index;
    uint8_t skip_pins_for_synthetic_test; /* default 0 (fail-closed) */
    uint8_t hello_sent;

    const Se64WhCodePin64 *custom_pins;
    size_t                 custom_pin_count;

    Se64CoopConfig64 cfg;
    uint8_t          compat_hash[32];
    uint16_t         device_score;
    char             platform[SE64_COOP_CIPC_MAX_PLATFORM];
    char             build_id[SE64_COOP_CIPC_MAX_BUILD_ID];
    char             snapshot_path[SE64_COOP_CIPC_MAX_PATH];

    uint64_t present_calls;
    uint32_t state_tick;
    uint64_t last_state_tx_ns;
    uint64_t last_move_ns;
    uint64_t last_reconnects;
    int64_t  clock_offset_us;
    uint8_t  has_clock_offset;

    /* Local player tracking for velocity & cell-change detection. */
    uint8_t  has_local_pose;
    uint8_t  last_is_interior;
    uint32_t last_cell_form_id;
    float    last_pos[3];
    float    last_rot_z;
    uint64_t last_pose_ns;
    Se64WhPlayerPose64 last_wh_pose;
    uint16_t last_health_pct;
    uint16_t last_magicka_pct;
    uint16_t last_stamina_pct;

    /* Pending item grant ring (bounded, zero malloc). */
    Se64CoopItemGrant64 grant_ring[SE64_COOP_PENDING_GRANTS_CAP];
    uint32_t            grant_head;
    uint32_t            grant_tail;
    uint32_t            grant_count;
    uint64_t            grant_drops;

    /* Pending quest stage ring (bounded, zero malloc; applied only when active_actors=1). */
    Se64CoopPendingQuestStage64 quest_ring[SE64_COOP_PENDING_QUESTS_CAP];
    uint32_t                    quest_head;
    uint32_t                    quest_tail;
    uint32_t                    quest_count;

    /* Shared combat & world-time pending rings (zero malloc). */
    struct {
        uint32_t attacker_player_id;
        uint32_t target_net_id;
        uint32_t weapon_fid;
        float    damage;
        uint32_t flags;
        uint32_t tick;
    } hit_req_ring[16];
    uint32_t hit_req_head;
    uint32_t hit_req_tail;
    uint32_t hit_req_count;

    struct {
        uint32_t target_net_id;
        float    health;
        float    health_max;
        uint32_t tick;
    } health_upd_ring[32];
    uint32_t health_upd_head;
    uint32_t health_upd_tail;
    uint32_t health_upd_count;

    struct {
        uint32_t target_net_id;
        uint32_t killer_id;
        uint32_t tick;
    } death_ring[16];
    uint32_t death_head;
    uint32_t death_tail;
    uint32_t death_count;

    uint8_t  pending_world_time;
    float    pending_wt_hour;
    uint32_t pending_wt_days;
    float    pending_wt_timescale;
    uint32_t pending_wt_weather;

    /* Wave 21: Interactive 3s ally revive channel state */
    uint8_t  revive_chan_active;
    uint8_t  revive_chan_anim_sent;
    uint8_t  revive_chan_progress_pct;
    uint32_t revive_chan_target_pid;
    uint64_t revive_chan_start_ns;
    uint64_t revive_channels_started;
    uint64_t revive_channels_done;

    /* Wave 25: Deep native Skyrim HUD notifications, native MessageBoxMenu, in-world A/E revive & spell grant */
    Se64CoopNativeNotify64 notify_ring[SE64_COOP_NOTIFY_RING_CAP];
    uint32_t notify_head;
    uint32_t notify_tail;
    uint32_t notify_count;
    uint64_t last_notify_ns;
    char     last_notify_text[200];
    uint64_t native_hud_notifies_sent;
    uint8_t  native_menu_open_req;
    uint8_t  native_menu_active_kind;
    uint8_t  native_menu_btn2_is_revive;
    uint32_t native_menu_partner_pid;
    uint32_t native_menu_last_cb_seq;
    uint64_t native_menu_last_open_ns;
    uint64_t native_menus_opened;
    uint64_t native_menu_actions;
    uint8_t  interact_partner_req;
    uint64_t interact_last_ns;
    uint64_t inworld_revives_started;
    uint8_t  revive_spell_granted;
    uint8_t  lang_checked;
    uint8_t  lang_is_de;

    /* Wave 22: One-tap Teleport-to-Partner request & counter */
    uint8_t  tp_partner_requested;
    uint32_t tp_partner_target_pid;
    uint64_t tp_partner_applied;

    /* Authority nearby-NPC broadcast & combat diff cache (up to 48 high-process NPCs). */
    struct {
        uint8_t  used;
        uint8_t  prev_dead;
        uint32_t net_id;
        float    prev_pos[3];
        float    prev_hp;
        float    prev_max_hp;
        uint64_t prev_ns;
        uint64_t last_seen_ns;
    } auth_npc_cache[48];
    uint64_t last_auth_npc_tx_ns;
    uint64_t auth_npc_batches_tx;
    uint64_t last_auth_wt_tx_ns;
    uint8_t  has_auth_wt;
    float    last_auth_wt_hour;
    uint32_t last_auth_wt_days;
    uint32_t last_auth_wt_weather;
    uint64_t last_guest_hit_poll_ns;

    /* Wave 16: Shared quests & world-object (door/lock/activator/pickup) sync rings & caches. */
    struct {
        uint32_t ref_form_id;
        uint32_t ref_plugin_index;
        uint8_t  enabled;
        uint8_t  deleted;
        uint8_t  lock_level;
        uint16_t open_state;
        float    pos[3];
    } ref_state_ring[32];
    uint32_t ref_state_head;
    uint32_t ref_state_tail;
    uint32_t ref_state_count;

    struct {
        uint32_t requester_player_id;
        uint32_t ref_form_id;
        uint32_t ref_plugin_index;
        uint32_t kind;
    } act_req_ring[16];
    uint32_t act_req_head;
    uint32_t act_req_tail;
    uint32_t act_req_count;

    struct {
        uint32_t requester_player_id;
        uint32_t ref_form_id;
        uint32_t ref_plugin_index;
    } pickup_req_ring[16];
    uint32_t pickup_req_head;
    uint32_t pickup_req_tail;
    uint32_t pickup_req_count;

    struct {
        uint8_t  used;
        uint32_t quest_fid;
        uint16_t last_stage;
    } auth_quest_cache[128];
    uint8_t  auth_quest_seeded;
    uint64_t last_auth_quest_ns;
    uint64_t auth_quests_tx;

    struct {
        uint8_t  used;
        uint8_t  base_type;
        uint8_t  enabled;
        uint8_t  deleted;
        uint8_t  lock_level;
        uint16_t open_state;
        uint32_t ref_fid;
    } cell_ref_cache[128];
    uint64_t cell_ref_cached_cell_va;
    uint8_t  cell_ref_seeded;
    uint64_t last_cell_ref_ns;
    uint64_t auth_refs_tx;
    uint64_t guest_ref_reqs_tx;

    /* Wave 17: Shared Container / Corpse Loot Sync & Load-Door Group Follow. */
    struct {
        uint32_t container_form_id;
        uint32_t container_plugin_index;
        uint32_t by_player;
        uint8_t  item_count;
        Se64CoopContainerItemDelta64 items[SE64_COOP_CIPC_MAX_CONT_DELTAS];
    } cont_delta_ring[16];
    uint32_t cont_delta_head;
    uint32_t cont_delta_tail;
    uint32_t cont_delta_count;

    struct {
        uint8_t  active;
        uint32_t container_fid;
        uint64_t container_va;
        uint32_t snap_count;
        uint32_t snap_fids[64];
        int32_t  snap_cnts[64];
        uint64_t last_poll_ns;
    } open_cont;

    struct {
        uint8_t  pending;
        uint8_t  follow_requested;
        uint32_t lead_player_id;
        uint32_t target_cell_fid;
        float    target_pos[3];
        uint32_t door_ref_fid;
    } join_offer;

    uint64_t cont_deltas_tx;
    uint64_t cont_deltas_rx;
    uint64_t join_offers_rx;

    /* Wave 18-20: Snapshot Checkpoints, Host Migration & Ranged/Magic telemetry. */
    uint64_t snapshot_rev;
    uint64_t snapshot_covers_seq;
    uint8_t  checkpoint_save_requested;
    uint8_t  snapshot_load_required;
    uint64_t checkpoints_uploaded;
    uint64_t snapshot_status_rx;
    uint64_t last_auto_ckpt_ns;
    uint64_t auto_ckpt_interval_ns;
    uint64_t spells_sent;
    uint64_t arrows_sent;

    /* Pending player-to-player outgoing trades + inventory JSON export state. */
    Se64CoopPendingTrade64 trade_ring[SE64_COOP_PENDING_TRADES_CAP];
    uint32_t               trade_head;
    uint32_t               trade_tail;
    uint32_t               trade_count;
    char                   inv_json_path[SE64_COOP_CIPC_MAX_PATH];
    uint64_t               last_inv_pub_ns;
    uint64_t               last_inv_hash;
    uint8_t                inv_json_written;
    uint64_t               trade_items_sent;
    uint64_t               trade_items_received;
    uint64_t               trade_grants_applied;

    /* Per-frame interpolated outputs for remote players & mirrored NPCs. */
    Se64CoopInterpPose64 remote_poses[SE64_COOP_MAX_REMOTE_PLAYERS];
    Se64CoopInterpPose64 npc_poses[SE64_COOP_MAX_MIRRORED_NPCS];

    /* Lock-free SHM HUD & Command bridge (opt-in; mapped only when enabled & path resolved). */
    char            hud_shm_path[SE64_COOP_CIPC_MAX_PATH];
    char            cmd_shm_path[SE64_COOP_CIPC_MAX_PATH];
    int             hud_shm_fd;
    int             cmd_shm_fd;
    Se64CoopHudShm *hud_shm;
    Se64CoopCmdShm *cmd_shm;
    uint8_t         shm_dirty;
    uint8_t         leave_requested;
    uint64_t        last_shm_pub_ns;
    uint64_t        shm_hud_writes;
    uint64_t        shm_cmds_processed;

    /* Local appearance, equipment & animation sync (pillared on coop_puppet_visuals64.h). */
    Se64CoopLocalAnimTracker64   local_anim_tracker;
    Se64CoopEquipmentSnapshot64  local_eq;
    uint8_t                      has_local_eq;
    uint32_t                     local_eq_rev;
    uint64_t                     last_eq_poll_ns;
    Se64CoopAppearanceSnapshot64 local_app;
    uint8_t                      local_app_sent;
    uint32_t                     local_app_blob_ver;
    uint64_t                     last_app_poll_ns;

    /* Subsystems & read-only HUD snapshot. */
    Se64CoopVoiceLip64       voice_lip;
    Se64CoopBg3ClientState64 bg3;
    Se64CoopReviveCtrl64     revive;
    Se64CoopActiveWorld64    active;
    Se64CoopInterpWorld64    interp;
    Se64CoopClientIpc64      ipc;
    Se64CoopHudState         hud;
} Se64CoopClientLoop64;

/* ------------------------------------------------------------------------- internal helpers */

static inline uint64_t se64_cloop_server_time_us_(const Se64CoopClientLoop64 *loop,
                                                  uint64_t now_us) {
    if (!loop->has_clock_offset) return now_us;
    int64_t t = (int64_t)now_us + loop->clock_offset_us;
    return (t > 0) ? (uint64_t)t : 0u;
}

static inline void se64_cloop_copy_str_(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static inline void se64_cloop_sanitize_wire_str_(char *dst, size_t cap,
                                                 const char *src, size_t max_len) {
    if (!dst || cap == 0u) return;
    dst[0] = '\0';
    if (!src) return;
    size_t lim = cap - 1u;
    if (max_len < lim) lim = max_len;
    size_t n = 0u;
    while (n < lim && src[n] != '\0') {
        unsigned char ch = (unsigned char)src[n];
        dst[n] = (ch < 0x20u || ch == 0x7fu) ? ' ' : (char)ch;
        ++n;
    }
    dst[n] = '\0';
    if (n > 0u && !se64_coop_uri_utf8_valid_((const uint8_t *)dst, n)) {
        for (size_t i = 0u; i < n; ++i) {
            if ((unsigned char)dst[i] >= 0x80u) dst[i] = '?';
        }
    }
}

static inline uint8_t se64_cloop_find_slot_for_pid_(const Se64CoopClientLoop64 *loop,
                                                    uint32_t pid,
                                                    const char **name_out) {
    if (name_out) *name_out = "";
    if (!loop) return 0u;
    if (pid != 0u && pid == loop->hud.local_player_id) {
        if (name_out) *name_out = loop->cfg.display_name;
        return (loop->hud.local_slot < SE64_COOP_BG3_MAX_PLAYERS)
                   ? (uint8_t)loop->hud.local_slot : 0u;
    }
    for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        if (loop->hud.roster[i].occupied && loop->hud.roster[i].player_id == pid) {
            if (name_out) *name_out = loop->hud.roster[i].name;
            return (loop->hud.roster[i].slot < SE64_COOP_BG3_MAX_PLAYERS)
                       ? (uint8_t)loop->hud.roster[i].slot : (uint8_t)(i & 3u);
        }
    }
    /* Fallback via interp.players[] or slot distinct from local slot if roster hasn't arrived yet. */
    for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        if (loop->interp.players[i].occupied && loop->interp.players[i].entity_id == pid) {
            return (uint8_t)(i & 3u);
        }
    }
    uint8_t local_s = (loop->hud.local_slot < SE64_COOP_BG3_MAX_PLAYERS)
                          ? (uint8_t)loop->hud.local_slot : 0u;
    return (pid != 0u && pid != loop->hud.local_player_id)
               ? (uint8_t)((local_s + 1u) % SE64_COOP_BG3_MAX_PLAYERS) : local_s;
}

static inline int se64_cloop_resolve_remote_slot_(const Se64CoopClientLoop64 *loop,
                                                  uint32_t pid,
                                                  uint16_t *slot_out) {
    if (!loop || pid == 0u || !slot_out) return 0;
    if (loop->hud.welcomed && pid == loop->hud.local_player_id) return 0;
    for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        if (loop->hud.roster[i].occupied && loop->hud.roster[i].player_id == pid) {
            uint16_t s = loop->hud.roster[i].slot;
            *slot_out = (s < SE64_COOP_MAX_REMOTE_PLAYERS) ? s : (uint16_t)i;
            return 1;
        }
    }
    for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        if (loop->interp.players[i].occupied && loop->interp.players[i].entity_id == pid) {
            *slot_out = (uint16_t)i;
            return 1;
        }
    }
    /* Allocate fallback display slot distinct from local slot before MemberUpdate/U0 arrives. */
    uint16_t local_s = (loop->hud.local_slot < SE64_COOP_MAX_REMOTE_PLAYERS)
                           ? loop->hud.local_slot : 0u;
    *slot_out = (uint16_t)((local_s + 1u + (pid % (SE64_COOP_MAX_REMOTE_PLAYERS - 1u))) %
                           SE64_COOP_MAX_REMOTE_PLAYERS);
    return 1;
}

static inline int se64_cloop_bg3_find_choice_(const Se64CoopBg3DialogueHud *bh,
                                              uint32_t topic_fid,
                                              uint32_t info_fid,
                                              uint32_t *idx_out) {
    if (!bh || !idx_out) return 0;
    for (uint32_t i = 0u; i < bh->choice_count; ++i) {
        if (bh->choices[i].topic_form_id == topic_fid &&
            (info_fid == 0u || bh->choices[i].info_form_id == info_fid)) {
            *idx_out = i;
            return 1;
        }
    }
    if (info_fid != 0u) {
        for (uint32_t i = 0u; i < bh->choice_count; ++i) {
            if (bh->choices[i].info_form_id == info_fid) {
                *idx_out = i;
                return 1;
            }
        }
    }
    return 0;
}

static inline uint64_t se64_cloop_hash_choices_(const Se64CoopDialogueSnapshot *snap) {
    uint64_t h = UINT64_C(14695981039346656037);
    const uint64_t prime = UINT64_C(1099511628211);
    h ^= (uint64_t)snap->choice_count; h *= prime;
    uint32_t cnt = snap->choice_count < SE64_COOP_DLG_MAX_CHOICES
                       ? snap->choice_count : (uint32_t)SE64_COOP_DLG_MAX_CHOICES;
    for (uint32_t i = 0u; i < cnt; ++i) {
        const Se64CoopDialogueChoice *ch = &snap->choices[i];
        h ^= (uint64_t)ch->topic_form_id; h *= prime;
        h ^= (uint64_t)ch->info_form_id;  h *= prime;
        h ^= (uint64_t)ch->said_before;   h *= prime;
        for (size_t k = 0u; ch->prompt_text[k] != '\0'; ++k) {
            h ^= (uint8_t)ch->prompt_text[k]; h *= prime;
        }
    }
    return h;
}

/* Safely estimate ActorValue % (0..10000) from ActorValueModifier[3] {perm, temp, dmg}.
 * Never fails the pose read if modifiers are zero or unreadable. */
static inline uint16_t se64_cloop_read_av_pct_(SeCpu *c, uint64_t player_va,
                                               uint32_t avmod_off, int bleeding_out) {
    if (bleeding_out) return 0u;
    float perm = 0.0f, temp = 0.0f, dmg = 0.0f;
    if (!se64_wh_try_load_f32(c, player_va + avmod_off + 0u, &perm) ||
        !se64_wh_try_load_f32(c, player_va + avmod_off + 4u, &temp) ||
        !se64_wh_try_load_f32(c, player_va + avmod_off + 8u, &dmg)) {
        return 10000u;
    }
    if (!isfinite(perm) || !isfinite(temp) || !isfinite(dmg)) return 10000u;
    if (dmg >= 0.0f) return 10000u;
    float max_est = 100.0f + perm + temp;
    if (max_est < 1.0f) max_est = 100.0f;
    float cur = max_est + dmg; /* dmg is negative in Skyrim SE */
    if (cur <= 0.0f) return 0u;
    float pct = (cur / max_est) * 10000.0f;
    if (pct >= 10000.0f) return 10000u;
    if (pct <= 0.0f) return 0u;
    return (uint16_t)(pct + 0.5f);
}

static inline uint8_t se64_cloop_select_send_hz_(const Se64CoopClientLoop64 *loop,
                                                 uint32_t decoded_flags,
                                                 float speed_units_s,
                                                 int moved_now,
                                                 uint64_t now_ns) {
    if ((decoded_flags & SE64_WH_AFLAG_WEAPON_DRAWN) != 0u ||
        (decoded_flags & SE64_WH_AFLAG_SPRINTING) != 0u ||
        speed_units_s >= SE64_COOP_ADAPT_FAST_SPEED_U) {
        return (uint8_t)SE64_COOP_ADAPT_COMBAT_HZ;
    }
    if (moved_now ||
        (loop->last_move_ns != 0u && now_ns >= loop->last_move_ns &&
         (now_ns - loop->last_move_ns) <= SE64_COOP_ADAPT_MOVE_HOLD_NS)) {
        uint8_t mv_hz = loop->cfg.guest_hz ? loop->cfg.guest_hz : (uint8_t)SE64_COOP_ADAPT_MOVE_HZ;
        return (mv_hz < (uint8_t)SE64_COOP_ADAPT_MOVE_HZ) ? (uint8_t)SE64_COOP_ADAPT_MOVE_HZ : mv_hz;
    }
    return (uint8_t)SE64_COOP_ADAPT_IDLE_HZ;
}

static inline void se64_cloop_push_chat_hud_(Se64CoopHudState *hud,
                                             uint32_t sender_pid,
                                             uint64_t ts_us,
                                             const char *sender_name,
                                             const char *text) {
    uint32_t next_seq = hud->chat_total_seq + 1u;
    if (next_seq == 0u) next_seq = 1u;
    hud->chat_total_seq = next_seq;
    if (hud->chat_count < SE64_COOP_HUD_CHAT_LINES) {
        Se64CoopHudChatLine64 *dst = &hud->chat_lines[hud->chat_count++];
        memset(dst, 0, sizeof(*dst));
        dst->seq              = next_seq;
        dst->sender_player_id = sender_pid;
        dst->timestamp_us     = ts_us;
        se64_cloop_copy_str_(dst->sender_name, sizeof(dst->sender_name), sender_name);
        se64_cloop_copy_str_(dst->text, sizeof(dst->text), text);
    } else {
        /* Shift left by 1 so chat_lines[0..7] stays chronological (oldest..newest). */
        memmove(&hud->chat_lines[0], &hud->chat_lines[1],
                (SE64_COOP_HUD_CHAT_LINES - 1u) * sizeof(hud->chat_lines[0]));
        Se64CoopHudChatLine64 *dst = &hud->chat_lines[SE64_COOP_HUD_CHAT_LINES - 1u];
        memset(dst, 0, sizeof(*dst));
        dst->seq              = next_seq;
        dst->sender_player_id = sender_pid;
        dst->timestamp_us     = ts_us;
        se64_cloop_copy_str_(dst->sender_name, sizeof(dst->sender_name), sender_name);
        se64_cloop_copy_str_(dst->text, sizeof(dst->text), text);
    }
}

static inline void se64_cloop_recount_roster_(Se64CoopHudState *hud) {
    uint8_t n = 0u;
    for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        if (hud->roster[i].occupied) ++n;
    }
    hud->online_count = n;
}

static inline int se64_cloop_is_german_(Se64CoopClientLoop64 *loop) {
    if (loop && loop->lang_checked) return loop->lang_is_de ? 1 : 0;
    const char *env = getenv("SE64_LANG");
    if (!env || !env[0]) env = getenv("LANG");
    if (!env || !env[0]) env = getenv("LC_ALL");
    int is_de = 0;
    if (env && (env[0] == 'd' || env[0] == 'D') && (env[1] == 'e' || env[1] == 'E')) {
        is_de = 1;
    }
    if (loop) {
        loop->lang_checked = 1u;
        loop->lang_is_de   = is_de ? 1u : 0u;
    }
    return is_de;
}

static inline void se64_cloop_enqueue_hud_notify_(
    Se64CoopClientLoop64 *loop, const char *text, const char *sound
) {
    if (!loop || !text || !text[0]) return;
    if (loop->notify_count > 0u) {
        uint32_t prev = (loop->notify_tail + SE64_COOP_NOTIFY_RING_CAP - 1u) % SE64_COOP_NOTIFY_RING_CAP;
        if (strcmp(loop->notify_ring[prev].text, text) == 0) return;
    }
    if (loop->notify_count >= SE64_COOP_NOTIFY_RING_CAP) {
        loop->notify_head = (loop->notify_head + 1u) % SE64_COOP_NOTIFY_RING_CAP;
        --loop->notify_count;
    }
    Se64CoopNativeNotify64 *slot = &loop->notify_ring[loop->notify_tail];
    se64_cloop_copy_str_(slot->text, sizeof(slot->text), text);
    se64_cloop_copy_str_(slot->sound, sizeof(slot->sound), sound ? sound : "");
    loop->notify_tail = (loop->notify_tail + 1u) % SE64_COOP_NOTIFY_RING_CAP;
    ++loop->notify_count;
}

static inline int se64_cloop_start_ally_revive_(
    Se64CoopClientLoop64 *loop, uint32_t want_pid, int check_proximity
) {
    if (!loop || loop->revive.local_downed || loop->revive_chan_active) return 0;
    if (!loop->ipc_initialized || !se64_coop_cipc_is_connected64(&loop->ipc)) return 0;
    uint32_t chosen_pid = 0u;
    const char *chosen_name = "Partner";
    float best_dsq = 1e30f;
    for (uint32_t ri = 0u; ri < SE64_COOP_MAX_REMOTE_PLAYERS; ++ri) {
        const Se64CoopHudMember64 *rm = &loop->hud.roster[ri];
        if (!rm->occupied || rm->player_id == 0u || rm->player_id == loop->hud.local_player_id || !rm->downed)
            continue;
        if (want_pid != 0u && rm->player_id != want_pid) continue;
        float dsq = 0.0f;
        if (check_proximity) {
            if (!loop->has_local_pose) continue;
            int found_pose = 0;
            for (uint32_t pi = 0u; pi < SE64_COOP_MAX_REMOTE_PLAYERS; ++pi) {
                if (loop->remote_poses[pi].valid && loop->remote_poses[pi].entity_id == rm->player_id) {
                    dsq = se64_coop_dist3_sq64(loop->last_pos, loop->remote_poses[pi].pos);
                    found_pose = 1;
                    break;
                }
            }
            if (!found_pose || dsq > (SE64_COOP_INWORLD_REVIVE_DIST * SE64_COOP_INWORLD_REVIVE_DIST)) continue;
        }
        if (chosen_pid == 0u || dsq < best_dsq) {
            best_dsq = dsq;
            chosen_pid = rm->player_id;
            chosen_name = rm->name[0] ? rm->name : "Partner";
        }
    }
    if (chosen_pid == 0u) return 0;
    const float *lp = loop->has_local_pose ? loop->last_pos : NULL;
    if (se64_coop_cipc_send_revive64(&loop->ipc, (uint8_t)SE64_COOP_REVIVE_START,
                                     chosen_pid, (uint8_t)SE64_COOP_REVIVE_METHOD_SPELL,
                                     0.0f, lp, 0u) != SE64_COOP_CIPC_OK) {
        return 0;
    }
    loop->revive_chan_active       = 1u;
    loop->revive_chan_anim_sent    = 0u;
    loop->revive_chan_progress_pct = 0u;
    loop->revive_chan_target_pid   = chosen_pid;
    loop->revive_chan_start_ns     = 0u;
    ++loop->revive_channels_started;
    loop->shm_dirty = 1u;
    char nbuf[160];
    if (se64_cloop_is_german_(loop)) {
        snprintf(nbuf, sizeof(nbuf), "Belebe %s wieder...", chosen_name);
    } else {
        snprintf(nbuf, sizeof(nbuf), "Reviving %s...", chosen_name);
    }
    se64_cloop_enqueue_hud_notify_(loop, nbuf, "MAGRestorationCast");
    return 1;
}

static inline int se64_cloop_parse_trade_wire_(const char *text,
                                               uint32_t *target_pid_out,
                                               uint32_t *form_id_out,
                                               int32_t *count_out,
                                               char *name_out,
                                               size_t name_cap) {
    if (!text || strncmp(text, SE64_COOP_TRADE_WIRE_PREFIX, SE64_COOP_TRADE_WIRE_PREFIX_LEN) != 0) {
        return 0;
    }
    const char *p = text + SE64_COOP_TRADE_WIRE_PREFIX_LEN;
    char *end1 = NULL;
    unsigned long tpid = strtoul(p, &end1, 10);
    if (!end1 || end1 == p || *end1 != '|' || tpid == 0ul || tpid > UINT32_MAX) return 0;

    p = end1 + 1;
    char *end2 = NULL;
    unsigned long fid = strtoul(p, &end2, 16);
    if (!end2 || end2 == p || *end2 != '|' || fid == 0ul || fid > UINT32_MAX) return 0;

    p = end2 + 1;
    char *end3 = NULL;
    long cnt = strtol(p, &end3, 10);
    if (!end3 || end3 == p || (*end3 != '|' && *end3 != '\0') || cnt <= 0l || cnt > 999999l) return 0;

    if (target_pid_out) *target_pid_out = (uint32_t)tpid;
    if (form_id_out)    *form_id_out    = (uint32_t)fid;
    if (count_out)      *count_out      = (int32_t)cnt;
    if (name_out && name_cap > 0u) {
        if (*end3 == '|') {
            se64_cloop_copy_str_(name_out, name_cap, end3 + 1);
        } else {
            name_out[0] = '\0';
        }
    }
    return 1;
}

static inline void se64_cloop_handle_event_(Se64CoopClientLoop64 *loop,
                                            const Se64CoopClientEvent64 *ev,
                                            uint64_t now_us) {
    switch (ev->kind) {
    case SE64_COOP_CIPC_S2C_WELCOME:
        loop->hud.welcomed            = 1u;
        loop->hud.local_player_id     = ev->u.welcome.player_id;
        loop->hud.local_slot          = ev->u.welcome.slot;
        loop->hud.authority_player_id = ev->u.welcome.authority_id;
        loop->hud.lease_epoch         = ev->u.welcome.lease_epoch;
        loop->hud.is_authority        = (ev->u.welcome.authority_id != 0u &&
                                         ev->u.welcome.authority_id == ev->u.welcome.player_id) ? 1u : 0u;
        loop->hud.bg3_hud.local_player_slot =
            (ev->u.welcome.slot < SE64_COOP_BG3_MAX_PLAYERS) ? (uint8_t)ev->u.welcome.slot : 0u;
        se64_cloop_copy_str_(loop->hud.world_name, sizeof(loop->hud.world_name),
                             ev->u.welcome.world_name);
        se64_cloop_copy_str_(loop->snapshot_path, sizeof(loop->snapshot_path),
                             ev->u.welcome.snapshot_path);
        if (ev->u.welcome.server_time_us > 0u) {
            loop->clock_offset_us  = (int64_t)ev->u.welcome.server_time_us - (int64_t)now_us;
            loop->has_clock_offset = 1u;
        }
        /* Wave 24: Re-sync equipment, FaceGen appearance, and current cell after every Welcome/WAN reconnect. */
        loop->has_local_eq      = 0u;
        loop->local_app_sent    = 0u;
        loop->last_eq_poll_ns   = 0u;
        loop->last_app_poll_ns  = 0u;
        loop->last_cell_form_id = 0u;
        {
            char wmsg[160];
            const char *wn = loop->hud.world_name[0] ? loop->hud.world_name : "Co-op";
            if (se64_cloop_is_german_(loop)) {
                snprintf(wmsg, sizeof(wmsg), "Skyrim Co-op: Verbunden (%s)", wn);
            } else {
                snprintf(wmsg, sizeof(wmsg), "Skyrim Co-op: Connected (%s)", wn);
            }
            se64_cloop_enqueue_hud_notify_(loop, wmsg, "UIObjectiveNew");
        }
        break;

    case SE64_COOP_CIPC_S2C_REMOTE_PLAYER_STATE: {
        Se64CoopEntitySample64 samp;
        se64_coop_u0_to_interp_sample64(&ev->u.remote_player.state, &samp);
        if (se64_coop_interp_push_player_at64(&loop->interp,
                                              ev->u.remote_player.player_id,
                                              ev->u.remote_player.state.sender_slot,
                                              &samp,
                                              now_us) == SE64_COOP_INTERP_OK) {
            ++loop->hud.state_rx;
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_NPC_STATE_BATCH:
        ++loop->hud.npc_batches_rx;
        for (uint8_t i = 0u; i < ev->u.npc_batch.count; ++i) {
            Se64CoopEntitySample64 samp;
            se64_coop_u0_to_interp_sample64(&ev->u.npc_batch.entries[i].state, &samp);
            (void)se64_coop_interp_push_npc_at64(&loop->interp,
                                                 ev->u.npc_batch.entries[i].net_id,
                                                 &samp,
                                                 now_us);
        }
        break;

    case SE64_COOP_CIPC_S2C_WORLD_DELTA:
        if (ev->u.world_delta.delta_kind == SE64_COOP_WDELTA_QUEST_STAGE) {
            loop->hud.last_quest_form_id = ev->u.world_delta.quest_form_id;
            loop->hud.last_quest_stage   = ev->u.world_delta.quest_stage;
            if (loop->active.enabled && ev->u.world_delta.quest_form_id != 0u &&
                loop->quest_count < SE64_COOP_PENDING_QUESTS_CAP) {
                Se64CoopPendingQuestStage64 *q = &loop->quest_ring[loop->quest_tail];
                q->quest_form_id = ev->u.world_delta.quest_form_id;
                q->stage         = ev->u.world_delta.quest_stage;
                loop->quest_tail = (loop->quest_tail + 1u) % SE64_COOP_PENDING_QUESTS_CAP;
                ++loop->quest_count;
                se64_cloop_enqueue_hud_notify_(
                    loop,
                    se64_cloop_is_german_(loop) ? "Co-op: Quest-Fortschritt synchronisiert"
                                                : "Co-op: Quest progress synced",
                    "UIObjectiveNew"
                );
            }
        } else if (ev->u.world_delta.delta_kind == SE64_COOP_WDELTA_WORLD_TIME) {
            loop->hud.world_game_hour   = ev->u.world_delta.game_hour;
            loop->hud.world_days_passed = ev->u.world_delta.days_passed;
            loop->pending_world_time    = 1u;
            loop->pending_wt_hour       = ev->u.world_delta.game_hour;
            loop->pending_wt_days       = ev->u.world_delta.days_passed;
            loop->pending_wt_timescale  = ev->u.world_delta.timescale;
            loop->pending_wt_weather    = ev->u.world_delta.weather_form_id;
        }
        break;

    case SE64_COOP_CIPC_S2C_CHAT_RECV: {
        uint32_t t_pid = 0u, t_fid = 0u;
        int32_t  t_cnt = 0;
        char     t_name[64];
        if (se64_cloop_parse_trade_wire_(ev->u.chat.text, &t_pid, &t_fid, &t_cnt, t_name, sizeof(t_name))) {
            if (ev->u.chat.sender_player_id != 0u &&
                ev->u.chat.sender_player_id == loop->hud.local_player_id) {
                break; /* Already logged locally on send; never self-grant */
            }
            const char *sname = ev->u.chat.sender_name[0] ? ev->u.chat.sender_name : "Partner";
            const char *iname = t_name[0] ? t_name : "Item";
            char msg[SE64_COOP_HUD_CHAT_TEXT_CAP];
            if (loop->hud.local_player_id != 0u && t_pid == loop->hud.local_player_id) {
                if (loop->grant_count < SE64_COOP_PENDING_GRANTS_CAP) {
                    Se64CoopItemGrant64 *g = &loop->grant_ring[loop->grant_tail];
                    memset(g, 0, sizeof(*g));
                    g->grant_id = ++loop->trade_items_received;
                    g->form_id  = t_fid;
                    g->count    = t_cnt;
                    g->source   = 2u; /* player-to-player trade */
                    loop->grant_tail = (loop->grant_tail + 1u) % SE64_COOP_PENDING_GRANTS_CAP;
                    ++loop->grant_count;
                } else {
                    ++loop->grant_drops;
                }
                loop->hud.pending_item_grants = loop->grant_count;
                snprintf(msg, sizeof(msg), "\xe2\x87\x84 +%dx %s (%s)", t_cnt, iname, sname);
                se64_cloop_push_chat_hud_(&loop->hud, ev->u.chat.sender_player_id,
                                          ev->u.chat.server_time_us, "Handel", msg);
                {
                    char tmsg[180];
                    if (se64_cloop_is_german_(loop)) snprintf(tmsg, sizeof(tmsg), "%s gab dir %dx %s", sname, t_cnt, iname);
                    else snprintf(tmsg, sizeof(tmsg), "%s gave you %dx %s", sname, t_cnt, iname);
                    se64_cloop_enqueue_hud_notify_(loop, tmsg, "UIObjectiveNew");
                }
            } else {
                const char *rname = NULL;
                (void)se64_cloop_find_slot_for_pid_(loop, t_pid, &rname);
                snprintf(msg, sizeof(msg), "\xe2\x87\x84 %s -> %s: %dx %s",
                         sname, (rname && rname[0]) ? rname : "Partner", t_cnt, iname);
                se64_cloop_push_chat_hud_(&loop->hud, ev->u.chat.sender_player_id,
                                          ev->u.chat.server_time_us, "Handel", msg);
            }
            break;
        }
        se64_cloop_push_chat_hud_(&loop->hud,
                                  ev->u.chat.sender_player_id,
                                  ev->u.chat.server_time_us,
                                  ev->u.chat.sender_name,
                                  ev->u.chat.text);
        if (ev->u.chat.sender_player_id != loop->hud.local_player_id && ev->u.chat.text[0]) {
            char cbuf[196];
            const char *sn = ev->u.chat.sender_name[0] ? ev->u.chat.sender_name : "Partner";
            snprintf(cbuf, sizeof(cbuf), "%s: %.150s", sn, ev->u.chat.text);
            se64_cloop_enqueue_hud_notify_(loop, cbuf, "UIMenuFocus");
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_ITEM_GRANT_RECV:
        if (loop->grant_count < SE64_COOP_PENDING_GRANTS_CAP) {
            Se64CoopItemGrant64 *g = &loop->grant_ring[loop->grant_tail];
            g->grant_id      = ev->u.item_grant.grant_id;
            g->form_id       = ev->u.item_grant.form_id;
            g->plugin_index  = ev->u.item_grant.plugin_index;
            g->count         = ev->u.item_grant.count;
            g->source        = ev->u.item_grant.source;
            g->quest_form_id = ev->u.item_grant.quest_form_id;
            loop->grant_tail = (loop->grant_tail + 1u) % SE64_COOP_PENDING_GRANTS_CAP;
            ++loop->grant_count;
        } else {
            ++loop->grant_drops;
        }
        loop->hud.pending_item_grants = loop->grant_count;
        break;

    case SE64_COOP_CIPC_S2C_LEASH_STATUS:
        loop->hud.leash_active          = ev->u.leash.active;
        loop->hud.frozen_view           = ev->u.leash.frozen_view;
        loop->hud.leash_warning_seconds = ev->u.leash.warning_seconds;
        loop->hud.group_cell_form_id    = ev->u.leash.group_cell_form_id;
        memcpy(loop->hud.group_pos, ev->u.leash.group_pos, sizeof(loop->hud.group_pos));
        break;

    case SE64_COOP_CIPC_S2C_MEMBER_UPDATE: {
        if (ev->u.member.event_kind == SE64_COOP_MEMBER_LEAVE) {
            char left_name[SE64_COOP_NAME_MAX] = { 0 };
            for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
                if (loop->hud.roster[i].occupied &&
                    loop->hud.roster[i].player_id == ev->u.member.player_id) {
                    se64_cloop_copy_str_(left_name, sizeof(left_name), loop->hud.roster[i].name);
                    uint16_t rslot = loop->hud.roster[i].slot < SE64_COOP_MAX_REMOTE_PLAYERS
                                         ? loop->hud.roster[i].slot : (uint16_t)i;
                    se64_coop_active_clear_slot_targets64(&loop->active, rslot);
                    memset(&loop->hud.roster[i], 0, sizeof(loop->hud.roster[i]));
                }
            }
            if (ev->u.member.player_id != 0u && ev->u.member.player_id != loop->hud.local_player_id) {
                const char *ln = left_name[0] ? left_name : (ev->u.member.name[0] ? ev->u.member.name : "Partner");
                char lmsg[160];
                if (se64_cloop_is_german_(loop)) snprintf(lmsg, sizeof(lmsg), "%s hat die Welt verlassen", ln);
                else snprintf(lmsg, sizeof(lmsg), "%s left the world", ln);
                se64_cloop_enqueue_hud_notify_(loop, lmsg, NULL);
            }
            se64_coop_interp_remove_player64(&loop->interp, ev->u.member.player_id);
            if (ev->u.member.player_id != 0u && ev->u.member.player_id == loop->hud.authority_player_id) {
                loop->hud.authority_player_id = 0u;
                if (ev->u.member.player_id == loop->hud.local_player_id) {
                    loop->hud.is_authority = 0u;
                }
            }
        } else if (ev->u.member.slot < SE64_COOP_MAX_REMOTE_PLAYERS) {
            Se64CoopHudMember64 *m = &loop->hud.roster[ev->u.member.slot];
            uint8_t was_occ    = m->occupied;
            uint8_t was_downed = m->downed;
            uint32_t prev_pid  = m->player_id;
            m->occupied  = 1u;
            m->player_id = ev->u.member.player_id;
            m->slot      = ev->u.member.slot;
            m->role      = ev->u.member.role;
            m->downed    = ev->u.member.downed;
            m->rtt_ms    = ev->u.member.rtt_ms;
            se64_cloop_copy_str_(m->name, sizeof(m->name), ev->u.member.name);
            se64_cloop_copy_str_(m->platform, sizeof(m->platform), ev->u.member.platform);
            /* Wave 25: Sync partner name immediately to puppet TESNPC crosshair & emit native HUD toasts. */
            if (ev->u.member.player_id != 0u && ev->u.member.player_id != loop->hud.local_player_id) {
                const char *mn = m->name[0] ? m->name : "Partner";
                (void)se64_coop_active_set_slot_name64(&loop->active, (uint16_t)ev->u.member.slot, mn);
                if (!was_occ || prev_pid != ev->u.member.player_id) {
                    char jmsg[160];
                    if (se64_cloop_is_german_(loop)) snprintf(jmsg, sizeof(jmsg), "%s ist der Welt beigetreten", mn);
                    else snprintf(jmsg, sizeof(jmsg), "%s joined the world", mn);
                    se64_cloop_enqueue_hud_notify_(loop, jmsg, "UIMenuOK");
                }
                if (!was_downed && m->downed) {
                    char dmsg[180];
                    if (se64_cloop_is_german_(loop)) {
                        snprintf(dmsg, sizeof(dmsg), "%s liegt am Boden! [A/E] in der Naehe zum Wiederbeleben", mn);
                    } else {
                        snprintf(dmsg, sizeof(dmsg), "%s is downed! Press [A/E] nearby to revive", mn);
                    }
                    se64_cloop_enqueue_hud_notify_(loop, dmsg, "UIQuestFailed");
                } else if (was_downed && !m->downed && was_occ && prev_pid == ev->u.member.player_id) {
                    char umsg[160];
                    if (se64_cloop_is_german_(loop)) snprintf(umsg, sizeof(umsg), "%s ist wieder auf den Beinen!", mn);
                    else snprintf(umsg, sizeof(umsg), "%s is back on their feet!", mn);
                    se64_cloop_enqueue_hud_notify_(loop, umsg, "MAGRestorationCast");
                }
            }
            /* Track live authority election & lease handover (AuthorityChanged -> MemberUpdate). */
            uint8_t prev_is_auth = loop->hud.is_authority;
            if (ev->u.member.role == SE64_COOP_CIPC_ROLE_AUTHORITY && ev->u.member.player_id != 0u) {
                loop->hud.authority_player_id = ev->u.member.player_id;
                loop->hud.is_authority = (loop->hud.local_player_id != 0u &&
                                          ev->u.member.player_id == loop->hud.local_player_id) ? 1u : 0u;
                if (!prev_is_auth && loop->hud.is_authority) {
                    loop->auth_quest_seeded = 0u;
                    se64_cloop_push_chat_hud_(&loop->hud, 0u, now_us, "Host",
                                              "Host-Wechsel: Du bist jetzt Welt-Host");
                }
            } else if (ev->u.member.player_id != 0u &&
                       ev->u.member.player_id == loop->hud.local_player_id) {
                loop->hud.is_authority = 0u;
            }
            /* Server confirmation that local player was revived (downed -> 0). */
            if (ev->u.member.player_id != 0u &&
                ev->u.member.player_id == loop->hud.local_player_id &&
                ev->u.member.downed == 0u &&
                loop->revive.local_downed) {
                (void)se64_coop_revive_on_revive_done64(&loop->revive, NULL, 0u,
                                                        SE64_COOP_REVIVE_DEFAULT_RESTORE_PCT);
            }
        }
        se64_cloop_recount_roster_(&loop->hud);
        break;
    }

    case SE64_COOP_CIPC_S2C_PARTY_WIPE:
        loop->hud.party_wipe_active         = 1u;
        loop->hud.party_wipe_action         = ev->u.party_wipe.action;
        loop->hud.party_wipe_checkpoint_rev = ev->u.party_wipe.checkpoint_rev;
        se64_coop_revive_on_party_wipe64(&loop->revive, NULL, 0u,
                                         ev->u.party_wipe.checkpoint_rev,
                                         ev->u.party_wipe.action);
        break;

    case SE64_COOP_CIPC_S2C_BG3_SESSION_START: {
        Se64CoopBg3ClientState64 *bg = &loop->bg3;
        Se64CoopBg3DialogueHud *bh = &loop->hud.bg3_hud;
        const char *spk_name = NULL;
        uint8_t spk_slot = se64_cloop_find_slot_for_pid_(loop,
                                                         ev->u.bg3_session_start.speaker_player_id,
                                                         &spk_name);
        uint8_t local_slot = (loop->hud.local_slot < SE64_COOP_BG3_MAX_PLAYERS)
                                 ? (uint8_t)loop->hud.local_slot : 0u;
        int is_local_speaker = (ev->u.bg3_session_start.speaker_player_id != 0u &&
                                ev->u.bg3_session_start.speaker_player_id == loop->hud.local_player_id);
        int listening = is_local_speaker ? 1 : (ev->u.bg3_session_start.auto_listen_nearby ? 1 : 0);
        if (!listening && loop->hud.local_player_id != 0u) {
            for (uint8_t i = 0u; i < ev->u.bg3_session_start.listener_count; ++i) {
                if (ev->u.bg3_session_start.listener_player_ids[i] == loop->hud.local_player_id) {
                    listening = 1;
                    break;
                }
            }
        }
        bg->session_id        = ev->u.bg3_session_start.session_id;
        bg->npc_form_id       = ev->u.bg3_session_start.npc_form_id;
        bg->npc_plugin_index  = ev->u.bg3_session_start.npc_plugin_index;
        bg->speaker_player_id = ev->u.bg3_session_start.speaker_player_id;

        bh->active                 = 1u;
        bh->session_id             = (uint32_t)ev->u.bg3_session_start.session_id;
        bh->controller_player_slot = spk_slot;
        bh->local_player_slot      = local_slot;
        bh->speaker_form_id        = ev->u.bg3_session_start.npc_form_id;
        bh->is_listening           = listening ? 1u : 0u;
        if (!is_local_speaker) {
            bh->active_topic_form_id = 0u;
            bh->active_info_form_id  = 0u;
            bh->picked_choice_index  = (uint8_t)SE64_COOP_BG3_NO_PICK;
            bh->choice_count         = 0u;
            bh->current_subtitle[0]  = '\0';
        } else if (ev->u.bg3_session_start.session_id != 0u) {
            /* Server just assigned the authoritative session_id: clear cached hashes so the
             * speaker immediately transmits current line & choices with the real session_id. */
            bg->last_choice_count     = 0u;
            bg->last_choices_hash     = 0u;
            bg->last_line_topic_id    = 0u;
            bg->last_line_info_id     = 0u;
            bg->last_line_subtitle[0] = '\0';
        }
        se64_coop_dlg_copy_cstr(bh->controller_name, sizeof(bh->controller_name),
                                (spk_name && spk_name[0]) ? spk_name : "Partner");
        if (ev->u.bg3_session_start.npc_name[0] != '\0') {
            se64_coop_dlg_copy_cstr(bh->npc_name, sizeof(bh->npc_name),
                                    ev->u.bg3_session_start.npc_name);
        } else if (is_local_speaker && bg->npc_name[0] != '\0') {
            se64_coop_dlg_copy_cstr(bh->npc_name, sizeof(bh->npc_name), bg->npc_name);
        } else {
            bh->npc_name[0] = '\0';
        }
        se64_coop_bg3_hud_update_can_vote(bh);
        break;
    }

    case SE64_COOP_CIPC_S2C_BG3_LINE: {
        Se64CoopBg3ClientState64 *bg = &loop->bg3;
        Se64CoopBg3DialogueHud *bh = &loop->hud.bg3_hud;
        if (bg->session_id == 0u || ev->u.bg3_line.session_id == bg->session_id) {
            if (bg->session_id == 0u) {
                bg->session_id        = ev->u.bg3_line.session_id;
                bg->npc_form_id       = ev->u.bg3_line.npc_form_id;
                bg->npc_plugin_index  = ev->u.bg3_line.npc_plugin_index;
                bg->speaker_player_id = ev->u.bg3_line.speaker_player_id;
            }
            bh->active               = 1u;
            bh->session_id           = (uint32_t)ev->u.bg3_line.session_id;
            bh->speaker_form_id      = ev->u.bg3_line.npc_form_id;
            bh->active_topic_form_id = ev->u.bg3_line.topic_form_id;
            bh->active_info_form_id  = ev->u.bg3_line.topic_info_form_id;
            se64_coop_dlg_copy_cstr(bh->current_subtitle, sizeof(bh->current_subtitle),
                                    ev->u.bg3_line.subtitle_text);

            int is_remote_speaker = (ev->u.bg3_line.speaker_player_id == 0u ||
                                     ev->u.bg3_line.speaker_player_id != loop->hud.local_player_id);
            if (is_remote_speaker && bh->is_listening) {
                bg->pending_play_line     = 1u;
                bg->pending_npc_form_id   = ev->u.bg3_line.npc_form_id;
                bg->pending_topic_form_id = ev->u.bg3_line.topic_form_id;
                bg->pending_info_form_id  = ev->u.bg3_line.topic_info_form_id;
                se64_cloop_copy_str_(bg->pending_subtitle, sizeof(bg->pending_subtitle),
                                     ev->u.bg3_line.subtitle_text);
            }
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_BG3_CHOICES: {
        Se64CoopBg3ClientState64 *bg = &loop->bg3;
        Se64CoopBg3DialogueHud *bh = &loop->hud.bg3_hud;
        if (bg->session_id == 0u || ev->u.bg3_choices.session_id == bg->session_id) {
            if (bg->session_id == 0u) {
                bg->session_id       = ev->u.bg3_choices.session_id;
                bg->npc_form_id      = ev->u.bg3_choices.npc_form_id;
                bg->npc_plugin_index = ev->u.bg3_choices.npc_plugin_index;
            }
            uint32_t n = ev->u.bg3_choices.choice_count;
            if (n > SE64_COOP_BG3_MAX_HUD_CHOICES) n = SE64_COOP_BG3_MAX_HUD_CHOICES;
            bh->active              = 1u;
            bh->session_id          = (uint32_t)ev->u.bg3_choices.session_id;
            bh->speaker_form_id     = ev->u.bg3_choices.npc_form_id;
            bh->choice_count        = n;
            bh->picked_choice_index = (uint8_t)SE64_COOP_BG3_NO_PICK;
            for (uint32_t i = 0u; i < n; ++i) {
                const Se64CoopBg3ChoiceWire64 *wc = &ev->u.bg3_choices.choices[i];
                bh->choices[i].topic_form_id        = wc->topic_form_id;
                bh->choices[i].info_form_id         = wc->topic_info_form_id;
                bh->choices[i].said_before          = wc->said_before ? 1u : 0u;
                bh->choices[i].vote_mask            = 0u;
                bh->choices[i].picked_by_controller = 0u;
                se64_coop_dlg_copy_cstr(bh->choices[i].prompt_text,
                                        sizeof(bh->choices[i].prompt_text),
                                        wc->prompt_text);
                bg->choice_topic_plugins[i] = wc->topic_plugin_index;
                bg->choice_info_plugins[i]  = wc->topic_info_plugin_index;
            }
            se64_coop_bg3_hud_update_can_vote(bh);
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_BG3_VOTE: {
        Se64CoopBg3DialogueHud *bh = &loop->hud.bg3_hud;
        if (bh->active && (loop->bg3.session_id == 0u || ev->u.bg3_vote.session_id == loop->bg3.session_id)) {
            uint32_t idx = 0u;
            if (se64_cloop_bg3_find_choice_(bh, ev->u.bg3_vote.topic_form_id,
                                            ev->u.bg3_vote.topic_info_form_id, &idx)) {
                uint8_t vslot = se64_cloop_find_slot_for_pid_(loop, ev->u.bg3_vote.voter_player_id, NULL);
                (void)se64_coop_bg3_hud_set_vote(bh, vslot, idx);
            }
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_BG3_CHOICE_PICKED: {
        Se64CoopBg3DialogueHud *bh = &loop->hud.bg3_hud;
        if (bh->active &&
            (loop->bg3.session_id == 0u || ev->u.bg3_choice_picked.session_id == loop->bg3.session_id)) {
            uint32_t idx = 0u;
            if (se64_cloop_bg3_find_choice_(bh, ev->u.bg3_choice_picked.topic_form_id,
                                            ev->u.bg3_choice_picked.topic_info_form_id, &idx)) {
                (void)se64_coop_bg3_hud_set_picked(bh, idx);
            }
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_BG3_SESSION_END: {
        Se64CoopBg3ClientState64 *bg = &loop->bg3;
        Se64CoopBg3DialogueHud *bh = &loop->hud.bg3_hud;
        if (bg->session_id == 0u || ev->u.bg3_session_end.session_id == bg->session_id) {
            bh->active              = 0u;
            bh->session_id          = 0u;
            bh->choice_count        = 0u;
            bh->picked_choice_index = (uint8_t)SE64_COOP_BG3_NO_PICK;
            bh->current_subtitle[0] = '\0';
            se64_coop_bg3_hud_update_can_vote(bh);
            bg->pending_play_line      = 0u;
            bg->speaker_session_active = 0u;
            bg->session_id             = 0u;
            bg->speaker_player_id      = 0u;
            if (bg->subtitle_active || bg->last_sub_npc_va != 0u || bg->ini_saved) {
                bg->pending_hide_subtitle = 1u;
            }
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_BG3_LISTEN_TOGGLE: {
        Se64CoopBg3ClientState64 *bg = &loop->bg3;
        Se64CoopBg3DialogueHud *bh = &loop->hud.bg3_hud;
        if (ev->u.bg3_listen_toggle.player_id == loop->hud.local_player_id) {
            (void)se64_coop_bg3_hud_set_listening(bh, ev->u.bg3_listen_toggle.listening ? 1 : 0);
            if (!ev->u.bg3_listen_toggle.listening) {
                bg->pending_play_line = 0u;
                if (bg->subtitle_active || bg->last_sub_npc_va != 0u || bg->ini_saved) {
                    bg->pending_hide_subtitle = 1u;
                }
            }
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_EQUIPMENT: {
        uint16_t slot = 0u;
        if (se64_cloop_resolve_remote_slot_(loop, ev->u.equipment.player_id, &slot)) {
            Se64CoopEquipmentSnapshot64 eq;
            memset(&eq, 0, sizeof(eq));
            eq.right_form_id = ev->u.equipment.right_fid;
            eq.left_form_id  = ev->u.equipment.left_fid;
            eq.ammo_form_id  = ev->u.equipment.ammo_fid;
            eq.shout_form_id = ev->u.equipment.shout_fid;
            eq.revision      = ev->u.equipment.revision;
            uint32_t ac = ev->u.equipment.armor_count;
            if (ac > SE64_COOP_MAX_EQUIP_ARMOR) ac = SE64_COOP_MAX_EQUIP_ARMOR;
            eq.armor_count = ac;
            for (uint32_t i = 0u; i < ac; ++i) {
                eq.armor_form_ids[i] = ev->u.equipment.armor_fids[i];
            }
            se64_coop_active_set_slot_equipment64(&loop->active, slot, &eq);
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_APPEARANCE: {
        uint16_t slot = 0u;
        if (se64_cloop_resolve_remote_slot_(loop, ev->u.appearance.player_id, &slot)) {
            Se64CoopAppearanceSnapshot64 app;
            memset(&app, 0, sizeof(app));
            app.race_form_id = ev->u.appearance.race_fid ? ev->u.appearance.race_fid : SE64_COOP_RACE_NORD;
            app.is_female    = ev->u.appearance.female ? 1u : 0u;
            app.weight       = ev->u.appearance.weight;
            app.height       = ev->u.appearance.height;
            uint32_t hcol    = ev->u.appearance.hair_color;
            app.hair_rgb[0]  = (uint8_t)((hcol >> 16) & 0xffu);
            app.hair_rgb[1]  = (uint8_t)((hcol >> 8) & 0xffu);
            app.hair_rgb[2]  = (uint8_t)(hcol & 0xffu);
            uint32_t scol    = ev->u.appearance.skin_color;
            app.skin_rgb[0]  = (uint8_t)((scol >> 16) & 0xffu);
            app.skin_rgb[1]  = (uint8_t)((scol >> 8) & 0xffu);
            app.skin_rgb[2]  = (uint8_t)(scol & 0xffu);
            uint8_t nhp = ev->u.appearance.head_part_count <= SE64_COOP_MAX_HEAD_PARTS
                              ? ev->u.appearance.head_part_count : (uint8_t)SE64_COOP_MAX_HEAD_PARTS;
            for (uint8_t i = 0u; i < nhp; ++i) {
                if (ev->u.appearance.head_part_fids[i] != 0u) {
                    app.head_part_fids[app.num_head_parts++] = ev->u.appearance.head_part_fids[i];
                }
            }
            if (ev->u.appearance.hair_fid != 0u && app.num_head_parts < SE64_COOP_MAX_HEAD_PARTS) {
                int have = 0;
                for (uint8_t i = 0u; i < app.num_head_parts; ++i) {
                    if (app.head_part_fids[i] == ev->u.appearance.hair_fid) { have = 1; break; }
                }
                if (!have) app.head_part_fids[app.num_head_parts++] = ev->u.appearance.hair_fid;
            }
            if (ev->u.appearance.eyes_fid != 0u && app.num_head_parts < SE64_COOP_MAX_HEAD_PARTS) {
                int have = 0;
                for (uint8_t i = 0u; i < app.num_head_parts; ++i) {
                    if (app.head_part_fids[i] == ev->u.appearance.eyes_fid) { have = 1; break; }
                }
                if (!have) app.head_part_fids[app.num_head_parts++] = ev->u.appearance.eyes_fid;
            }
            uint8_t ntc = ev->u.appearance.tint_count <= SE64_COOP_MAX_TINT_LAYERS
                              ? ev->u.appearance.tint_count : (uint8_t)SE64_COOP_MAX_TINT_LAYERS;
            app.tint_count = ntc;
            for (uint8_t i = 0u; i < ntc; ++i) {
                app.tints[i].rgba = ev->u.appearance.tint_rgba[i];
                app.tints[i].alpha = (float)((ev->u.appearance.tint_rgba[i] >> 24) & 0xffu) / 255.0f;
                app.tints[i].index = i;
            }
            se64_coop_pvis_unpack_face_morphs64(
                ev->u.appearance.facegen_morphs, ev->u.appearance.morph_len, &app
            );
            se64_cloop_copy_str_(app.full_name, sizeof(app.full_name), ev->u.appearance.name);
            se64_coop_active_set_slot_appearance_full64(&loop->active, slot, &app);
            if (slot < SE64_COOP_MAX_REMOTE_PLAYERS && ev->u.appearance.name[0] != '\0' &&
                loop->hud.roster[slot].occupied && loop->hud.roster[slot].name[0] == '\0') {
                se64_cloop_copy_str_(loop->hud.roster[slot].name,
                                     sizeof(loop->hud.roster[slot].name),
                                     ev->u.appearance.name);
            }
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_ANIM_EVENT: {
        uint16_t slot = 0u;
        if (se64_cloop_resolve_remote_slot_(loop, ev->u.anim_event.player_id, &slot)) {
            se64_coop_active_trigger_anim_event64(
                &loop->active, slot,
                ev->u.anim_event.event_id,
                ev->u.anim_event.flags,
                ev->u.anim_event.form_id
            );
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_SPELL_CAST: {
        uint16_t slot = 0u;
        if (se64_cloop_resolve_remote_slot_(loop, ev->u.spell_cast.caster_id, &slot)) {
            se64_coop_active_trigger_spell_cast64(
                &loop->active, slot,
                ev->u.spell_cast.spell_fid,
                ev->u.spell_cast.hand,
                ev->u.spell_cast.phase,
                ev->u.spell_cast.target_id
            );
        }
        break;
    }

    case SE64_COOP_CIPC_S2C_HIT_REQUEST:
        if (ev->u.hit_request.target_net_id != 0u && loop->hit_req_count < 16u) {
            loop->hit_req_ring[loop->hit_req_tail].attacker_player_id = ev->u.hit_request.attacker_player_id;
            loop->hit_req_ring[loop->hit_req_tail].target_net_id      = ev->u.hit_request.target_net_id;
            loop->hit_req_ring[loop->hit_req_tail].weapon_fid         = ev->u.hit_request.weapon_fid;
            loop->hit_req_ring[loop->hit_req_tail].damage             = ev->u.hit_request.damage;
            loop->hit_req_ring[loop->hit_req_tail].flags              = ev->u.hit_request.flags;
            loop->hit_req_ring[loop->hit_req_tail].tick               = ev->u.hit_request.tick;
            loop->hit_req_tail = (loop->hit_req_tail + 1u) % 16u;
            ++loop->hit_req_count;
        }
        break;

    case SE64_COOP_CIPC_S2C_HEALTH_UPDATE:
        if (ev->u.health_update.target_net_id != 0u && loop->health_upd_count < 32u) {
            loop->health_upd_ring[loop->health_upd_tail].target_net_id = ev->u.health_update.target_net_id;
            loop->health_upd_ring[loop->health_upd_tail].health        = ev->u.health_update.health;
            loop->health_upd_ring[loop->health_upd_tail].health_max    = ev->u.health_update.health_max;
            loop->health_upd_ring[loop->health_upd_tail].tick          = ev->u.health_update.tick;
            loop->health_upd_tail = (loop->health_upd_tail + 1u) % 32u;
            ++loop->health_upd_count;
        }
        break;

    case SE64_COOP_CIPC_S2C_DEATH:
        if (ev->u.death.target_net_id != 0u && loop->death_count < 16u) {
            loop->death_ring[loop->death_tail].target_net_id = ev->u.death.target_net_id;
            loop->death_ring[loop->death_tail].killer_id     = ev->u.death.killer_id;
            loop->death_ring[loop->death_tail].tick          = ev->u.death.tick;
            loop->death_tail = (loop->death_tail + 1u) % 16u;
            ++loop->death_count;
        }
        break;

    case SE64_COOP_CIPC_S2C_REF_STATE:
        if (ev->u.ref_state.ref_form_id != 0u && loop->ref_state_count < 32u) {
            loop->ref_state_ring[loop->ref_state_tail].ref_form_id      = ev->u.ref_state.ref_form_id;
            loop->ref_state_ring[loop->ref_state_tail].ref_plugin_index = ev->u.ref_state.ref_plugin_index;
            loop->ref_state_ring[loop->ref_state_tail].enabled          = ev->u.ref_state.enabled;
            loop->ref_state_ring[loop->ref_state_tail].deleted          = ev->u.ref_state.deleted;
            loop->ref_state_ring[loop->ref_state_tail].lock_level       = ev->u.ref_state.lock_level;
            loop->ref_state_ring[loop->ref_state_tail].open_state       = ev->u.ref_state.open_state;
            memcpy(loop->ref_state_ring[loop->ref_state_tail].pos, ev->u.ref_state.pos, sizeof(float) * 3u);
            loop->ref_state_tail = (loop->ref_state_tail + 1u) % 32u;
            ++loop->ref_state_count;
        }
        break;

    case SE64_COOP_CIPC_S2C_ACTIVATE_REQUEST:
        if (ev->u.activate_request.ref_form_id != 0u && loop->act_req_count < 16u) {
            loop->act_req_ring[loop->act_req_tail].requester_player_id = ev->u.activate_request.requester_player_id;
            loop->act_req_ring[loop->act_req_tail].ref_form_id         = ev->u.activate_request.ref_form_id;
            loop->act_req_ring[loop->act_req_tail].ref_plugin_index    = ev->u.activate_request.ref_plugin_index;
            loop->act_req_ring[loop->act_req_tail].kind                = ev->u.activate_request.kind;
            loop->act_req_tail = (loop->act_req_tail + 1u) % 16u;
            ++loop->act_req_count;
        }
        break;

    case SE64_COOP_CIPC_S2C_PICKUP_REQUEST:
        if (ev->u.pickup_request.ref_form_id != 0u && loop->pickup_req_count < 16u) {
            loop->pickup_req_ring[loop->pickup_req_tail].requester_player_id = ev->u.pickup_request.requester_player_id;
            loop->pickup_req_ring[loop->pickup_req_tail].ref_form_id         = ev->u.pickup_request.ref_form_id;
            loop->pickup_req_ring[loop->pickup_req_tail].ref_plugin_index    = ev->u.pickup_request.ref_plugin_index;
            loop->pickup_req_tail = (loop->pickup_req_tail + 1u) % 16u;
            ++loop->pickup_req_count;
        }
        break;

    case SE64_COOP_CIPC_S2C_CONTAINER_DELTA:
        if (ev->u.container_delta.container_form_id != 0u &&
            ev->u.container_delta.item_count > 0u &&
            ev->u.container_delta.item_count <= SE64_COOP_CIPC_MAX_CONT_DELTAS &&
            loop->cont_delta_count < 16u) {
            uint32_t ti = loop->cont_delta_tail;
            loop->cont_delta_ring[ti].container_form_id      = ev->u.container_delta.container_form_id;
            loop->cont_delta_ring[ti].container_plugin_index = ev->u.container_delta.container_plugin_index;
            loop->cont_delta_ring[ti].by_player              = ev->u.container_delta.by_player;
            loop->cont_delta_ring[ti].item_count             = ev->u.container_delta.item_count;
            memcpy(loop->cont_delta_ring[ti].items, ev->u.container_delta.items,
                   (size_t)ev->u.container_delta.item_count * sizeof(Se64CoopContainerItemDelta64));
            loop->cont_delta_tail = (ti + 1u) % 16u;
            ++loop->cont_delta_count;
            ++loop->cont_deltas_rx;
        }
        break;

    case SE64_COOP_CIPC_S2C_JOIN_GROUP_OFFER:
        if (ev->u.join_group_offer.target_cell_form_id != 0u) {
            loop->join_offer.pending         = 1u;
            loop->join_offer.lead_player_id  = ev->u.join_group_offer.lead_player_id;
            loop->join_offer.target_cell_fid = ev->u.join_group_offer.target_cell_form_id;
            memcpy(loop->join_offer.target_pos, ev->u.join_group_offer.target_pos, sizeof(float) * 3u);
            loop->join_offer.door_ref_fid    = ev->u.join_group_offer.door_ref_form_id;
            ++loop->join_offers_rx;
            const char *lname = NULL;
            (void)se64_cloop_find_slot_for_pid_(loop, ev->u.join_group_offer.lead_player_id, &lname);
            char msg[SE64_COOP_HUD_CHAT_TEXT_CAP];
            snprintf(msg, sizeof(msg), "%s wechselt Bereich (Zelle 0x%x)",
                     (lname && lname[0]) ? lname : "Gruppe",
                     ev->u.join_group_offer.target_cell_form_id);
            se64_cloop_push_chat_hud_(&loop->hud, ev->u.join_group_offer.lead_player_id,
                                      now_us, "Gruppe", msg);
        }
        break;

    case SE64_COOP_CIPC_S2C_CONTAINER_LEASE:
        if (!ev->u.container_lease.granted && ev->u.container_lease.holder_player_id != 0u &&
            ev->u.container_lease.holder_player_id != loop->hud.local_player_id) {
            const char *hname = NULL;
            (void)se64_cloop_find_slot_for_pid_(loop, ev->u.container_lease.holder_player_id, &hname);
            char msg[SE64_COOP_HUD_CHAT_TEXT_CAP];
            snprintf(msg, sizeof(msg), "Truhe wird gerade von %s geoeffnet",
                     (hname && hname[0]) ? hname : "Partner");
            se64_cloop_push_chat_hud_(&loop->hud, ev->u.container_lease.holder_player_id,
                                      now_us, "Beute", msg);
        }
        break;

    case SE64_COOP_CIPC_S2C_SNAPSHOT_STATUS: {
        ++loop->snapshot_status_rx;
        if (ev->u.snapshot_status.rev > loop->snapshot_rev) {
            loop->snapshot_rev = ev->u.snapshot_status.rev;
        }
        loop->snapshot_covers_seq = ev->u.snapshot_status.covers_delta_seq;
        if (ev->u.snapshot_status.path[0] != '\0') {
            se64_cloop_copy_str_(loop->snapshot_path, sizeof(loop->snapshot_path),
                                 ev->u.snapshot_status.path);
        }
        char msg[SE64_COOP_HUD_CHAT_TEXT_CAP];
        if ((ev->u.snapshot_status.flags & 2u) != 0u) {
            loop->snapshot_load_required = 1u;
            snprintf(msg, sizeof(msg), "Neuer Welt-Checkpoint Rev %llu bereit",
                     (unsigned long long)ev->u.snapshot_status.rev);
            se64_cloop_push_chat_hud_(&loop->hud, 0u, now_us, "Welt", msg);
        } else if ((ev->u.snapshot_status.flags & 1u) != 0u) {
            snprintf(msg, sizeof(msg), "Checkpoint Rev %llu gespeichert",
                     (unsigned long long)ev->u.snapshot_status.rev);
            se64_cloop_push_chat_hud_(&loop->hud, 0u, now_us, "Welt", msg);
        }
        break;
    }

    default:
        return;
    }
    /* Mark HUD SHM dirty immediately on non-high-frequency HUD/BG3/chat/roster changes. */
    if (ev->kind != SE64_COOP_CIPC_S2C_REMOTE_PLAYER_STATE &&
        ev->kind != SE64_COOP_CIPC_S2C_NPC_STATE_BATCH) {
        loop->shm_dirty = 1u;
    }
}

static inline void se64_cloop_send_hello_if_needed_(Se64CoopClientLoop64 *loop) {
    if (!se64_coop_cipc_is_connected64(&loop->ipc)) return;
    if (loop->ipc.stats.reconnects != loop->last_reconnects) {
        loop->last_reconnects = loop->ipc.stats.reconnects;
        loop->hello_sent      = 0u;
        loop->hud.welcomed    = 0u;
        loop->has_local_eq    = 0u;
        loop->local_app_sent  = 0u;
        loop->last_eq_poll_ns = 0u;
        loop->last_app_poll_ns = 0u;
    }
    if (loop->hello_sent) return;

    Se64CoopClientHello64 hello;
    memset(&hello, 0, sizeof(hello));
    hello.can_be_authority = loop->cfg.can_be_authority;
    hello.device_score     = loop->device_score;
    memcpy(hello.compat_hash, loop->compat_hash, 32u);
    if (loop->cfg.has_invite) {
        /* Reconstruct canonical URI string for sidecar. */
        size_t pos = 0u;
        const char *scheme = SE64_COOP_URI_SCHEME;
        size_t slen = strlen(scheme);
        if (pos + slen < sizeof(hello.invite_uri)) {
            memcpy(hello.invite_uri + pos, scheme, slen);
            pos += slen;
        }
        if (loop->cfg.invite.is_ipv6 && pos + 1u < sizeof(hello.invite_uri)) {
            hello.invite_uri[pos++] = '[';
        }
        size_t hlen = strlen(loop->cfg.invite.host);
        if (pos + hlen < sizeof(hello.invite_uri)) {
            memcpy(hello.invite_uri + pos, loop->cfg.invite.host, hlen);
            pos += hlen;
        }
        if (loop->cfg.invite.is_ipv6 && pos + 1u < sizeof(hello.invite_uri)) {
            hello.invite_uri[pos++] = ']';
        }
        /* Format :port/<token>?fp=<hex>&w=<world> without needing stdio in loop header. */
        char pbuf[8];
        uint32_t pv = loop->cfg.invite.port;
        size_t pn = 0u;
        char rev[8];
        do { rev[pn++] = (char)('0' + (pv % 10u)); pv /= 10u; } while (pv > 0u);
        pbuf[0] = ':';
        for (size_t i = 0u; i < pn; ++i) pbuf[1u + i] = rev[pn - 1u - i];
        pbuf[1u + pn] = '/';
        size_t plen = 2u + pn;
        if (pos + plen < sizeof(hello.invite_uri)) {
            memcpy(hello.invite_uri + pos, pbuf, plen);
            pos += plen;
        }
        size_t tlen = strlen(loop->cfg.invite.invite_token);
        if (pos + tlen < sizeof(hello.invite_uri)) {
            memcpy(hello.invite_uri + pos, loop->cfg.invite.invite_token, tlen);
            pos += tlen;
        }
        const char *fp_pre = "?fp=";
        if (pos + 4u + 64u < sizeof(hello.invite_uri)) {
            memcpy(hello.invite_uri + pos, fp_pre, 4u);
            pos += 4u;
            memcpy(hello.invite_uri + pos, loop->cfg.invite.fp_hex, 64u);
            pos += 64u;
        }
        size_t wlen = strlen(loop->cfg.invite.world);
        if (wlen > 0u && pos + 3u + wlen < sizeof(hello.invite_uri)) {
            memcpy(hello.invite_uri + pos, "&w=", 3u);
            pos += 3u;
            memcpy(hello.invite_uri + pos, loop->cfg.invite.world, wlen);
            pos += wlen;
        }
        hello.invite_uri[pos] = '\0';
    }
    se64_cloop_copy_str_(hello.world_name, sizeof(hello.world_name), loop->cfg.world_name);
    se64_cloop_copy_str_(hello.display_name, sizeof(hello.display_name), loop->cfg.display_name);
    se64_cloop_copy_str_(hello.platform, sizeof(hello.platform), loop->platform);
    se64_cloop_copy_str_(hello.build_id, sizeof(hello.build_id), loop->build_id);

    if (se64_coop_cipc_send_hello64(&loop->ipc, &hello) == SE64_COOP_CIPC_OK) {
        loop->hello_sent = 1u;
    }
}

static inline void se64_cloop_init_common_(Se64CoopClientLoop64 *loop,
                                           const Se64CoopConfig64 *cfg) {
    memset(loop, 0, sizeof(*loop));
    loop->ipc.fd = -1;
    loop->ipc.state = SE64_COOP_CIPC_DISABLED;
    loop->hud_shm_fd = -1;
    loop->cmd_shm_fd = -1;
    se64_coop_voice_lip_init64(&loop->voice_lip);
    loop->cfg = *cfg;
    loop->enabled = cfg->enabled;
    loop->device_score = 1000u;
    se64_cloop_copy_str_(loop->platform, sizeof(loop->platform), SE64_COOP_DEFAULT_PLATFORM);
    se64_cloop_copy_str_(loop->build_id, sizeof(loop->build_id), SE64_COOP_CLIENT_BUILD_ID);

    Se64CoopInterpConfig64 icfg;
    memset(&icfg, 0, sizeof(icfg));
    icfg.interp_delay_us    = cfg->interp_delay_us ? (uint64_t)cfg->interp_delay_us
                                                   : SE64_COOP_INTERP_DEFAULT_DELAY_US;
    icfg.max_extrap_us      = SE64_COOP_INTERP_DEFAULT_EXTRAP_US;
    icfg.snap_dist_units    = cfg->snap_units > 0.0f ? cfg->snap_units : SE64_COOP_INTERP_DEFAULT_SNAP_U;
    icfg.lod_graph_var_dist = cfg->lod_dist_units > 0.0f ? cfg->lod_dist_units : SE64_COOP_INTERP_DEFAULT_LOD_U;
    icfg.max_coord_abs      = SE64_COOP_INTERP_MAX_COORD;
    se64_coop_interp_init64(&loop->interp, &icfg);
    se64_coop_active_init64(&loop->active, cfg->active_actors ? 1 : 0);
    se64_coop_revive_init64(&loop->revive, cfg->active_actors ? 1 : 0);
    se64_coop_bg3_hud_reset(&loop->hud.bg3_hud, 0u);

    loop->hud.enabled               = cfg->enabled;
    loop->hud.hud_visible           = cfg->hud_enabled;
    loop->hud.active_actors_enabled = cfg->active_actors;
    loop->hud.current_send_hz       = (uint8_t)SE64_COOP_ADAPT_IDLE_HZ;
    se64_cloop_copy_str_(loop->hud.world_name, sizeof(loop->hud.world_name), cfg->world_name);

    if (cfg->enabled) {
        const char *trig = getenv(SE64_COOP_ENV_BG3_TEST_TRIGGER);
        if (trig && trig[0] != '\0') {
            se64_cloop_copy_str_(loop->bg3.test_trigger_path,
                                 sizeof(loop->bg3.test_trigger_path), trig);
        }
    }
}

/* ------------------------------------------------------------------------- SHM HUD/CMD bridge */

static inline void se64_cloop_shm_join_dir_(char *dst, size_t cap,
                                            const char *dir_or_file,
                                            int strip_basename,
                                            const char *leaf) {
    if (!dst || cap == 0u) return;
    dst[0] = '\0';
    if (!leaf) return;
    size_t dlen = 0u;
    const char *dir = ".";
    if (dir_or_file && dir_or_file[0] != '\0') {
        if (strip_basename) {
            const char *slash = strrchr(dir_or_file, '/');
            if (slash) {
                dir  = dir_or_file;
                dlen = (slash == dir_or_file) ? 1u : (size_t)(slash - dir_or_file);
            } else {
                dir  = ".";
                dlen = 1u;
            }
        } else {
            dir  = dir_or_file;
            dlen = strlen(dir);
            while (dlen > 1u && dir[dlen - 1u] == '/') --dlen;
        }
    } else {
        dlen = 1u;
    }
    size_t llen = strlen(leaf);
    size_t need_slash = (dlen == 1u && dir[0] == '/') ? 0u : 1u;
    if (dlen + need_slash + llen + 1u > cap) return;
    memcpy(dst, dir, dlen);
    size_t pos = dlen;
    if (need_slash) dst[pos++] = '/';
    memcpy(dst + pos, leaf, llen);
    dst[pos + llen] = '\0';
}

static inline void *se64_cloop_shm_map_file_(const char *path, size_t size, int *fd_out) {
    if (fd_out) *fd_out = -1;
    if (!path || path[0] == '\0' || size == 0u) return NULL;
    int flags = O_RDWR | O_CREAT;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int fd = open(path, flags, 0600);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)size) {
        if (ftruncate(fd, (off_t)size) != 0) {
            close(fd);
            return NULL;
        }
    }
    void *mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        close(fd);
        return NULL;
    }
    if (fd_out) *fd_out = fd;
    return mem;
}

static inline int se64_cloop_find_remote_telemetry_(const Se64CoopClientLoop64 *loop,
                                                    uint32_t player_id,
                                                    uint8_t slot,
                                                    uint16_t *hp_out,
                                                    uint32_t *cell_out,
                                                    uint8_t *flags_out,
                                                    float pos_out[3]) {
    if (!loop) return 0;
    for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        const Se64CoopInterpPose64 *rp = &loop->remote_poses[i];
        if (!rp->valid) continue;
        if ((player_id != 0u && rp->entity_id == player_id) ||
            (player_id == 0u && rp->slot == slot)) {
            if (hp_out)    *hp_out    = rp->health_pct;
            if (cell_out)  *cell_out  = rp->cell_form_id;
            if (flags_out) *flags_out = rp->flags;
            if (pos_out)   memcpy(pos_out, rp->pos, 3u * sizeof(float));
            return 1;
        }
    }
    for (uint32_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        const Se64CoopInterpTrack64 *tr = &loop->interp.players[i];
        if (!tr->occupied || tr->count == 0u) continue;
        if ((player_id != 0u && tr->entity_id == player_id) ||
            (player_id == 0u && tr->slot == slot)) {
            const Se64CoopEntitySample64 *s = &tr->ring[tr->head];
            if (hp_out)    *hp_out    = s->health_pct;
            if (cell_out)  *cell_out  = s->cell_form_id;
            if (flags_out) *flags_out = s->flags;
            if (pos_out)   memcpy(pos_out, s->pos, 3u * sizeof(float));
            return 1;
        }
    }
    return 0;
}

static inline void se64_cloop_fill_member_telemetry_(const Se64CoopClientLoop64 *loop,
                                                     Se64CoopHudMember *dm,
                                                     int is_local,
                                                     int is_bg3_speaker) {
    if (!loop || !dm) return;
    dm->health_pct     = (uint8_t)SE64_COOP_HUD_HP_UNKNOWN;
    dm->status_flags   = 0u;
    dm->bearing_octant = 0u;
    dm->distance_m     = (uint16_t)SE64_COOP_HUD_DIST_UNKNOWN;

    if (is_local) {
        if (loop->has_local_pose) {
            uint32_t hp100 = dm->downed ? 0u : (((uint32_t)loop->last_health_pct + 50u) / 100u);
            if (hp100 > 100u) hp100 = 100u;
            dm->health_pct    = (uint8_t)hp100;
            dm->status_flags |= SE64_COOP_MFLAG_HAS_TELEMETRY | SE64_COOP_MFLAG_SAME_CELL;
            if (loop->last_wh_pose.is_interior) {
                dm->status_flags |= SE64_COOP_MFLAG_IN_INTERIOR;
            }
            if ((loop->last_wh_pose.decoded_flags & SE64_WH_AFLAG_WEAPON_DRAWN) != 0u) {
                dm->status_flags |= SE64_COOP_MFLAG_WEAPON_DRAWN;
            }
            if ((loop->last_wh_pose.decoded_flags & SE64_WH_AFLAG_SNEAKING) != 0u) {
                dm->status_flags |= SE64_COOP_MFLAG_SNEAKING;
            }
            dm->distance_m = 0u;
        } else if (dm->downed) {
            dm->health_pct    = 0u;
            dm->status_flags |= SE64_COOP_MFLAG_HAS_TELEMETRY | SE64_COOP_MFLAG_SAME_CELL;
        }
        if (loop->bg3.local_in_dialogue || is_bg3_speaker) {
            dm->status_flags |= SE64_COOP_MFLAG_IN_DIALOGUE;
        }
        return;
    }

    uint16_t r_hp = 10000u;
    uint32_t r_cell = 0u;
    uint8_t  r_flags = 0u;
    float    r_pos[3] = { 0.0f, 0.0f, 0.0f };
    if (se64_cloop_find_remote_telemetry_(loop, dm->player_id, dm->slot,
                                          &r_hp, &r_cell, &r_flags, r_pos)) {
        uint32_t hp100 = (dm->downed || (r_flags & SE64_COOP_U0_FLAG_DEAD) != 0u)
                             ? 0u : (((uint32_t)r_hp + 50u) / 100u);
        if (hp100 > 100u) hp100 = 100u;
        dm->health_pct    = (uint8_t)hp100;
        dm->status_flags |= SE64_COOP_MFLAG_HAS_TELEMETRY;
        if ((r_flags & SE64_COOP_U0_FLAG_IN_INTERIOR) != 0u) {
            dm->status_flags |= SE64_COOP_MFLAG_IN_INTERIOR;
        }
        if ((r_flags & SE64_COOP_U0_FLAG_WEAPON_DRAWN) != 0u) {
            dm->status_flags |= SE64_COOP_MFLAG_WEAPON_DRAWN;
        }
        if ((r_flags & SE64_COOP_U0_FLAG_SNEAKING) != 0u) {
            dm->status_flags |= SE64_COOP_MFLAG_SNEAKING;
        }
        if ((r_flags & SE64_COOP_U0_FLAG_IN_DIALOGUE) != 0u) {
            dm->status_flags |= SE64_COOP_MFLAG_IN_DIALOGUE;
        }
        if (loop->has_local_pose && r_cell != 0u && r_cell == loop->last_cell_form_id) {
            dm->status_flags |= SE64_COOP_MFLAG_SAME_CELL | SE64_COOP_MFLAG_HAS_DISTANCE;
            float dist_u = sqrtf(se64_coop_dist3_sq64(loop->last_pos, r_pos));
            if (isfinite(dist_u) && dist_u >= 0.0f) {
                uint32_t dist_m = (uint32_t)((dist_u / 70.0f) + 0.5f);
                dm->distance_m = (dist_m > 65534u) ? (uint16_t)65534u : (uint16_t)dist_m;
            }
            float dx = r_pos[0] - loop->last_pos[0];
            float dy = r_pos[1] - loop->last_pos[1];
            if (isfinite(dx) && isfinite(dy) && (dx * dx + dy * dy) > 1.0f && isfinite(loop->last_wh_pose.angle[2])) {
                /* Skyrim yaw: 0=+Y (North), +pi/2=+X (East), clockwise. rel=0 -> straight ahead (1=up). */
                float rel = atan2f(dx, dy) - loop->last_wh_pose.angle[2];
                const float two_pi = 6.2831853071795864769f;
                while (rel < 0.0f)     rel += two_pi;
                while (rel >= two_pi)  rel -= two_pi;
                unsigned oct = (unsigned)((rel * (8.0f / two_pi)) + 0.5f) & 7u;
                dm->bearing_octant = (uint8_t)(oct + 1u); /* 1..8 */
            }
        }
    } else if (dm->downed) {
        dm->health_pct    = 0u;
        dm->status_flags |= SE64_COOP_MFLAG_HAS_TELEMETRY;
    }
    if (is_bg3_speaker) {
        dm->status_flags |= SE64_COOP_MFLAG_IN_DIALOGUE;
    }
}

static inline void se64_cloop_shm_publish_(Se64CoopClientLoop64 *loop, uint64_t now_ns) {
    if (!loop || !loop->hud_shm) return;
    Se64CoopHudPayload p;
    se64_coop_hud_payload_reset(&p);

    if (!loop->enabled) {
        p.conn_state = (uint32_t)SE64_COOP_CONN_DISABLED;
    } else if (loop->pin_failed) {
        p.conn_state = (uint32_t)SE64_COOP_CONN_ERROR;
        se64_coop_shm_copy_utf8(p.error_text, sizeof(p.error_text), "PE pin verification failed");
    } else if (loop->hud.connected && loop->hud.welcomed) {
        p.conn_state = (uint32_t)SE64_COOP_CONN_CONNECTED;
    } else {
        p.conn_state = (uint32_t)SE64_COOP_CONN_CONNECTING;
    }

    p.local_player_id = loop->hud.local_player_id;
    p.authority_id    = loop->hud.authority_player_id;
    p.local_slot      = (loop->hud.welcomed && loop->hud.local_slot < SE64_COOP_HUD_MAX_MEMBERS)
                            ? (uint8_t)loop->hud.local_slot
                            : (uint8_t)SE64_COOP_HUD_SLOT_NONE;
    se64_coop_shm_copy_utf8(p.world_name, sizeof(p.world_name), loop->hud.world_name);

    const Se64CoopBg3DialogueHud *bh = &loop->hud.bg3_hud;
    int local_is_dlg_speaker = (bh->active &&
                                (loop->bg3.speaker_session_active ||
                                 (loop->bg3.speaker_player_id != 0u &&
                                  loop->bg3.speaker_player_id == loop->hud.local_player_id) ||
                                 (loop->bg3.speaker_player_id == 0u &&
                                  bh->controller_player_slot == bh->local_player_slot))) ? 1 : 0;

    uint8_t online_cnt = 0u;
    for (uint32_t i = 0u; i < SE64_COOP_HUD_MAX_MEMBERS && i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        const Se64CoopHudMember64 *rm = &loop->hud.roster[i];
        if (!rm->occupied) continue;
        Se64CoopHudMember *dm = &p.members[i];
        dm->player_id = rm->player_id;
        dm->rtt_ms    = (rm->rtt_ms > UINT16_MAX) ? (uint16_t)UINT16_MAX : (uint16_t)rm->rtt_ms;
        dm->slot      = (uint8_t)i;
        dm->downed    = rm->downed ? 1u : 0u;
        dm->online    = 1u;
        if (rm->player_id == UINT32_C(1000000)) {
            dm->role = (uint8_t)SE64_COOP_ROLE_WORLDHOST;
        } else if (rm->role == (uint8_t)SE64_COOP_CIPC_ROLE_AUTHORITY ||
                   (loop->hud.authority_player_id != 0u && rm->player_id == loop->hud.authority_player_id)) {
            dm->role = (uint8_t)SE64_COOP_ROLE_AUTHORITY;
        } else {
            dm->role = (uint8_t)SE64_COOP_ROLE_CLIENT;
        }
        int is_local = (loop->hud.local_player_id != 0u && rm->player_id == loop->hud.local_player_id) ? 1 : 0;
        const char *mname = (rm->name[0] != '\0') ? rm->name
                            : (is_local ? loop->cfg.display_name : "");
        se64_coop_shm_copy_utf8(dm->name, sizeof(dm->name), mname);
        if (is_local) {
            p.rtt_ms = dm->rtt_ms;
        }
        int is_spk = (bh->active &&
                      ((loop->bg3.speaker_player_id != 0u && rm->player_id == loop->bg3.speaker_player_id) ||
                       (is_local && local_is_dlg_speaker) ||
                       (!is_local && !local_is_dlg_speaker && bh->controller_player_slot == dm->slot))) ? 1 : 0;
        se64_cloop_fill_member_telemetry_(loop, dm, is_local, is_spk);
        ++online_cnt;
    }
    if (loop->hud.welcomed && p.local_slot < SE64_COOP_HUD_MAX_MEMBERS &&
        !p.members[p.local_slot].online) {
        Se64CoopHudMember *lm = &p.members[p.local_slot];
        lm->player_id = loop->hud.local_player_id;
        lm->slot      = p.local_slot;
        lm->downed    = loop->hud.local_downed ? 1u : 0u;
        lm->role      = loop->hud.is_authority ? (uint8_t)SE64_COOP_ROLE_AUTHORITY
                                               : (uint8_t)SE64_COOP_ROLE_CLIENT;
        lm->online    = 1u;
        se64_coop_shm_copy_utf8(lm->name, sizeof(lm->name), loop->cfg.display_name);
        se64_cloop_fill_member_telemetry_(loop, lm, 1, local_is_dlg_speaker);
        ++online_cnt;
    }
    /* Fallback: surface any active interpolated remote player not yet in roster. */
    for (uint32_t k = 0u; k < SE64_COOP_MAX_REMOTE_PLAYERS; ++k) {
        const Se64CoopInterpTrack64 *tr = &loop->interp.players[k];
        if (!tr->occupied || tr->count == 0u || tr->entity_id == 0u ||
            tr->entity_id == loop->hud.local_player_id) {
            continue;
        }
        int already = 0;
        for (uint32_t j = 0u; j < SE64_COOP_HUD_MAX_MEMBERS; ++j) {
            if (p.members[j].online && p.members[j].player_id == tr->entity_id) {
                already = 1;
                break;
            }
        }
        if (already) continue;
        uint32_t target = (tr->slot < SE64_COOP_HUD_MAX_MEMBERS && !p.members[tr->slot].online)
                              ? (uint32_t)tr->slot : SE64_COOP_HUD_MAX_MEMBERS;
        if (target >= SE64_COOP_HUD_MAX_MEMBERS) {
            for (uint32_t j = 0u; j < SE64_COOP_HUD_MAX_MEMBERS; ++j) {
                if (!p.members[j].online) { target = j; break; }
            }
        }
        if (target < SE64_COOP_HUD_MAX_MEMBERS) {
            Se64CoopHudMember *dm = &p.members[target];
            dm->player_id = tr->entity_id;
            dm->slot      = (uint8_t)target;
            dm->role      = (loop->hud.authority_player_id != 0u && tr->entity_id == loop->hud.authority_player_id)
                                ? (uint8_t)SE64_COOP_ROLE_AUTHORITY : (uint8_t)SE64_COOP_ROLE_CLIENT;
            dm->online    = 1u;
            int is_spk = (bh->active && !local_is_dlg_speaker &&
                          ((loop->bg3.speaker_player_id != 0u && tr->entity_id == loop->bg3.speaker_player_id) ||
                           bh->controller_player_slot == dm->slot)) ? 1 : 0;
            se64_cloop_fill_member_telemetry_(loop, dm, 0, is_spk);
            ++online_cnt;
        }
    }
    p.online_count = online_cnt;

    p.leash_active          = loop->hud.leash_active ? 1u : 0u;
    p.leash_frozen_view     = loop->hud.frozen_view ? 1u : 0u;
    p.leash_warning_seconds = (loop->hud.leash_warning_seconds > UINT16_MAX)
                                  ? (uint16_t)UINT16_MAX
                                  : (uint16_t)loop->hud.leash_warning_seconds;

    p.local_downed = loop->hud.local_downed ? 1u : 0u;
    if (loop->hud.party_wipe_active || loop->hud.party_wipe_banner) {
        p.party_wipe_action = (loop->hud.party_wipe_action == (uint8_t)SE64_COOP_WIPE_ROLLBACK_SOLO)
                                  ? (uint8_t)SE64_COOP_WIPE_RELOAD_CHECKPOINT
                                  : (uint8_t)SE64_COOP_WIPE_RESPAWN_INN;
    }
    p.bleedout_seconds_left = (loop->hud.bleedout_remaining_s > UINT16_MAX)
                                  ? (uint16_t)UINT16_MAX
                                  : (uint16_t)loop->hud.bleedout_remaining_s;
    p.pending_grants        = loop->hud.pending_item_grants;

    p.dlg_session_id   = bh->active ? bh->session_id : 0u;
    p.dlg_active       = bh->active ? 1u : 0u;
    p.dlg_is_speaker   = local_is_dlg_speaker ? 1u : 0u;
    p.dlg_is_listening = bh->is_listening ? 1u : 0u;
    uint32_t ccnt = bh->choice_count;
    if (ccnt > SE64_COOP_HUD_MAX_CHOICES) ccnt = SE64_COOP_HUD_MAX_CHOICES;
    p.dlg_choice_count = (uint8_t)ccnt;
    p.dlg_picked_idx   = (bh->picked_choice_index < SE64_COOP_HUD_MAX_CHOICES)
                             ? (int32_t)bh->picked_choice_index
                             : SE64_COOP_HUD_NO_PICK;
    se64_coop_shm_copy_utf8(p.dlg_speaker_name, sizeof(p.dlg_speaker_name), bh->controller_name);
    se64_coop_shm_copy_utf8(p.dlg_npc_name, sizeof(p.dlg_npc_name), bh->npc_name);
    se64_coop_shm_copy_utf8(p.dlg_subtitle, sizeof(p.dlg_subtitle), bh->current_subtitle);
    for (uint32_t i = 0u; i < ccnt; ++i) {
        se64_coop_shm_copy_utf8(p.dlg_choices[i].prompt, sizeof(p.dlg_choices[i].prompt),
                                bh->choices[i].prompt_text);
        p.dlg_choices[i].said_before = bh->choices[i].said_before ? 1u : 0u;
        p.dlg_choices[i].vote_mask   = (uint8_t)(bh->choices[i].vote_mask & 0x0Fu);
    }

    p.chat_total_seq = loop->hud.chat_total_seq;
    uint32_t ch_n = loop->hud.chat_count;
    if (ch_n > SE64_COOP_HUD_CHAT_RING) ch_n = SE64_COOP_HUD_CHAT_RING;
    p.chat_count = ch_n;
    for (uint32_t i = 0u; i < ch_n; ++i) {
        p.chat_ring[i].seq       = loop->hud.chat_lines[i].seq;
        p.chat_ring[i].sender_id = loop->hud.chat_lines[i].sender_player_id;
        se64_coop_shm_copy_utf8(p.chat_ring[i].sender_name, sizeof(p.chat_ring[i].sender_name),
                                loop->hud.chat_lines[i].sender_name);
        se64_coop_shm_copy_utf8(p.chat_ring[i].text, sizeof(p.chat_ring[i].text),
                                loop->hud.chat_lines[i].text);
    }

    uint8_t  jo_active = (loop->join_offer.pending || loop->hud.leash_active) ? 1u : 0u;
    uint32_t jo_cell   = loop->join_offer.pending ? loop->join_offer.target_cell_fid
                                                  : loop->hud.group_cell_form_id;
    const char *jo_lead = NULL;
    if (loop->join_offer.pending && loop->join_offer.lead_player_id != 0u) {
        (void)se64_cloop_find_slot_for_pid_(loop, loop->join_offer.lead_player_id, &jo_lead);
    }
    if (se64_coop_hud_shm_write_ext2(loop->hud_shm, &p, now_ns / UINT64_C(1000000),
                                     jo_active, jo_cell, jo_lead ? jo_lead : "",
                                     (uint32_t)loop->snapshot_rev,
                                     loop->revive_chan_active ? loop->revive_chan_target_pid : 0u,
                                     loop->revive_chan_active ? loop->revive_chan_progress_pct : 0u)) {
        loop->last_shm_pub_ns    = now_ns;
        loop->shm_dirty          = 0u;
        ++loop->shm_hud_writes;
        loop->hud.shm_hud_writes = loop->shm_hud_writes;
    }
}

static inline void se64_cloop_shm_unmap_(Se64CoopClientLoop64 *loop) {
    if (!loop) return;
    if (loop->hud_shm) {
        loop->enabled       = 0u;
        loop->hud.enabled   = 0u;
        loop->hud.connected = 0u;
        loop->hud.bg3_hud.active = 0u;
        se64_cloop_shm_publish_(loop, loop->last_shm_pub_ns);
        munmap(loop->hud_shm, SE64_COOP_HUD_SHM_SIZE);
        loop->hud_shm = NULL;
    }
    if (loop->hud_shm_fd >= 0) {
        close(loop->hud_shm_fd);
        loop->hud_shm_fd = -1;
    }
    if (loop->cmd_shm) {
        munmap(loop->cmd_shm, SE64_COOP_CMD_SHM_SIZE);
        loop->cmd_shm = NULL;
    }
    if (loop->cmd_shm_fd >= 0) {
        close(loop->cmd_shm_fd);
        loop->cmd_shm_fd = -1;
    }
    se64_coop_voice_lip_close64(&loop->voice_lip);
}

/* Explicitly map coop-hud.shm and coop-cmd.shm for an enabled loop (no-op when disabled). */
static inline int se64_coop_client_attach_shm64(Se64CoopClientLoop64 *loop,
                                                const char *hud_path,
                                                const char *cmd_path) {
    if (!loop) return SE64_COOP_CLOOP_ERR_ARG;
    if (!loop->enabled) return SE64_COOP_CLOOP_OK;

    if (loop->hud_shm || loop->cmd_shm) {
        if (loop->hud_shm) {
            munmap(loop->hud_shm, SE64_COOP_HUD_SHM_SIZE);
            loop->hud_shm = NULL;
        }
        if (loop->hud_shm_fd >= 0) {
            close(loop->hud_shm_fd);
            loop->hud_shm_fd = -1;
        }
        if (loop->cmd_shm) {
            munmap(loop->cmd_shm, SE64_COOP_CMD_SHM_SIZE);
            loop->cmd_shm = NULL;
        }
        if (loop->cmd_shm_fd >= 0) {
            close(loop->cmd_shm_fd);
            loop->cmd_shm_fd = -1;
        }
    }

    if (hud_path && hud_path[0] != '\0') {
        se64_cloop_copy_str_(loop->hud_shm_path, sizeof(loop->hud_shm_path), hud_path);
        loop->hud_shm = (Se64CoopHudShm *)se64_cloop_shm_map_file_(
            loop->hud_shm_path, SE64_COOP_HUD_SHM_SIZE, &loop->hud_shm_fd);
        if (loop->hud_shm) {
            se64_coop_hud_shm_init(loop->hud_shm);
            loop->shm_dirty = 1u;
        }
    }

    if (cmd_path && cmd_path[0] != '\0') {
        se64_cloop_copy_str_(loop->cmd_shm_path, sizeof(loop->cmd_shm_path), cmd_path);
        loop->cmd_shm = (Se64CoopCmdShm *)se64_cloop_shm_map_file_(
            loop->cmd_shm_path, SE64_COOP_CMD_SHM_SIZE, &loop->cmd_shm_fd);
        if (loop->cmd_shm && !se64_coop_cmd_shm_header_valid(loop->cmd_shm)) {
            se64_coop_cmd_shm_init(loop->cmd_shm);
        }
    }

    return SE64_COOP_CLOOP_OK;
}

static inline void se64_cloop_shm_resolve_and_attach_(Se64CoopClientLoop64 *loop,
                                                      const char *cfg_path) {
    if (!loop || !loop->enabled) return;
    const char *env_hud = getenv(SE64_COOP_ENV_HUD_SHM);
    const char *env_cmd = getenv(SE64_COOP_ENV_CMD_SHM);
    const char *env_dir = getenv(SE64_COOP_ENV_SHM_DIR);

    char hpath[SE64_COOP_CIPC_MAX_PATH];
    char cpath[SE64_COOP_CIPC_MAX_PATH];
    hpath[0] = '\0';
    cpath[0] = '\0';

    if (env_hud && env_hud[0] != '\0') {
        se64_cloop_copy_str_(hpath, sizeof(hpath), env_hud);
        if (env_cmd && env_cmd[0] != '\0') {
            se64_cloop_copy_str_(cpath, sizeof(cpath), env_cmd);
        } else {
            se64_cloop_shm_join_dir_(cpath, sizeof(cpath), env_hud, 1, SE64_COOP_CMD_FILE_NAME);
        }
    } else if (env_dir && env_dir[0] != '\0') {
        se64_cloop_shm_join_dir_(hpath, sizeof(hpath), env_dir, 0, SE64_COOP_HUD_FILE_NAME);
        se64_cloop_shm_join_dir_(cpath, sizeof(cpath), env_dir, 0, SE64_COOP_CMD_FILE_NAME);
    } else if (cfg_path && cfg_path[0] != '\0') {
        se64_cloop_shm_join_dir_(hpath, sizeof(hpath), cfg_path, 1, SE64_COOP_HUD_FILE_NAME);
        se64_cloop_shm_join_dir_(cpath, sizeof(cpath), cfg_path, 1, SE64_COOP_CMD_FILE_NAME);
    } else if (loop->cfg.socket_path[0] != '\0') {
        se64_cloop_shm_join_dir_(hpath, sizeof(hpath), loop->cfg.socket_path, 1, SE64_COOP_HUD_FILE_NAME);
        se64_cloop_shm_join_dir_(cpath, sizeof(cpath), loop->cfg.socket_path, 1, SE64_COOP_CMD_FILE_NAME);
    }

    if (hpath[0] != '\0' || cpath[0] != '\0') {
        (void)se64_coop_client_attach_shm64(loop, hpath, cpath);
    }
    char vpath[SE64_COOP_CIPC_MAX_PATH];
    vpath[0] = '\0';
    if (hpath[0] != '\0') {
        se64_cloop_shm_join_dir_(vpath, sizeof(vpath), hpath, 1, SE64_COOP_VOICE_LIP_FILE_NAME);
    } else if (cfg_path && cfg_path[0] != '\0') {
        se64_cloop_shm_join_dir_(vpath, sizeof(vpath), cfg_path, 1, SE64_COOP_VOICE_LIP_FILE_NAME);
    }
    if (vpath[0] != '\0') {
        se64_coop_voice_lip_set_path64(&loop->voice_lip, vpath);
    }
    char ipath[SE64_COOP_CIPC_MAX_PATH];
    ipath[0] = '\0';
    if (hpath[0] != '\0') {
        se64_cloop_shm_join_dir_(ipath, sizeof(ipath), hpath, 1, SE64_COOP_INV_JSON_FILE_NAME);
    } else if (cfg_path && cfg_path[0] != '\0') {
        se64_cloop_shm_join_dir_(ipath, sizeof(ipath), cfg_path, 1, SE64_COOP_INV_JSON_FILE_NAME);
    }
    if (ipath[0] != '\0') {
        se64_cloop_copy_str_(loop->inv_json_path, sizeof(loop->inv_json_path), ipath);
    }
}

/* ------------------------------------------------------------------------- public API */

/* Opt-in initializer: loads config_path_or_null (or SE64_COOP_CONFIG) + SE64_COOP_IPC_SOCKET.
 * When both absent -> enabled = 0, 0 syscalls if config_path_or_null == NULL. */
static inline int se64_coop_client_init64(Se64CoopClientLoop64 *loop,
                                          const char *config_path_or_null) {
    if (!loop) return SE64_COOP_CLOOP_ERR_ARG;
    Se64CoopConfig64 cfg;
    int rc = se64_coop_load_optin_config64(config_path_or_null, &cfg);
    if (rc != SE64_COOP_URI_OK) {
        se64_coop_config_defaults64(&cfg);
        se64_cloop_init_common_(loop, &cfg);
        return SE64_COOP_CLOOP_ERR_CONFIG;
    }
    se64_cloop_init_common_(loop, &cfg);
    if (loop->enabled) {
        const char *env_cfg  = getenv(SE64_COOP_ENV_CONFIG);
        const char *cfg_path = (env_cfg && env_cfg[0] != '\0') ? env_cfg : config_path_or_null;
        se64_cloop_shm_resolve_and_attach_(loop, cfg_path);
    }
    return SE64_COOP_CLOOP_OK;
}

/* Pre-connected fd initializer (AF_UNIX socketpair for deterministic unit tests). */
static inline int se64_coop_client_init_fd64(Se64CoopClientLoop64 *loop,
                                             const Se64CoopConfig64 *cfg_or_null,
                                             int fd) {
    if (!loop || fd < 0) return SE64_COOP_CLOOP_ERR_ARG;
    Se64CoopConfig64 cfg;
    if (cfg_or_null) {
        cfg = *cfg_or_null;
    } else {
        se64_coop_config_defaults64(&cfg);
    }
    cfg.enabled = 1u;
    se64_cloop_init_common_(loop, &cfg);
    if (se64_coop_cipc_init_fd64(&loop->ipc, fd) != SE64_COOP_CIPC_OK) {
        loop->enabled = 0u;
        loop->hud.enabled = 0u;
        return SE64_COOP_CLOOP_ERR_IPC;
    }
    loop->ipc_initialized = 1u;
    return SE64_COOP_CLOOP_OK;
}

static inline void se64_coop_client_despawn_all_for_save64(Se64CoopClientLoop64 *loop, SeCpu *c) {
    if (!loop || !loop->active.enabled) return;
    (void)se64_coop_active_despawn_all_for_save64(&loop->active, c);
    loop->hud.puppets_active = se64_act_active_puppet_count_(&loop->active);
}

static inline void se64_coop_client_shutdown_active64(Se64CoopClientLoop64 *loop, SeCpu *c) {
    if (!loop) return;
    if (loop->bg3.subtitle_active || loop->bg3.last_sub_npc_va != 0u || loop->bg3.ini_saved) {
        if (c && c->dispatch && loop->bg3.pins_ok && loop->bg3.last_sub_npc_va != 0u) {
            (void)se64_coop_dlg_hide_subtitle(c, loop->bg3.last_sub_npc_va);
            ++loop->bg3.sub_hide_calls;
        }
        if (c && loop->bg3.ini_saved) {
            (void)se64_coop_dlg_set_subtitle_ini_flags(c, (int)loop->bg3.prev_ini_gen,
                                                       (int)loop->bg3.prev_ini_dlg, NULL, NULL);
        }
        loop->bg3.subtitle_active       = 0u;
        loop->bg3.last_sub_npc_va       = 0u;
        loop->bg3.ini_saved             = 0u;
        loop->bg3.pending_hide_subtitle = 0u;
        loop->bg3.pending_play_line     = 0u;
    }
    if (loop->revive.essential_armed) {
        (void)se64_coop_revive_restore_essential64(&loop->revive, c);
        loop->hud.essential_armed = 0u;
    }
    if (loop->active.enabled || se64_act_active_puppet_count_(&loop->active) > 0u ||
        se64_act_mirrored_npc_count_(&loop->active) > 0u || loop->active.anchor.applied) {
        se64_coop_active_shutdown64(&loop->active, c);
    }
    loop->hud.puppets_active       = 0u;
    loop->hud.mirrored_npcs_active = 0u;
}

static inline void se64_coop_client_destroy64(Se64CoopClientLoop64 *loop) {
    if (!loop) return;
    if (loop->enabled && loop->ipc_initialized && se64_coop_cipc_is_connected64(&loop->ipc)) {
        (void)se64_coop_cipc_send_leave64(&loop->ipc, 0u);
        (void)se64_coop_cipc_flush64(&loop->ipc);
    }
    if (loop->ipc_initialized) {
        se64_coop_cipc_close64(&loop->ipc);
        loop->ipc_initialized = 0u;
    }
    se64_cloop_shm_unmap_(loop);
    loop->enabled       = 0u;
    loop->hud.enabled   = 0u;
    loop->hud.connected = 0u;
}

static inline const Se64CoopHudState *se64_coop_client_hud64(const Se64CoopClientLoop64 *loop) {
    return loop ? &loop->hud : NULL;
}

static inline void se64_coop_client_copy_hud64(const Se64CoopClientLoop64 *loop,
                                               Se64CoopHudState *out) {
    if (!out) return;
    if (!loop) {
        memset(out, 0, sizeof(*out));
        return;
    }
    *out = loop->hud;
}

static inline int se64_coop_client_pop_item_grant64(Se64CoopClientLoop64 *loop,
                                                    Se64CoopItemGrant64 *out) {
    if (!loop || !out || loop->grant_count == 0u) return 0;
    *out = loop->grant_ring[loop->grant_head];
    loop->grant_head = (loop->grant_head + 1u) % SE64_COOP_PENDING_GRANTS_CAP;
    --loop->grant_count;
    loop->hud.pending_item_grants = loop->grant_count;
    return 1;
}

static inline int se64_coop_client_send_chat64(Se64CoopClientLoop64 *loop, const char *text) {
    if (!loop || !loop->enabled || !loop->ipc_initialized) return SE64_COOP_CIPC_ERR_NOT_CONNECTED;
    return se64_coop_cipc_send_chat64(&loop->ipc, text);
}

static inline int se64_coop_client_send_chat(Se64CoopClientLoop64 *loop, const char *text) {
    return se64_coop_client_send_chat64(loop, text);
}

static inline const Se64CoopBg3DialogueHud *se64_coop_client_bg3_hud64(
    const Se64CoopClientLoop64 *loop
) {
    return loop ? &loop->hud.bg3_hud : NULL;
}

static inline int se64_coop_client_send_bg3_vote(Se64CoopClientLoop64 *loop,
                                                 uint32_t choice_index) {
    if (!loop || !loop->enabled || !loop->ipc_initialized) return SE64_COOP_CIPC_ERR_NOT_CONNECTED;
    Se64CoopBg3DialogueHud *bh = &loop->hud.bg3_hud;
    if (!bh->active || choice_index >= bh->choice_count) return SE64_COOP_CIPC_ERR_ARG;
    const Se64CoopBg3HudChoice *ch = &bh->choices[choice_index];
    uint32_t t_plug = loop->bg3.choice_topic_plugins[choice_index];
    uint32_t i_plug = loop->bg3.choice_info_plugins[choice_index];
    int rc = se64_coop_cipc_send_bg3_vote64(&loop->ipc, loop->bg3.session_id,
                                            ch->topic_form_id, t_plug,
                                            ch->info_form_id, i_plug);
    if (rc == SE64_COOP_CIPC_OK && bh->local_player_slot != bh->controller_player_slot) {
        (void)se64_coop_bg3_hud_set_vote(bh, bh->local_player_slot, choice_index);
    }
    return rc;
}

static inline int se64_coop_client_toggle_bg3_listen(Se64CoopClientLoop64 *loop, int listening) {
    if (!loop || !loop->enabled || !loop->ipc_initialized) return SE64_COOP_CIPC_ERR_NOT_CONNECTED;
    uint8_t want = listening ? 1u : 0u;
    (void)se64_coop_bg3_hud_set_listening(&loop->hud.bg3_hud, want ? 1 : 0);
    if (!want) {
        loop->bg3.pending_play_line = 0u;
        if (loop->bg3.subtitle_active || loop->bg3.last_sub_npc_va != 0u || loop->bg3.ini_saved) {
            loop->bg3.pending_hide_subtitle = 1u;
        }
    }
    return se64_coop_cipc_send_bg3_listen_toggle64(&loop->ipc, loop->bg3.session_id,
                                                  loop->bg3.npc_form_id,
                                                  loop->bg3.npc_plugin_index, want);
}

static inline int se64_coop_client_give_up(Se64CoopClientLoop64 *loop) {
    if (!loop || !loop->enabled || !loop->ipc_initialized) return SE64_COOP_CIPC_ERR_NOT_CONNECTED;
    if (!se64_coop_revive_request_give_up64(&loop->revive)) return SE64_COOP_CIPC_ERR_ARG;
    loop->hud.bleedout_remaining_s = loop->revive.bleedout_remaining_s;
    const float *pos = loop->has_local_pose ? loop->last_pos : NULL;
    return se64_coop_cipc_send_revive64(&loop->ipc, (uint8_t)SE64_COOP_REVIVE_GIVE_UP,
                                        loop->hud.local_player_id,
                                        (uint8_t)SE64_COOP_REVIVE_METHOD_SPELL,
                                        0.0f, pos, 0u);
}

static inline int se64_coop_client_on_revive_done64(Se64CoopClientLoop64 *loop,
                                                    SeCpu *c,
                                                    float health_pct) {
    if (!loop) return SE64_COOP_CLOOP_ERR_ARG;
    uint64_t pva = loop->has_local_pose ? loop->last_wh_pose.player_va : 0u;
    int rc = se64_coop_revive_on_revive_done64(&loop->revive, c, pva, health_pct);
    loop->hud.local_downed         = loop->revive.local_downed;
    loop->hud.bleedout_remaining_s = loop->revive.bleedout_remaining_s;
    loop->hud.party_wipe_banner    = loop->revive.party_wipe_banner;
    return (rc == SE64_WH_OK) ? SE64_COOP_CLOOP_OK : SE64_COOP_CLOOP_ERR_ARG;
}

static inline int se64_coop_client_send_revive64(Se64CoopClientLoop64 *loop,
                                                 uint8_t action,
                                                 uint32_t target_player_id,
                                                 uint8_t method,
                                                 float health_pct,
                                                 uint32_t bleedout_ms) {
    if (!loop || !loop->enabled || !loop->ipc_initialized) return SE64_COOP_CIPC_ERR_NOT_CONNECTED;
    const float *pos = loop->has_local_pose ? loop->last_pos : NULL;
    return se64_coop_cipc_send_revive64(&loop->ipc, action, target_player_id, method,
                                        health_pct, pos, bleedout_ms);
}

static inline int se64_coop_client_send_join_ready64(Se64CoopClientLoop64 *loop,
                                                     uint64_t snapshot_rev) {
    if (!loop || !loop->enabled || !loop->ipc_initialized) return SE64_COOP_CIPC_ERR_NOT_CONNECTED;
    return se64_coop_cipc_send_join_ready64(&loop->ipc, snapshot_rev);
}

static inline int se64_cloop_bg3_verify_pins_(Se64CoopClientLoop64 *loop, SeCpu *c) {
    Se64CoopBg3ClientState64 *bg = &loop->bg3;
    if (bg->pins_checked) return bg->pins_ok ? 1 : 0;
    bg->pins_checked = 1u;
    if (loop->skip_pins_for_synthetic_test) {
        bg->pins_ok = 1u;
        loop->hud.bg3_pins_verified = 1u;
        return 1;
    }
    size_t fail_idx = 0u;
    if (se64_coop_dlg_verify_pins(c, &fail_idx) != SE64_WH_OK) {
        bg->pins_ok          = 0u;
        bg->pin_failed_index = fail_idx;
        loop->hud.bg3_pins_verified = 0u;
        return 0;
    }
    bg->pins_ok = 1u;
    loop->hud.bg3_pins_verified = 1u;
    return 1;
}

static inline void se64_cloop_shm_drain_cmds_(Se64CoopClientLoop64 *loop) {
    if (!loop || !loop->cmd_shm) return;
    Se64CoopCmdEntry cmd;
    for (unsigned n = 0u; n < SE64_COOP_CMD_RING_CAP; ++n) {
        int rc = se64_coop_cmd_shm_pop(loop->cmd_shm, &cmd);
        if (rc != 1) break;
        ++loop->shm_cmds_processed;
        switch (cmd.kind) {
        case SE64_COOP_CMD_SEND_CHAT:
            if (cmd.text[0] != '\0') {
                (void)se64_coop_client_send_chat(loop, cmd.text);
            }
            break;
        case SE64_COOP_CMD_BG3_VOTE:
            if (cmd.arg0 >= 0 &&
                (cmd.arg1 == 0u || cmd.arg1 == loop->hud.bg3_hud.session_id)) {
                (void)se64_coop_client_send_bg3_vote(loop, (uint32_t)cmd.arg0);
                loop->shm_dirty = 1u;
            }
            break;
        case SE64_COOP_CMD_BG3_LISTEN_TOGGLE:
            (void)se64_coop_client_toggle_bg3_listen(loop, cmd.arg0 ? 1 : 0);
            loop->shm_dirty = 1u;
            break;
        case SE64_COOP_CMD_GIVE_UP:
            (void)se64_coop_client_give_up(loop);
            loop->shm_dirty = 1u;
            break;
        case SE64_COOP_CMD_LEAVE_COOP:
            loop->leave_requested = 1u;
            if (loop->ipc_initialized && se64_coop_cipc_is_connected64(&loop->ipc)) {
                (void)se64_coop_cipc_send_leave64(&loop->ipc, 0u);
                (void)se64_coop_cipc_flush64(&loop->ipc);
            }
            loop->shm_dirty = 1u;
            break;
        case SE64_COOP_CMD_GIVE_ITEM:
            if (cmd.arg0 > 0 && cmd.arg0 <= 999999 && cmd.arg1 != 0u &&
                cmd.flags != 0u && cmd.flags != loop->hud.local_player_id &&
                loop->trade_count < SE64_COOP_PENDING_TRADES_CAP) {
                Se64CoopPendingTrade64 *pt = &loop->trade_ring[loop->trade_tail];
                memset(pt, 0, sizeof(*pt));
                pt->target_player_id = cmd.flags;
                pt->form_id          = cmd.arg1;
                pt->count            = cmd.arg0;
                se64_cloop_copy_str_(pt->item_name, sizeof(pt->item_name), cmd.text);
                loop->trade_tail = (loop->trade_tail + 1u) % SE64_COOP_PENDING_TRADES_CAP;
                ++loop->trade_count;
            }
            break;
        case SE64_COOP_CMD_FOLLOW_GROUP:
            if (loop->join_offer.pending && loop->join_offer.target_cell_fid != 0u) {
                loop->join_offer.follow_requested = 1u;
            } else if (loop->hud.leash_active && loop->hud.group_cell_form_id != 0u) {
                loop->join_offer.pending          = 1u;
                loop->join_offer.target_cell_fid  = loop->hud.group_cell_form_id;
                memcpy(loop->join_offer.target_pos, loop->hud.group_pos, sizeof(float) * 3u);
                loop->join_offer.follow_requested = 1u;
            }
            loop->shm_dirty = 1u;
            break;
        case SE64_COOP_CMD_SAVE_CHECKPOINT:
            if (loop->hud.is_authority) {
                loop->checkpoint_save_requested = 1u;
            } else {
                se64_cloop_push_chat_hud_(&loop->hud, 0u, 0u, "Welt",
                                          "Nur der Welt-Host kann Checkpoints speichern");
            }
            loop->shm_dirty = 1u;
            break;
        case SE64_COOP_CMD_TELEPORT_TO_PLAYER:
            if (!loop->revive.local_downed && loop->ipc_initialized &&
                se64_coop_cipc_is_connected64(&loop->ipc)) {
                loop->tp_partner_target_pid = cmd.arg1;
                loop->tp_partner_requested  = 1u;
                loop->shm_dirty = 1u;
            }
            break;
        case SE64_COOP_CMD_REVIVE_ALLY: {
            (void)se64_cloop_start_ally_revive_(loop, cmd.arg1, 0);
            break;
        }
        case SE64_COOP_CMD_OPEN_NATIVE_MENU: {
            loop->native_menu_open_req = (uint8_t)SE64_COOP_NMENU_MAIN;
            break;
        }
        case SE64_COOP_CMD_INTERACT_PARTNER: {
            loop->interact_partner_req = 1u;
            break;
        }
        default:
            break;
        }
    }
    loop->hud.shm_cmds_processed = loop->shm_cmds_processed;
}

/* Opt-in E2E test trigger (STRICTLY gated behind SE64_COOP_BG3_TEST_TRIGGER; default OFF = 0 syscalls).
 * Allows an isolated test harness to start/end a synthetic speaker BG3 dialogue session on a live
 * headless client (npc=0x000aaf97, topic=0x000142b5, info=0x00050001, 3 choices) without GUI input. */
static inline void se64_cloop_bg3_test_trigger_tick_(Se64CoopClientLoop64 *loop, uint64_t now_ns) {
    if (!loop) return;
    Se64CoopBg3ClientState64 *bg = &loop->bg3;
    if (bg->test_trigger_path[0] == '\0') return; /* Fast-path: 0 syscalls when unset */
    if (!loop->hud.welcomed || !loop->ipc_initialized ||
        !se64_coop_cipc_is_connected64(&loop->ipc)) {
        return;
    }
    if (bg->test_trigger_last_ns != 0u && now_ns >= bg->test_trigger_last_ns &&
        (now_ns - bg->test_trigger_last_ns) < UINT64_C(200000000)) {
        return;
    }
    bg->test_trigger_last_ns = now_ns;

    char buf[16];
    memset(buf, 0, sizeof(buf));
    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int fd = open(bg->test_trigger_path, flags);
    if (fd >= 0) {
        ssize_t n = read(fd, buf, sizeof(buf) - 1u);
        close(fd);
        if (n < 0) buf[0] = '\0';
    }

    int want_start = (strncmp(buf, "start", 5u) == 0);
    int want_end   = (fd < 0 || strncmp(buf, "end", 3u) == 0);

    if (want_start && !bg->test_trigger_active) {
        static const struct {
            uint32_t    topic_fid;
            uint32_t    info_fid;
            uint8_t     said_before;
            const char *prompt;
        } kDemoChoices[3] = {
            { UINT32_C(0x000142b5), UINT32_C(0x00050001), 0u, "Tell me about the dragon at Helgen." },
            { UINT32_C(0x000142b6), UINT32_C(0x00050002), 0u, "What happened in Riverwood?" },
            { UINT32_C(0x000142b7), UINT32_C(0x00050003), 1u, "We should warn Jarl Balgruuf." }
        };
        const uint32_t npc_fid = UINT32_C(0x000aaf97);
        const char *sub_txt = "[Co-op BG3] Dragon sighted over Helgen!";

        bg->test_trigger_active    = 1u;
        bg->speaker_session_active = 1u;
        bg->session_id             = 0u;
        bg->npc_form_id            = npc_fid;
        bg->npc_plugin_index       = 0u;
        bg->speaker_player_id      = loop->hud.local_player_id;

        (void)se64_coop_cipc_send_bg3_session_start64(&loop->ipc, 0u, npc_fid, 0u, 1u, "Alvor");
        (void)se64_coop_cipc_send_bg3_line64(&loop->ipc, 0u, npc_fid, 0u,
                                             kDemoChoices[0].topic_fid, 0u,
                                             kDemoChoices[0].info_fid, 0u,
                                             0u, 3500u, 0u, sub_txt);

        Se64CoopBg3ChoiceWire64 wire[3];
        for (uint32_t i = 0u; i < 3u; ++i) {
            memset(&wire[i], 0, sizeof(wire[i]));
            wire[i].topic_form_id      = kDemoChoices[i].topic_fid;
            wire[i].topic_info_form_id = kDemoChoices[i].info_fid;
            wire[i].said_before        = kDemoChoices[i].said_before;
            se64_cloop_copy_str_(wire[i].prompt_text, sizeof(wire[i].prompt_text),
                                 kDemoChoices[i].prompt);
        }
        (void)se64_coop_cipc_send_bg3_choices64(&loop->ipc, 0u, npc_fid, 0u, 3u, wire);

        uint8_t lslot = (loop->hud.local_slot < SE64_COOP_BG3_MAX_PLAYERS)
                            ? (uint8_t)loop->hud.local_slot : 0u;
        Se64CoopBg3DialogueHud *bh = &loop->hud.bg3_hud;
        se64_coop_bg3_hud_reset(bh, lslot);
        bh->active                 = 1u;
        bh->is_listening           = 1u;
        bh->controller_player_slot = lslot;
        bh->local_player_slot      = lslot;
        bh->speaker_form_id        = npc_fid;
        bh->active_topic_form_id   = kDemoChoices[0].topic_fid;
        bh->active_info_form_id    = kDemoChoices[0].info_fid;
        bh->choice_count           = 3u;
        se64_coop_dlg_copy_cstr(bh->controller_name, sizeof(bh->controller_name),
                                loop->cfg.display_name);
        se64_coop_dlg_copy_cstr(bh->npc_name, sizeof(bh->npc_name), "Alvor");
        se64_coop_dlg_copy_cstr(bh->current_subtitle, sizeof(bh->current_subtitle), sub_txt);
        for (uint32_t i = 0u; i < 3u; ++i) {
            bh->choices[i].topic_form_id = kDemoChoices[i].topic_fid;
            bh->choices[i].info_form_id  = kDemoChoices[i].info_fid;
            bh->choices[i].said_before   = kDemoChoices[i].said_before;
            se64_coop_dlg_copy_cstr(bh->choices[i].prompt_text,
                                    sizeof(bh->choices[i].prompt_text),
                                    kDemoChoices[i].prompt);
        }
        se64_coop_bg3_hud_update_can_vote(bh);
        loop->shm_dirty = 1u;
    } else if (want_end && bg->test_trigger_active) {
        (void)se64_coop_cipc_send_bg3_session_end64(&loop->ipc, bg->session_id,
                                                    bg->npc_form_id, bg->npc_plugin_index);
        bg->test_trigger_active    = 0u;
        bg->speaker_session_active = 0u;
        bg->session_id             = 0u;
        bg->npc_form_id            = 0u;
        bg->speaker_player_id      = 0u;
        loop->hud.bg3_hud.active              = 0u;
        loop->hud.bg3_hud.session_id          = 0u;
        loop->hud.bg3_hud.choice_count        = 0u;
        loop->hud.bg3_hud.picked_choice_index = (uint8_t)SE64_COOP_BG3_NO_PICK;
        loop->hud.bg3_hud.current_subtitle[0] = '\0';
        se64_coop_bg3_hud_update_can_vote(&loop->hud.bg3_hud);
        loop->shm_dirty = 1u;
    }
}

static inline void se64_cloop_bg3_speaker_tick_(Se64CoopClientLoop64 *loop, SeCpu *c) {
    Se64CoopBg3ClientState64 *bg = &loop->bg3;
    if (!bg->pins_ok || !c || bg->test_trigger_active) return;

    Se64CoopDialogueSnapshot snap;
    if (se64_coop_dlg_read_state(c, &snap) != SE64_WH_OK) {
        bg->local_in_dialogue = 0u;
        return;
    }
    bg->local_in_dialogue = snap.in_dialogue ? 1u : 0u;

    int ipc_up = (loop->ipc_initialized && se64_coop_cipc_is_connected64(&loop->ipc)) ? 1 : 0;
    if (!ipc_up) return;

    if (snap.in_dialogue) {
        int speaker_changed = (bg->speaker_session_active &&
                               snap.speaker_form_id != 0u &&
                               bg->npc_form_id != 0u &&
                               snap.speaker_form_id != bg->npc_form_id);
        if (!bg->speaker_session_active || speaker_changed) {
            if (bg->speaker_session_active) {
                (void)se64_coop_cipc_send_bg3_session_end64(&loop->ipc, bg->session_id,
                                                            bg->npc_form_id, bg->npc_plugin_index);
            }
            bg->speaker_session_active = 1u;
            bg->session_id             = 0u;
            bg->npc_form_id            = snap.speaker_form_id;
            bg->npc_plugin_index       = 0u;
            bg->speaker_player_id      = loop->hud.local_player_id;
            bg->last_line_topic_id     = 0u;
            bg->last_line_info_id      = 0u;
            bg->response_index         = 0u;
            bg->last_line_subtitle[0]  = '\0';
            bg->last_choice_count      = 0u;
            bg->last_choices_hash      = 0u;
            bg->has_selected_choice    = 0u;
            bg->last_picked_topic_id   = 0u;
            bg->last_picked_info_id    = 0u;
            bg->was_speaking           = 0u;
            bg->npc_name[0]            = '\0';

            /* Resolve localized speaker display name via Actor::baseForm (+0x40) -> TESForm::GetName. */
            if (snap.speaker_va != 0u && c->dispatch) {
                char raw_npc[SE64_COOP_CIPC_BG3_MAX_NPC_NAME + 1u];
                raw_npc[0] = '\0';
                uint64_t base_va = 0u;
                if (se64_wh_try_load_u64(c, snap.speaker_va + SE64_WH_OFF_REFR_BASE_FORM, &base_va) &&
                    base_va != 0u) {
                    (void)se64_coop_call_form_get_name(c, base_va, raw_npc, sizeof(raw_npc));
                }
                if (raw_npc[0] == '\0') {
                    (void)se64_coop_call_form_get_name(c, snap.speaker_va, raw_npc, sizeof(raw_npc));
                }
                if (raw_npc[0] != '\0') {
                    se64_cloop_sanitize_wire_str_(bg->npc_name, sizeof(bg->npc_name),
                                                  raw_npc, SE64_COOP_CIPC_BG3_MAX_NPC_NAME);
                }
            }

            (void)se64_coop_cipc_send_bg3_session_start64(&loop->ipc, 0u,
                                                          snap.speaker_form_id, 0u, 1u, bg->npc_name);

            uint8_t lslot = (loop->hud.local_slot < SE64_COOP_BG3_MAX_PLAYERS)
                                ? (uint8_t)loop->hud.local_slot : 0u;
            loop->hud.bg3_hud.local_player_slot = lslot;
            (void)se64_coop_bg3_hud_apply_snapshot(&loop->hud.bg3_hud, &snap, lslot,
                                                   loop->cfg.display_name, bg->npc_name);
            (void)se64_coop_bg3_hud_set_listening(&loop->hud.bg3_hud, 1);
        }

        /* Detect player selecting a choice -> emit Bg3DialogueChoicePicked (0x0C). */
        uint32_t picked_topic = 0u, picked_info = 0u;
        const char *picked_prompt = NULL;
        uint32_t picked_idx = 0u;
        int found_pick = 0;

        if (bg->last_choice_count > 0u &&
            (snap.active_topic_form_id != 0u || snap.active_info_form_id != 0u) &&
            (snap.active_topic_form_id != bg->last_line_topic_id ||
             snap.active_info_form_id != bg->last_line_info_id)) {
            for (uint32_t i = 0u; i < bg->last_choice_count; ++i) {
                const Se64CoopDialogueChoice *lc = &bg->last_choices[i];
                int match_info = (snap.active_info_form_id != 0u &&
                                  lc->info_form_id == snap.active_info_form_id);
                int match_topic = (snap.active_topic_form_id != 0u &&
                                   lc->topic_form_id == snap.active_topic_form_id);
                if (match_info || match_topic) {
                    picked_topic  = lc->topic_form_id ? lc->topic_form_id : snap.active_topic_form_id;
                    picked_info   = lc->info_form_id ? lc->info_form_id : snap.active_info_form_id;
                    picked_prompt = lc->prompt_text;
                    picked_idx    = i;
                    found_pick    = 1;
                    break;
                }
            }
        }
        if (!found_pick && !bg->was_speaking && snap.is_speaking && bg->has_selected_choice) {
            picked_topic  = bg->selected_topic_id;
            picked_info   = bg->selected_info_id;
            picked_prompt = bg->selected_prompt;
            found_pick    = 1;
            (void)se64_cloop_bg3_find_choice_(&loop->hud.bg3_hud, picked_topic, picked_info, &picked_idx);
        }
        if (found_pick &&
            (picked_topic != bg->last_picked_topic_id || picked_info != bg->last_picked_info_id)) {
            char clean_prompt[SE64_COOP_CIPC_BG3_MAX_PROMPT + 1u];
            se64_cloop_sanitize_wire_str_(clean_prompt, sizeof(clean_prompt),
                                          picked_prompt ? picked_prompt : "",
                                          SE64_COOP_CIPC_BG3_MAX_PROMPT);
            (void)se64_coop_cipc_send_bg3_choice_picked64(&loop->ipc, bg->session_id,
                                                          picked_topic, 0u,
                                                          picked_info, 0u,
                                                          clean_prompt);
            bg->last_picked_topic_id = picked_topic;
            bg->last_picked_info_id  = picked_info;
            if (picked_idx < loop->hud.bg3_hud.choice_count) {
                (void)se64_coop_bg3_hud_set_picked(&loop->hud.bg3_hud, picked_idx);
            }
        }

        /* Emit Bg3DialogueLine (0x09) whenever active_info/topic or subtitle changes,
         * waiting until the server has echoed back the authoritative non-zero session_id. */
        int info_changed  = (snap.active_info_form_id != 0u &&
                             snap.active_info_form_id != bg->last_line_info_id);
        int topic_changed = (snap.active_topic_form_id != 0u &&
                             snap.active_topic_form_id != bg->last_line_topic_id);
        int sub_changed   = (snap.current_subtitle[0] != '\0' &&
                             strcmp(snap.current_subtitle, bg->last_line_subtitle) != 0);
        if (bg->session_id != 0u && (info_changed || topic_changed || sub_changed)) {
            char clean_sub[SE64_COOP_CIPC_BG3_MAX_SUBTITLE + 1u];
            se64_cloop_sanitize_wire_str_(clean_sub, sizeof(clean_sub),
                                          snap.current_subtitle,
                                          SE64_COOP_CIPC_BG3_MAX_SUBTITLE);
            (void)se64_coop_cipc_send_bg3_line64(&loop->ipc, bg->session_id,
                                                 bg->npc_form_id, bg->npc_plugin_index,
                                                 snap.active_topic_form_id, 0u,
                                                 snap.active_info_form_id, 0u,
                                                 bg->response_index++, 0u,
                                                 snap.active_emotion_type, clean_sub);
            bg->last_line_topic_id = snap.active_topic_form_id;
            bg->last_line_info_id  = snap.active_info_form_id;
            se64_cloop_copy_str_(bg->last_line_subtitle, sizeof(bg->last_line_subtitle),
                                 snap.current_subtitle);
            loop->hud.bg3_hud.active_topic_form_id = snap.active_topic_form_id;
            loop->hud.bg3_hud.active_info_form_id  = snap.active_info_form_id;
            se64_coop_dlg_copy_cstr(loop->hud.bg3_hud.current_subtitle,
                                    sizeof(loop->hud.bg3_hud.current_subtitle),
                                    snap.current_subtitle);
        }

        /* Emit Bg3DialogueChoices (0x0A) whenever choices[] diff (once session_id is assigned). */
        uint64_t ch_hash = se64_cloop_hash_choices_(&snap);
        if (bg->session_id != 0u &&
            (snap.choice_count != bg->last_choice_count || ch_hash != bg->last_choices_hash)) {
            uint32_t cnt = snap.choice_count < SE64_COOP_CIPC_BG3_MAX_CHOICES
                               ? snap.choice_count : (uint32_t)SE64_COOP_CIPC_BG3_MAX_CHOICES;
            Se64CoopBg3ChoiceWire64 wire[SE64_COOP_CIPC_BG3_MAX_CHOICES];
            for (uint32_t i = 0u; i < cnt; ++i) {
                memset(&wire[i], 0, sizeof(wire[i]));
                wire[i].topic_form_id           = snap.choices[i].topic_form_id;
                wire[i].topic_plugin_index      = 0u;
                wire[i].topic_info_form_id      = snap.choices[i].info_form_id;
                wire[i].topic_info_plugin_index = 0u;
                wire[i].said_before             = snap.choices[i].said_before ? 1u : 0u;
                se64_cloop_sanitize_wire_str_(wire[i].prompt_text, sizeof(wire[i].prompt_text),
                                              snap.choices[i].prompt_text,
                                              SE64_COOP_CIPC_BG3_MAX_PROMPT);
                bg->last_choices[i] = snap.choices[i];
            }
            bg->last_choice_count = cnt;
            bg->last_choices_hash = ch_hash;
            (void)se64_coop_cipc_send_bg3_choices64(&loop->ipc, bg->session_id,
                                                    bg->npc_form_id, bg->npc_plugin_index,
                                                    (uint8_t)cnt, wire);

            uint8_t lslot = (loop->hud.local_slot < SE64_COOP_BG3_MAX_PLAYERS)
                                ? (uint8_t)loop->hud.local_slot : 0u;
            uint32_t saved_sid = loop->hud.bg3_hud.session_id;
            (void)se64_coop_bg3_hud_apply_snapshot(&loop->hud.bg3_hud, &snap, lslot,
                                                   loop->cfg.display_name, bg->npc_name);
            if (bg->session_id != 0u) loop->hud.bg3_hud.session_id = (uint32_t)bg->session_id;
            else if (saved_sid != 0u) loop->hud.bg3_hud.session_id = saved_sid;
            (void)se64_coop_bg3_hud_set_listening(&loop->hud.bg3_hud, 1);
        }

        /* Remember currently highlighted choice for pick detection on next frame. */
        bg->has_selected_choice = 0u;
        for (uint32_t i = 0u; i < snap.choice_count && i < SE64_COOP_DLG_MAX_CHOICES; ++i) {
            if (snap.choices[i].is_selected) {
                bg->has_selected_choice = 1u;
                bg->selected_topic_id   = snap.choices[i].topic_form_id;
                bg->selected_info_id    = snap.choices[i].info_form_id;
                se64_cloop_copy_str_(bg->selected_prompt, sizeof(bg->selected_prompt),
                                     snap.choices[i].prompt_text);
                break;
            }
        }
        bg->was_speaking = snap.is_speaking;
    } else if (bg->speaker_session_active) {
        (void)se64_coop_cipc_send_bg3_session_end64(&loop->ipc, bg->session_id,
                                                    bg->npc_form_id, bg->npc_plugin_index);
        bg->speaker_session_active = 0u;
        bg->session_id             = 0u;
        bg->npc_form_id            = 0u;
        bg->speaker_player_id      = 0u;
        bg->last_choice_count      = 0u;
        bg->last_choices_hash      = 0u;
        bg->has_selected_choice    = 0u;
        loop->hud.bg3_hud.active              = 0u;
        loop->hud.bg3_hud.session_id          = 0u;
        loop->hud.bg3_hud.choice_count        = 0u;
        loop->hud.bg3_hud.picked_choice_index = (uint8_t)SE64_COOP_BG3_NO_PICK;
        loop->hud.bg3_hud.current_subtitle[0] = '\0';
        se64_coop_bg3_hud_update_can_vote(&loop->hud.bg3_hud);
        loop->shm_dirty = 1u;
    }
}

static inline void se64_cloop_bg3_listener_exec_(Se64CoopClientLoop64 *loop, SeCpu *c) {
    Se64CoopBg3ClientState64 *bg = &loop->bg3;
    if (!loop->active.enabled || !bg->pins_ok || !c || !c->dispatch) return;

    if (bg->pending_hide_subtitle) {
        bg->pending_hide_subtitle = 0u;
        if (bg->last_sub_npc_va != 0u) {
            if (se64_coop_dlg_hide_subtitle(c, bg->last_sub_npc_va) == SE64_WH_OK) {
                ++bg->sub_hide_calls;
            } else {
                ++bg->play_errors;
            }
            (void)se64_coop_dlg_read_subtitle_count(c, &bg->last_sub_count, NULL);
        }
        if (bg->ini_saved) {
            (void)se64_coop_dlg_set_subtitle_ini_flags(c, (int)bg->prev_ini_gen,
                                                       (int)bg->prev_ini_dlg, NULL, NULL);
            bg->ini_saved = 0u;
        }
        bg->subtitle_active = 0u;
        bg->last_sub_npc_va = 0u;
    }

    if (bg->pending_play_line) {
        bg->pending_play_line = 0u;
        uint64_t npc_va = 0u;
        if (bg->pending_npc_form_id != 0u &&
            se64_wh_lookup_form64(c, bg->pending_npc_form_id, &npc_va) == SE64_WH_OK &&
            npc_va != 0u &&
            se64_coop_validate_actor64(c, npc_va) == SE64_WH_OK &&
            npc_va != loop->last_wh_pose.player_va) {

            if (!bg->ini_saved) {
                if (se64_coop_dlg_set_subtitle_ini_flags(c, 1, 1,
                                                         &bg->prev_ini_gen,
                                                         &bg->prev_ini_dlg) == SE64_WH_OK) {
                    bg->ini_saved = 1u;
                }
            }

            if (bg->pending_subtitle[0] != '\0') {
                int src = se64_coop_dlg_play_subtitle(c, npc_va, bg->pending_subtitle, 1);
                if (src == SE64_WH_OK) {
                    ++bg->sub_show_calls;
                    bg->subtitle_active = 1u;
                    bg->last_sub_npc_va = npc_va;
                    (void)se64_coop_dlg_read_subtitle_count(c, &bg->last_sub_count, NULL);
                } else {
                    ++bg->play_errors;
                }
            }

            uint64_t topic_va = 0u, info_va = 0u;
            if (bg->pending_topic_form_id != 0u &&
                se64_wh_lookup_form64(c, bg->pending_topic_form_id, &topic_va) == SE64_WH_OK &&
                topic_va != 0u) {
                uint8_t tft = 0u;
                if (!se64_wh_try_load_u8(c, topic_va + SE64_WH_OFF_FORM_TYPE, &tft) ||
                    tft != SE64_DLG_FORMTYPE_DIAL) {
                    topic_va = 0u;
                }
            }
            if (bg->pending_info_form_id != 0u &&
                se64_wh_lookup_form64(c, bg->pending_info_form_id, &info_va) == SE64_WH_OK &&
                info_va != 0u) {
                uint8_t ift = 0u;
                if (!se64_wh_try_load_u8(c, info_va + SE64_WH_OFF_FORM_TYPE, &ift) ||
                    ift != SE64_DLG_FORMTYPE_INFO) {
                    info_va = 0u;
                }
            }
            if (topic_va != 0u) {
                uint8_t say_ok = 0u;
                int vrc = se64_coop_dlg_say_topic(c, npc_va, topic_va, info_va,
                                                  loop->last_wh_pose.player_va, 0, &say_ok);
                ++bg->say_calls;
                bg->last_say_ret = say_ok;
                if (vrc == SE64_WH_OK && say_ok) {
                    ++bg->say_ok_calls;
                } else if (vrc != SE64_WH_OK) {
                    ++bg->play_errors;
                }
            }
        }
    }
}

static inline int se64_cloop_pvis_ready_(Se64CoopClientLoop64 *loop, SeCpu *c) {
    if (!loop || !c) return 0;
    if (loop->active.pvis_pins_checked) return loop->active.pvis_pins_ok ? 1 : 0;
    if (loop->skip_pins_for_synthetic_test) loop->active.skip_pins_for_synthetic_test = 1u;
    return (se64_coop_active_verify_pvis_pins64(&loop->active, c) == SE64_COOP_ACT_OK) ? 1 : 0;
}

static inline void se64_cloop_local_visuals_tick_(Se64CoopClientLoop64 *loop,
                                                  SeCpu *c,
                                                  const Se64WhPlayerPose64 *pose,
                                                  uint64_t now_ns) {
    if (!loop || !c || !c->dispatch || !pose || pose->cell_form_id == 0u || !pose->player_va) return;
    if (!loop->hud.welcomed || !loop->ipc_initialized || !se64_coop_cipc_is_connected64(&loop->ipc)) return;
    if (!se64_cloop_pvis_ready_(loop, c)) return;

    /* 1. Equipment polling (immediate on join/reconnect, then every 250 ms). */
    if (!loop->has_local_eq || loop->last_eq_poll_ns == 0u ||
        (now_ns >= loop->last_eq_poll_ns && (now_ns - loop->last_eq_poll_ns) >= UINT64_C(250000000))) {
        loop->last_eq_poll_ns = now_ns;
        Se64CoopEquipmentSnapshot64 cur_eq;
        if (se64_coop_pvis_read_equipment64(c, pose->player_va, &cur_eq) == SE64_WH_OK) {
            if (!loop->has_local_eq || !se64_coop_pvis_eq_equal64(&cur_eq, &loop->local_eq)) {
                loop->local_eq     = cur_eq;
                loop->has_local_eq = 1u;
                ++loop->local_eq_rev;
                uint8_t ac = (cur_eq.armor_count <= SE64_COOP_CIPC_MAX_ARMOR_SLOTS)
                                 ? (uint8_t)cur_eq.armor_count
                                 : (uint8_t)SE64_COOP_CIPC_MAX_ARMOR_SLOTS;
                (void)se64_coop_cipc_send_equipment64(
                    &loop->ipc, loop->hud.local_player_id,
                    cur_eq.right_form_id, cur_eq.left_form_id,
                    cur_eq.ammo_form_id, cur_eq.shout_form_id,
                    loop->local_eq_rev, ac, cur_eq.armor_form_ids
                );
            }
        }
    }

    /* 2. CharacterAppearance polling (immediate once on join/reconnect, then every 5 s). */
    if (!loop->local_app_sent || loop->last_app_poll_ns == 0u ||
        (now_ns >= loop->last_app_poll_ns && (now_ns - loop->last_app_poll_ns) >= UINT64_C(5000000000))) {
        loop->last_app_poll_ns = now_ns;
        uint64_t pbase_va = 0u;
        if (se64_wh_lookup_form64(c, UINT32_C(0x00000007), &pbase_va) == SE64_WH_OK && pbase_va != 0u) {
            Se64CoopAppearanceSnapshot64 cur_app;
            if (se64_coop_pvis_read_appearance64(c, pose->player_va, pbase_va, &cur_app) == SE64_WH_OK) {
                if (!loop->local_app_sent || memcmp(&cur_app, &loop->local_app, sizeof(cur_app)) != 0) {
                    loop->local_app      = cur_app;
                    loop->local_app_sent = 1u;
                    ++loop->local_app_blob_ver;

                    uint32_t hair_fid = 0u, eyes_fid = 0u;
                    uint8_t nhp = cur_app.num_head_parts <= SE64_COOP_CIPC_MAX_HEAD_PARTS
                                      ? cur_app.num_head_parts
                                      : (uint8_t)SE64_COOP_CIPC_MAX_HEAD_PARTS;
                    for (uint8_t i = 0u; i < nhp; ++i) {
                        uint64_t hp_va = 0u;
                        uint32_t htype = 0u;
                        if (cur_app.head_part_fids[i] &&
                            se64_wh_lookup_form64(c, cur_app.head_part_fids[i], &hp_va) == SE64_WH_OK &&
                            hp_va && se64_wh_try_load_u32(c, hp_va + SE64_PVIS_OFF_HDPT_TYPE, &htype)) {
                            if (htype == 3u && !hair_fid) hair_fid = cur_app.head_part_fids[i];
                            else if (htype == 2u && !eyes_fid) eyes_fid = cur_app.head_part_fids[i];
                        }
                    }
                    uint32_t hair_col = (cur_app.hair_rgb[0] || cur_app.hair_rgb[1] || cur_app.hair_rgb[2])
                                            ? (UINT32_C(0xff000000) |
                                               ((uint32_t)cur_app.hair_rgb[0] << 16) |
                                               ((uint32_t)cur_app.hair_rgb[1] << 8) |
                                               (uint32_t)cur_app.hair_rgb[2])
                                            : 0u;
                    uint32_t skin_col = (cur_app.skin_rgb[0] || cur_app.skin_rgb[1] || cur_app.skin_rgb[2])
                                            ? (UINT32_C(0xff000000) |
                                               ((uint32_t)cur_app.skin_rgb[0] << 16) |
                                               ((uint32_t)cur_app.skin_rgb[1] << 8) |
                                               (uint32_t)cur_app.skin_rgb[2])
                                            : 0u;
                    uint8_t ntc = cur_app.tint_count <= SE64_COOP_CIPC_MAX_TINTS
                                      ? cur_app.tint_count
                                      : (uint8_t)SE64_COOP_CIPC_MAX_TINTS;
                    uint32_t tint_rgba[SE64_COOP_CIPC_MAX_TINTS];
                    for (uint8_t i = 0u; i < ntc; ++i) {
                        tint_rgba[i] = cur_app.tints[i].rgba;
                        if (!skin_col && cur_app.tints[i].type == 6u && cur_app.tints[i].rgba != 0u) {
                            skin_col = cur_app.tints[i].rgba;
                        }
                    }
                    uint8_t morph_buf[SE64_COOP_FACEDATA_WIRE_BYTES];
                    uint16_t mlen = se64_coop_pvis_pack_face_morphs64(&cur_app, morph_buf);
                    char clean_name[SE64_COOP_CIPC_MAX_APPEAR_NAME + 1u];
                    const char *raw_name = cur_app.full_name[0] ? cur_app.full_name : loop->cfg.display_name;
                    se64_cloop_sanitize_wire_str_(clean_name, sizeof(clean_name), raw_name,
                                                  SE64_COOP_CIPC_MAX_APPEAR_NAME);
                    (void)se64_coop_cipc_send_appearance64(
                        &loop->ipc, loop->hud.local_player_id,
                        cur_app.race_form_id, cur_app.is_female ? 1u : 0u,
                        cur_app.weight, cur_app.height,
                        hair_fid, eyes_fid, hair_col, skin_col, loop->local_app_blob_ver,
                        clean_name, nhp, cur_app.head_part_fids, ntc, tint_rgba,
                        mlen, mlen ? morph_buf : NULL
                    );
                }
            }
        }
    }
}

static inline int se64_cloop_is_tradeable_ft_(uint8_t ft) {
    switch (ft) {
    case 0x17u: /* SCRL */
    case 0x1au: /* ARMO */
    case 0x1bu: /* BOOK */
    case 0x1eu: /* INGR */
    case 0x1fu: /* LIGH */
    case 0x20u: /* MISC (includes Gold 0x0f) */
    case 0x29u: /* WEAP */
    case 0x2au: /* AMMO */
    case 0x2du: /* KEYM */
    case 0x2eu: /* ALCH */
    case 0x34u: /* SLGM */
        return 1;
    default:
        return 0;
    }
}

static inline void se64_cloop_write_json_escaped_(char *dst, size_t cap, size_t *pos, const char *s) {
    if (!dst || !pos || !s) return;
    for (size_t i = 0u; s[i] != '\0'; ++i) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x20u || ch == 0x7fu) continue;
        if (ch == '"' || ch == '\\') {
            if (*pos + 2u >= cap) break;
            dst[(*pos)++] = '\\';
            dst[(*pos)++] = (char)ch;
        } else {
            if (*pos + 1u >= cap) break;
            dst[(*pos)++] = (char)ch;
        }
    }
}

static inline void se64_cloop_publish_inv_json_(Se64CoopClientLoop64 *loop,
                                                SeCpu *c,
                                                uint64_t player_va,
                                                uint64_t now_ns) {
    if (!loop || !c || !c->dispatch || !player_va || loop->inv_json_path[0] == '\0') return;
    if (loop->last_inv_pub_ns != 0u && now_ns >= loop->last_inv_pub_ns &&
        (now_ns - loop->last_inv_pub_ns) < SE64_COOP_INV_PUBLISH_NS) {
        return;
    }
    loop->last_inv_pub_ns = now_ns;

    uint64_t inv = se64_coop_pvis_find_inv_changes64(c, player_va);
    if (!inv) return;
    uint64_t node = 0u;
    if (!se64_wh_try_load_u64(c, inv + SE64_PVIS_OFF_INVCHANGES_ENTRIES, &node)) return;

    struct {
        uint32_t fid;
        int32_t  cnt;
        uint8_t  ft;
        char     name[64];
    } items[64];
    uint32_t n_items = 0u;
    uint64_t h = UINT64_C(14695981039346656037);
    const uint64_t prime = UINT64_C(1099511628211);

    for (uint32_t step = 0u; node != 0u && step < 256u && n_items < 64u; ++step) {
        uint64_t entry = 0u, next = 0u;
        if (!se64_wh_try_load_u64(c, node + 0u, &entry)) break;
        if (entry) {
            uint64_t obj = 0u;
            uint32_t fid = 0u, raw_cnt = 0u;
            uint8_t  ft  = 0u;
            if (se64_wh_try_load_u64(c, entry + SE64_PVIS_OFF_INVENTRY_OBJECT, &obj) && obj &&
                se64_wh_try_load_u32(c, obj + SE64_WH_OFF_FORM_ID, &fid) && fid != 0u &&
                se64_wh_try_load_u8(c, obj + SE64_WH_OFF_FORM_TYPE, &ft) &&
                se64_cloop_is_tradeable_ft_(ft) &&
                se64_wh_try_load_u32(c, entry + SE64_PVIS_OFF_INVENTRY_COUNT, &raw_cnt)) {
                int32_t cnt = (int32_t)raw_cnt;
                uint8_t worn = se64_pvis_entry_worn_mask_(c, entry);
                int32_t avail = worn ? (cnt - 1) : cnt;
                if (avail > 0) {
                    char nm[64];
                    if (se64_coop_call_form_get_name(c, obj, nm, sizeof(nm)) > 0u) {
                        items[n_items].fid = fid;
                        items[n_items].cnt = avail;
                        items[n_items].ft  = ft;
                        se64_cloop_copy_str_(items[n_items].name, sizeof(items[n_items].name), nm);
                        ++n_items;
                        h ^= (uint64_t)fid;   h *= prime;
                        h ^= (uint64_t)avail; h *= prime;
                    }
                }
            }
        }
        if (!se64_wh_try_load_u64(c, node + 8u, &next)) break;
        node = next;
    }

    if (loop->inv_json_written && h == loop->last_inv_hash) return;
    loop->last_inv_hash = h;

    char buf[8192];
    size_t pos = 0u;
    int hdr = snprintf(buf, sizeof(buf), "{\"updated_ms\":%llu,\"items\":[",
                       (unsigned long long)(now_ns / UINT64_C(1000000)));
    if (hdr <= 0 || (size_t)hdr >= sizeof(buf)) return;
    pos = (size_t)hdr;

    for (uint32_t i = 0u; i < n_items; ++i) {
        if (pos + 128u >= sizeof(buf)) break;
        int w = snprintf(buf + pos, sizeof(buf) - pos, "%s{\"fid\":\"%08x\",\"cnt\":%d,\"ft\":%u,\"name\":\"",
                         (i > 0u) ? "," : "", items[i].fid, items[i].cnt, (unsigned)items[i].ft);
        if (w <= 0 || pos + (size_t)w >= sizeof(buf)) break;
        pos += (size_t)w;
        se64_cloop_write_json_escaped_(buf, sizeof(buf) - 16u, &pos, items[i].name);
        if (pos + 4u >= sizeof(buf)) break;
        buf[pos++] = '"';
        buf[pos++] = '}';
    }
    if (pos + 3u < sizeof(buf)) {
        buf[pos++] = ']';
        buf[pos++] = '}';
        buf[pos++] = '\n';
        buf[pos]   = '\0';
    } else {
        return;
    }

    char tmp_path[SE64_COOP_CIPC_MAX_PATH + 8u];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", loop->inv_json_path);
    int flags = O_WRONLY | O_CREAT | O_TRUNC;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int fd = open(tmp_path, flags, 0600);
    if (fd >= 0) {
        size_t off = 0u;
        while (off < pos) {
            ssize_t nw = write(fd, buf + off, pos - off);
            if (nw <= 0) break;
            off += (size_t)nw;
        }
        close(fd);
        if (off == pos && rename(tmp_path, loop->inv_json_path) == 0) {
            loop->inv_json_written = 1u;
        }
    }
}

static inline void se64_cloop_trade_and_inv_tick_(Se64CoopClientLoop64 *loop,
                                                  SeCpu *c,
                                                  uint64_t now_ns) {
    if (!loop || !c || !c->dispatch || !loop->has_local_pose) return;
    uint64_t player_va = loop->last_wh_pose.player_va;
    if (!player_va || loop->last_wh_pose.cell_form_id == 0u) return;

    /* 1. Execute outgoing player-to-player item trades (remove locally, then transmit). */
    while (loop->trade_count > 0u) {
        Se64CoopPendingTrade64 pt = loop->trade_ring[loop->trade_head];
        loop->trade_head = (loop->trade_head + 1u) % SE64_COOP_PENDING_TRADES_CAP;
        --loop->trade_count;

        if (!loop->ipc_initialized || !se64_coop_cipc_is_connected64(&loop->ipc)) continue;
        uint64_t item_va = 0u;
        if (se64_wh_lookup_form64(c, pt.form_id, &item_va) != SE64_WH_OK || !item_va) continue;
        int32_t owned = se64_coop_pvis_inv_count_delta64(c, player_va, pt.form_id);
        if (owned <= 0) continue;
        int32_t give_cnt = (pt.count > owned) ? owned : pt.count;
        if (give_cnt <= 0) continue;

        if (se64_coop_call_remove_item(c, player_va, item_va, give_cnt) != SE64_WH_OK) continue;

        char safe_name[52];
        if (pt.item_name[0] != '\0') {
            se64_cloop_copy_str_(safe_name, sizeof(safe_name), pt.item_name);
        } else if (se64_coop_call_form_get_name(c, item_va, safe_name, sizeof(safe_name)) == 0u) {
            snprintf(safe_name, sizeof(safe_name), "Item %08x", pt.form_id);
        }
        for (size_t i = 0u; safe_name[i] != '\0'; ++i) {
            if (safe_name[i] == '|') safe_name[i] = ' ';
        }

        char wire[SE64_COOP_CIPC_MAX_CHAT + 1u];
        snprintf(wire, sizeof(wire), "%s%u|%08x|%d|%s",
                 SE64_COOP_TRADE_WIRE_PREFIX, pt.target_player_id, pt.form_id, give_cnt, safe_name);
        if (se64_coop_cipc_send_chat64(&loop->ipc, wire) == SE64_COOP_CIPC_OK) {
            ++loop->trade_items_sent;
            const char *tname = NULL;
            (void)se64_cloop_find_slot_for_pid_(loop, pt.target_player_id, &tname);
            char msg[SE64_COOP_HUD_CHAT_TEXT_CAP];
            snprintf(msg, sizeof(msg), "\xe2\x87\x84 -> %s: %dx %s",
                     (tname && tname[0]) ? tname : "Partner", give_cnt, safe_name);
            se64_cloop_push_chat_hud_(&loop->hud, loop->hud.local_player_id,
                                      now_ns / UINT64_C(1000), "Handel", msg);
            loop->shm_dirty       = 1u;
            loop->last_inv_pub_ns = 0u; /* refresh coop-inv.json immediately */
        }
    }

    /* 2. Drain incoming item grants (trades & shared quest rewards) into player inventory. */
    for (uint32_t n = 0u; n < 4u && loop->grant_count > 0u; ++n) {
        Se64CoopItemGrant64 g;
        if (!se64_coop_client_pop_item_grant64(loop, &g)) break;
        uint64_t item_va = 0u;
        if (g.form_id != 0u && g.count > 0 &&
            se64_wh_lookup_form64(c, g.form_id, &item_va) == SE64_WH_OK && item_va != 0u) {
            if (se64_coop_call_add_item(c, player_va, item_va, g.count) == SE64_WH_OK) {
                ++loop->trade_grants_applied;
                loop->last_inv_pub_ns = 0u;
                loop->shm_dirty       = 1u;
            }
        }
    }

    /* 3. Periodically publish tradeable player inventory to <runDir>/coop-inv.json. */
    if (loop->hud.welcomed) {
        se64_cloop_publish_inv_json_(loop, c, player_va, now_ns);
    }
}

/* Authority: scan nearby high-process NPCs, broadcast U0 NpcStateBatch (10 Hz, up to 36 closest)
 * and emit reliable HealthUpdate / Death whenever any nearby NPC takes damage or dies. */
static inline void se64_cloop_auth_npc_and_combat_tick_(
    Se64CoopClientLoop64 *loop,
    SeCpu *c,
    const Se64WhPlayerPose64 *local_pose,
    uint64_t now_ns,
    uint64_t now_us
) {
    if (!loop || !c || !local_pose || !loop->hud.is_authority) return;
    if (!se64_coop_cipc_is_connected64(&loop->ipc)) return;
    if (loop->last_auth_npc_tx_ns != 0u && now_ns >= loop->last_auth_npc_tx_ns &&
        (now_ns - loop->last_auth_npc_tx_ns) < UINT64_C(100000000)) { /* 10 Hz */
        return;
    }
    loop->last_auth_npc_tx_ns = now_ns;

    Se64WhActorSnap64 snaps[48];
    uint32_t n_snaps = 0u;
    if (se64_wh_read_active_actors64(c, snaps, 48u, &n_snaps, 0) != SE64_WH_OK || n_snaps == 0u) {
        return;
    }

    /* Filter candidates and compute squared distance to local player. */
    typedef struct { uint32_t idx; float dist_sq; } Cand_;
    Cand_ cands[48];
    uint32_t n_cands = 0u;
    const float max_dist_sq = 4500.0f * 4500.0f;

    for (uint32_t i = 0u; i < n_snaps; ++i) {
        const Se64WhActorSnap64 *s = &snaps[i];
        if (!s->actor_va || s->form_id == 0u || s->form_id == UINT32_C(0x14)) continue;
        if (s->actor_va == local_pose->player_va) continue;
        if (se64_act_is_own_puppet_(&loop->active, s->actor_va, s->form_id)) continue;
        if (local_pose->is_interior && s->cell_form_id != 0u &&
            local_pose->cell_form_id != 0u && s->cell_form_id != local_pose->cell_form_id) {
            continue;
        }
        if (!isfinite(s->pos[0]) || !isfinite(s->pos[1]) || !isfinite(s->pos[2]) ||
            !isfinite(s->angle[0]) || !isfinite(s->angle[2])) {
            continue;
        }
        uint32_t fflags = 0u;
        if (!se64_wh_try_load_u32(c, s->actor_va + SE64_WH_OFF_FORM_FLAGS, &fflags) ||
            (fflags & (SE64_COOP_FORMFLAG_DELETED | SE64_COOP_FORMFLAG_DISABLED)) != 0u) {
            continue;
        }
        float dx = s->pos[0] - local_pose->pos[0];
        float dy = s->pos[1] - local_pose->pos[1];
        float dz = s->pos[2] - local_pose->pos[2];
        float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > max_dist_sq) continue;
        cands[n_cands].idx     = i;
        cands[n_cands].dist_sq = d2;
        ++n_cands;
    }
    if (n_cands == 0u) return;

    /* Partial selection sort: pick up to 36 closest NPCs (3 datagrams x 12 entries). */
    uint32_t send_max = n_cands < 36u ? n_cands : 36u;
    for (uint32_t i = 0u; i < send_max; ++i) {
        uint32_t best = i;
        for (uint32_t j = i + 1u; j < n_cands; ++j) {
            if (cands[j].dist_sq < cands[best].dist_sq) best = j;
        }
        if (best != i) {
            Cand_ tmp = cands[i];
            cands[i] = cands[best];
            cands[best] = tmp;
        }
    }

    uint32_t out_idx = 0u;
    while (out_idx < send_max) {
        Se64CoopU0NpcBatch64 batch;
        memset(&batch, 0, sizeof(batch));
        batch.proto_minor = (uint8_t)SE64_COOP_CIPC_PROTO_MINOR;
        batch.sender_slot = loop->hud.local_slot;
        batch.tick        = loop->state_tick;

        while (out_idx < send_max && batch.count < SE64_COOP_CIPC_MAX_NPCS_PER_DG) {
            const Se64WhActorSnap64 *s = &snaps[cands[out_idx++].idx];
            float cur_hp = 100.0f, max_hp = 100.0f;
            uint8_t is_dead = 0u;
            (void)se64_coop_active_read_npc_health64(c, s->actor_va, &cur_hp, &max_hp, &is_dead);
            if (max_hp < 1.0f) max_hp = 100.0f;
            uint16_t hp_pct = (uint16_t)((cur_hp / max_hp) * 10000.0f + 0.5f);
            if (hp_pct > 10000u) hp_pct = 10000u;

            /* Lookup/update authority cache for velocity + HP/death diff detection. */
            int ci = -1, cfree = -1;
            uint64_t oldest_ns = UINT64_MAX;
            int colde = 0;
            for (int k = 0; k < 48; ++k) {
                if (loop->auth_npc_cache[k].used && loop->auth_npc_cache[k].net_id == s->form_id) {
                    ci = k;
                    break;
                }
                if (!loop->auth_npc_cache[k].used && cfree < 0) cfree = k;
                if (loop->auth_npc_cache[k].used && loop->auth_npc_cache[k].last_seen_ns < oldest_ns) {
                    oldest_ns = loop->auth_npc_cache[k].last_seen_ns;
                    colde = k;
                }
            }
            if (ci < 0) ci = (cfree >= 0) ? cfree : colde;

            float vx = 0.0f, vy = 0.0f, vz = 0.0f, spd = 0.0f;
            if (loop->auth_npc_cache[ci].used && loop->auth_npc_cache[ci].net_id == s->form_id) {
                if (now_ns > loop->auth_npc_cache[ci].prev_ns) {
                    float dt = (float)(now_ns - loop->auth_npc_cache[ci].prev_ns) * 1.0e-9f;
                    if (dt > 0.01f && dt < 2.0f) {
                        vx = (s->pos[0] - loop->auth_npc_cache[ci].prev_pos[0]) / dt;
                        vy = (s->pos[1] - loop->auth_npc_cache[ci].prev_pos[1]) / dt;
                        vz = (s->pos[2] - loop->auth_npc_cache[ci].prev_pos[2]) / dt;
                        spd = sqrtf(vx * vx + vy * vy);
                    }
                }
                /* Emit reliable HealthUpdate / Death on meaningful combat state transitions! */
                if (is_dead && !loop->auth_npc_cache[ci].prev_dead) {
                    (void)se64_coop_cipc_send_death64(&loop->ipc, s->form_id, 0u, loop->state_tick);
                } else if (!is_dead && fabsf(cur_hp - loop->auth_npc_cache[ci].prev_hp) > 1.0f) {
                    (void)se64_coop_cipc_send_health_update64(&loop->ipc, s->form_id, cur_hp, max_hp, loop->state_tick);
                }
            }
            loop->auth_npc_cache[ci].used         = 1u;
            loop->auth_npc_cache[ci].net_id       = s->form_id;
            loop->auth_npc_cache[ci].prev_pos[0]  = s->pos[0];
            loop->auth_npc_cache[ci].prev_pos[1]  = s->pos[1];
            loop->auth_npc_cache[ci].prev_pos[2]  = s->pos[2];
            loop->auth_npc_cache[ci].prev_hp      = cur_hp;
            loop->auth_npc_cache[ci].prev_max_hp  = max_hp;
            loop->auth_npc_cache[ci].prev_dead    = is_dead;
            loop->auth_npc_cache[ci].prev_ns      = now_ns;
            loop->auth_npc_cache[ci].last_seen_ns = now_ns;

            Se64CoopU0NpcEntry64 *en = &batch.entries[batch.count++];
            memset(en, 0, sizeof(*en));
            en->net_id               = s->form_id;
            en->state.proto_minor    = batch.proto_minor;
            en->state.sender_slot    = batch.sender_slot;
            en->state.tick           = batch.tick;
            en->state.sample_time_us = now_us;
            en->state.cell_form_id   = s->cell_form_id ? s->cell_form_id : local_pose->cell_form_id;
            uint8_t flags = 0u;
            if (local_pose->is_interior)                             flags |= SE64_COOP_U0_FLAG_IN_INTERIOR;
            if ((s->decoded_flags & SE64_WH_AFLAG_SNEAKING) != 0u)   flags |= SE64_COOP_U0_FLAG_SNEAKING;
            if ((s->decoded_flags & SE64_WH_AFLAG_SPRINTING) != 0u)  flags |= SE64_COOP_U0_FLAG_SPRINTING;
            if ((s->decoded_flags & SE64_WH_AFLAG_WEAPON_DRAWN) != 0u) flags |= SE64_COOP_U0_FLAG_WEAPON_DRAWN;
            if ((s->actor_state1 & UINT32_C(0x00000400)) != 0u)      flags |= SE64_COOP_U0_FLAG_SWIMMING;
            if (is_dead)                                             flags |= SE64_COOP_U0_FLAG_DEAD;
            en->state.flags   = flags;
            en->state.pos[0]  = s->pos[0];
            en->state.pos[1]  = s->pos[1];
            en->state.pos[2]  = s->pos[2];
            en->state.rot_z   = se64_coop_wrap_pi64(s->angle[2]);
            en->state.rot_x   = s->angle[0];
            float vxs = vx * 1.43f, vys = vy * 1.43f, vzs = vz * 1.43f;
            if (vxs > 32000.0f) vxs = 32000.0f; else if (vxs < -32000.0f) vxs = -32000.0f;
            if (vys > 32000.0f) vys = 32000.0f; else if (vys < -32000.0f) vys = -32000.0f;
            if (vzs > 32000.0f) vzs = 32000.0f; else if (vzs < -32000.0f) vzs = -32000.0f;
            en->state.vel_cms[0]  = (int16_t)vxs;
            en->state.vel_cms[1]  = (int16_t)vys;
            en->state.vel_cms[2]  = (int16_t)vzs;
            float sp_byte = spd * 0.5f;
            if (sp_byte < 0.0f) sp_byte = 0.0f;
            if (sp_byte > 255.0f) sp_byte = 255.0f;
            en->state.speed       = (uint8_t)(sp_byte + 0.5f);
            en->state.health_pct  = hp_pct;
            en->state.magicka_pct = 10000u;
            en->state.stamina_pct = 10000u;
        }

        if (batch.count > 0u) {
            if (se64_coop_cipc_send_npc_batch64(&loop->ipc, &batch) == SE64_COOP_CIPC_OK) {
                ++loop->auth_npc_batches_tx;
            }
        }
    }
}

/* Authority: broadcast WorldTime (GameHour, GameDaysPassed, TimeScale, Weather) every 5s or on jumps. */
static inline void se64_cloop_auth_world_time_tick_(
    Se64CoopClientLoop64 *loop, SeCpu *c, uint64_t now_ns
) {
    if (!loop || !c || !loop->hud.is_authority) return;
    if (!se64_coop_cipc_is_connected64(&loop->ipc)) return;
    if (loop->last_auth_wt_tx_ns != 0u && now_ns >= loop->last_auth_wt_tx_ns &&
        (now_ns - loop->last_auth_wt_tx_ns) < UINT64_C(1000000000)) { /* poll at most 1 Hz */
        return;
    }

    Se64WhCalendar64 cal;
    if (se64_wh_read_calendar64(c, &cal) != SE64_WH_OK) return;
    if (!isfinite(cal.game_hour) || cal.game_hour < 0.0f || cal.game_hour > 24.0f) return;
    uint32_t days = (isfinite(cal.days_passed) && cal.days_passed >= 0.0f) ? (uint32_t)cal.days_passed : 0u;
    float ts = (isfinite(cal.time_scale) && cal.time_scale >= 0.0f && cal.time_scale <= 1000.0f)
                   ? cal.time_scale : 20.0f;

    uint32_t weather_fid = 0u;
    uint64_t sky_va = 0u, w_va = 0u;
    if (se64_wh_try_load_u64(c, SE64_WH_VA_SKY, &sky_va) && sky_va &&
        se64_wh_try_load_u64(c, sky_va + SE64_WH_OFF_SKY_CURRENT_WEATHER, &w_va) && w_va) {
        (void)se64_wh_try_load_u32(c, w_va + SE64_WH_OFF_FORM_ID, &weather_fid);
    }

    int periodic = (!loop->has_auth_wt || loop->last_auth_wt_tx_ns == 0u ||
                    (now_ns >= loop->last_auth_wt_tx_ns &&
                     (now_ns - loop->last_auth_wt_tx_ns) >= UINT64_C(30000000000))); /* 30s periodic, immediate on jump/weather */
    float dh = fabsf(cal.game_hour - loop->last_auth_wt_hour);
    if (dh > 12.0f) dh = 24.0f - dh;
    int jumped = (loop->has_auth_wt && (dh > 0.25f || days != loop->last_auth_wt_days ||
                                        weather_fid != loop->last_auth_wt_weather));
    if (!periodic && !jumped) return;

    if (se64_coop_cipc_send_world_time64(&loop->ipc, cal.game_hour, days, ts, weather_fid) == SE64_COOP_CIPC_OK) {
        loop->has_auth_wt          = 1u;
        loop->last_auth_wt_hour    = cal.game_hour;
        loop->last_auth_wt_days    = days;
        loop->last_auth_wt_weather = weather_fid;
        loop->last_auth_wt_tx_ns   = now_ns;
        loop->hud.world_game_hour   = cal.game_hour;
        loop->hud.world_days_passed = days;
    }
}

/* Update tracked cell-ref baseline so remote/applied mutations never echo back on the next scan. */
static inline void se64_cloop_cell_ref_cache_update_(
    Se64CoopClientLoop64 *loop,
    uint32_t ref_fid,
    uint8_t enabled,
    uint8_t deleted,
    uint8_t lock_level,
    uint16_t open_state
) {
    if (!loop || ref_fid == 0u) return;
    for (uint32_t i = 0u; i < 128u; ++i) {
        if (loop->cell_ref_cache[i].used && loop->cell_ref_cache[i].ref_fid == ref_fid) {
            loop->cell_ref_cache[i].enabled    = enabled;
            loop->cell_ref_cache[i].deleted    = deleted;
            loop->cell_ref_cache[i].lock_level = lock_level;
            if (open_state >= 1u && open_state <= 4u) {
                loop->cell_ref_cache[i].open_state = open_state;
            }
            return;
        }
    }
}

/* Authority: scan TESDataHandler::formArrays[0x4D] (TESQuest*) at 0.5 Hz and broadcast stage advances. */
static inline void se64_cloop_auth_quest_tick_(
    Se64CoopClientLoop64 *loop, SeCpu *c, uint64_t now_ns
) {
    if (!loop || !c || !loop->hud.is_authority) return;
    if (!se64_coop_cipc_is_connected64(&loop->ipc)) return;
    if (loop->last_auth_quest_ns != 0u && now_ns >= loop->last_auth_quest_ns &&
        (now_ns - loop->last_auth_quest_ns) < UINT64_C(2000000000)) {
        return;
    }
    loop->last_auth_quest_ns = now_ns;

    uint64_t dh_va = 0u;
    if (!se64_wh_try_load_u64(c, SE64_WH_VA_TES_DATA_HANDLER, &dh_va) || !dh_va) return;

    uint64_t arr_va  = dh_va + SE64_COOP_OFF_DH_QUEST_ARRAY;
    uint64_t data_va = 0u;
    uint32_t size    = 0u;
    if (!se64_wh_try_load_u64(c, arr_va + SE64_WH_OFF_BSTARRAY_DATA, &data_va) || !data_va ||
        !se64_wh_try_load_u32(c, arr_va + SE64_WH_OFF_BSTARRAY_SIZE, &size) || size == 0u) {
        return;
    }
    if (size > 4096u) size = 4096u;

    for (uint32_t i = 0u; i < size; ++i) {
        uint64_t q_va = 0u;
        if (!se64_wh_try_load_u64(c, data_va + (uint64_t)i * 8u, &q_va) || !q_va) continue;
        if (q_va == loop->active.esp.qust_controller_va) continue;
        uint8_t ftype = 0u;
        if (!se64_wh_try_load_u8(c, q_va + SE64_WH_OFF_FORM_TYPE, &ftype) ||
            ftype != SE64_WH_FORMTYPE_QUST) {
            continue;
        }
        uint16_t qflags = 0u, cur_stage = 0u;
        uint32_t q_fid = 0u;
        if (!se64_wh_try_load_u16(c, q_va + SE64_WH_OFF_QUEST_FLAGS, &qflags) ||
            (qflags & SE64_WH_QUEST_FLAG_ENABLED) == 0u) {
            continue;
        }
        if (!se64_wh_try_load_u32(c, q_va + SE64_WH_OFF_FORM_ID, &q_fid) || q_fid == 0u ||
            !se64_wh_try_load_u16(c, q_va + SE64_WH_OFF_QUEST_CURRENT_STAGE, &cur_stage)) {
            continue;
        }

        int found = -1, free_idx = -1;
        for (int k = 0; k < 128; ++k) {
            if (loop->auth_quest_cache[k].used && loop->auth_quest_cache[k].quest_fid == q_fid) {
                found = k;
                break;
            }
            if (!loop->auth_quest_cache[k].used && free_idx < 0) free_idx = k;
        }

        if (found >= 0) {
            if (cur_stage > loop->auth_quest_cache[found].last_stage) {
                loop->auth_quest_cache[found].last_stage = cur_stage;
                if (loop->auth_quest_seeded) {
                    if (se64_coop_cipc_send_quest_stage64(&loop->ipc, q_fid, 0u, cur_stage) == SE64_COOP_CIPC_OK) {
                        ++loop->auth_quests_tx;
                        loop->hud.last_quest_form_id = q_fid;
                        loop->hud.last_quest_stage   = cur_stage;
                    }
                }
            }
        } else if (free_idx >= 0) {
            loop->auth_quest_cache[free_idx].used       = 1u;
            loop->auth_quest_cache[free_idx].quest_fid  = q_fid;
            loop->auth_quest_cache[free_idx].last_stage = cur_stage;
            if (loop->auth_quest_seeded && cur_stage > 0u) {
                if (se64_coop_cipc_send_quest_stage64(&loop->ipc, q_fid, 0u, cur_stage) == SE64_COOP_CIPC_OK) {
                    ++loop->auth_quests_tx;
                    loop->hud.last_quest_form_id = q_fid;
                    loop->hud.last_quest_stage   = cur_stage;
                }
            }
        }
    }
    loop->auth_quest_seeded = 1u;
}

/* Authority & Guest: scan current cell's BSTSet<NiPointer<TESObjectREFR>> (+0x90) at 2 Hz
 * for nearby doors, locks, activators & world pickups within 2500u.
 * Authority broadcasts RefState deltas; Guest sends ActivateRequest / PickupRequest. */
static inline void se64_cloop_cell_refs_tick_(
    Se64CoopClientLoop64 *loop, SeCpu *c, const Se64WhPlayerPose64 *local_pose, uint64_t now_ns
) {
    if (!loop || !c || !local_pose || !local_pose->parent_cell_va) return;
    if (!se64_coop_cipc_is_connected64(&loop->ipc)) return;
    if (loop->last_cell_ref_ns != 0u && now_ns >= loop->last_cell_ref_ns &&
        (now_ns - loop->last_cell_ref_ns) < UINT64_C(500000000)) {
        return;
    }
    loop->last_cell_ref_ns = now_ns;

    uint64_t cell_va = local_pose->parent_cell_va;
    if (loop->cell_ref_cached_cell_va != cell_va) {
        memset(loop->cell_ref_cache, 0, sizeof(loop->cell_ref_cache));
        loop->cell_ref_cached_cell_va = cell_va;
        loop->cell_ref_seeded         = 0u;
    }

    uint32_t lock_val = 0u, cap = 0u;
    uint64_t entries_va = 0u;
    if (!se64_wh_try_load_u32(c, cell_va + SE64_WH_OFF_CELL_REF_LOCK, &lock_val) || lock_val != 0u) {
        return;
    }
    if (!se64_wh_try_load_u32(c, cell_va + SE64_COOP_OFF_CELL_REFS_CAP, &cap) ||
        !se64_wh_try_load_u64(c, cell_va + SE64_COOP_OFF_CELL_REFS_DATA, &entries_va) ||
        !entries_va || cap == 0u || cap > 16384u) {
        return;
    }

    uint32_t matched = 0u;
    for (uint32_t i = 0u; i < cap && matched < 128u; ++i) {
        uint64_t slot_va = entries_va + (uint64_t)i * 16u;
        uint64_t next_va = 0u, refr_va = 0u;
        if (!se64_wh_try_load_u64(c, slot_va + 8u, &next_va) || next_va == 0u) continue;
        if (!se64_wh_try_load_u64(c, slot_va + 0u, &refr_va) || refr_va == 0u) continue;

        uint8_t ftype = 0u;
        if (!se64_wh_try_load_u8(c, refr_va + SE64_WH_OFF_FORM_TYPE, &ftype) ||
            ftype != SE64_WH_FORMTYPE_REFR) {
            continue;
        }
        float rpos[3] = { 0.0f, 0.0f, 0.0f };
        if (!se64_wh_try_load_f32(c, refr_va + SE64_WH_OFF_REFR_POSITION + 0u, &rpos[0]) ||
            !se64_wh_try_load_f32(c, refr_va + SE64_WH_OFF_REFR_POSITION + 4u, &rpos[1]) ||
            !se64_wh_try_load_f32(c, refr_va + SE64_WH_OFF_REFR_POSITION + 8u, &rpos[2])) {
            continue;
        }
        float dx = rpos[0] - local_pose->pos[0];
        float dy = rpos[1] - local_pose->pos[1];
        float dz = rpos[2] - local_pose->pos[2];
        float dsq = dx * dx + dy * dy + dz * dz;
        if (!isfinite(dsq) || dsq > 6250000.0f) continue; /* > 2500u */

        uint64_t base_va = 0u;
        uint8_t  btype   = 0u;
        uint32_t ref_fid = 0u;
        if (!se64_wh_try_load_u64(c, refr_va + SE64_WH_OFF_REFR_BASE_FORM, &base_va) || !base_va ||
            !se64_wh_try_load_u8(c, base_va + SE64_WH_OFF_FORM_TYPE, &btype) ||
            !se64_act_is_syncable_ref_base_type_(btype) ||
            !se64_wh_try_load_u32(c, refr_va + SE64_WH_OFF_FORM_ID, &ref_fid) ||
            ref_fid == 0u || (ref_fid >> 24) == 0xffu) {
            continue;
        }

        uint8_t  en = 0u, del = 0u, lock_lvl = 0u;
        uint16_t os = 0u;
        if (se64_coop_active_read_ref_state64(c, refr_va, btype, &en, &del, &lock_lvl, &os, rpos) != SE64_WH_OK) {
            continue;
        }
        ++matched;

        int found = -1, free_idx = -1;
        for (int k = 0; k < 128; ++k) {
            if (loop->cell_ref_cache[k].used && loop->cell_ref_cache[k].ref_fid == ref_fid) {
                found = k;
                break;
            }
            if (!loop->cell_ref_cache[k].used && free_idx < 0) free_idx = k;
        }

        if (found >= 0) {
            uint8_t  prev_en   = loop->cell_ref_cache[found].enabled;
            uint8_t  prev_del  = loop->cell_ref_cache[found].deleted;
            uint8_t  prev_lck  = loop->cell_ref_cache[found].lock_level;
            uint16_t prev_os   = loop->cell_ref_cache[found].open_state;

            int open_chg = ((btype == 0x1du || btype == 0x18u) &&
                            os >= 1u && os <= 4u && prev_os >= 1u && prev_os <= 4u &&
                            ((os <= 2u) != (prev_os <= 2u)));
            int lock_chg = ((btype == 0x1du || btype == 0x1cu) &&
                            ((lock_lvl > 0u) != (prev_lck > 0u)));
            int vis_chg  = (en != prev_en || del != prev_del);

            if (open_chg || lock_chg || vis_chg) {
                loop->cell_ref_cache[found].enabled    = en;
                loop->cell_ref_cache[found].deleted    = del;
                loop->cell_ref_cache[found].lock_level = lock_lvl;
                if (os >= 1u && os <= 4u) loop->cell_ref_cache[found].open_state = os;

                if (loop->cell_ref_seeded) {
                    if (loop->hud.is_authority) {
                        if (se64_coop_cipc_send_ref_state64(
                                &loop->ipc, ref_fid, 0u, en, del, lock_lvl, os, rpos
                            ) == SE64_COOP_CIPC_OK) {
                            ++loop->auth_refs_tx;
                        }
                    } else {
                        if (se64_act_is_pickupable_base_type_(btype) &&
                            ((prev_en && !en) || (!prev_del && del))) {
                            if (se64_coop_cipc_send_pickup_request64(&loop->ipc, ref_fid, 0u) == SE64_COOP_CIPC_OK) {
                                ++loop->guest_ref_reqs_tx;
                            }
                        } else if (lock_chg && lock_lvl == 0u) {
                            if (se64_coop_cipc_send_activate_request64(&loop->ipc, ref_fid, 0u, 3u) == SE64_COOP_CIPC_OK) {
                                ++loop->guest_ref_reqs_tx;
                            }
                        } else if (open_chg) {
                            uint32_t kind = (os <= 2u) ? 1u : 2u;
                            if (se64_coop_cipc_send_activate_request64(&loop->ipc, ref_fid, 0u, kind) == SE64_COOP_CIPC_OK) {
                                ++loop->guest_ref_reqs_tx;
                            }
                        }
                    }
                }
            }
        } else if (free_idx >= 0) {
            loop->cell_ref_cache[free_idx].used       = 1u;
            loop->cell_ref_cache[free_idx].base_type  = btype;
            loop->cell_ref_cache[free_idx].ref_fid    = ref_fid;
            loop->cell_ref_cache[free_idx].enabled    = en;
            loop->cell_ref_cache[free_idx].deleted    = del;
            loop->cell_ref_cache[free_idx].lock_level = lock_lvl;
            loop->cell_ref_cache[free_idx].open_state = os;
        }
    }
    loop->cell_ref_seeded = 1u;
}

/* Adjust open_cont snapshot baseline when applying a remote ContainerDelta so we never echo it. */
static inline void se64_cloop_open_cont_adjust_snap_(
    Se64CoopClientLoop64 *loop,
    uint32_t container_fid,
    const Se64CoopContainerItemDelta64 *items,
    uint8_t item_count
) {
    if (!loop || !loop->open_cont.active || loop->open_cont.container_fid != container_fid) return;
    for (uint8_t i = 0u; i < item_count; ++i) {
        uint32_t ifid = items[i].item_form_id;
        int32_t  d    = items[i].delta;
        if (!ifid || d == 0) continue;
        int found = -1;
        for (uint32_t k = 0u; k < loop->open_cont.snap_count; ++k) {
            if (loop->open_cont.snap_fids[k] == ifid) { found = (int)k; break; }
        }
        if (found >= 0) {
            loop->open_cont.snap_cnts[found] += d;
        } else if (loop->open_cont.snap_count < 64u) {
            uint32_t idx = loop->open_cont.snap_count++;
            loop->open_cont.snap_fids[idx] = ifid;
            loop->open_cont.snap_cnts[idx] = d;
        }
    }
}

/* Compute signed diffs between open_cont snapshot and live ExtraContainerChanges -> emit ContainerDelta. */
static inline void se64_cloop_open_cont_diff_and_send_(Se64CoopClientLoop64 *loop, SeCpu *c) {
    if (!loop || !c || !loop->open_cont.active || !loop->open_cont.container_va) return;
    uint32_t cur_fids[64];
    int32_t  cur_cnts[64];
    uint32_t cur_n = 0u;
    if (se64_coop_active_read_container_inv64(c, loop->open_cont.container_va, cur_fids, cur_cnts, &cur_n) != SE64_WH_OK) {
        return;
    }

    Se64CoopContainerItemDelta64 deltas[SE64_COOP_CIPC_MAX_CONT_DELTAS];
    uint8_t nd = 0u;

    for (uint32_t i = 0u; i < cur_n && nd < SE64_COOP_CIPC_MAX_CONT_DELTAS; ++i) {
        int32_t prev = 0;
        for (uint32_t k = 0u; k < loop->open_cont.snap_count; ++k) {
            if (loop->open_cont.snap_fids[k] == cur_fids[i]) { prev = loop->open_cont.snap_cnts[k]; break; }
        }
        int32_t diff = cur_cnts[i] - prev;
        if (diff != 0) {
            deltas[nd].item_form_id      = cur_fids[i];
            deltas[nd].item_plugin_index = 0u;
            deltas[nd].delta             = diff;
            ++nd;
        }
    }
    for (uint32_t k = 0u; k < loop->open_cont.snap_count && nd < SE64_COOP_CIPC_MAX_CONT_DELTAS; ++k) {
        if (loop->open_cont.snap_cnts[k] == 0) continue;
        int present = 0;
        for (uint32_t i = 0u; i < cur_n; ++i) {
            if (cur_fids[i] == loop->open_cont.snap_fids[k]) { present = 1; break; }
        }
        if (!present) {
            deltas[nd].item_form_id      = loop->open_cont.snap_fids[k];
            deltas[nd].item_plugin_index = 0u;
            deltas[nd].delta             = -loop->open_cont.snap_cnts[k];
            ++nd;
        }
    }

    if (nd > 0u) {
        loop->open_cont.snap_count = cur_n;
        if (cur_n > 0u) {
            memcpy(loop->open_cont.snap_fids, cur_fids, cur_n * sizeof(uint32_t));
            memcpy(loop->open_cont.snap_cnts, cur_cnts, cur_n * sizeof(int32_t));
        }
        if (se64_coop_cipc_send_container_delta64(
                &loop->ipc, loop->open_cont.container_fid, 0u, 0u, deltas, nd
            ) == SE64_COOP_CIPC_OK) {
            ++loop->cont_deltas_tx;
        }
    }
}

/* Monitor Skyrim SE ContainerMenu (g_targetRefHandle @ 0x1431ae2a0) at 5 Hz for live chest/corpse looting. */
static inline void se64_cloop_container_menu_tick_(
    Se64CoopClientLoop64 *loop, SeCpu *c, const Se64WhPlayerPose64 *local_pose, uint64_t now_ns
) {
    if (!loop || !c || !local_pose) return;
    if (!se64_coop_cipc_is_connected64(&loop->ipc)) return;
    if (loop->open_cont.last_poll_ns != 0u && now_ns >= loop->open_cont.last_poll_ns &&
        (now_ns - loop->open_cont.last_poll_ns) < UINT64_C(200000000)) {
        return;
    }
    loop->open_cont.last_poll_ns = now_ns;

    int is_open = se64_act_is_menu_open_(c, "ContainerMenu");
    if (!is_open) {
        if (loop->open_cont.active) {
            se64_cloop_open_cont_diff_and_send_(loop, c);
            (void)se64_coop_cipc_send_container_close64(&loop->ipc, loop->open_cont.container_fid, 0u);
            memset(&loop->open_cont, 0, sizeof(loop->open_cont));
            loop->open_cont.last_poll_ns = now_ns;
        }
        return;
    }

    uint32_t handle = 0u;
    uint64_t refr_va = 0u;
    if (!se64_wh_try_load_u32(c, SE64_COOP_VA_CONTAINER_TARGET_H, &handle) || handle == 0u ||
        se64_wh_resolve_handle64(c, handle, &refr_va) != SE64_WH_OK || !refr_va) {
        return;
    }
    uint32_t cfid = 0u;
    uint8_t  ftype = 0u;
    if (!se64_wh_try_load_u32(c, refr_va + SE64_WH_OFF_FORM_ID, &cfid) ||
        !se64_wh_try_load_u8(c, refr_va + SE64_WH_OFF_FORM_TYPE, &ftype) ||
        cfid == 0u || cfid == UINT32_C(0x00000014) || (cfid >> 24) == 0xffu ||
        (ftype != SE64_WH_FORMTYPE_REFR && ftype != SE64_WH_FORMTYPE_ACHR) ||
        refr_va == local_pose->player_va ||
        se64_act_is_own_puppet_(&loop->active, refr_va, cfid)) {
        return;
    }

    if (!loop->open_cont.active || loop->open_cont.container_fid != cfid) {
        if (loop->open_cont.active) {
            se64_cloop_open_cont_diff_and_send_(loop, c);
            (void)se64_coop_cipc_send_container_close64(&loop->ipc, loop->open_cont.container_fid, 0u);
        }
        memset(&loop->open_cont, 0, sizeof(loop->open_cont));
        loop->open_cont.active        = 1u;
        loop->open_cont.container_fid = cfid;
        loop->open_cont.container_va  = refr_va;
        loop->open_cont.last_poll_ns  = now_ns;
        (void)se64_coop_active_read_container_inv64(
            c, refr_va, loop->open_cont.snap_fids, loop->open_cont.snap_cnts, &loop->open_cont.snap_count
        );
        (void)se64_coop_cipc_send_container_open64(&loop->ipc, cfid, 0u);
    } else {
        se64_cloop_open_cont_diff_and_send_(loop, c);
    }
}

/* Find the best-aimed living NPC within 3000 units in a tight forward cone (dot > 0.90). */
static inline uint32_t se64_cloop_find_aimed_npc_fid_(
    const Se64CoopClientLoop64 *loop, SeCpu *c, const Se64WhPlayerPose64 *pose
) {
    if (!loop || !c || !pose) return 0u;
    Se64WhActorSnap64 snaps[48];
    uint32_t n_snaps = 0u;
    if (se64_wh_read_active_actors64(c, snaps, 48u, &n_snaps, 0) != SE64_WH_OK || n_snaps == 0u) {
        return 0u;
    }
    float fx = sinf(pose->angle[2]);
    float fy = cosf(pose->angle[2]);
    float best_score = 0.90f;
    uint32_t best_fid = 0u;
    for (uint32_t i = 0u; i < n_snaps; ++i) {
        const Se64WhActorSnap64 *s = &snaps[i];
        if (!s->actor_va || s->form_id == 0u || s->form_id == UINT32_C(0x14)) continue;
        if (s->actor_va == pose->player_va) continue;
        if (se64_act_is_own_puppet_(&loop->active, s->actor_va, s->form_id)) continue;
        uint8_t ls = (uint8_t)((s->actor_state1 & SE64_WH_AS1_LIFESTATE_MASK) >> 21);
        if (ls == SE64_COOP_LIFE_DEAD || ls == SE64_COOP_LIFE_DYING) continue;
        float dx = s->pos[0] - pose->pos[0];
        float dy = s->pos[1] - pose->pos[1];
        float dz = s->pos[2] - pose->pos[2];
        float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < 100.0f || d2 > 3000.0f * 3000.0f) continue;
        float hlen = sqrtf(dx * dx + dy * dy);
        if (hlen < 1.0f) continue;
        float dot = (dx * fx + dy * fy) / hlen;
        if (dot > best_score) {
            best_score = dot;
            best_fid   = s->form_id;
        }
    }
    return best_fid;
}

/* Authority: cleanly despawn puppets, trigger native BGSSaveLoadManager::Save_Impl, and upload .ess. */
static inline void se64_cloop_checkpoint_save_tick_(Se64CoopClientLoop64 *loop, SeCpu *c, uint64_t now_ns) {
    if (!loop || !c || !loop->hud.is_authority) return;
    /* Wave 24: Periodic persistent-world auto-checkpoint (default 300 s, env SE64_COOP_AUTO_CKPT_S, 0=off)
     * so solo or group progress on the 24/7 Unraid server is persisted automatically. */
    if (!loop->checkpoint_save_requested && loop->hud.welcomed && loop->active.enabled &&
        loop->has_local_pose && !loop->revive.local_downed && now_ns > 0u &&
        !loop->active.skip_pins_for_synthetic_test) {
        if (loop->auto_ckpt_interval_ns == 0u) {
            const char *ev_iv = getenv("SE64_COOP_AUTO_CKPT_S");
            unsigned long sec = 300ul;
            if (ev_iv && ev_iv[0] != '\0') {
                sec = strtoul(ev_iv, NULL, 10);
            }
            loop->auto_ckpt_interval_ns = (sec == 0ul) ? UINT64_MAX : ((uint64_t)sec * UINT64_C(1000000000));
            loop->last_auto_ckpt_ns = now_ns;
        }
        if (loop->auto_ckpt_interval_ns != UINT64_MAX &&
            now_ns >= loop->last_auto_ckpt_ns &&
            (now_ns - loop->last_auto_ckpt_ns) >= loop->auto_ckpt_interval_ns) {
            loop->last_auto_ckpt_ns = now_ns;
            loop->checkpoint_save_requested = 1u;
        }
    }
    if (!loop->checkpoint_save_requested) return;
    loop->checkpoint_save_requested = 0u;
    if (now_ns > 0u) loop->last_auto_ckpt_ns = now_ns;
    if (!se64_coop_cipc_is_connected64(&loop->ipc)) return;
    if (!loop->active.pins_ok && se64_coop_active_verify_pins64(&loop->active, c) != SE64_COOP_ACT_OK) {
        return;
    }

    /* 1. Despawn all remote puppets first so the saved .ess never contains puppet copies! */
    (void)se64_coop_active_despawn_all_for_save64(&loop->active, c);

    /* 2. Invoke native Skyrim SE Save_Impl("se64_coop_ckpt"). */
    uint8_t save_ok = 0u;
    int rc = se64_coop_call_save_game(c, "se64_coop_ckpt", &save_ok);
    if (rc != SE64_WH_OK || !save_ok) {
        se64_cloop_push_chat_hud_(&loop->hud, 0u, 0u, "Welt",
                                  "Checkpoint konnte gerade nicht gespeichert werden");
        loop->shm_dirty = 1u;
        return;
    }
    ++loop->active.stats.checkpoints_saved;

    /* 3. Resolve saved .ess file path under SE64_SAVES_DIR (or standard GOG saves fallback). */
    const char *sdir = getenv("SE64_SAVES_DIR");
    if (!sdir || sdir[0] == '\0') {
        sdir = "./Documents/My Games/Skyrim Special Edition GOG/Saves";
    }
    char full_path[SE64_COOP_CIPC_MAX_PATH];
    int plen = snprintf(full_path, sizeof(full_path), "%s/se64_coop_ckpt.ess", sdir);
    if (plen <= 0 || (size_t)plen >= sizeof(full_path)) return;

    struct stat st;
    if (stat(full_path, &st) != 0 || st.st_size < 64) {
        se64_cloop_push_chat_hud_(&loop->hud, 0u, 0u, "Welt",
                                  "Checkpoint-Datei nicht gefunden");
        loop->shm_dirty = 1u;
        return;
    }

    float ghour = 12.0f;
    uint32_t gdays = 0u;
    Se64WhCalendar64 cal;
    if (se64_wh_read_calendar64(c, &cal) == SE64_WH_OK &&
        isfinite(cal.game_hour) && cal.game_hour >= 0.0f && cal.game_hour <= 24.0f) {
        ghour = cal.game_hour;
        gdays = (isfinite(cal.days_passed) && cal.days_passed >= 0.0f)
                    ? (uint32_t)cal.days_passed : 0u;
    }
    if (se64_coop_cipc_send_snapshot_upload64(&loop->ipc, ghour, gdays, full_path) == SE64_COOP_CIPC_OK) {
        ++loop->checkpoints_uploaded;
        se64_cloop_push_chat_hud_(&loop->hud, 0u, 0u, "Welt",
                                  "Checkpoint wird zum Server hochgeladen...");
        loop->shm_dirty = 1u;
    }
}

/* Main Present-tick entry point (runs under main guest turn; 0 syscalls when disabled). */
static inline int se64_coop_client_on_present64(Se64CoopClientLoop64 *loop,
                                                SeCpu *c,
                                                uint64_t now_ns) {
    if (!loop) return SE64_COOP_CLOOP_ERR_ARG;
    if (!loop->enabled) return SE64_COOP_CLOOP_OK; /* Fast-path: 0 syscalls, 0 overhead */

    ++loop->present_calls;

    /* 1. Fail-closed 52-pin PE verification on first armed Present tick. */
    if (!loop->pins_checked) {
        loop->pins_checked = 1u;
        if (loop->skip_pins_for_synthetic_test) {
            loop->pins_ok = 1u;
        } else {
            size_t fail_idx = 0u;
            int prc = loop->custom_pins
                          ? se64_wh_verify_pin_table64(c, loop->custom_pins,
                                                       loop->custom_pin_count, &fail_idx)
                          : se64_wh_verify_pins64(c, &fail_idx);
            if (prc != SE64_WH_OK) {
                loop->pins_ok          = 0u;
                loop->pin_failed       = 1u;
                loop->pin_failed_index = fail_idx;
                loop->enabled          = 0u;
                loop->hud.enabled      = 0u;
                loop->hud.pins_verified = 0u;
                return SE64_COOP_CLOOP_ERR_PIN_MISMATCH;
            }
            loop->pins_ok = 1u;
        }
        loop->hud.pins_verified = 1u;
    }

    /* 2. Lazy IPC socket connection after pins pass. */
    if (!loop->ipc_initialized && loop->cfg.socket_path[0] != '\0') {
        if (se64_coop_cipc_init_path64(&loop->ipc, loop->cfg.socket_path) == SE64_COOP_CIPC_OK) {
            loop->ipc_initialized = 1u;
        }
    }

    uint64_t now_us = now_ns / UINT64_C(1000);

    /* 3. Poll IPC (non-blocking connect, flush TX, receive S2C events) and send Hello. */
    if (loop->ipc_initialized) {
        (void)se64_coop_cipc_poll64(&loop->ipc);
        se64_cloop_send_hello_if_needed_(loop);
        Se64CoopClientEvent64 ev;
        while (se64_coop_cipc_pop_event64(&loop->ipc, &ev)) {
            se64_cloop_handle_event_(loop, &ev, now_us);
        }
    }

    /* 3b. Drain pending UI commands from coop-cmd.shm (if mapped). */
    se64_cloop_shm_drain_cmds_(loop);

    /* 4. Read local player pose safely via 52-pin offsets & stream adaptive PlayerState. */
    Se64WhPlayerPose64 pose;
    if (c && se64_wh_read_player_pose64(c, &pose) == SE64_WH_OK) {
        int finite_ok = isfinite(pose.pos[0]) && isfinite(pose.pos[1]) && isfinite(pose.pos[2]) &&
                        isfinite(pose.angle[0]) && isfinite(pose.angle[2]) &&
                        fabsf(pose.pos[0]) <= SE64_COOP_INTERP_MAX_COORD &&
                        fabsf(pose.pos[1]) <= SE64_COOP_INTERP_MAX_COORD &&
                        fabsf(pose.pos[2]) <= SE64_COOP_INTERP_MAX_COORD;
        if (finite_ok) {
            float vx_u = 0.0f, vy_u = 0.0f, vz_u = 0.0f;
            float speed_u = 0.0f;
            int moved_now = 0;

            if (loop->has_local_pose) {
                float dsq = se64_coop_dist3_sq64(loop->last_pos, pose.pos);
                float dr  = fabsf(se64_coop_wrap_pi64(pose.angle[2] - loop->last_rot_z));
                if (dsq > SE64_COOP_ADAPT_MOVE_EPS_U * SE64_COOP_ADAPT_MOVE_EPS_U ||
                    dr > SE64_COOP_ADAPT_ROT_EPS_RAD) {
                    moved_now = 1;
                    loop->last_move_ns = now_ns;
                }
                if (now_ns > loop->last_pose_ns && pose.cell_form_id == loop->last_cell_form_id) {
                    float dt_s = (float)(now_ns - loop->last_pose_ns) * 1.0e-9f;
                    if (dt_s > 1.0e-4f && dt_s < 5.0f) {
                        vx_u = (pose.pos[0] - loop->last_pos[0]) / dt_s;
                        vy_u = (pose.pos[1] - loop->last_pos[1]) / dt_s;
                        vz_u = (pose.pos[2] - loop->last_pos[2]) / dt_s;
                        speed_u = sqrtf(vx_u * vx_u + vy_u * vy_u + vz_u * vz_u);
                    }
                }
                /* Emit CellChange on cell transition (sets via_load_door=1 on interior/exterior boundary -> JoinGroupOffer). */
                if (pose.cell_form_id != 0u && pose.cell_form_id != loop->last_cell_form_id &&
                    loop->ipc_initialized && se64_coop_cipc_is_connected64(&loop->ipc)) {
                    uint8_t via_door = (pose.is_interior != loop->last_is_interior || pose.is_interior) ? 1u : 0u;
                    (void)se64_coop_cipc_send_cell_change64(
                        &loop->ipc, pose.cell_form_id, 0u, pose.pos, pose.angle[2], via_door, 0u, 0u);
                }
            }

            int bleeding = (pose.decoded_flags & SE64_WH_AFLAG_BLEEDING_OUT) ? 1 : 0;
            uint16_t hp = se64_cloop_read_av_pct_(c, pose.player_va, SE64_WH_OFF_ACTOR_AVMOD_HEALTH, bleeding);
            uint16_t mp = se64_cloop_read_av_pct_(c, pose.player_va, SE64_WH_OFF_ACTOR_AVMOD_MAGICKA, 0);
            uint16_t sp = se64_cloop_read_av_pct_(c, pose.player_va, SE64_WH_OFF_ACTOR_AVMOD_STAMINA, 0);

            loop->has_local_pose    = 1u;
            loop->last_is_interior  = pose.is_interior ? 1u : 0u;
            loop->last_cell_form_id = pose.cell_form_id;
            memcpy(loop->last_pos, pose.pos, sizeof(loop->last_pos));
            loop->last_rot_z        = pose.angle[2];
            loop->last_pose_ns      = now_ns;
            loop->last_wh_pose      = pose;
            loop->last_health_pct   = hp;
            loop->last_magicka_pct  = mp;
            loop->last_stamina_pct  = sp;

            uint8_t prev_hz = loop->hud.current_send_hz;
            uint8_t target_hz = se64_cloop_select_send_hz_(loop, pose.decoded_flags,
                                                           speed_u, moved_now, now_ns);
            loop->hud.current_send_hz = target_hz;
            uint64_t interval_ns = UINT64_C(1000000000) / (uint64_t)(target_hz ? target_hz : 10u);
            int motion_onset = (moved_now && prev_hz <= (uint8_t)SE64_COOP_ADAPT_IDLE_HZ);

            if (pose.cell_form_id != 0u &&
                loop->ipc_initialized && se64_coop_cipc_is_connected64(&loop->ipc) &&
                (loop->last_state_tx_ns == 0u || motion_onset ||
                 (now_ns >= loop->last_state_tx_ns && (now_ns - loop->last_state_tx_ns) >= interval_ns))) {
                Se64CoopU0PlayerState64 ps;
                memset(&ps, 0, sizeof(ps));
                ps.proto_minor    = (uint8_t)SE64_COOP_CIPC_PROTO_MINOR;
                ps.sender_slot    = loop->hud.local_slot;
                ps.tick           = ++loop->state_tick;
                ps.sample_time_us = now_us; /* Monotonic sender capture clock; receiver PlaybackClock cancels skew */
                ps.cell_form_id   = pose.cell_form_id;
                if (pose.is_interior)                                  ps.flags |= (uint8_t)SE64_COOP_U0_FLAG_IN_INTERIOR;
                if (pose.decoded_flags & SE64_WH_AFLAG_SNEAKING)       ps.flags |= (uint8_t)SE64_COOP_U0_FLAG_SNEAKING;
                if (pose.decoded_flags & SE64_WH_AFLAG_SPRINTING)      ps.flags |= (uint8_t)SE64_COOP_U0_FLAG_SPRINTING;
                if (pose.decoded_flags & SE64_WH_AFLAG_WEAPON_DRAWN)   ps.flags |= (uint8_t)SE64_COOP_U0_FLAG_WEAPON_DRAWN;
                if (pose.decoded_flags & SE64_WH_AFLAG_BLEEDING_OUT)   ps.flags |= (uint8_t)SE64_COOP_U0_FLAG_DEAD;
                if (loop->bg3.local_in_dialogue)                       ps.flags |= (uint8_t)SE64_COOP_U0_FLAG_IN_DIALOGUE;
                memcpy(ps.pos, pose.pos, sizeof(ps.pos));
                ps.rot_z = pose.angle[2];
                ps.rot_x = pose.angle[0];

                float vc[3] = {
                    vx_u * SE64_COOP_UNITS_TO_CMS,
                    vy_u * SE64_COOP_UNITS_TO_CMS,
                    vz_u * SE64_COOP_UNITS_TO_CMS
                };
                for (unsigned i = 0u; i < 3u; ++i) {
                    if (vc[i] > 32767.0f)  vc[i] = 32767.0f;
                    if (vc[i] < -32767.0f) vc[i] = -32767.0f;
                    ps.vel_cms[i] = (int16_t)vc[i];
                }
                float spd_q = speed_u * 0.5f;
                if (spd_q > 255.0f) spd_q = 255.0f;
                ps.speed       = (uint8_t)spd_q;
                ps.health_pct  = hp;
                ps.magicka_pct = mp;
                ps.stamina_pct = sp;

                if (c->dispatch && se64_cloop_pvis_ready_(loop, c)) {
                    uint16_t prev_bmask = loop->local_anim_tracker.initialized
                                              ? loop->local_anim_tracker.prev_bool_mask : 0u;
                    uint16_t prev_seq   = loop->local_anim_tracker.event_seq;
                    Se64CoopLocalAnimSample64 asmp;
                    if (se64_coop_pvis_sample_local_anim64(
                            c, pose.player_va, &pose, &loop->local_anim_tracker, &asmp
                        ) == SE64_WH_OK) {
                        uint8_t av_idx[SE64_COOP_MAX_ANIM_VARS];
                        uint16_t av_val[SE64_COOP_MAX_ANIM_VARS];
                        uint8_t n_av = se64_coop_pvis_pack_anim_vars64(&asmp, av_idx, av_val);
                        ps.n_anim_vars = n_av;
                        for (uint8_t k = 0u; k < n_av; ++k) {
                            ps.anim_vars[k].index = av_idx[k];
                            ps.anim_vars[k].value = av_val[k];
                        }
                        if (loop->hud.welcomed && asmp.event_seq != prev_seq &&
                            asmp.last_event_id != SE64_COOP_AEVT_NONE) {
                            (void)se64_coop_cipc_send_anim_event64(
                                &loop->ipc, loop->hud.local_player_id,
                                (uint32_t)asmp.last_event_id, (uint32_t)asmp.event_seq,
                                0u, ps.tick
                            );
                        }
                        if (loop->hud.welcomed && loop->has_local_eq) {
                            int chg_l  = ((asmp.bool_mask & SE64_COOP_ABOOL_CAST_LEFT) !=
                                          (prev_bmask & SE64_COOP_ABOOL_CAST_LEFT));
                            int chg_r  = ((asmp.bool_mask & SE64_COOP_ABOOL_CAST_RIGHT) !=
                                          (prev_bmask & SE64_COOP_ABOOL_CAST_RIGHT));
                            int chg_sh = ((asmp.bool_mask & SE64_COOP_ABOOL_SHOUTING) !=
                                          (prev_bmask & SE64_COOP_ABOOL_SHOUTING)) &&
                                         loop->local_eq.shout_form_id != 0u;
                            int is_bow = (asmp.right_hand_type == 7u || asmp.right_hand_type == 12u);
                            int chg_bw = is_bow && ((asmp.bool_mask & SE64_COOP_ABOOL_ATTACKING) !=
                                                    (prev_bmask & SE64_COOP_ABOOL_ATTACKING));
                            uint32_t aimed_tid = (chg_l || chg_r || chg_sh || chg_bw)
                                                     ? se64_cloop_find_aimed_npc_fid_(loop, c, &pose)
                                                     : 0u;
                            if (chg_l) {
                                uint32_t ph = (asmp.bool_mask & SE64_COOP_ABOOL_CAST_LEFT) ? 0u : 1u;
                                if (se64_coop_cipc_send_spell_cast64(
                                        &loop->ipc, loop->hud.local_player_id,
                                        loop->local_eq.left_form_id, 0u, ph,
                                        pose.pos[0], pose.pos[1], pose.pos[2], aimed_tid, ps.tick
                                    ) == SE64_COOP_CIPC_OK && ph == 1u) {
                                    ++loop->spells_sent;
                                }
                            }
                            if (chg_r) {
                                uint32_t ph = (asmp.bool_mask & SE64_COOP_ABOOL_CAST_RIGHT) ? 0u : 1u;
                                if (se64_coop_cipc_send_spell_cast64(
                                        &loop->ipc, loop->hud.local_player_id,
                                        loop->local_eq.right_form_id, 1u, ph,
                                        pose.pos[0], pose.pos[1], pose.pos[2], aimed_tid, ps.tick
                                    ) == SE64_COOP_CIPC_OK && ph == 1u) {
                                    ++loop->spells_sent;
                                }
                            }
                            if (chg_sh) {
                                uint32_t ph = (asmp.bool_mask & SE64_COOP_ABOOL_SHOUTING) ? 0u : 1u;
                                if (se64_coop_cipc_send_spell_cast64(
                                        &loop->ipc, loop->hud.local_player_id,
                                        loop->local_eq.shout_form_id, 3u, ph,
                                        pose.pos[0], pose.pos[1], pose.pos[2], aimed_tid, ps.tick
                                    ) == SE64_COOP_CIPC_OK && ph == 1u) {
                                    ++loop->spells_sent;
                                }
                            }
                            if (chg_bw) {
                                uint32_t ph = (asmp.bool_mask & SE64_COOP_ABOOL_ATTACKING) ? 0u : 1u;
                                if (se64_coop_cipc_send_spell_cast64(
                                        &loop->ipc, loop->hud.local_player_id,
                                        loop->local_eq.ammo_form_id, 2u, ph,
                                        pose.pos[0], pose.pos[1], pose.pos[2], aimed_tid, ps.tick
                                    ) == SE64_COOP_CIPC_OK && ph == 1u) {
                                    ++loop->arrows_sent;
                                }
                            }
                        }
                    }
                }

                if (se64_coop_cipc_send_player_state64(&loop->ipc, &ps) == SE64_COOP_CIPC_OK) {
                    loop->last_state_tx_ns = now_ns;
                    ++loop->hud.state_tx;
                }
            }
            se64_cloop_local_visuals_tick_(loop, c, &pose, now_ns);
        }
    }

    /* 5. Evaluate per-frame interpolated transforms using local monotonic clock (PlaybackClock cancels skew). */
    uint64_t eval_time_us = now_us;
    const float *viewer = loop->has_local_pose ? loop->last_pos : NULL;
    int apply_lod = loop->cfg.retroid_lod ? 1 : 0;

    uint32_t rp_active = 0u;
    for (uint16_t i = 0u; i < SE64_COOP_MAX_REMOTE_PLAYERS; ++i) {
        if (se64_coop_interp_eval_player64(&loop->interp, i, eval_time_us,
                                           viewer, apply_lod, &loop->remote_poses[i])) {
            ++rp_active;
        }
    }
    uint32_t npc_active = 0u;
    for (uint32_t i = 0u; i < SE64_COOP_MAX_MIRRORED_NPCS; ++i) {
        if (loop->interp.npcs[i].occupied &&
            se64_coop_interp_eval_track64(&loop->interp, &loop->interp.npcs[i],
                                          eval_time_us, &loop->npc_poses[i])) {
            if (apply_lod && viewer) {
                (void)se64_coop_interp_apply_lod64(&loop->interp, viewer, &loop->npc_poses[i]);
            }
            ++npc_active;
        } else {
            loop->npc_poses[i].valid = 0u;
        }
    }

    /* 5b. Opt-in active in-world actor controller (default OFF = zero overhead/guest calls). */
    if (loop->active.enabled && loop->has_local_pose && c && c->dispatch) {
        if (loop->skip_pins_for_synthetic_test) {
            loop->active.skip_pins_for_synthetic_test = 1u;
        }
        for (uint32_t di = 0u; di < SE64_COOP_MAX_REMOTE_PLAYERS; ++di) {
            uint8_t dn = 0u;
            if (loop->remote_poses[di].valid && loop->remote_poses[di].entity_id != 0u) {
                for (uint32_t rj = 0u; rj < SE64_COOP_MAX_REMOTE_PLAYERS; ++rj) {
                    if (loop->hud.roster[rj].occupied &&
                        loop->hud.roster[rj].player_id == loop->remote_poses[di].entity_id) {
                        dn = loop->hud.roster[rj].downed ? 1u : 0u;
                        break;
                    }
                }
            }
            loop->active.slot_downed[di] = dn;
        }
        (void)se64_coop_active_tick64(&loop->active, c, &loop->last_wh_pose,
                                      loop->hud.is_authority ? 1 : 0,
                                      loop->remote_poses, loop->npc_poses, now_ns);
        if (loop->active.skip_pins_for_synthetic_test ||
            (!se64_act_is_loading_or_transitioning_(c) &&
             !(now_ns > 0u && now_ns < loop->active.loading_settle_until_ns))) {
            se64_coop_voice_lip_tick64(&loop->voice_lip, c, &loop->active, now_ns);
            while (loop->quest_count > 0u) {
                Se64CoopPendingQuestStage64 pq = loop->quest_ring[loop->quest_head];
                loop->quest_head = (loop->quest_head + 1u) % SE64_COOP_PENDING_QUESTS_CAP;
                --loop->quest_count;
                if (!loop->hud.is_authority) {
                    (void)se64_coop_active_apply_quest_stage64(&loop->active, c,
                                                               pq.quest_form_id, pq.stage);
                }
            }

            /* 5b1b. Wave 22: One-tap Teleport-to-Partner (works for BOTH Authority & Guest, same cell or cross-cell!). */
            if (loop->tp_partner_requested && !loop->revive.local_downed) {
                loop->tp_partner_requested = 0u;
                uint32_t want_pid = loop->tp_partner_target_pid;
                uint32_t t_cell = 0u;
                float    t_pos[3] = { 0.0f, 0.0f, 0.0f };
                const char *t_name = NULL;
                int found_target = 0;
                for (uint32_t ri = 0u; ri < SE64_COOP_MAX_REMOTE_PLAYERS; ++ri) {
                    const Se64CoopHudMember64 *rm = &loop->hud.roster[ri];
                    if (!rm->occupied || rm->player_id == 0u || rm->player_id == loop->hud.local_player_id) continue;
                    if (want_pid != 0u && rm->player_id != want_pid) continue;
                    uint16_t thp = 0u; uint8_t tfl = 0u;
                    if (se64_cloop_find_remote_telemetry_(loop, rm->player_id, (uint8_t)ri, &thp, &t_cell, &tfl, t_pos) &&
                        t_cell != 0u && se64_act_pos_finite_(t_pos)) {
                        t_name = rm->name[0] ? rm->name : NULL;
                        found_target = 1;
                        break;
                    }
                }
                if (found_target) {
                    /* Arrive safely 65u beside partner so characters never clip into each other. */
                    float dst[3] = { t_pos[0] + 65.0f, t_pos[1], t_pos[2] + 4.0f };
                    int ok_tp = 0;
                    if (t_cell == loop->last_wh_pose.cell_form_id && loop->last_wh_pose.player_va) {
                        ok_tp = (se64_coop_call_actor_force_position(c, loop->last_wh_pose.player_va, dst) == SE64_WH_OK);
                    } else {
                        ok_tp = (se64_coop_active_follow_group64(&loop->active, c, &loop->last_wh_pose, t_cell, dst) == SE64_COOP_ACT_OK);
                    }
                    if (ok_tp) {
                        ++loop->tp_partner_applied;
                        char tmsg[SE64_COOP_HUD_CHAT_TEXT_CAP];
                        snprintf(tmsg, sizeof(tmsg), "\xe2\x8c\x96 Teleport zu %s", t_name ? t_name : "Partner");
                        se64_cloop_push_chat_hud_(&loop->hud, 0u, now_ns / UINT64_C(1000), "Co-op", tmsg);
                        loop->shm_dirty = 1u;
                    }
                }
            }

            /* 5b2. Shared NPC Streaming, Shared Combat (HitRequest/HealthUpdate/Death) & WorldTime Sync. */
            if (loop->hud.is_authority) {
                /* Authority: apply queued guest HitRequests and immediately broadcast authoritative HP/Death. */
                while (loop->hit_req_count > 0u) {
                    uint32_t t_net = loop->hit_req_ring[loop->hit_req_head].target_net_id;
                    uint32_t att_id = loop->hit_req_ring[loop->hit_req_head].attacker_player_id;
                    float    dmg    = loop->hit_req_ring[loop->hit_req_head].damage;
                    loop->hit_req_head = (loop->hit_req_head + 1u) % 16u;
                    --loop->hit_req_count;

                    float cur_hp = 0.0f, max_hp = 100.0f;
                    uint8_t killed = 0u;
                    if (se64_coop_active_apply_hit_request64(&loop->active, c, &loop->last_wh_pose,
                                                             t_net, dmg, &cur_hp, &max_hp, &killed) == SE64_COOP_ACT_OK) {
                        for (int k = 0; k < 48; ++k) {
                            if (loop->auth_npc_cache[k].used && loop->auth_npc_cache[k].net_id == t_net) {
                                loop->auth_npc_cache[k].prev_hp   = cur_hp;
                                loop->auth_npc_cache[k].prev_dead = killed;
                                break;
                            }
                        }
                        if (killed) {
                            (void)se64_coop_cipc_send_death64(&loop->ipc, t_net, att_id, loop->state_tick);
                        } else {
                            (void)se64_coop_cipc_send_health_update64(&loop->ipc, t_net, cur_hp, max_hp, loop->state_tick);
                        }
                    }
                }
                loop->health_upd_count = 0u;
                loop->death_count      = 0u;
                loop->pending_world_time = 0u;
                loop->ref_state_count  = 0u;

                /* Authority: apply queued guest ActivateRequests & PickupRequests -> broadcast RefState. */
                while (loop->act_req_count > 0u) {
                    uint32_t rfid  = loop->act_req_ring[loop->act_req_head].ref_form_id;
                    uint32_t rplug = loop->act_req_ring[loop->act_req_head].ref_plugin_index;
                    uint32_t kind  = loop->act_req_ring[loop->act_req_head].kind;
                    loop->act_req_head = (loop->act_req_head + 1u) % 16u;
                    --loop->act_req_count;

                    uint8_t en = 1u, del = 0u, lck = 0u;
                    uint16_t os = 0u;
                    float pos[3] = { 0.0f, 0.0f, 0.0f };
                    if (se64_coop_active_apply_activate_request64(
                            &loop->active, c, &loop->last_wh_pose,
                            rfid, kind, &en, &del, &lck, &os, pos) == SE64_COOP_ACT_OK) {
                        se64_cloop_cell_ref_cache_update_(loop, rfid, en, del, lck, os);
                        if (se64_coop_cipc_send_ref_state64(&loop->ipc, rfid, rplug, en, del, lck, os, pos) == SE64_COOP_CIPC_OK) {
                            ++loop->auth_refs_tx;
                        }
                    }
                }
                while (loop->pickup_req_count > 0u) {
                    uint32_t rfid  = loop->pickup_req_ring[loop->pickup_req_head].ref_form_id;
                    uint32_t rplug = loop->pickup_req_ring[loop->pickup_req_head].ref_plugin_index;
                    loop->pickup_req_head = (loop->pickup_req_head + 1u) % 16u;
                    --loop->pickup_req_count;

                    float pos[3] = { 0.0f, 0.0f, 0.0f };
                    if (se64_coop_active_apply_pickup_request64(
                            &loop->active, c, &loop->last_wh_pose, rfid, pos) == SE64_COOP_ACT_OK) {
                        se64_cloop_cell_ref_cache_update_(loop, rfid, 0u, 0u, 0u, 0u);
                        if (se64_coop_cipc_send_ref_state64(&loop->ipc, rfid, rplug, 0u, 0u, 0u, 0u, pos) == SE64_COOP_CIPC_OK) {
                            ++loop->auth_refs_tx;
                        }
                    }
                }

                se64_cloop_auth_npc_and_combat_tick_(loop, c, &loop->last_wh_pose, now_ns, now_us);
                se64_cloop_auth_world_time_tick_(loop, c, now_ns);
                se64_cloop_auth_quest_tick_(loop, c, now_ns);
                se64_cloop_cell_refs_tick_(loop, c, &loop->last_wh_pose, now_ns);
                /* Authority: apply queued guest ContainerDeltas and broadcast durable delta. */
                while (loop->cont_delta_count > 0u) {
                    uint32_t hi = loop->cont_delta_head;
                    uint32_t cfid  = loop->cont_delta_ring[hi].container_form_id;
                    uint32_t cplug = loop->cont_delta_ring[hi].container_plugin_index;
                    uint32_t byp   = loop->cont_delta_ring[hi].by_player;
                    uint8_t  cnt   = loop->cont_delta_ring[hi].item_count;
                    Se64CoopContainerItemDelta64 items_cp[SE64_COOP_CIPC_MAX_CONT_DELTAS];
                    uint32_t fids[SE64_COOP_CIPC_MAX_CONT_DELTAS];
                    int32_t  dels[SE64_COOP_CIPC_MAX_CONT_DELTAS];
                    for (uint8_t k = 0u; k < cnt; ++k) {
                        items_cp[k] = loop->cont_delta_ring[hi].items[k];
                        fids[k]     = items_cp[k].item_form_id;
                        dels[k]     = items_cp[k].delta;
                    }
                    loop->cont_delta_head = (hi + 1u) % 16u;
                    --loop->cont_delta_count;
                    se64_cloop_open_cont_adjust_snap_(loop, cfid, items_cp, cnt);
                    uint32_t app_n = 0u;
                    if (se64_coop_active_apply_container_delta64(
                            &loop->active, c, &loop->last_wh_pose, cfid, fids, dels, cnt, &app_n
                        ) == SE64_COOP_ACT_OK) {
                        if (se64_coop_cipc_send_container_delta64(
                                &loop->ipc, cfid, cplug, byp, items_cp, cnt
                            ) == SE64_COOP_CIPC_OK) {
                            ++loop->cont_deltas_tx;
                        }
                    }
                }
                se64_cloop_container_menu_tick_(loop, c, &loop->last_wh_pose, now_ns);
                se64_cloop_checkpoint_save_tick_(loop, c, now_ns);
            } else {
                loop->hit_req_count    = 0u;
                loop->act_req_count    = 0u;
                loop->pickup_req_count = 0u;
                loop->auth_quest_seeded = 0u;
                /* Guest: apply authoritative HealthUpdates, Deaths & RefStates (loop-free). */
                while (loop->ref_state_count > 0u) {
                    uint32_t rfid = loop->ref_state_ring[loop->ref_state_head].ref_form_id;
                    uint8_t  en   = loop->ref_state_ring[loop->ref_state_head].enabled;
                    uint8_t  del  = loop->ref_state_ring[loop->ref_state_head].deleted;
                    uint8_t  lck  = loop->ref_state_ring[loop->ref_state_head].lock_level;
                    uint16_t os   = loop->ref_state_ring[loop->ref_state_head].open_state;
                    loop->ref_state_head = (loop->ref_state_head + 1u) % 32u;
                    --loop->ref_state_count;
                    se64_cloop_cell_ref_cache_update_(loop, rfid, en, del, lck, os);
                    (void)se64_coop_active_apply_ref_state64(&loop->active, c, &loop->last_wh_pose,
                                                             rfid, en, del, lck, os);
                }
                while (loop->health_upd_count > 0u) {
                    uint32_t t_net = loop->health_upd_ring[loop->health_upd_head].target_net_id;
                    float    hp    = loop->health_upd_ring[loop->health_upd_head].health;
                    float    hpmax = loop->health_upd_ring[loop->health_upd_head].health_max;
                    loop->health_upd_head = (loop->health_upd_head + 1u) % 32u;
                    --loop->health_upd_count;
                    (void)se64_coop_active_apply_health_update64(&loop->active, c, &loop->last_wh_pose,
                                                                 t_net, hp, hpmax);
                }
                while (loop->death_count > 0u) {
                    uint32_t t_net = loop->death_ring[loop->death_head].target_net_id;
                    loop->death_head = (loop->death_head + 1u) % 16u;
                    --loop->death_count;
                    (void)se64_coop_active_apply_death64(&loop->active, c, &loop->last_wh_pose, t_net);
                }
                /* Guest: apply authoritative WorldTime + Weather to Calendar & Sky singletons. */
                if (loop->pending_world_time) {
                    int wt_changed = 0;
                    if (se64_coop_calendar_apply_world_time(c, loop->pending_wt_hour,
                                                            loop->pending_wt_days,
                                                            loop->pending_wt_timescale,
                                                            &wt_changed) == SE64_WH_OK && wt_changed) {
                        ++loop->active.stats.world_time_applies;
                    }
                    if (loop->pending_wt_weather != 0u && loop->active.pins_ok) {
                        int w_changed = 0;
                        if (se64_coop_call_sky_set_weather(c, loop->pending_wt_weather, 1, 1,
                                                           &w_changed) == SE64_WH_OK && w_changed) {
                            ++loop->active.stats.weather_applies;
                        }
                    }
                    loop->pending_world_time = 0u;
                }
                /* Guest: detect local damage dealt to mirrored NPCs (15 Hz) -> send HitRequest. */
                if (se64_coop_cipc_is_connected64(&loop->ipc) &&
                    (loop->last_guest_hit_poll_ns == 0u || now_ns < loop->last_guest_hit_poll_ns ||
                     (now_ns - loop->last_guest_hit_poll_ns) >= UINT64_C(66666667))) {
                    loop->last_guest_hit_poll_ns = now_ns;
                    Se64CoopDetectedHit64 hits[8];
                    uint32_t nh = se64_coop_active_poll_guest_npc_hits64(&loop->active, c, hits, 8u);
                    for (uint32_t hi = 0u; hi < nh; ++hi) {
                        (void)se64_coop_cipc_send_hit_request64(
                            &loop->ipc, hits[hi].target_net_id,
                            loop->local_eq.right_form_id, 0u,
                            hits[hi].damage, 0u, loop->state_tick
                        );
                    }
                }
                se64_cloop_cell_refs_tick_(loop, c, &loop->last_wh_pose, now_ns);
                /* Guest: apply authoritative ContainerDeltas (skipping own already-applied actions). */
                while (loop->cont_delta_count > 0u) {
                    uint32_t hi = loop->cont_delta_head;
                    uint32_t cfid = loop->cont_delta_ring[hi].container_form_id;
                    uint32_t byp  = loop->cont_delta_ring[hi].by_player;
                    uint8_t  cnt  = loop->cont_delta_ring[hi].item_count;
                    Se64CoopContainerItemDelta64 items_cp[SE64_COOP_CIPC_MAX_CONT_DELTAS];
                    uint32_t fids[SE64_COOP_CIPC_MAX_CONT_DELTAS];
                    int32_t  dels[SE64_COOP_CIPC_MAX_CONT_DELTAS];
                    for (uint8_t k = 0u; k < cnt; ++k) {
                        items_cp[k] = loop->cont_delta_ring[hi].items[k];
                        fids[k]     = items_cp[k].item_form_id;
                        dels[k]     = items_cp[k].delta;
                    }
                    loop->cont_delta_head = (hi + 1u) % 16u;
                    --loop->cont_delta_count;
                    if (byp != 0u && byp == loop->hud.local_player_id) continue;
                    se64_cloop_open_cont_adjust_snap_(loop, cfid, items_cp, cnt);
                    (void)se64_coop_active_apply_container_delta64(
                        &loop->active, c, &loop->last_wh_pose, cfid, fids, dels, cnt, NULL
                    );
                }
                se64_cloop_container_menu_tick_(loop, c, &loop->last_wh_pose, now_ns);
                /* Guest: execute user-requested Load-Door / Group Follow teleport. */
                if (loop->join_offer.follow_requested && loop->join_offer.target_cell_fid != 0u) {
                    loop->join_offer.follow_requested = 0u;
                    if (se64_coop_active_follow_group64(
                            &loop->active, c, &loop->last_wh_pose,
                            loop->join_offer.target_cell_fid, loop->join_offer.target_pos
                        ) == SE64_COOP_ACT_OK) {
                        loop->join_offer.pending = 0u;
                    }
                }
            }
        }
        loop->hud.active_actors_enabled = loop->active.enabled;
        loop->hud.esp_found             = loop->active.esp.found;
        loop->hud.esp_esl_slot          = loop->active.esp.esl_slot;
        loop->hud.puppets_active        = se64_act_active_puppet_count_(&loop->active);
        loop->hud.mirrored_npcs_active  = se64_act_mirrored_npc_count_(&loop->active);
        loop->hud.quest_stages_applied  = loop->active.stats.quest_stages_applied;
    }

    /* 5c. BG3 Shared Co-op Dialogue (40-pin fail-closed speaker reader + listener playback). */
    se64_cloop_bg3_test_trigger_tick_(loop, now_ns);
    if (c && se64_cloop_bg3_verify_pins_(loop, c)) {
        se64_cloop_bg3_speaker_tick_(loop, c);
        se64_cloop_bg3_listener_exec_(loop, c);
    }

    /* 5c2. Player-to-player Item Trading & Incoming ItemGrant delivery + coop-inv.json export. */
    se64_cloop_trade_and_inv_tick_(loop, c, now_ns);

    /* 5d. Phase C3 Co-op Downed / Bleedout / Revive Controller (opt-in with active_actors=1). */
    if (loop->revive.enabled && c) {
        int ipc_conn = (loop->ipc_initialized && se64_coop_cipc_is_connected64(&loop->ipc)) ? 1 : 0;
        int emit_downed = 0, emit_give_up = 0;
        se64_coop_revive_tick64(&loop->revive, c,
                                loop->has_local_pose ? &loop->last_wh_pose : NULL,
                                ipc_conn, now_ns, &emit_downed, &emit_give_up);
        if (emit_downed && ipc_conn) {
            const float *p = loop->has_local_pose ? loop->last_pos : NULL;
            (void)se64_coop_cipc_send_revive64(&loop->ipc, (uint8_t)SE64_COOP_REVIVE_DOWNED,
                                               loop->hud.local_player_id,
                                               (uint8_t)SE64_COOP_REVIVE_METHOD_SPELL,
                                               0.0f, p, loop->revive.bleedout_total_ms);
            loop->shm_dirty = 1u;
        }
        if (emit_give_up && ipc_conn) {
            const float *p = loop->has_local_pose ? loop->last_pos : NULL;
            (void)se64_coop_cipc_send_revive64(&loop->ipc, (uint8_t)SE64_COOP_REVIVE_GIVE_UP,
                                               loop->hud.local_player_id,
                                               (uint8_t)SE64_COOP_REVIVE_METHOD_SPELL,
                                               0.0f, p, 0u);
            loop->shm_dirty = 1u;
        }
        /* Wave 21: Active 3.0s ally revive channel tick (ReviveStart -> 3s cast -> ReviveDone). */
        if (loop->revive_chan_active) {
            if (loop->revive_chan_start_ns == 0u) loop->revive_chan_start_ns = now_ns;
            int target_still_downed = 0;
            const char *target_name = NULL;
            for (uint32_t ri = 0u; ri < SE64_COOP_MAX_REMOTE_PLAYERS; ++ri) {
                const Se64CoopHudMember64 *rm = &loop->hud.roster[ri];
                if (rm->occupied && rm->player_id == loop->revive_chan_target_pid) {
                    target_still_downed = rm->downed ? 1 : 0;
                    target_name = rm->name[0] ? rm->name : NULL;
                    break;
                }
            }
            if (!ipc_conn || loop->revive.local_downed || !target_still_downed) {
                if (ipc_conn) {
                    const float *p = loop->has_local_pose ? loop->last_pos : NULL;
                    (void)se64_coop_cipc_send_revive64(&loop->ipc, (uint8_t)SE64_COOP_REVIVE_CANCEL,
                                                       loop->revive_chan_target_pid,
                                                       (uint8_t)SE64_COOP_REVIVE_METHOD_SPELL,
                                                       0.0f, p, 0u);
                }
                if (loop->revive_chan_anim_sent && c && c->dispatch && loop->has_local_pose && loop->last_wh_pose.player_va) {
                    uint8_t ok_st = 0u;
                    (void)se64_coop_call_notify_anim_graph(c, loop->last_wh_pose.player_va, "MLh_SpellAimedStop", &ok_st);
                }
                loop->revive_chan_active       = 0u;
                loop->revive_chan_anim_sent    = 0u;
                loop->revive_chan_progress_pct = 0u;
                loop->revive_chan_target_pid   = 0u;
                loop->shm_dirty = 1u;
            } else {
                if (!loop->revive_chan_anim_sent && c && c->dispatch && loop->has_local_pose && loop->last_wh_pose.player_va) {
                    uint8_t ok_ca = 0u;
                    (void)se64_coop_call_notify_anim_graph(c, loop->last_wh_pose.player_va, "MLh_SpellAimedStart", &ok_ca);
                    loop->revive_chan_anim_sent = 1u;
                }
                uint64_t el_ms = (now_ns >= loop->revive_chan_start_ns)
                                     ? ((now_ns - loop->revive_chan_start_ns) / UINT64_C(1000000)) : 0u;
                uint8_t pct = (el_ms >= 3000u) ? 100u : (uint8_t)((el_ms * 100u) / 3000u);
                if (pct != loop->revive_chan_progress_pct) {
                    loop->revive_chan_progress_pct = pct;
                    loop->shm_dirty = 1u;
                }
                if (el_ms >= 3000u) {
                    const float *p = loop->has_local_pose ? loop->last_pos : NULL;
                    (void)se64_coop_cipc_send_revive64(&loop->ipc, (uint8_t)SE64_COOP_REVIVE_DONE,
                                                       loop->revive_chan_target_pid,
                                                       (uint8_t)SE64_COOP_REVIVE_METHOD_SPELL,
                                                       SE64_COOP_REVIVE_DEFAULT_RESTORE_PCT, p, 0u);
                    if (loop->revive_chan_anim_sent && c && c->dispatch && loop->has_local_pose && loop->last_wh_pose.player_va) {
                        uint8_t ok_st = 0u;
                        (void)se64_coop_call_notify_anim_graph(c, loop->last_wh_pose.player_va, "MLh_SpellAimedStop", &ok_st);
                    }
                    char rmsg[SE64_COOP_HUD_CHAT_TEXT_CAP];
                    snprintf(rmsg, sizeof(rmsg), "â %s wiederbelebt!",
                             target_name ? target_name : "Partner");
                    se64_cloop_push_chat_hud_(&loop->hud, 0u, now_ns / UINT64_C(1000), "Revive", rmsg);
                    {
                        char nrev[160];
                        if (se64_cloop_is_german_(loop)) {
                            snprintf(nrev, sizeof(nrev), "%s wiederbelebt!", target_name ? target_name : "Partner");
                        } else {
                            snprintf(nrev, sizeof(nrev), "Revived %s!", target_name ? target_name : "Partner");
                        }
                        se64_cloop_enqueue_hud_notify_(loop, nrev, "MAGRestorationCast");
                    }
                    loop->revive_chan_active       = 0u;
                    loop->revive_chan_anim_sent    = 0u;
                    loop->revive_chan_progress_pct = 0u;
                    loop->revive_chan_target_pid   = 0u;
                    ++loop->revive_channels_done;
                    loop->shm_dirty = 1u;
                }
            }
        }
    }

    /* 5e. Wave 25: Deep Native Skyrim In-Game Co-op Integration
     *     (Revive spell grant, rate-limited DebugNotification HUD toasts, in-world A/E revive &
     *      crosshair partner interaction, and native Skyrim MessageBoxMenu Co-op command menu). */
    if (loop->active.enabled && c && c->dispatch && loop->has_local_pose &&
        loop->last_wh_pose.player_va != 0u && loop->active.pins_ok) {
        int is_de = se64_cloop_is_german_(loop);

        /* 5e1. Grant native SE64CoopReviveAlly ("Revive Companion") spell once per session. */
        if (!loop->revive_spell_granted && loop->hud.welcomed && loop->active.esp.found) {
            uint32_t spell_fid = se64_coop_esp_runtime_form_id(
                loop->active.esp.esl_slot, SE64_COOP_ESP_SPEL_REVIVE_ALLY
            );
            uint64_t spell_va = 0u;
            if (spell_fid != 0u &&
                se64_wh_lookup_form64(c, spell_fid, &spell_va) == SE64_WH_OK && spell_va != 0u) {
                uint8_t added = 0u;
                if (se64_coop_call_add_spell(c, loop->last_wh_pose.player_va, spell_va, &added) == SE64_WH_OK) {
                    loop->revive_spell_granted = 1u;
                }
            }
        }

        /* 5e2. Poll native Skyrim MessageBoxMenu callback result (dispatched via SE64_COOP_THUNK_MSGBOX_CB). */
        if (loop->native_menu_active_kind != SE64_COOP_NMENU_NONE) {
            uint32_t cur_seq = *se64_coop_msgbox_seq_ptr64_();
            if (cur_seq != loop->native_menu_last_cb_seq) {
                int32_t btn = *se64_coop_msgbox_btn_ptr64_();
                uint8_t kind = loop->native_menu_active_kind;
                uint8_t btn2_rev = loop->native_menu_btn2_is_revive;
                loop->native_menu_last_cb_seq = cur_seq;
                loop->native_menu_active_kind = (uint8_t)SE64_COOP_NMENU_NONE;
                ++loop->native_menu_actions;

                if (kind == SE64_COOP_NMENU_MAIN) {
                    if (btn == 0) {
                        loop->tp_partner_requested  = 1u;
                        loop->tp_partner_target_pid = 0u;
                    } else if (btn == 1) {
                        if (loop->join_offer.target_cell_fid != 0u) {
                            loop->join_offer.follow_requested = 1u;
                        } else {
                            loop->tp_partner_requested  = 1u;
                            loop->tp_partner_target_pid = 0u;
                        }
                    } else if (btn == 2) {
                        if (btn2_rev) {
                            (void)se64_cloop_start_ally_revive_(loop, 0u, 0);
                        } else {
                            loop->checkpoint_save_requested = 1u;
                            se64_cloop_enqueue_hud_notify_(
                                loop,
                                is_de ? "Co-op: Speichere Welt-Checkpoint..." : "Co-op: Saving world checkpoint...",
                                "UIMenuOK"
                            );
                        }
                    } else if (btn == 3 || btn == 4) {
                        const char *ct = (btn == 3)
                            ? (is_de ? "Hierher!" : "Over here!")
                            : (is_de ? "Bereit!" : "Ready!");
                        if (loop->ipc_initialized && se64_coop_cipc_is_connected64(&loop->ipc)) {
                            (void)se64_coop_cipc_send_chat64(&loop->ipc, ct);
                        }
                        se64_cloop_push_chat_hud_(&loop->hud, loop->hud.local_player_id,
                                                  now_ns / UINT64_C(1000), loop->cfg.display_name, ct);
                        char nbuf[160];
                        snprintf(nbuf, sizeof(nbuf), "%s: %s",
                                 loop->cfg.display_name[0] ? loop->cfg.display_name : "You", ct);
                        se64_cloop_enqueue_hud_notify_(loop, nbuf, "UIMenuFocus");
                        loop->shm_dirty = 1u;
                    }
                } else if (kind == SE64_COOP_NMENU_PARTNER) {
                    if (btn == 0 || btn == 1 || btn == 2) {
                        const char *ct = (btn == 0)
                            ? (is_de ? "Folge mir!" : "Follow me!")
                            : (btn == 1)
                                ? (is_de ? "Warte kurz!" : "Wait up!")
                                : (is_de ? "Bereit!" : "Ready!");
                        if (loop->ipc_initialized && se64_coop_cipc_is_connected64(&loop->ipc)) {
                            (void)se64_coop_cipc_send_chat64(&loop->ipc, ct);
                        }
                        se64_cloop_push_chat_hud_(&loop->hud, loop->hud.local_player_id,
                                                  now_ns / UINT64_C(1000), loop->cfg.display_name, ct);
                        char nbuf[160];
                        snprintf(nbuf, sizeof(nbuf), "%s: %s",
                                 loop->cfg.display_name[0] ? loop->cfg.display_name : "You", ct);
                        se64_cloop_enqueue_hud_notify_(loop, nbuf, "UIMenuFocus");
                        loop->shm_dirty = 1u;
                    } else if (btn == 3) {
                        loop->checkpoint_save_requested = 1u;
                        se64_cloop_enqueue_hud_notify_(
                            loop,
                            is_de ? "Co-op: Speichere Welt-Checkpoint..." : "Co-op: Saving world checkpoint...",
                            "UIMenuOK"
                        );
                    }
                }
            }
        }

        /* 5e3. In-world A/E Partner Interaction (instant proximity revive if downed, else crosshair partner menu). */
        if (loop->interact_partner_req) {
            loop->interact_partner_req = 0u;
            if (loop->interact_last_ns == 0u || now_ns < loop->interact_last_ns ||
                (now_ns - loop->interact_last_ns) >= UINT64_C(800000000)) {
                if (se64_cloop_start_ally_revive_(loop, 0u, 1)) {
                    loop->interact_last_ns = now_ns;
                    ++loop->inworld_revives_started;
                } else {
                    uint32_t xhair_h = 0u;
                    if (se64_wh_try_load_u32(c, loop->last_wh_pose.player_va + SE64_COOP_OFF_PLAYER_ACTIVATE_TARGET,
                                             &xhair_h) && xhair_h != 0u) {
                        for (uint32_t pi = 0u; pi < SE64_COOP_MAX_REMOTE_PLAYERS; ++pi) {
                            const Se64CoopActivePuppet64 *pp = &loop->active.puppets[pi];
                            if (pp->active && pp->ref_handle != 0u && pp->ref_handle == xhair_h) {
                                loop->interact_last_ns        = now_ns;
                                loop->native_menu_partner_pid = pp->player_id;
                                loop->native_menu_open_req    = (uint8_t)SE64_COOP_NMENU_PARTNER;
                                break;
                            }
                        }
                    }
                }
            }
        }

        /* 5e4. Open native Skyrim MessageBoxMenu on request (Main Co-op Menu or Partner Crosshair Menu). */
        if (loop->native_menu_open_req != SE64_COOP_NMENU_NONE &&
            (loop->native_menu_last_open_ns == 0u || now_ns < loop->native_menu_last_open_ns ||
             (now_ns - loop->native_menu_last_open_ns) >= UINT64_C(1200000000))) {
            uint8_t req = loop->native_menu_open_req;
            loop->native_menu_open_req = (uint8_t)SE64_COOP_NMENU_NONE;

            const Se64CoopHudMember64 *partner = NULL;
            int any_downed = 0;
            uint32_t online = loop->hud.welcomed ? 1u : 0u;
            for (uint32_t ri = 0u; ri < SE64_COOP_MAX_REMOTE_PLAYERS; ++ri) {
                const Se64CoopHudMember64 *rm = &loop->hud.roster[ri];
                if (!rm->occupied || rm->player_id == 0u) continue;
                if (rm->player_id == loop->hud.local_player_id) continue;
                ++online;
                if (rm->downed) any_downed = 1;
                if (!partner || (req == SE64_COOP_NMENU_PARTNER && rm->player_id == loop->native_menu_partner_pid)) {
                    partner = rm;
                }
            }

            char body[360];
            const char *btns[6];
            uint32_t nbtns = 0u;
            uint8_t btn2_rev = 0u;
            if (req == SE64_COOP_NMENU_PARTNER && partner) {
                const char *pn = partner->name[0] ? partner->name : "Partner";
                if (is_de) {
                    snprintf(body, sizeof(body), "%s (Skyrim Co-op)\nWelt: %s | Ping: %u ms",
                             pn, loop->hud.world_name[0] ? loop->hud.world_name : "default",
                             (unsigned)partner->rtt_ms);
                    btns[0] = "Ruf: Folge mir!";
                    btns[1] = "Ruf: Warte kurz!";
                    btns[2] = "Ruf: Bereit!";
                    btns[3] = "Welt speichern";
                    btns[4] = "Schliessen";
                } else {
                    snprintf(body, sizeof(body), "%s (Skyrim Co-op)\nWorld: %s | Ping: %u ms",
                             pn, loop->hud.world_name[0] ? loop->hud.world_name : "default",
                             (unsigned)partner->rtt_ms);
                    btns[0] = "Callout: Follow me!";
                    btns[1] = "Callout: Wait up!";
                    btns[2] = "Callout: Ready!";
                    btns[3] = "Save World";
                    btns[4] = "Close";
                }
                nbtns = 5u;
            } else {
                const char *wn = loop->hud.world_name[0] ? loop->hud.world_name : "default";
                if (partner) {
                    const char *pn = partner->name[0] ? partner->name : "Partner";
                    snprintf(body, sizeof(body), "Skyrim Co-op | %s (%u/4)\nPartner: %s (%u ms)",
                             wn, (unsigned)online, pn, (unsigned)partner->rtt_ms);
                } else {
                    if (is_de) {
                        snprintf(body, sizeof(body), "Skyrim Co-op | %s (%u/4)\nWarte auf Mitspieler...",
                                 wn, (unsigned)online);
                    } else {
                        snprintf(body, sizeof(body), "Skyrim Co-op | %s (%u/4)\nWaiting for partner...",
                                 wn, (unsigned)online);
                    }
                }
                btn2_rev = any_downed ? 1u : 0u;
                if (is_de) {
                    btns[0] = "Zum Partner reisen";
                    btns[1] = "Gruppe folgen";
                    btns[2] = any_downed ? "Partner wiederbeleben" : "Welt speichern";
                    btns[3] = "Ruf: Hierher!";
                    btns[4] = "Ruf: Bereit!";
                    btns[5] = "Schliessen";
                } else {
                    btns[0] = "Travel to Partner";
                    btns[1] = "Follow Group";
                    btns[2] = any_downed ? "Revive Partner" : "Save World";
                    btns[3] = "Callout: Over here!";
                    btns[4] = "Callout: Ready!";
                    btns[5] = "Close";
                }
                nbtns = 6u;
                req = (uint8_t)SE64_COOP_NMENU_MAIN;
            }

            loop->native_menu_last_cb_seq = *se64_coop_msgbox_seq_ptr64_();
            if (se64_coop_call_create_message_box(c, body, SE64_COOP_THUNK_MSGBOX_CB, btns, nbtns) == SE64_WH_OK) {
                loop->native_menu_active_kind    = req;
                loop->native_menu_btn2_is_revive = btn2_rev;
                loop->native_menu_last_open_ns   = now_ns;
                ++loop->native_menus_opened;
            }
        }

        /* 5e5. Drain rate-limited native Skyrim top-left HUD Notification queue. */
        if (loop->notify_count > 0u &&
            (loop->last_notify_ns == 0u || now_ns < loop->last_notify_ns ||
             (now_ns - loop->last_notify_ns) >= SE64_COOP_NOTIFY_MIN_GAP_NS)) {
            Se64CoopNativeNotify64 item = loop->notify_ring[loop->notify_head];
            loop->notify_head = (loop->notify_head + 1u) % SE64_COOP_NOTIFY_RING_CAP;
            --loop->notify_count;
            const char *snd = item.sound[0] ? item.sound : NULL;
            if (se64_coop_call_debug_notification(c, item.text, snd, 0) == SE64_WH_OK) {
                loop->last_notify_ns = now_ns;
                se64_cloop_copy_str_(loop->last_notify_text, sizeof(loop->last_notify_text), item.text);
                ++loop->native_hud_notifies_sent;
            }
        }
    }

    /* 6. Refresh HUD counters & publish seqlock snapshot into coop-hud.shm (~10 Hz or on dirty). */
    uint8_t prev_conn   = loop->hud.connected;
    uint8_t prev_downed = loop->hud.local_downed;
    loop->hud.connected             = (uint8_t)se64_coop_cipc_is_connected64(&loop->ipc);
    loop->hud.local_downed          = loop->revive.local_downed;
    loop->hud.essential_armed       = loop->revive.essential_armed;
    loop->hud.party_wipe_banner     = loop->revive.party_wipe_banner;
    loop->hud.bleedout_remaining_s  = loop->revive.bleedout_remaining_s;
    loop->hud.bg3_pins_verified     = loop->bg3.pins_ok;
    loop->hud.bg3_session_id        = loop->bg3.session_id;
    loop->hud.bg3_say_calls         = loop->bg3.say_calls;
    loop->hud.bg3_say_ok_calls      = loop->bg3.say_ok_calls;
    loop->hud.bg3_sub_show_calls    = loop->bg3.sub_show_calls;
    loop->hud.bg3_sub_hide_calls    = loop->bg3.sub_hide_calls;
    loop->hud.remote_players_active = rp_active;
    loop->hud.npcs_active         = npc_active;
    loop->hud.packets_tx          = loop->ipc.stats.frames_tx;
    loop->hud.packets_rx          = loop->ipc.stats.frames_rx;
    loop->hud.ctrl_tx_drops       = loop->ipc.stats.ctrl_tx_drops;
    loop->hud.state_tx_drops      = loop->ipc.stats.state_tx_drops;
    loop->hud.interp_interpolated = loop->interp.stats.eval_interpolated;
    loop->hud.interp_extrapolated = loop->interp.stats.eval_extrapolated;
    loop->hud.interp_snapped      = loop->interp.stats.eval_snapped;
    loop->hud.interp_rejected     = loop->interp.stats.samples_rejected;
    loop->hud.lod_drops           = loop->interp.stats.lod_graph_vars_dropped;
    loop->hud.shm_hud_writes      = loop->shm_hud_writes;
    loop->hud.shm_cmds_processed  = loop->shm_cmds_processed;

    if (loop->hud.connected != prev_conn || loop->hud.local_downed != prev_downed) {
        loop->shm_dirty = 1u;
    }
    if (loop->hud_shm &&
        (loop->shm_dirty || loop->last_shm_pub_ns == 0u ||
         (now_ns >= loop->last_shm_pub_ns &&
          (now_ns - loop->last_shm_pub_ns) >= SE64_COOP_SHM_PUBLISH_NS))) {
        se64_cloop_shm_publish_(loop, now_ns);
    }

    return SE64_COOP_CLOOP_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* SE64_COOP_CLIENT_LOOP64_H */
