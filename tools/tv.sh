#!/usr/bin/env bash
# Drives Outplay on the TV over SSH (ask the owner first: the TV may be in use).
#   tools/tv.sh launch                 open the browser
#   tools/tv.sh play path-or-url [software|none]   play straight away; software decodes audio in
#                                      the app, none drops it
#   tools/tv.sh key ok|left|right|up|down|back|info|red|chup|chdown ...   remote keys, 300 ms apart
#   tools/tv.sh shot out.jpg           screenshot of the UI layer (the video plane isn't captured)
#   tools/tv.sh log                    the app log
#   tools/tv.sh quit
#   tools/tv.sh off                    power the TV off (standby; webOS 10: tvpower/power/powerOff)
set -euo pipefail
# the TV's address: TV_SSH=root@<tv> in the environment or in tools/local.env (not committed)
[ -f "$(dirname "$0")/local.env" ] && . "$(dirname "$0")/local.env"
TV=${TV_SSH:?set TV_SSH=root@<tv address>, or put it in tools/local.env}
APP=com.dasun.outplay
DATA=/media/developer/apps/usr/palm/applications/$APP/.outplay
luna() { ssh -tt "$TV" "luna-send -n 1 -w 15000 $1 '$2'" 2>/dev/null | tr -d '\r' | head -1; }
case "${1:-}" in
  launch) luna luna://com.webos.applicationManager/launch "{\"id\":\"$APP\"}" ;;
  play) luna luna://com.webos.applicationManager/launch "{\"id\":\"$APP\",\"params\":{\"target\":\"$2\",\"audio\":\"${3:-}\"}}" ;;
  # A pipe with no reader blocks: the write gives up after 3 s when the app isn't running.
  key) shift; for k in "$@"; do ssh "$TV" "timeout 3 sh -c \"echo 'key $k' > '$DATA/ctl'\" || echo 'Outplay is not running' >&2"; sleep 0.3; done ;;
  shot)
    luna luna://com.webos.service.capture/executeOneShot '{"path":"/tmp/outplay-shot.jpg","method":"GRAPHIC","format":"JPEG","width":1920,"height":1080}' >/dev/null
    scp -q "$TV:/tmp/outplay-shot.jpg" "${2:-shot.jpg}" && echo "${2:-shot.jpg}"
    ssh "$TV" "rm -f /tmp/outplay-shot.jpg" ;; # /tmp is in RAM on the TV
  log) ssh "$TV" "cat $DATA/outplay.log" ;;
  off) luna luna://com.webos.service.tvpower/power/powerOff '{"reason":"remoteKey"}' ;;
  quit) luna luna://com.webos.applicationManager/closeByAppId "{\"id\":\"$APP\"}" ;;
  *) sed -n '2,8p' "$0"; exit 1 ;;
esac
