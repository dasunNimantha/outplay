Outplay is a media player for LG webOS TVs (webOS 5 and later): films and series with hardware
video decoding, music, photos and PDFs, from USB drives, the TV's storage, DLNA servers (Plex,
Jellyfin, MiniDLNA), SMB shares and NFS exports.

**New in 0.11.0:**

- **Slideshow:** Up or Down starts and stops it in the photo viewer, and so does a click on the
  on-screen hint, for remotes without Play or coloured buttons. Each photo shows for 3, 5, 10 or 30 s
  (Settings), and the TV's screen saver stays away while it runs.
- **Slideshow music:** open a folder with music, on a drive, share or DLNA server, and choose
  "Slideshow music" at the top; its songs play behind the photos.
- **Hidden folders:** "Hide" at the top of a folder on a drive or share takes it out of the lists.
  Settings can show hidden folders dimmed, to bring them back.
- **Edit** at the top of a network source opens its form, without needing the Red button.
- **Subtitles:** a forced track in another language than the sound no longer starts by itself, and
  subtitles that weren't picked by hand follow a change of sound. Changing subtitles works while
  paused, and UTF-16 subtitle files are read. A film played before keeps the subtitles saved with it
  until others are picked.
- **Pick up where you left off:** a film on a share chosen right after Outplay starts plays once the
  share has connected.
- **Fixes:** a crash when the sound changes channels or rate part-way; photos missing beside a video
  of the same name; the wrong song starting in folders of more than 1000; shares that stayed
  disconnected after the server dropped them; damaged files that hung; long film titles running under
  the key hints; and less work for the TV while paused and in slideshows.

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
