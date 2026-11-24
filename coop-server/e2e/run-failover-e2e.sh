#!/bin/sh
# SE64 Co-op Comprehensive Multi-Container Failover & Recovery E2E Suite:
#   Scenario A — Hard Crash (`SIGKILL`) Failover (<= 6 s) & World-Host Re-Preemption
#   Scenario B — Offline Durable `ItemGrant` Delivery Across Server Restart (Zero Duplicates)
#   Scenario C — Live `/backup` -> Mutate -> Unlocked `/rollback` 409 -> `/lock` -> `/rollback` -> `/unlock`
#   Scenario D — Multi-World Isolation (`default` + `world2`: zero player/delta/chat leakage)
#
# Runs exclusively on an isolated `--internal` Docker network (0 published ports, 0 game data).
# Usage:
#   sh e2e/run-failover-e2e.sh [scratch_dir] [whloop_src_dir]
set -eu

HERE="$(cd "$(dirname "$0")/.." && pwd)"
PROJECT_ROOT="$(cd "$HERE/../.." && pwd)"
SCRATCH="${1:-$PROJECT_ROOT/.work/agents/se64-opus-coopsoak/failover-e2e-run}"
WHLOOP_SRC="${2:-$PROJECT_ROOT/.work/agents/se64-opus-whloop/src}"

to_host_path() {
    printf '%s' "$1"
}

HSCRATCH="$(to_host_path "$SCRATCH")"
HWHLOOP_SRC="$(to_host_path "$WHLOOP_SRC")"

TAG="failover-$$"
NET="se64-${TAG}-net"
SRV="se64-${TAG}-srv"
WH1="se64-${TAG}-wh1"
WH2="se64-${TAG}-wh2"
BOTA="se64-${TAG}-bota"
BOTD1="se64-${TAG}-botd1"
BOTD2="se64-${TAG}-botd2"

cleanup() {
    rc=$?
    cs="$(docker ps -a --filter "name=se64-${TAG}" -q 2>/dev/null || true)"
    if [ -n "$cs" ]; then
        docker rm -f $cs >/dev/null 2>&1 || true
    fi
    docker network rm "$NET" >/dev/null 2>&1 || true
    exit $rc
}
trap cleanup EXIT INT TERM

