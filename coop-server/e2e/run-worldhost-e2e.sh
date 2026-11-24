#!/bin/sh
# SE64 Co-op Phase H1.4 Full Multi-Container Stack E2E Test:
#   `se64-coop-server:0.2` + `se64-worldhost:0.2` (mock driver) + `se64-coop-bot:0.2`
#
# Isolated internal Docker network only (ZERO published ports, ZERO game data).
# Verifies:
#   1. `se64-worldhost:0.2` builds cleanly and both `coop-server` and `se64-worldhost`
#      reach Docker `healthy` with `--read-only`, `--cap-drop ALL`, non-root `65532`.
#   2. `se64-worldhost` takes authority (`authority=1000000`), streams quest deltas &
#      NPC datagrams while `se64-coop-bot:0.2` connects simultaneously as guests!
#   3. `docker stop -t 15` (SIGTERM) on `se64-worldhost` triggers graceful checkpoint
#      upload (`rev=1`, `size=6144`) and clean exit code `0`, leaving world `DORMANT`
#      with `authority=null`.
#   4. `coop-server admin backup default` creates a SHA-256-verified backup of the
#      committed world state.
#   5. Cleans up ALL temporary containers and networks (0 leftover).
#
# Usage:
#   sh e2e/run-worldhost-e2e.sh [scratch_dir] [whloop_src_dir]
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
PROJECT_ROOT="$(cd "$HERE/../.." && pwd)"
SCRATCH="${1:-$PROJECT_ROOT/.work/agents/se64-opus-whdocker/e2e-run}"
WHLOOP_SRC="${2:-$PROJECT_ROOT/.work/agents/se64-opus-whloop/src}"

to_host_path() {
    printf '%s' "$1"
}

HSCRATCH="$(to_host_path "$SCRATCH")"
HWHLOOP_SRC="$(to_host_path "$WHLOOP_SRC")"

TAG="whdocker-$$"
NET="se64-${TAG}-net"
SRV="se64-${TAG}-srv"
WH="se64-${TAG}-wh"
BOT="se64-${TAG}-bot"

cleanup() {
    rc=$?
    docker rm -f "$BOT" "$WH" "$SRV" >/dev/null 2>&1 || true
    docker network rm "$NET" >/dev/null 2>&1 || true
    exit $rc
}
trap cleanup EXIT INT TERM

[ -f "$WHLOOP_SRC/check_coop_wh_loop_live64.c" ] || {
    echo "[wh-e2e] ERROR: missing $WHLOOP_SRC/check_coop_wh_loop_live64.c" >&2
    exit 2
}

rm -rf "$SCRATCH" 2>/dev/null || docker run --rm -v "$(to_host_path "$(dirname "$SCRATCH")"):/parent" \
    debian:bookworm-slim rm -rf "/parent/$(basename "$SCRATCH")"
mkdir -p "$SCRATCH/data" "$SCRATCH/secrets" "$SCRATCH/se64/bin" "$SCRATCH/se64/dxgi-null" \
         "$SCRATCH/se64/lib" "$SCRATCH/report" "$SCRATCH/logs"
chmod 0777 "$SCRATCH/data" "$SCRATCH/report" "$SCRATCH/se64/bin"

head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$SCRATCH/secrets/admin_token"
head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$SCRATCH/secrets/world_host_token"
chmod 0644 "$SCRATCH/secrets/admin_token" "$SCRATCH/secrets/world_host_token"

echo "[wh-e2e] 1. Building se64-worldhost:0.2..."
docker build -f "$HERE/worldhost/Dockerfile.worldhost" -t se64-worldhost:0.2 "$HERE/worldhost" \
    > "$SCRATCH/logs/docker-build.log" 2>&1
WH_SIZE="$(docker images --format '{{.Size}}' se64-worldhost:0.2 | head -n 1)"
echo "[wh-e2e]    built se64-worldhost:0.2 (size=$WH_SIZE)"

echo "[wh-e2e] 2. Compiling mock world-host driver against Debian 12 glibc (rust:1-bookworm)..."
docker run --rm --user "$(id -u):$(id -g)" \
    -v "$HWHLOOP_SRC:/src:ro" \
    -v "$HSCRATCH/se64/bin:/out" \
    rust:1-bookworm \
    gcc -std=c11 -O2 -Wall -Wextra -Werror \
        -I/src /src/check_coop_wh_loop_live64.c -o /out/se64_worldhost_driver -lm
