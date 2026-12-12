#!/bin/bash
# Runs INSIDE the tg5040-toolchain container.
set -euo pipefail
cd /work

STATUS_FILE="/work/build_status.json"
rm -f "$STATUS_FILE"

BUILD_RC=1
ARCH_INFO=""
NEEDED_INFO=""
GLIBC_INFO=""

finish() {
  local rc=$?
  if [ "$BUILD_RC" -eq 0 ] && [ "$rc" -ne 0 ]; then
    BUILD_RC=$rc
  fi
  cat > "$STATUS_FILE" <<EOF
{
  "exit_code": $BUILD_RC,
  "arch": "$(printf '%s' "$ARCH_INFO" | tr '"' "'")",
  "needed": "$(printf '%s' "$NEEDED_INFO" | tr '\n' ' ' | tr '"' "'")",
  "glibc": "$(printf '%s' "$GLIBC_INFO" | tr '\n' ' ' | tr '"' "'")"
}
EOF
}
trap finish EXIT

CROSS_COMPILE="${CROSS_COMPILE:-$(ls /opt/*/bin/*-gcc 2>/dev/null | head -n1 | sed 's/gcc$//')}"
[ -n "$CROSS_COMPILE" ] || { echo "No aarch64 cross compiler found in /opt"; exit 1; }
CC="$(command -v "${CROSS_COMPILE}gcc")"
CXX="$(command -v "${CROSS_COMPILE}g++")"
AR="$(command -v "${CROSS_COMPILE}ar")"
RANLIB="$(command -v "${CROSS_COMPILE}ranlib")"
READELF="$(command -v "${CROSS_COMPILE}readelf")"
SYSROOT="$($CC -print-sysroot)"
echo "Using $CC / $CXX (sysroot $SYSROOT)"

DEPS=/work/build/deps; PREFIX=$DEPS/install; HOST_PREFIX=$DEPS/host_install
ASSETS=/work/build/assets
mkdir -p "$PREFIX/include" "$PREFIX/lib" "$HOST_PREFIX/include" "$HOST_PREFIX/lib" "$ASSETS/fonts" "$ASSETS/bin"
cd "$DEPS"

fetch() {
  local out="$1"; shift
  [ -s "$out" ] && return 0
  for u in "$@"; do
    echo "Downloading $u"
    if command -v curl >/dev/null 2>&1; then
      if curl -fL --retry 3 --connect-timeout 20 -o "$out.part" "$u" && [ -s "$out.part" ]; then mv "$out.part" "$out"; return 0; fi
    elif command -v wget >/dev/null 2>&1; then
      if wget -q -O "$out.part" "$u" && [ -s "$out.part" ]; then mv "$out.part" "$out"; return 0; fi
    fi
  done
  echo "!! Could not download $out"; return 1
}
unpack() {
  rm -rf "$2"; mkdir -p "$2"; tar xf "$1" -C "$2" --strip-components=1
}

# ---- zlib ----
if [ ! -f "$PREFIX/lib/libz.a" ]; then
  fetch zlib-1.3.1.tar.gz https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz https://zlib.net/zlib-1.3.1.tar.gz
  unpack zlib-1.3.1.tar.gz zlib-1.3.1
  (cd zlib-1.3.1 && CC="$CC" AR="${CROSS_COMPILE}ar" RANLIB="${CROSS_COMPILE}ranlib" \
     CFLAGS="-O2 -fPIC" ./configure --prefix="$PREFIX" --static && make -j"$(nproc)" && make install)
fi

# ---- FFmpeg: minimal static decoders + cover art ----
FFSTAMP="muxers-3"
if [ ! -f "$PREFIX/lib/libavcodec.a" ] || [ "$(cat "$PREFIX/.ffstamp" 2>/dev/null)" != "$FFSTAMP" ]; then
  fetch ffmpeg-6.1.1.tar.gz https://github.com/FFmpeg/FFmpeg/archive/refs/tags/n6.1.1.tar.gz \
        https://ffmpeg.org/releases/ffmpeg-6.1.1.tar.gz
  unpack ffmpeg-6.1.1.tar.gz ffmpeg-6.1.1
  (cd ffmpeg-6.1.1 && (make distclean >/dev/null 2>&1 || true) && ./configure --prefix="$PREFIX" \
     --enable-cross-compile --arch=aarch64 --target-os=linux --cross-prefix="$CROSS_COMPILE" \
     --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-debug \
     --disable-avdevice --disable-avfilter --disable-network \
     --enable-static --disable-shared --enable-pic --enable-zlib \
     --enable-protocol=file \
     --enable-demuxer=mp3,flac,ogg,mov,wav,image_jpeg_pipe,image_png_pipe,image_webp_pipe,image_bmp_pipe --enable-muxer=mp3,flac,ogg,opus,ipod,wav \
     --enable-parser=mpegaudio,flac,vorbis,opus,aac,mjpeg,png,bmp \
     --enable-decoder=mp3float,mp3,flac,vorbis,opus,aac,alac,pcm_s16le,pcm_s24le,pcm_s32le,pcm_u8,pcm_f32le,pcm_f64le,pcm_s16be,pcm_s24be,mjpeg,png,bmp,webp,vp8 \
     --extra-cflags="-O2 -I$PREFIX/include" --extra-ldflags="-L$PREFIX/lib" \
   && make -j"$(nproc)" && make install) && echo "$FFSTAMP" > "$PREFIX/.ffstamp"
