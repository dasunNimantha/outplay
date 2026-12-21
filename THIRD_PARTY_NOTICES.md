# Third-party software in Outplay

Outplay is licensed under the GNU General Public License, version 3 (`LICENSE`). The package also
carries the following, each under its own licence. The texts are in `licenses/` (also in the
package, under `licenses/`) and beside the fonts in `assets/fonts/`.

| Component | Version | Licence | How it's used | Source |
|---|---|---|---|---|
| FFmpeg (libavformat, libavcodec, libavutil, libswresample, libswscale) | 9.1 | LGPL-2.1 or later (no GPL or non-free parts enabled) | shared libraries in the package's `lib/`, named `lib*_outplay.so` | https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz, built by `tools/build-ffmpeg.sh` |
| FFmpeg (libavcodec, libavutil: the H.264 decoder) | 9.1 | LGPL-2.1 or later (no GPL or non-free parts enabled) | statically linked into `outplay-vdec`, the 64-bit video decoder helper | https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz, built by `tools/build-vdec.sh` |
| dav1d | 1.5.5 | BSD-2-Clause | statically linked into the bundled libavcodec, to decode AV1 pictures (AVIF photos) | https://downloads.videolan.org/pub/videolan/dav1d/1.5.5/dav1d-1.5.5.tar.xz, built by `tools/build-ffmpeg.sh` |
| libsmb2 | 6.3 | LGPL-2.1 or later | statically linked, for SMB shares on TVs without root | https://github.com/sahlberg/libsmb2/archive/refs/tags/libsmb2-6.3.tar.gz, built by `tools/build-deps.sh` |
| libnfs | 7.0.3 | library: LGPL-2.1 or later; protocol files: simplified BSD | statically linked, for NFS exports on TVs without root | https://github.com/sahlberg/libnfs/archive/refs/tags/libnfs-7.0.3.tar.gz, built by `tools/build-deps.sh` |
| cJSON | 1.7.18 | MIT | compiled in (`third_party/cJSON.c`) | https://github.com/DaveGamble/cJSON |
| stb_image, stb_image_write, stb_truetype | 2.30, 1.19, 1.26 | MIT or public domain (your choice) | compiled in (`third_party/`) | https://github.com/nothings/stb |
| Nunito Sans, Inter, JetBrains Mono, Noto Sans | | SIL Open Font License 1.1 | fonts in `assets/fonts/` | Google Fonts |

Outplay uses LG's own libraries on the TV (StarfishMediaAPIs, SDL2, luna-service2, GLib, Wayland,
PDFium) and LG's Smart UI font from `/usr/share/fonts`; none of them is included in the package.

The statically linked LGPL libraries can be replaced: the source of Outplay, of these libraries and
the scripts that build them are in this repository, so the package can be rebuilt with other versions.
