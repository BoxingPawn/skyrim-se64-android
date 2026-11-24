#!/usr/bin/env bash
# Stage or push your legally owned GOG Skyrim Special Edition (1.6.1179.0) Data/ folder
# and optimal Android runtime configs onto your Android device or into a local folder for USB copy.
#
# Usage:
#   ./scripts/prepare-game-files.sh --gog-dir /path/to/SkyrimSE-GOG --serial <adb-serial>
#   ./scripts/prepare-game-files.sh --gog-dir /path/to/SkyrimSE-GOG --out-dir ./android-obb-staging
set -euo pipefail

GOG_DIR=""
SERIAL=""
OUT_DIR=""
PROFILE="high"

while [ $# -gt 0 ]; do
  case "$1" in
    --gog-dir) GOG_DIR="$2"; shift 2 ;;
    --serial)  SERIAL="$2"; shift 2 ;;
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    --profile) PROFILE="$2"; shift 2 ;; # high (12GB+ RAM / Snapdragon 8 Gen 3+) | medium (8GB RAM)
    -h|--help) sed -n '2,8p' "$0"; exit 0 ;;
    *) echo "Unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [ -z "$GOG_DIR" ] || { [ -z "$SERIAL" ] && [ -z "$OUT_DIR" ]; }; then
  echo "Usage: $0 --gog-dir <GOG_DIR> (--serial <ADB_SERIAL> | --out-dir <STAGING_DIR>)" >&2
  exit 2
fi

DATA_DIR="$GOG_DIR/Data"
if [ ! -f "$DATA_DIR/Skyrim.esm" ]; then
  echo "ERROR: $DATA_DIR/Skyrim.esm not found." >&2
  exit 2
fi

TMP_CFG="$(mktemp -d)"
trap 'rm -rf "$TMP_CFG"' EXIT

# Mandatory Adreno Vulkan workaround: disable SPIR-V floatControls (fixes shadowed lighting & 1st-person pass)
cat > "$TMP_CFG/dxvk.conf" << 'EOF'
d3d11.floatControls = False
EOF

# Default Android runtime environment (AHB direct GPU present + 90-degree pre-rotation)
cat > "$TMP_CFG/se64.env" << 'EOF'
SE64_PRESENT_AHB=1
SE64_PRESENT_AHB_PREROT=90
EOF

if [ "$PROFILE" = "medium" ]; then
  cat > "$TMP_CFG/se64.prefs.ini" << 'EOF'
[Display]
iSize W=1280
iSize H=720
iShadowMapResolution=512
[General]
iTexMipMapSkip=2
EOF
else
  cat > "$TMP_CFG/se64.prefs.ini" << 'EOF'
[Display]
iSize W=1920
iSize H=1080
iShadowMapResolution=1024
[General]
iTexMipMapSkip=0
EOF
fi

if [ -n "$OUT_DIR" ]; then
  DEST="$OUT_DIR/com.plum.se64/run"
  mkdir -p "$DEST/Game/Data"
  echo "==> Copying GOG Data/ to $DEST/Game/Data ..."
  cp -a "$DATA_DIR/." "$DEST/Game/Data/"
  for ini in Skyrim.ini SkyrimPrefs.ini SkyrimCustom.ini; do
    [ -f "$GOG_DIR/$ini" ] && cp "$GOG_DIR/$ini" "$DEST/Game/$ini"
  done
  cp "$TMP_CFG/dxvk.conf" "$TMP_CFG/se64.env" "$TMP_CFG/se64.prefs.ini" "$DEST/"
  echo "DONE. Copy '$OUT_DIR/com.plum.se64' to '/sdcard/Android/obb/com.plum.se64' on your Android device."
  exit 0
fi

ADB=(adb -s "$SERIAL")
OBB="/sdcard/Android/obb/com.plum.se64/run"
echo "==> Preparing $OBB on device $SERIAL..."
"${ADB[@]}" shell "mkdir -p '$OBB/Game/Data'"
echo "==> Pushing runtime configs (dxvk.conf, se64.env, se64.prefs.ini)..."
"${ADB[@]}" push "$TMP_CFG/dxvk.conf" "$OBB/dxvk.conf"
"${ADB[@]}" push "$TMP_CFG/se64.env" "$OBB/se64.env"
"${ADB[@]}" push "$TMP_CFG/se64.prefs.ini" "$OBB/se64.prefs.ini"
echo "==> Pushing GOG Skyrim SE Data/ (~13 GB, this takes a few minutes over USB/Wi-Fi)..."
"${ADB[@]}" push "$DATA_DIR/." "$OBB/Game/Data/"
echo "DONE! Launch 'Skyrim SE64' on your Android device to configure language, graphics, mods, or Co-op."
