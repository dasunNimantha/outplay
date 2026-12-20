Outplay is a media player for LG webOS TVs (webOS 5 and later): films and series with hardware
video decoding, music, photos and PDFs, from USB drives, the TV's storage, DLNA servers (Plex,
Jellyfin, MiniDLNA), SMB shares and NFS exports.

**New in 0.7.8:** a video the TV's decoder can't show no longer leaves a black screen: after
10 s without a picture Outplay says what the video is. 10-bit H.264 (Hi10P, common for anime) is
named as the cause, since LG's decoders can't play it. Also in 0.7.7: installs on TVs that refused
the package with "-5: ipk verified failed".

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