fi

# ---- libsoxr 0.1.3 (32-bit VHQ static, target + host) ----
if [ ! -f "$PREFIX/lib/libsoxr.a" ] || [ ! -f "$HOST_PREFIX/lib/libsoxr.a" ]; then
  if ! command -v cmake >/dev/null 2>&1 && command -v apt-get >/dev/null 2>&1; then
    echo "Installing cmake for libsoxr build..."
    apt-get update -qq && apt-get install -y -qq cmake >/dev/null
  fi
  fetch soxr-0.1.3.tar.gz \
        https://github.com/chirlu/soxr/archive/refs/tags/0.1.3.tar.gz \
        https://sourceforge.net/projects/soxr/files/soxr-0.1.3-Source.tar.xz/download
  unpack soxr-0.1.3.tar.gz soxr-0.1.3
  # Fix cmake_minimum_required if modern cmake complains
  sed -i 's/cmake_minimum_required([^)]*)/cmake_minimum_required(VERSION 3.5)/' soxr-0.1.3/CMakeLists.txt || true
  if [ ! -f "$PREFIX/lib/libsoxr.a" ]; then
    rm -rf soxr-build-arm && mkdir -p soxr-build-arm
    (cd soxr-build-arm && cmake ../soxr-0.1.3 \
       -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
       -DCMAKE_C_COMPILER="$CC" -DCMAKE_AR="$AR" -DCMAKE_RANLIB="$RANLIB" \
       -DCMAKE_C_FLAGS="-O2 -fPIC" -DCMAKE_INSTALL_PREFIX="$PREFIX" \
       -DBUILD_SHARED_LIBS=OFF -DWITH_OPENMP=OFF -DWITH_LSR_BINDINGS=OFF \
       -DWITH_AVFFT=OFF -DBUILD_TESTS=OFF -DBUILD_EXAMPLES=OFF \
       -DWITH_CR32=ON -DWITH_CR64=ON -DWITH_CR32S=OFF -DWITH_CR64S=OFF \
     && make -j"$(nproc)" && make install)
  fi
  if [ ! -f "$HOST_PREFIX/lib/libsoxr.a" ] && command -v gcc >/dev/null 2>&1; then
    rm -rf soxr-build-host && mkdir -p soxr-build-host
    (cd soxr-build-host && cmake ../soxr-0.1.3 \
       -DCMAKE_C_COMPILER=gcc -DCMAKE_C_FLAGS="-O2 -fPIC" -DCMAKE_INSTALL_PREFIX="$HOST_PREFIX" \
       -DBUILD_SHARED_LIBS=OFF -DWITH_OPENMP=OFF -DWITH_LSR_BINDINGS=OFF \
       -DWITH_AVFFT=OFF -DBUILD_TESTS=OFF -DBUILD_EXAMPLES=OFF \
       -DWITH_CR32=ON -DWITH_CR64=ON -DWITH_CR32S=OFF -DWITH_CR64S=OFF \
     && make -j"$(nproc)" && make install)
  fi
fi