chmod 0755 "$SCRATCH/se64/bin/se64_worldhost_driver"
echo "[wh-e2e]    compiled $SCRATCH/se64/bin/se64_worldhost_driver"

echo "[wh-e2e] 3. Creating isolated internal Docker network $NET (0 published ports)..."
docker network create --internal "$NET" >/dev/null

echo "[wh-e2e] 4. Starting se64-coop-server:0.2 (--read-only, --cap-drop ALL, non-root 65532)..."
docker run -d --name "$SRV" --network "$NET" --network-alias coop-server \
    --read-only --tmpfs /tmp:size=16m,mode=1777 \
    --cap-drop ALL --security-opt no-new-privileges:true --memory 512m \
    --health-interval=2s --health-start-period=1s \
    -v "$HSCRATCH/data:/data" \
    -v "$HSCRATCH/secrets/admin_token:/run/secrets/coop_admin_token:ro" \
    -v "$HSCRATCH/secrets/world_host_token:/run/secrets/coop_world_host_token:ro" \
    -e COOP_ADMIN_TOKEN_FILE=/run/secrets/coop_admin_token \
    -e COOP_WORLD_HOST_TOKEN_FILE=/run/secrets/coop_world_host_token \
    -e COOP_PUBLIC_ADDR=coop-server:27500 \
    -e COOP_CONN_PER_IP_PER_MIN=100 \
    -e COOP_IDLE_TIMEOUT_S=2 \
    -e COOP_KEEP_ALIVE_MS=500 \
    se64-coop-server:0.2 serve --bootstrap-invite /data/bootstrap-invite.uri --bootstrap-uses 16 >/dev/null

i=0
until [ "$(docker inspect -f '{{.State.Health.Status}}' "$SRV")" = "healthy" ]; do
    i=$((i + 1))
    if [ "$i" -gt 30 ]; then
        echo "[wh-e2e] ERROR: coop-server never became healthy" >&2
        docker logs "$SRV" 2>&1 | tail -n 30 >&2
        exit 10
    fi
    sleep 1
done

FP="$(docker logs "$SRV" 2>&1 | python3 -c 'import json,sys
for line in sys.stdin:
    line = line.strip()
    if line.startswith("{"):
        try:
            j = json.loads(line)
            if "fingerprint" in j:
                print(j["fingerprint"])
                break
        except Exception:
            pass
')"
[ -n "$FP" ] || { echo "[wh-e2e] ERROR: could not extract cert fingerprint" >&2; exit 10; }
printf '%s\n' "$FP" > "$SCRATCH/secrets/server.crt.sha256"
chmod 0644 "$SCRATCH/secrets/server.crt.sha256"

SRV_POSTURE="$(docker inspect -f 'user={{.Config.User}} ro={{.HostConfig.ReadonlyRootfs}} capdrop={{.HostConfig.CapDrop}}' "$SRV")"
echo "[wh-e2e]    coop-server healthy ($SRV_POSTURE) fp=$FP"

admin_call() {
    docker run --rm --network "container:$SRV" \
        --read-only --tmpfs /tmp:size=8m,mode=1777 \
        --cap-drop ALL --security-opt no-new-privileges:true \
        -v "$HSCRATCH/secrets/admin_token:/run/secrets/coop_admin_token:ro" \
        -e COOP_ADMIN_TOKEN_FILE=/run/secrets/coop_admin_token \
        se64-coop-server:0.2 admin "$@"
}

echo "[wh-e2e] 5. Starting se64-worldhost:0.2 (--read-only, --cap-drop ALL, non-root 65532, default compat hash)..."
docker run -d --name "$WH" --network "$NET" \
    --read-only \
    --tmpfs /run-dir:size=128m,mode=0700,uid=65532,gid=65532 \
    --tmpfs /tmp:size=32m,mode=1777 \
    --cap-drop ALL --security-opt no-new-privileges:true --memory 512m \
    --health-interval=2s --health-start-period=1s \
    -v "$HSCRATCH/se64:/se64:ro" \
    -v "$HSCRATCH/secrets/world_host_token:/secrets/world_host_token:ro" \
    -v "$HSCRATCH/secrets/server.crt.sha256:/secrets/server.crt.sha256:ro" \
    -e COOP_SERVER_ADDR=coop-server:27500 \
    -e COOP_WORLD_NAME=default \
    -e COOP_WH_NAME=world-host-1 \
    -e COOP_WH_MOCK_MODE=1 \
    -e SE64_SIM_HZ=30 \
    se64-worldhost:0.2 >/dev/null

