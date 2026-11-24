#!/bin/sh
# Create random admin + world-host tokens (never commit them). The files must be readable
# by the container user (uid 65532): the directory stays private to you (0700), the files 0644.
set -eu
d="$(dirname "$0")/../secrets"
mkdir -p "$d"
chmod 0700 "$d"
for f in admin_token world_host_token; do
  if [ ! -s "$d/$f" ]; then
    head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$d/$f"
    chmod 0644 "$d/$f"
    echo "created $d/$f"
  fi
done
