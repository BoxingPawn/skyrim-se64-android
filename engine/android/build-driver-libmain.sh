#!/bin/sh
# Build the real Android driver and libmain. SE64_ANDROID_LINKAGE=exec builds
# libse64_driver_exec.so + the APK shell libmain (the production APK profile).
# The legacy shared profile embeds the driver and requires PIC prefix objects.
#
# Runs inside the recovery image (NDK only) with private inputs mounted
# read-only. Nothing private is copied into the repository.
#
# Env overrides (defaults are this task's pinned private paths):
#   SE64_ANDROID_NDK    NDK root
#   SE64_DRIVER_SOURCE  staged driver tree (child-locale-driver.c, worker-locale.c, translated.c)
#   SE64_ARMFULL        se64-armfull package (helper .o files + lib/*.so + bundle)
#   SE64_POOL           accepted-prefix objects dir (translated-arm64.o)
#   SE64_ARMRUN         se64-armrun dir (translated-current-arm64.o)
#   SE64_FP_DIR         se64-fp64 dir (arm/softfloat.a)
#   SE64_SDL_INCLUDE    SDL2 headers (donor source)
#   SE64_DRIVER_OUT     output dir (default ./build-driver)
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH= cd -- "$here/.." && pwd)
ndk=${SE64_ANDROID_NDK:-/sdk/ndk/27.2.12479018}
staged=${SE64_DRIVER_SOURCE:-/staging/native-local}
armfull=${SE64_ARMFULL:-/armfull}
pool=${SE64_POOL:-/pool}
armrun=${SE64_ARMRUN:-/armrun}
fp=${SE64_FP_DIR:-/fp64}
sdl_inc=${SE64_SDL_INCLUDE:-/donor/source/android/app/jni/SDL2/include}
out=${SE64_DRIVER_OUT:-$here/build-driver}
ffmpeg=${SE64_FFMPEG_ARM64:-/ffmpeg}
prefix_object=${SE64_POOL_OBJECT:-$pool/translated-arm64.o}
current_object=${SE64_TRANSLATED_OBJECT:-$armrun/translated-current-arm64.o}
softfloat_archive=${SE64_SOFTFLOAT_ARCHIVE:-$fp/arm/softfloat.a}
fp_source=${SE64_FP_SOURCE:-$fp/fp_softfloat.c}
linkage=${SE64_ANDROID_LINKAGE:-shared}
case "$linkage" in exec|shared) ;; *) echo "SE64_ANDROID_LINKAGE must be exec or shared" >&2; exit 2 ;; esac
api=33

cc="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android${api}-clang"
readelf="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
test -x "$cc" || { echo "NDK clang missing: $cc" >&2; exit 2; }
test -s "$staged/child-locale-driver.c" || { echo "missing $staged/child-locale-driver.c" >&2; exit 2; }
test -s "$staged/worker-locale.c"       || { echo "missing $staged/worker-locale.c" >&2; exit 2; }
test -s "$prefix_object"      || { echo "missing $pool/translated-arm64.o" >&2; exit 2; }
test -s "$current_object" || { echo "missing armrun translated-current" >&2; exit 2; }
test -s "$softfloat_archive"           || { echo "missing $fp/arm/softfloat.a" >&2; exit 2; }
test -s "$sdl_inc/SDL.h"                || { echo "missing SDL headers: $sdl_inc" >&2; exit 2; }
for f in libSDL2.so libc++_shared.so libse64_bink1.so libse64_d3d11.so libse64_d3d11_guest_bridge.so libse64_dxgi.so libse64_dxgi_guest_bridge.so; do
    test -s "$armfull/lib/$f" || { echo "missing $armfull/lib/$f" >&2; exit 2; }
done

mkdir -p "$out"
# The builder must supply the source/object identity of its accepted snapshot.
# An old hardcoded translation pin silently encouraged stale-prefix packages.
: "${SE64_TRANSLATED_SHA256:?set the staged translated.c SHA from generation provenance}"
: "${SE64_POOL_OBJECT_SHA256:?set the immutable accepted prefix object SHA}"
: "${SE64_TRANSLATED_OBJECT_SHA256:?set the continuation object SHA}"
printf '%s  %s\n' "$SE64_TRANSLATED_SHA256" "$staged/translated.c" \
 "$SE64_POOL_OBJECT_SHA256" "$prefix_object" \
 "$SE64_TRANSLATED_OBJECT_SHA256" "$current_object" | sha256sum -c -