[ -f "$WHLOOP_SRC/check_coop_wh_loop_live64.c" ] || {
    echo "[failover-e2e] ERROR: missing $WHLOOP_SRC/check_coop_wh_loop_live64.c" >&2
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

echo "[failover-e2e] 0. Compiling C11 mock world-host driver against Debian 12 glibc..."
docker run --rm --user "$(id -u):$(id -g)" \
    -v "$HWHLOOP_SRC:/src:ro" \
    -v "$HSCRATCH/se64/bin:/out" \
    rust:1-bookworm \
    gcc -std=c11 -O2 -Wall -Wextra -Werror \
        -I/src /src/check_coop_wh_loop_live64.c -o /out/se64_worldhost_driver -lm
chmod 0755 "$SCRATCH/se64/bin/se64_worldhost_driver"

echo "[failover-e2e]    Creating isolated internal Docker network $NET (0 published ports)..."
docker network create --internal "$NET" >/dev/null

start_server() {
    docker rm -f "$SRV" >/dev/null 2>&1 || true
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
        -e COOP_CONN_PER_IP_PER_MIN=200 \
        -e COOP_IDLE_TIMEOUT_S=2 \
        -e COOP_KEEP_ALIVE_MS=500 \
        se64-coop-server:0.2 serve --bootstrap-invite /data/bootstrap-invite.uri --bootstrap-uses 32 >/dev/null

    i=0
    until [ "$(docker inspect -f '{{.State.Health.Status}}' "$SRV")" = "healthy" ]; do
        i=$((i + 1))
        if [ "$i" -gt 30 ]; then
            echo "[failover-e2e] ERROR: coop-server never became healthy" >&2
            docker logs "$SRV" 2>&1 | tail -n 30 >&2
            exit 10
        fi
        sleep 0.5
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
    [ -n "$FP" ] || { echo "[failover-e2e] ERROR: missing fingerprint" >&2; exit 10; }
    printf '%s\n' "$FP" > "$SCRATCH/secrets/server.crt.sha256"
    chmod 0644 "$SCRATCH/secrets/server.crt.sha256"
}

admin_call() {
    timeout 15 docker run --rm --network "container:$SRV" \
        --read-only --tmpfs /tmp:size=8m,mode=1777 \
        --cap-drop ALL --security-opt no-new-privileges:true \
        -v "$HSCRATCH/secrets/admin_token:/run/secrets/coop_admin_token:ro" \
        -e COOP_ADMIN_TOKEN_FILE=/run/secrets/coop_admin_token \
        se64-coop-server:0.2 admin "$@"
}

wait_world_empty() {
    _w="$1"
    _i=0
    while [ "$_i" -lt 40 ]; do
        _j="$(admin_call GET "/worlds/$_w")"
        if python3 -c 'import json,sys; sys.exit(0 if len(json.loads(sys.argv[1]).get("online",[]))==0 else 1)' "$_j"; then
            return 0
        fi
        _i=$((_i + 1))
        sleep 0.2
    done
    echo "[failover-e2e] ERROR: world $_w did not become empty: $_j" >&2
    exit 11
}

start_worldhost() {
    _cname="$1"
    docker rm -f "$_cname" >/dev/null 2>&1 || true
    # Intentionally omit COOP_WORLD_COMPAT_HASH to verify default matches coop-bot!
    docker run -d --name "$_cname" --network "$NET" \
        --read-only \
        --tmpfs /run-dir:size=128m,mode=0700,uid=65532,gid=65532 \
        --tmpfs /tmp:size=32m,mode=1777 \
        --cap-drop ALL --security-opt no-new-privileges:true --memory 512m \
        --health-interval=1s --health-start-period=1s \
        -v "$HSCRATCH/se64:/se64:ro" \
        -v "$HSCRATCH/secrets/world_host_token:/secrets/world_host_token:ro" \
        -v "$HSCRATCH/secrets/server.crt.sha256:/secrets/server.crt.sha256:ro" \
        -e COOP_SERVER_ADDR=coop-server:27500 \
        -e COOP_WORLD_NAME=default \
        -e COOP_WH_NAME=world-host-1 \
        -e COOP_WH_MOCK_MODE=1 \
        -e SE64_SIM_HZ=30 \
        se64-worldhost:0.2 >/dev/null

    _i=0
    until [ "$(docker inspect -f '{{.State.Health.Status}}' "$_cname")" = "healthy" ]; do
        _i=$((_i + 1))
        _st="$(docker inspect -f '{{.State.Status}}' "$_cname")"
        if [ "$_st" = "exited" ] || [ "$_i" -gt 24 ]; then
            echo "[failover-e2e] ERROR: $_cname failed to become healthy (status=$_st)" >&2
            docker logs "$_cname" 2>&1 | tail -n 30 >&2
            exit 12
        fi
        sleep 0.5
    done
}

# ==============================================================================
# SCENARIO A — Hard Crash (`SIGKILL`) Failover & World-Host Re-Preemption
# ==============================================================================
echo "[failover-e2e] ============================================================"
echo "[failover-e2e] SCENARIO A: Hard Crash (SIGKILL) Failover & Re-Preemption"
echo "[failover-e2e] ============================================================"

start_server
echo "[failover-e2e] A1. Starting world-host #1 ($WH1)..."
start_worldhost "$WH1"

i=0
WA_PRE=""
while [ "$i" -lt 30 ]; do
    WA_PRE="$(admin_call GET /worlds/default)"
    if python3 -c 'import json,sys; w=json.loads(sys.argv[1]); sys.exit(0 if w.get("authority")==1000000 and w.get("lease_epoch")==1 and w.get("delta_seq",0)>=4 else 1)' "$WA_PRE"; then
        break
    fi
    i=$((i + 1))
    sleep 0.2
done
python3 - "$WA_PRE" <<'PY'
import json, sys
w = json.loads(sys.argv[1])
assert w["authority"] == 1000000 and w["lease_epoch"] == 1 and w["delta_seq"] >= 4, f"bad initial WH1 state: {w}"
print(f"[failover-e2e]    A1 PASS: worldhost holds authority=1000000 epoch={w['lease_epoch']} delta_seq={w['delta_seq']}")
PY

echo "[failover-e2e] A2. Starting 2 guest bots ($BOTA, 18 s walk)..."
docker run -d --name "$BOTA" --network "$NET" \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/data:/data:ro" \
    -v "$HSCRATCH/report:/report" \
    se64-coop-bot:0.2 \
    --invite @/data/bootstrap-invite.uri \
    --server coop-server:27500 \
    --bots 2 --script walk --duration 18 \
    --report /report/scenario-a-bots.json >/dev/null

i=0
while [ "$i" -lt 30 ]; do
    WA_SIM="$(admin_call GET /worlds/default)"
    if python3 -c 'import json,sys; w=json.loads(sys.argv[1]); sys.exit(0 if len(w.get("online",[]))==3 and w.get("authority")==1000000 else 1)' "$WA_SIM"; then
        break
    fi
    i=$((i + 1))
    sleep 0.2
done

echo "[failover-e2e] A3. Sending SIGKILL (docker kill -s KILL) to $WH1 (no graceful handover)..."
KILL_TS="$(python3 -c 'import time; print(f"{time.time():.6f}")')"
docker kill -s KILL "$WH1" >/dev/null
docker logs "$WH1" > "$SCRATCH/logs/scenario-a-wh1.log" 2>&1 || true
docker rm -f "$WH1" >/dev/null 2>&1 || true

WA_FAIL=""
FAIL_ELAPSED=""
i=0
while [ "$i" -lt 35 ]; do
    WA_FAIL="$(admin_call GET /worlds/default)"
    NOW_TS="$(python3 -c 'import time; print(f"{time.time():.6f}")')"
    if python3 -c 'import json,sys; w=json.loads(sys.argv[1]); sys.exit(0 if w.get("authority") not in (None, 1000000) and w.get("lease_epoch")==2 else 1)' "$WA_FAIL"; then
        FAIL_ELAPSED="$(python3 -c "print(f'{float($NOW_TS)-float($KILL_TS):.3f}')")"
        break
    fi
    i=$((i + 1))
    sleep 0.2
done
[ -n "$FAIL_ELAPSED" ] || {
    echo "[failover-e2e] ERROR: failover to guest did not happen in time: $WA_FAIL" >&2
    exit 20
}
GUEST_AUTH_PID="$(python3 - "$WA_FAIL" "$FAIL_ELAPSED" <<'PY'
import json, sys
w = json.loads(sys.argv[1])
dt = float(sys.argv[2])
assert dt <= 6.0, f"failover took {dt:.3f}s > 6.0s"
assert w["lease_epoch"] == 2, f"expected epoch 2, got {w}"
assert w["authority"] is not None and w["authority"] != 1000000, f"expected guest authority, got {w}"
print(w["authority"])
PY
)"
echo "[failover-e2e]    A3 PASS: crash failover to guest pid=$GUEST_AUTH_PID epoch=2 in ${FAIL_ELAPSED}s (<= 6.0s)"

