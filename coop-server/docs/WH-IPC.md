# SE64 World-Host Sidecar IPC Contract (`WH-IPC v1`)

Reference implementation: `crates/coop-wh-sidecar/src/ipc.rs` and `crates/coop-wh-sidecar/src/sidecar.rs`.

`coop-wh-sidecar` runs alongside the headless SE64 C driver inside the `se64-worldhost` container.
The sidecar owns the QUIC (`se64coop/1`) session to `coop-server` (DER SHA-256 certificate pinning,
`Hello.host_token` authentication as `MemberKind::WORLD_HOST` / `player_id = 1_000_000`, exponential-backoff
reconnect with jitter, snapshot bulk transfers, and `SIGTERM` graceful handover).

The headless SE64 C driver connects to a local Unix domain socket (`AF_UNIX`, `SOCK_STREAM`) bound by
the sidecar at `/run-dir/wh.sock` (configurable via `--ipc-socket` / `COOP_WH_IPC_SOCKET`, permissions `0600`).

---

## 1. Frame Header (12 bytes, little-endian)

Every message in both directions is framed as a fixed 12-byte little-endian header followed by
`payload_len` bytes:

```c
#include <stdint.h>

#define WH_IPC_VERSION      1u
#define WH_IPC_HDR_LEN      12u
#define WH_IPC_MAX_PAYLOAD  65536u

typedef struct __attribute__((packed)) wh_ipc_hdr {
    uint32_t payload_len;   /* 0..=65536 */
    uint16_t msg_type;      /* 0x0101..0x0108 (Sidecar->Driver) or 0x0201..0x0208 (Driver->Sidecar) */
    uint16_t version;       /* must equal WH_IPC_VERSION (1) */
    uint32_t seq;           /* monotonic per-direction sequence number (starts at 1) */
} wh_ipc_hdr_t;
```

Strings are length-prefixed UTF-8: `uint16_t len` (`<= 4096`) followed by `len` raw bytes (no NUL terminator).
All multi-byte integers and IEEE-754 floats are little-endian. Unknown or oversize frames are fatal
to the local IPC connection; the sidecar keeps listening so a restarted driver can reconnect.

---

## 2. Sidecar → Driver Messages (`0x0101..0x0108`)

### `0x0101` — `LeaseGranted`
Authority lease granted to this world-host.
| Offset | Type | Field |
|---:|---|---|
| 0 | `uint64_t` | `epoch` (current fencing lease epoch) |
| 8 | `uint64_t` | `last_delta_seq` |
| 16 | `uint8_t` | `load_snapshot_first` (`0` or `1`; if `1`, wait for `0x0107 LoadSnapshot` before mutating) |

### `0x0102` — `LeaseRevoked`
Authority lease lost, preempted, or entering graceful handover / `SIGTERM` shutdown.
| Offset | Type | Field |
|---:|---|---|
| 0 | `uint64_t` | `epoch` |
| 8 | `uint8_t` | `reason`: `0=Lost`, `1=HandoverLeaving`, `2=HandoverBackground`, `3=HandoverBetterDevice`, `4=HandoverAdmin`, `5=HandoverWorldHostOnline`, `6=ShutdownSigterm` |
| 9 | `uint32_t` | `deadline_ms` (`0` = already lost; `>0` = stop mutating, write final checkpoint, send `0x0204 CheckpointReady` before deadline) |

### `0x0103` — `PlayerJoined`
| Offset | Type | Field |
|---:|---|---|
| 0 | `uint32_t` | `player_id` |
| 4 | `uint16_t` | `slot` |
| 6 | `uint8_t` | `kind` (`0=PLAYER`, `1=WORLD_HOST`) |
| 7 | `str_u16` | `name` |

### `0x0104` — `PlayerLeft`
| Offset | Type | Field |
|---:|---|---|
| 0 | `uint32_t` | `player_id` |
| 4 | `uint8_t` | `reason` (`pb::LeftReason`: `0=QUIT`, `1=TIMEOUT`, `2=KICK`, `3=REPLACED`, `4=SHUTDOWN`) |

### `0x0105` — `PlayerStateBatch`
Coalesced U0 `PlayerState` updates (flushed every 20 ms or 16 entries, max 64 per batch).
- `uint16_t count`
- Repeated `count` times:
  - `uint32_t player_id`
  - `uint16_t slot`
  - `uint32_t tick`
  - `uint16_t raw_len` (`<= 1100`)
  - `uint8_t raw_state[raw_len]` — exact packed `PlayerState` body from `docs/PROTOCOL.md` §6 (same binary decoder as U0).

### `0x0106` — `ClientIntent`
Forwarded guest gameplay intent:
- `uint32_t sender_player_id`
- `uint8_t intent_kind`, followed by kind-specific fields:

| `intent_kind` | Name | Payload Layout |
|---:|---|---|
| `1` | `ContainerOpen` | `u32 form_id, u32 plugin_index` |
| `2` | `ContainerTake` | `u32 container_form_id, u32 container_plugin_index, u64 revision, u16 count, count × (u32 form_id, u32 plugin_index, i32 delta)` |
| `3` | `QuestTrigger` | `u32 quest_form_id, u32 quest_plugin_index, u32 stage, str_u16 reason` |
| `4` | `Revive` | `u8 subkind (0=Start, 1=Cancel, 2=Done), u32 reviver_pid, u32 target_pid, u8 method, f32 health_pct` |
| `5` | `Chat` | `str_u16 text` |
| `6` | `Hit` | `u32 target_net_id, u32 weapon_form_id, u32 weapon_plugin_index, f32 damage_est, u32 flags, u32 tick` |
| `7` | `Activate` | `u32 ref_form_id, u32 ref_plugin_index, u32 kind` |
| `8` | `Pickup` | `u32 ref_form_id, u32 ref_plugin_index` |
| `9` | `DialogueLock` | `u32 npc_form_id, u32 npc_plugin_index` |

