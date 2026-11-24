# SE64 co-op wire protocol (client summary for C1)

Protocol major 1, minor 0. Source of truth: `crates/coop-proto/proto/coop.proto`
(generate C code with nanopb or protobuf-c). The Rust reference client is
`crates/coop-bot/src/client.rs`; every rule below is exercised by its tests.

## 1. Transport

- QUIC v1 (RFC 9000) with DATAGRAM frames (RFC 9221), TLS 1.3 only.
- ALPN `se64coop/1`. SNI: any (the bot sends `se64coop`).
- One UDP port (default 27500).
- The client should use keep-alive 1 s; the server uses a 5 s idle timeout (= crash detection).
- Datagram payload must be <= 1100 bytes. That keeps UDP packets <= 1200 B.
- QUIC connection migration is enabled on the server: Wi-Fi to mobile, or a new local port, keeps the session (tested with a socket rebind).
- The server uses QUIC Retry (address validation) before it accepts a connection.

## 2. Invite URI and certificate pinning

```
se64coop://<host>:<port>/<invite-token>?fp=<sha256-hex>&w=<world>
```
- `invite-token`: 32 hex characters (128 random bits). It is single- or limited-use and expires. The server stores only its SHA-256.
- `fp`: lowercase hex SHA-256 of the server certificate's **DER** encoding.
  - The certificate is self-signed and generated on the server's first start; there is no CA.
  - The client MUST reject the handshake if the end-entity certificate hash differs. Ignore names, dates and the chain; keep the TLS 1.3 signature check.
  - Reference implementation: `Pinned` verifier in `client.rs`.
- `w`: world name (informational; the invite itself names the world on the server).

## 3. Streams

| Channel | QUIC | Direction | First byte | Content |
|---|---|---|---|---|
| R1 control | the one bidi stream, opened by the client | both | none | frames |
| R2 world | one uni stream per direction | both | `0x02` | frames |
| R3 chat | one uni stream per direction | both | `0x03` | frames |
| B bulk | a new uni stream per transfer | both | `0x04` | BulkHeader frame + raw bytes |
| U0 | DATAGRAM | both | none | packed datagrams (§6) |

- Open at most one R2 and one R3 stream per connection. A second one is a protocol error.
- The server opens its R2/R3 streams lazily, on the first message of that kind.

## 4. Frames and Envelope

`u32 little-endian length (1..=65536)` followed by an `Envelope` (protobuf):

| field | set by | meaning |
|---|---|---|
| `type` | sender | `MsgType` number |
| `seq` | sender | per stream: starts at 1, +1 per frame. On R1 the Hello is seq 1. A gap or a repeat makes the server close the connection. |
| `lease_epoch` | sender | the current lease epoch on world-mutating messages from the authority (fencing); 0 otherwise |
| `payload` | sender | the encoded message |
| `server_time_us` | server | server clock on forward |
| `sender_player_id`, `sender_conn_gen` | server | who sent it, and which connection of that player (`seq` restarts per connection) |
| `delta_seq` | server | position in the world delta log (accepted world deltas only) |

Unknown `type` values from the server should be skipped (forward compatibility). The server
treats unknown types from clients as a protocol error.

## 5. Session flow

1. Open a bidi stream and send `Hello` (seq 1):
   - `proto_major` 1, `proto_minor` 0;
   - `world_compat_hash` (32 bytes, equal across platforms, see COOP-PLAN §3.2);
   - `platform`, `build_id`, `device_model`, `device_score` (0..65535), `can_be_authority`, `display_name` (<= 24 bytes, no control characters);
   - exactly one credential:
     - `invite_token` (first join: registers a new player);
     - `player_token` (32 bytes, every later join);
     - `host_token` (privileged world-host instance only);
   - optional `world` (empty = the default world), and `join_trigger` (reserved).