# Give guest authority ~1.5 s to emit deltas before restarting world-host.
sleep 1.5
WA_BEFORE_REPREEMPT="$(admin_call GET /worlds/default)"
DELTA_BEFORE_REPREEMPT="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["delta_seq"])' "$WA_BEFORE_REPREEMPT")"

echo "[failover-e2e] A4. Restarting world-host ($WH2) -> expecting preemption back to authority=1000000 epoch=3..."
start_worldhost "$WH2"

i=0
WA_REPREEMPT=""
while [ "$i" -lt 45 ]; do
    WA_REPREEMPT="$(admin_call GET /worlds/default)"
    if python3 -c "import json,sys; w=json.loads(sys.argv[1]); sys.exit(0 if w.get('authority')==1000000 and w.get('lease_epoch')==3 and w.get('delta_seq',0)>=$DELTA_BEFORE_REPREEMPT+4 else 1)" "$WA_REPREEMPT"; then
        break
    fi
    i=$((i + 1))
    sleep 0.25
done
python3 - "$WA_REPREEMPT" "$DELTA_BEFORE_REPREEMPT" <<'PY'
import json, sys
w = json.loads(sys.argv[1])
prev_d = int(sys.argv[2])
assert w["authority"] == 1000000, f"expected authority=1000000 after restart, got {w}"
assert w["lease_epoch"] == 3, f"expected epoch=3 after re-preemption, got {w}"
assert w["delta_seq"] >= prev_d + 4, f"expected delta_seq to stream >= {prev_d+4}, got {w['delta_seq']}"
assert w["state"] == "ACTIVE", f"expected state=ACTIVE, got {w}"
print(f"[failover-e2e]    A4 PASS: worldhost re-preempted authority=1000000 epoch=3 delta_seq={prev_d}->{w['delta_seq']} snaps={len(w['snapshots'])}")
PY

BOTA_RC="$(timeout 30 docker wait "$BOTA")"
docker logs "$BOTA" > "$SCRATCH/logs/scenario-a-bots.log" 2>&1
docker rm -f "$BOTA" >/dev/null 2>&1 || true
[ "$BOTA_RC" = "0" ] || { echo "[failover-e2e] ERROR: Scenario A bots failed rc=$BOTA_RC" >&2; cat "$SCRATCH/logs/scenario-a-bots.log" >&2; exit 21; }

