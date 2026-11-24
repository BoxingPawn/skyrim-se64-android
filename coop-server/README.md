# SE64 co-op server (S0/S1)

This is a thin QUIC relay and persistent-world server for the SE64 Skyrim co-op
(`docs/COOP-PLAN.md` in the main project). The server never simulates the game. It does
these jobs:
- stores the world (snapshot blobs and a delta log) and the per-player character records;
- arbitrates the simulation **authority lease** (epoch fencing, election, hand-over);
- relays player state and events, with an authority filter.

The repository holds no game data, no Skyrim assets and no secrets.

```
crates/coop-proto       protobuf schema (proto/coop.proto), framing, packed datagrams, validation
crates/coop-ess         pure-Rust Skyrim SE v12 `.ess` parser, LZ4 validator, diff & CharacterRecord extractor
crates/coop-server      server: config, auth, players, world (lease/relay/store/grants/backup), admin API
crates/coop-bot         headless test client: 1-4 bots, world-host, abusers, impairment, scenarios
crates/coop-wh-sidecar      world-host QUIC <-> local Unix IPC sidecar (`se64-coop-wh-sidecar:0.2`)
crates/coop-client-sidecar  player client QUIC <-> local Unix IPC sidecar (`se64-coop-client-sidecar:0.2`)
fuzz/                       cargo-fuzz targets (nightly; optional)
e2e/                        end-to-end test: server + bot containers on an internal network
docs/PROTOCOL.md            client-side protocol summary (for the C client, phase C1)
docs/WH-IPC.md              C-friendly binary IPC framing between `coop-wh-sidecar` and the SE64 driver
docs/CLIENT-IPC.md          C11 binary IPC framing between `coop-client-sidecar` and the SE64 client (`coop_client_ipc64.h`)
```

## Build and test

There is no Rust toolchain on the host, so everything runs in Docker:

```sh
docker run --rm -v "$PWD":/src -w /src rust:1-bookworm cargo test --workspace
docker build --target server     -t se64-coop-server:0.2 .      # ~16 MB, distroless/static, non-root
docker build --target bot        -t se64-coop-bot:0.2 .
docker build --target wh-sidecar     -t se64-coop-wh-sidecar:0.2 .      # world-host QUIC <-> Unix IPC sidecar
docker build --target client-sidecar -t se64-coop-client-sidecar:0.2 .  # player client QUIC <-> Unix IPC sidecar
sh e2e/run-e2e-docker.sh 600      # docker-run e2e (works behind a restrictive docker socket proxy)
sh e2e/run-e2e.sh 600             # the same with docker compose
```

`cargo test --workspace` runs:
- unit tests;
- property tests: random bytes never panic the decoders, roundtrips, lease and container invariants;
- in-process integration tests: a real QUIC server plus 4 bots, including a 90 s impaired acceptance run.

## Run locally

```sh
sh scripts/gen-secrets.sh                 # secrets/admin_token, secrets/world_host_token (gitignored)
mkdir -p data && sudo chown 65532:65532 data   # the container user is nonroot (65532)
docker compose up -d                      # UDP 27500 bound to 127.0.0.1 by default
docker compose logs coop-server | grep fingerprint
```

- Create an invite. The admin API listens on 127.0.0.1:9100 *inside* the container only:
  ```sh
  docker exec se64-coop coop-server invite --uses 1 --ttl 72h
  # -> {"token":"…","uri":"se64coop://127.0.0.1:27500/<token>?fp=<sha256>&w=default",…}
  ```
- Point bots at it:
  ```sh
  docker run --rm --network host se64-coop-bot:0.2 --invite '<uri>' --bots 4 --script walk --duration 60
  docker run --rm --network host se64-coop-bot:0.2 --invite '<uri>' --bots 4 --script acceptance \
      --duration 600 --loss 0.05 --delay-ms 80 --jitter-ms 30 --dup 0.01 --reorder 0.02
  ```
- Bot scripts:
  - `walk`: steady state;
  - `acceptance`: abusers, loot race, guest rejoin, rebind, authority crash, graceful leave, world-host;
  - `churn`: periodic guest rejoins;
  - `last_leaves`: the world goes dormant, then is resumed.
- The bot prints a JSON report with pass/fail per check and exits 1 on failure.

Other admin calls: `docker exec se64-coop coop-server admin GET /worlds/default` and so on:

