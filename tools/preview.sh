#!/usr/bin/env bash
# Runs the laptop preview offscreen and saves screenshots: the real UI code with a stand-in player.
#   tools/preview.sh                      start it (background), control pipe at build-host/simdata/ctl
#   tools/preview.sh key down ok          remote keys
#   tools/preview.sh shot out.png         a screenshot (PNG)
#   tools/preview.sh stop
set -euo pipefail
cd "$(dirname "$0")/.."
DATA=build-host/simdata
case "${1:-start}" in
  start)
    cmake --build build-host --target outplay-preview >/dev/null
    pkill -f '[b]uild-host/outplay-preview' || true
    rm -f "$DATA/outplay.log"
    SDL_VIDEODRIVER=offscreen OUTPLAY_WINDOW=1920x1080 nohup ./build-host/outplay-preview >/dev/null 2>&1 &
    for _ in $(seq 50); do [[ -p $DATA/ctl ]] && break; sleep 0.1; done
    echo "running" ;;
  key) shift; for k in "$@"; do timeout 3 sh -c "echo 'key $k' > $DATA/ctl"; sleep 0.35; done ;;
  shot)
    ppm=/tmp/outplay-preview-shot.ppm; rm -f "$ppm"
    timeout 3 sh -c "echo 'shot $ppm' > $DATA/ctl"
    for _ in $(seq 50); do [[ -s $ppm ]] && break; sleep 0.1; done
    sleep 0.2; ffmpeg -loglevel error -y -i "$ppm" "${2:-shot.png}" && rm -f "$ppm" && echo "${2:-shot.png}" ;;
  stop) pkill -f '[b]uild-host/outplay-preview' && echo stopped ;;
esac
