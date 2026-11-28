#!/bin/sh
# Build current SE64 guest bridges into immutable hash-named DSOs and atomically
# switch the conventional loader names. Existing processes keep their mappings.
set -eu

mode=${1:-}
case "$mode" in host|arm64) ;; *) echo "usage: $0 host|arm64" >&2; exit 2 ;; esac
repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
out=${SE64_GUEST_BRIDGE_OUT:?set SE64_GUEST_BRIDGE_OUT to a private output directory}
provider_d3d=${SE64_D3D11_PROVIDER:?set SE64_D3D11_PROVIDER to libse64_d3d11.so}
provider_dxgi=${SE64_DXGI_PROVIDER:?set SE64_DXGI_PROVIDER to libse64_dxgi.so}
native_include=${SE64_DXVK_NATIVE_INCLUDE:?set SE64_DXVK_NATIVE_INCLUDE to DXVK include/native}
cxx=${CXX:-c++}
nm=${NM:-nm}
mkdir -p "$out"
test -s "$provider_d3d" && test -s "$provider_dxgi" && test -s "$native_include/directx/dxgi.h"

if [ "$mode" = host ]; then
  flags='-std=c++17 -O1 -g -fPIC -shared -DNOMINMAX -DDXVK_NATIVE -DSE64_D3D11_PROBE_READBACK -fsanitize=address,undefined -fno-sanitize-recover=all'
  link_profile='-L provider-dir -lse64_d3d11 -lse64_dxgi'
else
  flags='-std=c++17 -O2 -ffp-contract=off -fPIC -shared -DNOMINMAX -DDXVK_NATIVE -DSE64_D3D11_PROBE_READBACK'
  link_profile='-L provider-dir -lse64_d3d11 -lse64_dxgi -Wl,-z,max-page-size=16384 -Wl,-rpath,$ORIGIN -lc++_shared'
fi
# R21 se64-bridgediet5 (opt-in, SE64_BRIDGE_BSYMBOLIC=1): bind the DSO's own default-visibility FUNCTION definitions
# locally at link time (-Bsymbolic-functions). Every implicitly-inline SeD3D11GuestBridge member (object, proxy,
# lean_now, dispatch, dispatch_body, finish, ...) is a weak default-visibility export, so each internal call went
# through a PLT stub + GOT load (dispatch_body alone has 336 PLT call sites). The export table is unchanged;
# only interposition is given up - and no other DSO of the process defines these functions (the two libc++
# template instantiations libse64_d3d11/libse64_dxgi also define are the same NDK libc++ code). Data symbols
# (typeinfo, vtables) keep global binding.
bsym=
if [ "${SE64_BRIDGE_BSYMBOLIC:-0}" = 1 ]; then bsym='-Wl,-Bsymbolic-functions'; link_profile="$link_profile $bsym"; fi

# Include all bridge source/header content and native API headers in the key;
# provider DSOs and compiler identity are link inputs as well.
keyfile="$out/.bridge-inputs.$$.tmp"
trap 'rm -f "$keyfile"' EXIT HUP INT TERM
{
  printf 'mode=%s\ncompiler=%s\nflags=%s\nlink=%s\n' "$mode" "$cxx" "$flags" "$link_profile"
  "$cxx" --version | head -1
  find "$repo/d3d11" -type f \( -name '*.cpp' -o -name '*.h' -o -name '*.hpp' \) -print | LC_ALL=C sort | xargs sha256sum
  find "$native_include" -type f \( -name '*.h' -o -name '*.hpp' \) -print | LC_ALL=C sort | xargs sha256sum
  # Root guest ABI/memory helpers are compiled into both bridges. A runtime
  # change must invalidate this cache even when d3d11/ itself is unchanged.
  sha256sum "$repo/runtime.h" "$repo/abi.h" "$repo/body_abi64.h"
  sha256sum "$provider_d3d" "$provider_dxgi"
} > "$keyfile"
hash=$(sha256sum "$keyfile" | cut -c1-20)
rm -f "$keyfile"
trap - EXIT HUP INT TERM

if [ "$mode" = host ]; then
  linkflags="-L$(dirname -- "$provider_d3d") -lse64_d3d11 -lse64_dxgi"
  runtimeflags=