| Method and path | Purpose |
|---|---|
| `GET /healthz` | health (open) |
| `GET /readyz` | readiness (open) |
| `GET /metrics` | Prometheus metrics (open) |
| `GET /worlds` | list worlds |
| `GET /worlds/{name}` | world details |
| `GET /worlds/{name}/snapshot-info` | inspect latest committed snapshot on disk (`TESV_SAVEGAME` `.ess` metadata or `{rev, size, sha256, is_ess: false}`) |
| `GET /worlds/{name}/characters` | list bound characters in the world (`player_id`, `character_name`, `level`, `race`, `sex`, `locked`, `updated_at`, `ref_changeform_bytes`, `base_changeform_bytes`) |
| `POST /worlds/{name}/characters/{pid}/unlock` | admin override: unlock a player's world-character binding so they can bind a different character |
| `POST /worlds/{name}/characters/{pid}/import-ess` | import raw `.ess` bytes (<= 32 MiB), validate `coop_ready` + mod-list compat + binding lock, and store the extracted `CharacterRecord` |
| `POST /worlds {"name":"x"}` | create a world |
| `POST /worlds/{name}/backup` | create atomic SHA-256-manifested backup (`{backup_id, created_at, sha256, bytes}`) |
| `GET /worlds/{name}/backups` | list available backups with timestamps, SHA-256, and sizes |
| `POST /worlds/{name}/rollback {"backup_id":"..."}` | fail-closed verified restore (requires maintenance lock; bumps world epoch) |
| `GET /worlds/{name}/grants` | list pending durable offline `ItemGrant` queues per player |
| `POST /worlds/{name}/grants {"player_id","form_id","count"}` | enqueue a durable `ItemGrant` (delivered immediately if online, else persisted) |
| `POST /invite {"world","uses","ttl_s"}` | create an invite |
| `POST /kick {"player_id"}` | kick a player |
| `POST /authority {"player_id"}` | force the lease |
| `POST /lock {"locked":true}` | maintenance lock |
| `GET /players` | list players |
| `POST /players/{id} {"banned","revoked","preferred_authority","name"}` | change a player |

All paths except healthz/readyz/metrics need `Authorization: Bearer <admin token>`. The
`coop-server admin` CLI adds that header for you and also provides ergonomic subcommands:
`coop-server admin snapshot-info [world]`,
`coop-server admin characters [world]`,
`coop-server admin unlock-character <world> <pid>`,
`coop-server admin import-ess <world> <pid> <save.ess>`,
`coop-server admin backup [world]`, `coop-server admin backups [world]`,
`coop-server admin lock [world]`, `coop-server admin rollback <backup_id> [--world <name>]`,
`coop-server admin unlock [world]`, `coop-server admin grants [world]`, and
`coop-server admin grant <player_id> <form_id> <count> [world]`.

## `.ess` Save Inspection & Snapshot Validation (`coop-ess`)

`coop-server` integrates `crates/coop-ess` directly into snapshot commits:
- Any uploaded snapshot whose payload starts with the 13-byte `TESV_SAVEGAME` magic is strictly parsed and validated (header, LZ4 decompression, plugins/ESLs, `FileLocationTable`, `GlobalDataTables`, `ChangeForms`, 128 MiB hard cap) **before** commit. Corrupted or truncated `.ess` uploads are rejected cleanly without overwriting the prior good snapshot.
- Non-`TESV_SAVEGAME` blobs (e.g. synthetic E2E test payloads) pass when `strict_ess_snapshots = false` (default), and are rejected when `strict_ess_snapshots = true` (`COOP_STRICT_ESS_SNAPSHOTS=true`).
- **Fixed-character-per-world binding (COOP-PLAN §0 & §6.6):** the first `CharacterUpload` (or admin `import-ess`) for a player in a world binds and locks their character identity (`character_name`, `race_editor_id`, `sex`, `bound_at`, `bound_plugin_compat_hash`, `locked = true`) in `characters/<pid>/binding.json`. Live progression updates (level, inventory/changeforms, position, stats) succeed atomically; attempting to swap to a different character is rejected (`REJECTED_MESSAGE: "character locked to world"`) unless an admin explicitly runs `unlock-character <world> <pid>`. Non-zero `plugin_compat_hash` values are checked fail-closed against the world's mod list. `coop-ess` reports also include `in_sleeping_giant_inn` (matching cell FormID `0x000133C6` `RiverwoodSleepingGiantInn` or `"Sleeping Giant Inn"` case-insensitively).
- Inspect the latest committed snapshot of a running world with:
  ```sh
  docker exec se64-coop coop-server admin snapshot-info default
  ```
- Offline CLI inspection, save diffing (e.g. Odin ARM64 vs Linux x86-64 interchange), and `CharacterRecord` extraction:
  ```sh
  coop-ess inspect <save.ess> [--json] [--expect-compat <64-hex>]
  coop-ess diff <save_a.ess> <save_b.ess> [--json]
  coop-ess extract-character <save.ess> --out <char.pb> [--json]
  ```

## Configuration

The server reads `/data/config.toml`. If the file is missing, the defaults apply. Environment
overrides: `COOP_<KEY>` for top-level keys and `COOP_LIMITS__<KEY>` for `[limits]`.