2. The server answers with `Welcome` or `Reject`.
   - `Reject` codes: VERSION_MISMATCH, COMPAT_MISMATCH, BAD_TOKEN, FULL (4 players online), BANNED, RATE_LIMIT, WORLD_LOCKED, PROTOCOL_ERROR, UNKNOWN_WORLD.
   - `Welcome` contains `player_id`, `slot` (0-3; 4 = world-host), `server_time_us`, `WorldInfo` and `has_character`.
   - **`player_token` is rotated on every join. Store the new one before using the session; the old one is now invalid.**
3. Next the server sends:
   - a `PlayerJoined` per member already online (with the cached appearance);
   - `DeltaTail` batch(es) on R2: all accepted deltas after the newest snapshot, `last=true` on the final batch;
   - `AuthorityGrant` if this client was elected;
   - `WorldInfo` updates whenever something changes.
4. Late join:
   1. send `SnapshotRequest{have_rev, have_sha}`;
   2. the server answers `SnapshotOffer`. If not `up_to_date`, a bulk stream (kind SNAPSHOT) follows;
   3. verify the SHA-256;
   4. load the snapshot;
   5. apply the DeltaTail entries with `delta_seq > snapshot covers_delta_seq` in order;
   6. send `JoinReady`.
   - `SnapshotRequest.offset` resumes a partial download of the same rev.
5. Leave: send `Leave`.
   - A guest's connection then closes.
   - The authority first receives `AuthorityHandoverBegin` (§7).
   - Closing without `Leave` is treated as a timeout.

## 6. Datagrams (U0), little-endian, packed

Header (8 bytes): `u8 tag | u8 proto_minor | u16 sender_slot | u32 tick`. The server overwrites `sender_slot` on forward.

| tag | body |
|---|---|
| 1 PlayerState | see the table below (50 B + 3 B per anim var, at most 8 vars) |
| 2 NpcState | `u8 count (1..=12)`, then per entry `u32 net_id` + a PlayerState body. Authority only. |
| 3 ClockPing | `u64 client_send_us` |
| 4 ClockPong | `u64 client_send_us, u64 server_recv_us, u64 server_send_us` (server → client) |

PlayerState body:

| offset | type | field |
|---|---|---|
| 0 | u64 | sample_time_us (server clock estimate) |
| 8 | u32 | cell_or_worldspace form id (interest filter key) |
| 12 | u8 | flags: 1 interior, 2 sneak, 4 sprint, 8 weapon drawn, 16 mounted, 32 swimming, 64 dead/downed, 128 in dialogue |
| 13 | f32 × 3 | pos, finite and abs <= 1e6 |
| 25 | f32 | rot_z |
| 29 | f32 | rot_x |
| 33 | i16 × 3 | vel (cm/s) |
| 39 | u8 | move_dir |
| 40 | u8 | speed |
| 41 | u16 | anim_state_id |
| 43 | u8 | n vars (<= 8), then n × (u8 index, u16 value) |
| ... | u16 × 3 | health, magicka, stamina percent × 100 (<= 10000) |

- Decoding is strict: exact length, no trailing bytes.
- Golden vector (64 bytes, `datagram.rs` test `golden_player_state`):
  `0100 0200 2a000000 0807060504030201 3c000000 0c 0000c03f 000000c0 00107a44 00004040 000000bf 6400 38ff 0000 07 c8 3412 02 01cdab 090200 1027 8813 0100`
- Clock: `offset = ((server_recv - client_send) + (server_send - client_recv)) / 2`. Use the median of the last 8 samples. Ping every 1 s, and every 250 ms during the first 5 s.
- Interest filter: the authority receives every PlayerState; other members receive a PlayerState only when the sender's cell equals theirs or either cell is 0.

## 7. Authority lease

- At most one online member holds the lease. `lease_epoch` only grows, and it is persisted before every grant.
- Election order:
  1. world-host;
  2. the player pinned as preferred authority;
  3. `device_score`;
  4. the longest online time.
  - `can_be_authority=false` never wins.