# Stop WH2 cleanly via SIGTERM -> verifies post-preemption checkpoint commit & exit 0.
docker stop -t 15 "$WH2" >/dev/null
WH2_RC="$(docker inspect -f '{{.State.ExitCode}}' "$WH2")"
docker logs "$WH2" > "$SCRATCH/logs/scenario-a-wh2.log" 2>&1
docker rm -f "$WH2" >/dev/null 2>&1 || true
[ "$WH2_RC" = "0" ] || { echo "[failover-e2e] ERROR: WH2 exited rc=$WH2_RC" >&2; cat "$SCRATCH/logs/scenario-a-wh2.log" >&2; exit 22; }

python3 - "$SCRATCH/report/scenario-a-bots.json" "$GUEST_AUTH_PID" <<'PY'
import json, sys
rep = json.load(open(sys.argv[1]))
guest_pid = int(sys.argv[2])
assert rep["pass"] is True, f"Scenario A bot report failed: {rep}"
assert rep["errors"] == [], f"Scenario A bot errors: {rep['errors']}"
le = rep["stats"].get("lease_epochs", {})
assert le.get("2") == [guest_pid], f"expected epoch 2 -> [{guest_pid}], got {le}"
assert le.get("3") == [1000000], f"expected epoch 3 -> [1000000], got {le}"
checks = {c["name"]: c for c in rep["checks"]}
assert checks["r2_delta_gaps==0"]["pass"], checks
assert checks["r2_reorders==0"]["pass"], checks
print(f"[failover-e2e]    A5 PASS: 0 delta gaps, 0 reorders, lease_epochs={le}, WH2 clean exit=0")
PY
wait_world_empty default

# ==============================================================================
# SCENARIO B — Offline `ItemGrant` Delivery Across Server Restart
# ==============================================================================
echo "[failover-e2e] ============================================================"
echo "[failover-e2e] SCENARIO B: Offline ItemGrant Durability Across Restart"
echo "[failover-e2e] ============================================================"

echo "[failover-e2e] B1. Registering bot1 (saving rotated player token) then disconnecting..."
timeout 25 docker run --rm --name "se64-${TAG}-b1-init" --network "$NET" \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/data:/data:ro" \
    -v "$HSCRATCH/report:/report" \
    se64-coop-bot:0.2 \
    --invite @/data/bootstrap-invite.uri \
    --server coop-server:27500 \
    --bots 1 --name-prefix grantbot --script grant_recv --duration 2 \
    --token-file /report/bot1.token \
    --report /report/scenario-b-init.json > "$SCRATCH/logs/scenario-b-init.log" 2>&1

BOT1_PID="$(python3 - "$SCRATCH/report/scenario-b-init.json" <<'PY'
import json, sys
rep = json.load(open(sys.argv[1]))
assert rep["pass"] is True, f"init bot1 failed: {rep}"
pid = rep["stats"]["player_ids"]["grantbot0"]
assert pid > 0, f"bad pid: {rep}"
print(pid)
PY
)"
wait_world_empty default
echo "[failover-e2e]    B1 PASS: bot1 registered as pid=$BOT1_PID and disconnected (online=[])"

echo "[failover-e2e] B2. Enqueueing offline ItemGrant while bot1 is disconnected..."
GRANT_RESP="$(admin_call POST /worlds/default/grants "{\"player_id\":$BOT1_PID,\"form_id\":80313,\"plugin_index\":0,\"count\":5,\"client_grant_key\":9001001}")"
GRANT_ID="$(python3 - "$GRANT_RESP" "$BOT1_PID" <<'PY'
import json, sys
g = json.loads(sys.argv[1])
pid = int(sys.argv[2])
assert g["player_id"] == pid and g["delivered_now"] is False and g["status"] == "enqueued", f"bad grant resp: {g}"
assert g["grant_id"] >= 1, f"bad grant_id: {g}"
print(g["grant_id"])
PY
)"
GRANTS_PRE_RESTART="$(admin_call grants default)"
echo "[failover-e2e]    B2 PASS: offline grant_id=$GRANT_ID queued (pending=$GRANTS_PRE_RESTART)"

echo "[failover-e2e] B3. Restarting se64-coop-server:0.2 to prove on-disk durability..."
docker logs "$SRV" > "$SCRATCH/logs/server-pre-restart.log" 2>&1
docker stop -t 10 "$SRV" >/dev/null
docker rm -f "$SRV" >/dev/null
start_server

GRANTS_POST_RESTART="$(admin_call grants default)"
python3 - "$GRANTS_POST_RESTART" "$BOT1_PID" "$GRANT_ID" <<'PY'
import json, sys
g = json.loads(sys.argv[1])
pid = str(sys.argv[2])
gid = int(sys.argv[3])
assert pid in g and len(g[pid]) == 1, f"grant lost across restart: {g}"
e = g[pid][0]
assert e["grant_id"] == gid and e["form_id"] == 80313 and e["count"] == 5 and e["client_grant_key"] == 9001001, f"grant corrupted: {e}"
print(f"[failover-e2e]    B3 PASS: server restarted healthy; pending grant_id={gid} survived on disk")
PY