### `0x0107` — `LoadSnapshot`
Emitted after the sidecar downloads and SHA-256-verifies the latest world snapshot to `--save-dir`.
| Offset | Type | Field |
|---:|---|---|
| 0 | `uint64_t` | `rev` |
| 8 | `uint64_t` | `covers_delta_seq` |
| 16 | `uint8_t[32]` | `sha256` |
| 48 | `str_u16` | `path` (e.g. `/run-dir/saves/snap-1.ess.zst`) |

### `0x0108` — `CheckpointCommitted`
Confirms that a `0x0204 CheckpointReady` upload was committed by `coop-server`.
| Offset | Type | Field |
|---:|---|---|
| 0 | `uint64_t` | `rev` |
| 8 | `uint64_t` | `covers_delta_seq` |

---

## 3. Driver → Sidecar Messages (`0x0201..0x0208`)

### `0x0201` — `Ready`
Sent once the SE64 driver finishes initializing and is ready to receive ticks/intents.
Sidecar replies with `JoinReady` to `coop-server` and re-emits any active `LoadSnapshot` + `LeaseGranted`.
- `str_u16 world_name`
- `str_u16 build_id`

### `0x0202` — `TickAck`
Heartbeat & simulation telemetry from the driver's Present frame hook (touches `--health-file`).
| Offset | Type | Field |
|---:|---|---|
| 0 | `uint64_t` | `tick` |
| 8 | `float` | `sim_hz` |
| 12 | `uint32_t` | `actors_active` |

### `0x0203` — `WorldStateDelta`
Authority-authored world mutation forwarded on R2 with the current fencing `lease_epoch`.
| Offset | Type | Field |
|---:|---|---|
| 0 | `uint32_t` | `msg_type` (`pb::MsgType`, e.g. `70=QUEST_STAGE`, `73=GLOBAL_VAR`, `74=REF_STATE`, `76=WORLD_TIME`; `0` = raw `pb::Envelope`) |
| 4 | `uint32_t` | `data_len` |
| 8 | `uint8_t[data_len]` | protobuf payload |

### `0x0204` — `CheckpointReady`
Triggers streaming `SnapshotUploadBegin` → `BulkKind::SNAPSHOT` upload to `coop-server`.
| Offset | Type | Field |
|---:|---|---|
| 0 | `uint64_t` | `covers_delta_seq` |
| 8 | `str_u16` | `path` (readable save file path, e.g. `/run-dir/saves/cp.ess.zst`) |

### `0x0205` — `ContainerGrant`
Translated to `pb::ContainerLease` on R2 with current `lease_epoch`.
- `u32 container_form_id, u32 container_plugin_index, u32 holder_pid, u32 requester_pid, u8 granted, u64 revision`
- `u16 count`, repeated `count × (u32 form_id, u32 plugin_index, i32 count, u8 quest_item)`

### `0x0206` — `ContainerDelta`
Translated to `pb::ContainerDelta` world delta on R2 with current `lease_epoch`.
- `u32 container_form_id, u32 container_plugin_index, u32 by_player, u64 revision`
- `u16 count`, repeated `count × (u32 form_id, u32 plugin_index, i32 delta)`

### `0x0207` — `NpcStateDatagram`
Raw packed U0 `NpcState` datagram (header + entries per `docs/PROTOCOL.md` §6) sent over QUIC DATAGRAM.
- `u32 tick, u16 len, u8 raw_datagram[len]`

### `0x0208` — `PlayerGrantItem`
Translated to durable `pb::ItemGrant` on R2 (delivered immediately if target is online, or persisted in `pending_grants/<target_pid>.bin` if offline).
| Offset | Type | Field |
|---:|---|---|
| 0 | `uint32_t` | `target_pid` |
| 4 | `uint32_t` | `form_id` |
| 8 | `uint32_t` | `plugin_index` |
| 12 | `int32_t` | `count` |
| 16 | `uint8_t` | `source` (`pb::GrantSource`: `0=OTHER`, `1=DIALOGUE`, `2=QUEST_STAGE`, `3=CONTAINER`, `4=KILL`, `5=ADMIN`) |
| 17 | `uint64_t` | `client_grant_key` (`0` = none; non-zero = idempotency key) |

---

## 4. Graceful `SIGTERM` Handover Sequence

1. Container runtime sends `SIGTERM` to `coop-wh-sidecar`.
2. If holding an authority lease (`epoch > 0`):
   - Sidecar sends `LeaseRevoked { epoch, reason = 6 (ShutdownSigterm), deadline_ms }` to the driver and `Leave(LEAVE_QUIT)` to `coop-server`.
   - Driver flushes a final Skyrim save to `/run-dir/saves/...` and sends `CheckpointReady { path, covers_delta_seq }`.
   - Sidecar computes SHA-256, uploads the checkpoint over QUIC bulk stream, waits for `SnapshotCommitted`, notifies driver `CheckpointCommitted`.
   - Sidecar sends `AuthorityReleased { lease_epoch, final_delta_seq, checkpoint_rev }` to `coop-server`, waits briefly for flush, and closes QUIC with code `0`.
3. Sidecar removes `--health-file` and `--ipc-socket` and exits with code `0`.