i=0
until [ "$(docker inspect -f '{{.State.Health.Status}}' "$WH")" = "healthy" ]; do
    i=$((i + 1))
    WH_ST="$(docker inspect -f '{{.State.Status}}' "$WH")"
    if [ "$WH_ST" = "exited" ] || [ "$i" -gt 20 ]; then
        echo "[wh-e2e] ERROR: se64-worldhost failed to become healthy (status=$WH_ST)" >&2
        docker inspect -f '{{json .State.Health}}' "$WH" >&2
        docker logs "$WH" 2>&1 | tail -n 40 >&2
        exit 11
    fi
    sleep 0.5
done

WH_POSTURE="$(docker inspect -f 'user={{.Config.User}} ro={{.HostConfig.ReadonlyRootfs}} capdrop={{.HostConfig.CapDrop}}' "$WH")"
echo "[wh-e2e]    se64-worldhost healthy ($WH_POSTURE)"

# Verify hardening flags on both containers programmatically.
python3 - "$SRV_POSTURE" "$WH_POSTURE" <<'PY'
import sys
for label, p in [("coop-server", sys.argv[1]), ("se64-worldhost", sys.argv[2])]:
    assert "ro=true" in p, f"{label} not read-only: {p}"
    assert "capdrop=[ALL]" in p, f"{label} missing cap_drop ALL: {p}"
    assert ("user=65532" in p or "user=nonroot" in p), f"{label} not non-root: {p}"
print("[wh-e2e]    security posture assertions PASS (both non-root, read-only, cap-drop ALL)")
PY

# Wait briefly for mock driver to finish MQ101 10->20->30 (delta_seq >= 4) before bot joins.
i=0
WORLD_PRE=""
while [ "$i" -lt 25 ]; do
    WORLD_PRE="$(admin_call GET /worlds/default)"
    if python3 -c 'import json,sys; w=json.loads(sys.argv[1]); sys.exit(0 if w.get("authority")==1000000 and w.get("delta_seq",0)>=4 else 1)' "$WORLD_PRE"; then
        break
    fi
    i=$((i + 1))
    sleep 0.2
done
echo "[wh-e2e] 6. Pre-bot world state: $WORLD_PRE"
python3 - "$WORLD_PRE" <<'PY'
import json, sys
w = json.loads(sys.argv[1])
assert w["authority"] == 1000000, f"expected authority 1000000, got {w}"
assert w["lease_epoch"] >= 1, f"expected lease_epoch >= 1, got {w}"
assert w["delta_seq"] >= 4, f"expected delta_seq >= 4 (MQ101 10/20/30 + WorldTime), got {w}"
assert w["state"] == "ACTIVE", f"expected state ACTIVE, got {w}"
print(f"[wh-e2e]    world-host authority PASS (authority={w['authority']}, epoch={w['lease_epoch']}, delta_seq={w['delta_seq']}, state={w['state']})")
PY

echo "[wh-e2e] 7. Running se64-coop-bot:0.2 (2 guest bots, 9 s walk) simultaneously with se64-worldhost..."
docker run -d --name "$BOT" --network "$NET" \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/data:/data:ro" \
    -v "$HSCRATCH/report:/report" \
    se64-coop-bot:0.2 \
    --invite @/data/bootstrap-invite.uri \
    --server coop-server:27500 \
    --bots 2 \
    --script walk \
    --duration 9 \
    --report /report/bot-report.json >/dev/null

# Verify simultaneous membership (world-host + 2 guests = 3 online) and live authority mid-session.
i=0
WORLD_SIMUL=""
while [ "$i" -lt 30 ]; do
    WORLD_SIMUL="$(admin_call GET /worlds/default)"
    if python3 -c 'import json,sys; w=json.loads(sys.argv[1]); sys.exit(0 if w.get("authority")==1000000 and len(w.get("online",[]))==3 else 1)' "$WORLD_SIMUL"; then
        break
    fi
    i=$((i + 1))
    sleep 0.2