echo "[failover-e2e] B4. Reconnecting bot1 (1st reconnect) -> must receive exact grant & send ItemGrantAck..."
timeout 25 docker run --rm --name "se64-${TAG}-b1-r1" --network "$NET" \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/data:/data:ro" \
    -v "$HSCRATCH/report:/report" \
    se64-coop-bot:0.2 \
    --invite @/data/bootstrap-invite.uri \
    --server coop-server:27500 \
    --bots 1 --name-prefix grantbot --script grant_recv --duration 3 \
    --token-file /report/bot1.token \
    --report /report/scenario-b-recv1.json > "$SCRATCH/logs/scenario-b-recv1.log" 2>&1
wait_world_empty default

GRANTS_AFTER_ACK="$(admin_call grants default)"
python3 - "$SCRATCH/report/scenario-b-recv1.json" "$BOT1_PID" "$GRANT_ID" "$GRANTS_AFTER_ACK" <<'PY'
import json, sys
rep = json.load(open(sys.argv[1]))
pid = int(sys.argv[2])
gid = int(sys.argv[3])
after = json.loads(sys.argv[4])
assert rep["pass"] is True, f"recv1 failed: {rep}"
assert rep["stats"]["player_ids"]["grantbot0"] == pid, f"pid changed: {rep['stats']['player_ids']}"
got = rep["stats"]["grants_received"]
acked = rep["stats"]["grants_acked"]
assert len(got) == 1, f"expected exactly 1 grant, got {got}"
g0 = got[0]
assert g0["grant_id"] == gid and g0["form_id"] == 80313 and g0["count"] == 5 and g0["client_grant_key"] == 9001001, f"grant mismatch: {g0}"
assert gid in acked, f"grant_id {gid} not acked: {acked}"
assert after == {}, f"expected empty pending queue after ack, got {after}"
print(f"[failover-e2e]    B4 PASS: bot1(pid={pid}) received & acked grant_id={gid} (server queue now empty)")
PY

echo "[failover-e2e] B5. Reconnecting bot1 (2nd reconnect) -> must receive 0 duplicate grants..."
timeout 25 docker run --rm --name "se64-${TAG}-b1-r2" --network "$NET" \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/data:/data:ro" \
    -v "$HSCRATCH/report:/report" \
    se64-coop-bot:0.2 \
    --invite @/data/bootstrap-invite.uri \
    --server coop-server:27500 \
    --bots 1 --name-prefix grantbot --script grant_recv --duration 2 \
    --token-file /report/bot1.token \
    --report /report/scenario-b-recv2.json > "$SCRATCH/logs/scenario-b-recv2.log" 2>&1
wait_world_empty default

python3 - "$SCRATCH/report/scenario-b-recv2.json" "$BOT1_PID" <<'PY'
import json, sys
rep = json.load(open(sys.argv[1]))
pid = int(sys.argv[2])
assert rep["pass"] is True, f"recv2 failed: {rep}"
assert rep["stats"]["player_ids"]["grantbot0"] == pid, f"pid changed on 2nd reconnect: {rep['stats']['player_ids']}"
assert rep["stats"]["grants_received"] == [], f"duplicate grant delivered on 2nd reconnect: {rep['stats']['grants_received']}"
assert rep["stats"]["grants_acked"] == [], f"unexpected acks on 2nd reconnect: {rep['stats']['grants_acked']}"
print(f"[failover-e2e]    B5 PASS: 2nd reconnect received 0 duplicate grants (pid={pid})")
PY

# ==============================================================================
# SCENARIO C — Live `/backup` -> Mutate -> 409 Unlocked -> `/lock` -> `/rollback` -> `/unlock`
# ==============================================================================
echo "[failover-e2e] ============================================================"
echo "[failover-e2e] SCENARIO C: /backup -> Mutate -> 409 -> /lock -> /rollback -> /unlock"
echo "[failover-e2e] ============================================================"

WC_PRE="$(admin_call GET /worlds/default)"
C_BACKUP_JSON="$(admin_call backup default)"
C_BACKUP_ID="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["backup_id"])' "$C_BACKUP_JSON")"

# Independently verify backup manifest + SHA-256 of every file as uid 65532 (--network none --read-only).
C_MANIFEST="$(docker run --rm --network none --user 65532:65532 \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/data:/data:ro" \
    debian:bookworm-slim cat "/data/worlds/default/backups/$C_BACKUP_ID/manifest.json")"