- **First join into an empty world:** `AuthorityGrant{lease_epoch, last_delta_seq, load_snapshot_first}`. If `load_snapshot_first` is set, download and load the snapshot before mutating the world.
- **Graceful hand-over:**
  1. the server sends `AuthorityHandoverBegin{lease_epoch, reason, deadline_ms}`. Reasons: LEAVING, BACKGROUND, BETTER_DEVICE, WORLD_HOST_ONLINE, ADMIN;
  2. the authority stops mutating, uploads a checkpoint snapshot, then sends `AuthorityReleased{lease_epoch, final_delta_seq, checkpoint_rev}`;
  3. the server grants epoch+1 to the next elected member. Everyone gets `AuthorityChanged`;
  4. if the deadline (10 s) passes first, the server forces the move.
  - `SceneBusy{active}` from the authority defers BETTER_DEVICE / WORLD_HOST_ONLINE hand-overs for up to 60 s.
- **Crash:** a 5 s transport timeout makes the server grant the lease to the next elected member at once, with `ChangeReason=CRASH`.
- **Nobody left:** the world goes DORMANT (`AuthorityChanged{new_authority: 0}`).
- **Fencing:** every world-mutating message must carry `Envelope.lease_epoch == current epoch` from the holder. Otherwise it is dropped with `Notice{STALE_EPOCH}`. That notice is not a strike.

## 8. Routing table (what the server accepts from whom)

| Messages | From | Route |
|---|---|---|
| Equipment, CellChange, CharacterAppearance, PlayerDowned, PlayerOut, ReviveStart/Cancel (reviver), ReviveDone (target), Chat, Ping | anyone, about themselves only (the server stamps the id; a different non-zero id is a violation) | broadcast |
| SpellCast | the caster, or the authority for NPC casters | broadcast |
| HealthUpdate, Death | about yourself, or the authority (any target) | broadcast |
| HitRequest, ActivateRequest, PickupRequest, DialogueLockRequest, QuestStageRequest | guests (requester/attacker stamped) | the authority only |
| ContainerOpenRequest | anyone | the server lease table: one holder per container, 60 s idle timeout. Granted to a guest → forwarded to the authority, which broadcasts `ContainerLease` with the contents. Granted to the authority itself → the server broadcasts `ContainerLease{granted:true, holder:authority, contents:[]}` directly (`sender_player_id=0`), since the authority already knows the contents locally. Denied → `ContainerLease{granted:false, holder}` to the requester. |
| ContainerDelta | lease-holding guest → authority; authority → delta (`by_player=0` stamped to authority) | |
| ContainerClose | the lease holder | broadcast; frees the lease |
| QuestStage, QuestObjective, GlobalVar, RefState, WorldTime, ActivateResult, PickupResult, DropItem, ContainerDelta | authority + epoch | **world delta**: appended to the log (fsync), `delta_seq` stamped, sent to everyone **including the authority** (its acknowledgement) |
| DialogueLockGrant, DialogueTopic, QuestSnapshot, ContainerLease | authority + epoch | broadcast (not logged) |
| PlayerHit (→ victim), LiveState (→ `for_player`) | authority + epoch | one player |
| ItemGrant (`101`) | authority + epoch | persisted atomically in `/data/worlds/<world>/pending_grants/<target_pid>.bin` with a monotonic `grant_id` (idempotently deduplicated by `client_grant_key` and `grant_id`); delivered immediately on R2 if target is online, and automatically redelivered on every rejoin until acknowledged |
| ItemGrantAck (`102`) | target player | removes `grant_id` from the sender's `pending_grants/<pid>.bin` and records the acked `grant_id`/`client_grant_key` to prevent duplicate delivery |
| PartyWipe, server-only types | never from clients | violation |

## 9. Storage transfer

- **Snapshot upload** (authority only):
  1. send `SnapshotUploadBegin{base_rev, lease_epoch, covers_delta_seq, size, sha, game_time, net_ids}`;
  2. receive `SnapshotUploadAck{upload_id, next_offset}`. A non-zero `next_offset` resumes a partial upload;
  3. open a bulk stream: `BulkHeader{kind SNAPSHOT, upload_id, offset = next_offset, size, sha256}` followed by the remaining raw bytes;
  4. the server verifies the size and SHA-256, the lease epoch (still the holder, unchanged epoch) and `base_rev` (still current), then answers `SnapshotCommitted{rev}`;
  5. any failure → `Notice{UPLOAD_FAILED|CONFLICT|STALE_EPOCH}`.
