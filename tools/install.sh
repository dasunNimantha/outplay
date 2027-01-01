#!/usr/bin/env bash
# Installs dist/com.dasun.outplay_*.ipk on the rooted TV through the Homebrew Channel service (the
# same route as Flick's tools/install.sh: dev-mode ares-install isn't available on this TV).
#   TV_SSH=root@<tv-ip> tools/install.sh
set -euo pipefail
cd "$(dirname "$0")/.."
# the TV's address: TV_SSH=root@<tv> in the environment or in tools/local.env (not committed)
[ -f "$(dirname "$0")/local.env" ] && . "$(dirname "$0")/local.env"
TV=${TV_SSH:?set TV_SSH=root@<tv address>, or put it in tools/local.env}
APP=com.dasun.outplay
IPK=$(ls dist/${APP}_*_arm.ipk | sort -V | tail -1)
HASH=$(sha256sum "$IPK" | cut -d' ' -f1)
scp -q "$IPK" "$TV:/tmp/outplay.ipk"
# The steps run from a script file: pkill -f matches command lines, and one holding these steps would
# match its own patterns and kill itself before cleaning up. /tmp is in RAM on the TV, so everything
# put there goes at the end.
ssh "$TV" "cat > /tmp/outplay-install.sh" <<EOF
luna-send -n 1 -w 8000 luna://com.webos.applicationManager/closeByAppId '{"id":"$APP"}' >/dev/null
rm -rf /tmp/outplaypkg && mkdir -p /tmp/outplaypkg && mv /tmp/outplay.ipk /tmp/outplaypkg/outplay.ipk
(cd /tmp/outplaypkg && nohup python3 -m http.server 18098 --bind 127.0.0.1 >/dev/null 2>&1 &); sleep 2
(timeout 150 luna-send -i luna://org.webosbrew.hbchannel.service/install '{"ipkUrl":"http://127.0.0.1:18098/outplay.ipk","ipkHash":"$HASH","subscribe":true}' > /tmp/outplaypkg.out 2>&1 &)
for i in \$(seq 150); do grep -qE 'finished|errorText' /tmp/outplaypkg.out 2>/dev/null && break; sleep 1; done
grep -oE 'finished|errorText[^}]*' /tmp/outplaypkg.out | head -1 | sed 's/^finished\$/installed/'
pkill -f '[l]una-send -i luna://org.webosbrew'; pkill -f '[h]ttp.server 18098'
rm -rf /tmp/outplaypkg /tmp/outplaypkg.out /tmp/outplay-install.sh
EOF
# -tt: luna-send on this TV only prints reliably with a terminal.
ssh -tt "$TV" "sh /tmp/outplay-install.sh" 2>&1 | tr -d '\r'
