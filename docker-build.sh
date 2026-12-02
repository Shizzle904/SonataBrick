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
CC="${CROSS_COMPILE}gcc"
READELF="${CROSS_COMPILE}readelf"
SYSROOT="$($CC -print-sysroot)"
echo "Using $CC (sysroot $SYSROOT)"

DEPS=/work/build/deps; PREFIX=$DEPS/install
ASSETS=/work/build/assets
mkdir -p "$PREFIX" "$ASSETS/fonts" "$ASSETS/bin"
cd "$DEPS"

fetch() {
  local out="$1"; shift
  [ -s "$out" ] && return 0
  for u in "$@"; do
    echo "Downloading $u"
    if curl -fL --retry 3 --connect-timeout 20 -o "$out.part" "$u" && [ -s "$out.part" ]; then mv "$out.part" "$out"; return 0; fi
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

# ---- detect SDL_ttf.h include if needed ----
EXTRA_SDL_CFLAGS=""
if [ ! -f "$SYSROOT/usr/include/SDL2/SDL_ttf.h" ]; then
  SDL_HDR_DIR="$(dirname "$(find /opt "$SYSROOT" -name SDL_ttf.h 2>/dev/null | head -n1)")"
  if [ -n "$SDL_HDR_DIR" ] && [ "$SDL_HDR_DIR" != "." ]; then
    EXTRA_SDL_CFLAGS="-I$SDL_HDR_DIR"
  fi
fi

# ---- build app ----
cd /work
if [ "${CLEAN:-0}" = "1" ]; then
  make clean
fi
make -j"$(nproc)" CROSS_COMPILE="$CROSS_COMPILE" SYSROOT="$SYSROOT" DEPS="$PREFIX" EXTRA_CFLAGS="$EXTRA_SDL_CFLAGS"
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
cp pkg/launch.sh pkg/config.json pkg/icon.png pkg/ctl.sh pkg/buttons.ini pkg/usbmusic.sh pkg/themes.ini pkg/screentest.sh "$OUT/"
chmod +x "$OUT/launch.sh" "$OUT/ctl.sh" "$OUT/usbmusic.sh" "$OUT/screentest.sh" "$OUT/vibe"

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
