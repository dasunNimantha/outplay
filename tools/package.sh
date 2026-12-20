#!/usr/bin/env bash
# Builds the TV binary and packages dist/com.dasun.outplay_<version>_arm.ipk with LG's ares-package.
set -euo pipefail
cd "$(dirname "$0")/.."
TC=${WEBOS_TOOLCHAIN:-$HOME/webos-toolchain/arm-webos-linux-gnueabi_sdk-buildroot}
[ -e build-ffmpeg/install/lib/libavformat_outplay.so ] || tools/build-ffmpeg.sh
[ -e build-deps/tv/lib/libsmb2.a ] || tools/build-deps.sh tv
tools/build-vdec.sh >/dev/null # recompiles the helper; FFmpeg only when its version changed
cmake -B build-tv -S . -DOUTPLAY_WEBOS=ON -DCMAKE_TOOLCHAIN_FILE="$TC/share/buildroot/toolchainfile.cmake" >/dev/null
cmake --build build-tv -j
rm -rf build-tv/pkg && mkdir -p build-tv/pkg dist
# icon files are renamed when the icon changes: launchers (Shelf, LG Home) cache icons by path
cp webos/appinfo.json webos/icon-v3.png webos/largeIcon-v3.png webos/splash.png build-tv/pkg/
"$TC/bin/arm-webos-linux-gnueabi-strip" -o build-tv/pkg/outplay build-tv/outplay # build-tv/outplay keeps symbols for crash addresses
cp build-vdec/outplay-vdec build-tv/pkg/ # the 64-bit video decoder helper (tools/build-vdec.sh)
cp -r assets build-tv/pkg/assets
# the licences of what the package carries (FFmpeg, libsmb2, libnfs are LGPL; Outplay is GPLv3)
mkdir -p build-tv/pkg/licenses
cp LICENSE THIRD_PARTY_NOTICES.md licenses/* build-tv/pkg/licenses/
# the bundled FFmpeg, under the names the binary asks for (libavcodec_outplay.so.59)
mkdir -p build-tv/pkg/lib
for library in build-ffmpeg/install/lib/*_outplay.so.*; do
    [[ $library == *.so.[0-9]* && $(basename "$library" | tr -cd . | wc -c) -eq 2 ]] && cp -L "$library" build-tv/pkg/lib/
done
ares-package --no-minify -o dist build-tv/pkg
# webOS 5 refuses packages stamped later than its clock (tools/normalize-ipk.py)
version=$(python3 -c 'import json; print(json.load(open("webos/appinfo.json"))["version"])')
python3 tools/normalize-ipk.py "dist/com.dasun.outplay_${version}_arm.ipk"
ls -la dist
