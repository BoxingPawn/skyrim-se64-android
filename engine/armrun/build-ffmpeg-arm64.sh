#!/bin/sh
# Build the private FFmpeg subset used by Bink and XAudio2 xWMA.
# Use a fresh SE64_FFMPEG_ROOT when an older install is owned by another build.
set -eu
out=${SE64_ARMRUN_OUT:-/work/armrun}
root=${SE64_FFMPEG_ROOT:-$out/ffmpeg-arm64}
ndk=${ANDROID_NDK_HOME:-/opt/android-ndk}
host=$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin
srcdir=$root/source
tarball=$root/src/ffmpeg-6.1.2.tar.xz
sumfile=$root/src/ffmpeg-6.1.2.tar.xz.sha256
install=${SE64_FFMPEG_ARM64:-$root/install}

test -x "$host/aarch64-linux-android33-clang"
test -s "$tarball" && test -s "$sumfile"
(cd "$(dirname -- "$tarball")" && sha256sum -c "$(basename -- "$sumfile")")
if [ -s "$install/lib/libavformat.a" ] && [ -s "$install/lib/libavcodec.a" ] \
  && [ -s "$install/lib/libswscale.a" ] && [ -s "$install/lib/libavutil.a" ] \
  && [ -s "$install/lib/libswresample.a" ]; then
  if "$host/llvm-nm" "$install/lib/libavcodec.a" 2>/dev/null | grep -q " D ff_wmav2_decoder$" &&
     "$host/llvm-nm" "$install/lib/libavcodec.a" 2>/dev/null | grep -q " D ff_wmapro_decoder$"; then
    echo "FFmpeg Bink/xWMA static subset already installed at $install"
    exit 0
  fi
  echo "FFmpeg install lacks WMA decoders; rebuilding the owned subset"
fi

mkdir -p "$srcdir" "$install"
if [ ! -x "$srcdir/configure" ]; then
  tar -xf "$tarball" -C "$srcdir" --strip-components=1
fi
cd "$srcdir"
PATH="$host:$PATH" ./configure \
  --prefix="$install" --target-os=android --arch=aarch64 --enable-cross-compile \
  --host-cc=gcc --cc="$host/aarch64-linux-android33-clang" \
  --cxx="$host/aarch64-linux-android33-clang++" --ar="$host/llvm-ar" \
  --ranlib="$host/llvm-ranlib" --strip="$host/llvm-strip" \
  --sysroot="$ndk/toolchains/llvm/prebuilt/linux-x86_64/sysroot" \
  --extra-cflags='-O2 -fPIC' --enable-pic --disable-asm \
  --disable-everything --disable-programs --disable-doc --disable-debug \
  --disable-network --disable-autodetect --disable-shared --enable-static \
  --disable-avdevice --disable-avfilter --disable-postproc --disable-encoders \
  --disable-muxers --disable-bsfs --disable-indevs --disable-outdevs \
  --disable-hwaccels --disable-x86asm --disable-iconv --disable-zlib \
  --enable-protocol=file --enable-demuxer=bink \
  --enable-decoder=bink,binkvideo,binkaudio_dct,binkaudio_rdft,wmav2,wmapro \
  --enable-avformat --enable-avcodec --enable-avutil --enable-swscale
make -j"${SE64_FFMPEG_JOBS:-4}"
make install
