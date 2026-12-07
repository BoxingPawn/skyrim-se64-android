#!/bin/sh
# Build libhook_impl.so, libmain_hook.so, libfile_redirect_hook.so, and libse64_vk_loader.so
# (16 KiB aligned, ARMv8.2-a / LRCPC2=0, zero _Thread_local, NDK-only NEEDED).
set -eu
HERE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
REPO_ROOT="$(CDPATH= cd -- "$HERE/../../../../../.." && pwd)"
ADRENO="${SE64_ADRENOTOOLS_DIR:-$REPO_ROOT/third_party/libadrenotools}"
NDK="${SE64_ANDROID_NDK:-${ANDROID_NDK_HOME:-}}"
OUT="${SE64_VK_LOADER_OUT:-/tmp/se64-vk-loader}"
test -n "$NDK" || { echo "SE64_ANDROID_NDK or ANDROID_NDK_HOME required" >&2; exit 2; }
test -d "$ADRENO/src" || { echo "libadrenotools not found at $ADRENO" >&2; exit 2; }

BIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
CC="$BIN/aarch64-linux-android33-clang"
CXX="$BIN/aarch64-linux-android33-clang++"
AR="$BIN/llvm-ar"
OBJDUMP="$BIN/llvm-objdump"
READELF="$BIN/llvm-readelf"

mkdir -p "$OUT" && rm -rf "$OUT/obj" "$OUT/lib" && mkdir -p "$OUT/obj" "$OUT/lib"
CFLAGS="-O2 -fPIC -march=armv8.2-a -ffp-contract=off -Wall -Wextra"
CXXFLAGS="-std=c++20 -O2 -fPIC -march=armv8.2-a -ffp-contract=off -fno-rtti -Wall -Wextra"
INC_LNS="-I$ADRENO/lib/linkernsbypass"
INC_ADR="-I$ADRENO/include -I$ADRENO $INC_LNS"
LD16K="-Wl,-z,max-page-size=16384"

# 1. linkernsbypass static archive
"$CXX" $CXXFLAGS $INC_LNS -c "$ADRENO/lib/linkernsbypass/android_linker_ns.cpp" -o "$OUT/obj/android_linker_ns.o"
"$CXX" $CXXFLAGS $INC_LNS -c "$ADRENO/lib/linkernsbypass/elf_soname_patcher.cpp" -o "$OUT/obj/elf_soname_patcher.o"
"$AR" rcs "$OUT/obj/liblinkernsbypass.a" "$OUT/obj/android_linker_ns.o" "$OUT/obj/elf_soname_patcher.o"

# 2. libadrenotools static archive
"$CXX" $CXXFLAGS $INC_ADR -c "$ADRENO/src/driver.cpp" -o "$OUT/obj/driver.o"
"$CXX" $CXXFLAGS $INC_ADR -c "$ADRENO/src/bcenabler.cpp" -o "$OUT/obj/bcenabler.o"
"$AR" rcs "$OUT/obj/libadrenotools.a" "$OUT/obj/driver.o" "$OUT/obj/bcenabler.o"

# 3. libhook_impl.so + libmain_hook.so + libfile_redirect_hook.so
"$CXX" $CXXFLAGS -fvisibility=hidden $INC_ADR -c "$ADRENO/src/hook/hook_impl.cpp" -o "$OUT/obj/hook_impl.o"
"$CXX" -shared -static-libstdc++ $LD16K -Wl,-soname,libhook_impl.so \
  "$OUT/obj/hook_impl.o" "$OUT/obj/liblinkernsbypass.a" \
  -llog -ldl -o "$OUT/lib/libhook_impl.so"

"$CC" $CFLAGS -fvisibility=hidden -c "$ADRENO/src/hook/main_hook.c" -o "$OUT/obj/main_hook.o"
"$CC" -shared $LD16K -Wl,-z,global -Wl,-soname,libmain_hook.so \
  "$OUT/obj/main_hook.o" -L"$OUT/lib" -lhook_impl -ldl \
  -o "$OUT/lib/libmain_hook.so"

"$CC" $CFLAGS -fvisibility=hidden -c "$ADRENO/src/hook/file_redirect_hook.c" -o "$OUT/obj/file_redirect_hook.o"
"$CC" -shared $LD16K -Wl,-z,global -Wl,-soname,libfile_redirect_hook.so \
  "$OUT/obj/file_redirect_hook.o" -L"$OUT/lib" -lhook_impl -ldl \
  -o "$OUT/lib/libfile_redirect_hook.so"

# 4. libse64_vk_loader.so (LD_PRELOAD shim for libse64_driver_exec.so)
"$CXX" $CXXFLAGS -fvisibility=hidden $INC_ADR -c "$HERE/se64_vk_loader.cpp" -o "$OUT/obj/se64_vk_loader.o"
"$CXX" -shared -static-libstdc++ $LD16K -Wl,-soname,libse64_vk_loader.so \
  -Wl,--exclude-libs,libadrenotools.a:liblinkernsbypass.a \
  "$OUT/obj/se64_vk_loader.o" "$OUT/obj/libadrenotools.a" "$OUT/obj/liblinkernsbypass.a" \
  -landroid -llog -ldl -o "$OUT/lib/libse64_vk_loader.so"

# 5. Gates: LRCPC2=0 and zero TLS segments
for so in "$OUT/lib/libhook_impl.so" "$OUT/lib/libmain_hook.so" "$OUT/lib/libfile_redirect_hook.so" "$OUT/lib/libse64_vk_loader.so"; do
  BAD="$("$OBJDUMP" -d "$so" | grep -Ec "\b(ldapur|stlur)[a-z]*\b" || true)"
  TLS="$("$READELF" -l "$so" | grep -c "TLS" || true)"
  echo "VK_LOADER_GATE $(basename "$so"): LRCPC2=$BAD TLS=$TLS"
  test "$BAD" -eq 0
  test "$TLS" -eq 0
done
echo "SE64_VK_LOADER_BUILD_OK"
