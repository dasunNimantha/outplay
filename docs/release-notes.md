Outplay is a media player for LG webOS TVs (webOS 5 and later): films and series with hardware
video decoding, music, photos and PDFs, from USB drives, the TV's storage, DLNA servers (Plex,
Jellyfin, MiniDLNA), SMB shares and NFS exports.

**New in 0.10.0:**

- **Settings** has its own pages: Appearance (the themes), Subtitles, Playback and About, each
  opened from a menu that shows what it holds now, and all usable with the Magic Remote pointer.
- **Subtitles:** six colours, size, outline, shadow or a dark box behind them, and a preferred
  language (or off, which still shows forced lines), with a picture of the screen showing them
  at the size they will be. Settings are remembered.
- **Playback:** a preferred audio language, a 10, 30 or 60 s skip on Left/Right, and Up Next on or
  off.
- **HEIC (iPhone) and AVIF photos** show in the photo viewer and as thumbnails, turned upright.
- **FFmpeg 9.1** in place of 5.1: newer formats and fixes throughout.
- **10-bit H.264** decoded in software is drawn straight from GPU memory, with no copy per picture:
  less CPU on the TV (Outplay's own share drops from about 23% to 10% of a core).

Since 0.9.0, 10-bit H.264 (Hi10P) decodes about 45% faster on TVs with a 64-bit kernel, in a small
64-bit helper that comes in the package; since 0.8.0 it plays at all, decoded on the TV's CPU, up to
1080p, with sound, seeking, resume and subtitles.

**Install** `com.dasun.outplay_<version>_arm.ipk` (below):

- **Rooted TV** (Homebrew Channel with root): with
  [webOS Dev Manager](https://github.com/webosbrew/dev-manager-desktop) ("Install"), or over SSH:
  `luna-send -n 1 luna://org.webosbrew.hbchannel.service/install '{"ipkUrl":"<link to the .ipk>"}'`.
- **TV without root**: turn on Developer Mode (LG's *Developer Mode* app and an LG developer account),
  then install with webOS Dev Manager or `ares-install`.

**Without root**, everything works except USB drives on webOS 9 and later, which only root can make
visible to apps; SMB and NFS shares are then read by Outplay itself (an NFS export has to allow
clients on ports above 1023, the `insecure` option).

`SHA256SUMS` holds the package's checksum. Outplay is GPLv3; the libraries it carries are listed in
`THIRD_PARTY_NOTICES.md`.
