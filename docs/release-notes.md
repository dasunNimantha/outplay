Outplay is a media player for LG webOS TVs (webOS 5 and later): films and series with hardware
video decoding, music, photos and PDFs, from USB drives, the TV's storage, DLNA servers (Plex,
Jellyfin, MiniDLNA), SMB shares and NFS exports.

**New in 0.9.0:** 10-bit H.264 (Hi10P) decodes about 45% faster on TVs with a 64-bit kernel, such
as recent models. It runs in a small 64-bit helper that comes in the package. On a 43UR7550, busy
1080p scenes that used to drop pictures now play smoothly, playback uses about 40% less CPU, and
seeks resume about 0.1 s sooner. TVs that can't run the helper decode as before. Since 0.8.0,
10-bit H.264, which LG's video decoders can't decode, plays up to 1080p, decoded on the TV's CPU,
with sound, seeking, resume and subtitles.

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