| key | default | meaning |
|---|---|---|
| `listen` | `0.0.0.0:27500` | QUIC UDP address (the only published port) |
| `admin_listen` | `127.0.0.1:9100` | admin HTTP; must be loopback (validated) |
| `public_addr` | listen (0.0.0.0 → 127.0.0.1) | host:port written into invite URIs |
| `data_dir` | `/data` | worlds, players, invites, TLS |
| `default_world` | `default` | created on first start; `Hello.world` empty = this world |
| `max_players` | 4 | players online per world (a world-host does not count) |
| `max_registered_players` | 64 | invited players in total |
| `idle_timeout_s` / `keep_alive_ms` | 5 / 1000 | QUIC idle timeout = authority crash detection |
| `handover_graceful_s` | 10 | deadline for AuthorityReleased |
| `scene_defer_max_s` | 60 | SceneBusy defers a non-forced hand-over |
| `keep_snapshots` / `keep_character_revs` / `keep_backups` | 20 / 50 / 10 | retention |
| `snapshot_max_bytes` / `character_max_bytes` | 100 MiB / 1 MiB | upload limits |
| `snapshot_magic_hex` | "" | optional required prefix of snapshot uploads |
| `strict_ess_snapshots` | `false` | reject non-`TESV_SAVEGAME` snapshot uploads (`TESV_SAVEGAME` uploads are always strictly validated) |
| `max_delta_tail` | 200000 | deltas kept after the newest snapshot |
| `container_lease_idle_s` | 60 | shared-container lease timeout |
| `upload_expiry_s` | 86400 | partial uploads are kept this long for resuming |
| `tls_cert` / `tls_key` | `<data>/tls/*.pem` | self-signed certificate, generated if missing |
| `admin_token_file` | none | Docker secret; none = admin write API disabled |
| `world_host_token_file` | none | privileged world-host credential; none = world-hosts disabled |
| `log_level` / `log_format` | `info` / `json` | tracing; tokens are never logged, chat text is not logged at info |
| `persist_interval_s` | 30 | world.json flush interval (also written on every lease/commit/join) |
| `conn_per_ip_per_min` | 5 | new connections per source IP (after QUIC address validation) |
| `require_retry` | true | QUIC Retry address validation (anti-amplification) |
| `[limits]` | datagrams 60/s (burst 120), world 50/s, chat 2/s (burst 5), control 10/s, bytes 64 KiB/s, bulk 1 MiB/s, kick at 50 strikes (decay 1/s), send queue 2048 | per connection |

Data layout under `/data`:
- `players.json`, `invites.json`: tokens as SHA-256 hashes only;
- `tls/`;
- `worlds/<name>/world.json`: compat hash, lease epoch, snapshot list;
- `worlds/<name>/snapshots/<rev>.ess.zst` + `.meta.json`;
- `worlds/<name>/deltas/<from_seq>.log`: framed Envelopes, fsync per delta;
- `worlds/<name>/characters/<pid>/<rev>.pb` + `binding.json` (immutable world-character identity & lock metadata, captured in backups/rollbacks);
- `worlds/<name>/uploads/`: resumable;
- `worlds/<name>/events.log`;
- `last-run-stats.json`: written on shutdown.

## Exposure options (documentation only; nothing is exposed by default)

The compose file binds UDP 27500 to `127.0.0.1` unless `COOP_BIND` is set.

1. **Tailscale / WireGuard (recommended).** Nothing is opened on the router.
   - Run Tailscale on the Unraid host (plugin) or as a sidecar container.
   - Set `COOP_BIND=<tailnet IP>` and `COOP_PUBLIC_ADDR=<tailnet IP or MagicDNS name>:27500`.
   - Friends install Tailscale on Android or Linux and join your tailnet (or you share the node).
   - It works through CGNAT.
2. **Router port-forward.**
   - Forward UDP 27500 to the server and set `COOP_BIND=0.0.0.0`.
   - Use a DynDNS name in `COOP_PUBLIC_ADDR`.
   - Traffic is TLS 1.3 (QUIC), clients pin the certificate fingerprint from the invite, and access needs an invite token.
   - The server stays reachable by anyone on the internet: rate limits, Retry address validation and the per-IP connection limit are the only defences.
3. **LAN only:** `COOP_BIND=<LAN IP>`.

For the world-host (a headless SE64 authority instance on the same box, COOP-PLAN §4.10), `docker-compose.yml` defines an internal `coopnet` network and an opt-in `world-host-1` service under `profiles: ["worldhost"]` (not started by default `docker compose up`). It mounts game data and the private SE64 build read-only, exposes no ports, and authenticates with `host_token` from `secrets/world_host_token`, never with an invite.

## Security defaults

- Invite tokens are 128-bit, player tokens 256-bit, all from the OS RNG. Only SHA-256 hashes are stored, and lookups use constant-time comparison over all entries.
- Player tokens are rotated on every join and can be revoked.
- The admin API listens only on loopback inside the container (checked at start) and needs a bearer token from a file (Docker secret).
- The image contains no secrets, runs as non-root (65532), works with a read-only root fs, has no shell, and drops all capabilities in compose.
- Input hardening:
  - frames are limited to 64 KiB, strings and lists are bounded, enums are range-checked;
  - floats must be finite and positions within 1e6;
  - strict datagram lengths;
  - the authority/epoch filter;
  - token buckets and strikes;
  - 5 new connections per IP per minute;
  - QUIC Retry.
