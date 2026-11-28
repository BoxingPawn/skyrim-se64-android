#!/bin/sh
# Manual debug-APK packaging without Gradle: uses the Android SDK build-tools
# (aapt2, d8, apksigner, zipalign) from the builder image. Runs inside an
# image with /opt/android-sdk (build-tools 34.0.0, platform android-34) and a
# JDK. Produces a signed, installable arm64-v8a debug APK whose libmain.so is
# the REAL SE64 driver build, with all .so uncompressed and 16 KB aligned.
#
# Env:
#   SE64_PROJECT      android/ project dir (this script's dir by default)
#   SE64_JNILIBS      dir with the final lib/arm64-v8a/*.so (default ./jniLibs-final)
#   SE64_COOP_SIDECAR optional path to static arm64 musl coop-client-sidecar binary
#                     (staged as lib/arm64-v8a/libse64_coop_sidecar.so, 0755, 16 KB aligned)
#   SE64_APK_OUT      output dir (default ./apk-out)
#   SE64_APK_NAME     output name (default se64-driver-arm64-debug.apk)
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd) && cd "$here"
proj=${SE64_PROJECT:-$here}
jnilibs=${SE64_JNILIBS:-$here/jniLibs-final}
out=${SE64_APK_OUT:-$here/apk-out}
name=${SE64_APK_NAME:-se64-driver-arm64-debug.apk}
nm=${SE64_LLVM_NM:-}
if [ -z "$nm" ]; then
    if command -v llvm-nm >/dev/null 2>&1; then nm=llvm-nm
    elif command -v nm >/dev/null 2>&1; then nm=nm
    else echo "missing llvm-nm (set SE64_LLVM_NM)" >&2; exit 2
    fi
fi

sdk=${ANDROID_HOME:-/opt/android-sdk}
bt=$sdk/build-tools/34.0.0
jar=$sdk/platforms/android-34/android.jar
test -x "$bt/aapt2"   || { echo "missing aapt2: $bt (need build-tools 34.0.0)" >&2; exit 2; }
test -x "$bt/d8"      || { echo "missing d8: $bt" >&2; exit 2; }
test -x "$bt/apksigner" || { echo "missing apksigner: $bt" >&2; exit 2; }
test -s "$jar"        || { echo "missing platform jar: $jar" >&2; exit 2; }
test -d "$jnilibs/arm64-v8a" || { echo "missing $jnilibs/arm64-v8a" >&2; exit 2; }
test -s "$jnilibs/arm64-v8a/libmain.so" || { echo "missing libmain.so in $jnilibs/arm64-v8a" >&2; exit 2; }
grep -Fq 'return new String[]{"SDL2", "main"};' "$proj/app/src/main/java/com/plum/se64/Se64Activity.java" || {
    echo 'Se64Activity must load SDL2 before main' >&2; exit 2;
}

work=$(mktemp -d)
mkdir -p "$work/classes" "$out"

echo "== javac"
find "$proj/app/src/main/java" -name '*.java' > "$work/sources.txt"
javac -encoding UTF-8 -source 1.8 -target 1.8 -nowarn \
    -classpath "$jar" -d "$work/classes" @"$work/sources.txt" 2>&1 | grep -v -e '^warning' -e 'bootstrap class path' -e 'source value 8' -e 'target value 8' || true
test -s "$work/classes/com/plum/se64/Se64Activity.class" || { echo "javac produced no Se64Activity.class" >&2; exit 2; }

echo "== JNI symbol gate"
SE64_LLVM_NM="$nm" "$proj/check-jni-natives.sh" "$work/classes" "$jnilibs/arm64-v8a"

echo "== d8"
"$bt/d8" --release --min-api 33 --lib "$jar" \
    --output "$work" $(find "$work/classes" -name '*.class')
test -s "$work/classes.dex" || { echo "d8 produced no classes.dex" >&2; exit 2; }

echo "== aapt2 compile & link"
"$bt/aapt2" compile --dir "$proj/app/src/main/res" -o "$work/res.zip"
"$bt/aapt2" link -o "$work/base.apk" -I "$jar" \
    "$work/res.zip" \
    --manifest "$proj/app/src/main/AndroidManifest.xml" \
    --min-sdk-version 33 --target-sdk-version 34 \
    --version-code 1 --version-name 0.1 \
    --auto-add-overlay

echo "== package (python: uncompressed, 16 KB-aligned .so)"
coop_sidecar=${SE64_COOP_SIDECAR:-}
coop_esp=${SE64_COOP_ESP:-}
python3 - "$work/base.apk" "$work/classes.dex" "$jnilibs" "$work/unsigned.apk" "$coop_sidecar" "$coop_esp" <<'PY'
import sys, os, struct, zipfile
base, dex, jnilibs, outp, coop_sidecar, coop_esp = sys.argv[1:7]
zin = zipfile.ZipFile(base)
zout = zipfile.ZipFile(outp, 'w', zipfile.ZIP_STORED)
def aligned_extra(offset, filename, alignment):
    base = offset + 30 + len(filename.encode('utf-8'))
    pad = (-base) % alignment
    if pad and pad < 4:
        pad += alignment
    return struct.pack('<HH', 0xD935, pad - 4) + b'\0' * (pad - 4) if pad else b''