C_SUMS="$(docker run --rm --network none --user 65532:65532 \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/data:/data:ro" \
    debian:bookworm-slim sh -c "cd '/data/worlds/default/backups/$C_BACKUP_ID' && find . -type f ! -name manifest.json | sed 's|^\./||' | sort | xargs sha256sum")"

python3 - "$WC_PRE" "$C_BACKUP_JSON" "$C_MANIFEST" "$C_SUMS" <<'PY'
import json, sys
wpre = json.loads(sys.argv[1])
b = json.loads(sys.argv[2])
m = json.loads(sys.argv[3])
sums = dict(line.split(None, 1)[::-1] for line in sys.argv[4].strip().splitlines())
assert b["backup_id"] == m["backup_id"] and b["sha256"] == m["manifest_sha256"]
assert m["delta_seq"] == wpre["delta_seq"]
files = {e["path"]: e for e in m["files"]}
assert set(sums.keys()) == set(files.keys()), f"file set mismatch: {sums.keys()} vs {files.keys()}"
for rel, actual in sums.items():
    assert actual == files[rel]["sha256"], f"SHA mismatch for {rel}"
print(f"[failover-e2e] C1 PASS: SHA-256 backup verified (id={b['backup_id']}, files={len(files)}, delta_seq={wpre['delta_seq']}, epoch={wpre['lease_epoch']})")
PY

echo "[failover-e2e] C2. Mutating world state (advancing delta_seq via bots + adding post-backup grant)..."
timeout 25 docker run --rm --name "se64-${TAG}-c-mut" --network "$NET" \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/data:/data:ro" \
    -v "$HSCRATCH/report:/report" \
    se64-coop-bot:0.2 \
    --invite @/data/bootstrap-invite.uri \
    --server coop-server:27500 \
    --bots 2 --script walk --duration 9 \
    --report /report/scenario-c-mut.json > "$SCRATCH/logs/scenario-c-mut.log" 2>&1
wait_world_empty default

admin_call POST /worlds/default/grants "{\"player_id\":$BOT1_PID,\"form_id\":15,\"count\":777,\"client_grant_key\":9002002}" >/dev/null
WC_MUT="$(admin_call GET /worlds/default)"
python3 - "$WC_PRE" "$WC_MUT" <<'PY'
import json, sys
pre, mut = json.loads(sys.argv[1]), json.loads(sys.argv[2])
assert mut["delta_seq"] > pre["delta_seq"], f"delta_seq did not advance: {pre['delta_seq']} -> {mut['delta_seq']}"
assert mut["pending_grants"] == 1, f"expected 1 post-backup pending grant, got {mut}"
print(f"[failover-e2e] C2 PASS: mutated delta_seq={pre['delta_seq']}->{mut['delta_seq']}, epoch={pre['lease_epoch']}->{mut['lease_epoch']}, pending_grants={mut['pending_grants']}")
PY

echo "[failover-e2e] C3. Asserting /rollback returns HTTP 409 Conflict while world is unlocked..."
set +e
RB_UNLOCKED_OUT="$(admin_call rollback "$C_BACKUP_ID" default 2>"$SCRATCH/logs/scenario-c-rb-unlocked.err")"
RB_UNLOCKED_RC=$?
set -e
RB_UNLOCKED_ERR="$(cat "$SCRATCH/logs/scenario-c-rb-unlocked.err")"
python3 - "$RB_UNLOCKED_RC" "$RB_UNLOCKED_OUT" "$RB_UNLOCKED_ERR" <<'PY'
import json, sys
rc, out, err = int(sys.argv[1]), sys.argv[2], sys.argv[3]
assert rc != 0, f"expected non-zero exit for unlocked rollback, got 0 (out={out})"
assert "409" in err, f"expected HTTP 409 in stderr, got: {err!r}"
body = json.loads(out)
assert body.get("ok") is False, f"expected ok=false body, got: {body}"
print(f"[failover-e2e] C3 PASS: unlocked /rollback refused with HTTP 409 ({body.get('error')})")
PY

echo "[failover-e2e] C4. Locking world -> running verified /rollback -> unlocking..."
admin_call lock default >/dev/null
wait_world_empty default
RB_OK_JSON="$(admin_call rollback "$C_BACKUP_ID" default)"
admin_call unlock default >/dev/null
WC_POST="$(admin_call GET /worlds/default)"
WC_GRANTS_POST="$(admin_call grants default)"