# Optional CPU target only: keep default invocation byte-for-byte unchanged.
se64_cpu_flags=$(python3 "$repo/android_build_profile64.py" "${SE64_ANDROID_BUILD_PROFILE:-default}")
flags="-std=gnu11 -O2 -ffp-contract=off -pthread -fPIC${se64_cpu_flags:+ $se64_cpu_flags}"
incs="-I$repo -I$repo/input -I$repo/d3d11 -I$staged -I$repo/third_party/softfloat/source/include -I$sdl_inc"

# BEGIN driver worker lookup profiles. Read live bounds/backing/permissions;
# the managed-heap index binds only after validating a disjoint region table.
# Scope these flags to the driver/worker, leaving accepted objects reusable.
se64_lookup_flags=''
case "${SE64_REGION_INDEX:-0}" in
    0) ;;
    1) se64_lookup_flags='-DSE64_REGION_INDEX=1' ;;
    *) echo 'SE64_REGION_INDEX must be 0 or 1' >&2; exit 2 ;;
esac
case "${SE64_DRIVER_FAST_REGION_HIT:-0}" in
    0) ;;
    1) se64_lookup_flags="$se64_lookup_flags -DSE64_FAST_REGION_HIT64=1" ;;
    *) echo 'SE64_DRIVER_FAST_REGION_HIT must be 0 or 1' >&2; exit 2 ;;
esac
# Optional extra driver/worker defines (e.g. -DSE64_POSTPREFIX_SWAP_DEFAULT=1, docs/SE64-POSTPREFIX-SWAP.md). Empty = historical build.
se64_lookup_flags="$se64_lookup_flags ${SE64_DRIVER_EXTRA_CFLAGS:-}"
if [ -n "${se64_lookup_flags# }" ]; then
    cmp "$repo/runtime.h" "$staged/runtime.h"
    cmp "$repo/execution_state64.h" "$staged/execution_state64.h"
fi
# END driver worker lookup profiles

# Explicit managed backing profile. The generated driver recipe is applied
# privately before this build; immutable prefix/runtime objects stay accepted.
se64_identity_objects=''
se64_driver_c="$staged/child-locale-driver.c"
case "${SE64_MANAGED_IDENTITY_BUILD:-0}" in
 0) ;;
 1)
    se64_lookup_flags="$se64_lookup_flags -DSE64_MANAGED_BACKING64=1"
    python3 "$repo/managed_identity_recipe64.py" "$staged/child-locale-driver.c" --output "$out/child-locale-driver-managed.c"
    se64_driver_c="$out/child-locale-driver-managed.c"
    "$cc" $flags $incs -c "$repo/managed_identity64.c" -o "$out/managed-identity.o"
    "$cc" $flags $incs -c "$repo/direct_memory64.c" -o "$out/direct-memory.o"
    "$cc" -fPIC -c "$repo/identity_access64.S" -o "$out/identity-access.o"
    se64_identity_objects="$out/managed-identity.o $out/direct-memory.o $out/identity-access.o"
    ;;
 *) echo 'SE64_MANAGED_IDENTITY_BUILD must be 0 or 1' >&2; exit 2 ;;
esac

# Apply persistence to an owned driver copy; never mutate staged originals.
python3 "$repo/android_save_recipe64.py" "$se64_driver_c" --output "$out/child-locale-driver-save.c"
se64_driver_c="$out/child-locale-driver-save.c"

# R21 present1: splice the AHB present hook into the driver copy. Only a
# build that sets SE64_PRESENT_AHB_BUILD=1 changes; the recipe refuses to
# apply twice and pins the anchor bytes (present_ahb_recipe64.py --audit).
if [ "${SE64_PRESENT_AHB_BUILD:-0}" = "1" ]; then
    python3 "$repo/present_ahb_recipe64.py" "$se64_driver_c" \
        --output "$out/child-locale-driver-ahb.c"
    se64_driver_c="$out/child-locale-driver-ahb.c"
fi

