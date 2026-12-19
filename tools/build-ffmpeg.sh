#!/usr/bin/env bash
# Cross-compiles the FFmpeg Outplay ships in its package, so it doesn't depend on the TV's own (webOS
# 10 has FFmpeg 5.0, older TVs FFmpeg 4 or none). LGPL only: no GPL or non-free parts.
#   tools/build-ffmpeg.sh        → build-ffmpeg/install/{include,lib}
# The libraries get an "_outplay" suffix (libavcodec_outplay.so.59): LG's own components load the TV's
# FFmpeg into the same process, and two libraries with one name would be mixed up.
set -euo pipefail
cd "$(dirname "$0")/.."

VERSION=5.1.6
SHA256=f4fa066278f7a47feab316fef905f4db0d5e9b589451949740f83972b30901bd
TC=${WEBOS_TOOLCHAIN:-$HOME/webos-toolchain/arm-webos-linux-gnueabi_sdk-buildroot}
SYSROOT=$TC/arm-webos-linux-gnueabi/sysroot
WORK=$PWD/build-ffmpeg
TARBALL=third_party/src/ffmpeg-$VERSION.tar.xz

mkdir -p third_party/src "$WORK"
[[ -f $TARBALL ]] || curl -sSfL -o "$TARBALL" "https://ffmpeg.org/releases/ffmpeg-$VERSION.tar.xz"
echo "$SHA256  $TARBALL" | sha256sum -c --quiet

rm -rf "$WORK/src" "$WORK/install"
mkdir -p "$WORK/src"
tar -xf "$TARBALL" -C "$WORK/src" --strip-components=1
cd "$WORK/src"

# Video is decoded by the TV; software video decoding only makes thumbnails, so of the ~280 video
# decoders only the ones real files use are kept (all audio, subtitle and picture decoders stay).
KEEP_VIDEO="h264 hevc mpeg1video mpeg2video mpeg4 msmpeg4v1 msmpeg4v2 msmpeg4v3 h263 h263p flv vc1 wmv1 wmv2 wmv3 vp8 vp9
theora prores dvvideo rawvideo mjpeg mjpegb png apng bmp gif webp tiff"
DROP_VIDEO=$(python3 - "$KEEP_VIDEO" <<'PY'
import re, subprocess, sys
keep = set(sys.argv[1].split())
table = open("libavcodec/codec_desc.c").read()
video = set(re.findall(r'\.type\s*=\s*AVMEDIA_TYPE_VIDEO,\s*\.name\s*=\s*"([^"]+)"', table))
decoders = subprocess.run(["./configure", "--list-decoders"], capture_output=True, text=True).stdout.split()
wrapper = ("_cuvid", "_qsv", "_v4l2m2m", "_mediacodec", "_mmal", "_rkmpp")
print(",".join(d for d in decoders if (d in video or d.endswith(wrapper)) and d not in keep))
PY
)

# --disable-armv5te: that level's mlpdsp_armv5te.S doesn't assemble with this binutils; the ARMv6/NEON code
# covers these CPUs anyway.
# Everything Outplay reads and decodes in software: all demuxers, parsers and decoders (audio it plays
# itself, subtitles, pictures, and video for thumbnails), the bitstream filters, and files and plain
# HTTP (DLNA). One encoder, AC3: surround the TV cannot decode (DTS, TrueHD) is re-encoded to it.
# Nothing that writes files, no filters, devices or hardware acceleration.
./configure \
    --prefix="$WORK/install" \
    --enable-cross-compile --target-os=linux --arch=arm --cpu=armv7-a --enable-neon --enable-vfp \
    --disable-armv5te \
    --cross-prefix="$TC/bin/arm-webos-linux-gnueabi-" --sysroot="$SYSROOT" \
    --enable-shared --disable-static --build-suffix=_outplay \
    --disable-programs --disable-doc --disable-debug \
    --disable-avdevice --disable-avfilter --disable-postproc \
    --disable-encoders --enable-encoder=ac3 --disable-muxers --disable-devices --disable-filters --disable-hwaccels --disable-outdevs --disable-indevs \
    --disable-protocols --enable-protocol=file,pipe,http,tcp \
    --disable-autodetect --enable-zlib \
    --disable-decoder="$DROP_VIDEO" \
    --extra-ldflags="-Wl,--hash-style=both"
make -j"$(nproc)"
make install
cd "$WORK/install/lib"
for library in libavformat libavcodec libavutil libswresample libswscale; do
    real=$(readlink -f "${library}_outplay.so")
    "$TC/bin/arm-webos-linux-gnueabi-strip" --strip-unneeded "$real"
done
ls -la "$WORK/install/lib"
