Outplay is a media player for LG webOS TVs (webOS 5 and later): films and series with hardware
video decoding, music, photos and PDFs, from USB drives, the TV's storage, DLNA servers (Plex,
Jellyfin, MiniDLNA), SMB shares and NFS exports.

**New in 0.13.0:**

- **Older formats from DLNA servers and shares:** DivX, XviD, MPEG-1, MPEG-2 and Motion JPEG play from
  there too, not only from a drive.
- **WMV, VC-1, FLV and H.263** (`.wmv`, old web videos and phone clips) play, with WMA Pro sound as
  well. Copy-protected Windows Media files show a message.
- **MP2 sound** plays with MPEG video, except mono above 192 kbit/s in MPEG-1/2.
- **"Go back"** on a playback error is a button the pointer can click.
- An error says when a server's name can't be found.
- **Fixes:** a missing file no longer drops the share's connection, a film waiting for its share no
  longer starts after clicking elsewhere, and a small memory leak on each song or film whose sound Outplay
  decodes.

Interlaced 1080 VC-1 with DTS, TrueHD or WMA Pro sound is at the limit of the TV's processor and may
drop pictures.

**New in 0.12.0:**

- **Choose slideshow music from Settings:** OK on "Slideshow music" (Settings, Photos and folders)
  opens a chooser. Open a folder on a drive, share or DLNA server and pick "Use this folder" at the
  top, or OK on a song in it. A panel beside the folders says what to do and has Cancel. Left/Right on
  the setting turn the music on or off.
- **Folders inside the chosen one count too:** an artist's folder plays all its albums. Hidden folders
  are left out.
- A slideshow says when the chosen folder has no songs, instead of staying silent.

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
