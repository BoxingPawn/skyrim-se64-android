#!/bin/sh
set -eu

if [ "$#" -lt 2 ] || [ "$#" -gt 4 ]; then
    echo "usage: $0 SOFTFLOAT_SOURCE_DIR OUTPUT_ARCHIVE [CC [AR]]" >&2
    exit 2
fi

source_dir=$1
output_archive=$2
cc=${3:-gcc}
ar=${4:-ar}
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/se64-softfloat-pic.XXXXXX")
trap 'rm -rf "$build_dir"' EXIT HUP INT TERM

mkdir -p "$build_dir/source" "$(dirname "$output_archive")"
cp -a "$source_dir/." "$build_dir/source/"
# Source trees may contain stale non-PIC objects; flags alone do not invalidate make.
make -C "$build_dir/source" clean >/dev/null
make -j4 -C "$build_dir/source" CC="$cc" AR="$ar" \
    CFLAGS='-O2 -fPIC -ftls-model=global-dynamic -fvisibility=hidden'
cp "$build_dir/source/softfloat.a" "$output_archive"