- **Character:**
  - upload: a bulk stream `BulkHeader{kind CHARACTER, size <= 1 MiB, sha256}` + an encoded `CharacterUpload{rec, base_rev}`. The answer is `CharacterStored{rev}`, or `Notice CONFLICT` if `base_rev` is stale;
  - download: `CharacterDownload{}` → a bulk stream with the `CharacterRecord`.
- Bulk uploads are throttled to 1 MiB/s per connection (they wait; they are not dropped).

## 10. Limits and abuse handling

- Token buckets per connection:
  - datagrams 60/s (burst 120);
  - R2 50/s;
  - R3 2/s (burst 5);
  - R1 10/s;
  - 64 KiB/s for all non-bulk bytes.
- An over-budget message is dropped and adds a strike. Validation or authority violations add 5 strikes. At 50 strikes (decaying 1/s) the connection is closed.
- Malformed frames, a seq gap, an unknown message type or a bad stream channel close the connection at once.
- New connections: at most 5 per source IP per minute, after QUIC address validation.
- Close codes: 0 normal, 1 protocol, 2 kick, 3 replaced (same player connected again), 4 server shutdown, 5 rate limit, 6 rejected, 7 slow consumer (send queue full).

## 11. Reserved for later phases

- `RequestJoin`, `Hello.join_trigger`: join from the Sleeping Giant Inn trigger.
- `PartyWipe`: server-decided.
- `QuestStageRequest` semantics.
- `LiveState` content.
- `TransferAuthority` is not in the v2 schema; the admin uses `POST /authority`.

## 12. World-host contract (v3 / Spike H0-H1 readiness)

The server already implements the v2→v3 world-host authority bridge on `se64coop/1`:
- **Network:** internal Docker network `coopnet` (`internal: true`, no published ports); the world-host connects to `coop-server:27500` with certificate pinning.
- **Auth:** `Hello.host_token` matching `COOP_WORLD_HOST_TOKEN_FILE` (>= 32 chars, SHA-256 constant-time checked). Never uses an invite or a player slot.
- **Identity:** fixed `player_id = 1_000_000` (`WORLD_HOST_PID`), `slot = max_players`, `MemberKind::WORLD_HOST`. Has no `CharacterRecord` (rejected on upload).
- **Lease priority:** outranks every player (including pinned `preferred_authority`). Joining preempts an active client authority with `HandoverReason::WORLD_HOST_ONLINE` (deferrable by `SceneBusy`). If the world-host crashes, the server falls back to client authority within the 5 s idle timeout (`ChangeReason::CRASH`).
- **World-host sidecar (`crates/coop-wh-sidecar`):** lightweight Rust sidecar (`se64-coop-wh-sidecar:0.2`, distroless static nonroot) connecting over QUIC with DER SHA-256 cert pinning + `Hello.host_token` + exponential-backoff reconnect with jitter, bridging to the headless SE64 C driver over `/run-dir/wh.sock` (`0600`). See `docs/WH-IPC.md` for the complete binary IPC contract and `SIGTERM` graceful handover sequence.
- **Offline `ItemGrant` queue (S2):** durable per-player queue (`/data/worlds/<world>/pending_grants/<player_id>.bin`, capped at 256 pending grants / 256 KiB, atomic temp+rename) with monotonic `grant_id`, idempotent dedup, automatic delivery on rejoin, and ack-only removal (`ItemGrantAck`).
- **Backups & rollback (S2):** `POST /worlds/{name}/backup` (atomic SHA-256-manifested backup under `/data/worlds/{name}/backups/<backup_id>/`, configurable `keep_backups`), `GET /worlds/{name}/backups`, and fail-closed `POST /worlds/{name}/rollback` (requires maintenance lock, verifies SHA-256 manifest before touching live files, atomically restores snapshots + deltas + characters + pending grants, bumps `lease_epoch`).