for it in zin.infolist():
    data = zin.read(it.filename)
    zi = zipfile.ZipInfo(it.filename, it.date_time)
    zi.external_attr = it.external_attr
    stored = it.filename in ('AndroidManifest.xml', 'resources.arsc')
    if stored:
        zi.compress_type = zipfile.ZIP_STORED
        zi.extra = aligned_extra(zout.fp.tell(), zi.filename, 4)
        zout.writestr(zi, data, zipfile.ZIP_STORED)
    else:
        zout.writestr(zi, data, zipfile.ZIP_DEFLATED)
zi = zipfile.ZipInfo('classes.dex')
zi.compress_type = zipfile.ZIP_DEFLATED
zout.writestr(zi, open(dex, 'rb').read(), zipfile.ZIP_DEFLATED)
if coop_esp:
    if not os.path.isfile(coop_esp):
        raise SystemExit('SE64_COOP_ESP not found: ' + coop_esp)
    zi_esp = zipfile.ZipInfo('assets/SE64Coop.esp')
    zi_esp.compress_type = zipfile.ZIP_DEFLATED
    zout.writestr(zi_esp, open(coop_esp, 'rb').read(), zipfile.ZIP_DEFLATED)
libdir = os.path.join(jnilibs, 'arm64-v8a')
lib_entries = {name: os.path.join(libdir, name) for name in os.listdir(libdir)}
if coop_sidecar:
    if not os.path.isfile(coop_sidecar):
        raise SystemExit('SE64_COOP_SIDECAR not found: ' + coop_sidecar)
    lib_entries['libse64_coop_sidecar.so'] = coop_sidecar
exec_libs = {'libse64_driver_exec.so', 'libse64_coop_sidecar.so'}
for name in sorted(lib_entries):
    data = open(lib_entries[name], 'rb').read()
    zi = zipfile.ZipInfo('lib/arm64-v8a/' + name)
    zi.compress_type = zipfile.ZIP_STORED
    zi.external_attr = (0o755 if name in exec_libs else 0o644) << 16
    # 16 KB alignment for uncompressed .so: pad our own extra field so the
    # local data offset lands on a 16384-byte boundary.
    off = zout.fp.tell()
    zi.extra = aligned_extra(off, zi.filename, 16384)
    zout.writestr(zi, data)
zout.close()
# verify
z = zipfile.ZipFile(outp)
for it in z.infolist():
    if it.filename in ('AndroidManifest.xml', 'resources.arsc'):
        assert it.compress_type == zipfile.ZIP_STORED, (it.filename, it.compress_type)
        assert (it.header_offset + 30 + len(it.filename) + len(it.extra)) % 4 == 0, it.filename
    if it.filename.startswith('lib/arm64-v8a/'):
        assert it.compress_type == zipfile.ZIP_STORED, (it.filename, it.compress_type)
        assert (it.header_offset + 30 + len(it.filename) + len(it.extra)) % 16384 == 0, it.filename
print('zip ok:', outp, len(z.infolist()), 'entries; manifest/resources 4-byte aligned; .so 16 KB aligned')
PY

echo "== zipalign check"
if [ -x "$bt/zipalign" ]; then
    "$bt/zipalign" -c 4 "$work/unsigned.apk"
    if "$bt/zipalign" -h 2>&1 | grep -q -- '-P'; then
        "$bt/zipalign" -c -P 16 4 "$work/unsigned.apk"
        echo "zipalign -P 16: ok"
    else
        echo "zipalign 4-byte check passed; Python assertion verifies 16 KB .so offsets"
    fi
else
    echo "zipalign not present; Python alignment asserted above"
fi

echo "== sign (debug key)"
ks=$out/debug.keystore
if [ ! -s "$ks" ]; then
    keytool -genkeypair -keystore "$ks" -storepass android -keypass android \
        -alias androiddebugkey -dname "CN=Android Debug,O=Android,C=US" \
        -keyalg RSA -keysize 2048 -validity 10000 >/dev/null 2>&1
fi
"$bt/apksigner" sign --ks "$ks" --ks-pass pass:android --key-pass pass:android \
    --out "$out/$name" "$work/unsigned.apk"
"$bt/apksigner" verify --print-certs "$out/$name" | head -4
"$bt/aapt2" dump badging "$out/$name" | grep -E "^package|sdkVersion|native-code" || true
rm -rf "$work"
ls -l "$out/$name"
sha256sum "$out/$name"
echo "APK: $out/$name"
