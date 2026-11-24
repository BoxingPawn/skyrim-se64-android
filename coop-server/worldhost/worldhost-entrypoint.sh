#!/bin/sh
# SE64 World-Host POSIX supervisor entrypoint.
#
# 1. Validates required read-only mounts & secrets (fail-closed).
# 2. Starts `coop-wh-sidecar` in background (`wh.sock` + `wh.healthy`).
# 3. Waits up to 15 s for `/run-dir/wh.sock` to appear.
# 4. Launches the configured SE64 driver binary with null-audio + IPC env.
# 5. Traps SIGTERM/SIGINT: signals `coop-wh-sidecar` FIRST for graceful
#    `LeaseRevoked(ShutdownSigterm)` -> checkpoint upload -> `AuthorityReleased`,
#    waits up to 12 s for clean sidecar exit, then terminates the driver cleanly.
set -eu

RUN_DIR="${COOP_WH_RUN_DIR:-/run-dir}"
IPC_SOCKET="${COOP_WH_IPC_SOCKET:-$RUN_DIR/wh.sock}"
SAVE_DIR="${COOP_WH_SAVE_DIR:-$RUN_DIR/saves}"
HEALTH_FILE="${COOP_WH_HEALTH_FILE:-$RUN_DIR/wh.healthy}"
SIDECAR_PID_FILE="$RUN_DIR/sidecar.pid"
DRIVER_PID_FILE="$RUN_DIR/driver.pid"

DRIVER_BIN="${COOP_WH_DRIVER_BIN:-/se64/bin/se64_worldhost_driver}"
SERVER_ADDR="${COOP_SERVER_ADDR:-coop-server:27500}"
WORLD_NAME="${COOP_WORLD_NAME:-default}"
WH_NAME="${COOP_WH_NAME:-world-host-1}"
SIM_HZ="${SE64_SIM_HZ:-30}"
HANDOVER_TIMEOUT_S="${COOP_WH_HANDOVER_TIMEOUT_S:-10}"
SHUTDOWN_WAIT_S="${COOP_WH_SHUTDOWN_WAIT_S:-12}"
MOCK_MODE="${COOP_WH_MOCK_MODE:-0}"

log() {
    printf '[worldhost] %s\n' "$*" >&2
}

die() {
    log "ERROR: $*"
    exit 1
}

# Returns 0 iff PID exists and is neither a zombie (Z) nor dead (X).
# Necessary because `kill -0` still returns 0 for unreaped zombie children.
is_alive() {
    _pid="$1"
    [ -n "$_pid" ] || return 1
    [ -r "/proc/$_pid/stat" ] || return 1
    _raw="$(cat "/proc/$_pid/stat" 2>/dev/null || true)"
    [ -n "$_raw" ] || return 1
    _after="${_raw##*) }"
    _state="${_after%% *}"
    [ "$_state" != "Z" ] && [ "$_state" != "X" ]
}

# ---- 1. Validate mounts & secrets (fail-closed)
[ -d "$RUN_DIR" ] && [ -w "$RUN_DIR" ] || die "run dir $RUN_DIR is missing or not writable"
mkdir -p "$SAVE_DIR"
rm -f "$IPC_SOCKET" "$HEALTH_FILE" "$SIDECAR_PID_FILE" "$DRIVER_PID_FILE"

if [ "$MOCK_MODE" = "1" ]; then
    log "COOP_WH_MOCK_MODE=1: skipping /game/Data mount check"
else
    [ -d /game/Data ] && [ -r /game/Data ] && [ -n "$(ls -A /game/Data 2>/dev/null || true)" ] \
        || die "missing or empty read-only game data mount at /game/Data (set COOP_WH_MOCK_MODE=1 for synthetic tests)"
fi

[ -d /se64 ] && [ -r /se64 ] || die "missing read-only SE64 build mount at /se64"
[ -x "$DRIVER_BIN" ] || die "driver binary not found or not executable: $DRIVER_BIN"

TOKEN_FILE="${COOP_WORLD_HOST_TOKEN_FILE:-}"
if [ -z "$TOKEN_FILE" ]; then
    if [ -r /secrets/world_host_token ]; then
        TOKEN_FILE=/secrets/world_host_token
    elif [ -r /run/secrets/coop_world_host_token ]; then
        TOKEN_FILE=/run/secrets/coop_world_host_token
    else
        die "missing world-host token at /secrets/world_host_token (or /run/secrets/coop_world_host_token)"
    fi
fi
[ -r "$TOKEN_FILE" ] && [ -s "$TOKEN_FILE" ] || die "world-host token file unreadable or empty: $TOKEN_FILE"

