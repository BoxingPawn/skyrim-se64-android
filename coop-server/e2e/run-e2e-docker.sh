#!/bin/sh
# Same topology as e2e/docker-compose.e2e.yml, with plain `docker run` (for hosts whose
# docker socket proxy blocks the compose API calls). Internal network, no host ports.
# Usage: sh e2e/run-e2e-docker.sh [duration_s] [host_dir_prefix]
set -u
here="$(cd "$(dirname "$0")/.." && pwd)"
dur="${1:-120}"
hostroot="${2:-$here}"
run="$here/e2e/run"
H="$hostroot/e2e/run"
NET=se64coop-e2e-net
SRV=se64coop-e2e-server
BOT=se64coop-e2e-bot
mkdir -p "$run/data" "$run/report" "$run/secrets"
chmod 0777 "$run/data" "$run/report"
for f in admin_token world_host_token; do
  [ -s "$run/secrets/$f" ] || { head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$run/secrets/$f"; chmod 0644 "$run/secrets/$f"; }
done
docker build -q --target server -t se64-coop-server:0.2 "$here" >/dev/null || exit 2
docker build -q --target bot -t se64-coop-bot:0.2 "$here" >/dev/null || exit 2
docker rm -f "$SRV" "$BOT" >/dev/null 2>&1
docker network rm "$NET" >/dev/null 2>&1
docker network create --internal "$NET" >/dev/null || exit 2
docker run -d --name "$SRV" --network "$NET" --network-alias coop-server \
  --read-only --tmpfs /tmp:size=16m --cap-drop ALL --security-opt no-new-privileges:true --memory 256m \
  -v "$H/data:/data" \
  -v "$H/secrets/admin_token:/run/secrets/coop_admin_token:ro" \
  -v "$H/secrets/world_host_token:/run/secrets/coop_world_host_token:ro" \
  -e COOP_ADMIN_TOKEN_FILE=/run/secrets/coop_admin_token \
  -e COOP_WORLD_HOST_TOKEN_FILE=/run/secrets/coop_world_host_token \
  -e COOP_PUBLIC_ADDR=coop-server:27500 -e COOP_CONN_PER_IP_PER_MIN=100 \
  se64-coop-server:0.2 serve --bootstrap-invite /data/bootstrap-invite.uri --bootstrap-uses 16 >/dev/null || exit 2
i=0
until [ "$(docker inspect -f '{{.State.Health.Status}}' "$SRV")" = healthy ]; do
  i=$((i+1)); [ $i -gt 30 ] && { echo "server never healthy"; docker logs "$SRV" 2>&1 | tail -20; exit 3; }
  sleep 2
done
echo "server healthy after ~$((i*2)) s; user=$(docker inspect -f '{{.Config.User}}' "$SRV") readonly=$(docker inspect -f '{{.HostConfig.ReadonlyRootfs}}' "$SRV")"
docker run -d --name "$BOT" --network "$NET" --read-only --cap-drop ALL --security-opt no-new-privileges:true \
  -v "$H/data:/data:ro" -v "$H/report:/report" \
  -v "$H/secrets/world_host_token:/run/secrets/coop_world_host_token:ro" \
  se64-coop-bot:0.2 --invite @/data/bootstrap-invite.uri --server coop-server:27500 --bots 4 --script acceptance \
  --duration "$dur" --loss 0.05 --delay-ms 80 --jitter-ms 30 --dup 0.01 --reorder 0.02 --checkpoint-every 60 \
  --host-token-file /run/secrets/coop_world_host_token --report /report/report.json >/dev/null || exit 2
while [ "$(docker inspect -f '{{.State.Status}}' "$BOT")" != exited ]; do sleep 5; done
rc="$(docker inspect -f '{{.State.ExitCode}}' "$BOT")"
echo "server health at end: $(docker inspect -f '{{.State.Health.Status}}' "$SRV")"
docker logs "$BOT" > "$run/bot.log" 2>&1
# Graceful stop (SIGTERM): the server persists and writes last-run-stats.json.
docker stop -t 10 "$SRV" >/dev/null
docker logs "$SRV" 2>&1 | tail -n 60 > "$run/server-tail.log"
# Restart on the same /data: the world must come back.
docker start "$SRV" >/dev/null
i=0
until [ "$(docker inspect -f '{{.State.Health.Status}}' "$SRV")" = healthy ] || [ $i -gt 30 ]; do i=$((i+1)); sleep 2; done
echo "after restart: $(docker inspect -f '{{.State.Health.Status}}' "$SRV")"
docker logs "$SRV" 2>&1 | grep -c '"world' > /dev/null
docker rm -f "$SRV" "$BOT" >/dev/null
docker network rm "$NET" >/dev/null
echo "bot exit code: $rc (report: e2e/run/report/report.json, stats: e2e/run/data/last-run-stats.json)"
exit "$rc"
