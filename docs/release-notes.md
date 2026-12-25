Outplay is a media player for LG webOS TVs (webOS 5 and later): films and series with hardware
video decoding, music, photos and PDFs, from USB drives, the TV's storage, DLNA servers (Plex,
Jellyfin, MiniDLNA), SMB shares and NFS exports.

**New in 0.12.0:**

- **Choose slideshow music from Settings:** OK on "Slideshow music" (Settings, Photos and folders)
  opens a chooser. Open a folder on a drive, share or DLNA server and pick "Use this folder" at the
  top, or OK on a song in it. A panel beside the folders says what to do and has Cancel. Left/Right on
  the setting turn the music on or off.
- **Folders inside the chosen one count too:** an artist's folder plays all its albums. Hidden folders
  are left out.
- A slideshow says when the chosen folder has no songs, instead of staying silent.

**New in 0.11.0**, released the same day:

- **Slideshow:** Up or Down starts and stops it in the photo viewer, and so does a click on the
  on-screen hint. Each photo shows for 3, 5, 10 or 30 s, music can play behind them, and the TV's
  screen saver stays away.
- **Hidden folders:** "Hide" at the top of a folder on a drive or share takes it out of the lists.
  Settings can show hidden folders dimmed, to bring them back.
- **Edit** at the top of a network source opens its form, without needing the Red button.
- **Subtitles** start in the language of the sound and follow a change of it, can be changed while
  paused, and are read from UTF-16 files.
- A film on a share chosen right after Outplay starts plays once the share has connected, and fixes
  for a crash, missing photos, dropped shares and damaged files.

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
