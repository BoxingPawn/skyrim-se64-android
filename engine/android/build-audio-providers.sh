#!/bin/sh
# Compile the current provider + xWMA and the lifted ORIGINAL reverb closure.
# All generated/redist material stays in caller-owned private output directories.
# Usage (inside NDK image): script <repo> <out> <SDL-include> <FFmpeg-install>
# Required: SE64_REVERB_LIFTED_C=/private/.../lifted-v3.c (matching .image.c).
set -eu
repo=$1 out=$2 sdl=$3 ffmpeg=$4
ndk=${SE64_ANDROID_NDK:-/sdk/ndk/27.2.12479018}
cc=$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android33-clang
nm=$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm
lifted=${SE64_REVERB_LIFTED_C:-}
if [ -n "$lifted" ]; then
    image=${lifted%.c}.image.c
    test -s "$lifted" && test -s "$image"
fi
for codec in wmav2 wmapro; do
    "$nm" "$ffmpeg/lib/libavcodec.a" 2>/dev/null | grep -q " D ff_${codec}_decoder$" || {
        echo "FFmpeg lacks $codec; rebuild with armrun/build-ffmpeg-arm64.sh in an owned output directory" >&2; exit 2; }
done
mkdir -p "$out/lib"
se64_cpu_flags=$(python3 "$repo/android_build_profile64.py" "${SE64_ANDROID_BUILD_PROFILE:-default}")
flags="-std=gnu11 -O2 -fPIC -pthread -ffp-contract=off -fsigned-char${se64_cpu_flags:+ $se64_cpu_flags}"
"$cc" $flags -I"$repo" -I"$sdl" -c "$repo/native_audio64.c" -o "$out/native-audio.o"
"$cc" $flags -I"$repo" -c "$repo/xaudio27_api.c" -o "$out/xaudio27.o"
"$cc" $flags -I"$repo" -I"$ffmpeg/include" -c "$repo/xwma_native64.c" -o "$out/xwma-native.o"
if [ -z "$lifted" ]; then
    echo "NOTE: SE64_REVERB_LIFTED_C unset; skipping libse64_original_reverb.so (approximate reverb profile available at runtime)"
    sha256sum "$out/native-audio.o" "$out/xaudio27.o" "$out/xwma-native.o"
    exit 0
fi
# Optional lifted-TU-only flags (see reverb-tls64.md); empty = historical build.
# TLS model: NO -ftls-model by default (the historical global-dynamic/TLSDESC
# build, sha f1c12ed3...). input78b tried -ftls-model=initial-exec here (task c)
# and the Tab REFUSED to boot the reverb: bionic's loader cannot satisfy the
# resulting R_AARCH64_TLS_TPREL64 (static TLS) relocations of a module that is
# dlopen()ed after process start, the dlopen in original_reverb_load64()
# (xaudio27_api.c) failed, and the audio thread stopped with SE_TARGET/3 ~60 s
# into boot (arm C1, 2026-11-11; input78c). dso_tls_audit64.py now rejects any
# static-TLS relocation in a packaged DSO, so SE64_REVERB_TLS_MODEL=initial-exec
# FAILS the build gate: do not gamble on a dlopen-compatible static-TLS model.
tls=${SE64_REVERB_TLS_MODEL:-}
[ -n "$tls" ] && tls="-ftls-model=$tls"
"$cc" $flags ${SE64_REVERB_LIFTED_CFLAGS:-} $tls -I"$repo" -c "$lifted" -o "$out/original-reverb-lifted.o"
"$cc" $flags $tls -shared -I"$repo" "$repo/original_reverb64.c" "$image" \
    "$out/original-reverb-lifted.o" -lm -Wl,-soname,libse64_original_reverb.so \
    -Wl,-z,max-page-size=16384 -o "$out/lib/libse64_original_reverb.so"
# Packaged DSOs are dlopen()ed by the driver at runtime: reject static-TLS
# relocations (bionic dlopen class failure, see above) before anything ships.
python3 "$repo/dso_tls_audit64.py" --dso "$out/lib/libse64_original_reverb.so" \
    --readelf "$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf" \
    ${SE64_DSO_TLS_JSON:+--json "$SE64_DSO_TLS_JSON"}
# se_fp_scalar (strong) and se_execution_pause_dispatch64 (weak, NULL-checked in spinwait64_ext.h)
# are resolved from the real driver when dlopen()ed.
"$nm" -D --undefined-only "$out/lib/libse64_original_reverb.so" | \
    awk '/ (se_|xapo_)/ && $NF != "se_fp_scalar" && !($1 == "w" && $NF == "se_execution_pause_dispatch64") {print;bad=1} END {exit bad}'
sha256sum "$out/native-audio.o" "$out/xaudio27.o" "$out/xwma-native.o" "$out/lib/libse64_original_reverb.so"