CERT_FP="${COOP_SERVER_CERT_SHA256:-${COOP_RELAY_CERT_FP:-}}"
if [ -z "$CERT_FP" ]; then
    FP_FILE="${COOP_SERVER_CERT_SHA256_FILE:-${COOP_RELAY_CERT_FP_FILE:-}}"
    if [ -z "$FP_FILE" ]; then
        if [ -r /secrets/server.crt.sha256 ]; then
            FP_FILE=/secrets/server.crt.sha256
        elif [ -r /run/secrets/coop_server_cert_sha256 ]; then
            FP_FILE=/run/secrets/coop_server_cert_sha256
        fi
    fi
    if [ -n "$FP_FILE" ] && [ -r "$FP_FILE" ]; then
        CERT_FP="$(tr -d ' \t\r\n' < "$FP_FILE")"
    fi
else
    CERT_FP="$(printf '%s' "$CERT_FP" | tr -d ' \t\r\n')"
fi

[ -n "$CERT_FP" ] || die "missing server cert SHA-256 (set COOP_SERVER_CERT_SHA256 or mount /secrets/server.crt.sha256)"
if [ "${#CERT_FP}" -ne 64 ] || [ -n "$(printf '%s' "$CERT_FP" | tr -d '0-9a-fA-F')" ]; then
    die "invalid server cert SHA-256 fingerprint (must be 64 hex chars)"
fi

# ---- Signal handling (sets flag and wakes supervisor sleep immediately)
SIGNAL_CAUGHT=0
SLEEP_PID=""
SIDECAR_PID=""
DRIVER_PID=""

on_signal() {
    SIGNAL_CAUGHT=1
    if [ -n "$SLEEP_PID" ]; then
        kill "$SLEEP_PID" 2>/dev/null || true
    fi
}
trap 'on_signal' TERM INT

# ---- 2. Start coop-wh-sidecar in background
COMPAT_HASH="$(printf '%s' "${COOP_WORLD_COMPAT_HASH:-}" | tr -d ' \t\r\n')"
unset COOP_WORLD_COMPAT_HASH
if [ -n "$COMPAT_HASH" ]; then
    if [ "${#COMPAT_HASH}" -ne 64 ] || [ -n "$(printf '%s' "$COMPAT_HASH" | tr -d '0-9a-fA-F')" ]; then
        die "invalid COOP_WORLD_COMPAT_HASH (must be 64 hex chars)"
    fi
fi

log "starting coop-wh-sidecar (server=$SERVER_ADDR world=$WORLD_NAME name=$WH_NAME)"
if [ -n "$COMPAT_HASH" ]; then
    /usr/local/bin/coop-wh-sidecar \
        --server "$SERVER_ADDR" \
        --fingerprint "$CERT_FP" \
        --host-token-file "$TOKEN_FILE" \
        --world "$WORLD_NAME" \
        --compat-hash "$COMPAT_HASH" \
        --name "$WH_NAME" \
        --ipc-socket "$IPC_SOCKET" \
        --save-dir "$SAVE_DIR" \
        --health-file "$HEALTH_FILE" \
        --handover-timeout-s "$HANDOVER_TIMEOUT_S" &
else
    /usr/local/bin/coop-wh-sidecar \
        --server "$SERVER_ADDR" \
        --fingerprint "$CERT_FP" \
        --host-token-file "$TOKEN_FILE" \
        --world "$WORLD_NAME" \
        --name "$WH_NAME" \
        --ipc-socket "$IPC_SOCKET" \
        --save-dir "$SAVE_DIR" \
        --health-file "$HEALTH_FILE" \
        --handover-timeout-s "$HANDOVER_TIMEOUT_S" &
fi
SIDECAR_PID=$!
printf '%s\n' "$SIDECAR_PID" > "$SIDECAR_PID_FILE"

# ---- 3. Wait up to 15 s for IPC socket to appear
i=0
while [ ! -S "$IPC_SOCKET" ]; do
    if [ "$SIGNAL_CAUGHT" = "1" ]; then
        log "signal received during startup; stopping sidecar"
        kill -TERM "$SIDECAR_PID" 2>/dev/null || true
        wait "$SIDECAR_PID" 2>/dev/null || true
        rm -f "$SIDECAR_PID_FILE"
        exit 0
    fi
    if ! is_alive "$SIDECAR_PID"; then
        rc=0
        wait "$SIDECAR_PID" || rc=$?
        rm -f "$SIDECAR_PID_FILE"
        die "coop-wh-sidecar exited prematurely (rc=$rc) before creating $IPC_SOCKET"
    fi
    i=$((i + 1))
    if [ "$i" -ge 150 ]; then
        kill -TERM "$SIDECAR_PID" 2>/dev/null || true
        wait "$SIDECAR_PID" 2>/dev/null || true
        rm -f "$SIDECAR_PID_FILE"
        die "timed out after 15 s waiting for $IPC_SOCKET"
    fi
    sleep 0.1