python3 - "$WC_PRE" "$WC_MUT" "$RB_OK_JSON" "$WC_POST" "$WC_GRANTS_POST" "$C_BACKUP_ID" <<'PY'
import json, sys
pre, mut = json.loads(sys.argv[1]), json.loads(sys.argv[2])
rb, post, grants = json.loads(sys.argv[3]), json.loads(sys.argv[4]), json.loads(sys.argv[5])
bid = sys.argv[6]
assert rb["ok"] is True and rb["backup_id"] == bid, f"bad rollback response: {rb}"
expected_min_epoch = max(pre["lease_epoch"], mut["lease_epoch"]) + 1
assert rb["new_epoch"] >= expected_min_epoch, f"epoch not bumped: {rb['new_epoch']} < {expected_min_epoch}"
assert post["locked"] is False, f"world still locked: {post}"
assert post["delta_seq"] == pre["delta_seq"], f"delta_seq not restored: {post['delta_seq']} != {pre['delta_seq']}"
assert post["pending_grants"] == pre["pending_grants"] == 0, f"pending_grants not restored: {post}"
assert post["lease_epoch"] == rb["new_epoch"], f"epoch mismatch: {post['lease_epoch']} != {rb['new_epoch']}"
assert grants == {}, f"post-backup grant survived rollback: {grants}"
print(f"[failover-e2e] C4 PASS: rollback restored delta_seq={post['delta_seq']}, pending_grants=0, bumped lease_epoch={mut['lease_epoch']}->{post['lease_epoch']}, unlocked cleanly")
PY

# ==============================================================================
# SCENARIO D — Multi-World Isolation (`default` + `world2`)
# ==============================================================================
echo "[failover-e2e] ============================================================"
echo "[failover-e2e] SCENARIO D: Multi-World Isolation (default + world2)"
echo "[failover-e2e] ============================================================"

admin_call POST /worlds '{"name":"world2"}' >/dev/null
WORLDS_LIST="$(admin_call GET /worlds)"
python3 - "$WORLDS_LIST" <<'PY'
import json, sys
ws = {w["name"] for w in json.loads(sys.argv[1])}
assert {"default", "world2"}.issubset(ws), f"expected default and world2, got {ws}"
print(f"[failover-e2e] D1 PASS: worlds registered: {sorted(ws)}")
PY

INV_W1_URI="$(admin_call POST /invite '{"world":"default","uses":4,"ttl_s":3600}' | python3 -c 'import json,sys; print(json.load(sys.stdin)["uri"])')"
INV_W2_URI="$(admin_call POST /invite '{"world":"world2","uses":4,"ttl_s":3600}' | python3 -c 'import json,sys; print(json.load(sys.stdin)["uri"])')"
printf '%s\n' "$INV_W1_URI" > "$SCRATCH/report/invite-default.uri"
printf '%s\n' "$INV_W2_URI" > "$SCRATCH/report/invite-world2.uri"
chmod 0644 "$SCRATCH/report/invite-default.uri" "$SCRATCH/report/invite-world2.uri"

echo "[failover-e2e] D2. Running 2 bots in 'default' (w1bot*) and 2 bots in 'world2' (w2bot*) simultaneously..."
docker run -d --name "$BOTD1" --network "$NET" \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/report:/report" \
    se64-coop-bot:0.2 \
    --invite @/report/invite-default.uri \
    --server coop-server:27500 \
    --bots 2 --name-prefix w1bot --script walk --duration 12 \
    --report /report/scenario-d-default.json >/dev/null

docker run -d --name "$BOTD2" --network "$NET" \
    --read-only --cap-drop ALL --security-opt no-new-privileges:true \
    -v "$HSCRATCH/report:/report" \
    se64-coop-bot:0.2 \
    --invite @/report/invite-world2.uri \
    --server coop-server:27500 \
    --bots 2 --name-prefix w2bot --script walk --duration 12 \
    --report /report/scenario-d-world2.json >/dev/null

# Mid-session admin API isolation verification.
i=0
WD1_MID=""
WD2_MID=""
while [ "$i" -lt 35 ]; do
    WD1_MID="$(admin_call GET /worlds/default)"
    WD2_MID="$(admin_call GET /worlds/world2)"
    if python3 -c 'import json,sys; w1,w2=json.loads(sys.argv[1]),json.loads(sys.argv[2]); sys.exit(0 if len(w1.get("online",[]))==2 and len(w2.get("online",[]))==2 else 1)' "$WD1_MID" "$WD2_MID"; then
        break
    fi
    i=$((i + 1))
    sleep 0.2
done