else
  linkflags="-L$(dirname -- "$provider_d3d") -lse64_d3d11 -lse64_dxgi"
  runtimeflags='-Wl,-z,max-page-size=16384 -Wl,-rpath,$ORIGIN -lc++_shared'
fi

build_one() {
  name=$1 source=$2 header=$3 extra=$4
  versioned="$out/$name.$hash.versioned"
  if [ ! -s "$versioned" ]; then
    temp="$out/.$name.$hash.$$.so.tmp"
    # shellcheck disable=SC2086
    "$cxx" $flags -I"$repo" -I"$native_include" -I"$native_include/windows" -I"$native_include/directx" \
      "$repo/$source" $extra $linkflags $runtimeflags $bsym -o "$temp"
    mv "$temp" "$versioned"
  fi
  # Validate every C ABI function declared in its public bridge header.
  "$nm" -D --defined-only "$versioned" | awk '{print $NF}' | LC_ALL=C sort -u > "$out/.$name.exports.$$.tmp"
  sed -nE 's/.*\b(se_(d3d11|dxgi)_[[:alnum:]_]+)[[:space:]]*\(.*/\1/p' "$repo/$header" \
    | grep -Ev '^se_d3d11_(set_android_window|clear_android_window|android_window_active|android_window_begin)$' \
    | LC_ALL=C sort -u > "$out/.$name.required.$$.tmp"
  missing=$(comm -23 "$out/.$name.required.$$.tmp" "$out/.$name.exports.$$.tmp")
  rm -f "$out/.$name.exports.$$.tmp" "$out/.$name.required.$$.tmp"
  if [ -n "$missing" ]; then
    echo "$name missing required bridge exports:" >&2
    echo "$missing" >&2
    exit 3
  fi
  temp_link="$out/.$name.link.$$.tmp"
  ln -s "$(basename -- "$versioned")" "$temp_link"
  mv -f "$temp_link" "$out/$name.so"
  printf '%s %s %s\n' "$name" "$hash" "$(sha256sum "$versioned" | cut -d ' ' -f1)"
}

build_one libse64_d3d11_guest_bridge d3d11/guest_bridge_api.cpp d3d11/guest_bridge_api.h '-DSE64_D3D11_PROBE_READBACK'
build_one libse64_dxgi_guest_bridge d3d11/dxgi_guest_api.cpp d3d11/dxgi_guest_api.h ''

# When the exact generated driver is available, confirm its bridge call set
# against the built DSOs as a separate link-interface check.
if [ -n "${SE64_GENERATED_DRIVER_C:-}" ]; then
  test -s "$SE64_GENERATED_DRIVER_C"
  symbols="$out/.driver-bridge-symbols.$$.tmp"
  d3d_exports="$out/.driver-d3d-exports.$$.tmp"
  dxgi_exports="$out/.driver-dxgi-exports.$$.tmp"
  grep -oE 'se_(d3d11|dxgi)_[[:alnum:]_]+' "$SE64_GENERATED_DRIVER_C" | LC_ALL=C sort -u > "$symbols"
  "$nm" -D --defined-only "$out/libse64_d3d11_guest_bridge.so" | awk '{print $NF}' | LC_ALL=C sort -u > "$d3d_exports"
  "$nm" -D --defined-only "$out/libse64_dxgi_guest_bridge.so" | awk '{print $NF}' | LC_ALL=C sort -u > "$dxgi_exports"
  while IFS= read -r symbol; do
    case "$symbol" in
      se_d3d11_*) grep -qx "$symbol" "$d3d_exports" || { echo "generated driver D3D11 bridge symbol missing: $symbol" >&2; exit 4; } ;;
      se_dxgi_*) grep -qx "$symbol" "$dxgi_exports" || { echo "generated driver DXGI bridge symbol missing: $symbol" >&2; exit 4; } ;;
    esac
  done < "$symbols"
  rm -f "$symbols" "$d3d_exports" "$dxgi_exports"
  echo "generated driver bridge symbols: verified"
fi
{
  printf 'input_hash=%s\n' "$hash"
  sha256sum "$out/libse64_d3d11_guest_bridge.$hash.versioned" "$out/libse64_dxgi_guest_bridge.$hash.versioned"
} > "$out/bridge-build.$hash.manifest"
