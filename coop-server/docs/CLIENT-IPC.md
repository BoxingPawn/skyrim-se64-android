# SE64 Player Client Sidecar IPC Contract (`CLIENT-IPC v1`)

Reference implementations:
- C11 client transport: `coop/coop_client_ipc64.h` (pure C11, zero malloc, zero external libs, non-blocking `AF_UNIX` `SOCK_STREAM`).
- Rust sidecar bridge: `crates/coop-client-sidecar/src/{ipc.rs,quic.rs,sidecar.rs,state.rs,transplant.rs}`.

`coop-client-sidecar` runs alongside the SE64 Skyrim client (Linux x86-64 desktop/headless or Android ARM64) and owns:
- QUIC (`se64coop/1`) transport with TLS 1.3 DER SHA-256 certificate pinning from `se64coop://...?fp=<64-hex>` / `#certsha=<64-hex>`;
- Atomic `player_token` rotation persistence (`<state_dir>/player_token.<world>.hex`, `0600`) and `snapshot_cache/`;
- Low-latency U0 `PlayerState` / `NpcState` datagram forwarding;
- Reliable R1/R2/R3 stream translation (`CellChange`, `QuestStage`, `WorldTime`, `Chat`, `ItemGrant` + automatic `ItemGrantAck` after IPC write confirmation, `LeashWarning`/`LeashCleared`, `PlayerJoined`/`PlayerLeft`/`PlayerDowned`/`Revive*`, `PartyWipe`);
- Optional one-shot `--transplant-solo-ess <solo.ess> --out-ess <joined.ess>` helper that downloads the latest world snapshot over QUIC bulk stream and transplants the player's solo `.ess` character via `coop-ess`.

---

## 1. Frame Header (5 bytes, little-endian)

Every message in both directions is framed as a 5-byte little-endian header followed by `payload_len` bytes:

```c
#define SE64_COOP_CIPC_HDR_LEN     5u
#define SE64_COOP_CIPC_MAX_PAYLOAD 65536u

/* Wire bytes:
 *   [0..4] u32 LE payload_len (0..=65536)
 *   [4]    u8     kind (0x01..0x12 C2S, 0x81..0x94 S2C)
 *   [5..]  u8     payload[payload_len]
 */
```

- All multi-byte integers and IEEE-754 floats are little-endian.
- Strings are length-prefixed UTF-8: `u16 LE byte_len` followed by `byte_len` bytes (no NUL terminator, no ASCII control characters `< 0x20` or `0x7f`).
- Trailing bytes in any payload are rejected fail-closed.
- Socket permissions: `0600` (local non-root user).

---

## 2. Client → Sidecar (`C2S`, `0x01..=0x12`)

