#!/bin/sh
# Waits until a run's guest has started and prints "GAME UP" with the time: the first thing to tell
# whoever plays. Reads the run's stream (STREAM=1's ID.stream) if given, else the card's video.log.
# Usage: wait-up.sh [STREAMFILE] [TIMEOUT-SECONDS, default 180]. Exit 0 up, 1 timeout, 2 no Switch.
S=${1:-}; T=${2:-180}
end=$(( $(date +%s) + T ))
while [ "$(date +%s)" -lt "$end" ]; do
  if [ -n "$S" ] && [ -f "$S" ]; then
    l=$(grep -a -m1 "guest starts" "$S")
  else
    IP=$("$(dirname "$0")"/switch-ip.sh) || exit 2
    l=$(curl -s -m 10 "ftp://$IP:6700/switch/sw2xbox/video.log" 2>/dev/null | head -400 | grep -a -m1 "guest starts")
  fi
  [ -n "$l" ] && { echo "GAME UP at $(date +%H:%M:%S): $l"; exit 0; }
  sleep 2
done
echo "NO GAME after $T s"; exit 1