# Native providers are recompiled from this checkout with -fPIC: the armfull
# package objects were built -fPIE and their local-exec TLS relocations
# (se_region_hint) cannot be linked into a shared object.
SE64_ANDROID_NDK="$ndk" sh -c "$(tr -d '\r' < "$here/build-audio-providers.sh")" "$here/build-audio-providers.sh" "$repo" "$out" "$sdl_inc" "$ffmpeg"
"$cc" $flags $incs -c "$repo/input/dinput8_api.c" -o "$out/dinput8.o"
"$cc" $flags $incs -c "$repo/native_window_sdl.c" -o "$out/native-window-sdl.o"
# WIC lossless BMP/PNG provider uses Android system libz (no libpng/FFmpeg codec).
"$cc" $flags $incs -c "$repo/wic_native64.c" -o "$out/wic-native.o"
# Optional exact native FP fast path (docs/SE64-FPFAST.md): SE64_FP_CFLAGS=-DSE_FP_NATIVE_FAST. Empty = historical build.
"$cc" $flags ${SE64_FP_CFLAGS:-} $incs -c "$fp_source" -o "$out/fp-softfloat.o"
"$cc" $flags $incs -I"$here/app/src/main/cpp" \
    -c "$here/app/src/main/cpp/se64_diagnostics.c" -o "$out/se64-diagnostics.o"

# The driver entry (plain main in the staged source) becomes a callable symbol.
# -Dgregs=regs: the staged execution.h sampler reads x86 ucontext.gregs; on
# aarch64 bionic the field is `regs` (uint64[31]). The sampler stays inactive
# (SE64_TURN_PROFILE is not set on Android) - same fix as the armfull build.
"$cc" $flags $se64_lookup_flags $incs -Dgregs=regs -Dmain=se64_driver_main -c "$se64_driver_c" -o "$out/child-locale-driver.o"
"$cc" $flags $se64_lookup_flags $incs -Dgregs=regs -c "$staged/worker-locale.c" -o "$out/worker-locale.o"
if [ "$linkage" = exec ]; then
    "${cc}" $flags $incs -DSE64_ANDROID_EXEC_DRIVER -I"$here/app/src/main/cpp" \
        -c "$here/app/src/main/cpp/se64_main.c" -o "$out/se64_main.o"
    for name in se64_present_sw se64_present_row; do
        "$cc" $flags $incs -I"$here/app/src/main/cpp" \
            -c "$here/app/src/main/cpp/$name.c" -o "$out/$name.o"
    done
    # R21 present1 presenter. C++ because NDK surface_control.h declares
    # setGeometry/setCrop with C++ references; inert unless the profile sets
    # SE64_PRESENT_AHB=1 (default path identical to today's).
    "${cc}++" -std=gnu++17 -O2 -ffp-contract=off -pthread -fPIC${se64_cpu_flags:+ $se64_cpu_flags} \
        $incs -I"$here/app/src/main/cpp" \
        -c "$here/app/src/main/cpp/se64_present_ahb.cpp" -o "$out/se64_present_ahb.o"
    "$cc" $flags $incs -c "$repo/android_perf64.c" -o "$out/android-perf.o"
    "$cc" -shared -o "$out/libmain.so" "$out/se64_main.o" "$out/se64-diagnostics.o" \
        "$out/se64_present_sw.o" "$out/se64_present_row.o" "$out/se64_present_ahb.o" "$out/android-perf.o" -L"$armfull/lib" \
        -lSDL2 -llog -landroid -lz -Wl,--no-undefined -Wl,-soname,libmain.so -Wl,-z,max-page-size=16384
    "$cc" $flags $incs -c "$here/driver_exec_entry64.c" -o "$out/driver-exec-entry.o"
else
    "$cc" $flags $incs -DSE64_ANDROID_DRIVER -I"$here/app/src/main/cpp" \
        -c "$here/app/src/main/cpp/se64_main.c" -o "$out/se64_main.o"
fi

# Link the driver, its immutable accepted-prefix object, today's translation,
# softfloat and the native providers (window/audio/input) plus the DXVK guest
# bridges, Bink provider and SDL2 from the armfull package.
# System -lz below is required by WIC as well as the existing shell/audio.
# 16 KB max-page-size keeps the .so installable on 16 KB-page devices.
if [ "$linkage" = exec ]; then
    link_mode='-pie'
    driver_output="$out/libse64_driver_exec.so"
    driver_soname=libse64_driver_exec.so
    entry_objects="$out/driver-exec-entry.o"
else
    link_mode='-shared'
    driver_output="$out/libmain.so"
    driver_soname=libmain.so
    entry_objects="$out/se64_main.o $out/se64-diagnostics.o"