done
log "IPC socket ready: $IPC_SOCKET"

# ---- 4. Launch configured SE64 world-host driver binary
log "launching driver: $DRIVER_BIN (SE64_SIM_HZ=$SIM_HZ)"
LD_LIBRARY_PATH="/se64/dxgi-null:/se64/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
SE64_AUDIO_OUTPUT="null" \
SE64_AUDIO_NULL_MIXER="1" \
SE64_WH_IPC_SOCKET="$IPC_SOCKET" \
SE64_SIM_HZ="$SIM_HZ" \
SE64_HEADLESS_WINDOW="${SE64_HEADLESS_WINDOW:-1}" \
SE64_SERVER_RENDER="${SE64_SERVER_RENDER:-null}" \
SE64_WH_CHECKPOINT_DIR="${SE64_WH_CHECKPOINT_DIR:-$SAVE_DIR}" \
COOP_WORLD_NAME="$WORLD_NAME" \
    "$DRIVER_BIN" &
DRIVER_PID=$!
printf '%s\n' "$DRIVER_PID" > "$DRIVER_PID_FILE"

# ---- 5. Supervise both processes until SIGTERM/SIGINT or unexpected exit
while [ "$SIGNAL_CAUGHT" = "0" ]; do
    if ! is_alive "$SIDECAR_PID"; then
        break
    fi
    if ! is_alive "$DRIVER_PID"; then
        break
    fi
    sleep 0.2 &
    SLEEP_PID=$!
    wait "$SLEEP_PID" 2>/dev/null || true
    SLEEP_PID=""
done

stop_pid_gracefully() {
    _pid="$1"
    _name="$2"
    _wait_s="$3"
    _send_term="$4"

    if [ "$_send_term" = "1" ] && is_alive "$_pid"; then
        kill -TERM "$_pid" 2>/dev/null || true
    fi

    _ticks=$((_wait_s * 10))
    _t=0
    while is_alive "$_pid" && [ "$_t" -lt "$_ticks" ]; do
        sleep 0.1
        _t=$((_t + 1))
    done

    if is_alive "$_pid"; then
        log "$_name (pid=$_pid) still alive after ${_wait_s}s; sending SIGKILL"
        kill -KILL "$_pid" 2>/dev/null || true
    fi
}

if [ "$SIGNAL_CAUGHT" = "1" ]; then
    log "SIGTERM/SIGINT caught: signaling coop-wh-sidecar FIRST for graceful checkpoint handover"
    stop_pid_gracefully "$SIDECAR_PID" "coop-wh-sidecar" "$SHUTDOWN_WAIT_S" 1
    sidecar_rc=0
    wait "$SIDECAR_PID" || sidecar_rc=$?
    log "coop-wh-sidecar exited (rc=$sidecar_rc)"

    # Give the driver a brief window to finish its own clean teardown after CheckpointCommitted,
    # then send SIGTERM and wait up to 3 s before SIGKILL.
    _t=0
    while is_alive "$DRIVER_PID" && [ "$_t" -lt 20 ]; do
        sleep 0.1
        _t=$((_t + 1))
    done
    stop_pid_gracefully "$DRIVER_PID" "driver" 3 1
    driver_rc=0
    wait "$DRIVER_PID" || driver_rc=$?
    log "driver exited (rc=$driver_rc)"

    rm -f "$SIDECAR_PID_FILE" "$DRIVER_PID_FILE"
    exit "$sidecar_rc"
fi

# ---- Unexpected child exit: tear down the sibling cleanly and exit non-zero for restart.
if ! is_alive "$SIDECAR_PID"; then
    sidecar_rc=0
    wait "$SIDECAR_PID" || sidecar_rc=$?
    log "coop-wh-sidecar exited unexpectedly (rc=$sidecar_rc); stopping driver"
    stop_pid_gracefully "$DRIVER_PID" "driver" 5 1
    wait "$DRIVER_PID" 2>/dev/null || true
    rm -f "$SIDECAR_PID_FILE" "$DRIVER_PID_FILE"
    exit "${sidecar_rc:-1}"
else
    driver_rc=0
    wait "$DRIVER_PID" || driver_rc=$?
    log "driver exited unexpectedly (rc=$driver_rc); signaling coop-wh-sidecar to release lease"
    stop_pid_gracefully "$SIDECAR_PID" "coop-wh-sidecar" "$SHUTDOWN_WAIT_S" 1
    wait "$SIDECAR_PID" 2>/dev/null || true
    rm -f "$SIDECAR_PID_FILE" "$DRIVER_PID_FILE"
    [ "$driver_rc" -ne 0 ] && exit "$driver_rc"
    exit 1
fi
