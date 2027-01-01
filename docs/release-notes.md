Outplay is a media player for LG webOS TVs (webOS 5 and later): films and series with hardware
video decoding, music, photos and PDFs, from USB drives, the TV's storage, DLNA servers (Plex,
Jellyfin, MiniDLNA), SMB shares and NFS exports.

**New in 0.13.4:**

- The file browser draws faster: its large background glows no longer slow down every frame.
- The buffering spinner also shows while a seek waits for its picture, such as on a slow network share.
- Loading posters holds up drawing less, and half-written files are cleared from the picture cache.
- Titles no longer end in a stray "·".

**New in 0.13.3:**

- Moving the Magic Remote's pointer no longer scrolls the file list under it.
- While buffering, just a spinner is shown in place of the "Buffering…" panel.
- Spinners are drawn as one smooth arc, without the beaded edge.

**New in 0.13.2:**

- **Dolby Vision fixes:** the release notes for 0.13.1 were wrong about profile 5. It has no HDR10
  picture, so on TVs without Dolby Vision its colours are wrong; it plays correctly only on a Dolby
  Vision TV. Profiles 7 and 8.1 fall back to HDR10 and 8.4 to HLG.
- If the TV never says whether it has Dolby Vision, only the first Dolby Vision film waits for the
  answer (up to 1.5 s) instead of every one, and Back during that wait works at once.
- The log says why Dolby Vision is off when the TV doesn't answer, refuses or doesn't know.

**New in 0.13.1:**

- **Dolby Vision** plays as Dolby Vision on TVs that have it (such as the LG C and G series OLEDs),
  instead of falling back to HDR10. This covers profiles 5 and 8 in HEVC, which most streaming
  downloads use. Profile 7 from Blu-ray (with an enhancement layer) still plays as HDR10. On TVs
  without Dolby Vision, profiles 7 and 8.1 play their HDR10 picture as before (8.4 plays as HLG);
  profile 5 has no HDR10 picture, so its colours are wrong there.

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
