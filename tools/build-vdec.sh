#!/usr/bin/env bash
# Cross-compiles outplay-vdec, the video decoder helper (src/vdec/outplay_vdec.c), as a static aarch64
# binary with its own FFmpeg (H.264 decoder only). The TV's userland is 32-bit but its kernel 64-bit:
# FFmpeg's aarch64 code decodes 10-bit H.264 about 45% faster than the arm32 code, which has no NEON
# for it. TVs with a 32-bit kernel can't run it, and decode in Outplay's own process instead.
#   tools/build-vdec.sh        → build-vdec/outplay-vdec
set -euo pipefail
cd "$(dirname "$0")/.."

FFMPEG_VERSION=9.1
FFMPEG_SHA256=1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433
# Bootlin's prebuilt aarch64 glibc toolchain
TOOLCHAIN=aarch64--glibc--stable-2026.08-1
TOOLCHAIN_SHA256=0213efac9b5577f20d58de9431960a191347ffc2257b27ffe7250522bf1f7867
TOOLCHAIN_URL=https://toolchains.bootlin.com/downloads/releases/toolchains/aarch64/tarballs/$TOOLCHAIN.tar.xz
WORK=$PWD/build-vdec
FFMPEG_TARBALL=third_party/src/ffmpeg-$FFMPEG_VERSION.tar.xz
TOOLCHAIN_TARBALL=third_party/src/$TOOLCHAIN.tar.xz

mkdir -p third_party/src "$WORK"
[[ -f $FFMPEG_TARBALL ]] || curl -sSfL -o "$FFMPEG_TARBALL" "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz"
[[ -f $TOOLCHAIN_TARBALL ]] || curl -sSfL -o "$TOOLCHAIN_TARBALL" "$TOOLCHAIN_URL"
echo "$FFMPEG_SHA256  $FFMPEG_TARBALL" | sha256sum -c --quiet
echo "$TOOLCHAIN_SHA256  $TOOLCHAIN_TARBALL" | sha256sum -c --quiet

if [[ ! -x $WORK/$TOOLCHAIN/bin/aarch64-linux-gcc ]]; then
    rm -rf "$WORK/$TOOLCHAIN"
    tar -xf "$TOOLCHAIN_TARBALL" -C "$WORK"
    "$WORK/$TOOLCHAIN/relocate-sdk.sh" >/dev/null
fi
CROSS=$WORK/$TOOLCHAIN/bin/aarch64-linux-

# FFmpeg is built once per version (minutes); the helper itself is compiled every time (seconds), so
# it always matches Outplay's side of the protocol.
STAMP=$WORK/install/ffmpeg-$FFMPEG_VERSION.built
if [[ ! -f $STAMP ]]; then
    rm -rf "$WORK/ffmpeg" "$WORK/install"
    mkdir -p "$WORK/ffmpeg"
    tar -xf "$FFMPEG_TARBALL" -C "$WORK/ffmpeg" --strip-components=1
    cd "$WORK/ffmpeg"
    # LGPL only. Just the H.264 decoder: the packets come demuxed from Outplay.
    ./configure \
        --prefix="$WORK/install" \
        --enable-cross-compile --target-os=linux --arch=aarch64 --cross-prefix="$CROSS" \
        --enable-static --disable-shared --disable-programs --disable-doc --disable-debug \
        --disable-everything --enable-decoder=h264 \
        --disable-avdevice --disable-avformat --disable-avfilter --disable-swscale --disable-swresample \
        --disable-network --disable-autodetect
    make -j"$(nproc)"
    make install
    cd ../..
    touch "$STAMP"
fi

"${CROSS}gcc" -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -static -I"$WORK/install/include" \
    src/vdec/outplay_vdec.c src/player/video_frames.c \
    -L"$WORK/install/lib" -lavcodec -lavutil -lpthread -lm -o "$WORK/outplay-vdec"
"${CROSS}strip" "$WORK/outplay-vdec"
ls -la "$WORK/outplay-vdec"
