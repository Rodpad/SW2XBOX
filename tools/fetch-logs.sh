#!/bin/sh
# Keeps the card's two logs (video.log, previous-video.log) for a run that stopped without a word,
# before the next run rotates them away. Read-only. Usage: fetch-logs.sh ID
[ -n "$1" ] || { echo "usage: fetch-logs.sh ID"; exit 1; }
IP=$("$(dirname "$0")"/switch-ip.sh) || { echo "Switch not answering"; exit 1; }
S=$HOME/Claude/SW2XBOX-dumps/bench; G=ftp://$IP:6700/switch/sw2xbox
curl -s -m 90 "$G/video.log" -o "$S/$1.log" && curl -s -m 90 "$G/previous-video.log" -o "$S/$1.prev.log" &&
  echo "kept: $1.log ($(grep -a -m1 'sw2xbox: request [^ ]*:' "$S/$1.log" | cut -c13-60)), $1.prev.log ($(grep -a -m1 'sw2xbox: request [^ ]*:' "$S/$1.prev.log" | cut -c13-60))"
