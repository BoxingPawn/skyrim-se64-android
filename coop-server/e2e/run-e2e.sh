#!/bin/sh
# Docker-compose end-to-end run. Usage: sh e2e/run-e2e.sh [duration_s] [host_dir_prefix]
#   host_dir_prefix: how the docker daemon sees this repo (default: this directory).
set -eu
here="$(cd "$(dirname "$0")/.." && pwd)"
dur="${1:-120}"
hostroot="${2:-$here}"
run="$here/e2e/run"
mkdir -p "$run/data" "$run/report" "$run/secrets"
chmod 0777 "$run/data" "$run/report"
for f in admin_token world_host_token; do
  [ -s "$run/secrets/$f" ] || { head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$run/secrets/$f"; chmod 0644 "$run/secrets/$f"; }
done
export E2E_DATA="$hostroot/e2e/run/data" E2E_REPORT="$hostroot/e2e/run/report" E2E_SECRETS="$hostroot/e2e/run/secrets" E2E_DURATION="$dur"
cd "$here/e2e"
set +e
# Detached + polling (no attach/exec needed; works behind restrictive docker socket proxies).
P="docker compose -p se64coop-e2e -f docker-compose.e2e.yml"
$P up -d --build
bot="$($P ps -a -q coop-bot)"
srv="$($P ps -a -q coop-server)"
echo "server health: $(docker inspect -f '{{.State.Health.Status}}' "$srv" 2>/dev/null)"
while [ "$(docker inspect -f '{{.State.Status}}' "$bot")" != "exited" ]; do sleep 5; done
rc="$(docker inspect -f '{{.State.ExitCode}}' "$bot")"
echo "server health at end: $(docker inspect -f '{{.State.Health.Status}}' "$srv")"
docker logs "$srv" 2>&1 | tail -n 40 > "$run/server-tail.log"
$P down -t 10
echo "bot exit code: $rc (report: e2e/run/report/report.json, server stats: e2e/run/data/last-run-stats.json)"
exit "$rc"