| Kind | Name | Payload Layout (exact byte offsets) |
|---:|---|---|
| `0x01` | `ClientHello` | `u8 proto_major (1)`, `u8 proto_minor (0)`, `u8 can_be_authority (0\|1)`, `u16 device_score`, `u8[32] compat_hash` (all-zero falls back to sidecar default), `str_u16 invite_uri (<=512)`, `str_u16 world_name (<=63)`, `str_u16 display_name (<=24)`, `str_u16 platform (<=31)`, `str_u16 build_id (<=63)` |
| `0x02` | `PlayerStateDatagram` | Raw packed U0 `PlayerState` datagram (`tag=1`, 58..=82 B, `docs/PROTOCOL.md` §6 / `coop_proto::datagram`) |
| `0x03` | `CellChange` | `u32 cell_form_id`, `u32 plugin_index`, `f32 pos[3]`, `f32 rot_z`, `u8 via_load_door (0\|1)`, `u32 door_form_id`, `u32 door_plugin_index` (33 B) |
| `0x04` | `ChatSend` | `str_u16 text (1..=256)` |
| `0x05` | `ReviveAction` | `u8 action (0=Downed, 1=Start, 2=Cancel, 3=Done, 4=GiveUp)`, `u32 target_player_id`, `u8 method (0=Spell, 1=Scroll)`, `f32 health_pct (0..=1)`, `f32 pos[3]`, `u32 bleedout_ms` (26 B) |
| `0x06` | `JoinReady` | `u64 loaded_snapshot_rev` (8 B) |
| `0x07` | `Leave` | `u8 reason (0=Quit, 1=Background)` (1 B) |
| `0x08` | `Bg3DialogueSessionStart` | `[0..8]` `u64 session_id` (0 = server assigns), `[8..12]` `u32 npc_form_id`, `[12..16]` `u32 npc_plugin_index`, `[16]` `u8 auto_listen_nearby (0\|1)`, `[17..]` `str_u16 npc_name (<=64)` |
| `0x09` | `Bg3DialogueLine` | `[0..8]` `u64 session_id`, `[8..12]` `u32 npc_form_id`, `[12..16]` `u32 npc_plugin_index`, `[16..20]` `u32 topic_form_id`, `[20..24]` `u32 topic_plugin_index`, `[24..28]` `u32 topic_info_form_id`, `[28..32]` `u32 topic_info_plugin_index`, `[32..36]` `u32 response_index`, `[36..40]` `u32 duration_ms`, `[40..44]` `u32 emotion_type`, `[44..]` `str_u16 subtitle_text (<=512)` |
| `0x0A` | `Bg3DialogueChoices` | `[0..8]` `u64 session_id`, `[8..12]` `u32 npc_form_id`, `[12..16]` `u32 npc_plugin_index`, `[16]` `u8 choice_count (0..=16)`, `[17..]` `choice_count` repeated entries: `{ u32 topic_form_id, u32 topic_plugin_index, u32 topic_info_form_id, u32 topic_info_plugin_index, u8 said_before (0\|1), str_u16 prompt_text (<=160) }` |
| `0x0B` | `Bg3DialogueVote` | `[0..8]` `u64 session_id`, `[8..12]` `u32 topic_form_id`, `[12..16]` `u32 topic_plugin_index`, `[16..20]` `u32 topic_info_form_id`, `[20..24]` `u32 topic_info_plugin_index` (24 B) |
| `0x0C` | `Bg3DialogueChoicePicked` | `[0..8]` `u64 session_id`, `[8..12]` `u32 topic_form_id`, `[12..16]` `u32 topic_plugin_index`, `[16..20]` `u32 topic_info_form_id`, `[20..24]` `u32 topic_info_plugin_index`, `[24..]` `str_u16 prompt_text (<=160)` |
| `0x0D` | `Bg3DialogueListenToggle` | `[0..8]` `u64 session_id`, `[8..12]` `u32 npc_form_id`, `[12..16]` `u32 npc_plugin_index`, `[16]` `u8 listening (0\|1)` (17 B) |
| `0x0E` | `Bg3DialogueSessionEnd` | `[0..8]` `u64 session_id`, `[8..12]` `u32 npc_form_id`, `[12..16]` `u32 npc_plugin_index` (16 B) |
| `0x0F` | `Equipment` | `[0..4]` `u32 player_id`, `[4..8]` `u32 right_fid`, `[8..12]` `u32 left_fid`, `[12..16]` `u32 ammo_fid`, `[16..20]` `u32 shout_fid`, `[20..24]` `u32 revision`, `[24]` `u8 armor_count (0..=32)`, `[25..25+4*N]` `u32 armor_fid[N]` (`25..=153` B) |
| `0x10` | `CharacterAppearance` | `[0..4]` `u32 player_id`, `[4..8]` `u32 race_fid`, `[8]` `u8 female (0\|1)`, `[9]` `u8 head_part_count (0..=16)`, `[10]` `u8 tint_count (0..=32)`, `[11]` `u8 reserved (0)`, `[12..16]` `f32 weight`, `[16..20]` `f32 height`, `[20..24]` `u32 hair_fid`, `[24..28]` `u32 eyes_fid`, `[28..32]` `u32 hair_color` (ARGB), `[32..36]` `u32 skin_color` (ARGB), `[36..40]` `u32 blob_version`, `[40..42]` `u16 morph_len (0..=2048)`, `[42]` `u8 name_len (0..=64)`, then `[name bytes (name_len)]`, `[head_part_count × u32 head_part_fid]`, `[tint_count × u32 tint_rgba]`, `[morph_len bytes facegen_morphs]` |
| `0x11` | `AnimEvent` | `[0..4]` `u32 player_id`, `[4..8]` `u32 event_id (0..=1024)`, `[8..12]` `u32 flags`, `[12..16]` `u32 form_id`, `[16..20]` `u32 tick` (20 B fixed) |
| `0x12` | `SpellCast` | `[0..4]` `u32 caster_id`, `[4..8]` `u32 spell_fid`, `[8..12]` `u32 hand (0..=3)`, `[12..16]` `u32 phase (0..=2)`, `[16..20]` `f32 tx`, `[20..24]` `f32 ty`, `[24..28]` `f32 tz`, `[28..32]` `u32 target_id`, `[32..36]` `u32 tick` (36 B fixed) |