fi
runtime_exports=$(python3 "$repo/driver_exports64.py" flags)
"$cc" $link_mode $runtime_exports -o "$driver_output" $entry_objects \
    "$out/child-locale-driver.o" "$out/worker-locale.o" $se64_identity_objects \
    "$prefix_object" "$current_object" \
    "$out/fp-softfloat.o" "$softfloat_archive" \
    "$out/dinput8.o" "$out/native-audio.o" \
    "$out/native-window-sdl.o" "$out/wic-native.o" "$out/xaudio27.o" "$out/xwma-native.o" \
    -Wl,--start-group "$ffmpeg/lib/libavcodec.a" "$ffmpeg/lib/libavutil.a" -Wl,--end-group \
    -L"$armfull/lib" -Wl,-rpath,'$ORIGIN' -Wl,-soname,"$driver_soname" \
    -lse64_d3d11_guest_bridge -lse64_dxgi_guest_bridge -lse64_bink1 -lSDL2 \
    -lm -ldl -llog -landroid -lz \
    -Wl,--allow-multiple-definition -Wl,--no-undefined -Wl,--export-dynamic \
    -Wl,--version-script,"$here/driver_symbols64.map" \
    -Wl,-z,max-page-size=16384

python3 "$repo/driver_exports64.py" check --driver "$driver_output" \
    --nm "$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm"
if "$readelf" --dyn-syms "$driver_output" | grep -Eq '[[:space:]]se_f_[[:alnum:]_]+$'; then
    echo "driver must not export se_f_*: bundle interior entries would bind single-entry prefix bodies" >&2
    exit 2
fi

# R21 input78c: driver-start gates. input78s/input78b crashed on the Tab ~411 ms after
# exec: an .init_array constructor stored through the GOT slot of the weak-UNDEFINED
# se64_direct_lane_publish64 (0 under BIND_NOW). The pure-ELF audit below is MANDATORY
# for the exec driver (catches exactly that: any constructor store/branch through a
# weak-UNDEFINED slot). The qemu execution run relinks the same driver objects as a
# static aarch64 binary and runs them through all constructors into main; it is
# best-effort (needs qemu-aarch64-static + the ffmpeg archives), skip with
# SE64_SKIP_DRIVER_START_GATE=1.
if [ "$link_mode" = '-pie' ]; then
    python3 "$repo/driver_start_audit64.py" --driver "$driver_output" \
        --readelf "$readelf" \
        --objdump "$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-objdump" || exit 2
    if [ "${SE64_SKIP_DRIVER_START_GATE:-0}" != 1 ] \
       && [ -s "$repo/driver_start_gate64.sh" ] \
       && command -v qemu-aarch64-static >/dev/null 2>&1 \
       && [ -s "$ffmpeg/lib/libavcodec.a" ]; then
        gate_inputs="$out/driverstart-inputs"
        mkdir -p "$gate_inputs"
        ln -f "$current_object" "$gate_inputs/translated-current-arm64.o" 2>/dev/null \
            || cp "$current_object" "$gate_inputs/translated-current-arm64.o"
        ln -f "$softfloat_archive" "$gate_inputs/softfloat.a" 2>/dev/null \
            || cp "$softfloat_archive" "$gate_inputs/softfloat.a"
        if [ -s "$armrun/empty-current-arm64.o" ]; then
            ln -f "$armrun/empty-current-arm64.o" "$gate_inputs/empty-current-arm64.o" 2>/dev/null \
                || cp "$armrun/empty-current-arm64.o" "$gate_inputs/empty-current-arm64.o"
        else
            # placeholder TU: the start path never calls into the empty-continuation
            echo 'int se64_driverstart_empty_stub;' \
                | "$cc" -c -x c - -o "$gate_inputs/empty-current-arm64.o"
        fi
        SE64_NDK_CLANG="$cc" SE64_QEMU=qemu-aarch64-static \
        SE64_DRIVER_INPUTS="$gate_inputs" SE64_FFMPEG_LIB="$ffmpeg/lib" \
            sh "$repo/driver_start_gate64.sh" "$out" "$out/driverstart" \
               "$(basename "$(dirname "$out")")-$(basename "$out")" || exit 2
    else
        echo "driver start execution gate SKIPPED (no qemu-aarch64-static or ffmpeg archives; the ELF audit above still ran)"
    fi
fi
echo "Package $out/lib/libse64_original_reverb.so beside libmain.so (and $driver_output for exec linkage)"
echo "---- libmain.so"
ls -l "$out/libmain.so"
"$readelf" -d "$out/libmain.so" | grep -E 'NEEDED|SONAME|RPATH|RUNPATH' || true
echo "---- required exports"
"$readelf" --dyn-syms "$out/libmain.so" | grep -E 'SDL_main|se64_driver_main|Java_com_plum_se64_Se64Activity_' | head -10
echo "---- page alignment (max-page-size)"
"$readelf" -l "$out/libmain.so" | grep -E 'LOAD' | head -8
echo "built: $out/libmain.so"