done
echo "[wh-e2e]    simultaneous world state (world-host + 2 guests): $WORLD_SIMUL"
python3 - "$WORLD_PRE" "$WORLD_SIMUL" <<'PY'
import json, sys
pre = json.loads(sys.argv[1])
sim = json.loads(sys.argv[2])
assert sim["authority"] == 1000000, f"expected authority 1000000 while guests online, got {sim}"
assert sim["lease_epoch"] == pre["lease_epoch"], f"unexpected lease churn: {pre['lease_epoch']} -> {sim['lease_epoch']}"
assert len(sim["online"]) == 3, f"expected 3 simultaneous members (world-host + 2 guests), got {sim['online']}"
assert sim["relay_count"] > pre["relay_count"], f"expected relay_count to grow ({pre['relay_count']} -> {sim['relay_count']})"
names = sorted(m["name"] for m in sim["online"])
print(f"[wh-e2e]    simultaneous session PASS (online={names}, authority=1000000, relay_count={pre['relay_count']}->{sim['relay_count']})")
PY

BOT_RC="$(timeout 30 docker wait "$BOT")"
docker logs "$BOT" > "$SCRATCH/logs/bot.log" 2>&1
docker rm -f "$BOT" >/dev/null 2>&1 || true
if [ "$BOT_RC" != "0" ]; then
    echo "[wh-e2e] ERROR: coop-bot exited non-zero ($BOT_RC)" >&2
    cat "$SCRATCH/logs/bot.log" >&2
    exit 12
fi

python3 - "$SCRATCH/report/bot-report.json" <<'PY'
import json, sys
rep = json.load(open(sys.argv[1]))
assert rep["pass"] is True, f"coop-bot checks failed: {rep}"
assert rep["errors"] == [], f"unexpected coop-bot errors: {rep['errors']}"
assert rep["stats"].get("quest_bytes", 0) > 0, f"expected guest bots to receive world-host quest deltas: {rep['stats']}"
assert rep["stats"].get("lease_epochs", {}) == {}, f"expected zero authority churn away from world-host: {rep['stats']}"
print(f"[wh-e2e]    coop-bot PASS (checks={len(rep['checks'])}/{len(rep['checks'])}, quest_bytes={rep['stats']['quest_bytes']}, ps={rep['stats']['playerstate_delivered']}/{rep['stats']['playerstate_expected']}, p50={rep['stats'].get('e2e_playerstate_latency_p50_ms')}ms)")
PY

# Verify world-host is still healthy & wait up to 5 s for guest bots to idle-timeout so only world-host remains.
[ "$(docker inspect -f '{{.State.Health.Status}}' "$WH")" = "healthy" ] || {
    echo "[wh-e2e] ERROR: se64-worldhost became unhealthy during guest bot run" >&2
    docker logs "$WH" 2>&1 | tail -n 30 >&2
    exit 12
}
i=0
while [ "$i" -lt 25 ]; do
    W_MID="$(admin_call GET /worlds/default)"
    if python3 -c 'import json,sys; w=json.loads(sys.argv[1]); sys.exit(0 if len(w.get("online",[]))==1 and w.get("authority")==1000000 else 1)' "$W_MID"; then
        break
    fi
    i=$((i + 1))
    sleep 0.2
done
echo "[wh-e2e]    world state after guest bots left: $W_MID"

echo "[wh-e2e] 8. Stopping se64-worldhost with docker stop -t 15 (SIGTERM graceful checkpoint)..."
docker stop -t 15 "$WH" >/dev/null
WH_RC="$(docker inspect -f '{{.State.ExitCode}}' "$WH")"
docker logs "$WH" > "$SCRATCH/logs/worldhost.log" 2>&1
echo "[wh-e2e]    se64-worldhost exit code: $WH_RC"
if [ "$WH_RC" != "0" ]; then
    echo "[wh-e2e] ERROR: se64-worldhost exited non-zero ($WH_RC)" >&2
    cat "$SCRATCH/logs/worldhost.log" >&2
    exit 13
fi