---

## 3. Sidecar → Client (`S2C`, `0x81..=0x94`)

| Kind | Name | Payload Layout (exact byte offsets) |
|---:|---|---|
| `0x81` | `ClientWelcome` | `u32 player_id`, `u16 slot`, `u32 authority_id`, `u64 lease_epoch`, `u64 server_time_us`, `u8 has_character (0\|1)`, `str_u16 world_name (<=63)`, `str_u16 snapshot_path (<=511)` |
| `0x82` | `RemotePlayerState` | `u32 player_id`, `u16 raw_len`, `u8[raw_len]` raw packed U0 `PlayerState` datagram (`tag=1`) |
| `0x83` | `NpcStateBatch` | `u16 raw_len`, `u8[raw_len]` raw packed U0 `NpcState` datagram (`tag=2`, 1..=12 entries) |
| `0x84` | `WorldDelta` | `u8 delta_kind`, `u64 delta_seq`, then if `1 (QuestStage)`: `u32 quest_form_id`, `u32 quest_plugin_index`, `u16 quest_stage`; if `2 (WorldTime)`: `f32 game_hour (0..=24)`, `u32 days_passed`, `f32 timescale (0..=10000)`, `u32 weather_form_id` |
| `0x85` | `ChatRecv` | `u32 sender_player_id`, `u64 server_time_us`, `str_u16 sender_name (<=24)`, `str_u16 text (<=256)` |
| `0x86` | `ItemGrantRecv` | `u64 grant_id`, `u32 form_id`, `u32 plugin_index`, `i32 count`, `u8 source (0..=5)`, `u32 quest_form_id` (25 B) |
| `0x87` | `LeashStatus` | `u8 active (0\|1)`, `u8 frozen_view (0\|1)`, `u32 warning_seconds`, `u32 group_cell_form_id`, `f32 group_pos[3]` (22 B) |
| `0x88` | `MemberUpdate` | `u8 event_kind (0=Join, 1=Leave, 2=Update)`, `u32 player_id`, `u16 slot`, `u8 role (0=Guest, 1=Authority, 2=Joining)`, `u8 downed (0\|1)`, `u32 rtt_ms`, `str_u16 name (<=24)`, `str_u16 platform (<=31)` |
| `0x89` | `PartyWipeNotice` | `u64 checkpoint_rev`, `u8 action (0=RespawnAll, 1=RollbackSolo)` (9 B) |
| `0x8A` | `Bg3DialogueSessionStart` | `[0..8]` `u64 session_id`, `[8..12]` `u32 npc_form_id`, `[12..16]` `u32 npc_plugin_index`, `[16..20]` `u32 speaker_player_id`, `[20]` `u8 auto_listen_nearby (0\|1)`, `[21]` `u8 listener_count (0..=8)`, `[22..22+4*N]` `u32 listener_player_ids[N]`, `[22+4*N..]` `str_u16 npc_name (<=64)` |
| `0x8B` | `Bg3DialogueLine` | `[0..8]` `u64 session_id`, `[8..12]` `u32 npc_form_id`, `[12..16]` `u32 npc_plugin_index`, `[16..20]` `u32 speaker_player_id`, `[20..24]` `u32 topic_form_id`, `[24..28]` `u32 topic_plugin_index`, `[28..32]` `u32 topic_info_form_id`, `[32..36]` `u32 topic_info_plugin_index`, `[36..40]` `u32 response_index`, `[40..44]` `u32 duration_ms`, `[44..48]` `u32 emotion_type`, `[48..]` `str_u16 subtitle_text (<=512)` |
| `0x8C` | `Bg3DialogueChoices` | `[0..8]` `u64 session_id`, `[8..12]` `u32 npc_form_id`, `[12..16]` `u32 npc_plugin_index`, `[16]` `u8 choice_count (0..=16)`, `[17..]` `choice_count` repeated entries: `{ u32 topic_form_id, u32 topic_plugin_index, u32 topic_info_form_id, u32 topic_info_plugin_index, u8 said_before (0\|1), str_u16 prompt_text (<=160) }` |
| `0x8D` | `Bg3DialogueVote` | `[0..8]` `u64 session_id`, `[8..12]` `u32 voter_player_id`, `[12..16]` `u32 topic_form_id`, `[16..20]` `u32 topic_plugin_index`, `[20..24]` `u32 topic_info_form_id`, `[24..28]` `u32 topic_info_plugin_index` (28 B) |
| `0x8E` | `Bg3DialogueChoicePicked` | `[0..8]` `u64 session_id`, `[8..12]` `u32 speaker_player_id`, `[12..16]` `u32 topic_form_id`, `[16..20]` `u32 topic_plugin_index`, `[20..24]` `u32 topic_info_form_id`, `[24..28]` `u32 topic_info_plugin_index`, `[28..]` `str_u16 prompt_text (<=160)` |
| `0x8F` | `Bg3DialogueSessionEnd` | `[0..8]` `u64 session_id`, `[8..12]` `u32 npc_form_id`, `[12..16]` `u32 npc_plugin_index`, `[16..20]` `u32 speaker_player_id` (20 B) |
| `0x90` | `Bg3DialogueListenToggle` | `[0..8]` `u64 session_id`, `[8..12]` `u32 npc_form_id`, `[12..16]` `u32 npc_plugin_index`, `[16..20]` `u32 player_id`, `[20]` `u8 listening (0\|1)` (21 B) |
| `0x91` | `Equipment` | `[0..4]` `u32 player_id`, `[4..8]` `u32 right_fid`, `[8..12]` `u32 left_fid`, `[12..16]` `u32 ammo_fid`, `[16..20]` `u32 shout_fid`, `[20..24]` `u32 revision`, `[24]` `u8 armor_count (0..=32)`, `[25..25+4*N]` `u32 armor_fid[N]` (`25..=153` B) |
| `0x92` | `CharacterAppearance` | `[0..4]` `u32 player_id`, `[4..8]` `u32 race_fid`, `[8]` `u8 female (0\|1)`, `[9]` `u8 head_part_count (0..=16)`, `[10]` `u8 tint_count (0..=32)`, `[11]` `u8 reserved (0)`, `[12..16]` `f32 weight`, `[16..20]` `f32 height`, `[20..24]` `u32 hair_fid`, `[24..28]` `u32 eyes_fid`, `[28..32]` `u32 hair_color` (ARGB), `[32..36]` `u32 skin_color` (ARGB), `[36..40]` `u32 blob_version`, `[40..42]` `u16 morph_len (0..=2048)`, `[42]` `u8 name_len (0..=64)`, then `[name bytes (name_len)]`, `[head_part_count × u32 head_part_fid]`, `[tint_count × u32 tint_rgba]`, `[morph_len bytes facegen_morphs]` |
| `0x93` | `AnimEvent` | `[0..4]` `u32 player_id`, `[4..8]` `u32 event_id (0..=1024)`, `[8..12]` `u32 flags`, `[12..16]` `u32 form_id`, `[16..20]` `u32 tick` (20 B fixed) |
| `0x94` | `SpellCast` | `[0..4]` `u32 caster_id`, `[4..8]` `u32 spell_fid`, `[8..12]` `u32 hand (0..=3)`, `[12..16]` `u32 phase (0..=2)`, `[16..20]` `f32 tx`, `[20..24]` `f32 ty`, `[24..28]` `f32 tz`, `[28..32]` `u32 target_id`, `[32..36]` `u32 tick` (36 B fixed) |

---

## 4. Usage Examples

```sh
# Daemon mode (bridges local Skyrim SE64 client IPC <-> coop-server over QUIC):
coop-client-sidecar \
  --socket /run-dir/coop-client.sock \
  --invite @/run-dir/invite.uri \
  --state-dir /run-dir/state

# Or read invite/socket/name from a se64.coop config file:
coop-client-sidecar --config /run-dir/se64.coop --state-dir /run-dir/state

# One-shot solo save transplant into the running world's latest snapshot:
coop-client-sidecar \
  --invite 'se64coop://coop-server:27500/<token>?fp=<sha256>&w=default' \
  --state-dir /run-dir/state \
  --transplant-solo-ess /saves/MySolo.ess \
  --out-ess /saves/JoinedWorld.ess \
  --preserve-world-location
```
