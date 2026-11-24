#!/bin/sh
# SE64 World-Host container healthcheck.
# Verifies:
#   1. `/run-dir/wh.sock` Unix socket exists.
#   2. `/run-dir/wh.healthy` exists and was refreshed within COOP_WH_HEALTH_MAX_AGE_S (default 15 s).
#   3. Both `coop-wh-sidecar` and the SE64 driver PIDs are live (non-zombie) processes.
set -eu

RUN_DIR="${COOP_WH_RUN_DIR:-/run-dir}"
IPC_SOCKET="${COOP_WH_IPC_SOCKET:-$RUN_DIR/wh.sock}"
HEALTH_FILE="${COOP_WH_HEALTH_FILE:-$RUN_DIR/wh.healthy}"
DRIVER_PID_FILE="$RUN_DIR/driver.pid"
SIDECAR_PID_FILE="$RUN_DIR/sidecar.pid"
MAX_AGE_S="${COOP_WH_HEALTH_MAX_AGE_S:-15}"

is_alive() {
    _pid="$1"
    case "$_pid" in
        ''|*[!0-9]*) return 1 ;;
    esac
    [ -r "/proc/$_pid/stat" ] || return 1
    _raw="$(cat "/proc/$_pid/stat" 2>/dev/null || true)"
    [ -n "$_raw" ] || return 1
    _after="${_raw##*) }"
    _state="${_after%% *}"
    [ "$_state" != "Z" ] && [ "$_state" != "X" ]
}

if [ ! -S "$IPC_SOCKET" ]; then
    echo "unhealthy: missing IPC socket $IPC_SOCKET" >&2
    exit 1
fi

if [ ! -f "$HEALTH_FILE" ]; then
    echo "unhealthy: missing health file $HEALTH_FILE" >&2
    exit 1
fi

now="$(date +%s)"
mtime="$(stat -c '%Y' "$HEALTH_FILE")"
age=$((now - mtime))
if [ "$age" -gt "$MAX_AGE_S" ]; then
    echo "unhealthy: $HEALTH_FILE stale (${age}s > ${MAX_AGE_S}s)" >&2
    exit 1
fi

if [ ! -r "$SIDECAR_PID_FILE" ]; then
    echo "unhealthy: missing $SIDECAR_PID_FILE" >&2
    exit 1
fi
sidecar_pid="$(tr -d ' \t\r\n' < "$SIDECAR_PID_FILE")"
if ! is_alive "$sidecar_pid"; then
    echo "unhealthy: sidecar pid $sidecar_pid not alive" >&2
    exit 1
fi

if [ ! -r "$DRIVER_PID_FILE" ]; then
    echo "unhealthy: missing $DRIVER_PID_FILE" >&2
    exit 1
fi
driver_pid="$(tr -d ' \t\r\n' < "$DRIVER_PID_FILE")"
if ! is_alive "$driver_pid"; then
    echo "unhealthy: driver pid $driver_pid not alive" >&2
    exit 1
fi

exit 0