# ---- r8brain-free-src (header-only + PFFFT-Double NEON static lib, target + host) ----
if [ ! -f "$PREFIX/lib/libr8brain.a" ] || [ ! -f "$HOST_PREFIX/lib/libr8brain.a" ]; then
  fetch r8brain-free-src.tar.gz \
        https://github.com/avaneev/r8brain-free-src/archive/refs/heads/master.tar.gz
  unpack r8brain-free-src.tar.gz r8brain-free-src
  rm -rf "$PREFIX/include/r8brain" "$HOST_PREFIX/include/r8brain"
  mkdir -p "$PREFIX/include/r8brain" "$HOST_PREFIX/include/r8brain"
  cp -a r8brain-free-src/*.h r8brain-free-src/*.inc r8brain-free-src/fft "$PREFIX/include/r8brain/"
  cp -a r8brain-free-src/*.h r8brain-free-src/*.inc r8brain-free-src/fft "$HOST_PREFIX/include/r8brain/"
  if [ ! -f "$PREFIX/lib/libr8brain.a" ]; then
    "$CC" -O2 -DNDEBUG -fPIC -Ir8brain-free-src/fft \
      -c r8brain-free-src/fft/pffft_double.c -o r8brain-free-src/pffft_double_arm.o
    "$AR" rcs "$PREFIX/lib/libr8brain.a" r8brain-free-src/pffft_double_arm.o
    "$RANLIB" "$PREFIX/lib/libr8brain.a"
  fi
  if [ ! -f "$HOST_PREFIX/lib/libr8brain.a" ] && command -v gcc >/dev/null 2>&1; then
    gcc -O2 -DNDEBUG -fPIC -Ir8brain-free-src/fft \
      -c r8brain-free-src/fft/pffft_double.c -o r8brain-free-src/pffft_double_host.o
    ar rcs "$HOST_PREFIX/lib/libr8brain.a" r8brain-free-src/pffft_double_host.o
    ranlib "$HOST_PREFIX/lib/libr8brain.a"
  fi
fi

# ---- detect SDL_ttf.h include if needed ----
EXTRA_SDL_CFLAGS=""
if [ ! -f "$SYSROOT/usr/include/SDL2/SDL_ttf.h" ]; then
  SDL_HDR_DIR="$(dirname "$(find /opt "$SYSROOT" -name SDL_ttf.h 2>/dev/null | head -n1)")"
  if [ -n "$SDL_HDR_DIR" ] && [ "$SDL_HDR_DIR" != "." ]; then
    EXTRA_SDL_CFLAGS="-I$SDL_HDR_DIR"
  fi
fi

# ---- host unit test for decoupled oversampling module (when host g++ available) ----
cd /work
if [ -f /work/tests/test_oversample.c ] && command -v gcc >/dev/null 2>&1 && command -v g++ >/dev/null 2>&1; then
  echo "=== Running host test_oversample ==="
  make HOST_CC=gcc HOST_CXX=g++ HOST_DEPS="$HOST_PREFIX" test_oversample
  ./test_oversample
  rm -f test_oversample
fi

# ---- build app ----
if [ "${CLEAN:-0}" = "1" ]; then
  make clean
fi
make -j"$(nproc)" CROSS_COMPILE="$CROSS_COMPILE" SYSROOT="$SYSROOT" DEPS="$PREFIX" EXTRA_CFLAGS="$EXTRA_SDL_CFLAGS"
make CROSS_COMPILE="$CROSS_COMPILE" SYSROOT="$SYSROOT" DEPS="$PREFIX" EXTRA_CFLAGS="$EXTRA_SDL_CFLAGS" test_oversample_arm test_usb_dsd_arm
cp vibe /tmp/vibe_usb

echo "=== Binary inspection ==="
ARCH_INFO="$(file /tmp/vibe_usb 2>/dev/null || true)"
echo "file vibe: $ARCH_INFO"
NEEDED_INFO="$($READELF -d /tmp/vibe_usb 2>/dev/null | grep NEEDED || true)"
echo "$NEEDED_INFO"
echo "=== Max GLIBC symbol versions ==="
GLIBC_INFO="$($READELF -V /tmp/vibe_usb 2>/dev/null | grep -Eo 'GLIBC_[0-9]+\.[0-9]+' | sort -u || true)"
echo "$GLIBC_INFO"
# tg5040-toolchain sysroot is GLIBC 2.28 (FFmpeg libavutil uses fcntl64@GLIBC_2.28);
# Trimui Brick Stock OS ships GLIBC 2.33. Reject anything > GLIBC_2.28 to guard against host toolchain leakage.
BAD_GLIBC="$(printf '%s\n' "$GLIBC_INFO" | awk -F'[_.]' 'NF>=3 && ($2 > 2 || ($2 == 2 && $3 > 28)) { print }')"
if [ -n "$BAD_GLIBC" ]; then
  echo "ERROR: Binary requires GLIBC > 2.28 (incompatible with Trimui Brick tg5040 toolchain / Stock OS):"
  echo "$BAD_GLIBC"
  exit 1
fi

# ---- package ----
OUT=/work/dist/SonataBrick
rm -rf /work/dist; mkdir -p "$OUT/fonts" "$OUT/bin"
cp /tmp/vibe_usb "$OUT/vibe"
cp pkg/launch.sh pkg/config.json pkg/icon.png pkg/ctl.sh pkg/buttons.ini pkg/usbmusic.sh pkg/themes.ini "$OUT/"
chmod +x "$OUT/launch.sh" "$OUT/ctl.sh" "$OUT/usbmusic.sh" "$OUT/vibe"

# Optional asset caching (skip re-downloading fonts/tools when already cached in build/assets)
if [ "${SKIP_ASSETS:-0}" != "1" ]; then
  getfont() { [ -s "$1" ] || curl -fL --retry 3 --connect-timeout 20 -o "$1" "$2" || { echo "!! failed: $2"; rm -f "$1"; }; }
  getfont "$ASSETS/fonts/font.otf" https://github.com/notofonts/noto-cjk/raw/main/Sans/OTF/Japanese/NotoSansCJKjp-Regular.otf
  cp -f "$ASSETS/fonts/"* "$OUT/fonts/" 2>/dev/null || true
fi

BUILD_RC=0
if command -v zip >/dev/null 2>&1; then
  (cd /work/dist && rm -f SonataBrick.zip && zip -qr SonataBrick.zip SonataBrick)
  echo "Created /work/dist/SonataBrick.zip"
fi
echo "=== Build finished successfully ==="
