#!/usr/bin/env bash
# Host entrypoint: build a signed, 16 KiB-aligned ARM64 Android APK for Skyrim SE (GOG 1.6.1179.0)
# completely from source inside an isolated Docker builder container.
#
# Usage:
#   ./scripts/build-apk.sh --gog-dir /path/to/SkyrimSE-GOG [options]
#
# Options:
#   --gog-dir DIR      Directory containing your legally owned GOG SkyrimSE.exe (1.6.1179.0)
#   --out DIR          Output directory for the built APK (default: ./out)
#   --work DIR         Persistent build cache directory (default: ./work)
#   --jobs N           Parallel compiler jobs (default: nproc)
#   --image NAME       Docker builder image tag (default: skyrim-se64-builder:latest)
#   --stage STAGE      Run only up to/specific stage: all|deps|sidecar|esp|java|lift|apk (default: all)
#   --no-build-image   Skip rebuilding the Docker builder image if it already exists
#   --version VER      APK versionName (default: 0.1.0-se64)
#   --version-code N   APK versionCode (default: 11)
#   --keystore FILE    Optional Android signing keystore (default: local debug keystore in work/)
#   --key-alias NAME   Signing key alias (default: androiddebugkey)
#   --ks-pass SPEC     apksigner --ks-pass value (default: pass:android)
#   --key-pass SPEC    apksigner --key-pass value (default: pass:android)
set -euo pipefail

REPO="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
GOG_DIR=""
OUT_DIR="$REPO/out"
WORK_DIR="$REPO/work"
JOBS="$(nproc 2>/dev/null || echo 8)"
IMAGE="skyrim-se64-builder:latest"
STAGE="all"
BUILD_IMAGE=1
VERSION_NAME="0.1.0-se64"
VERSION_CODE="11"
KEYSTORE=""
KEY_ALIAS="androiddebugkey"
KS_PASS="pass:android"
KEY_PASS="pass:android"

PINNED_EXE_SHA256="9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f"

while [ $# -gt 0 ]; do
  case "$1" in
    --gog-dir)        GOG_DIR="$2"; shift 2 ;;
    --out)            OUT_DIR="$2"; shift 2 ;;
    --work)           WORK_DIR="$2"; shift 2 ;;
    --jobs)           JOBS="$2"; shift 2 ;;
    --image)          IMAGE="$2"; shift 2 ;;
    --stage)          STAGE="$2"; shift 2 ;;
    --no-build-image) BUILD_IMAGE=0; shift ;;
    --version)        VERSION_NAME="$2"; shift 2 ;;
    --version-code)   VERSION_CODE="$2"; shift 2 ;;
    --keystore)       KEYSTORE="$2"; shift 2 ;;
    --key-alias)      KEY_ALIAS="$2"; shift 2 ;;
    --ks-pass)        KS_PASS="$2"; shift 2 ;;
    --key-pass)       KEY_PASS="$2"; shift 2 ;;
    -h|--help)
      sed -n '2,22p' "$0"
      exit 0
      ;;
    *) echo "Unknown argument: $1" >&2; exit 2 ;;
  esac
done

if [ -z "$GOG_DIR" ]; then
  echo "ERROR: --gog-dir /path/to/SkyrimSE-GOG is required." >&2
  echo "Run with --help for usage." >&2
  exit 2
fi

EXE="$GOG_DIR/SkyrimSE.exe"
if [ ! -f "$EXE" ]; then
  echo "ERROR: $EXE not found." >&2
  exit 2
fi

echo "==> Verifying GOG SkyrimSE.exe (1.6.1179.0) SHA-256..."
GOT_SHA="$(sha256sum "$EXE" | awk '{print $1}')"
if [ "$GOT_SHA" != "$PINNED_EXE_SHA256" ]; then
  echo "ERROR: SkyrimSE.exe SHA-256 mismatch!" >&2
  echo "  Expected (GOG 1.6.1179.0): $PINNED_EXE_SHA256" >&2
  echo "  Found:                     $GOT_SHA" >&2
  echo "Only the unmodified GOG 1.6.1179.0 binary is supported." >&2
  exit 2
fi
echo "    OK: $GOT_SHA"

mkdir -p "$OUT_DIR" "$WORK_DIR"
GOG_DIR="$(CDPATH= cd -- "$GOG_DIR" && pwd)"
OUT_DIR="$(CDPATH= cd -- "$OUT_DIR" && pwd)"
WORK_DIR="$(CDPATH= cd -- "$WORK_DIR" && pwd)"

if [ "$BUILD_IMAGE" -eq 1 ] || ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
  echo "==> Building clean-room Docker builder image ($IMAGE)..."
  docker build -f "$REPO/docker/Dockerfile.builder" -t "$IMAGE" "$REPO"
fi

echo "==> Running offline isolated SE64 ARM64 build (stage=$STAGE, jobs=$JOBS)..."
EXTRA_MOUNTS=()
if [ -n "$KEYSTORE" ]; then
  KS_ABS="$(CDPATH= cd -- "$(dirname -- "$KEYSTORE")" && pwd)/$(basename -- "$KEYSTORE")"
  test -f "$KS_ABS" || { echo "ERROR: Keystore not found: $KS_ABS" >&2; exit 2; }
  EXTRA_MOUNTS+=(-v "$KS_ABS:/keystore.jks:ro")
fi

docker run --rm --network none \
  -v "$REPO:/repo:ro" \
  -v "$GOG_DIR:/gog:ro" \
  -v "$WORK_DIR:/work" \
  -v "$OUT_DIR:/out" \
  "${EXTRA_MOUNTS[@]}" \
  -e "SE64_JOBS=$JOBS" \
  -e "SE64_STAGE=$STAGE" \
  -e "SE64_VERSION_NAME=$VERSION_NAME" \
  -e "SE64_VERSION_CODE=$VERSION_CODE" \
  -e "SE64_KEY_ALIAS=$KEY_ALIAS" \
  -e "SE64_KS_PASS=$KS_PASS" \
  -e "SE64_KEY_PASS=$KEY_PASS" \
  -e "SE64_HOST_UID=$(id -u)" \
  -e "SE64_HOST_GID=$(id -g)" \
  "$IMAGE" /repo/scripts/build-inside-docker.sh

echo "==> Build finished. Artifacts in: $OUT_DIR"
ls -lh "$OUT_DIR"