WORLD_POST="$(admin_call GET /worlds/default)"
echo "[wh-e2e]    world post-SIGTERM: $WORLD_POST"
python3 - "$WORLD_POST" <<'PY'
import json, sys
w = json.loads(sys.argv[1])
snaps = w.get("snapshots", [])
assert len(snaps) >= 1 and snaps[-1]["rev"] == 1 and snaps[-1]["size"] == 6144, f"expected snapshot rev=1 size=6144, got {snaps}"
assert snaps[-1]["uploader"] == 1000000, f"expected uploader 1000000, got {snaps}"
assert w["authority"] is None, f"expected authority=null, got {w}"
assert w["state"] == "DORMANT", f"expected state=DORMANT, got {w}"
assert w["online"] == [], f"expected online=[], got {w}"
assert w["delta_seq"] >= 4, f"expected delta_seq>=4, got {w}"
print(f"[wh-e2e]    post-SIGTERM assertions PASS (snapshot rev={snaps[-1]['rev']} size={snaps[-1]['size']}, authority=null, state={w['state']})")
PY

echo "[wh-e2e] 9. Running coop-server admin backup default & verifying SHA-256..."
BACKUP_JSON="$(admin_call backup default)"
BACKUPS_LIST="$(admin_call backups default)"
echo "[wh-e2e]    backup created: $BACKUP_JSON"
BACKUP_ID="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["backup_id"])' "$BACKUP_JSON")"

# `manifest.json` is written 0600 by uid 65532; read & hash as uid 65532 in a read-only --network none container.
MANIFEST_JSON="$(docker run --rm --network none --user 65532:65532 \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/data:/data:ro" \
    debian:bookworm-slim cat "/data/worlds/default/backups/$BACKUP_ID/manifest.json")"
BACKUP_SUMS="$(docker run --rm --network none --user 65532:65532 \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/data:/data:ro" \
    debian:bookworm-slim sh -c "cd '/data/worlds/default/backups/$BACKUP_ID' && sha256sum world.json snapshots/1.ess.zst snapshots/1.meta.json deltas/1.log")"

python3 - "$BACKUP_JSON" "$BACKUPS_LIST" "$WORLD_POST" "$MANIFEST_JSON" "$BACKUP_SUMS" <<'PY'
import json, sys
b = json.loads(sys.argv[1])
blist = json.loads(sys.argv[2])
wpost = json.loads(sys.argv[3])
manifest = json.loads(sys.argv[4])
sums = {}
for line in sys.argv[5].strip().splitlines():
    h, rel = line.split(None, 1)
    sums[rel.strip()] = h.strip()

bid = b["backup_id"]
assert bid and len(b["sha256"]) == 64 and b["bytes"] > 0, f"invalid backup summary: {b}"
assert any(x["backup_id"] == bid and x["sha256"] == b["sha256"] for x in blist), f"backup {bid} missing from list: {blist}"
assert manifest["backup_id"] == bid and manifest["manifest_sha256"] == b["sha256"], f"manifest mismatch: {manifest}"
assert manifest["snapshot_rev"] == 1 and manifest["delta_seq"] >= 4, f"unexpected manifest state: {manifest}"

files = {e["path"]: e for e in manifest["files"]}
assert "snapshots/1.ess.zst" in files and "world.json" in files and "deltas/1.log" in files, f"missing expected backup files: {files}"
for rel, actual_sha in sums.items():
    assert files[rel]["sha256"] == actual_sha, f"SHA mismatch for {rel}: {actual_sha} != {files[rel]['sha256']}"

snap_sha = wpost["snapshots"][-1]["sha256"]
assert files["snapshots/1.ess.zst"]["sha256"] == snap_sha, f"backup snapshot SHA != committed snapshot SHA"
print(f"[wh-e2e]    backup SHA-256 verification PASS (id={bid}, files={len(files)}, bytes={b['bytes']}, snap_sha={snap_sha[:16]}..., manifest_sha={b['sha256'][:16]}...)")
PY

docker logs "$SRV" > "$SCRATCH/logs/server.log" 2>&1

# Explicit cleanup before final orphan check.
docker rm -f "$WH" "$SRV" >/dev/null 2>&1 || true
docker network rm "$NET" >/dev/null 2>&1 || true

LEFT_C="$(docker ps -a --filter "name=se64-${TAG}" -q)"
LEFT_N="$(docker network ls --filter "name=se64-${TAG}" -q)"
if [ -n "$LEFT_C" ] || [ -n "$LEFT_N" ]; then
    echo "[wh-e2e] ERROR: leftover resources found (containers='$LEFT_C' networks='$LEFT_N')" >&2
    exit 14
fi

echo "[wh-e2e] ============================================================"
echo "[wh-e2e] FULL PHASE H1.4 WORLD-HOST DOCKER STACK E2E: PASS (0 leftovers)"
echo "[wh-e2e] ============================================================"
