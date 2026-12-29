# Outplay

A fast native media player for LG webOS TVs (webOS 5 and later; built and tested on a 43UR7550,
webOS 10.3.2). It opens a file and plays it: no library, no accounts. The aim is every video, audio
and subtitle format, starting instantly, plus music, photos and PDFs.

![Home screen](docs/screenshots/home.jpg)

## Screenshots

| | |
|---|---|
| ![Playing a film](docs/screenshots/player.jpg) | ![Quick settings while playing](docs/screenshots/player-options.jpg) |
| ![Folder in grid view](docs/screenshots/folder-grid.jpg) | ![Folder in list view](docs/screenshots/folder-list.jpg) |
| ![Music player](docs/screenshots/music.jpg) | ![Photos folder](docs/screenshots/photos.jpg) |
| ![Photo viewer](docs/screenshots/photo-viewer.jpg) | ![Adding a network source](docs/screenshots/add-source.jpg) |

![Theme settings](docs/screenshots/themes.jpg)

Media: Blender Foundation open films (CC BY), *Elephants Dream* score by Jan Morgenstern
(CC BY-NC-ND 2.5), NASA photos (public domain).

## Install

Download `com.dasun.outplay_<version>_arm.ipk` from the
[releases](https://github.com/dasunNimantha/outplay/releases) (`SHA256SUMS` beside it).

- **Rooted TV** (Homebrew Channel with root): install with
  [webOS Dev Manager](https://github.com/webosbrew/dev-manager-desktop), or over SSH:
  `luna-send -n 1 luna://org.webosbrew.hbchannel.service/install '{"ipkUrl":"<link to the .ipk>"}'`.
- **Homebrew Channel:** add this repository in its settings (Extra repositories), then install and
  update Outplay from the channel:
  `https://raw.githubusercontent.com/dasunNimantha/outplay/main/repo/apps.json`
- **TV without root:** turn on Developer Mode (LG's *Developer Mode* app with an LG developer account),
  then install with webOS Dev Manager or `ares-install`.

| | Rooted | Not rooted |
|---|---|---|
| Films, music, photos, PDFs from TV storage and DLNA (Plex, Jellyfin, MiniDLNA) | yes | yes |
| USB drives | yes | webOS 9 and later: no (only root can make them visible to apps); webOS 5–8: expected to work, untested |
| SMB shares, NFS exports | mounted by the TV | read by Outplay itself (an NFS export must allow ports above 1023: `insecure`) |

Releases are built by `.github/workflows/release.yml` when a `v*` tag is pushed: it fetches the
webOS Homebrew toolchain (checksum-pinned), builds the bundled libraries, runs the tests, packages
the `.ipk` and publishes it.

## How it plays

```
file / URL ─► FFmpeg demux (bundled FFmpeg 9.1) ─────────┬─► video ─► TV hardware decoder (StarfishMediaAPIs, BUFFERSTREAM)
                                                          ├─► audio ─► TV decoder (AAC, AC3, E-AC3, Opus, MP3)
                                                          │          └► decoded here ─► stereo PCM ─► TV pipeline (DTS, TrueHD, FLAC, …)
                                                          └─► subtitles ─► decoded here ─► drawn over the video (GLES)
```

- The picture is drawn by the TV on its video plane, under Outplay's transparent SDL/GLES window.
- Seeking is `av_seek_frame` to the keyframe at or before the target, followed by the pipeline's own
  `Seek`.
- Position: `getCurrentPlaytime()` always returns 0 on webOS 10, so the clock comes from the
  timestamps on `FRAMEREADY` events (about every 200 ms), with elapsed time filling the gaps.
- Hardware DTS is listed in the TV's codec table, but the TV doesn't decode it: in BUFFERSTREAM
  mode the pipeline never starts, and the TV's own player (the media server route) plays the
  picture silently, with no audio decoder allocated. So DTS is decoded in software.
- **Older formats** (DivX/XviD, MPEG-1/2, Motion JPEG) get no picture through BUFFERSTREAM. Local
  files in these formats are handed to the TV's own media server, which demuxes and decodes them in
  hardware, and deinterlaces them. A DLNA server's address goes to it as it is; a file on a share
  Outplay reads itself goes through `src/library/share_relay.c`, an HTTP server on 127.0.0.1 with a
  random path. It stalls on mono MP2 sound above 192 kbit/s (which MPEG doesn't allow), so that is
  refused.
- **DivX/XviD** from the network, or with such sound, is decoded by Outplay in its own process, the
  way 10-bit H.264 is below: every sound track and the subtitles in the file can then be chosen. Seeks
  decode from the keyframe up to the target, as XviD's keyframes are often ten seconds apart.
- **WMV 7-9, VC-1 and H.263** (FLV, old phones) take the same route. The TV's media server plays some of
  them, but not WMV 7/8 or WMA Pro sound. Only 1080i VC-1 goes to it, when it plays the sound: a 43UR7550
  decodes that here at about 24 pictures a second. Interlaced pictures drawn here have neighbouring lines
  blended. Windows Media files with DRM are refused with a message.
- **10-bit H.264** (Hi10P, common for anime), which LG's decoders can't play, is decoded by Outplay
  up to 1080p: three FFmpeg threads, converted to 8-bit with NEON and drawn with a YUV shader in the
  UI window, timed by the sound played through SDL audio (as music is).
  - The decoding runs in `outplay-vdec`, a static 64-bit helper process with its own FFmpeg (H.264
    only). The TV's userland is 32-bit, but its kernel is 64-bit, and FFmpeg's aarch64 code has NEON
    for 10-bit H.264, which the arm32 code lacks. Outplay sends it the demuxed packets over a socket,
    and it writes 8-bit NV12 pictures into memory the two share.
  - On a 43UR7550 (four cores at 1.0 GHz), the helper decodes 1080p High 10 about 45% faster than
    FFmpeg in Outplay's own process: 46 against 31 fps at 6–9 Mbit/s. Playing a 1080p film takes
    about 1.4 cores instead of 2.3, with the same memory (about 125 MB). A busy opening that drops
    about 70 pictures in 20 s in this process drops about 15 in the helper, and seeks play again
    about 100 ms sooner.
  - TVs that can't run it (a 32-bit kernel) decode in Outplay's own process. If the helper dies
    part-way (the TV runs out of memory), decoding moves there and playback seeks back to where it
    was.
  - Video too busy to decode in time: late pictures are dropped, non-reference pictures aren't
    decoded until it's back on time, and the picture stays in sync. Seeking starts from the keyframe
    before the target.

Measured on the TV with a 1080p HEVC Main 10 + DTS 5.1 + VobSub Matroska file from local storage:
the file opens in 7–170 ms, the TV decoder is ready after 0.3–1.2 s, and the first picture arrives
after 0.5–1.4 s. CPU use is 8–10 % of one core with hardware audio and ~40 % with DTS decoded in
software. RSS is 30–40 MB.

## Look

Outplay looks like webOS's Home Hub, so it feels built into the TV.

- **Home:** a rail (All sources, Drives, Network, Recent, Settings) and source cards with live status: a
  connected USB drive with its name (vendor and model from `/sys/block`) and free space, an
  unplugged drive with when it was last seen (`drives.json`, kept for a day), an online or offline media server,
  TV storage. "Pick up where you left off" sits below.
- **Settings:** a menu of five sections, each with what it holds now; OK opens a section as its own
  page, where ←/→ change a row in place, and Back returns to the menu. Every change is saved at once
  in `prefs.json` (`src/ui/settings.c`, `src/ui/settings_pages.c`). With the Magic Remote, pointing
  focuses a row and a click opens a section or changes a value (‹ lowers it), and "Settings" in a
  page's title goes back to the menu:
  - **Appearance:** the theme cards: Sky (the default deep blue), Graphite, Slate, Dusk, Aurora and
    Ember, each previewed in its own colours. Text on accent buttons is white or near-black,
    whichever keeps it readable on that accent (`src/ui/theme.c`).
  - **Subtitles:** colour (six presets), size (also in Quick settings), background (outline,
    shadow or a dark box) and a preferred language (or off, which still shows a forced track's
    lines), beside a small picture of the screen with the subtitles on it at the size they will be.
    The look applies to text subtitles; picture subtitles (PGS, VobSub) keep their own.
  - **Playback:** a preferred audio language, the ←/→ skip (10, 30 or 60 s) and whether Up Next
    plays the next episode.
  - **Photos and folders:** how long a slideshow shows each photo (3, 5, 10 or 30 s), its music, and
    whether hidden folders are left out or listed dimmed. OK on the music opens a chooser: the
    sources, then folders with "Use this folder" at the top (OK on a song does the same), beside a
    panel saying what to do, with Cancel. Left/Right turn the music on or off.
  - **About:** the version, whether 10-bit H.264 is decoded by the 64-bit helper, and licences.
  - A track chosen for a file (and remembered with its resume point) wins over the preferred
    languages.
- **Folders:** three views, switched with the View button at the top (Up from the first row) or the
  Green button, and kept in `<data dir>/prefs.json`: Grid (4 columns), Compact (6) and List (one
  row per item). Each item shows a frame, the file name in mono, and its length or size.
- **Picture cache:** posters and stills are kept in `<data dir>/images`. A picture not shown for 30
  days is deleted when Outplay starts, and past 200 MB the ones shown longest ago go first.
  Path pills and a round back button sit at the top. The focused card turns white and lifts.
- **Playing:** a round play/pause button beside the bar, and badges and the clock at the top.
  ↑/↓ opens Quick settings: subtitles, audio track, subtitle size and timing (←/→), and from the
  TV, picture mode and sound output (through `com.webos.settingsservice` and `apiadapter`, shown
  only when the TV answers), plus a sleep timer that turns the TV off when the file ends.
- **Type:** LG's own UI font is loaded from the TV's `/usr/share/fonts` at runtime, never copied
  into the app. Nunito Sans is the bundled fallback (and what the laptop preview shows). File
  names use JetBrains Mono, and text subtitles use Inter SemiBold.
- **Motion:** `src/ui/motion.h` eases focus, scrolling and panels. The app redraws every frame only
  while something moves.


Laptop preview (the real UI with a stand-in player, offscreen):

```sh
tools/preview.sh            # start
tools/preview.sh key ok     # remote keys
tools/preview.sh shot a.png # screenshot
tools/preview.sh stop
```

## Status

Works on the TV:

- **Browser:** USB drives (`/tmp/usb/<disk>/<partition>`, rescanned every 3 s), the test folder
  `/media/developer/temp/outplay` ("TV storage"), DLNA/UPnP media servers found by SSDP on the TV's
  own subnet, and network sources added by hand. Folders sort naturally ("Episode 2" before "Episode 10"). DLNA folders keep the server's order.
- **Network sources:** the "Add a source" card under Network adds a DLNA server, an SMB share or
  an NFS export, typed in with an on-screen keyboard (the number keys type digits). A DLNA server
  needs only its address: Outplay asks that host directly (SSDP doesn't cross subnets), then tries
  Plex's and MiniDLNA's usual description URLs. Shares are mounted read-only by the TV's own kernel
  (cifs, nfs) as root through the Homebrew Channel, into Outplay's jail at `/tmp/net/<id>`; NFS uses
  4.1, then 3, with soft mounts so a server that goes away can't hang playback. Saved shares are
  mounted when Outplay starts (their cards show Connected or why not), and every mount is removed on
  quit. Edit at the top of an opened source (or Red on its card) changes or removes it; one that
  doesn't connect opens with Edit focused. Saved in `<data dir>/servers.json`
  (`{"sources":[{"type":"smb","host":…,"share":…,"user":…,"password":…}]}`; the older
  `{"servers":[url]}` list still loads). Tested on the TV: DLNA by address (Plex), SMB and NFS errors
  (wrong password, no NFS server); a successful SMB or NFS mount isn't tested yet.
- **Hidden folders:** Hide at the top of an opened folder leaves it out of the listings on drives and
  shares (`<data dir>/hidden.json`, `src/library/hidden.c`). On USB drives it goes by the path on the
  drive, as the TV names drives anew each time, so the same path on another USB drive is hidden too.
- **Photos:** JPEG, PNG, GIF, BMP, WebP, TIFF, HEIC/HEIF (iPhone photos) and AVIF in folders on
  drives and shares, with stills as
  thumbnails. The viewer flips with Left/Right (crossfading, the neighbours decoded ahead), OK shows
  the name, place and size, and photos are turned
  upright by their EXIF orientation (HEIF's own rotation for HEIC and AVIF). JPEGs are decoded at
  1/2-1/8 size when that is still big enough. HEIC stored as a grid of tiles (as iPhones do) is put
  together tile by tile straight at the size shown; AVIF is decoded by dav1d.
  PNG, GIF and BMP use stb_image. Artwork beside videos and albums
  (poster.jpg, <video>-poster.jpg, cover.jpg) isn't listed as photos.
- **Slideshow:** Up/Down (also Play or Yellow, or a click on its hint) in the viewer starts and stops
  it; it goes round the folder's photos and holds off the TV's screen saver. With "Slideshow music"
  chosen at the top of a folder of songs (on a drive, a share or a DLNA server), or a folder chosen
  in Settings, those songs and the ones in the folders below play behind it, in order and round
  again; hidden folders are left out (`src/ui/slideshow_music.c`).
- **PDFs:** read with the TV's own PDFium (`/usr/lib/libpdfium.so.1`, loaded at run time): Left/Right
  turn pages, OK switches between the whole page and the page width (Up/Down scroll), CH± jump ten
  pages. Thumbnails show the first page.
- **Music:** audio-only files are decoded by Outplay and played through SDL audio (the TV's video
  pipeline needs video). The music screen: the cover (its own, embedded, or the folder's
  cover.jpg/folder.jpg) over a backdrop made from it, the title, artist, album and year from the
  tags, a visualizer of the sound being heard (48 bands from a 1024-point FFT, timed to the audio
  output), synced lyrics from a `.lrc` beside the song, the next songs, a seek bar (Up, then
  Left/Right 10 s, or click it), and Shuffle, Previous, Play/Pause, Next and Repeat (off, album,
  song). CH+/CH- change songs. A song queues its whole folder; songs don't keep resume points.
- **Playback:** HEVC 10-bit in hardware, DTS and AAC audio, VobSub, seeking, pause. Surround DTS
  and TrueHD go to the TV as Dolby Digital 5.1. MPEG-1/2, Motion JPEG and
  local DivX/XviD play through the TV's media server (not with mono MP2 sound above 192 kbit/s, which it stalls on).
  10-bit H.264, WMV, VC-1, H.263, and DivX/XviD from the network, play decoded by Outplay, with stereo sound.
- **Track menu:** switches audio and subtitles. Switching audio reopens the file at the same
  position (~0.5 s), because another track can need the other audio path.
- **Subtitle files:** `Film.srt`, `Film.en.srt`, `Film.English.forced.srt` (also `.ass`, `.ssa`,
  `.vtt`) next to a video on a drive or share are offered as tracks, named by their language tag.
  Files that aren't UTF-8 are read as Windows-1252.
- **Which subtitles start:** without a preferred language, the track flagged default or forced, else
  the first. A forced track in another language than the sound is passed over; the full subtitles in
  the sound's language start instead.
- **Up Next:** when a file ends, the next file in its folder starts after a 10 s countdown. OK
  plays it at once, Back stops. With nothing after it, the folder comes back.
- **Music** keeps the TV's screen saver away while it plays.
- **Chapters:** shown as marks on the scrubber; CH+/− jumps between them.
- **Buffering:** shown when no new picture arrives for over a second while playing.
- **Network opens:** retried up to 3 times. Plex once stalled a new connection right after a
  previous stream was cut off.
- **Resume points:** saved on Back and every 30 s in `<data dir>/resume.json`, together with the
  poster and the chosen audio and subtitle tracks, which are used again on resume. They're not kept
  under 30 s or within the last minute. The browser shows "Resume at …", and Red starts over.
- **HDR:** HDR10 is picked up by the TV from the stream. Dolby Vision profiles 5 and 8 (HEVC) play as
  Dolby Vision on TVs that report it (`tv.model.supportDolbyVisionHDR`). Elsewhere, and for profile 7
  with its enhancement layer, the base layer plays: HDR10 (profiles 7 and 8.1) or HLG (8.4). Profile 5
  has no HDR10 picture, so it needs a Dolby Vision TV; on others its colours are wrong.

Not built yet: libass for styled ASS, Dolby Vision profile 7 (its RPU needs converting to profile 8).
Plex over DLNA works (4K HEVC + E-AC3 tested). Plex has to be added by address, because SSDP can't
reach it from the TV's Wi-Fi subnet.

Remote:

- **Browser:** ↑/↓ move, CH± page, OK/→ open, ←/Back go up, Back on the start screen quits.
  The Magic Remote pointer and wheel work too.
- **In a folder:** ↑ from the first row reaches the buttons at the top: Edit, Hide, Slideshow music and
  the view, each shown where it applies.
- **Photos:** ←/→ previous and next, ↑/↓ start and stop the slideshow, OK shows or hides the details.
- **Player:** ←/→ seek (30 s unless Settings says otherwise), OK pause, ↑/↓ track menu, CH± chapters, Red start over,
  Info/Green startup timings, Back to the browser.

## Build and install

Needs the webOS Homebrew toolchain (`WEBOS_TOOLCHAIN`, default
`~/webos-toolchain/arm-webos-linux-gnueabi_sdk-buildroot`: the
[webOS Homebrew toolchain](https://github.com/openlgtv/buildroot-nc4/releases), release 2026.08-webos,
unpacked and relocated with its `relocate-sdk.sh`) and `ares-package` (`npm install -g @webos-tools/cli`).
The TV scripts (`tools/install.sh`, `tools/tv.sh`) need `TV_SSH=root@<tv address>`, in the
environment or in `tools/local.env`.

```sh
tools/build-ffmpeg.sh   # once: cross-compiles FFmpeg 9.1 with dav1d (both checksum-pinned; needs meson, ninja) into build-ffmpeg/install
tools/build-vdec.sh     # once: the 64-bit video decoder helper with FFmpeg 9.1 (Bootlin's aarch64 toolchain, both checksum-pinned)
tools/build-deps.sh tv  # once: libsmb2 6.3 and libnfs 7.0.3 (checksum-pinned) into build-deps/tv
tools/build-deps.sh host # once: the same for the laptop preview and tests
tools/package.sh        # builds build-tv/outplay and dist/com.dasun.outplay_<version>_arm.ipk
tools/install.sh        # installs through the Homebrew Channel service
```

**SMB and NFS without root:** a TV that isn't rooted can't mount shares, so Outplay reads them itself
with libsmb2 and libnfs (LGPL-2.1, built by `tools/build-deps.sh tv`, statically linked). Share files
are addressed as `smb://<source id>/<path>` (`src/library/vfs.c`, connections pooled per source); the
player, thumbnails and photos open them through an FFmpeg reader of Outplay's own
(`src/library/media_open.c`), PDFs are read into memory for PDFium, and listings go through the same
classification as local folders. Rooted TVs keep the kernel mounts. Tested on the TV with a build that
pretends not to be rooted: a Samba share connects, lists, makes stills and plays a 1080p HEVC film
(seeking works). An NFS server has to allow ports above 1023 (the export's `insecure` option).

At startup Outplay checks what the TV allows and logs it (model, webOS version, SDL, PDFs, root): the
Homebrew Channel runs `id -u` for it, and only a rooted TV answers 0. Without root, USB drives on
webOS 9+ (which only root can bring into the app's jail) and SMB/NFS mounts say so on their cards
instead of trying. LG's exported-window SDL calls are looked up at run time, and the key event layout
(LG's fork shifts it by 4 bytes) is recognised from the first arrow or letter key, so an SDL without
them doesn't stop Outplay from starting.

The package carries its own FFmpeg in `lib/` (found through the binary's `$ORIGIN/lib` rpath), so it
doesn't depend on the TV's: webOS 10 has FFmpeg 5.0, older TVs FFmpeg 4 or none. The libraries are
named `lib*_outplay.so` because LG's components load the TV's FFmpeg into the same process. All
demuxers, audio, subtitle and picture decoders are in; of the video decoders only those thumbnails
need (the TV decodes video in hardware). The binary needs nothing newer than glibc 2.7, so it loads
on webOS 5 and later.

Host unit tests (codec mapping, Load payloads, subtitles, XML, DLNA parsing, sorting, local listing,
resume points):

```sh
cmake -B build-host && cmake --build build-host && ctest --test-dir build-host
```

With FFmpeg's development packages and the `ffmpeg` command installed, ctest also runs
`tests/regression.py`. It makes short clips of each supported kind and plays them through the real
player against a stand-in for the TV's pipeline:
- H.264, HEVC, VP9, DTS re-encoded to AC3, MP3 music and subtitle files on the hardware route;
- DivX/XviD, MPEG-2 and MJPEG through the TV's media server, including resume and seeking;
- 10-bit H.264 decoded in software, with and without sound, including resume and seeking, through
  the decoder helper and in Outplay's own process (the same pictures), and when the helper is missing
  or dies part-way;
- DivX/XviD decoded in software when it isn't a local file, including exact resume and seeking;
- WMV 7/8 and H.263 (FLV, 3GP) decoded in software;
- MPEG-2 and MJPEG from an HTTP server, through the media server;
- MP2 sound: stereo and mono through the media server, and mono above 192 kbit/s refused.

`tests/player_requests.py` runs the same player over a pipeline that keeps
time: subtitle changes while paused, seeks on servers that can't, stalled files, sound that changes part-way.

GitHub Actions runs the same tests on every push and pull request.

## Testing on the TV

`tools/tv.sh` drives the installed app over SSH. Check first that nobody is watching the TV.

```sh
tools/tv.sh launch                       # the browser
tools/tv.sh play path-or-url [software|none]
tools/tv.sh key right right ok   # remote keys through the app's control pipe
tools/tv.sh shot out.jpg         # UI layer only: the capture service doesn't see the video plane
tools/tv.sh log
tools/tv.sh quit
```

A launch parameter `{"target":"<path or URL>"}` plays straight away; Back then quits.

## Code

| Path | What |
| --- | --- |
| `src/player/player.c` | the player thread: demux, feed, software audio, subtitles, seek, clock |
| `src/player/pipeline.cpp` | C wrapper over StarfishMediaAPIs |
| `src/player/media_info.c` | which codecs the TV decodes, and the Load payload |
| `src/player/video_frames.c` | pictures decoded in software, waiting for the UI; 10-bit to NV12 conversion |
| `src/player/video_decoder.c` | software video decoding, in the helper or in this process |
| `src/vdec/outplay_vdec.c`, `src/player/video_helper_protocol.h` | the 64-bit decoder helper and its messages |
| `src/player/subtitles.c` | subtitle queue between threads, bitmap and ASS conversion |
| `src/app.c` | switches between the browser and the player |
| `src/ui/browser.c` | the browser screen |
| `src/ui/viewer.c`, `src/ui/slideshow_music.c` | the photo viewer and PDF reader; the songs behind a slideshow |
| `src/ui/player_screen.c` | subtitles, controls and the track menu over the video |
| `src/library/` | entries and sorting, local and USB listing, DLNA/UPnP (SSDP, description, Browse), saved network sources and their mount scripts, hidden folders |
| `src/ui/source_form.c` | the add/edit sheet for network sources, with the on-screen keyboard |
| `src/net_share_*.c`, `src/root_exec_webos.c` | mounting SMB/NFS as root through the Homebrew Channel |
| `src/core/` | XML reader, HTTP over FFmpeg's client, URLs, resume points, helpers |
| `src/main.c` | window, launch parameters, main loop, test control pipe |
| `src/ui/`, `src/core/`, `src/platform_*.c` | GLES renderer, fonts, keys and webOS glue, taken from Flick for webOS |
| `tools/build-ffmpeg.sh` | the bundled FFmpeg's build (LGPL 2.1; its source is fetched and checked by SHA-256) |
| `tools/build-vdec.sh` | the decoder helper's build, with its own FFmpeg |
| `third_party/ffmpeg-5.0/` | FFmpeg 5.0 public headers (LGPL 2.1), for the host tests |

## Licences

Outplay is GPLv3 (`LICENSE`). It carries FFmpeg 9.1, libsmb2 and libnfs (LGPL-2.1), cJSON (MIT),
stb (MIT / public domain) and the Nunito Sans, Inter, JetBrains Mono and Noto Sans fonts (SIL OFL);
`THIRD_PARTY_NOTICES.md` lists them with their sources, and the licence texts are in `licenses/` and
in the package. LG's libraries and font are the TV's own and aren't distributed.
