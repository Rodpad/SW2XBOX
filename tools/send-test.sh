#!/bin/sh
# Starts a test build through hbmenu's NetLoader: FILE.nro is put on the card as the one test file
# (agent/sw2xbox-video-test.nro) and run; the app then runs agent/request.json. Give the build's
# own path: nxlink sends the file named, so a stale local copy named like the card file once
# replaced the build under test (r152 sent for r157/r159). One writer at a time: this waits for
# nxlink to finish (an FTP upload of the same file during a send came before the 22:38 console
# fatal), then reads the card's copy back. Usage: send-test.sh FILE.nro [LOG]
[ -f "$1" ] || { echo "usage: send-test.sh FILE.nro [LOG]"; exit 1; }
"$(dirname "$0")"/console-lock.sh check || exit 3   # the console lock (console-lock.sh)
IP=$("$(dirname "$0")"/switch-ip.sh) || { echo "Switch not answering"; exit 1; }
LOG=${2:-$(mktemp)}
if pgrep -x nxlink >/dev/null; then echo "another NetLoader send is running: not sending"; exit 1; fi
/opt/devkitpro/tools/bin/nxlink -a "$IP" -p sw2xbox/agent/sw2xbox-video-test.nro "$1" </dev/null >"$LOG" 2>&1 &
P=$!
( sleep 300; kill $P 2>/dev/null ) &
W=$!
wait $P; R=$?
kill $W 2>/dev/null
if [ $R -ne 0 ] || ! grep -q "blocks" "$LOG"; then   # (nxlink sends zlib blocks: "4976020 sent (30.56%)" is the whole file compressed)
  echo "SEND FAILED (nxlink exit $R): $(tr '\r' '\n' < "$LOG" | tail -2 | tr '\n' ' ')"; exit 1
fi
sleep 3
F=ftp://$IP:6700/switch/sw2xbox/agent/sw2xbox-video-test.nro
if [ "$(curl -s -m 240 "$F" | shasum)" = "$(shasum < "$1")" ]; then
  echo "sent and verified: $1 ($(shasum < "$1" | cut -c1-10)) on $IP"
else
  echo "SENT BUT THE CARD'S COPY DIFFERS: don't count runs on it"; exit 1
fi