python3 - "$WD1_MID" "$WD2_MID" <<'PY'
import json, sys
w1, w2 = json.loads(sys.argv[1]), json.loads(sys.argv[2])
n1 = sorted(m["name"] for m in w1["online"])
n2 = sorted(m["name"] for m in w2["online"])
p1 = {m["player_id"] for m in w1["online"]}
p2 = {m["player_id"] for m in w2["online"]}
assert n1 == ["w1bot0", "w1bot1"], f"unexpected default online: {n1}"
assert n2 == ["w2bot0", "w2bot1"], f"unexpected world2 online: {n2}"
assert p1.isdisjoint(p2), f"overlapping player_ids across worlds: {p1} vs {p2}"
assert w1["authority"] in p1 and w2["authority"] in p2, f"authority leakage: {w1['authority']} / {w2['authority']}"
print(f"[failover-e2e] D2 PASS: live membership isolated (default={n1} auth={w1['authority']}, world2={n2} auth={w2['authority']})")
PY

D1_RC="$(timeout 30 docker wait "$BOTD1")"
D2_RC="$(timeout 30 docker wait "$BOTD2")"
docker logs "$BOTD1" > "$SCRATCH/logs/scenario-d-default.log" 2>&1
docker logs "$BOTD2" > "$SCRATCH/logs/scenario-d-world2.log" 2>&1
docker rm -f "$BOTD1" "$BOTD2" >/dev/null 2>&1 || true
[ "$D1_RC" = "0" ] && [ "$D2_RC" = "0" ] || {
    echo "[failover-e2e] ERROR: Scenario D bots failed (d1=$D1_RC d2=$D2_RC)" >&2
    cat "$SCRATCH/logs/scenario-d-default.log" "$SCRATCH/logs/scenario-d-world2.log" >&2
    exit 30
}

python3 - "$SCRATCH/report/scenario-d-default.json" "$SCRATCH/report/scenario-d-world2.json" <<'PY'
import json, sys
r1 = json.load(open(sys.argv[1]))
r2 = json.load(open(sys.argv[2]))
assert r1["pass"] is True and r1["errors"] == [], f"default bots failed: {r1}"
assert r2["pass"] is True and r2["errors"] == [], f"world2 bots failed: {r2}"

p1 = set(r1["stats"]["player_ids"].values())
p2 = set(r2["stats"]["player_ids"].values())
assert p1.isdisjoint(p2), f"disjoint pid check failed: {p1} vs {p2}"

s1 = set(r1["stats"]["seen_names"])
s2 = set(r2["stats"]["seen_names"])
assert s1 == {"w1bot0", "w1bot1"}, f"default saw foreign players: {s1}"
assert s2 == {"w2bot0", "w2bot1"}, f"world2 saw foreign players: {s2}"

c1 = r1["stats"]["chat_messages"]
c2 = r2["stats"]["chat_messages"]
assert len(c1) >= 2 and len(c2) >= 2, f"expected chat traffic in both worlds: {len(c1)}, {len(c2)}"
assert all("w1bot" in m["text"] and "w2bot" not in m["text"] and m["sender_pid"] in p1 for m in c1), f"chat leaked into default: {c1}"
assert all("w2bot" in m["text"] and "w1bot" not in m["text"] and m["sender_pid"] in p2 for m in c2), f"chat leaked into world2: {c2}"

d1 = set(r1["stats"]["delta_senders"])
d2 = set(r2["stats"]["delta_senders"])
assert d1.isdisjoint(p2), f"world2 delta leaked into default: d1={d1} p2={p2}"
assert d2.isdisjoint(p1) and 1000000 not in d2, f"default delta leaked into world2: d2={d2} p1={p1}"
assert r1["stats"]["quest_bytes"] > 0 and r2["stats"]["quest_bytes"] > 0

print(f"[failover-e2e] D3 PASS: zero cross-world player/chat/delta leakage (default chat={len(c1)} deltas={sorted(d1)}, world2 chat={len(c2)} deltas={sorted(d2)})")
PY

docker logs "$SRV" > "$SCRATCH/logs/server-final.log" 2>&1

# Explicit cleanup & orphan verification.
docker rm -f "$SRV" >/dev/null 2>&1 || true
docker network rm "$NET" >/dev/null 2>&1 || true

LEFT_C="$(docker ps -a --filter "name=se64-${TAG}" -q)"
LEFT_N="$(docker network ls --filter "name=se64-${TAG}" -q)"
if [ -n "$LEFT_C" ] || [ -n "$LEFT_N" ]; then
    echo "[failover-e2e] ERROR: leftover resources found (containers='$LEFT_C' networks='$LEFT_N')" >&2
    exit 40
fi

echo "[failover-e2e] ============================================================"
echo "[failover-e2e] ALL 4 FAILOVER & RECOVERY SCENARIOS (A, B, C, D): PASS (0 leftovers)"
echo "[failover-e2e] ============================================================"
